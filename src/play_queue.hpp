#pragma once

#include <algorithm>
#include <numeric>
#include <random>
#include "api.hpp"

namespace qqm {

enum class PlayMode { List, Shuffle, Single };

class PlayQueue {
public:
    explicit PlayQueue(unsigned seed) : rng_(seed) {}

    bool select(const std::vector<Song> &songs, size_t index) {
        if (index >= songs.size()) return false;
        songs_ = songs;
        order_.resize(songs_.size());
        rebuild(index);
        return true;
    }

    size_t size() const { return songs_.size(); }
    size_t position() const { return cursor_; }
    const Song &current() const { return songs_[order_[cursor_]]; }
    PlayMode mode() const { return mode_; }
    const char *label() const {
        if (mode_ == PlayMode::Single) return "单曲循环";
        if (mode_ == PlayMode::Shuffle) return "列表随机";
        return "列表循环";
    }

    void cycleMode() {
        mode_ = mode_ == PlayMode::List ? PlayMode::Shuffle :
                mode_ == PlayMode::Shuffle ? PlayMode::Single : PlayMode::List;
        if (size()) rebuild(order_[cursor_]);
    }

    void advance(bool natural = false) {
        if (size() <= 1 || (natural && mode_ == PlayMode::Single)) return;
        if (++cursor_ < size()) return;
        cursor_ = 0;
        if (mode_ == PlayMode::Shuffle) {
            previous_ = order_;
            std::shuffle(order_.begin(), order_.end(), rng_);
            if (order_.front() == previous_.back()) std::swap(order_[0], order_[1]);
        }
    }

    void previous() {
        if (!size()) return;
        if (!cursor_) {
            if (!previous_.empty()) {
                order_.swap(previous_);
                previous_.clear();
            }
            cursor_ = size();
        }
        --cursor_;
    }

private:
    void rebuild(size_t selected) {
        previous_.clear();
        std::iota(order_.begin(), order_.end(), size_t{0});
        cursor_ = selected;
        if (mode_ == PlayMode::Shuffle) {
            std::swap(order_[0], order_[selected]);
            std::shuffle(order_.begin() + 1, order_.end(), rng_);
            cursor_ = 0;
        }
    }

    std::vector<Song> songs_;
    std::vector<size_t> order_, previous_;
    size_t cursor_ = 0;
    PlayMode mode_ = PlayMode::List;
    std::minstd_rand rng_;
};

} // namespace qqm
