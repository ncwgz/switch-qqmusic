#include "decoder.hpp"
#include "stream.hpp"
#include <algorithm>
#include <cstring>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
}

namespace qqm {
namespace {
// Only allow AAC packets from our own input. Never let a container open a
// secondary file, network connection or playlist.
class AacDecoder final : public Decoder {
    AVFormatContext *fmt_ = nullptr;
    AVCodecContext *codec_ = nullptr;
    SwrContext *swr_ = nullptr;
    AVIOContext *io_ = nullptr;
    AVPacket *packet_ = nullptr;
    AVFrame *frame_ = nullptr;
    StreamSource *src_ = nullptr;
    size_t pos_ = 0, used_ = 0;
    int track_ = -1;
    bool draining_ = false;
    std::vector<int16_t> pcm_;
    static int input(void *opaque, uint8_t *dst, int len) {
        auto &d = *static_cast<AacDecoder *>(opaque);
        if (d.src_) {
            int got = (int)d.src_->read(dst, len);
            return got ? got : AVERROR_EOF;
        }
        int got = (int)std::min<size_t>(len, d.data_.size() - d.pos_);
        if (!got) return AVERROR_EOF;
        std::memcpy(dst, d.data_.data() + d.pos_, got);
        d.pos_ += got;
        return got;
    }
    static int64_t seek(void *opaque, int64_t off, int whence) {
        auto &d = *static_cast<AacDecoder *>(opaque);
        whence &= ~AVSEEK_FORCE;
        int64_t size = d.src_ ? (d.src_->completed() ? (int64_t)d.src_->received() : -1) :
                               (int64_t)d.data_.size();
        if (whence == AVSEEK_SIZE) return size;
        if (whence == SEEK_CUR) off += d.src_ ? d.src_->tell() : (int64_t)d.pos_;
        else if (whence == SEEK_END && size >= 0) off += size;
        else if (whence != SEEK_SET) return -1;
        if (off < 0 || (size >= 0 && off > size)) return -1;
        if (d.src_ && !d.src_->seek(off)) return -1;
        d.pos_ = (size_t)off;
        return off;
    }
    bool init() {
        error_ = "AAC 数据无效或不支持";
        fmt_ = avformat_alloc_context();
        auto *buf = (uint8_t *)av_malloc(16384);
        if (!buf) return false;
        io_ = avio_alloc_context(buf, 16384, 0, this, input, nullptr, seek);
        if (!io_) { av_free(buf); return false; }
        if (!fmt_) return false;
        fmt_->pb = io_;
        fmt_->flags |= AVFMT_FLAG_CUSTOM_IO;
        fmt_->io_open = [](AVFormatContext *, AVIOContext **, const char *, int, AVDictionary **) {
            return AVERROR(EACCES);
        };
        fmt_->format_whitelist = av_strdup("aac,mov,mp4,m4a,3gp,3g2,mj2");
        fmt_->codec_whitelist = av_strdup("aac");
        fmt_->probesize = 131072;
        fmt_->max_analyze_duration = 1000000;
        if (avformat_open_input(&fmt_, nullptr, nullptr, nullptr) < 0 ||
            avformat_find_stream_info(fmt_, nullptr) < 0) return false;
        track_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
        if (track_ < 0) return false;
        auto *st = fmt_->streams[track_];
        if (st->codecpar->codec_id != AV_CODEC_ID_AAC) return false;
        auto *decoder = avcodec_find_decoder(AV_CODEC_ID_AAC);
        if (!decoder || !(codec_ = avcodec_alloc_context3(decoder))) return false;
        codec_->thread_count = 1;
        if (avcodec_parameters_to_context(codec_, st->codecpar) < 0 ||
            avcodec_open2(codec_, decoder, nullptr) < 0) return false;
        src_rate_ = codec_->sample_rate;
        src_channels_ = codec_->ch_layout.nb_channels;
        if (src_rate_ < 8000 || !src_channels_) return false;
        if (st->duration > 0)
            duration_ms_ = av_rescale_q(st->duration, st->time_base, AVRational{1,1000});
        bitrate_ = codec_->bit_rate;
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        if (swr_alloc_set_opts2(&swr_, &stereo, AV_SAMPLE_FMT_S16, src_rate_,
                                &codec_->ch_layout, codec_->sample_fmt, src_rate_, 0, nullptr) < 0 ||
            swr_init(swr_) < 0) return false;
        frame_ = av_frame_alloc();
        packet_ = av_packet_alloc();
        if (!packet_ || !frame_) return false;
        opened_ = true;
        error_.clear();
        return true;
    }
    bool pump() {
        for (;;) {
            int rc = avcodec_receive_frame(codec_, frame_);
            if (rc == 0) {
                pcm_.resize(frame_->nb_samples*2);
                auto *dst = (uint8_t *)pcm_.data();
                int n = swr_convert(swr_, &dst, frame_->nb_samples,
                                    (const uint8_t **)frame_->extended_data, frame_->nb_samples);
                av_frame_unref(frame_);
                if (n < 0) return false;
                pcm_.resize(n*2);
                used_ = 0;
                if (n) return true;
                continue;
            }
            if (rc != AVERROR(EAGAIN) || draining_) return false;
            if (av_read_frame(fmt_, packet_) < 0) {
                draining_ = true;
                avcodec_send_packet(codec_, nullptr);
                continue;
            }
            if (packet_->stream_index == track_) rc = avcodec_send_packet(codec_, packet_);
            else rc = 0;
            av_packet_unref(packet_);
            if (rc < 0) return false;
        }
    }
public:
    ~AacDecoder() override { close(); }
    bool open(std::vector<unsigned char> data) override {
        close();
        data_ = std::move(data);
        return init();
    }
    bool openStream(StreamSource *src) override {
        close();
        src_ = src;
        return src && init();
    }
    void close() override {
        av_packet_free(&packet_);
        av_frame_free(&frame_);
        swr_free(&swr_);
        avcodec_free_context(&codec_);
        avformat_close_input(&fmt_);
        if (io_) av_freep(&io_->buffer);
        avio_context_free(&io_);
        src_ = nullptr;
        opened_ = draining_ = false;
        pcm_.clear();
        data_.clear();
        duration_ms_ = pos_ = used_ = 0;
    }
    size_t read(int16_t *dst, size_t count) override {
        size_t done = 0;
        while (opened_ && done < count) {
            if (used_ == pcm_.size() && !pump()) break;
            size_t n = std::min(count-done, (pcm_.size()-used_)/2);
            std::copy_n(pcm_.data()+used_, n*2, dst+done*2);
            used_ += n*2;
            done += n;
        }
        return done;
    }
    bool seekMs(int64_t ms) override {
        if (!opened_) return false;
        auto target = av_rescale_q(ms, AVRational{1,1000}, fmt_->streams[track_]->time_base);
        if (av_seek_frame(fmt_, track_, target, AVSEEK_FLAG_BACKWARD) < 0) return false;
        avcodec_flush_buffers(codec_);
        pcm_.clear();
        used_ = 0;
        draining_ = false;
        return true;
    }
};
} // namespace
Decoder *createAacDecoder() { return new AacDecoder; }
} // namespace qqm
