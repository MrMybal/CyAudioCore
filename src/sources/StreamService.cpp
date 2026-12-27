#include "StreamRunner.h"
#include "detail/Insight.h"
#include <algorithm>
#include <stdexcept>
#include <system_error>
#include <utility>
#if defined(__linux__)
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <unistd.h>
#endif
namespace cyaudio {
namespace {
// Linux enlarges the descriptor table of a process when an open finds it full. With several
// threads that open waits for an RCU grace period, 30 ms at rest and hundreds under load, and so
// does every other one meanwhile: longer than what the sources have in memory. The table never
// shrinks: a descriptor taken far enough, then given back, makes the room before the playback.
void reserveFiles([[maybe_unused]] std::size_t streams) noexcept {
#if defined(__linux__)
    constexpr std::size_t others = 256; // What the rest of the process may hold open.
    rlimit limit{};
    if (::getrlimit(RLIMIT_NOFILE, &limit) != 0 || !limit.rlim_cur)
        return;
    const auto last = std::min<rlim_t>(limit.rlim_cur, streams + others) - 1;
    const int any = ::eventfd(0, EFD_CLOEXEC);
    if (any < 0)
        return;
    if (const int far = ::fcntl(any, F_DUPFD_CLOEXEC, static_cast<int>(last)); far >= 0)
        ::close(far);
    ::close(any);
#endif
}
} // namespace
StreamService::State::~State() {
    stopping.store(true, std::memory_order_release);
    wake.fetch_add(1, std::memory_order_release);
    wake.notify_all();
    for (auto& thread : threads)
        thread.join();
}
bool StreamService::State::attach(detail::StreamJob& job, std::size_t& index) noexcept {
    const std::lock_guard lock(registration);
    if (closed.load(std::memory_order_relaxed))
        return false;
    if (!vacant.empty()) {
        index = vacant.back();
        vacant.pop_back();
    } else {
        index = reach.load(std::memory_order_relaxed);
        if (index == slots.size())
            return false;
        reach.store(index + 1, std::memory_order_release);
    }
    slots[index].job = &job;
    slots[index].flags.store(used, std::memory_order_release);
    streams.fetch_add(1, std::memory_order_relaxed);
    return true;
}
void StreamService::State::detach(std::size_t index) noexcept {
    auto& slot = slots[index];
    auto flags = slot.flags.fetch_or(leaving, std::memory_order_acq_rel) | leaving;
    while (flags & claimed) {
        slot.flags.wait(flags, std::memory_order_acquire);
        flags = slot.flags.load(std::memory_order_acquire);
    }
    const std::lock_guard lock(registration);
    slot.flags.store(0, std::memory_order_release);
    slot.job = nullptr;
    vacant.push_back(index); // Reserved for every slot.
    streams.fetch_sub(1, std::memory_order_relaxed);
}
void StreamService::State::rouse() noexcept {
    wake.fetch_add(1, std::memory_order_release);
    wake.notify_one();
}
void StreamService::State::signal(std::size_t index, std::int64_t due) noexcept {
    auto& slot = slots[index];
    // Work that is already waiting keeps the earlier of the two times.
    if (!(slot.flags.load(std::memory_order_acquire) & pending) ||
        due < slot.due.load(std::memory_order_relaxed))
        slot.due.store(due, std::memory_order_relaxed);
    slot.flags.fetch_or(pending, std::memory_order_acq_rel);
    rouse();
}
void StreamService::State::feedStarving() noexcept {
    if (!starved.exchange(false, std::memory_order_acq_rel))
        return;
    const auto count = reach.load(std::memory_order_acquire);
    for (std::size_t i = 0; i < count; ++i)
        if (slots[i].flags.load(std::memory_order_acquire) & starving) {
            slots[i].flags.fetch_and(~std::uint32_t(starving), std::memory_order_acq_rel);
            signal(i, slots[i].due.load(std::memory_order_relaxed));
        }
}
// The waiting stream that is due first. A linear look at a few thousand contiguous slots takes
// microseconds, for work that takes far longer.
StreamService::State::Slot* StreamService::State::claim() noexcept {
    for (;;) {
        Slot* best = nullptr;
        std::uint32_t seen = 0;
        std::int64_t due = 0;
        bool more = false;
        const auto count = reach.load(std::memory_order_acquire);
        for (std::size_t i = 0; i < count; ++i) {
            const auto flags = slots[i].flags.load(std::memory_order_acquire);
            if ((flags & (used | pending | claimed | leaving)) != (used | pending))
                continue;
            const auto when = slots[i].due.load(std::memory_order_relaxed);
            more = more || best;
            if (!best || when < due) {
                best = &slots[i];
                seen = flags;
                due = when;
            }
        }
        if (!best)
            return nullptr;
        if (!best->flags.compare_exchange_strong(seen, (seen & ~std::uint32_t(pending)) | claimed,
                                                 std::memory_order_acq_rel))
            continue;
        if (more && sleeping.load(std::memory_order_relaxed))
            rouse();
        return best;
    }
}
void StreamService::State::run() noexcept {
    for (;;) {
        // Sampled before the look: a signal raised afterwards changes the value, so the wait
        // returns at once instead of missing it.
        const auto seen = wake.load(std::memory_order_acquire);
        if (stopping.load(std::memory_order_acquire))
            return;
        auto* slot = claim();
        if (!slot) {
            sleeping.fetch_add(1, std::memory_order_relaxed);
            wake.wait(seen, std::memory_order_acquire);
            sleeping.fetch_sub(1, std::memory_order_relaxed);
            continue;
        }
        const auto next = slot->job->step();
        if (next != detail::StreamJob::idle) {
            if (!(slot->flags.load(std::memory_order_acquire) & pending) ||
                next < slot->due.load(std::memory_order_relaxed))
                slot->due.store(next, std::memory_order_relaxed);
            slot->flags.fetch_or(pending, std::memory_order_acq_rel);
        }
        if (slot->flags.fetch_and(~std::uint32_t(claimed), std::memory_order_acq_rel) & leaving)
            slot->flags.notify_all(); // The slots live as long as the threads.
    }
}
StreamService::StreamService() = default;
StreamService::~StreamService() {
    stop();
}
StreamService::StreamService(StreamService&&) noexcept = default;
StreamService& StreamService::operator=(StreamService&& other) noexcept {
    if (this != &other) {
        stop();
        state_ = std::move(other.state_);
    }
    return *this;
}
unsigned StreamService::recommendedThreads() noexcept {
    // Mostly waiting for the disk: more threads than this only add seeks.
    return std::clamp(std::thread::hardware_concurrency() / 4, 2u, 4u);
}
Status StreamService::start(const StreamServiceOptions& options) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.StreamService.start");
    if (state_)
        return Status::transition_in_progress;
    if (options.threads > 64 || !options.maximumStreams || options.maximumStreams > 1048576)
        return Status::invalid_argument;
    try {
        reserveFiles(options.maximumStreams);
        auto next = std::make_shared<State>(options.maximumStreams);
        next->memory.limit(options.memoryLimit);
        const auto count = options.threads ? options.threads : recommendedThreads();
        next->threads.reserve(count);
        for (unsigned i = 0; i < count; ++i)
            next->threads.emplace_back([state = next.get()] { state->run(); });
        state_ = std::move(next);
        return Status::ok;
    } catch (const std::system_error&) {
        return Status::io_error;
    } catch (const std::length_error&) {
        return Status::invalid_argument;
    } catch (...) {
        return Status::allocation_failed;
    }
}
void StreamService::stop() noexcept {
    if (state_)
        state_->closed.store(true, std::memory_order_relaxed);
    state_.reset();
}
StreamServiceInfo StreamService::info() const noexcept {
    StreamServiceInfo info;
    if (state_) {
        info.threads = static_cast<unsigned>(state_->threads.size());
        info.streams = state_->streams.load(std::memory_order_relaxed);
        info.openFiles = state_->files.load(std::memory_order_relaxed);
        state_->memory.report(info);
    }
    return info;
}
namespace detail {
Status StreamRunner::start(std::shared_ptr<StreamService::State> service, StreamJob& job) {
    job_ = &job;
    if (service) {
        if (!service->attach(job, slot_))
            return Status::not_prepared;
        service_ = std::move(service);
        return Status::ok;
    }
    thread_ = std::thread([this] {
        for (;;) {
            const auto seen = wake_.load(std::memory_order_acquire);
            if (stopping_.load(std::memory_order_acquire))
                return;
            if (job_->step() == StreamJob::idle)
                wake_.wait(seen, std::memory_order_acquire);
        }
    });
    return Status::ok;
}
void StreamRunner::stop() noexcept {
    if (thread_.joinable()) {
        stopping_.store(true, std::memory_order_release);
        signal(0);
        thread_.join();
    } else if (service_ && job_)
        service_->detach(slot_);
    job_ = nullptr; // The service stays, for the memory still to give back.
}
void StreamRunner::signal(std::int64_t due) noexcept {
    if (service_)
        service_->signal(slot_, due);
    else {
        wake_.fetch_add(1, std::memory_order_release);
        wake_.notify_one();
    }
}
bool StreamRunner::take(std::size_t bytes, bool essential) noexcept {
    if (!service_ || service_->memory.take(bytes, essential))
        return true;
    if (!job_)
        return false;
    // Announced before the second try: memory given back in between is not missed.
    service_->slots[slot_].flags.fetch_or(StreamService::State::starving,
                                          std::memory_order_acq_rel);
    service_->starved.store(true, std::memory_order_seq_cst);
    return service_->memory.take(bytes, essential);
}
void StreamRunner::give(std::size_t bytes) noexcept {
    if (service_ && bytes) {
        service_->memory.give(bytes);
        service_->feedStarving();
    }
}
void StreamRunner::fileOpened(bool open) noexcept {
    if (service_) {
        if (open)
            service_->files.fetch_add(1, std::memory_order_relaxed);
        else
            service_->files.fetch_sub(1, std::memory_order_relaxed);
    }
}
void StreamRunner::reading(bool active) noexcept {
    if (service_ && active != std::exchange(reading_, active)) {
        if (active)
            service_->readers.fetch_add(1, std::memory_order_relaxed);
        else
            service_->readers.fetch_sub(1, std::memory_order_relaxed);
    }
}
std::size_t StreamRunner::share() const noexcept {
    return service_ ? service_->memory.share(service_->readers.load(std::memory_order_relaxed))
                    : std::numeric_limits<std::size_t>::max();
}
} // namespace detail
} // namespace cyaudio
