#pragma once
// Private: runs the file work of one source or recorder, on its own thread or on those of a
// StreamService.
#include "SourcePools.h"
#include "cyaudio/sources/StreamService.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>
namespace cyaudio::detail {
inline std::int64_t streamTime() noexcept { // Nanoseconds, monotonic.
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
class StreamJob {
  public:
    static constexpr std::int64_t idle = std::numeric_limits<std::int64_t>::max();
    // One bounded piece of work, never on two threads at once. Returns when the next piece is
    // due, or idle when there is nothing to do before the next signal.
    virtual std::int64_t step() noexcept = 0;

  protected:
    ~StreamJob() = default;
};
// Bytes shared by the streams of a service. Never touched by an audio thread.
class StreamMemory {
  public:
    void limit(std::size_t bytes) noexcept {
        limit_ = bytes;
    }
    // What a stream can do without is refused a little before the limit, which keeps room for
    // the first pages of those that start.
    bool take(std::size_t bytes, bool essential) noexcept {
        const auto limit = !limit_     ? std::numeric_limits<std::size_t>::max()
                           : essential ? limit_
                                       : limit_ - limit_ / 8;
        auto used = used_.load(std::memory_order_relaxed);
        do {
            if (bytes > limit || used > limit - bytes) {
                postponed_.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
        } while (!used_.compare_exchange_weak(used, used + bytes, std::memory_order_acq_rel));
        auto peak = peak_.load(std::memory_order_relaxed);
        while (peak < used + bytes &&
               !peak_.compare_exchange_weak(peak, used + bytes, std::memory_order_relaxed)) {
        }
        return true;
    }
    void give(std::size_t bytes) noexcept {
        used_.fetch_sub(bytes, std::memory_order_acq_rel);
    }
    [[nodiscard]] std::size_t share(std::size_t streams) const noexcept {
        return limit_ ? (limit_ - limit_ / 8) / std::max<std::size_t>(streams, 1)
                      : std::numeric_limits<std::size_t>::max();
    }
    void report(StreamServiceInfo& info) const noexcept {
        info.memory = used_.load(std::memory_order_relaxed);
        info.memoryPeak = peak_.load(std::memory_order_relaxed);
        info.memoryLimit = limit_;
        info.postponed = postponed_.load(std::memory_order_relaxed);
    }

  private:
    std::size_t limit_ = 0;
    std::atomic<std::size_t> used_{0}, peak_{0};
    std::atomic<std::uint64_t> postponed_{0};
};
class StreamRunner {
  public:
    StreamRunner() = default;
    ~StreamRunner() {
        stop();
    }
    StreamRunner(const StreamRunner&) = delete;
    StreamRunner& operator=(const StreamRunner&) = delete;
    // Control. Without a service, the job gets its own thread. May throw as std::thread does.
    Status start(std::shared_ptr<StreamService::State> service, StreamJob& job);
    void stop() noexcept; // On return, no step is running and none will.
    // Any thread, wait-free: there is something to do, and it is due then.
    void signal(std::int64_t due) noexcept;
    // Worker or control thread. A refused stream is signalled again when memory comes back.
    bool take(std::size_t bytes, bool essential) noexcept;
    void give(std::size_t bytes) noexcept;
    void fileOpened(bool open) noexcept;
    // Bytes of pages this stream may hold, when those being read share the limit equally.
    void reading(bool active) noexcept;
    [[nodiscard]] std::size_t share() const noexcept;
    [[nodiscard]] bool shared() const noexcept {
        return service_ != nullptr;
    }

  private:
    std::shared_ptr<StreamService::State> service_;
    std::size_t slot_ = 0;
    StreamJob* job_ = nullptr;
    std::thread thread_;
    std::atomic<std::uint32_t> wake_{0};
    std::atomic<bool> stopping_{false};
    bool reading_ = false;
};
} // namespace cyaudio::detail
namespace cyaudio {
struct StreamService::State {
    enum : std::uint32_t { used = 1, pending = 2, claimed = 4, leaving = 8, starving = 16 };
    struct Slot {
        std::atomic<std::int64_t> due{0};
        std::atomic<std::uint32_t> flags{0};
        detail::StreamJob* job = nullptr;
    };
    std::vector<Slot> slots;
    std::atomic<std::size_t> reach{0}; // Slots used so far: the others need no look.
    std::vector<std::size_t> vacant;
    std::mutex registration;
    std::vector<std::thread> threads;
    std::atomic<std::uint32_t> wake{0}, sleeping{0};
    std::atomic<bool> stopping{false}, closed{false}, starved{false};
    std::atomic<std::size_t> streams{0}, files{0}, readers{0};
    detail::StreamMemory memory;
    detail::SourcePools<float> poolsF;
    detail::SourcePools<double> poolsD;
    template <Sample T> detail::SourcePools<T>& pools() noexcept {
        if constexpr (std::same_as<T, float>)
            return poolsF;
        else
            return poolsD;
    }
    explicit State(std::size_t maximum) : slots(maximum) {
        vacant.reserve(maximum);
    }
    ~State();
    bool attach(detail::StreamJob&, std::size_t& slot) noexcept;
    void detach(std::size_t slot) noexcept;
    void signal(std::size_t slot, std::int64_t due) noexcept;
    void rouse() noexcept;
    void feedStarving() noexcept;
    Slot* claim() noexcept;
    void run() noexcept;
};
} // namespace cyaudio
