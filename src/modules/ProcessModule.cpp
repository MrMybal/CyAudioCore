#include "cyaudio/modules/ProcessModule.h"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <vector>
namespace cyaudio {
namespace {
constexpr std::size_t maximumPorts = 256, maximumChannels = 1024;
bool validPorts(std::span<const AudioPort> ports, std::size_t& channels) noexcept {
    channels = 0;
    if (ports.size() > maximumPorts)
        return false;
    for (std::size_t i = 0; i < ports.size(); ++i) {
        if (!ports[i].valid() || ports[i].channels > maximumChannels - channels)
            return false;
        channels += ports[i].channels;
        for (std::size_t other = 0; other < i; ++other)
            if (ports[other].id == ports[i].id)
                return false;
    }
    return true;
}
// Constant delay of every output of one version, across its blocks.
template <Sample T> struct Delay {
    AudioBuffer<T> ring;
    std::size_t length = 0, position = 0;
    std::size_t quiet = 0; // Silent frames written last, up to length.
    bool fresh = true;     // Nothing written yet beyond position.
    void start(std::size_t frames) noexcept {
        length = quiet = frames;
        position = 0;
        fresh = true;
    }
    void process(std::span<ProcessOutput<T>> outputs, std::size_t frames) noexcept {
        if (!length)
            return;
        for (std::size_t done = 0; done < frames;) {
            const auto count = std::min(frames - done, length - position);
            std::size_t line = 0;
            for (auto& output : outputs)
                for (std::size_t ch = 0; ch < output.audio.channels(); ++ch, ++line) {
                    const auto live = output.audio.channel(ch).subspan(done, count);
                    std::swap_ranges(live.begin(), live.end(),
                                     ring.block().channel(line).begin() +
                                         static_cast<std::ptrdiff_t>(position));
                    if (fresh)
                        std::fill(live.begin(), live.end(), T{});
                }
            done += count;
            position += count;
            if (position == length) {
                position = 0;
                fresh = false;
            }
        }
        // One count for all the outputs: a sound in one of them keeps the others awake.
        const bool silent = std::all_of(outputs.begin(), outputs.end(),
                                        [](const ProcessOutput<T>& o) { return o.silent; });
        const bool heard = !silent || quiet < length;
        quiet = silent ? std::min(length, quiet + frames) : 0;
        for (auto& output : outputs)
            output.silent = !heard;
    }
};
} // namespace
template <Sample T> struct ProcessModuleHost<T>::State {
    ModuleExchange<ProcessModule<T>> versions;
    ProcessModuleOptions options;
    std::vector<std::byte> scratch;
    std::vector<ProcessInput<T>> inputs;
    AudioBuffer<T> silence, outgoing;
    std::vector<ProcessOutput<T>> outgoingPorts;
    std::array<Delay<T>, 2> delays;
    std::size_t line = 0;    // Delay of the active version; the other one is that of previous.
    std::size_t elapsed = 0; // Frames since the last adoption.
    int active = -1, previous = -1;
    std::atomic<int> published{-1};
    void swap() noexcept {
        const auto next = previous < 0 ? versions.take() : -1;
        if (next < 0)
            return;
        const auto old = active;
        active = next;
        published.store(next, std::memory_order_release); // Before old can be recycled.
        const auto& to = versions.module(next);
        line = 1 - line;
        delays[line].start(options.latencyFrames - to.timing.latencyFrames);
        if (old < 0)
            return;
        const auto& from = versions.module(old);
        const std::span<std::byte> bytes(scratch.data(), from.state.bytes);
        if (from.state.compatible(to.state) && from.state.save(from.context, 0, bytes))
            (void)to.state.load(to.context, 0, bytes);
        previous = old;
        elapsed = 0;
        if (!options.latencyFrames && !options.fadeFrames)
            endFade();
    }
    void endFade() noexcept {
        versions.retire(previous);
        previous = -1;
    }
    Status run(int slot, std::size_t delay, const ProcessView<T>& view) noexcept {
        for (auto& output : view.outputs)
            output.silent = false;
        const auto& m = versions.module(slot);
        const auto status = m.process(m.context, view);
        delays[delay].process(view.outputs, view.frames);
        return status;
    }
    // Old version alone for latencyFrames, then a ramp to the new one.
    void mix(std::span<ProcessOutput<T>> outputs, std::size_t frames) noexcept {
        const auto wait = options.latencyFrames, fade = options.fadeFrames;
        const auto alone = elapsed < wait ? std::min(frames, wait - elapsed) : 0;
        const auto end = std::min(frames, wait + fade - elapsed);
        for (std::size_t port = 0; port < outputs.size(); ++port) {
            const auto& old = outgoingPorts[port];
            auto& output = outputs[port];
            for (std::size_t ch = 0; ch < output.audio.channels(); ++ch) {
                const auto before = old.audio.channel(ch);
                const auto now = output.audio.channel(ch);
                std::copy_n(before.begin(), alone, now.begin());
                for (auto i = alone; i < end; ++i) {
                    const auto gain = static_cast<T>(static_cast<double>(elapsed + i - wait + 1) /
                                                     static_cast<double>(fade + 1));
                    now[i] = before[i] + (now[i] - before[i]) * gain;
                }
            }
            output.silent = output.silent && old.silent;
        }
    }
};
template <Sample T> ProcessModuleHost<T>::ProcessModuleHost() = default;
template <Sample T> ProcessModuleHost<T>::~ProcessModuleHost() = default;
template <Sample T>
Status ProcessModuleHost<T>::prepare(const ProcessModuleOptions& options) noexcept {
    std::size_t inputChannels = 0, outputChannels = 0;
    if (!ProcessSpec{options.sampleRate, options.maxBlockFrames, 1}.isValid() ||
        options.maxBlockFrames > 1048576 || options.latencyFrames > 1048576 ||
        options.fadeFrames > 1048576 || options.maximumStateBytes > 16777216 ||
        static_cast<unsigned>(options.quality) > static_cast<unsigned>(QualityProfile::offline) ||
        !validPorts(options.inputs, inputChannels) || !validPorts(options.outputs, outputChannels))
        return Status::invalid_spec;
    try {
        auto next = std::make_unique<State>();
        next->options = options;
        next->scratch.resize(options.maximumStateBytes);
        next->inputs.resize(options.inputs.size());
        next->outgoingPorts.resize(options.outputs.size());
        auto status = Status::ok;
        std::size_t widest = 0;
        for (const auto& port : options.inputs)
            widest = std::max(widest, port.channels);
        if (widest)
            status = next->silence.resize(widest, options.maxBlockFrames);
        if (status == Status::ok && outputChannels)
            status = next->outgoing.resize(outputChannels, options.maxBlockFrames);
        for (auto& delay : next->delays)
            if (status == Status::ok && outputChannels && options.latencyFrames)
                status = delay.ring.resize(outputChannels, options.latencyFrames);
        if (status == Status::ok)
            status = next->versions.prepare(options.versions);
        if (status == Status::ok)
            state_.swap(next);
        return status;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    } catch (const std::length_error&) {
        return Status::invalid_spec;
    }
}
template <Sample T>
Status ProcessModuleHost<T>::publish(const ProcessModule<T>& module,
                                     std::uint64_t revision) noexcept {
    if (!state_)
        return Status::not_prepared;
    const auto& s = *state_;
    if (!module.process || !module.state.valid() || module.state.bytes > s.scratch.size())
        return Status::invalid_argument;
    if (!std::ranges::equal(module.inputs, s.options.inputs) ||
        !std::ranges::equal(module.outputs, s.options.outputs))
        return Status::channel_mismatch;
    if (module.timing.latencyFrames > s.options.latencyFrames)
        return Status::block_too_large;
    return state_->versions.publish(module, revision);
}
template <Sample T> std::size_t ProcessModuleHost<T>::collect() noexcept {
    return state_ ? state_->versions.collect() : 0;
}
template <Sample T> std::uint64_t ProcessModuleHost<T>::activeRevision() const noexcept {
    const auto slot = state_ ? state_->published.load(std::memory_order_acquire) : -1;
    return slot < 0 ? 0 : state_->versions.revision(slot);
}
template <Sample T> DspTiming ProcessModuleHost<T>::timing() const noexcept {
    if (!state_)
        return {};
    const auto slot = state_->published.load(std::memory_order_acquire);
    return {state_->options.latencyFrames,
            slot < 0 ? 0 : state_->versions.module(slot).timing.tailFrames};
}
template <Sample T> bool ProcessModuleHost<T>::fading() const noexcept {
    return state_ && state_->previous >= 0;
}
template <Sample T> Status ProcessModuleHost<T>::process(const ProcessView<T>& view) noexcept {
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    const std::size_t frames = view.frames;
    if (view.inputs.size() != s.inputs.size() || view.outputs.size() != s.outgoingPorts.size())
        return Status::channel_mismatch;
    if (frames > s.options.maxBlockFrames)
        return Status::block_too_large;
    for (std::size_t i = 0; i < view.inputs.size(); ++i) {
        const auto& input = view.inputs[i];
        if (!input.connected)
            continue;
        if (input.audio.channels() != s.options.inputs[i].channels)
            return Status::channel_mismatch;
        if (!input.audio.isValid() || input.audio.frames() != frames)
            return Status::invalid_argument;
    }
    for (std::size_t i = 0; i < view.outputs.size(); ++i) {
        const auto& output = view.outputs[i];
        if (output.audio.channels() != s.options.outputs[i].channels)
            return Status::channel_mismatch;
        if (!output.audio.isValid() || output.audio.frames() != frames)
            return Status::invalid_argument;
    }
    if (!frames)
        return Status::ok;
    s.swap();
    if (s.active < 0) {
        for (auto& output : view.outputs) {
            for (std::size_t ch = 0; ch < output.audio.channels(); ++ch)
                std::fill_n(output.audio.channel(ch).begin(), frames, T{});
            output.silent = true;
        }
        return Status::not_prepared;
    }
    auto now = view;
    now.quality = s.options.quality;
    for (std::size_t i = 0; i < view.inputs.size(); ++i) {
        s.inputs[i] = view.inputs[i];
        if (!view.inputs[i].connected)
            s.inputs[i] = {AudioBlock<const T>(AudioBlock<T>(s.silence.block().channelData(),
                                                             s.options.inputs[i].channels, frames)),
                           false, true};
    }
    now.inputs = s.inputs;
    // The old version reads the inputs first: the outputs may be the same memory.
    if (s.previous >= 0) {
        auto old = now;
        old.events = {};
        old.router = nullptr;
        old.commands = nullptr;
        std::size_t channel = 0;
        for (std::size_t i = 0; i < s.outgoingPorts.size(); ++i) {
            const auto channels = s.options.outputs[i].channels;
            s.outgoingPorts[i].audio =
                AudioBlock<T>(s.outgoing.block().channelData() + channel, channels, frames);
            channel += channels;
        }
        old.outputs = s.outgoingPorts;
        if (s.run(s.previous, 1 - s.line, old) != Status::ok)
            s.endFade(); // Nothing usable to fade from: the new version takes over at once.
    }
    const auto status = s.run(s.active, s.line, now);
    if (s.previous < 0)
        return status;
    if (status == Status::ok)
        s.mix(now.outputs, frames);
    s.elapsed += frames;
    if (s.elapsed >= s.options.latencyFrames + s.options.fadeFrames)
        s.endFade();
    return status;
}
template class ProcessModuleHost<float>;
template class ProcessModuleHost<double>;
} // namespace cyaudio
