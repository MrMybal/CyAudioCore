#pragma once
#include "cyaudio/core/DspTypes.h"
#include "cyaudio/midi/Midi.h"
#include "cyaudio/midi/Ump.h"
#include <cstdint>
#include <span>
#include <vector>
namespace cyaudio {
// Input port chosen by the host and the generation of its connection. The generation changes
// at each reconnection, so an event of an older connection can be recognised.
struct EventSource {
    std::uint16_t port = 0;
    std::uint32_t generation = 0;
    friend bool operator==(const EventSource&, const EventSource&) = default;
};
enum class ProcessEventKind : std::uint8_t {
    midi1, // One short message in midi.
    sysex, // One complete message, F0 to F7, in sysex.
    ump,   // One packet in packet, with its own protocol, group and precision.
    // Notes that carry an identity, as plug-in formats do: group, channel, key, noteId, value.
    noteOn,
    noteOff,
    noteChoke,           // Immediate stop.
    noteEnd,             // The voice has really stopped, unlike noteOff which only lifts the key.
    noteExpression,      // id is a NoteExpression.
    parameterValue,      // Sets the value, which is what a project saves.
    parameterModulation, // Offset added to that value until the next one. Never saved.
    control, // Value already decoded by the host (OSC, tablet, virtual control): id, value,
             // gesture.
    // The connection was lost, replaced or could not keep a release: everything that its port
    // still holds must be released. source.generation is the generation from now on.
    sourceReleased
};
// Same numbers as the plug-in note expressions. The units are those of CLAP.
enum class NoteExpression : std::uint32_t {
    volume,
    pan,
    tuning, // Semitones.
    vibrato,
    expression,
    brightness, // 0..1.
    pressure    // 0..1.
};
// A continuous value may be replaced by a newer one. A press or a release never is.
enum class ControlGesture : std::uint8_t { value, press, release };
struct ProcessEvent {
    std::uint32_t frame = 0; // Offset in [0, frames of the block[.
    ProcessEventKind kind = ProcessEventKind::midi1;
    ControlGesture gesture = ControlGesture::value;
    EventSource source;
    // Note kinds. Channels follow MIDI: 1..16, 0 when unspecified. A plug-in index is the
    // channel minus one, so 0 becomes the plug-in wildcard -1.
    std::uint8_t group = 0, channel = 0;
    std::int16_t key = -1;
    std::int32_t noteId = -1;
    std::uint32_t id = 0; // Parameter, note expression or control number resolved by the host.
    double value = 0;
    // Parameter kinds: frames to go in a straight line from the present value, or offset, to this
    // one, starting at frame. It may last several blocks; a later event takes over from where it
    // stands. 0: at once.
    std::uint32_t ramp = 0;
    ShortMidiMessage midi;
    UmpPacket packet;
    std::span<const std::uint8_t> sysex; // Borrowed; ProcessEventBuffer::add copies it.
    [[nodiscard]] bool valid() const noexcept;
};
// A complete MIDI 1 message, SysEx included. The result is not valid() if the bytes are not.
[[nodiscard]] ProcessEvent midiEvent(std::uint32_t frame, EventSource,
                                     std::span<const std::uint8_t>) noexcept;
[[nodiscard]] ProcessEvent umpEvent(std::uint32_t frame, EventSource, const UmpPacket&) noexcept;
[[nodiscard]] ProcessEvent controlEvent(std::uint32_t frame, EventSource, std::uint32_t control,
                                        double value,
                                        ControlGesture = ControlGesture::value) noexcept;

// What a key does, whatever the protocol. In MIDI 1, also inside UMP, a Note On of velocity
// zero is a release (velocity 64); in the MIDI 2 protocol it is a very soft attack.
enum class NoteAction : std::uint8_t { none, press, release, choke };
struct NoteAddress {
    std::uint8_t group = 0, channel = 0; // MIDI 1 bytes belong to group 0. Channel 0: any.
    std::int16_t key = -1;               // -1: any, only for note kinds that rely on noteId.
    std::int32_t noteId = -1;
    friend bool operator==(const NoteAddress&, const NoteAddress&) = default;
};
struct NoteGesture {
    NoteAction action = NoteAction::none;
    NoteAddress note;
    double velocity = 0; // 0..1 with the precision of the message, not reduced to 7 bits.
};
[[nodiscard]] NoteGesture noteGesture(const ProcessEvent&) noexcept;
// Address of a note or of an expression aimed at one note: polyphonic pressure, per-note
// controllers, per-note bend and management, noteExpression. False for anything else.
[[nodiscard]] bool noteAddress(const ProcessEvent&, NoteAddress&) noexcept;
// Rewrites only the address. Velocity, attribute and value keep their exact bits; a MIDI 2
// pitch attribute moves with the key. On error the event is unchanged.
Status setNoteAddress(ProcessEvent&, const NoteAddress&) noexcept;
Status transposeNote(ProcessEvent&, int semitones) noexcept;

// Channel controller, 7 or 32 bits wide in the message, seen as 0..1.
struct ControllerChange {
    std::uint8_t group = 0, channel = 0, index = 0;
    double value = 0;
    bool down = false; // Upper half of the range: a pedal or a switch is on.
};
[[nodiscard]] bool controllerChange(const ProcessEvent&, ControllerChange&) noexcept;
// Pedals that a lost source could leave down: 64 sustain, 66 sostenuto, 67 soft, 69 hold 2.
[[nodiscard]] bool isPedal(unsigned controller) noexcept;
// True for whatever ends something: a note release or choke, a pedal going up, Reset All
// Controllers, All Notes/Sound Off and the other channel mode messages, a control release.
[[nodiscard]] bool isRelease(const ProcessEvent&) noexcept;

// Events of one block in frame order; equal frames keep the order of add. Prepared on a
// control thread, then add, reset and events neither allocate nor free. Adding an event before
// later ones moves those (bounded by the capacity). events() is valid until the next change.
class ProcessEventBuffer {
  public:
    ProcessEventBuffer() = default;
    ProcessEventBuffer(const ProcessEventBuffer&) = delete;
    ProcessEventBuffer& operator=(const ProcessEventBuffer&) = delete;
    ProcessEventBuffer(ProcessEventBuffer&&) noexcept;
    ProcessEventBuffer& operator=(ProcessEventBuffer&&) noexcept;
    Status prepare(std::size_t maximumEvents = 1024, std::size_t maximumBytes = 65536) noexcept;
    // update_queue_full: no room until reset. block_too_large: a SysEx that can never fit.
    Status add(const ProcessEvent&) noexcept;
    void reset() noexcept {
        count_ = used_ = 0;
    }
    [[nodiscard]] std::span<const ProcessEvent> events() const noexcept {
        return {events_.data(), count_};
    }
    [[nodiscard]] std::size_t size() const noexcept {
        return count_;
    }
    [[nodiscard]] std::size_t capacity() const noexcept {
        return events_.size();
    }

  private:
    void swap(ProcessEventBuffer&) noexcept;
    std::vector<ProcessEvent> events_;
    std::vector<std::uint8_t> bytes_;
    std::size_t count_ = 0, used_ = 0;
};
} // namespace cyaudio
