#pragma once
#include "cyaudio/control/Control.h"
#include "cyaudio/core/DspTypes.h"
#include "cyaudio/midi/EventRouter.h"
#include "cyaudio/sources/ProcessTimeline.h"
#include <memory>
#include <span>
namespace cyaudio {
// One block as seen by an event rule or a processing module, whatever the plug-in format or the
// device behind it. Everything is borrowed until the call returns. The pointers may be null:
// a module being faded out gets neither router nor commands, so it cannot emit anything twice.
struct EventContext {
    std::uint32_t frames = 0;
    double sampleRate = 48000;
    std::uint64_t renderFrame = 0;            // Absolute frame of offset 0.
    std::span<const ProcessSegment> timeline; // Project position; empty without a transport.
    EventRouter* router = nullptr;            // Notes and events to destinations.
    ControlOutbox* commands = nullptr;        // Commands to the host.
};
enum class EventClaim : std::uint8_t { passed, claimed };
// One way to handle events: a learnt mapping, a script, the usual routing of the track.
struct EventPath {
    void* context = nullptr;
    void (*begin)(void*, EventContext&) noexcept = nullptr; // Optional, once before the events.
    // claimed: nobody else sees the event. sourceReleased is shown to every path, for the state
    // they keep about that port; its result is ignored.
    EventClaim (*event)(void*, const ProcessEvent&, EventContext&) noexcept = nullptr;
};
// Offers each event to the paths in the order chosen by the host until one claims it. The path
// that claimed a press (key, pad or control) also gets the expressions and the release of that
// press, alone, even if the order or the rules changed in between. Put the usual routing last,
// so that it receives whatever the others passed.
//
// One audio owner. With a router in the context, inputs are admitted first and events it refuses
// are not offered. process flushes the commands of the context at the end of the block.
class EventChain {
  public:
    EventChain();
    ~EventChain();
    EventChain(EventChain&&) noexcept;
    EventChain& operator=(EventChain&&) noexcept;
    Status prepare(std::span<const EventPath>, std::size_t heldPresses = 256) noexcept;
    // Path numbers of prepare, first served first; a path left out is disabled but still gets
    // the releases it is owed. Between blocks, no allocation.
    Status setOrder(std::span<const std::uint8_t>) noexcept;
    // Events in frame order, all of them inside the block. update_queue_full: too many presses
    // are held at once, so some were offered to no one.
    Status process(std::span<const ProcessEvent>, EventContext&) noexcept;
    void reset() noexcept; // Forgets the claims; the router keeps its own notes.
    [[nodiscard]] std::uint32_t unclaimed() const noexcept; // Any thread; may wrap.

  private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace cyaudio
