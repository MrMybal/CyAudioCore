#include "StreamRunner.h"
#include "cyaudio/sources/ReadAheadSource.h"
#include "detail/Insight.h"
#include <algorithm>
#include <atomic>
#include <vector>
namespace cyaudio {
namespace {
struct RecorderJob {
    std::size_t index = 0, frames = 0;
};
} // namespace
template <Sample T> struct BackgroundRecorder<T>::State final : detail::StreamJob {
    AudioFileWriter writer;
    ProcessSpec spec;
    VectorOps ops;
    std::vector<AudioBuffer<T>> blocks;
    SpscQueue<std::size_t> free;
    SpscQueue<RecorderJob> ready;
    std::atomic<bool> stop{false}, finished{false};
    std::atomic<std::uint32_t> error{0}, dropped{0}, queued{0};
    std::size_t memory = 0;
    bool started = false;        // The file is open.
    detail::StreamRunner runner; // Last: it stops before the rest goes away.
    ~State() {
        finish();
        runner.give(memory);
    }
    // When the queue will be full, if the recording goes on at its rate.
    std::int64_t due() const noexcept {
        const auto left =
            blocks.size() -
            std::min<std::size_t>(queued.load(std::memory_order_relaxed), blocks.size());
        return detail::streamTime() +
               std::int64_t(double(left) * double(spec.maxBlockFrames) * 1e9 / spec.sampleRate);
    }
    void finish() noexcept {
        if (!started)
            return;
        stop.store(true, std::memory_order_release);
        runner.signal(detail::streamTime());
        finished.wait(false, std::memory_order_acquire);
        runner.stop();
        started = false;
    }
    std::int64_t step() noexcept override {
        if (finished.load(std::memory_order_relaxed))
            return idle;
        // Before the queue: after it, the last block could come in between.
        const bool last = stop.load(std::memory_order_acquire);
        RecorderJob job;
        if (ready.pop(job)) {
            const auto status =
                writer.write(AudioBlock<const T>(blocks[job.index].block(job.frames)));
            if (status != Status::ok)
                error.store(static_cast<std::uint32_t>(status), std::memory_order_release);
            queued.fetch_sub(1, std::memory_order_relaxed);
            (void)free.push(job.index);
            return last || ready.peek() ? due() : idle;
        }
        if (last) {
            const auto status = writer.close();
            if (status != Status::ok)
                error.store(static_cast<std::uint32_t>(status), std::memory_order_release);
            runner.fileOpened(false);
            finished.store(true, std::memory_order_release);
            finished.notify_all();
        }
        return idle;
    }
};
template <Sample T> BackgroundRecorder<T>::BackgroundRecorder() = default;
template <Sample T> BackgroundRecorder<T>::~BackgroundRecorder() = default;
template <Sample T>
BackgroundRecorder<T>::BackgroundRecorder(BackgroundRecorder&&) noexcept = default;
template <Sample T>
BackgroundRecorder<T>& BackgroundRecorder<T>::operator=(BackgroundRecorder&&) noexcept = default;
template <Sample T>
Status BackgroundRecorder<T>::prepare(const std::filesystem::path& path, AudioFileFormat format,
                                      const AudioFileInfo& info, std::size_t frames,
                                      std::size_t count, CpuBackend backend,
                                      const StreamService* service) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.BackgroundRecorder.prepare");
    if (state_ && !state_->stop.load(std::memory_order_acquire))
        return Status::transition_in_progress;
    if (!frames || frames > 65536 || count < 2 || count > 128)
        return Status::invalid_argument;
    if (service && !service->state())
        return Status::not_prepared;
    try {
        auto next = std::make_unique<State>();
        next->spec = {info.sampleRate, frames, info.channels};
        auto status = VectorOps::create(backend, next->ops);
        if (status != Status::ok)
            return status;
        status = next->free.prepare(count);
        if (status != Status::ok)
            return status;
        status = next->ready.prepare(count);
        if (status != Status::ok)
            return status;
        std::vector<AudioBuffer<T>> blocks(count);
        for (std::size_t i = 0; i < count; ++i) {
            status = blocks[i].resize(info.channels, frames);
            if (status != Status::ok)
                return status;
            (void)next->free.push(i);
        }
        next->blocks = std::move(blocks);
        status = next->runner.start(service ? service->state() : nullptr, *next);
        if (status != Status::ok)
            return status;
        const auto bytes = count * frames * info.channels * sizeof(T);
        if (!next->runner.take(bytes, true))
            return Status::allocation_failed;
        next->memory = bytes;
        status = next->writer.open(path, format, info, {}, frames);
        if (status != Status::ok)
            return status;
        next->runner.fileOpened(true);
        next->started = true;
        state_.swap(next);
        return Status::ok;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    } catch (...) {
        return Status::io_error;
    }
}
template <Sample T> Status BackgroundRecorder<T>::push(AudioBlock<const T> in) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.BackgroundRecorder.push");
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    if (!in.isValid() || in.channels() != s.spec.channels)
        return Status::invalid_argument;
    if (in.frames() > s.spec.maxBlockFrames)
        return Status::block_too_large;
    const auto error = s.error.load(std::memory_order_acquire);
    if (error)
        return static_cast<Status>(error);
    if (s.stop.load(std::memory_order_acquire))
        return Status::end_of_stream;
    if (!in.frames())
        return Status::ok;
    std::size_t i;
    if (!s.free.pop(i)) {
        s.dropped.fetch_add(1, std::memory_order_relaxed);
        return Status::update_queue_full;
    }
    for (std::size_t ch = 0; ch < in.channels(); ++ch)
        (void)s.ops.copy(in.channel(ch), s.blocks[i].block(in.frames()).channel(ch));
    s.queued.fetch_add(1, std::memory_order_relaxed);
    if (!s.ready.push({i, in.frames()}))
        return Status::update_queue_full;
    s.runner.signal(s.due());
    return Status::ok;
}
template <Sample T> Status BackgroundRecorder<T>::finish() noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.BackgroundRecorder.finish");
    if (!state_)
        return Status::not_prepared;
    state_->finish();
    return static_cast<Status>(state_->error.load(std::memory_order_acquire));
}
template <Sample T> std::uint32_t BackgroundRecorder<T>::droppedBlocks() const noexcept {
    return state_ ? state_->dropped.load(std::memory_order_relaxed) : 0;
}
template class BackgroundRecorder<float>;
template class BackgroundRecorder<double>;
} // namespace cyaudio
