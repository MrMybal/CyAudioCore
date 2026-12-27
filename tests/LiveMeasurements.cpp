// Cost of the live services on this machine, without any device. Three ways to play the same
// notes with the same voice program:
//   reference    collected MIDI bytes, program installed directly in one synthesizer
//   transparent  typed events, a rule that changes nothing, router, replaceable voices and effect
//   scenario     the complete example: rule, commands, two synthesizers
// Preparation, steady blocks and replacements are timed apart. Nothing here measures CyAPL.
#include "../examples/LiveKeyboard.h"
#include <chrono>
#include <cstdio>
#include <cyaudio/modules/ProcessModule.h>
#include <stdexcept>
namespace {
using namespace cyaudio;
using Clock = std::chrono::steady_clock;
constexpr double rate = 48000;
constexpr std::size_t held = 8;
void ok(Status s) {
    if (s != Status::ok)
        throw std::runtime_error("live measurement");
}
struct Times {
    std::vector<double> ns;
    template <class F> void add(F&& f) {
        const auto begin = Clock::now();
        f();
        ns.push_back(std::chrono::duration<double, std::nano>(Clock::now() - begin).count());
    }
    void print(const char* path, const char* what, std::size_t frames) {
        std::sort(ns.begin(), ns.end());
        const auto at = [&](double q) {
            return ns[static_cast<std::size_t>(q * double(ns.size() - 1))];
        };
        std::printf("live path=%s measure=%s frames=%zu samples=%zu medianNs=%.0f p95Ns=%.0f "
                    "p99Ns=%.0f maxNs=%.0f\n",
                    path, what, frames, ns.size(), at(.5), at(.95), at(.99), ns.back());
        ns.clear();
    }
};
EventModule transparentRule() {
    EventModule m;
    m.event = [](void*, const ProcessEvent& e, EventContext& c) noexcept {
        const auto action = noteGesture(e).action;
        (void)(action == NoteAction::release ? c.router->release(e) : c.router->send(0, e));
        return EventClaim::claimed;
    };
    return m;
}
constexpr AudioPort stereo = AudioPort::named(1, ChannelFormat::stereo);
ProcessModule<float> transparentEffect() {
    ProcessModule<float> m;
    m.process = [](void*, const ProcessView<float>& v) noexcept {
        const auto& in = v.inputs[0].audio;
        const auto& out = v.outputs[0].audio;
        for (std::size_t ch = 0; ch < out.channels(); ++ch)
            if (out.channel(ch).data() != in.channel(ch).data())
                std::copy_n(in.channel(ch).begin(), v.frames, out.channel(ch).begin());
        return Status::ok;
    };
    m.inputs = m.outputs = {&stereo, 1};
    return m;
}
VoiceModule<float> program(std::uint64_t kind) {
    auto m = live::PairedTone::create(rate, live::Engine::voices, .3);
    m.state.kind = kind;
    return m;
}
struct Player {
    std::uint64_t frame = 0;
    AudioBuffer<float> audio;
    std::vector<float> heard;
    virtual ~Player() = default;
    virtual MidiInputBank& bank() = 0;
    virtual void process(std::uint64_t now, AudioBlock<float> out) = 0;
    // Same playing everywhere: held notes, then in each block a note, its end and a controller.
    void block(std::size_t frames, unsigned index, Times* times) {
        const auto time = [&](std::size_t offset) {
            return 1000000000ull + ((frame + offset) * 1000000000ull + 47999) / 48000;
        };
        const auto send = [&](std::size_t offset, const ShortMidiMessage& m) {
            ok(bank().ingest(0, time(offset), m.bytes()));
        };
        if (!index)
            for (unsigned i = 0; i < held; ++i)
                send(0, midiNoteOn(1, 72 + i, 100));
        else {
            send(0, midiNoteOn(1, 90, 100));
            send(frames / 3, midiController(1, 11, 100 + index % 20));
            send(frames / 2, midiNoteOff(1, 90));
        }
        const auto now = 1000000000ull + frame * 1000000000ull / 48000;
        if (times)
            times->add([&] { process(now, audio.block(frames)); });
        else
            process(now, audio.block(frames));
        heard.insert(heard.end(), audio.block(frames).channel(0).begin(),
                     audio.block(frames).channel(0).end());
        frame += frames;
    }
};
struct Reference : Player {
    MidiInputBank input;
    Synthesizer<float> synth;
    VoiceModule<float> tone = program(1);
    explicit Reference(std::size_t frames) {
        ok(audio.resize(2, frames));
        ok(input.prepare());
        ok(synth.prepare({rate, frames, 2}, live::Engine::voices));
        ok(synth.setMpeZones(0, 0));
        ok(synth.setRenderer({tone.context, tone.start, tone.stop, tone.render, tone.channels}));
    }
    ~Reference() override {
        synth.reset();
        tone.destroy(tone.context);
    }
    MidiInputBank& bank() override {
        return input;
    }
    void process(std::uint64_t now, AudioBlock<float> out) override {
        (void)input.collect({now, frame, rate}, static_cast<std::uint32_t>(out.frames()));
        (void)synth.process(out, input.block(0).midi);
    }
};
struct Transparent : Player {
    MidiInputBank input;
    ProcessEventBuffer events;
    EventModuleHost rule;
    EventChain chain;
    EventRouter router;
    ControlOutbox commands;
    VoiceModuleHost<float> tone;
    Synthesizer<float> synth;
    ProcessModuleHost<float> effect;
    explicit Transparent(std::size_t frames) {
        ok(audio.resize(2, frames));
        ok(input.prepare());
        ok(events.prepare());
        ok(rule.prepare());
        const EventPath paths[] = {rule.path()};
        ok(chain.prepare(paths));
        ok(router.prepare());
        ok(commands.prepare());
        VoiceModuleOptions options;
        options.voices = live::Engine::voices;
        options.channels = 2;
        ok(tone.prepare(options));
        ok(synth.prepare({rate, frames, 2}, live::Engine::voices));
        ok(synth.setMpeZones(0, 0));
        ok(synth.setRenderer(tone.renderer()));
        ProcessModuleOptions effects;
        effects.sampleRate = rate;
        effects.maxBlockFrames = frames;
        effects.inputs = effects.outputs = {stereo};
        ok(effect.prepare(effects));
        ok(rule.publish(transparentRule(), 1));
        ok(tone.publish(program(1), 1));
        ok(effect.publish(transparentEffect(), 1));
    }
    MidiInputBank& bank() override {
        return input;
    }
    void process(std::uint64_t now, AudioBlock<float> out) override {
        ProcessView<float> view;
        view.frames = static_cast<std::uint32_t>(out.frames());
        view.sampleRate = rate;
        view.renderFrame = frame;
        view.router = &router;
        view.commands = &commands;
        events.reset();
        (void)input.collect({now, frame, rate}, view.frames, events);
        router.begin(view.frames);
        (void)chain.process(events.events(), view);
        tone.beginBlock(view.frames);
        (void)synth.processEvents(out, router.output(0).events());
        const ProcessInput<float> from{out};
        ProcessOutput<float> to{out};
        view.inputs = {&from, 1};
        view.outputs = {&to, 1};
        (void)effect.process(view);
    }
};
struct Scenario : Player {
    live::Engine engine;
    explicit Scenario(std::size_t frames) {
        ok(audio.resize(2, frames));
        ok(engine.prepare({rate, frames, 2}));
        ok(engine.rule.publish(live::KeyboardRule::create(60, 12), 1));
    }
    MidiInputBank& bank() override {
        return engine.bank;
    }
    void process(std::uint64_t now, AudioBlock<float> out) override {
        (void)engine.process(now, out);
    }
};
constexpr unsigned blocks = 4000;
template <class P> std::vector<float> steady(const char* name, std::size_t frames) {
    Times times;
    std::unique_ptr<P> player;
    for (int i = 0; i < 20; ++i)
        times.add([&] { player = std::make_unique<P>(frames); });
    times.print(name, "preparation", frames);
    for (unsigned i = 0; i < 100; ++i)
        player->block(frames, i, nullptr);
    for (unsigned i = 100; i < blocks; ++i)
        player->block(frames, i, &times);
    times.print(name, "block", frames);
    return player->heard;
}
void replacements(std::size_t frames) {
    Transparent p(frames);
    unsigned index = 0;
    std::uint64_t revision = 1;
    Times publish, adopt, after;
    const auto change = [&](const char* what, auto&& send) {
        for (unsigned i = 0; i < 300; ++i) {
            publish.add([&] { send(++revision); });
            p.block(frames, index++, &adopt);
            p.block(frames, index++, &after);
            for (unsigned n = 0; n < 12; ++n) // Ends of fades, then a quiet stretch.
                p.block(frames, index++, nullptr);
            (void)p.rule.collect();
            (void)p.tone.collect();
            (void)p.effect.collect();
        }
        publish.print(what, "publish", frames);
        adopt.print(what, "replacementBlock", frames);
        after.print(what, "nextBlock", frames);
    };
    p.block(frames, index++, nullptr);
    change("rule", [&](std::uint64_t r) { ok(p.rule.publish(transparentRule(), r)); });
    change("voicesCompatible", [&](std::uint64_t r) { ok(p.tone.publish(program(1), r)); });
    change("effectFade", [&](std::uint64_t r) { ok(p.effect.publish(transparentEffect(), r)); });
    // Another state: the held notes end on their version, played once more for each measure.
    for (unsigned i = 0; i < 200; ++i) {
        ok(p.tone.publish(program(2 + i % 2), ++revision));
        p.block(frames, index++, &adopt);
        p.block(frames, index++, &after);
        for (unsigned key = 0; key < held; ++key) {
            ok(p.input.ingest(0, 1, midiNoteOff(1, 72 + key).bytes()));
            ok(p.input.ingest(0, 1, midiNoteOn(1, 72 + key, 100).bytes()));
        }
        for (unsigned n = 0; n < 40; ++n)
            p.block(frames, index++, nullptr);
        (void)p.tone.collect();
    }
    adopt.print("voicesIncompatible", "replacementBlock", frames);
    after.print("voicesIncompatible", "nextBlock", frames);
}
} // namespace
int main() {
    try {
        for (const std::size_t frames : {64u, 256u}) {
            const auto a = steady<Reference>("reference", frames);
            const auto b = steady<Transparent>("transparent", frames);
            const auto c = steady<Scenario>("scenario", frames);
            const auto start = [](const std::vector<float>& v) {
                return std::find_if(v.begin(), v.end(), [](float x) { return x != 0; }) - v.begin();
            };
            double difference = 0;
            for (std::size_t i = 0; i < a.size(); ++i)
                difference = std::max(difference, std::abs(static_cast<double>(a[i]) - b[i]));
            std::printf("live frames=%zu addedLatencyFrames transparent=%td scenario=%td "
                        "transparentMaximumDifference=%g\n",
                        frames, start(b) - start(a), start(c) - start(a), difference);
            replacements(frames);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
