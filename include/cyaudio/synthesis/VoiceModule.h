#pragma once
#include "cyaudio/modules/ModuleExchange.h"
#include "cyaudio/synthesis/Synthesizer.h"
#include <memory>
namespace cyaudio {
// Prepared version of a voice program. It renders the bare signal of each voice, exactly as
// SynthVoiceRenderer: the synthesizer alone applies the envelope, velocity, gain and pan. Each
// start or successful state.load is followed by exactly one stop for that voice number, at the
// latest when the host is destroyed.
template <Sample T> struct VoiceModule {
    void* context = nullptr;
    void (*start)(void*, const SynthVoiceInfo&) noexcept = nullptr;
    void (*stop)(void*, const SynthVoiceInfo&) noexcept = nullptr;
    Status (*render)(void*, const SynthVoiceInfo&, AudioBlock<T>) noexcept = nullptr;
    std::size_t channels = 1; // 1, or 2 when the host is stereo.
    std::size_t voices = 0;   // Voice numbers it is prepared for; at least those of the host.
    ModuleState state{};      // State of one voice; instance is the voice number.
    void (*destroy)(void*) noexcept = nullptr; // Control thread, exactly once.
};
struct VoiceModuleOptions {
    std::size_t voices = 64;  // At least the voices of the synthesizer.
    std::size_t channels = 1; // 2 for stereo voices; mono versions are then duplicated.
    std::size_t versions = 4; // Alive at once: active, waiting and ending ones.
    std::size_t maximumStateBytes = 1024;
    std::uint64_t endingFrames = 0; // Longest life of an old version, 0 without a limit.
    std::size_t fadeFrames = 256;   // End of the voices that reach this limit.
};
// Intermediate renderer installed once in a Synthesizer, whose voices may then change program
// while they sound. Synthesizer::setRenderer keeps refusing a change with active voices.
//
// beginBlock, called before Synthesizer::process, adopts the newest version. Voices whose state
// is compatible move to it at once and go on without a break. The others stay on the version
// that started them until they end, and new attacks use the new one. An old version leaves with
// its last voice; past endingFrames its voices fade out and stay silent until the key is lifted.
template <Sample T> class VoiceModuleHost {
  public:
    VoiceModuleHost();
    ~VoiceModuleHost(); // Audio idle, and the synthesizer no longer uses renderer().
    VoiceModuleHost(VoiceModuleHost&&) = delete;
    VoiceModuleHost& operator=(VoiceModuleHost&&) = delete;
    Status prepare(const VoiceModuleOptions& = {}) noexcept;
    // Borrows this host. Voices are silent until a first version is adopted.
    [[nodiscard]] SynthVoiceRenderer<T> renderer() noexcept;
    // Control thread, see ModuleExchange. channel_mismatch: stereo version in a mono host.
    // invalid_argument: no render function, too few voices, or a state larger than prepared.
    Status publish(const VoiceModule<T>&, std::uint64_t revision) noexcept;
    std::size_t collect() noexcept;
    [[nodiscard]] std::uint64_t activeRevision() const noexcept; // Control thread; 0: none.
    // Audio thread.
    void beginBlock(std::uint32_t frames) noexcept;
    [[nodiscard]] std::size_t endingVoices() const noexcept; // Still on an older version.

  private:
    struct State;
    std::unique_ptr<State> state_;
};
extern template class VoiceModuleHost<float>;
extern template class VoiceModuleHost<double>;
} // namespace cyaudio
