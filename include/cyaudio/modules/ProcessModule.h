#pragma once
#include "cyaudio/modules/EventChain.h"
#include "cyaudio/modules/ModuleExchange.h"
#include <memory>
namespace cyaudio {
// A block of audio and events for one module. input may have no channel, and may be the same
// memory as output, channel for channel.
template <Sample T> struct ProcessView : EventContext {
    std::span<const ProcessEvent> events;
    AudioBlock<const T> input;
    AudioBlock<T> output;
};
// Prepared version of an effect or of a whole instrument.
template <Sample T> struct ProcessModule {
    void* context = nullptr;
    Status (*process)(void*, const ProcessView<T>&) noexcept = nullptr;
    ModuleState state{};
    void (*destroy)(void*) noexcept = nullptr; // Control thread, exactly once.
};
// Replaces a module between two blocks with a linear audio fade of fadeFrames, 0 for a cut.
// While it fades out, the old version gets the same audio input and timeline but no event, no
// router and no commands: only sound is mixed, nothing else can be produced twice. The next
// version waits for the end of the fade, so at most two run at once.
template <Sample T> class ProcessModuleHost {
  public:
    ProcessModuleHost();
    ~ProcessModuleHost(); // Audio idle.
    ProcessModuleHost(ProcessModuleHost&&) = delete;
    ProcessModuleHost& operator=(ProcessModuleHost&&) = delete;
    // spec.channels is the output channel count.
    Status prepare(const ProcessSpec&, std::size_t fadeFrames = 256, std::size_t versions = 4,
                   std::size_t maximumStateBytes = 4096) noexcept;
    // Control thread, see ModuleExchange.
    Status publish(const ProcessModule<T>&, std::uint64_t revision) noexcept;
    std::size_t collect() noexcept;
    [[nodiscard]] std::uint64_t activeRevision() const noexcept; // Control thread; 0: none.
    // Audio thread. not_prepared, with a silent output, while no version was ever published. An
    // error of the active version is returned as is.
    Status process(const ProcessView<T>&) noexcept;
    [[nodiscard]] bool fading() const noexcept; // Audio thread.

  private:
    struct State;
    std::unique_ptr<State> state_;
};
extern template class ProcessModuleHost<float>;
extern template class ProcessModuleHost<double>;
} // namespace cyaudio
