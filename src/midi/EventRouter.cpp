#include "cyaudio/midi/EventRouter.h"
#include "detail/UmpSysExGuard.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <stdexcept>
namespace cyaudio {
namespace {
enum class Shape : std::uint8_t { midi1, umpMidi1, umpMidi2, note };
Shape shapeOf(const ProcessEvent& e) noexcept {
    if (e.kind == ProcessEventKind::midi1)
        return Shape::midi1;
    if (e.kind == ProcessEventKind::ump)
        return e.packet.type() == 2 ? Shape::umpMidi1 : Shape::umpMidi2;
    return Shape::note;
}
// Whatever can press and release: a key of a port, or a control resolved by the host.
struct Origin {
    std::uint16_t port = 0;
    bool control = false;
    std::uint32_t id = 0;
    NoteAddress note;
    [[nodiscard]] bool wildcard() const noexcept {
        return !control && note.noteId < 0 && (!note.channel || note.key < 0);
    }
    // The other address may leave fields open; identities win over keys when both have one.
    [[nodiscard]] bool matches(const Origin& other) const noexcept {
        if (port != other.port || control != other.control)
            return false;
        if (control)
            return id == other.id;
        if (note.noteId >= 0 && other.note.noteId >= 0)
            return note.noteId == other.note.noteId;
        return note.group == other.note.group &&
               (!other.note.channel || note.channel == other.note.channel) &&
               (other.note.key < 0 || note.key == other.note.key);
    }
};
struct HeldNote {
    Origin origin;
    std::uint64_t press = 0;
    std::uint16_t destination = 0;
    Shape shape = Shape::midi1;
    NoteAddress output;
    [[nodiscard]] bool sameOutput(const HeldNote& o) const noexcept {
        return destination == o.destination && output == o.output;
    }
};
struct HeldPedal {
    std::uint16_t port = 0, destination = 0;
    Shape shape = Shape::midi1;
    std::uint8_t group = 0, channel = 0, index = 0; // As received.
    std::uint8_t outGroup = 0, outChannel = 0, outIndex = 0;
    [[nodiscard]] bool sameOutput(const HeldPedal& o) const noexcept {
        return destination == o.destination && outGroup == o.outGroup &&
               outChannel == o.outChannel && outIndex == o.outIndex;
    }
};
std::uint8_t sevenBits(double value) noexcept {
    return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0, 1.0) * 127));
}
ProcessEvent noteOff(const HeldNote& h, std::uint32_t frame, EventSource source, double velocity,
                     bool choke) noexcept {
    const auto& n = h.output;
    const auto key = static_cast<unsigned>(n.key);
    if (h.shape == Shape::umpMidi2)
        return umpEvent(frame, source,
                        umpNote(false, n.group, n.channel, key,
                                static_cast<std::uint16_t>(std::lround(velocity * 65535))));
    if (h.shape == Shape::note) {
        ProcessEvent e;
        e.frame = frame;
        e.source = source;
        e.kind = choke ? ProcessEventKind::noteChoke : ProcessEventKind::noteOff;
        e.value = velocity;
        e.group = n.group;
        e.channel = n.channel;
        e.key = n.key;
        e.noteId = n.noteId;
        return e;
    }
    const auto message = midiNoteOff(n.channel, key, sevenBits(velocity));
    return h.shape == Shape::midi1
               ? midiEvent(frame, source, message.bytes())
               : umpEvent(frame, source, umpMidi1(n.group, MidiMessageView(message.bytes())));
}
ProcessEvent pedalUp(const HeldPedal& h, std::uint32_t frame, EventSource source,
                     double value) noexcept {
    if (h.shape == Shape::umpMidi2)
        return umpEvent(frame, source,
                        umpController(h.outGroup, h.outChannel, h.outIndex,
                                      static_cast<std::uint32_t>(value * 4294967295.0 + .5)));
    const auto message = midiController(h.outChannel, h.outIndex, sevenBits(value));
    return h.shape == Shape::midi1
               ? midiEvent(frame, source, message.bytes())
               : umpEvent(frame, source, umpMidi1(h.outGroup, MidiMessageView(message.bytes())));
}
bool modeMessage(unsigned index) noexcept {
    return index == 120 || index == 121 || index >= 123;
}
constexpr double unknownVelocity = 64.0 / 127;
const ProcessEventBuffer noOutput; // Not in the function: its first call may be on audio.
} // namespace
struct EventRouter::State {
    struct Port {
        std::uint32_t generation = 0;
        bool known = false;
    };
    struct Destination {
        ProcessEventBuffer events;
        detail::UmpSysExGuard guard;
        std::size_t owed = 0; // Releases that must still find room here.
    };
    std::vector<Destination> outputs;
    std::vector<Port> ports;
    std::vector<HeldNote> notes;
    std::vector<HeldPedal> pedals;
    std::size_t noteCount = 0, pedalCount = 0;
    std::uint32_t frames = 0;
    std::uint64_t press = 0, pedalServed = 0; // One bit per destination for the current input.
    std::atomic<std::uint32_t> refusedAttacks{0}, refusedEvents{0}, stale{0}, unmatched{0};

    bool room(std::size_t destination, std::size_t slots,
              std::size_t newlyOwed = 0) const noexcept {
        const auto& d = outputs[destination];
        return d.events.size() + slots + d.owed + newlyOwed <= d.events.capacity();
    }
    EventSource source(std::uint16_t port) const noexcept {
        return {port, ports[port].generation};
    }
    // A rule may date an event later in the block. Whatever ends or repeats the same note or
    // pedal then waits for it: put before, it would leave the note or the pedal down.
    template <class Same>
    std::uint32_t after(std::size_t destination, std::uint32_t frame, Same same) const noexcept {
        const auto events = outputs[destination].events.events();
        for (auto i = events.size(); i && events[i - 1].frame > frame; --i)
            if (same(events[i - 1]))
                return events[i - 1].frame;
        return frame;
    }
    std::uint32_t after(const HeldNote& h, std::uint32_t frame) const noexcept {
        return after(h.destination, frame, [&](const ProcessEvent& e) {
            const auto g = noteGesture(e);
            return g.action != NoteAction::none && g.note == h.output;
        });
    }
    std::uint32_t after(const HeldPedal& h, std::uint32_t frame) const noexcept {
        return after(h.destination, frame, [&](const ProcessEvent& e) {
            ControllerChange c;
            return controllerChange(e, c) && c.group == h.outGroup && c.channel == h.outChannel &&
                   c.index == h.outIndex;
        });
    }
    // Room was reserved with the attack, so this cannot be refused.
    void emitRelease(std::size_t destination, const ProcessEvent& e) noexcept {
        if (outputs[destination].events.add(e) != Status::ok)
            ++refusedEvents;
    }
    // Forgets the matching notes in the order they were sent and releases those that no other
    // key still holds.
    template <class Match>
    std::size_t lift(Match match, std::uint32_t frame, double velocity, bool choke) noexcept {
        std::size_t kept = 0, lifted = 0;
        const auto total = noteCount;
        for (std::size_t i = 0; i < total; ++i) {
            const auto h = notes[i];
            if (!match(h)) {
                notes[kept++] = h;
                continue;
            }
            ++lifted;
            --outputs[h.destination].owed;
            const auto same = [&](const HeldNote& other) { return other.sameOutput(h); };
            const auto begin = notes.begin();
            if (std::none_of(begin, begin + std::ptrdiff_t(kept), same) &&
                std::none_of(begin + std::ptrdiff_t(i + 1), begin + std::ptrdiff_t(total), same))
                emitRelease(h.destination,
                            noteOff(h, after(h, frame), source(h.origin.port), velocity, choke));
        }
        noteCount = kept;
        return lifted;
    }
    template <class Match>
    void liftPedals(Match match, std::uint32_t frame, double value) noexcept {
        std::size_t kept = 0;
        const auto total = pedalCount;
        for (std::size_t i = 0; i < total; ++i) {
            const auto h = pedals[i];
            if (!match(h)) {
                pedals[kept++] = h;
                continue;
            }
            --outputs[h.destination].owed;
            pedalServed |= std::uint64_t{1} << h.destination;
            const auto same = [&](const HeldPedal& other) { return other.sameOutput(h); };
            const auto begin = pedals.begin();
            if (std::none_of(begin, begin + std::ptrdiff_t(kept), same) &&
                std::none_of(begin + std::ptrdiff_t(i + 1), begin + std::ptrdiff_t(total), same))
                emitRelease(h.destination, pedalUp(h, after(h, frame), source(h.port), value));
        }
        pedalCount = kept;
    }
    void releasePort(std::uint16_t port, std::uint32_t frame) noexcept {
        lift([&](const HeldNote& h) { return h.origin.port == port; }, frame, unknownVelocity,
             false);
        liftPedals([&](const HeldPedal& h) { return h.port == port; }, frame, 0);
    }
    Status ordinary(std::size_t destination, const ProcessEvent& e) noexcept {
        auto& d = outputs[destination];
        const bool ump = e.kind == ProcessEventKind::ump;
        auto status = Status::update_queue_full;
        if ((!ump || d.guard.accept(e.packet)) && room(destination, 1))
            status = d.events.add(e);
        if (status != Status::ok) {
            if (ump)
                d.guard.lost(e.packet);
            ++refusedEvents;
        }
        return status;
    }
    Status attack(std::size_t destination, const ProcessEvent& input,
                  const ProcessEvent& output) noexcept {
        HeldNote h;
        if (!origin(input, true, h.origin))
            return Status::invalid_argument;
        h.press = press;
        h.destination = static_cast<std::uint16_t>(destination);
        h.shape = shapeOf(output);
        h.output = noteGesture(output).note;
        const auto end = notes.begin() + std::ptrdiff_t(noteCount);
        const auto sounding = std::find_if(
            notes.begin(), end, [&](const HeldNote& other) { return other.sameOutput(h); });
        if (noteCount == notes.size() || !room(destination, sounding == end ? 1 : 2, 1)) {
            ++refusedAttacks;
            return Status::update_queue_full;
        }
        auto& d = outputs[destination];
        auto placed = output;
        placed.frame = after(h, output.frame);
        if (sounding != end)
            (void)d.events.add(
                noteOff(*sounding, placed.frame, source(h.origin.port), unknownVelocity, false));
        const auto status = d.events.add(placed);
        if (status == Status::ok) {
            notes[noteCount++] = h;
            ++d.owed;
        }
        return status;
    }
    Status pedal(std::size_t destination, const ProcessEvent& input, ProcessEvent output,
                 const ControllerChange& out) noexcept {
        ControllerChange in;
        if (!controllerChange(input, in))
            in = out; // Pedal made up by the rule: it is its own origin.
        const HeldPedal h{input.source.port, static_cast<std::uint16_t>(destination),
                          shapeOf(output),   in.group,
                          in.channel,        in.index,
                          out.group,         out.channel,
                          out.index};
        output.frame = after(h, output.frame);
        const auto end = pedals.begin() + std::ptrdiff_t(pedalCount);
        const auto same = [&](const HeldPedal& other) { return other.sameOutput(h); };
        const auto mine = [&](const HeldPedal& other) {
            return other.sameOutput(h) && other.port == h.port && other.group == h.group &&
                   other.channel == h.channel && other.index == h.index;
        };
        const bool known = std::any_of(pedals.begin(), end, mine);
        if (!out.down) {
            // admit lifts a pedal played on the source; one made up by the rule ends here.
            if (known)
                liftPedals(mine, output.frame, out.value);
            else if (!(pedalServed >> destination & 1) && std::none_of(pedals.begin(), end, same))
                return ordinary(destination, output);
            return Status::ok; // Already delivered, or still held by another source.
        }
        if (known)
            return ordinary(destination, output);
        if (pedalCount == pedals.size() || !room(destination, 1, 1)) {
            ++refusedEvents;
            return Status::update_queue_full;
        }
        const auto status = outputs[destination].events.add(output);
        if (status == Status::ok) {
            pedals[pedalCount++] = h;
            ++outputs[destination].owed;
        }
        return status;
    }
    // Raw All Notes Off and the like would also stop the notes other sources hold there.
    Status mode(std::size_t destination, const ProcessEvent& input, const ProcessEvent& output,
                const ControllerChange& out) noexcept {
        const auto port = input.source.port;
        for (std::size_t i = 0; i < noteCount; ++i)
            if (notes[i].destination == destination && notes[i].origin.port != port &&
                notes[i].output.group == out.group && notes[i].output.channel == out.channel)
                return Status::ok;
        for (std::size_t i = 0; i < pedalCount; ++i)
            if (pedals[i].destination == destination && pedals[i].port != port &&
                pedals[i].outGroup == out.group && pedals[i].outChannel == out.channel)
                return Status::ok;
        return ordinary(destination, output);
    }
    static bool origin(const ProcessEvent& e, bool press, Origin& result) noexcept {
        result.port = e.source.port;
        if (e.kind == ProcessEventKind::control) {
            result.control = true;
            result.id = e.id;
            return e.gesture == (press ? ControlGesture::press : ControlGesture::release);
        }
        const auto gesture = noteGesture(e);
        result.note = gesture.note;
        return press ? gesture.action == NoteAction::press
                     : gesture.action == NoteAction::release || gesture.action == NoteAction::choke;
    }
};
EventRouter::EventRouter() = default;
EventRouter::~EventRouter() = default;
EventRouter::EventRouter(EventRouter&&) noexcept = default;
EventRouter& EventRouter::operator=(EventRouter&&) noexcept = default;
Status EventRouter::prepare(const EventRouterOptions& o) noexcept {
    if (!o.destinations || o.destinations > 64 || !o.ports || o.ports > 65536 || !o.heldNotes ||
        o.heldNotes > 4096 || o.heldPedals > 4096 || !o.eventsPerBlock || o.eventsPerBlock > 65536)
        return Status::invalid_spec;
    try {
        auto next = std::make_unique<State>();
        next->outputs.resize(o.destinations);
        next->ports.resize(o.ports);
        next->notes.resize(o.heldNotes);
        next->pedals.resize(o.heldPedals);
        for (auto& d : next->outputs) {
            const auto status =
                d.events.prepare(o.eventsPerBlock + o.heldNotes + o.heldPedals, o.bytesPerBlock);
            if (status != Status::ok)
                return status;
        }
        state_.swap(next);
        return Status::ok;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    } catch (const std::length_error&) {
        return Status::invalid_spec;
    }
}
void EventRouter::begin(std::uint32_t frames) noexcept {
    if (!state_)
        return;
    for (auto& d : state_->outputs)
        d.events.reset();
    state_->frames = frames;
}
bool EventRouter::admit(const ProcessEvent& e) noexcept {
    if (!state_)
        return false;
    auto& s = *state_;
    const auto id = e.source.port;
    if (id >= s.ports.size() || e.frame >= s.frames || !e.valid()) {
        ++s.stale;
        return false;
    }
    auto& port = s.ports[id];
    const auto age = static_cast<std::int32_t>(e.source.generation - port.generation);
    if (port.known && age < 0) {
        ++s.stale;
        return false;
    }
    const bool released = e.kind == ProcessEventKind::sourceReleased;
    if (released || (port.known && age > 0))
        s.releasePort(id, e.frame);
    port = {e.source.generation, true};
    ++s.press;
    s.pedalServed = 0;
    if (released)
        return false;
    ControllerChange change;
    if (controllerChange(e, change)) {
        const auto sameNoteChannel = [&](const HeldNote& h) {
            return h.origin.port == id && !h.origin.control &&
                   h.origin.note.group == change.group && h.origin.note.channel == change.channel;
        };
        if ((isPedal(change.index) && !change.down) || change.index == 121)
            s.liftPedals(
                [&](const HeldPedal& h) {
                    return h.port == id && h.group == change.group && h.channel == change.channel &&
                           (change.index == 121 || h.index == change.index);
                },
                e.frame, change.index == 121 ? 0 : change.value);
        else if (modeMessage(change.index))
            s.lift(sameNoteChannel, e.frame, unknownVelocity, false);
    }
    return true;
}
Status EventRouter::send(std::size_t destination, const ProcessEvent& input,
                         const ProcessEvent& output) noexcept {
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    if (destination >= s.outputs.size() || input.source.port >= s.ports.size() ||
        output.frame >= s.frames || !output.valid() ||
        output.kind == ProcessEventKind::sourceReleased)
        return Status::invalid_argument;
    const auto action = noteGesture(output).action;
    if (action == NoteAction::press)
        return s.attack(destination, input, output);
    if (action != NoteAction::none)
        return Status::invalid_argument;
    ControllerChange change;
    if (controllerChange(output, change)) {
        if (isPedal(change.index))
            return s.pedal(destination, input, output, change);
        if (modeMessage(change.index))
            return s.mode(destination, input, output, change);
    }
    return s.ordinary(destination, output);
}
Status EventRouter::release(const ProcessEvent& input) noexcept {
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    Origin origin;
    if (input.frame >= s.frames || !State::origin(input, false, origin))
        return Status::invalid_argument;
    auto oldest = std::numeric_limits<std::uint64_t>::max();
    for (std::size_t i = 0; i < s.noteCount; ++i)
        if (s.notes[i].origin.matches(origin))
            oldest = std::min(oldest, s.notes[i].press);
    const auto gesture = noteGesture(input);
    const auto velocity = origin.control ? unknownVelocity : gesture.velocity;
    const auto lifted = s.lift(
        [&](const HeldNote& h) {
            return h.origin.matches(origin) && (origin.wildcard() || h.press == oldest);
        },
        input.frame, velocity, gesture.action == NoteAction::choke);
    if (!lifted)
        ++s.unmatched;
    return Status::ok;
}
Status EventRouter::follow(const ProcessEvent& input) noexcept {
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    Origin origin;
    origin.port = input.source.port;
    if (input.frame >= s.frames || !input.valid() || !noteAddress(input, origin.note) ||
        noteGesture(input).action != NoteAction::none)
        return Status::invalid_argument;
    auto result = Status::ok;
    for (std::size_t i = 0; i < s.noteCount; ++i) {
        const auto& h = s.notes[i];
        if (h.origin.control || !h.origin.matches(origin))
            continue;
        // A repeated key may hold one note twice: once is enough.
        const auto same = [&](const HeldNote& other) {
            return other.sameOutput(h) && other.origin.matches(origin);
        };
        if (std::any_of(s.notes.begin(), s.notes.begin() + std::ptrdiff_t(i), same))
            continue;
        auto copy = input;
        auto status = setNoteAddress(copy, h.output);
        if (status == Status::ok)
            status = s.ordinary(h.destination, copy);
        if (status != Status::ok)
            result = status;
    }
    return result;
}
void EventRouter::releaseSource(std::size_t port, std::uint32_t frame) noexcept {
    if (state_ && state_->frames && port < state_->ports.size())
        state_->releasePort(static_cast<std::uint16_t>(port), std::min(frame, state_->frames - 1));
}
void EventRouter::releaseAll(std::uint32_t frame) noexcept {
    if (!state_ || !state_->frames)
        return;
    frame = std::min(frame, state_->frames - 1);
    state_->lift([](const HeldNote&) { return true; }, frame, unknownVelocity, false);
    state_->liftPedals([](const HeldPedal&) { return true; }, frame, 0);
}
const ProcessEventBuffer& EventRouter::output(std::size_t destination) const noexcept {
    return state_ && destination < state_->outputs.size() ? state_->outputs[destination].events
                                                          : noOutput;
}
std::size_t EventRouter::destinations() const noexcept {
    return state_ ? state_->outputs.size() : 0;
}
std::size_t EventRouter::heldNotes() const noexcept {
    return state_ ? state_->noteCount : 0;
}
std::size_t EventRouter::heldPedals() const noexcept {
    return state_ ? state_->pedalCount : 0;
}
EventRouterCounters EventRouter::counters() const noexcept {
    if (!state_)
        return {};
    const auto read = [](const auto& value) { return value.load(std::memory_order_relaxed); };
    return {read(state_->refusedAttacks), read(state_->refusedEvents), read(state_->stale),
            read(state_->unmatched)};
}
} // namespace cyaudio
