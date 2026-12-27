#pragma once
#include "cyaudio/core/AudioPort.h"
#include "cyaudio/modules/EventChain.h"
#include "cyaudio/modules/ModuleExchange.h"
#include <cydsp/control/Quality.h>
#include <limits>
#include <memory>
#include <vector>
namespace cyaudio {
using cydsp::DspTiming;
using cydsp::QualityProfile; // economy, realtimeHigh, offline.
// Value of DspTiming::tailFrames for a sound that never ends by itself.
inline constexpr std::size_t endlessTail = std::numeric_limits<std::size_t>::max();
// One input port during a block. A module always gets readable audio: silence, and not a null
// pointer, when nothing is connected.
template <Sample T> struct ProcessInput {
    AudioBlock<const T> audio;
    bool connected = true; // False: the host may leave audio empty.
    bool silent = false;   // Every sample of the block is zero, so work can be saved.
};
template <Sample T> struct ProcessOutput {
    AudioBlock<T> audio;
    // Set by the module when it wrote nothing but zeros. False when process is called.
    bool silent = false;
};
// A block of audio and events for one module: one entry for each port it announces, in the same
// order. An output may be the same memory as the input of the same index, channel for channel;
// no other overlap is allowed.
template <Sample T> struct ProcessView : EventContext {
    std::span<const ProcessEvent> events;
    std::span<const ProcessInput<T>> inputs;
    std::span<ProcessOutput<T>> outputs;
    QualityProfile quality = QualityProfile::realtimeHigh; // Set by ProcessModuleHost.
};
// Prepared version of an effect or of a whole instrument. The ports are borrowed from the
// context and, like the timing, never change once published.
template <Sample T> struct ProcessModule {
    void* context = nullptr;
    Status (*process)(void*, const ProcessView<T>&) noexcept = nullptr;
    std::span<const AudioPort> inputs, outputs;
    DspTiming timing{}; // Tail: frames after the end of the input, or endlessTail.
    ModuleState state{};
    void (*destroy)(void*) noexcept = nullptr; // Control thread, exactly once.
};
struct ProcessModuleOptions {
    double sampleRate = 48000;
    std::size_t maxBlockFrames = 512;
    std::vector<AudioPort> inputs, outputs; // Those that every version must announce.
    // Delay of the outputs, whatever the version: a faster one is delayed by the difference, so
    // that two versions stay aligned. It is the longest latency a version may announce.
    std::size_t latencyFrames = 0;
    std::size_t fadeFrames = 256; // 0 for a cut.
    std::size_t versions = 4;     // Alive at once, see ModuleExchange.
    std::size_t maximumStateBytes = 4096;
    // Given to the module with each block. A version whose latency depends on it is prepared for
    // the same profile before it is published.
    QualityProfile quality = QualityProfile::realtimeHigh;
};
// Replaces a module between two blocks with a linear audio fade. The new version gets the events
// from its first block. The old one goes on, with the same audio inputs and timeline but no
// event, no router and no commands: only sound is mixed, nothing else can be produced twice.
//
// The fade starts latencyFrames after the adoption: until then the new version has nothing to
// say about the past, and the old one still sounds alone. Both are always latencyFrames behind
// the input, so the same signal is neither doubled nor interrupted. The next version waits for
// the end of the fade: at most two run at once.
template <Sample T> class ProcessModuleHost {
  public:
    ProcessModuleHost();
    ~ProcessModuleHost(); // Audio idle.
    ProcessModuleHost(ProcessModuleHost&&) = delete;
    ProcessModuleHost& operator=(ProcessModuleHost&&) = delete;
    Status prepare(const ProcessModuleOptions&) noexcept;
    // Control thread, see ModuleExchange. The refused version stays with the caller:
    //   channel_mismatch  its ports are not those of the host: prepare another host;
    //   block_too_large   its latency exceeds latencyFrames: the fade could not align it;
    //   invalid_argument  no process function, or a state larger than prepared.
    Status publish(const ProcessModule<T>&, std::uint64_t revision) noexcept;
    std::size_t collect() noexcept;
    [[nodiscard]] std::uint64_t activeRevision() const noexcept; // Control thread; 0: none.
    // Control thread. The latency is that of the host and never changes; the tail is that of the
    // active version, counted from the end of this latency.
    [[nodiscard]] DspTiming timing() const noexcept;
    // Audio thread. One entry for each port of the host. not_prepared, with silent outputs, while
    // no version was ever published. An error of the active version is returned as is.
    Status process(const ProcessView<T>&) noexcept;
    [[nodiscard]] bool fading() const noexcept; // Audio thread; two versions are running.

  private:
    struct State;
    std::unique_ptr<State> state_;
};
extern template class ProcessModuleHost<float>;
extern template class ProcessModuleHost<double>;
} // namespace cyaudio
