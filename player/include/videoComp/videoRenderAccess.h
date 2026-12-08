//
// Author: sora
// Mail: sora-wu@foxmail.com
//

#pragma once

#include <atomic>
#include <mutex>
#include <utility>

namespace Dream {
    class DreamPlayer;
}

// 中间层
class VideoRenderAccess {
public:
    explicit VideoRenderAccess(Dream::DreamPlayer* player) : player_(player) {}

    template<class Draw>
    bool withPlayer(Draw&& draw) {
        std::lock_guard lock(mutex_);
        // stop() 可能在前一次检查与拿到锁之间发生
        if (closed_) {
            return false;
        }

        std::forward<Draw>(draw)(*player_);
        return true;
    }

    void closeAndWait() {
        closed_ = true;
        std::lock_guard lock(mutex_);
        player_ = nullptr;
    }

    void setSerial(uint32_t serial) {
        serial_ = serial;
    }

    uint32_t getSerial() {
        return serial_;
    }

private:
    std::atomic<uint32_t> serial_ = 0;
    std::atomic<bool> closed_ = false;
    std::mutex mutex_;
    Dream::DreamPlayer* player_;
};
