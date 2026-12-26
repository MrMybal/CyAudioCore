#include "cyaudio/modules/ProcessModule.h"
#include <algorithm>
#include <stdexcept>
#include <vector>
namespace cyaudio {
template <Sample T> struct ProcessModuleHost<T>::State {
    ModuleExchange<ProcessModule<T>> versions;
    std::vector<std::byte> scratch;
    AudioBuffer<T> outgoing;
    ProcessSpec spec;
    std::size_t fadeFrames = 0, faded = 0;
    int active = -1, previous = -1;
    std::atomic<int> published{-1};
    void swap() noexcept {
        const auto next = previous < 0 ? versions.take() : -1;
        if (next < 0)
            return;
        const auto old = active;
        active = next;
        published.store(next, std::memory_order_release); // Before old can be recycled.
        if (old >= 0) {
            const auto& from = versions.module(old);
            const auto& to = versions.module(next);
            const std::span<std::byte> bytes(scratch.data(), from.state.bytes);
            if (from.state.compatible(to.state) && from.state.save(from.context, 0, bytes))
                (void)to.state.load(to.context, 0, bytes);
            if (fadeFrames) {
                previous = old;
                faded = 0;
            } else
                versions.retire(old);
        }
    }
    void endFade() noexcept {
        versions.retire(previous);
        previous = -1;
    }
};
template <Sample T> ProcessModuleHost<T>::ProcessModuleHost() = default;
template <Sample T> ProcessModuleHost<T>::~ProcessModuleHost() = default;
template <Sample T>
Status ProcessModuleHost<T>::prepare(const ProcessSpec& spec, std::size_t fadeFrames,
                                     std::size_t versions, std::size_t maximumStateBytes) noexcept {
    if (!spec.isValid() || fadeFrames > 1048576 || maximumStateBytes > 16777216)
        return Status::invalid_spec;
    try {
        auto next = std::make_unique<State>();
        next->spec = spec;
        next->fadeFrames = fadeFrames;
        next->scratch.resize(maximumStateBytes);
        auto status = next->outgoing.resize(spec.channels, spec.maxBlockFrames);
        if (status == Status::ok)
            status = next->versions.prepare(versions);
        if (status == Status::ok)
            state_.swap(next);
        return status;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    }
}
template <Sample T>
Status ProcessModuleHost<T>::publish(const ProcessModule<T>& module,
                                     std::uint64_t revision) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (!module.process || !module.state.valid() || module.state.bytes > state_->scratch.size())
        return Status::invalid_argument;
    return state_->versions.publish(module, revision);
}
template <Sample T> std::size_t ProcessModuleHost<T>::collect() noexcept {
    return state_ ? state_->versions.collect() : 0;
}
template <Sample T> std::uint64_t ProcessModuleHost<T>::activeRevision() const noexcept {
    const auto slot = state_ ? state_->published.load(std::memory_order_acquire) : -1;
    return slot < 0 ? 0 : state_->versions.revision(slot);
}
template <Sample T> bool ProcessModuleHost<T>::fading() const noexcept {
    return state_ && state_->previous >= 0;
}
template <Sample T> Status ProcessModuleHost<T>::process(const ProcessView<T>& view) noexcept {
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    const auto frames = view.output.frames();
    if (!view.output.isValid() || !view.input.isValid() || frames != view.frames ||
        (view.input.channels() && view.input.frames() != frames))
        return Status::invalid_argument;
    if (view.output.channels() != s.spec.channels)
        return Status::channel_mismatch;
    if (frames > s.spec.maxBlockFrames)
        return Status::block_too_large;
    if (!frames)
        return Status::ok;
    s.swap();
    if (s.active < 0) {
        for (std::size_t ch = 0; ch < view.output.channels(); ++ch)
            std::fill_n(view.output.channel(ch).begin(), frames, T{});
        return Status::not_prepared;
    }
    // The old version reads the input first: output may be the same memory.
    if (s.previous >= 0) {
        auto old = view;
        old.events = {};
        old.router = nullptr;
        old.commands = nullptr;
        old.output = s.outgoing.block(frames);
        const auto& m = s.versions.module(s.previous);
        if (m.process(m.context, old) != Status::ok)
            s.endFade(); // Nothing usable to fade from: the new version takes over at once.
    }
    const auto& m = s.versions.module(s.active);
    const auto status = m.process(m.context, view);
    if (s.previous < 0)
        return status;
    const auto count = std::min(frames, s.fadeFrames - s.faded);
    if (status == Status::ok)
        for (std::size_t ch = 0; ch < view.output.channels(); ++ch) {
            const auto before = s.outgoing.block(frames).channel(ch);
            const auto now = view.output.channel(ch);
            for (std::size_t i = 0; i < count; ++i) {
                const auto gain = static_cast<T>(static_cast<double>(s.faded + i + 1) /
                                                 static_cast<double>(s.fadeFrames + 1));
                now[i] = before[i] + (now[i] - before[i]) * gain;
            }
        }
    s.faded += count;
    if (s.faded == s.fadeFrames)
        s.endFade();
    return status;
}
template class ProcessModuleHost<float>;
template class ProcessModuleHost<double>;
} // namespace cyaudio
