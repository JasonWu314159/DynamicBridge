#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>

namespace dh {

class MouseMotionDiagnostics {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    struct Timing {
        uint64_t samples = 0;
        double totalMs = 0;
        double maxMs = 0;

        void record(Clock::duration duration) {
            const double ms = std::chrono::duration<double, std::milli>(duration).count();
            ++samples;
            totalMs += ms;
            maxMs = std::max(maxMs, ms);
        }

        double averageMs() const { return samples ? totalMs / samples : 0; }
    };

    struct Snapshot {
        uint64_t received = 0;
        Timing receiveGap;
        Timing receiveToInject;
        uint64_t injectionFailures = 0;
    };

    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }

    void setEnabled(bool enabled) {
        if (enabled == this->enabled()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
        snapshot_ = {};
        previousReceive_ = {};
        enabled_.store(enabled, std::memory_order_relaxed);
    }

    struct Receipt {
        TimePoint at{};
        uint64_t generation = 0;
    };

    // When several packets become one move, retain the oldest included receipt.
    static void mergeReceipt(Receipt& oldest, Receipt incoming) {
        if (incoming.at == TimePoint{}) return;
        if (oldest.at == TimePoint{} || incoming.generation > oldest.generation ||
            (incoming.generation == oldest.generation && incoming.at < oldest.at)) {
            oldest = incoming;
        }
    }

    Receipt received(TimePoint at) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!enabled()) return {};
        ++snapshot_.received;
        if (previousReceive_ != TimePoint{} && at >= previousReceive_) {
            snapshot_.receiveGap.record(at - previousReceive_);
        }
        previousReceive_ = at;
        return {at, generation_};
    }

    void resetReceiveGap() {
        std::lock_guard<std::mutex> lock(mutex_);
        previousReceive_ = {};
    }

    void injected(Receipt receipt, TimePoint completedAt, bool success) {
        if (receipt.at == TimePoint{} || !enabled()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (!enabled() || receipt.generation != generation_) return;
        if (success) snapshot_.receiveToInject.record(completedAt - receipt.at);
        else ++snapshot_.injectionFailures;
    }

    std::optional<Snapshot> takeSnapshot() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!snapshot_.received && !snapshot_.receiveToInject.samples && !snapshot_.injectionFailures) {
            return std::nullopt;
        }
        const auto snapshot = snapshot_;
        snapshot_ = {};
        return snapshot;
    }

private:
    std::atomic<bool> enabled_{false};
    std::mutex mutex_;
    uint64_t generation_ = 0;
    TimePoint previousReceive_{};
    Snapshot snapshot_;
};

} // namespace dh
