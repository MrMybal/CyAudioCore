#include "cyaudio/synthesis/VoiceModule.h"
#include <algorithm>
#include <stdexcept>
#include <utility>
#include <vector>
namespace cyaudio {
template <Sample T> struct VoiceModuleHost<T>::State {
    struct Voice {
        SynthVoiceInfo info;
        int slot = -1; // Version that started it, -1 when nothing renders it.
        bool fading = false;
        std::size_t faded = 0;
    };
    struct Version {
        std::size_t voices = 0;
        std::uint64_t age = 0; // Frames since a newer version replaced it.
    };
    VoiceModuleOptions options;
    ModuleExchange<VoiceModule<T>> versions;
    std::vector<std::byte> scratch;
    std::vector<Voice> voices;
    std::array<Version, ModuleExchange<VoiceModule<T>>::maximumVersions> use{};
    int active = -1;
    std::atomic<int> published{-1};
    ~State() { // Audio idle: voices still sounding get their stop before their version goes.
        for (auto& v : voices)
            detach(v);
    }
    Version& used(int slot) noexcept {
        return use[static_cast<std::size_t>(slot)];
    }
    void attach(Voice& v, int slot) noexcept {
        v.slot = slot;
        v.fading = false;
        v.faded = 0;
        ++used(slot).voices;
    }
    // The version learns that the voice is over, then leaves with its last voice.
    void detach(Voice& v) noexcept {
        const auto slot = std::exchange(v.slot, -1);
        if (slot < 0)
            return;
        const auto& m = versions.module(slot);
        if (m.stop)
            m.stop(m.context, v.info);
        if (!--used(slot).voices && slot != active)
            versions.retire(slot);
    }
    void swap() noexcept {
        const auto next = versions.take();
        if (next < 0)
            return;
        const auto old = std::exchange(active, next);
        used(next) = {};
        published.store(next, std::memory_order_release);
        const auto& to = versions.module(next);
        if (old >= 0 && !used(old).voices)
            versions.retire(old);
        for (auto& v : voices) {
            if (v.slot < 0 || v.fading)
                continue;
            const auto& from = versions.module(v.slot);
            const std::span<std::byte> bytes(scratch.data(), from.state.bytes);
            if (from.state.compatible(to.state) &&
                from.state.save(from.context, v.info.index, bytes) &&
                to.state.load(to.context, v.info.index, bytes)) {
                detach(v);
                attach(v, next);
            }
        }
    }
    Status render(Voice& v, const SynthVoiceInfo& info, AudioBlock<T> block) noexcept {
        v.info = info;
        if (v.slot < 0)
            return Status::ok; // The synthesizer cleared the block.
        const auto& m = versions.module(v.slot);
        const auto status = m.render(
            m.context, info, AudioBlock<T>(block.channelData(), m.channels, block.frames()));
        if (status != Status::ok)
            return status;
        if (m.channels < block.channels())
            std::copy_n(block.channel(0).begin(), block.frames(), block.channel(1).begin());
        if (v.fading) {
            const auto total = static_cast<double>(options.fadeFrames + 1);
            for (std::size_t ch = 0; ch < block.channels(); ++ch) {
                auto signal = block.channel(ch);
                for (std::size_t i = 0; i < signal.size(); ++i) {
                    const auto position = v.faded + i + 1;
                    signal[i] *= position > options.fadeFrames
                                     ? T{}
                                     : static_cast<T>(1 - static_cast<double>(position) / total);
                }
            }
            v.faded += block.frames();
            if (v.faded >= options.fadeFrames)
                detach(v);
        }
        return Status::ok;
    }
};
template <Sample T> VoiceModuleHost<T>::VoiceModuleHost() = default;
template <Sample T> VoiceModuleHost<T>::~VoiceModuleHost() = default;
template <Sample T> Status VoiceModuleHost<T>::prepare(const VoiceModuleOptions& options) noexcept {
    if (!options.voices || options.voices > 1024 || !options.channels || options.channels > 2 ||
        options.maximumStateBytes > 16777216 || options.fadeFrames > 1048576)
        return Status::invalid_spec;
    try {
        auto next = std::make_unique<State>();
        next->options = options;
        next->scratch.resize(options.maximumStateBytes);
        next->voices.resize(options.voices);
        const auto status = next->versions.prepare(options.versions);
        if (status == Status::ok)
            state_.swap(next);
        return status;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    }
}
template <Sample T> SynthVoiceRenderer<T> VoiceModuleHost<T>::renderer() noexcept {
    SynthVoiceRenderer<T> result;
    result.context = this;
    result.channels = state_ ? state_->options.channels : 1;
    result.start = [](void* self, const SynthVoiceInfo& info) noexcept {
        auto* s = static_cast<VoiceModuleHost*>(self)->state_.get();
        if (!s || info.index >= s->voices.size())
            return;
        auto& v = s->voices[info.index];
        s->detach(v);
        v.info = info;
        if (s->active < 0)
            return;
        s->attach(v, s->active);
        const auto& m = s->versions.module(s->active);
        if (m.start)
            m.start(m.context, info);
    };
    result.stop = [](void* self, const SynthVoiceInfo& info) noexcept {
        auto* s = static_cast<VoiceModuleHost*>(self)->state_.get();
        if (!s || info.index >= s->voices.size())
            return;
        auto& v = s->voices[info.index];
        v.info = info;
        s->detach(v);
    };
    result.render = [](void* self, const SynthVoiceInfo& info, AudioBlock<T> block) noexcept {
        auto* s = static_cast<VoiceModuleHost*>(self)->state_.get();
        if (!s)
            return Status::not_prepared;
        if (info.index >= s->voices.size())
            return Status::invalid_argument;
        if (block.channels() != s->options.channels)
            return Status::channel_mismatch;
        return s->render(s->voices[info.index], info, block);
    };
    return result;
}
template <Sample T>
Status VoiceModuleHost<T>::publish(const VoiceModule<T>& module, std::uint64_t revision) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (!module.render || !module.channels || module.channels > 2 ||
        module.voices < state_->options.voices || !module.state.valid() ||
        module.state.bytes > state_->scratch.size())
        return Status::invalid_argument;
    if (module.channels > state_->options.channels)
        return Status::channel_mismatch;
    return state_->versions.publish(module, revision);
}
template <Sample T> std::size_t VoiceModuleHost<T>::collect() noexcept {
    return state_ ? state_->versions.collect() : 0;
}
template <Sample T> std::uint64_t VoiceModuleHost<T>::activeRevision() const noexcept {
    const auto slot = state_ ? state_->published.load(std::memory_order_acquire) : -1;
    return slot < 0 ? 0 : state_->versions.revision(slot);
}
template <Sample T> void VoiceModuleHost<T>::beginBlock(std::uint32_t frames) noexcept {
    if (!state_)
        return;
    auto& s = *state_;
    s.swap();
    const auto limit = s.options.endingFrames;
    if (limit)
        for (auto& v : s.voices)
            if (v.slot >= 0 && v.slot != s.active && !v.fading && s.used(v.slot).age >= limit) {
                if (s.options.fadeFrames)
                    v.fading = true;
                else
                    s.detach(v);
            }
    for (std::size_t slot = 0; slot < s.use.size(); ++slot)
        if (static_cast<int>(slot) != s.active)
            s.use[slot].age += frames;
}
template <Sample T> std::size_t VoiceModuleHost<T>::endingVoices() const noexcept {
    return !state_ ? 0
                   : static_cast<std::size_t>(std::count_if(
                         state_->voices.begin(), state_->voices.end(),
                         [&](const auto& v) { return v.slot >= 0 && v.slot != state_->active; }));
}
template class VoiceModuleHost<float>;
template class VoiceModuleHost<double>;
} // namespace cyaudio
