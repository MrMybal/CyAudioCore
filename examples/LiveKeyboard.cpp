// Plays the scenario of LiveKeyboard.h on a simulated clock and prints what comes out.
// The exit code is 0 when the note, the command and the returns are the expected ones.
#include "LiveKeyboard.h"
#include <cstdio>
namespace {
constexpr double rate = 48000;
constexpr std::uint32_t blockFrames = 480; // 10 ms.
int failures = 0;
void check(bool condition, const char* what) {
    std::printf("  %s %s\n", condition ? "ok  " : "FAIL", what);
    failures += !condition;
}
struct Session {
    live::Engine engine;
    live::Host host;
    cyaudio::AudioBuffer<float> audio;
    std::vector<cyaudio::ShortMidiMessage> notes[live::destinationCount];
    std::uint64_t now = 1'000'000'000;
    double peak = 0;
    void midi(live::Port port, const cyaudio::ShortMidiMessage& message) {
        check(engine.bank.ingest(port, now, message.bytes()) == cyaudio::Status::ok, "MIDI input");
    }
    void osc(live::OscControl control, double value) {
        check(engine.bank.ingestControl(live::tablet, now, control, value) == cyaudio::Status::ok,
              "OSC input, already decoded");
    }
    void block() {
        check(engine.process(now, audio.block()) == cyaudio::Status::ok, "10 ms rendered");
        now += 10'000'000;
        const char* names[] = {"bass", "lead"};
        for (std::size_t d = 0; d < live::destinationCount; ++d)
            for (const auto& e : engine.router.output(d).events()) {
                std::printf("  -> %s: %02x %d %d at frame %u\n", names[d], e.midi.data[0],
                            e.midi.data[1], e.midi.data[2], e.frame);
                notes[d].push_back(e.midi);
            }
        peak = 0;
        for (const auto sample : audio.block().channel(0))
            peak = std::max(peak, std::abs(static_cast<double>(sample)));
        host.drain(engine.commands);
    }
};
} // namespace
int main() {
    using cyaudio::Status;
    Session s;
    if (s.audio.resize(2, blockFrames) != Status::ok ||
        s.engine.prepare({rate, blockFrames, 2}) != Status::ok || s.host.prepare() != Status::ok ||
        s.engine.rule.publish(live::KeyboardRule::create(60, 12), 1) != Status::ok)
        return 2;
    std::puts("Low key 48: the bass plays 60.");
    s.midi(live::firstKeyboard, cyaudio::midiNoteOn(1, 48, 100));
    s.block();
    s.block();
    check(s.peak > .001, "the bass sounds");
    std::puts("The rule becomes +7 and the tone brighter while the key is down.");
    check(s.engine.rule.publish(live::KeyboardRule::create(60, 7), 2) == Status::ok, "new rule");
    check(s.engine.tones[live::bass].publish(
              live::PairedTone::create(rate, live::Engine::voices, .6), 2) == Status::ok,
          "new tone");
    s.block();
    check(s.peak > .001, "the held note goes on");
    std::puts("Key 48 is lifted: 60 stops, not 55.");
    s.midi(live::firstKeyboard, cyaudio::midiNoteOff(1, 48));
    s.block();
    const auto& bass = s.notes[live::bass];
    check(bass.size() == 2 && bass[0].data[1] == 60 && bass[1].data[1] == 60, "one 60, released");
    std::puts("Knob 21 to the maximum, a free controller, then a tablet button held twice.");
    s.midi(live::firstKeyboard, cyaudio::midiController(1, 21, 127));
    s.midi(live::firstKeyboard, cyaudio::midiController(1, 74, 90));
    s.osc(live::oscPlay, 1);
    s.osc(live::oscPlay, 1);
    s.block();
    check(s.host.volume == 1 && s.host.volumeChanges == 1, "one volume change, to 1");
    check(s.host.playCommands == 1, "one play command");
    check(s.notes[live::lead].size() == 1, "the free controller reaches the lead once");
    int returned = 0;
    const auto midi = [&](live::Port port, const cyaudio::ShortMidiMessage& m) {
        std::printf("  <- keyboard %d: controller %d = %d\n", port + 1, m.data[1], m.data[2]);
        ++returned;
    };
    const auto osc = [&](const char* address, double value) {
        std::printf("  <- tablet: %s %.3f\n", address, value);
        ++returned;
    };
    s.host.sendFeedback(midi, osc);
    check(returned == 2, "the other keyboard and the tablet are told, not the sender");
    std::puts("The mouse sets the volume to 0.25.");
    s.host.apply({live::selectedVolume, cyaudio::hostOrigin, cyaudio::ControlGesture::value, .25});
    returned = 0;
    s.host.sendFeedback(midi, osc);
    check(returned == 3, "every surface is told");
    std::puts("The first keyboard confirms the position it was given.");
    s.midi(live::firstKeyboard, cyaudio::midiController(1, 21, 32));
    s.block();
    returned = 0;
    s.host.sendFeedback(midi, osc);
    check(returned == 0 && s.host.volume == .25, "no echo and no loop");
    (void)s.engine.rule.collect();
    for (auto& tone : s.engine.tones)
        (void)tone.collect();
    std::printf("%s\n", failures ? "Some results are not the expected ones." : "All as expected.");
    return failures != 0;
}
