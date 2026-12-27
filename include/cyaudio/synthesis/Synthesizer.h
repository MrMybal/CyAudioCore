#pragma once
#include "cyaudio/core/AudioPort.h"
#include "cyaudio/core/DspTypes.h"
#include "cydsp/core/AudioBuffer.h"
#include "cydsp/core/Cpu.h"
#include "cydsp/synthesis/SampleData.h"
#include "cyaudio/midi/Mpe.h"
#include "cyaudio/midi/ProcessEvent.h"
#include "cyaudio/midi/Ump.h"
#include "cydsp/processors/Generators.h"
#include "cydsp/synthesis/Wavetable.h"
#include <memory>
#include <optional>
namespace cyaudio {
struct SynthVoiceInfo {
    std::size_t index = 0;
    std::uint64_t id = 0;
    unsigned group = 0, channel = 1, note = 60;
    double frequency = 440, velocity = 0, pressure = 0, timbre = .5;
    bool active = false, releasing = false;
    std::int32_t noteId = -1; // Identity of a noteOn event, -1 when it has none.
};
struct SynthParameters {
    AdsrParameters envelope{};
    Waveform waveform = Waveform::sine;
    double gain = .2, pan = 0, pressureToGain = 0;
    std::size_t stealFadeFrames = 32;
    SampleInterpolation sampleInterpolation = SampleInterpolation::bandLimited;
};
Status validateSynthParameters(const SynthParameters&) noexcept;
// Bare signal of a voice. The synthesizer then applies, to every channel alike, the envelope,
// velocity, gain, pressure, volume and steal fade, and last the pan: a constant-power law whose
// two gains act as a balance on a stereo voice, whose channels are never mixed together.
// The block is cleared before each call. MIDI, event and block boundaries split the calls.
template <Sample T> struct SynthVoiceRenderer {
    void* context = nullptr;
    void (*start)(void*, const SynthVoiceInfo&) noexcept = nullptr;
    void (*stop)(void*, const SynthVoiceInfo&) noexcept = nullptr;
    Status (*render)(void*, const SynthVoiceInfo&, AudioBlock<T>) noexcept = nullptr;
    std::size_t channels = 1; // Channels of the block; 2 needs a stereo synthesizer.
};
// Prepared polyphonic oscillator/sampler/custom voices, sample-accurate MIDI1/MPE/UMP events.
template <Sample T> class Synthesizer {
  public:
    Synthesizer();
    ~Synthesizer();
    Synthesizer(Synthesizer&&) noexcept;
    Synthesizer& operator=(Synthesizer&&) noexcept;
    Status prepare(const ProcessSpec&, std::size_t voices = 64,
                   CpuBackend = CpuBackend::automatic) noexcept;
    Status setParameters(const SynthParameters&) noexcept;
    // A prepared synthesizer starts as an MPE lower zone with 15 member channels:
    // channel 1 is the manager and its bend, volume and pan apply to every voice.
    // Call setMpeZones(0, 0) for conventional independent MIDI channels.
    Status setMpeZones(unsigned lowerMembers, unsigned upperMembers) noexcept;
    // Configuration and sample lifetime are control-thread responsibilities; voices must be idle.
    // The format of the sample, or channelFormatFor its count, and channelFormatFor the output give
    // the conversion between them, as in ReadAheadOptions. With discrete, channels keep their
    // number. channel_mismatch: a format with another count.
    Status setSample(const SampleData<T>*, std::optional<ChannelFormat> = {}) noexcept;
    // To change what voices play while they sound, install a VoiceModuleHost once.
    // channel_mismatch: a stereo renderer when the output is not stereo.
    Status setRenderer(SynthVoiceRenderer<T>) noexcept;
    Status setWavetable(const Wavetable<T>*) noexcept;
    Status process(AudioBlock<T>, const MidiBuffer* midi = nullptr, const UmpBuffer* ump = nullptr,
                   bool add = false) noexcept;
    // Same render from typed events, in frame order. Uses midi1 (as group 0), ump and note
    // kinds; the others are ignored. Notes with an identity play on independent channels, follow
    // the controllers of the MIDI 2 protocol, and read tuning, brightness and pressure.
    Status processEvents(AudioBlock<T>, std::span<const ProcessEvent>, bool add = false) noexcept;
    void reset() noexcept;
    [[nodiscard]] std::size_t activeVoices() const noexcept;
    [[nodiscard]] std::uint64_t stolenVoices() const noexcept;
    [[nodiscard]] CpuBackend backend() const noexcept;
    [[nodiscard]] SynthVoiceInfo voice(std::size_t) const noexcept;

  private:
    struct State;
    std::unique_ptr<State> state_;
};
extern template class Synthesizer<float>;
extern template class Synthesizer<double>;
} // namespace cyaudio
