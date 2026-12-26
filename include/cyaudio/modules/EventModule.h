#pragma once
#include "cyaudio/modules/EventChain.h"
#include "cyaudio/modules/ModuleExchange.h"
#include <memory>
namespace cyaudio {
// Prepared version of an event rule: a note effect or a controller script.
struct EventModule {
    void* context = nullptr;
    void (*begin)(void*, EventContext&) noexcept = nullptr;
    EventClaim (*event)(void*, const ProcessEvent&, EventContext&) noexcept = nullptr;
    ModuleState state{};
    void (*destroy)(void*) noexcept = nullptr; // Control thread, exactly once.
};
// Replaces a rule between two blocks. Each event goes to exactly one version, and the notes in
// progress belong to the EventRouter: the old version leaves at once and nothing is emitted
// twice or forgotten. A compatible state is copied; otherwise the new version starts as prepared.
class EventModuleHost {
  public:
    EventModuleHost();
    ~EventModuleHost(); // Audio idle.
    EventModuleHost(EventModuleHost&&) = delete;
    EventModuleHost& operator=(EventModuleHost&&) = delete;
    Status prepare(std::size_t versions = 4, std::size_t maximumStateBytes = 4096) noexcept;
    // Installed once in an EventChain. Passes every event while no version is active.
    [[nodiscard]] EventPath path() noexcept;
    // Control thread, see ModuleExchange. invalid_argument: no event function, or a state larger
    // than prepared.
    Status publish(const EventModule&, std::uint64_t revision) noexcept;
    std::size_t collect() noexcept;
    [[nodiscard]] std::uint64_t activeRevision() const noexcept; // Control thread; 0: none.

  private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace cyaudio
