#pragma once
#include "cyaudio/core/DspTypes.h"
#include "cyaudio/midi/ProcessEvent.h"
#include <memory>
namespace cyaudio {
// Origin of a change made by the application itself: mouse, automation, undo.
inline constexpr std::uint32_t hostOrigin = 0xffffffffu;
// A command for the host, or a state it reports back. Names, OSC addresses and tracks are
// resolved to numbers by the host, off the audio thread.
struct ControlChange {
    std::uint32_t target = 0, origin = hostOrigin; // origin: input port or feedback subscriber.
    ControlGesture gesture = ControlGesture::value;
    double value = 0;
    std::uint64_t renderFrame = 0; // Absolute frame of the cause when it comes from audio.
};
struct ControlOutboxOptions {
    std::size_t commands = 256; // Queue shared with the control thread.
    std::size_t reserved = 64;  // Part of it that only presses and releases may use.
    std::size_t targets = 64;   // Continuous targets waiting at once.
};
// Commands from one audio owner to one control thread. No allocation, wait or lock in post,
// flush and next. Continuous values wait for flush, where only the last one of each target
// leaves; a full queue keeps them for the next flush, so the final value always arrives.
// Presses and releases are never merged and leave at once, after the values posted before them
// unless those found the queue full.
class ControlOutbox {
  public:
    ControlOutbox();
    ~ControlOutbox();
    ControlOutbox(ControlOutbox&&) noexcept;
    ControlOutbox& operator=(ControlOutbox&&) noexcept;
    Status prepare(const ControlOutboxOptions& = {}) noexcept;
    // update_queue_full: the command is lost and counted.
    Status post(const ControlChange&) noexcept;
    void flush() noexcept;              // Once per block; EventChain does it.
    bool next(ControlChange&) noexcept; // Control thread.
    [[nodiscard]] std::uint32_t lost() const noexcept;

  private:
    struct State;
    std::unique_ptr<State> state_;
};
struct ControlFeedbackOptions {
    std::size_t subscribers = 8, targets = 256;
    std::size_t gestures = 64; // Presses and releases waiting at once, per subscriber.
};
// What each surface, tablet or window currently shows, and what it still has to be told. One
// control-thread owner, no hidden thread. Encoding to MIDI or OSC and sending belong to the host.
//
//   input from a subscriber -> accept -> host changes its state -> publish -> next -> send
//
// publish never returns a change to its origin, skips a subscriber that already shows the value
// and keeps only the last pending value of a target. Presses and releases are all delivered in
// order. accept refuses an input that only repeats what its subscriber shows, such as a
// motorised fader confirming its position: this is what stops loops between two surfaces. A host
// that clamps or refuses an accepted value publishes the real one with hostOrigin.
class ControlFeedback {
  public:
    ControlFeedback();
    ~ControlFeedback();
    ControlFeedback(ControlFeedback&&) noexcept;
    ControlFeedback& operator=(ControlFeedback&&) noexcept;
    Status prepare(const ControlFeedbackOptions& = {}) noexcept;
    // steps: resolution of the device for values in 0..1, 127 for a 7-bit controller. Two values
    // on the same step are the same for it. 0 compares exactly.
    Status subscribe(std::size_t subscriber, std::uint32_t target,
                     std::uint32_t steps = 0) noexcept;
    void disconnect(std::size_t subscriber) noexcept; // Forgets its targets and pending feedback.
    // False when the change must be ignored. An unknown origin or target is always accepted.
    [[nodiscard]] bool accept(const ControlChange&) noexcept;
    // The state of the host changed. update_queue_full: a gesture was lost for some subscriber.
    Status publish(const ControlChange&) noexcept;
    bool next(std::size_t subscriber, ControlChange&) noexcept;
    [[nodiscard]] std::uint32_t lost() const noexcept;

  private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace cyaudio
