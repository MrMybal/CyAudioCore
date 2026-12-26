#include "cyaudio/midi/ProcessEvent.h"
#include <algorithm>
#include <stdexcept>
#include <utility>
namespace cyaudio {
namespace {
// The MIDI 1 channel message carried by the event, as bytes or in a UMP of type 2.
bool midi1Message(const ProcessEvent& e, ShortMidiMessage& message, std::uint8_t& group) noexcept {
    if (e.kind == ProcessEventKind::midi1) {
        if (e.midi.size > e.midi.data.size())
            return false;
        message = e.midi;
        group = 0;
    } else if (e.kind == ProcessEventKind::ump && e.packet.type() == 2) {
        const auto word = e.packet.words[0];
        message.data = {static_cast<std::uint8_t>(word >> 16), static_cast<std::uint8_t>(word >> 8),
                        static_cast<std::uint8_t>(word)};
        message.size = (message.data[0] & 0xe0) == 0xc0 ? 2 : 3;
        group = static_cast<std::uint8_t>(e.packet.group());
    } else
        return false;
    const MidiMessageView view(message.bytes());
    return view.valid() && view.channel();
}
bool midi2Voice(const ProcessEvent& e) noexcept {
    return e.kind == ProcessEventKind::ump && e.packet.type() == 4;
}
bool noteKind(ProcessEventKind kind) noexcept {
    return kind >= ProcessEventKind::noteOn && kind <= ProcessEventKind::noteExpression;
}
} // namespace
bool ProcessEvent::valid() const noexcept {
    switch (kind) {
    case ProcessEventKind::midi1:
        return midi.size && midi.size <= midi.data.size() && midi.data[0] != 0xf0 &&
               MidiMessageView(midi.bytes()).valid();
    case ProcessEventKind::sysex:
        return !sysex.empty() && sysex[0] == 0xf0 && MidiMessageView(sysex).valid();
    case ProcessEventKind::ump:
        return packet.valid();
    case ProcessEventKind::noteOn:
        return group < 16 && channel >= 1 && channel <= 16 && key >= 0 && key <= 127 &&
               noteId >= -1 && value >= 0 && value <= 1;
    case ProcessEventKind::noteOff:
    case ProcessEventKind::noteChoke:
    case ProcessEventKind::noteEnd:
        return group < 16 && channel <= 16 && key >= -1 && key <= 127 && noteId >= -1 &&
               value >= 0 && value <= 1;
    case ProcessEventKind::noteExpression:
        return group < 16 && channel <= 16 && key >= -1 && key <= 127 && noteId >= -1 &&
               isFinite(value);
    case ProcessEventKind::parameterValue:
    case ProcessEventKind::parameterModulation:
        return isFinite(value);
    case ProcessEventKind::control:
        return isFinite(value) && gesture <= ControlGesture::release;
    case ProcessEventKind::sourceReleased:
        return true;
    }
    return false;
}
ProcessEvent midiEvent(std::uint32_t frame, EventSource source,
                       std::span<const std::uint8_t> bytes) noexcept {
    ProcessEvent e;
    e.frame = frame;
    e.source = source;
    if (!bytes.empty() && bytes[0] == 0xf0) {
        e.kind = ProcessEventKind::sysex;
        e.sysex = bytes;
    } else if (bytes.size() <= e.midi.data.size()) {
        std::copy(bytes.begin(), bytes.end(), e.midi.data.begin());
        e.midi.size = bytes.size();
    }
    return e;
}
ProcessEvent umpEvent(std::uint32_t frame, EventSource source, const UmpPacket& packet) noexcept {
    ProcessEvent e;
    e.frame = frame;
    e.source = source;
    e.kind = ProcessEventKind::ump;
    e.packet = packet;
    return e;
}
ProcessEvent controlEvent(std::uint32_t frame, EventSource source, std::uint32_t control,
                          double value, ControlGesture gesture) noexcept {
    ProcessEvent e;
    e.frame = frame;
    e.source = source;
    e.kind = ProcessEventKind::control;
    e.id = control;
    e.value = value;
    e.gesture = gesture;
    return e;
}
NoteGesture noteGesture(const ProcessEvent& e) noexcept {
    NoteGesture result;
    ShortMidiMessage message;
    std::uint8_t group = 0;
    if (midi1Message(e, message, group)) {
        const MidiMessageView view(message.bytes());
        if (view.noteOn() || view.noteOff()) {
            result.action = view.noteOn() ? NoteAction::press : NoteAction::release;
            result.note = {group, static_cast<std::uint8_t>(view.channel()),
                           static_cast<std::int16_t>(view.note()), -1};
            const bool implied = view.noteOff() && (message.data[0] & 0xf0) == 0x90;
            result.velocity = (implied ? 64 : message.data[2]) / 127.0;
        }
    } else if (midi2Voice(e) && (e.packet.status() == 8 || e.packet.status() == 9)) {
        result.action = e.packet.status() == 9 ? NoteAction::press : NoteAction::release;
        (void)noteAddress(e, result.note);
        result.velocity = static_cast<double>(e.packet.words[1] >> 16) / 65535;
    } else if (e.kind == ProcessEventKind::noteOn || e.kind == ProcessEventKind::noteOff ||
               e.kind == ProcessEventKind::noteChoke) {
        result.action = e.kind == ProcessEventKind::noteOn    ? NoteAction::press
                        : e.kind == ProcessEventKind::noteOff ? NoteAction::release
                                                              : NoteAction::choke;
        result.note = {e.group, e.channel, e.key, e.noteId};
        result.velocity = e.value;
    }
    return result;
}
bool noteAddress(const ProcessEvent& e, NoteAddress& note) noexcept {
    ShortMidiMessage message;
    std::uint8_t group = 0;
    if (midi1Message(e, message, group)) {
        const auto status = message.data[0] & 0xf0;
        if (status != 0x80 && status != 0x90 && status != 0xa0)
            return false;
        note = {group, static_cast<std::uint8_t>((message.data[0] & 15) + 1), message.data[1], -1};
        return true;
    }
    if (midi2Voice(e)) {
        const auto s = e.packet.status();
        if (s != 0 && s != 1 && s != 6 && s != 8 && s != 9 && s != 10 && s != 15)
            return false;
        note = {static_cast<std::uint8_t>(e.packet.group()),
                static_cast<std::uint8_t>(e.packet.channel()),
                static_cast<std::int16_t>((e.packet.words[0] >> 8) & 127), -1};
        return true;
    }
    if (!noteKind(e.kind))
        return false;
    note = {e.group, e.channel, e.key, e.noteId};
    return true;
}
Status setNoteAddress(ProcessEvent& e, const NoteAddress& note) noexcept {
    NoteAddress before;
    if (!noteAddress(e, before) || note.group > 15 || note.channel > 16 || note.key < -1 ||
        note.key > 127 || note.noteId < -1)
        return Status::invalid_argument;
    if (noteKind(e.kind)) {
        if (e.kind == ProcessEventKind::noteOn && (!note.channel || note.key < 0))
            return Status::invalid_argument;
        e.group = note.group;
        e.channel = note.channel;
        e.key = note.key;
        e.noteId = note.noteId;
        return Status::ok;
    }
    // Wire messages name one exact note and carry no host identity.
    if (!note.channel || note.key < 0 || note.noteId >= 0)
        return Status::invalid_argument;
    if (e.kind == ProcessEventKind::midi1) {
        if (note.group)
            return Status::invalid_argument;
        e.midi.data[0] = static_cast<std::uint8_t>((e.midi.data[0] & 0xf0) | (note.channel - 1));
        e.midi.data[1] = static_cast<std::uint8_t>(note.key);
        return Status::ok;
    }
    auto& words = e.packet.words;
    if (e.packet.type() == 4 && (e.packet.status() == 8 || e.packet.status() == 9) &&
        (words[0] & 255) == 3) { // Pitch 7.9 attribute: the sounding pitch follows the key.
        const auto pitch = static_cast<int>(words[1] & 0xffff) + (note.key - before.key) * 512;
        if (pitch < 0 || pitch > 0xffff)
            return Status::invalid_argument;
        words[1] = (words[1] & 0xffff0000u) | static_cast<std::uint32_t>(pitch);
    }
    words[0] = (words[0] & 0xf0f000ffu) | (static_cast<std::uint32_t>(note.group) << 24) |
               (static_cast<std::uint32_t>(note.channel - 1) << 16) |
               (static_cast<std::uint32_t>(note.key) << 8);
    return Status::ok;
}
Status transposeNote(ProcessEvent& e, int semitones) noexcept {
    NoteAddress note;
    if (!noteAddress(e, note) || note.key < 0 || semitones < -127 || semitones > 127 ||
        note.key + semitones < 0 || note.key + semitones > 127)
        return Status::invalid_argument;
    note.key = static_cast<std::int16_t>(note.key + semitones);
    return setNoteAddress(e, note);
}
bool controllerChange(const ProcessEvent& e, ControllerChange& change) noexcept {
    ShortMidiMessage message;
    std::uint8_t group = 0;
    if (midi1Message(e, message, group)) {
        if ((message.data[0] & 0xf0) != 0xb0)
            return false;
        change = {group, static_cast<std::uint8_t>((message.data[0] & 15) + 1), message.data[1],
                  message.data[2] / 127.0, message.data[2] >= 64};
        return true;
    }
    if (!midi2Voice(e) || e.packet.status() != 11)
        return false;
    change = {static_cast<std::uint8_t>(e.packet.group()),
              static_cast<std::uint8_t>(e.packet.channel()),
              static_cast<std::uint8_t>((e.packet.words[0] >> 8) & 127),
              e.packet.words[1] / 4294967295.0, e.packet.words[1] >= 0x80000000u};
    return true;
}
bool isPedal(unsigned controller) noexcept {
    return controller == 64 || controller == 66 || controller == 67 || controller == 69;
}
bool isRelease(const ProcessEvent& e) noexcept {
    const auto action = noteGesture(e).action;
    if (action == NoteAction::release || action == NoteAction::choke)
        return true;
    ControllerChange change;
    if (controllerChange(e, change))
        return (isPedal(change.index) && !change.down) || change.index == 120 ||
               change.index == 121 || change.index >= 123;
    return (e.kind == ProcessEventKind::control && e.gesture == ControlGesture::release) ||
           e.kind == ProcessEventKind::sourceReleased;
}
ProcessEventBuffer::ProcessEventBuffer(ProcessEventBuffer&& other) noexcept {
    swap(other);
}
ProcessEventBuffer& ProcessEventBuffer::operator=(ProcessEventBuffer&& other) noexcept {
    if (this != &other)
        ProcessEventBuffer(std::move(other)).swap(*this);
    return *this;
}
void ProcessEventBuffer::swap(ProcessEventBuffer& other) noexcept {
    events_.swap(other.events_); // The payload spans follow their storage.
    bytes_.swap(other.bytes_);
    std::swap(count_, other.count_);
    std::swap(used_, other.used_);
}
Status ProcessEventBuffer::prepare(std::size_t events, std::size_t bytes) noexcept {
    if (!events || events > 1048576 || bytes > 268435456)
        return Status::invalid_spec;
    try {
        std::vector<ProcessEvent> next(events);
        std::vector<std::uint8_t> payload(bytes);
        events_.swap(next);
        bytes_.swap(payload);
        reset();
        return Status::ok;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    } catch (const std::length_error&) {
        return Status::invalid_spec;
    }
}
Status ProcessEventBuffer::add(const ProcessEvent& e) noexcept {
    if (events_.empty())
        return Status::not_prepared;
    if (!e.valid())
        return Status::invalid_argument;
    const auto payload = e.kind == ProcessEventKind::sysex ? e.sysex.size() : 0;
    if (payload > bytes_.size())
        return Status::block_too_large;
    if (count_ == events_.size() || payload > bytes_.size() - used_)
        return Status::update_queue_full;
    auto copy = e; // The argument may be an event of this buffer.
    copy.sysex = {};
    if (payload) {
        std::copy(e.sysex.begin(), e.sysex.end(),
                  bytes_.begin() + static_cast<std::ptrdiff_t>(used_));
        copy.sysex = {bytes_.data() + used_, payload};
        used_ += payload;
    }
    auto at = count_++;
    for (; at && events_[at - 1].frame > copy.frame; --at)
        events_[at] = events_[at - 1];
    events_[at] = copy;
    return Status::ok;
}
} // namespace cyaudio
