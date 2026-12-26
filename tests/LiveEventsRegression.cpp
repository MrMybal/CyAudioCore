#include "LiveTestSupport.h"
#include <cmath>
#include <cyaudio/CyAudioCore.h>
#include <random>
namespace {
using namespace livetest;
constexpr EventSource first{0, 1}, second{1, 1};
void gestures() {
    const auto silent = midiEvent(0, first, midiNoteOn(16, 60, 0).bytes());
    auto g = noteGesture(silent);
    require(g.action == NoteAction::release && g.note.channel == 16 && g.note.key == 60 &&
                std::abs(g.velocity - 64. / 127) < 1e-12 && isRelease(silent),
            "velocity zero is a release on channel 1..16");
    auto soft = umpEvent(0, first, umpNote(true, 5, 3, 60, 0));
    g = noteGesture(soft);
    require(g.action == NoteAction::press && g.note.group == 5 && g.note.channel == 3 &&
                g.velocity == 0,
            "MIDI 2 velocity zero is an attack, group kept");
    const auto legacy =
        umpEvent(0, first, umpMidi1(5, MidiMessageView(midiNoteOn(3, 60, 0).bytes())));
    require(noteGesture(legacy).action == NoteAction::release &&
                noteGesture(legacy).note.group == 5,
            "MIDI 1 inside UMP");
    // 16-bit velocity and pitch attribute stay exact through a transposition.
    auto precise = umpEvent(0, first, umpNote(true, 5, 3, 60, 0xabcd, 3, 60 * 512 + 77));
    ok(transposeNote(precise, 12));
    require(precise.packet.words[1] == (0xabcd0000u | (72 * 512 + 77)) &&
                ((precise.packet.words[0] >> 8) & 127) == 72 && precise.packet.group() == 5 &&
                precise.packet.channel() == 3,
            "transposition keeps velocity, attribute, group and channel");
    const auto before = precise.packet.words;
    require(transposeNote(precise, 100) == Status::invalid_argument &&
                precise.packet.words == before,
            "refused transposition leaves the event alone");
    ControllerChange c;
    require(controllerChange(umpEvent(0, first, umpController(2, 4, 64, 0x80000001u)), c) &&
                c.group == 2 && c.channel == 4 && c.down && c.value > .5 &&
                std::abs(c.value * 4294967295. - 2147483649.) < 1e-3,
            "32-bit controller is not reduced");
}
void buffer() {
    ProcessEventBuffer events;
    ok(events.prepare(4, 8));
    std::uint8_t sysex[] = {0xf0, 0x7d, 1, 2, 0xf7};
    ok(events.add(midiEvent(9, first, sysex)));
    sysex[2] = 99;
    ok(events.add(noteOn(first, 1, 60, 4)));
    ok(events.add(noteOn(second, 1, 61, 4)));
    require(events.add(midiEvent(9, first, sysex)) == Status::update_queue_full, "payload room");
    std::uint8_t large[] = {0xf0, 1, 2, 3, 4, 5, 6, 7, 0xf7};
    require(events.add(midiEvent(9, first, large)) == Status::block_too_large,
            "impossible payload");
    const auto e = events.events();
    require(e.size() == 3 && e[0].midi.data[1] == 60 && e[1].midi.data[1] == 61 &&
                e[2].sysex.size() == 5 && e[2].sysex[2] == 1,
            "frame order, stable at one frame, SysEx copied");
    ok(events.add(noteOn(first, 1, 62, 0)));
    require(events.add(noteOn(first, 1, 63, 0)) == Status::update_queue_full, "bounded events");
    auto bad = noteOn(first, 1, 60);
    bad.midi.data[1] = 200;
    events.reset();
    require(events.add(bad) == Status::invalid_argument && !events.size(), "invalid bytes refused");
}
// Two ports merged by frame, port and arrival, whatever the order of the producers.
void merging() {
    MidiInputBank bank;
    MidiInputBankOptions options;
    options.ports = 2;
    ok(bank.prepare(options));
    constexpr std::uint64_t base = 1000000000, frame = 1000000; // 1 kHz.
    ok(bank.ingest(1, base + 3 * frame, midiNoteOn(1, 50, 1).bytes()));
    ok(bank.ingest(0, base + 3 * frame, midiNoteOn(1, 40, 1).bytes()));
    ok(bank.ingestUmp(0, base + 3 * frame, umpNote(true, 7, 1, 41, 9)));
    ok(bank.ingestControl(0, base + 3 * frame, 1234, .123456789, ControlGesture::press));
    ok(bank.ingest(1, base + 1 * frame, midiNoteOn(1, 51, 1).bytes()));
    ProcessEventBuffer events;
    ok(events.prepare(16, 256));
    ok(bank.collect({base, 0, 1000}, 8, events));
    std::vector<ProcessEvent> e;
    for (const auto& x : events.events())
        if (x.kind != ProcessEventKind::sourceReleased)
            e.push_back(x);
    require(e.size() == 5 && e[0].frame == 1 && e[0].midi.data[1] == 51 && e[0].source.port == 1 &&
                e[1].midi.data[1] == 40 && e[2].kind == ProcessEventKind::ump &&
                e[2].packet.group() == 7 && e[3].kind == ProcessEventKind::control &&
                e[3].id == 1234 && e[3].value == .123456789 &&
                e[3].gesture == ControlGesture::press && e[4].midi.data[1] == 50 &&
                e[4].source.port == 1 && e[4].source.generation == e[0].source.generation,
            "ports merged with their identity");
}
struct Dated {
    std::uint64_t render = 0;
    std::int64_t song = 0;
    double beats = 0, tempo = 0;
    int key = 0;
};
// Same absolute chronology in every block size, across a tempo change and a loop.
void chronology() {
    constexpr double rate = 48000;
    constexpr std::uint64_t total = 2048;
    const std::uint64_t dates[] = {0,   1,   16,  17,  63,  64,  93,   94,   299,  300,
                                   301, 511, 512, 513, 799, 800, 1023, 1024, 2047, 2048};
    const auto nanoseconds = [](std::uint64_t frame, bool up) {
        return 5000000000ull + (frame * 1000000000ull + (up ? 47999 : 0)) / 48000;
    };
    TempoMap map;
    const TempoPoint tempos[] = {{0, 120}, {1. / 256, 90}}; // Between frames 93 and 94.
    ok(map.prepare(rate, tempos));
    std::vector<Dated> reference;
    for (const std::uint32_t block : {1u, 17u, 64u, 512u}) {
        MidiInputBank bank;
        MidiInputBankOptions options;
        options.ports = 1;
        ok(bank.prepare(options));
        for (std::size_t i = 0; i < std::size(dates); ++i)
            ok(bank.ingest(0, nanoseconds(dates[i], true),
                           midiNoteOn(1, static_cast<unsigned>(i + 1), 9).bytes()));
        ProcessTimeline timeline;
        ok(timeline.prepare(map));
        timeline.play(true);
        ok(timeline.setLoop(50, 300));
        ProcessEventBuffer events;
        ok(events.prepare(64, 64));
        std::vector<Dated> found;
        for (std::uint64_t at = 0; at < total;) {
            const auto frames =
                static_cast<std::uint32_t>(std::min<std::uint64_t>(block, total - at));
            events.reset();
            ok(bank.collect({nanoseconds(at, false), at, rate}, frames, events));
            ok(timeline.advance(frames));
            require(timeline.renderFrame() == at, "absolute position never goes back");
            for (const auto& e : events.events()) {
                if (e.kind == ProcessEventKind::sourceReleased)
                    continue;
                require(e.frame < frames, "offset inside the block");
                const auto t = transportAt(timeline.segments(), rate, e.frame);
                require(t.hasSongFrame && t.hasBeats && t.hasTempo && t.playing, "valid fields");
                found.push_back({at + e.frame, t.songFrame, t.beats, t.tempo, e.midi.data[1]});
            }
            at += frames;
        }
        require(found.size() == std::size(dates) - 1, "the event just after the end stays queued");
        for (std::size_t i = 0; i < found.size(); ++i) {
            const auto song = dates[i] < 300 ? dates[i] : 50 + (dates[i] - 300) % 250;
            require(found[i].render == dates[i] && found[i].key == static_cast<int>(i + 1) &&
                        found[i].song == static_cast<std::int64_t>(song) &&
                        found[i].tempo == (song < 94 ? 120 : 90) &&
                        std::abs(found[i].beats - map.position(song).beat) < 1e-9,
                    "event " + std::to_string(i) + " in blocks of " + std::to_string(block));
            if (!reference.empty())
                require(std::abs(found[i].beats - reference[i].beats) < 1e-9, "same musical date");
        }
        if (reference.empty())
            reference = found;
        events.reset();
        ok(bank.collect({nanoseconds(total, false), total, rate}, 1, events));
        require(events.size() == 1 && events.events()[0].frame == 0, "delivered at the next block");
    }
    ProcessTimeline small;
    ok(small.prepare(map, 1));
    small.play(true);
    ok(small.setLoop(0, 10));
    require(small.advance(64) == Status::block_too_large && small.segments().size() == 1,
            "too many segments are reported");
    ok(small.advance(1));
    require(small.renderFrame() == 64 && small.segments()[0].transport.songFrame == 4,
            "position still right after an overflow");
}
void sysex() {
    MidiInputBank bank;
    MidiInputBankOptions options;
    options.ports = 1;
    options.messagesPerPort = 8;
    options.maximumMessageBytes = 16;
    ok(bank.prepare(options));
    ProcessEventBuffer events;
    ok(events.prepare(32, 256));
    const auto collect = [&] {
        events.reset();
        const auto status = bank.collect({1000, 0, 1000}, 8, events);
        std::vector<ProcessEvent> kept;
        for (const auto& e : events.events())
            if (e.kind != ProcessEventKind::sourceReleased)
                kept.push_back(e);
        ok(status);
        return kept;
    };
    const std::uint8_t a[] = {0xf0, 0x7d, 1}, b[] = {2, 3}, c[] = {4, 0xf7, 0x90, 60, 100};
    ok(bank.ingest(0, 1000, a));
    require(collect().empty(), "an unfinished SysEx is not shown");
    ok(bank.ingest(0, 1000, b));
    ok(bank.ingest(0, 1000, c));
    auto e = collect();
    require(e.size() == 2 && e[0].kind == ProcessEventKind::sysex && e[0].sysex.size() == 7 &&
                e[0].sysex[5] == 4 && noteGesture(e[1]).action == NoteAction::press,
            "fragments joined, then the note");
    std::vector<std::uint8_t> large(40, 1);
    large.front() = 0xf0;
    large.back() = 0xf7;
    require(bank.ingest(0, 1000, large) != Status::ok, "a SysEx too long is reported");
    ok(bank.ingest(0, 1000, midiNoteOff(1, 60).bytes()));
    e = collect();
    require(e.size() == 1 && noteGesture(e[0]).action == NoteAction::release,
            "nothing of it is delivered and the stream goes on");
    // UMP SysEx in several packets: once one is lost, the rest of the message is refused.
    const auto packet = [](unsigned form, unsigned value) {
        UmpPacket p;
        p.count = 2;
        p.words[0] = 0x30000000u | (form << 20) | (1u << 16) | (value << 8);
        return p;
    };
    MidiEventCollector collector;
    MidiCollectorOptions small;
    small.messages = 2;
    ok(collector.prepare(small));
    ok(collector.pushUmp(1000, packet(1, 1)));
    ok(collector.pushUmp(1000, packet(2, 2)));
    require(collector.pushUmp(1000, packet(2, 3)) == Status::update_queue_full, "queue full");
    events.reset();
    ok(collector.collect({1000, 0, 1000}, 8, 0, events));
    require(collector.pushUmp(1000, packet(3, 4)) != Status::ok && collector.overflows() >= 2,
            "the end of a mutilated message is refused");
    ok(collector.pushUmp(1000, packet(0, 5)));
}
void collectorPolicies() {
    ProcessEventBuffer events;
    ok(events.prepare(32, 64));
    MidiEventCollector collector;
    MidiCollectorOptions options;
    options.messages = 4;
    options.late = LateMidiPolicy::drop;
    ok(collector.prepare(options));
    ok(collector.pushMidi(500, midiNoteOn(1, 60, 100).bytes()));
    ok(collector.pushMidi(500, midiNoteOff(1, 60).bytes()));
    ok(collector.collect({1000000000, 0, 1000}, 8, 3, events));
    std::size_t last = events.size() - 1;
    require(noteGesture(events.events()[last]).action == NoteAction::release &&
                events.events()[last].frame == 0 && events.events()[last].source.port == 3 &&
                collector.lateMessages() >= 1,
            "late attacks are dropped, late releases are not");
    for (const auto& e : events.events())
        require(noteGesture(e).action != NoteAction::press, "late attack dropped");
    // The queue is full when the key goes up: the whole source is released afterwards.
    EventRouter router;
    ok(router.prepare());
    Sink sink;
    const auto play = [&](std::uint64_t base) {
        events.reset();
        ok(collector.collect({base, 0, 1000}, 8, 3, events));
        router.begin(8);
        for (const auto& e : events.events())
            if (router.admit(e)) {
                const auto action = noteGesture(e).action;
                (void)(action == NoteAction::release ? router.release(e) : router.send(0, e));
            }
        sink.take(router.output(0));
    };
    ok(collector.pushMidi(2000000000, midiNoteOn(1, 60, 100).bytes()));
    play(2000000000);
    require(sink.sounding() == 1, "held");
    for (unsigned i = 0; i < 4; ++i)
        ok(collector.pushMidi(3000000000, midiController(1, 1, i).bytes()));
    require(collector.pushMidi(3000000000, midiNoteOff(1, 60).bytes()) ==
                    Status::update_queue_full &&
                collector.overflows() == 1,
            "a lost release is reported to the producer");
    play(3000000000);
    require(sink.sounding() == 0 && sink.others == 4, "and still ends the note, after the rest");
    ok(collector.pushMidi(4000000000, midiNoteOn(1, 60, 100).bytes()));
    play(4000000000);
    require(sink.sounding() == 1, "the source plays again at once");
    // New connection: old events are gone, old notes end, the generation tells them apart.
    ok(collector.pushMidi(5000000000, midiNoteOn(1, 61, 100).bytes()));
    collector.invalidate();
    ok(collector.pushMidi(5000000000, midiNoteOn(1, 62, 100).bytes()));
    play(5000000000);
    const auto e = events.events();
    require(e.size() == 2 && e[0].kind == ProcessEventKind::sourceReleased &&
                e[1].midi.data[1] == 62 && e[1].source.generation == e[0].source.generation &&
                sink.sounding() == 1,
            "reconnection releases, then plays");
    router.begin(8);
    auto old = noteOn({3, e[1].source.generation - 1}, 1, 70);
    require(!router.admit(old) && router.counters().staleEvents == 1, "stale generation refused");
    collector.reset();
    play(6000000000);
    require(sink.sounding() == 0, "a reset source holds nothing");
    // A saturated destination keeps the events for the next block.
    ProcessEventBuffer tight;
    ok(tight.prepare(1, 0));
    options.late = LateMidiPolicy::clampToFirstFrame;
    ok(collector.prepare(options));
    ok(collector.pushMidi(7000000000, midiNoteOn(1, 60, 1).bytes()));
    ok(collector.pushMidi(7000000000, midiNoteOn(1, 61, 1).bytes()));
    require(collector.collect({7000000000, 0, 1000}, 8, 3, tight) == Status::update_queue_full &&
                tight.events()[0].midi.data[1] == 60,
            "output saturation is reported");
    tight.reset();
    ok(collector.collect({7008000000, 8, 1000}, 8, 3, tight));
    require(tight.size() == 1 && tight.events()[0].midi.data[1] == 61, "nothing was lost");
}
void routing() {
    EventRouter router;
    ok(router.prepare());
    const auto one = [&](const ProcessEvent& in, std::size_t d, int transpose) {
        router.begin(16);
        if (!router.admit(in))
            return;
        auto out = in;
        const auto action = noteGesture(in).action;
        if (action == NoteAction::release || action == NoteAction::choke) {
            ok(router.release(in));
            return;
        }
        if (action == NoteAction::press)
            ok(transposeNote(out, transpose));
        ok(router.send(d, in, out));
    };
    const auto keys = [&](std::size_t d) {
        std::string text;
        for (const auto& e : router.output(d).events()) {
            const auto g = noteGesture(e);
            text += (g.action == NoteAction::press  ? "+"
                     : g.action == NoteAction::none ? "?"
                                                    : "-") +
                    std::to_string(g.note.key);
        }
        return text;
    };
    // Rule, split and destination change while the key is down.
    one(noteOn(first, 1, 48), 0, 12);
    require(keys(0) == "+60", "attack transposed");
    one(noteOff(first, 1, 48, 5), 1, 7);
    require(keys(0) == "-60" && keys(1).empty() && router.output(0).events()[0].frame == 5,
            "the note really played is released, where it was played");
    // A repeated key: the second attack restarts the note, the last key up ends it.
    one(noteOn(first, 1, 50), 0, 0);
    one(noteOn(first, 1, 50), 0, 0);
    require(keys(0) == "-50+50", "retrigger");
    one(noteOff(first, 1, 50), 0, 0);
    require(keys(0).empty() && router.heldNotes() == 1, "oldest attack first");
    one(midiEvent(0, first, midiNoteOn(1, 50, 0).bytes()), 0, 0);
    require(keys(0) == "-50" && !router.heldNotes(), "Note On of velocity zero releases");
    // Repeated key with a new transposition in between.
    one(noteOn(first, 1, 50), 0, 0);
    one(noteOn(first, 1, 50), 0, 2);
    one(noteOff(first, 1, 50), 0, 0);
    require(keys(0) == "-50", "first press first");
    one(noteOff(first, 1, 50), 0, 0);
    require(keys(0) == "-52", "then the second");
    // Two keyboards, same channel and key, one instrument.
    one(noteOn(first, 1, 60), 0, 0);
    one(noteOn(second, 1, 60), 0, 0);
    one(controller(first, 1, 64, 127), 0, 0);
    one(noteOn(first, 1, 64), 0, 0);
    router.begin(16);
    router.releaseSource(0, 3);
    const auto e = router.output(0).events();
    require(e.size() == 2 && noteGesture(e[0]).note.key == 64 && e[1].midi.data[0] == 0xb0 &&
                e[1].midi.data[1] == 64 && e[1].midi.data[2] == 0 && router.heldNotes() == 1,
            "only what the first keyboard holds alone, pedal included");
    one(noteOff(second, 1, 60), 0, 0);
    require(keys(0) == "-60", "the second keyboard still ends its note");
    // One pedal down on each keyboard: the instrument sees one, until both are up.
    one(controller(first, 1, 64, 127), 0, 0);
    one(controller(second, 1, 64, 127), 0, 0);
    one(controller(first, 1, 64, 0), 0, 0);
    require(!router.output(0).size(), "still held by the other source");
    one(controller(second, 1, 64, 0), 0, 0);
    require(router.output(0).size() == 1 && !router.heldPedals(), "last pedal up");
    // All Notes Off of one source must not cut the other one.
    one(noteOn(first, 1, 60), 0, 0);
    one(noteOn(second, 1, 62), 0, 0);
    one(controller(first, 1, 123, 0), 0, 0);
    require(keys(0) == "-60" && router.heldNotes() == 1, "mode message limited to its source");
    one(noteOff(second, 1, 62), 0, 0);
    // UMP groups other than 0, 16-bit velocity, release on disconnection.
    one(umpEvent(0, first, umpNote(true, 9, 4, 60, 0x1234)), 0, 12);
    one(umpEvent(0, first, umpController(9, 4, 64, 0xffffffffu)), 0, 0);
    ProcessEvent gone;
    gone.kind = ProcessEventKind::sourceReleased;
    gone.source = {0, 2};
    router.begin(16);
    require(!router.admit(gone), "nothing left to handle");
    const auto u = router.output(0).events();
    require(u.size() == 2 && u[0].packet.group() == 9 && u[0].packet.channel() == 4 &&
                noteGesture(u[0]).note.key == 72 && u[1].packet.group() == 9 &&
                u[1].packet.words[1] == 0 && !router.heldNotes() && !router.heldPedals(),
            "group kept in every release");
    // Host identities: two notes on one key, and wildcards.
    ProcessEvent n;
    n.kind = ProcessEventKind::noteOn;
    n.source = {0, 2};
    n.channel = 1;
    n.key = 60;
    n.value = .7;
    n.noteId = 11;
    one(n, 0, 0);
    n.noteId = 12;
    one(n, 0, 0);
    require(keys(0) == "+60", "identified notes are separate");
    auto off = n;
    off.kind = ProcessEventKind::noteOff;
    off.channel = 0;
    off.key = -1;
    one(off, 0, 0);
    require(router.output(0).size() == 1 && router.output(0).events()[0].noteId == 12,
            "released by identity alone");
    // Expression follows the key to the note it plays, with its own precision.
    auto bend = n;
    bend.kind = ProcessEventKind::noteExpression;
    bend.id = static_cast<std::uint32_t>(NoteExpression::tuning);
    bend.value = .123456789;
    bend.noteId = 11;
    router.begin(16);
    require(router.admit(bend), "admitted");
    ok(router.follow(bend));
    require(router.output(0).size() == 1 && router.output(0).events()[0].value == .123456789 &&
                router.output(0).events()[0].noteId == 11,
            "expression of one note");
    router.begin(16);
    router.releaseAll();
    require(!router.heldNotes(), "stop");
    one(umpEvent(0, {0, 2}, umpNote(true, 0, 1, 48, 1)), 0, 12);
    const auto perNote = umpPitch(0, 1, 0x87654321u, 48);
    router.begin(16);
    require(router.admit(umpEvent(0, {0, 2}, perNote)), "admitted");
    ok(router.follow(umpEvent(0, {0, 2}, perNote)));
    require(((router.output(0).events()[0].packet.words[0] >> 8) & 127) == 60 &&
                router.output(0).events()[0].packet.words[1] == 0x87654321u,
            "per-note bend moved with the note");
    require(router.send(0, noteOff({0, 2}, 1, 3)) == Status::invalid_argument,
            "a raw release cannot bypass the memory");
    // A rule may date its outputs later in the block: nothing ends or repeats before it starts.
    router.begin(16);
    router.releaseAll();
    router.begin(16);
    const auto delayed = [&](const ProcessEvent& in, std::uint32_t frame) {
        auto out = in;
        out.frame = frame;
        require(router.admit(in), "admitted");
        ok(router.send(0, in, out));
    };
    const EventSource here{0, 2}, there{1, 2};
    delayed(noteOn(here, 1, 60, 2), 9);
    delayed(controller(here, 1, 64, 127, 3), 10);
    delayed(noteOn(here, 1, 62, 3), 4);
    require(router.admit(noteOff(here, 1, 62, 4)), "admitted");
    ok(router.release(noteOff(here, 1, 62, 4)));
    delayed(noteOn(there, 1, 60, 5), 5);
    router.releaseAll();
    std::string order;
    for (const auto& x : router.output(0).events()) {
        const auto g = noteGesture(x);
        order += std::to_string(x.frame) + (g.action == NoteAction::press  ? "+"
                                            : g.action == NoteAction::none ? "p"
                                                                           : "-");
    }
    require(order == "4+4-9+9-9+9-10p10p", "causal order " + order);
}
// MPE needs the order of channel messages and notes, not only their values.
void mpe() {
    EventRouter router;
    ok(router.prepare());
    Synthesizer<float> direct, routed;
    AudioBuffer<float> a, b;
    ok(a.resize(1, 64));
    ok(b.resize(1, 64));
    for (auto* s : {&direct, &routed})
        ok(s->prepare({48000, 64, 1}, 8));
    MidiBuffer midi;
    ok(midi.prepare(32, 128));
    router.begin(64);
    const ShortMidiMessage messages[] = {midiPitchBend(2, 9000), midiController(2, 74, 80),
                                         midiNoteOn(2, 60, 100), midiPitchBend(3, 4000),
                                         midiNoteOn(3, 60, 90),  midiPitchBend(2, 12000),
                                         midiNoteOff(2, 60),     midiPitchBend(3, 8192)};
    std::uint32_t frame = 0;
    for (const auto& m : messages) {
        ok(midi.add(frame, m.bytes()));
        const auto e = midiEvent(frame, first, m.bytes());
        require(router.admit(e), "admitted");
        ok(noteGesture(e).action == NoteAction::release ? router.release(e) : router.send(0, e));
        frame += 7;
    }
    require(router.output(0).size() == std::size(messages), "every message once");
    ok(direct.process(a.block(), &midi));
    ok(routed.processEvents(b.block(), router.output(0).events()));
    for (std::size_t i = 0; i < 64; ++i)
        require(a.block().channel(0)[i] == b.block().channel(0)[i], "MPE render bit for bit");
    require(direct.activeVoices() == routed.activeVoices(), "same voices");
}
// Random traffic with moving rules, refusals and disconnections. Whatever happens, an
// instrument never gets a release it does not expect and ends silent.
// Ordinary events fill the output while keys are down: every release still finds its place.
void reservedRoom() {
    EventRouterOptions options;
    options.destinations = 1;
    options.heldNotes = 4;
    options.heldPedals = 2;
    options.eventsPerBlock = 3;
    EventRouter router;
    ok(router.prepare(options));
    Sink sink;
    const auto send = [&](const ProcessEvent& e) {
        require(router.admit(e), "admitted");
        return router.send(0, e);
    };
    for (unsigned i = 0; i < 6; ++i) {
        router.begin(8);
        ok(send(i < 4 ? noteOn(first, 1, 60 + i) : controller(first, 1, 60 + i, 127)));
        sink.take(router.output(0));
    }
    require(sink.sounding() == 4 && sink.pedals() == 1, "four notes, controllers 64 and 65");
    router.begin(8);
    ok(send(controller(first, 1, 66, 127)));
    sink.take(router.output(0));
    require(router.heldPedals() == 2, "memory full");
    router.begin(8);
    unsigned accepted = 0;
    while (send(controller(first, 1, 1, 5)) == Status::ok)
        ++accepted;
    require(accepted == 3, "the rest of the block belongs to the releases");
    router.releaseAll(7);
    sink.take(router.output(0));
    require(router.output(0).size() == 9 && !sink.sounding() && !sink.pedals() &&
                router.counters().refusedEvents == 1,
            "every release delivered in the full block");
}
void property() {
    std::mt19937 random(20261226);
    const auto pick = [&](unsigned n) { return static_cast<unsigned>(random() % n); };
    unsigned refused = 0;
    for (unsigned round = 0; round < 60; ++round) {
        EventRouterOptions options;
        options.destinations = 2;
        options.ports = 3;
        options.heldNotes = 1 + pick(24);
        options.heldPedals = pick(5);
        options.eventsPerBlock = 1 + pick(20);
        EventRouter router;
        ok(router.prepare(options));
        Sink sinks[2];
        std::uint32_t generation[3] = {1, 1, 1};
        int transpose = 0, split = 64;
        for (unsigned block = 0; block < 60; ++block) {
            router.begin(32);
            for (unsigned i = 0, frame = 0; i < 24; ++i) {
                frame = std::min(31u, frame + pick(3));
                const auto port = static_cast<std::uint16_t>(pick(3));
                const EventSource source{port, generation[port]};
                const auto channel = 1 + pick(2), key = 58 + pick(10), group = pick(2) * 9;
                const bool ump = pick(3) == 0;
                ProcessEvent e;
                switch (pick(8)) {
                case 0:
                case 1:
                case 2:
                    e = ump ? umpEvent(frame, source, umpNote(true, group, channel, key, 999))
                            : noteOn(source, channel, key, frame, 1 + pick(127));
                    break;
                case 3:
                case 4:
                    e = ump ? umpEvent(frame, source, umpNote(false, group, channel, key, 0))
                            : noteOff(source, channel, key, frame);
                    break;
                case 5:
                    e = controller(source, channel, 64 + 2 * pick(2), pick(2) * 127, frame);
                    break;
                case 6:
                    if (pick(8)) {
                        e = controller(source, channel, pick(2) ? 1 : 123, 0, frame);
                    } else {
                        e.kind = ProcessEventKind::sourceReleased;
                        e.frame = frame;
                        e.source = {port, pick(2) ? ++generation[port] : generation[port]};
                    }
                    break;
                default:
                    transpose = static_cast<int>(pick(9)) - 4;
                    split = static_cast<int>(58 + pick(10));
                    continue;
                }
                if (!router.admit(e))
                    continue;
                const auto g = noteGesture(e);
                const auto date = pick(4) ? frame : std::min(31u, frame + pick(8));
                if (g.action == NoteAction::release)
                    ok(router.release(e));
                else if (g.action == NoteAction::press) {
                    auto out = e;
                    ok(transposeNote(out, transpose));
                    out.frame = date;
                    const std::size_t d = g.note.key < split;
                    refused += router.send(d, e, out) == Status::update_queue_full;
                    if (!pick(4))
                        refused += router.send(1 - d, e) == Status::update_queue_full;
                } else {
                    auto out = e;
                    out.frame = date;
                    (void)router.send(pick(2), e, out);
                }
            }
            for (std::size_t d = 0; d < 2; ++d)
                sinks[d].take(router.output(d));
        }
        router.begin(1);
        router.releaseAll();
        for (std::size_t d = 0; d < 2; ++d) {
            sinks[d].take(router.output(d));
            require(!sinks[d].sounding() && !sinks[d].pedals(), "nothing left down");
        }
        require(!router.heldNotes() && !router.heldPedals(), "empty memory");
    }
    require(refused > 100, "the saturated paths were exercised");
}
#if defined(CYAUDIOCORE_TEST_PLUGINS)
void pluginAdapter() {
    ProcessEventBuffer in, back;
    PluginEventBuffer plugin;
    ok(in.prepare(16, 64));
    ok(back.prepare(16, 64));
    ok(plugin.prepare(16, 64));
    const std::uint8_t sysex[] = {0xf0, 0x7d, 1, 0xf7};
    ok(in.add(noteOn(first, 16, 60, 1)));
    ok(in.add(midiEvent(2, first, sysex)));
    ok(in.add(umpEvent(3, first, umpNote(true, 5, 16, 61, 0x1234))));
    ProcessEvent n;
    n.kind = ProcessEventKind::noteOn;
    n.frame = 4;
    n.source = first;
    n.channel = 16;
    n.key = 62;
    n.noteId = 77;
    n.value = .3;
    ok(in.add(n));
    n.kind = ProcessEventKind::noteExpression;
    n.id = static_cast<std::uint32_t>(NoteExpression::pressure);
    n.channel = 0;
    n.key = -1;
    ok(in.add(n));
    ProcessSegment segments[2];
    segments[0].frames = 3;
    segments[1].frame = segments[1].frames = 3;
    segments[1].transport.tempo = 90;
    segments[1].transport.hasTempo = true;
    ok(toPluginEvents(in.events(), segments, plugin, 2));
    require(plugin.size() == 6 && plugin.event(0)->port == 2 &&
                plugin.event(2)->kind == PluginEventKind::transport &&
                plugin.event(2)->time.tempo == 90 && plugin.event(3)->packet.group() == 5 &&
                plugin.event(4)->channel == 15 && plugin.event(4)->noteId == 77 &&
                plugin.event(5)->channel == -1 && plugin.event(5)->key == -1,
            "channels 1..16 become 0..15, any becomes -1, tempo first at its frame");
    require(fromPluginEvents(plugin, second, back) == Status::unsupported_format &&
                back.size() == 5,
            "transport is reported, everything else comes back");
    for (std::size_t i = 0; i < 5; ++i) {
        const auto &a = in.events()[i], &b = back.events()[i];
        require(a.kind == b.kind && a.frame == b.frame && a.channel == b.channel &&
                    a.key == b.key && a.noteId == b.noteId && a.id == b.id && a.value == b.value &&
                    a.packet.words == b.packet.words && a.midi.data == b.midi.data &&
                    std::equal(a.sysex.begin(), a.sysex.end(), b.sysex.begin(), b.sysex.end()) &&
                    b.source == second,
                "round trip");
    }
    back.reset();
    require(fromPluginEvents(plugin, second, back, 1) == Status::unsupported_format &&
                back.size() == 0,
            "another note port");
    plugin.reset();
    in.reset();
    ok(in.add(controlEvent(0, first, 1, 1)));
    ok(in.add(noteOn(first, 1, 60)));
    require(toPluginEvents(in.events(), {}, plugin) == Status::unsupported_format &&
                plugin.size() == 1,
            "a control is reported, the note passes");
}
#endif
void audit() {
    struct Work {
        MidiInputBank bank;
        ProcessEventBuffer events;
        EventRouter router;
        ProcessTimeline timeline;
        bool good = true;
    } w;
    TempoMap map;
    const TempoPoint tempos[] = {{0, 120}, {1. / 256, 90}};
    ok(map.prepare(48000, tempos));
    ok(w.bank.prepare());
    ok(w.events.prepare());
    ok(w.router.prepare());
    ok(w.timeline.prepare(map));
    w.timeline.play(true);
    ok(w.timeline.setLoop(10, 200));
    runRealtimeAudit(
        [](void* p) noexcept {
            auto& w = *static_cast<Work*>(p);
            const std::uint8_t sysex[] = {0xf0, 0x7d, 1, 2, 3, 0xf7};
            for (unsigned block = 0; block < 50; ++block) {
                const auto now = 1000000000ull + block * 1000000ull;
                for (unsigned i = 0; i < 20; ++i) {
                    const auto key = 40 + i;
                    w.good &=
                        w.bank.ingest(i % 8, now, midiNoteOn(1, key, 100).bytes()) == Status::ok;
                    w.good &= w.bank.ingest(i % 8, now, midiNoteOff(1, key).bytes()) == Status::ok;
                    w.good &= w.bank.ingestControl(i % 8, now, i, .5) == Status::ok;
                }
                w.good &= w.bank.ingest(0, now, sysex) == Status::ok;
                if (block % 10 == 9)
                    w.good &= w.bank.invalidate(block % 8) == Status::ok;
                w.events.reset();
                w.good &= w.bank.collect({now, block * 48, 48000}, 48, w.events) == Status::ok;
                w.good &= w.timeline.advance(48) == Status::ok;
                w.router.begin(48);
                for (const auto& e : w.events.events())
                    if (w.router.admit(e)) {
                        if (noteGesture(e).action == NoteAction::release)
                            (void)w.router.release(e);
                        else
                            (void)w.router.send(block % 2, e);
                    }
                if (block == 40)
                    w.router.releaseAll();
            }
        },
        &w);
    require(w.good, "audited events");
}
} // namespace
void liveEventsRegression() {
    gestures();
    buffer();
    merging();
    chronology();
    sysex();
    collectorPolicies();
    routing();
    mpe();
    reservedRoom();
    property();
#if defined(CYAUDIOCORE_TEST_PLUGINS)
    pluginAdapter();
#endif
    audit();
}
