#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <stdexcept>

namespace assetbridge::desktop {

// Only used by --acceptance-cancel-after-current. The coordinator has already
// admitted the first job when its executor enters this gate.
class CancelAcceptanceGate {
public:
    explicit CancelAcceptanceGate(
        std::chrono::steady_clock::duration timeout = std::chrono::seconds(10))
        : timeout_(timeout) {}

    void wait_for_cancellation() {
        std::unique_lock lock(mutex_);
        if (entered_) throw std::runtime_error("another acceptance job was admitted");
        entered_ = true;
        if (!cv_.wait_for(lock, timeout_, [this] { return decision_.has_value(); })) {
            decision_ = false;
        }
        if (!*decision_) throw std::runtime_error("acceptance cancellation not acknowledged");
    }

    [[nodiscard]] bool waiting() const {
        std::scoped_lock lock(mutex_);
        return entered_ && !decision_.has_value();
    }

    // Also called with false on shutdown so the worker can always be joined.
    void finish(bool acknowledged) {
        {
            std::scoped_lock lock(mutex_);
            if (!decision_.has_value()) decision_ = acknowledged;
        }
        cv_.notify_one();
    }

private:
    const std::chrono::steady_clock::duration timeout_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool entered_ = false;
    std::optional<bool> decision_;
};

} // namespace assetbridge::desktop
