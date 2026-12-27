#include "cyaudio/core/RenderCrew.h"
#include "detail/Insight.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <system_error>
#include <thread>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#if defined(__APPLE__)
#include <pthread/qos.h>
#else
#include <sys/resource.h>
#endif
#endif
#if defined(_M_IX86) || defined(_M_X64) || defined(__SSE2__)
#define CYAUDIO_CREW_SSE 1
#include <emmintrin.h>
#elif defined(_M_ARM64)
#include <intrin.h>
#endif
namespace cyaudio {
namespace {
void breathe() noexcept {
#if defined(CYAUDIO_CREW_SSE)
    _mm_pause();
#elif defined(_M_ARM64)
    __yield();
#elif defined(__aarch64__)
    __asm__ __volatile__("yield");
#else
    std::this_thread::yield();
#endif
}
// Rounding and denormal mode of the calling thread, without the exceptions already raised.
std::uint64_t floatingMode() noexcept {
#if defined(CYAUDIO_CREW_SSE)
    return _mm_getcsr() & ~0x3fu;
#elif defined(_M_ARM64)
    return static_cast<std::uint64_t>(_ReadStatusReg(ARM64_FPCR));
#elif defined(__aarch64__)
    std::uint64_t mode = 0;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(mode));
    return mode;
#else
    return 0;
#endif
}
void setFloatingMode(std::uint64_t mode) noexcept {
#if defined(CYAUDIO_CREW_SSE)
    _mm_setcsr(static_cast<unsigned>(mode));
#elif defined(_M_ARM64)
    _WriteStatusReg(ARM64_FPCR, static_cast<__int64>(mode));
#elif defined(__aarch64__)
    __asm__ __volatile__("msr fpcr, %0" : : "r"(mode));
#else
    (void)mode;
#endif
}
// Priority of the calling thread for as long as the object lives.
class PriorityScope {
  public:
    explicit PriorityScope(CrewPriority priority) noexcept {
#if defined(_WIN32)
        if (priority == CrewPriority::background) {
            granted_ = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL) != 0;
            return;
        }
        // Looked up and not linked: without it, the priority alone has to do.
        using Join = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
        static const HMODULE library =
            LoadLibraryExW(L"avrt.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (library) {
            const auto join = reinterpret_cast<Join>(
                reinterpret_cast<void*>(GetProcAddress(library, "AvSetMmThreadCharacteristicsW")));
            leave_ = reinterpret_cast<Leave>(reinterpret_cast<void*>(
                GetProcAddress(library, "AvRevertMmThreadCharacteristics")));
            DWORD index = 0;
            if (join && leave_)
                task_ = join(L"Pro Audio", &index);
        }
        granted_ =
            task_ || SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL) != 0;
#else
        if (priority == CrewPriority::background) {
#if defined(__APPLE__)
            granted_ = pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0) == 0;
#else
            granted_ = setpriority(PRIO_PROCESS, 0, 10) == 0; // Of this thread only on Linux.
#endif
            return;
        }
        sched_param wanted{};
        wanted.sched_priority =
            std::clamp(60, sched_get_priority_min(SCHED_RR), sched_get_priority_max(SCHED_RR));
        granted_ = pthread_setschedparam(pthread_self(), SCHED_RR, &wanted) == 0;
#endif
    }
    ~PriorityScope() {
#if defined(_WIN32)
        if (task_)
            (void)leave_(task_);
#endif
    }
    PriorityScope(const PriorityScope&) = delete;
    PriorityScope& operator=(const PriorityScope&) = delete;
    [[nodiscard]] bool granted() const noexcept {
        return granted_;
    }

  private:
    bool granted_ = false;
#if defined(_WIN32)
    using Leave = BOOL(WINAPI*)(HANDLE);
    Leave leave_ = nullptr;
    HANDLE task_ = nullptr;
#endif
};
constexpr std::uint64_t indexMask = 0xffffffffu;
constexpr std::uint64_t closed = indexMask; // No task to take: before and after a run.
} // namespace
// The task counter carries the number of its run in its upper half. What describes a run is
// written while the counter is closed, and read before a task is taken: when another run has
// begun meanwhile, the counter is no longer the same and the late helper takes nothing.
struct RenderCrew::State {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free &&
                  std::atomic<Task>::is_always_lock_free);
    std::atomic<Task> task{nullptr};
    std::atomic<void*> context{nullptr};
    std::atomic<std::uint32_t> count{0};
    std::atomic<std::uint64_t> mode{0};
    std::atomic<bool> interruptible{true};
    // Written by different threads during a run: each one gets its own cache line.
    std::array<std::byte, 64> separatorA{};
    std::atomic<std::uint64_t> next{closed};
    std::array<std::byte, 64> separatorB{};
    std::atomic<std::uint32_t> done{0};
    std::array<std::byte, 64> separatorC{};
    std::atomic<std::uint32_t> serial{0}; // The helpers wait for its next value.
    std::array<std::byte, 64> separatorD{};
    std::atomic<bool> interrupted{false}, busy{false}, stopping{false};
    std::atomic<std::uint32_t> ready{0}, granted{0};
    CrewPriority priority = CrewPriority::audio;
    std::vector<std::thread> threads;

    ~State() {
        stop();
    }
    void stop() noexcept {
        stopping.store(true, std::memory_order_release);
        serial.fetch_add(1, std::memory_order_release);
        serial.notify_all();
        for (auto& thread : threads)
            thread.join();
        threads.clear();
    }
    // The tasks of a run that are still to be taken, by whoever comes.
    void take(std::uint32_t run, std::uint64_t& current) noexcept {
        auto value = next.load(std::memory_order_acquire);
        while (static_cast<std::uint32_t>(value >> 32) == run) {
            const auto index = value & indexMask;
            const auto total = count.load(std::memory_order_acquire);
            const auto work = task.load(std::memory_order_acquire);
            auto* const data = context.load(std::memory_order_acquire);
            const auto wanted = mode.load(std::memory_order_acquire);
            const bool stoppable = interruptible.load(std::memory_order_acquire);
            if (index >= total || (stoppable && interrupted.load(std::memory_order_relaxed)))
                return;
            if (!next.compare_exchange_weak(value, value + 1, std::memory_order_acq_rel,
                                            std::memory_order_acquire))
                continue;
            if (current != wanted) {
                setFloatingMode(wanted);
                current = wanted;
            }
            work(data, static_cast<std::size_t>(index));
            done.fetch_add(1, std::memory_order_release);
            if (priority == CrewPriority::background)
                done.notify_one();
            value = next.load(std::memory_order_acquire);
        }
    }
    void help() noexcept {
        const PriorityScope scope(priority);
        if (scope.granted())
            granted.fetch_add(1, std::memory_order_relaxed);
        auto seen = serial.load(std::memory_order_acquire);
        ready.fetch_add(1, std::memory_order_release);
        ready.notify_one();
        auto current = floatingMode();
        // Another run often follows at once, such as the buses after the tracks.
        const int turns = priority == CrewPriority::audio ? 400 : 0;
        while (!stopping.load(std::memory_order_acquire)) {
            for (int i = 0; i < turns && serial.load(std::memory_order_acquire) == seen; ++i)
                breathe();
            serial.wait(seen, std::memory_order_acquire);
            seen = serial.load(std::memory_order_acquire);
            take(seen, current);
        }
    }
    bool run(Task work, void* data, std::size_t total, bool stoppable) noexcept {
        const auto alone = [&]() noexcept {
            for (std::size_t i = 0; i < total; ++i) {
                if (stoppable && interrupted.load(std::memory_order_relaxed))
                    return false;
                work(data, i);
            }
            return true;
        };
        if (threads.empty() || total < 2 || total >= closed ||
            busy.exchange(true, std::memory_order_acquire))
            return alone();
        const auto run = serial.load(std::memory_order_relaxed) + 1;
        const auto first = static_cast<std::uint64_t>(run) << 32;
        auto current = floatingMode();
        next.store(first | closed, std::memory_order_release);
        task.store(work, std::memory_order_release);
        context.store(data, std::memory_order_release);
        count.store(static_cast<std::uint32_t>(total), std::memory_order_release);
        mode.store(current, std::memory_order_release);
        interruptible.store(stoppable, std::memory_order_release);
        done.store(0, std::memory_order_relaxed);
        next.store(first, std::memory_order_release);
        serial.store(run, std::memory_order_release);
        serial.notify_all();
        take(run, current);
        // Nothing can be taken any more: only what the helpers hold is left.
        const auto taken = static_cast<std::uint32_t>(
            next.exchange(first | closed, std::memory_order_acq_rel) & indexMask);
        for (int turn = 0;; ++turn) {
            const auto over = done.load(std::memory_order_acquire);
            if (over == taken)
                break;
            if (turn < 4000)
                breathe();
            else if (priority == CrewPriority::background)
                done.wait(over, std::memory_order_acquire);
            else
                std::this_thread::yield();
        }
        busy.store(false, std::memory_order_release);
        return taken == total;
    }
};
RenderCrew::RenderCrew() = default;
RenderCrew::~RenderCrew() = default;
std::size_t RenderCrew::recommendedHelpers() noexcept {
    // Logical processors: two of them are often one core.
    const auto cores = static_cast<int>(std::thread::hardware_concurrency()) / 2;
    return static_cast<std::size_t>(std::clamp(cores - 1, 0, 7));
}
Status RenderCrew::start(std::size_t helpers, CrewPriority priority) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.RenderCrew.start");
    if (helpers > 256 || static_cast<unsigned>(priority) > 1)
        return Status::invalid_argument;
    try {
        auto next = std::make_unique<State>();
        next->priority = priority;
        next->threads.reserve(helpers);
        for (std::size_t i = 0; i < helpers; ++i)
            next->threads.emplace_back([state = next.get()] { state->help(); });
        for (auto ready = next->ready.load(std::memory_order_acquire); ready < helpers;
             ready = next->ready.load(std::memory_order_acquire))
            next->ready.wait(ready, std::memory_order_acquire);
        state_.swap(next);
        return Status::ok;
    } catch (const std::system_error&) {
        return Status::update_queue_full; // The system refuses one more thread.
    } catch (...) {
        return Status::allocation_failed;
    }
}
void RenderCrew::stop() noexcept {
    state_.reset();
}
std::size_t RenderCrew::helpers() const noexcept {
    return state_ ? state_->threads.size() : 0;
}
bool RenderCrew::prioritized() const noexcept {
    return state_ && state_->granted.load(std::memory_order_relaxed) == state_->threads.size();
}
bool RenderCrew::run(Task task, void* context, std::size_t count) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.RenderCrew.run");
    if (state_)
        return state_->run(task, context, count, true);
    for (std::size_t i = 0; i < count; ++i)
        task(context, i);
    return true;
}
void RenderCrew::interrupt() noexcept {
    if (state_)
        state_->interrupted.store(true, std::memory_order_release);
}
void RenderCrew::resume() noexcept {
    if (state_)
        state_->interrupted.store(false, std::memory_order_release);
}
bool RenderCrew::interrupted() const noexcept {
    return state_ && state_->interrupted.load(std::memory_order_acquire);
}
void RenderCrew::execute(void* crew, Task task, void* context, std::size_t count) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.RenderCrew.execute");
    const auto* self = static_cast<RenderCrew*>(crew);
    if (self && self->state_) {
        (void)self->state_->run(task, context, count, false);
        return;
    }
    for (std::size_t i = 0; i < count; ++i)
        task(context, i);
}
} // namespace cyaudio
