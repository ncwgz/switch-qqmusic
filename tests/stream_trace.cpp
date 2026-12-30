// Offline fixture. Run in an empty temporary directory, see tests/README.md.
#include "http.hpp"
#include "stream.hpp"
#include "util.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>

static std::atomic<bool> writing{false}, reading{false}, writeFinished{false};
extern "C" size_t __real_fwrite(const void *,size_t,size_t,FILE *);
extern "C" size_t __wrap_fwrite(const void *p,size_t size,size_t count,FILE *f) {
    if (size==1 && count==4096 && !writing.exchange(true)) {
        while (!reading) svcSleepThread(1000000);
        svcSleepThread(1490000000);
        writeFinished = true;
    }
    return __real_fwrite(p,size,count,f);
}

namespace qqm {
HttpClient::HttpClient(CookieMode m) : mode_(m) {}
HttpClient::~HttpClient() = default;
bool HttpClient::downloadStream(const std::string &, StreamWriteFn fn,void *arg,
                                const std::atomic<bool> *,const std::string &,size_t *total) {
    content_length_ = 8192;
    char data[4096]{};
    assert(fn(data,sizeof(data),arg)==sizeof(data));
    svcSleepThread(90000000);
    assert(fn(data,sizeof(data),arg)==sizeof(data));
    *total = 8192;
    return true;
}
}

int main() {
    using namespace qqm;
    std::filesystem::create_directories("sdmc:/switch/qqmusic/logs");
    assert(setVerboseLog(true));
    HttpClient http;
    std::atomic<uint16_t> progress{0};
    {
        StreamSource src(&progress);
        assert(src.start(&http,"private_url","","private_path"));
        while (!writing) svcSleepThread(1000000);
        assert(progress==500);  // Visible even while the cache write is blocked.
        char block[4096];
        double before = nowSeconds();
        reading = true;
        assert(src.read(block,sizeof(block))==sizeof(block));
        std::cout << "First read ms: " << (nowSeconds()-before)*1000 << std::endl;
        assert(!writeFinished);
        assert(src.read(block,sizeof(block))==sizeof(block));
    }
    assert(progress==1000);
    assert(setVerboseLog(false));
    std::ifstream log("sdmc:/switch/qqmusic/logs/verbose.log");
    std::string line;
    bool lock = false, network = false;
    while (std::getline(log,line)) {
        std::cout << line << '\n';
        assert(line.find("private_")==std::string::npos);
        auto i = line.find("stream_read ");
        if (i==std::string::npos) continue;
        double ms, locked;
        int polls;
        assert(sscanf(line.c_str()+i,"stream_read ms=%lf lock_ms=%lf data_polls=%d",&ms,&locked,&polls)==3);
        lock |= locked>40 && !polls;
        network |= ms>40 && polls>0 && locked<20;
    }
    assert(!lock && network);
    assert(std::filesystem::file_size("private_path")==8192);
}
