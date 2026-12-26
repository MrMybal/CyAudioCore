// Acceptance of the complete example: the same classes as examples/LiveKeyboard.cpp.
#include "../examples/LiveKeyboard.h"
#include "LiveTestSupport.h"
namespace {
using namespace livetest;
constexpr double rate = 48000;
struct Rig {
    live::Engine engine;
    live::Host host;
    AudioBuffer<float> audio;
    Sink sinks[live::destinationCount];
    std::vector<ProcessEvent> heard[live::destinationCount];
    std::vector<std::pair<int, int>> midi; // Port, value of controller 21.
    std::vector<double> osc;
    std::vector<float> left, right;
    explicit Rig(std::uint32_t frames = 64) {
        ok(audio.resize(2, frames));
        ok(engine.prepare({rate, frames, 2}));
        ok(host.prepare());
        ok(engine.rule.publish(live::KeyboardRule::create(60, 12), 1));
    }
    static std::uint64_t time(std::uint64_t frame) {
        return 1000000000ull + (frame * 1000000000ull + 47999) / 48000;
    }
    void block(std::uint32_t frames) {
        const auto at = engine.renderFrame();
        ok(engine.process(1000000000ull + at * 1000000000ull / 48000, audio.block(frames)));
        for (std::size_t d = 0; d < live::destinationCount; ++d) {
            sinks[d].take(engine.router.output(d));
            for (auto e : engine.router.output(d).events()) {
                e.sysex = {};
                heard[d].push_back(e);
            }
        }
        const auto out = audio.block(frames);
        left.insert(left.end(), out.channel(0).begin(), out.channel(0).end());
        right.insert(right.end(), out.channel(1).begin(), out.channel(1).end());
        host.drain(engine.commands);
        host.sendFeedback(
            [&](live::Port port, const ShortMidiMessage& m) {
                require(m.data[0] == 0xb0 && m.data[1] == 21, "feedback on controller 21");
                midi.push_back({port, m.data[2]});
            },
            [&](const std::string& address, double value) {
                require(address == "/surface/volume", "feedback address");
                osc.push_back(value);
            });
    }
    void send(live::Port port, const ShortMidiMessage& m) {
        ok(engine.bank.ingest(port, time(engine.renderFrame()), m.bytes()));
    }
};
void rememberedNote() {
    Rig r;
    r.send(live::firstKeyboard, midiNoteOn(1, 48, 100));
    r.block(64);
    ok(r.engine.rule.publish(live::KeyboardRule::create(60, 7), 2));
    r.block(64);
    r.send(live::firstKeyboard, midiNoteOff(1, 48));
    r.block(64);
    const auto& bass = r.heard[live::bass];
    require(bass.size() == 2 && r.heard[live::lead].empty() &&
                noteGesture(bass[0]).action == NoteAction::press &&
                noteGesture(bass[1]).action == NoteAction::release &&
                noteGesture(bass[0]).note.key == 60 && noteGesture(bass[1]).note.key == 60,
            "48 + 12, then + 7: one attack and one release of 60, none of 55");
}
void twoKeyboards() {
    Rig r;
    for (const auto port : {live::firstKeyboard, live::secondKeyboard}) {
        r.send(port, midiNoteOn(1, 48, 100));
        r.send(port, midiNoteOn(1, 72, 100));
        r.send(port, midiController(1, 64, 127));
    }
    r.send(live::firstKeyboard, midiNoteOn(1, 50, 100));
    r.block(64);
    require(r.sinks[live::bass].sounding() == 2 && r.sinks[live::lead].sounding() == 1 &&
                r.sinks[live::lead].pedals() == 1,
            "both play");
    ok(r.engine.bank.invalidate(live::firstKeyboard));
    r.block(64);
    require(r.sinks[live::bass].sounding() == 1 && r.sinks[live::lead].sounding() == 1 &&
                r.sinks[live::lead].pedals() == 1 && r.engine.router.heldNotes() == 2,
            "the second keyboard keeps its notes and pedal, the first one has none left");
    r.send(live::secondKeyboard, midiNoteOn(1, 76, 100));
    r.block(64);
    require(r.sinks[live::lead].sounding() == 2, "and stays playable");
    r.send(live::firstKeyboard, midiNoteOn(1, 40, 100));
    r.block(64);
    require(r.sinks[live::bass].sounding() == 2, "the first one may come back");
    ok(r.engine.bank.invalidate(live::firstKeyboard));
    ok(r.engine.bank.invalidate(live::secondKeyboard));
    r.block(64);
    require(!r.sinks[live::bass].sounding() && !r.sinks[live::lead].sounding() &&
                !r.sinks[live::lead].pedals(),
            "no note and no pedal remains");
}
void commandsAndFeedback() {
    Rig r;
    r.send(live::firstKeyboard, midiController(1, 21, 127));
    r.send(live::firstKeyboard, midiController(1, 74, 5));
    const auto osc = [&](std::uint32_t control, double value) {
        ok(r.engine.bank.ingestControl(live::tablet, Rig::time(r.engine.renderFrame()), control,
                                       value));
    };
    osc(live::oscPlay, 1);
    osc(live::oscPlay, 1);
    r.block(64);
    osc(live::oscPlay, 1);
    // A new version of the rule must not take a button already down for a new press.
    ok(r.engine.rule.publish(live::KeyboardRule::create(60, 7), 2));
    r.block(64);
    require(r.host.volumeChanges == 1 && r.host.volume == 1 && r.host.playCommands == 1 &&
                r.heard[live::lead].size() == 1 && r.heard[live::bass].empty(),
            "one volume at 1, one free controller, one play");
    osc(live::oscPlay, 0);
    osc(live::oscPlay, 1);
    r.block(64);
    require(r.host.playCommands == 2, "next rising edge");
    require(r.midi == std::vector<std::pair<int, int>>{{live::secondKeyboard, 127}} &&
                r.osc == std::vector<double>{1},
            "everyone but the sender");
    r.midi.clear();
    r.osc.clear();
    r.host.apply({live::selectedVolume, hostOrigin, ControlGesture::value, .5}); // Mouse.
    r.block(64);
    require(r.midi == std::vector<std::pair<int, int>>{{0, 64}, {1, 64}} &&
                r.osc == std::vector<double>{.5},
            "the mouse is shown everywhere");
    r.midi.clear();
    r.osc.clear();
    // Motorised controls confirm what they were told, the tablet too: nothing moves.
    r.send(live::firstKeyboard, midiController(1, 21, 64));
    r.send(live::secondKeyboard, midiController(1, 21, 64));
    osc(live::oscVolume, .5);
    r.block(64);
    r.block(64);
    require(r.midi.empty() && r.osc.empty() && r.host.volume == .5, "no reflex, no loop");
    osc(live::oscVolume, .25);
    r.block(64);
    r.block(64);
    require(r.midi == std::vector<std::pair<int, int>>{{0, 32}, {1, 32}} && r.osc.empty() &&
                r.host.volume == .25,
            "the tablet is not told its own value");
    osc(live::oscVolume, 1.5);
    r.block(64);
    require(r.osc == std::vector<double>{1}, "except when the host corrected it");
}
// The same playing gives the same events, at the same frames, and the same sound.
void blockSizes() {
    std::unique_ptr<Rig> reference;
    double difference = 0;
    for (const std::uint32_t size : {512u, 1u, 17u, 64u}) {
        auto r = std::make_unique<Rig>(size);
        struct Dated {
            std::uint64_t frame;
            ShortMidiMessage message;
        };
        const Dated played[] = {{0, midiNoteOn(1, 48, 100)},  {16, midiNoteOn(1, 64, 90)},
                                {17, midiPitchBend(1, 9000)}, {511, midiNoteOff(1, 64)},
                                {512, midiNoteOn(1, 67, 80)}, {513, midiController(1, 7, 50)},
                                {700, midiNoteOff(1, 48)},    {1535, midiNoteOff(1, 67)}};
        for (const auto& p : played)
            ok(r->engine.bank.ingest(0, Rig::time(p.frame), p.message.bytes()));
        for (std::uint64_t at = 0; at < 2048;) {
            const auto n = static_cast<std::uint32_t>(std::min<std::uint64_t>(size, 2048 - at));
            const auto before = r->heard[0].size(), beforeLead = r->heard[1].size();
            r->block(n);
            for (auto i = before; i < r->heard[0].size(); ++i)
                r->heard[0][i].frame += static_cast<std::uint32_t>(at);
            for (auto i = beforeLead; i < r->heard[1].size(); ++i)
                r->heard[1][i].frame += static_cast<std::uint32_t>(at);
            at += n;
        }
        if (!reference) {
            require(r->heard[0].size() == 2 && r->heard[1].size() == 6 &&
                        r->heard[0][1].frame == 700 && r->heard[1][5].frame == 1535,
                    "reference dates");
            reference = std::move(r);
            continue;
        }
        for (std::size_t d = 0; d < live::destinationCount; ++d) {
            require(r->heard[d].size() == reference->heard[d].size(), "same events");
            for (std::size_t i = 0; i < r->heard[d].size(); ++i)
                require(r->heard[d][i].frame == reference->heard[d][i].frame &&
                            r->heard[d][i].midi.data == reference->heard[d][i].midi.data,
                        "same absolute dates in blocks of " + std::to_string(size));
        }
        for (std::size_t i = 0; i < 2048; ++i)
            difference = std::max({difference, std::abs(double(r->left[i]) - reference->left[i]),
                                   std::abs(double(r->right[i]) - reference->right[i])});
    }
    require(difference < 1e-6, "same sound, difference " + std::to_string(difference));
}
void audit() {
    Rig r;
    struct Work {
        Rig& r;
        bool good = true;
    } w{r};
    ok(r.engine.rule.publish(live::KeyboardRule::create(60, 5), 2));
    for (auto& t : r.engine.tones)
        ok(t.publish(live::PairedTone::create(rate, live::Engine::voices, .9), 2));
    runRealtimeAudit(
        [](void* p) noexcept {
            auto& w = *static_cast<Work*>(p);
            auto& bank = w.r.engine.bank;
            for (unsigned i = 0; i < 100; ++i) {
                const auto now = Rig::time(w.r.engine.renderFrame());
                const auto key = 40 + i % 40;
                w.good &= bank.ingest(i % 2, now, midiNoteOn(1, key, 100).bytes()) == Status::ok;
                w.good &= bank.ingest(i % 2, now, midiController(1, 21, i).bytes()) == Status::ok;
                w.good &= bank.ingestControl(2, now, 1, i % 2) == Status::ok;
                if (i > 3)
                    w.good &= bank.ingest(i % 2, now, midiNoteOff(1, 40 + (i - 2) % 40).bytes()) ==
                              Status::ok;
                if (i == 50)
                    w.good &= bank.invalidate(1) == Status::ok;
                w.good &= w.r.engine.process(now, w.r.audio.block(64)) == Status::ok;
                w.r.host.drain(w.r.engine.commands);
            }
        },
        &w);
    require(w.good && r.engine.rule.activeRevision() == 2, "audited scenario");
}
} // namespace
void liveScenarioRegression() {
    rememberedNote();
    twoKeyboards();
    commandsAndFeedback();
    blockSizes();
    audit();
}
