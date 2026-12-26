#pragma once
#include "cyaudio/core/DspTypes.h"
#include "cyaudio/midi/ProcessEvent.h"
#include <memory>
namespace cyaudio {
struct EventRouterOptions {
    std::size_t destinations = 2; // Logical outputs, up to 64. The host maps them to tracks.
    std::size_t ports = 8;        // Input ports, numbered as in EventSource.
    std::size_t heldNotes = 256;  // Attacks remembered at once, one per destination reached.
    std::size_t heldPedals = 64;
    // Per destination and block. Room for every release still owed is added to this.
    std::size_t eventsPerBlock = 1024, bytesPerBlock = 65536;
};
struct EventRouterCounters {
    std::uint32_t refusedAttacks = 0;    // Not emitted and not remembered: nothing to release.
    std::uint32_t refusedEvents = 0;     // Other events that found the output full.
    std::uint32_t staleEvents = 0;       // From a replaced connection, or outside the block.
    std::uint32_t unmatchedReleases = 0; // Key up of an attack that emitted nothing.
};
// Remembers what each key, pad or pedal really emitted, so that its release reaches the same
// notes on the same destinations even if the rule, the split, the transposition or the program
// changed meanwhile. It outlives the rules that use it.
//
// One audio owner. Each block: begin, then for each input admit and, when it returns true, the
// rule. prepare allocates; nothing else does. A search visits the remembered notes, so an event
// costs at most heldNotes + heldPedals steps, and the release of a whole source their square.
//
// Several keys may reach one note of a destination. It is struck again (off, then on) at each
// attack and stops with the last key, whatever the sources. Outputs that carry a noteId are
// separate notes. A repeated key without identity is released oldest attack first. Lifting a
// key only ends the key: the destination applies its own pedal and envelope.
//
// A rule may date an output later in the block than its input. An event that ends or repeats the
// same note or pedal is then moved to that date, never placed before it. Finding it visits the
// events already dated later, none in the usual case.
//
// An attack is accepted only with the room its release will need. A full output therefore drops
// attacks and ordinary events, counts them, and never leaves a note or a pedal down.
class EventRouter {
  public:
    EventRouter();
    ~EventRouter();
    EventRouter(EventRouter&&) noexcept;
    EventRouter& operator=(EventRouter&&) noexcept;
    // Forgets what is held: call releaseAll and render that block first.
    Status prepare(const EventRouterOptions& = {}) noexcept;
    void begin(std::uint32_t frames) noexcept; // Empties the outputs, keeps what is held.
    // To call once for every input, real or made up by a rule, in frame order. False when there
    // is nothing left to handle: event of an old generation, outside the block or on an unknown
    // port, or sourceReleased. A newer generation releases what its port held. A pedal going up
    // and a channel mode message release what this source held, wherever it went.
    bool admit(const ProcessEvent& input) noexcept;
    // Emits output to one destination; call again for each other one. The input is the event
    // last admitted. An attack needs an input that is itself a press (key or control), which
    // will release it. Raw releases are refused with invalid_argument: use release. A pedal up
    // or a channel mode message is withheld while another source still holds the same channel.
    Status send(std::size_t destination, const ProcessEvent& input,
                const ProcessEvent& output) noexcept;
    Status send(std::size_t destination, const ProcessEvent& input) noexcept {
        return send(destination, input, input);
    }
    // Ends what the oldest matching press emitted, at input.frame and with its release velocity.
    // input is a key up, a choke or a control release. Ok when that press emitted nothing.
    Status release(const ProcessEvent& input) noexcept;
    // Sends an expression aimed at one key (polyphonic pressure, per-note bend or controller,
    // noteExpression) to the notes that key emitted, with their own key and channel.
    Status follow(const ProcessEvent& input) noexcept;
    void releaseSource(std::size_t port, std::uint32_t frame = 0) noexcept;
    void releaseAll(std::uint32_t frame = 0) noexcept; // Stop, bypass, end of an offline render.
    [[nodiscard]] const ProcessEventBuffer& output(std::size_t destination) const noexcept;
    [[nodiscard]] std::size_t destinations() const noexcept;
    [[nodiscard]] std::size_t heldNotes() const noexcept;
    [[nodiscard]] std::size_t heldPedals() const noexcept;
    [[nodiscard]] EventRouterCounters counters() const noexcept; // Any thread; values may wrap.

  private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace cyaudio
