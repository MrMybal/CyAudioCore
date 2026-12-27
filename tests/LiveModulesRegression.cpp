#include "LiveTestSupport.h"
#include <atomic>
#include <cmath>
#include <cstring>
#include <cyaudio/modules/EventModule.h>
#include <cyaudio/modules/ProcessModule.h>
#include <cyaudio/synthesis/VoiceModule.h>
#include <numbers>
#include <thread>
#include <vector>
namespace {
using namespace livetest;
constexpr EventSource source{0, 1};

struct Life {
    std::atomic<int> alive{0};
    std::atomic<unsigned> misuse{0};
};
struct Token {
    void* context = nullptr;
    void (*destroy)(void*) noexcept = nullptr;
};
void exchange() {
    Life life;
    struct Object {
        Life* life;
    };
    const auto make = [&] {
        ++life.alive;
        return Token{new Object{&life}, [](void* p) noexcept {
                         auto* o = static_cast<Object*>(p);
                         --o->life->alive;
                         delete o;
                     }};
    };
    {
        ModuleExchange<Token> versions;
        auto spare = make();
        require(versions.publish(spare, 1) == Status::not_prepared, "not prepared");
        require(versions.prepare(1) == Status::invalid_spec, "at least two versions");
        ok(versions.prepare(2));
        ok(versions.publish(spare, 10));
        spare = make();
        require(versions.publish(spare, 10) == Status::incompatible_version &&
                    versions.publish(spare, 9) == Status::incompatible_version && life.alive == 2,
                "an obsolete version is refused and stays with its owner");
        // A burst before the audio thread looks leaves one version waiting.
        ok(versions.publish(spare, 11));
        for (std::uint64_t r = 12; r < 1000; ++r)
            ok(versions.publish(make(), r));
        require(life.alive == 1, "superseded versions destroyed at once");
        const auto active = versions.take();
        require(active >= 0 && versions.revision(active) == 999 && versions.take() < 0, "newest");
        ok(versions.publish(make(), 1000));
        const auto next = versions.take();
        spare = make();
        require(versions.publish(spare, 1001) == Status::update_queue_full && life.alive == 3,
                "every slot in use: refused, nothing destroyed");
        versions.retire(active);
        require(life.alive == 3, "never destroyed by the audio thread");
        ok(versions.publish(spare, 1001));
        require(life.alive == 2 && versions.revision(next) == 1000, "retired version recycled");
    }
    require(life.alive == 0, "everything destroyed exactly once");
}

struct Rule {
    Life* life;
    int transposition;
    std::uint32_t count = 0;
    static EventModule create(Life& life, int transposition, std::uint64_t kind) {
        ++life.alive;
        EventModule m;
        m.context = new Rule{&life, transposition};
        m.event = [](void* p, const ProcessEvent& e, EventContext& c) noexcept {
            auto& rule = *static_cast<Rule*>(p);
            ++rule.count;
            const auto action = noteGesture(e).action;
            if (action == NoteAction::press) {
                auto out = e;
                (void)transposeNote(out, rule.transposition);
                (void)c.router->send(0, e, out);
            } else if (action != NoteAction::none)
                (void)c.router->release(e);
            else
                (void)c.router->send(0, e, controller(source, 1, 1, rule.count, e.frame));
            return EventClaim::claimed;
        };
        m.destroy = [](void* p) noexcept {
            auto* rule = static_cast<Rule*>(p);
            --rule->life->alive;
            delete rule;
        };
        if (kind) {
            m.state.kind = kind;
            m.state.bytes = sizeof(count);
            m.state.save = [](void* p, std::size_t, std::span<std::byte> out) noexcept {
                std::memcpy(out.data(), &static_cast<Rule*>(p)->count, out.size());
                return true;
            };
            m.state.load = [](void* p, std::size_t, std::span<const std::byte> in) noexcept {
                std::memcpy(&static_cast<Rule*>(p)->count, in.data(), in.size());
                return true;
            };
        }
        return m;
    }
};
void eventRules() {
    Life life;
    {
        EventModuleHost host;
        ok(host.prepare(3, 8));
        const EventPath paths[] = {host.path()};
        EventChain chain;
        ok(chain.prepare(paths));
        EventRouter router;
        ok(router.prepare());
        EventContext context;
        context.frames = 16;
        context.router = &router;
        Sink sink;
        const auto run = [&](const ProcessEvent& e) {
            router.begin(16);
            ok(chain.process({&e, 1}, context));
            sink.take(router.output(0));
            return router.output(0).size() ? router.output(0).events().back() : ProcessEvent{};
        };
        run(noteOn(source, 1, 40));
        require(!sink.attacks && !host.activeRevision(), "no rule yet: events pass");
        ok(host.publish(Rule::create(life, 12, 7), 1));
        require(noteGesture(run(noteOn(source, 1, 48))).note.key == 60 &&
                    host.activeRevision() == 1,
                "first rule");
        ok(host.publish(Rule::create(life, 7, 7), 2));
        require(noteGesture(run(noteOff(source, 1, 48))).note.key == 60 && sink.releases == 1 &&
                    !sink.sounding(),
                "attack by one version, release by the next: same note");
        require(run(controller(source, 1, 1, 0)).midi.data[2] == 3, "compatible state continues");
        ok(host.publish(Rule::create(life, 7, 8), 3));
        require(run(controller(source, 1, 1, 0)).midi.data[2] == 1, "another state starts afresh");
        auto refused = Rule::create(life, 0, 9);
        refused.state.bytes = 9;
        require(host.publish(refused, 4) == Status::invalid_argument, "state too large");
        refused.state.bytes = 4;
        require(host.publish(refused, 3) == Status::incompatible_version, "obsolete");
        refused.event = nullptr;
        require(host.publish(refused, 4) == Status::invalid_argument, "no function");
        refused.destroy(refused.context);
        require(run(controller(source, 1, 1, 0)).midi.data[2] == 2 && host.activeRevision() == 3,
                "the current rule survives every refusal");
        for (std::uint64_t r = 10; r < 60; ++r)
            ok(host.publish(Rule::create(life, 0, 0), r));
        run(noteOn(source, 1, 50));
        require(host.activeRevision() == 59 && host.collect() == 1 && life.alive == 1,
                "a burst leaves the newest alone");
    }
    require(!life.alive, "rules destroyed once");
}

constexpr AudioPort stereoPort = AudioPort::named(1, ChannelFormat::stereo);
// Constant or sine effect, whose events are counted globally to find duplicates.
struct Effect {
    double level, step;
    unsigned* events;
    bool generator, fails = false;
    double phase = 0;
    static ProcessModule<float> create(double level, unsigned& events, std::uint64_t kind = 0,
                                       bool generator = true, bool fails = false) {
        ProcessModule<float> m;
        m.context = new Effect{level, .05, &events, generator, fails};
        m.inputs = m.outputs = {&stereoPort, 1};
        m.process = [](void* p, const ProcessView<float>& view) noexcept {
            auto& e = *static_cast<Effect*>(p);
            *e.events += static_cast<unsigned>(view.events.size());
            if (view.events.empty() && view.router)
                *e.events += 1000; // A fading version must not see the router.
            const auto& input = view.inputs[0];
            const auto& output = view.outputs[0].audio;
            for (std::size_t i = 0; i < view.frames; ++i) {
                const auto sine = e.generator ? std::sin(e.phase) : 1.;
                e.phase = std::fmod(e.phase + e.step, 2 * std::numbers::pi);
                for (std::size_t ch = 0; ch < output.channels(); ++ch)
                    output.channel(ch)[i] = static_cast<float>(
                        e.level * sine * (input.connected ? input.audio.channel(ch)[i] : 1.f));
            }
            return e.fails ? Status::io_error : Status::ok;
        };
        m.destroy = [](void* p) noexcept { delete static_cast<Effect*>(p); };
        if (kind) {
            m.state.kind = kind;
            m.state.bytes = sizeof(double);
            m.state.save = [](void* p, std::size_t, std::span<std::byte> out) noexcept {
                std::memcpy(out.data(), &static_cast<Effect*>(p)->phase, out.size());
                return true;
            };
            m.state.load = [](void* p, std::size_t, std::span<const std::byte> in) noexcept {
                std::memcpy(&static_cast<Effect*>(p)->phase, in.data(), in.size());
                return true;
            };
        }
        return m;
    }
};
double largestStep(std::span<const float> v) {
    double step = 0;
    for (std::size_t i = 1; i < v.size(); ++i)
        step = std::max(step, std::abs(static_cast<double>(v[i]) - v[i - 1]));
    return step;
}
void effects() {
    constexpr std::size_t frames = 64;
    unsigned events = 0;
    AudioBuffer<float> audio;
    ok(audio.resize(2, frames));
    const auto run = [&](ProcessModuleHost<float>& host, std::vector<float>* out = nullptr,
                         std::span<const ProcessEvent> list = {}, bool inPlace = false) {
        ProcessView<float> view;
        view.frames = frames;
        ProcessInput<float> input{{}, false};
        ProcessOutput<float> output{audio.block()};
        view.inputs = {&input, 1};
        view.outputs = {&output, 1};
        if (inPlace) {
            for (std::size_t ch = 0; ch < 2; ++ch)
                std::fill(audio.block().channel(ch).begin(), audio.block().channel(ch).end(), 1.f);
            input = {audio.block()};
        }
        view.events = list;
        const auto status = host.process(view);
        if (out)
            out->insert(out->end(), audio.block().channel(1).begin(),
                        audio.block().channel(1).end());
        return status;
    };
    ProcessModuleOptions options;
    options.maxBlockFrames = frames;
    options.inputs = options.outputs = {stereoPort};
    // Steady level 1 then -1: the longest step is the one of the fade.
    for (const std::size_t fade : {0u, 100u}) {
        ProcessModuleHost<float> host;
        require(run(host) == Status::not_prepared, "not prepared");
        options.fadeFrames = fade;
        ok(host.prepare(options));
        require(run(host) == Status::not_prepared && audio.block().channel(0)[5] == 0, "silence");
        events = 0;
        std::vector<float> signal;
        ok(host.publish(Effect::create(1, events, 0, false), 1));
        ok(run(host, &signal, {}, true));
        require(!host.fading() && signal[0] == 1, "the first version starts at once");
        ok(host.publish(Effect::create(-1, events, 0, false), 2));
        const ProcessEvent list[] = {noteOn(source, 1, 60), noteOff(source, 1, 60)};
        ok(run(host, &signal, list, true));
        require(events == 2 && host.fading() == (fade != 0) && host.activeRevision() == 2,
                "events go to one version only");
        ok(host.publish(Effect::create(.5, events, 0, false), 3));
        ok(run(host, &signal, {}, true));
        require(host.activeRevision() == (fade ? 2 : 3), "at most two versions at once");
        for (int i = 0; i < 3; ++i)
            ok(run(host, &signal, {}, true));
        require(host.activeRevision() == 3 && !host.fading() && signal.back() == .5f, "settled");
        const auto step = largestStep(signal);
        require(fade ? step < 2. / 100 : step == 2, "discontinuity " + std::to_string(step));
        if (fade)
            for (std::size_t i = 0; i < 100; ++i)
                require(std::abs(signal[64 + i] - (1 - 2 * (i + 1.) / 101)) < 1e-6, "linear fade");
    }
    // Same program and state: replacing it changes no sample at all.
    ProcessModuleHost<float> kept, reference;
    std::vector<float> a, b;
    for (auto* host : {&kept, &reference}) {
        ok(host->prepare(options));
        ok(host->publish(Effect::create(1, events, 5), 1));
    }
    for (std::uint64_t i = 0; i < 12; ++i) {
        if (i % 4 == 2)
            ok(kept.publish(Effect::create(1, events, 5), i));
        ok(run(kept, &a));
        ok(run(reference, &b));
    }
    require(a == b && kept.activeRevision() == 10, "compatible replacement is inaudible");
    // A failing newcomer reports its error; a failing old version does not disturb the new one.
    ok(kept.publish(Effect::create(1, events, 0, true, true), 20));
    require(run(kept) == Status::io_error, "error returned as is");
    ok(kept.publish(Effect::create(.25, events, 0, false), 21));
    for (int i = 0; i < 2; ++i)
        (void)run(kept);
    ok(run(kept, &a));
    require(kept.activeRevision() == 21 && a.back() == .25f, "recovery by the next version");
}

// Voice program whose left and right channels are different, and which watches its own use.
struct Program {
    Life* life;
    std::vector<double> phase;
    std::vector<int> started;
    double level;
    std::size_t channels;
    static VoiceModule<float> create(Life& life, double level, std::size_t channels,
                                     std::uint64_t kind = 0, std::size_t voices = 4) {
        ++life.alive;
        VoiceModule<float> m;
        m.context = new Program{&life, std::vector<double>(voices), std::vector<int>(voices), level,
                                channels};
        m.channels = channels;
        m.voices = voices;
        m.start = [](void* p, const SynthVoiceInfo& v) noexcept {
            auto& self = *static_cast<Program*>(p);
            self.life->misuse += self.started[v.index]++ != 0;
            self.phase[v.index] = 0;
        };
        m.stop = [](void* p, const SynthVoiceInfo& v) noexcept {
            auto& self = *static_cast<Program*>(p);
            self.life->misuse += --self.started[v.index] != 0;
        };
        m.render = &render;
        m.destroy = [](void* p) noexcept {
            auto* self = static_cast<Program*>(p);
            for (const auto s : self->started)
                self->life->misuse += s != 0;
            --self->life->alive;
            delete self;
        };
        if (kind) {
            m.state.kind = kind;
            m.state.bytes = sizeof(double);
            m.state.save = [](void* p, std::size_t v, std::span<std::byte> out) noexcept {
                std::memcpy(out.data(), &static_cast<Program*>(p)->phase[v], out.size());
                return true;
            };
            m.state.load = [](void* p, std::size_t v, std::span<const std::byte> in) noexcept {
                auto& self = *static_cast<Program*>(p);
                self.life->misuse += self.started[v]++ != 0;
                std::memcpy(&self.phase[v], in.data(), in.size());
                return true;
            };
        }
        return m;
    }
    static Status render(void* p, const SynthVoiceInfo& v, AudioBlock<float> out) noexcept {
        auto& self = *static_cast<Program*>(p);
        self.life->misuse += self.started[v.index] != 1 || out.channels() != self.channels;
        auto& phase = self.phase[v.index];
        for (std::size_t i = 0; i < out.frames(); ++i) {
            out.channel(0)[i] = static_cast<float>(self.level * std::sin(phase));
            if (out.channels() == 2)
                out.channel(1)[i] = static_cast<float>(self.level * .5 * std::cos(3 * phase));
            phase += 2 * std::numbers::pi * v.frequency / 48000;
        }
        return Status::ok;
    }
};
struct Voices {
    static constexpr std::size_t frames = 64;
    Synthesizer<float> synth;
    VoiceModuleHost<float> host;
    AudioBuffer<float> audio;
    std::vector<float> left, right;
    ProcessEventBuffer events;
    explicit Voices(const VoiceModuleOptions& options, std::size_t outputs = 2,
                    double release = 0) {
        ok(synth.prepare({48000, frames, outputs}, options.voices));
        ok(synth.setMpeZones(0, 0));
        SynthParameters p;
        p.gain = 1;
        p.envelope = {0, 0, 1, release};
        ok(synth.setParameters(p));
        ok(host.prepare(options));
        ok(synth.setRenderer(host.renderer()));
        ok(audio.resize(outputs, frames));
        ok(events.prepare(16, 16));
    }
    void run(std::initializer_list<ProcessEvent> list = {}) {
        events.reset();
        for (const auto& e : list)
            ok(events.add(e));
        host.beginBlock(frames);
        ok(synth.processEvents(audio.block(), events.events()));
        left.insert(left.end(), audio.block().channel(0).begin(), audio.block().channel(0).end());
        const auto last = audio.block().channel(audio.block().channels() - 1);
        right.insert(right.end(), last.begin(), last.end());
    }
    double peak() const {
        double p = 0;
        for (const auto v : audio.block().channel(0))
            p = std::max(p, std::abs(static_cast<double>(v)));
        return p;
    }
};
VoiceModuleOptions options(std::size_t channels, std::uint64_t ending = 0,
                           std::size_t versions = 4) {
    VoiceModuleOptions o;
    o.voices = 4;
    o.channels = channels;
    o.versions = versions;
    o.endingFrames = ending;
    o.fadeFrames = 32;
    return o;
}
void stereoVoices() {
    Life life;
    {
        const auto gain = static_cast<float>(std::sqrt(.5));
        // A mono renderer installed directly, the same behind a mono host and a stereo host.
        Voices direct(options(1)), mono(options(1)), wide(options(2));
        auto program = Program::create(life, 1, 1);
        SynthVoiceRenderer<float> renderer{program.context, program.start, program.stop,
                                           program.render};
        ok(direct.synth.setRenderer(renderer));
        ok(mono.host.publish(Program::create(life, 1, 1), 1));
        ok(wide.host.publish(Program::create(life, 1, 1), 1));
        for (auto* v : {&direct, &mono, &wide}) {
            v->run({noteOn(source, 1, 60, 5), noteOn(source, 1, 67, 9)});
            v->run({controller(source, 1, 10, 20, 7), noteOff(source, 1, 60, 30)});
            v->run({noteOff(source, 1, 67, 3)});
        }
        require(direct.left == mono.left && direct.right == mono.right &&
                    direct.left == wide.left && direct.right == wide.right,
                "mono voices are the same bit for bit");
        direct.synth.reset();
        program.destroy(program.context);
        // Stereo: each side is its own signal with its own pan gain, nothing is mixed.
        Voices stereo(options(2));
        ok(stereo.host.publish(Program::create(life, 1, 2), 1));
        stereo.run({noteOn(source, 1, 69, 0, 127)});
        for (std::size_t i = 0; i < Voices::frames; ++i) {
            const auto phase = 2 * std::numbers::pi * 440 / 48000 * static_cast<double>(i);
            require(std::abs(stereo.left[i] - gain * std::sin(phase)) < 1e-5 &&
                        std::abs(stereo.right[i] - gain * .5 * std::cos(3 * phase)) < 1e-5,
                    "left and right kept apart");
        }
        stereo.run({controller(source, 1, 10, 0)});
        require(stereo.peak() > .9 && std::all_of(stereo.right.end() - 64, stereo.right.end(),
                                                  [](float v) { return v == 0; }),
                "full left pan silences only the right");
        stereo.run({noteOff(source, 1, 69, 10)});
        require(!stereo.synth.activeVoices(), "end of voice");
        Voices narrow(options(1), 1);
        auto wrong = Program::create(life, 1, 2);
        require(narrow.host.publish(wrong, 1) == Status::channel_mismatch, "stereo in mono host");
        wrong.destroy(wrong.context);
        SynthVoiceRenderer<float> bad{};
        bad.channels = 2;
        require(narrow.synth.setRenderer(bad) == Status::channel_mismatch, "stereo in mono synth");
        bad.channels = 3;
        require(narrow.synth.setRenderer(bad) == Status::invalid_argument, "one or two channels");
        // Envelope: a release of 10 ms is applied to both sides alike.
        Voices shaped(options(2), 2, .01);
        ok(shaped.host.publish(Program::create(life, 1, 2), 1));
        shaped.run({noteOn(source, 1, 69, 0, 127)});
        shaped.run({noteOff(source, 1, 69)});
        require(shaped.synth.activeVoices() == 1, "releasing");
        for (int i = 0; i < 8; ++i)
            shaped.run();
        require(!shaped.synth.activeVoices() && !shaped.peak() && !shaped.host.endingVoices(),
                "voice ends with its envelope");
        // Stealing: five attacks on four voices, every start has its stop.
        for (unsigned key = 60; key < 65; ++key)
            shaped.run({noteOn(source, 1, key)});
        require(shaped.synth.stolenVoices() == 1 && shaped.synth.activeVoices() == 4, "stolen");
        require(largestStep(shaped.left) < .5, "stealing stays faded");
        shaped.synth.reset();
    }
    require(!life.alive && !life.misuse, "starts, stops and destructions match");
}
void voiceReplacement() {
    Life life;
    {
        // Compatible state: held notes move to the new version without a break.
        Voices changed(options(2)), reference(options(2));
        for (auto* v : {&changed, &reference})
            ok(v->host.publish(Program::create(life, 1, 2, 5), 1));
        for (std::uint64_t block = 0; block < 12; ++block) {
            if (block % 3 == 2)
                ok(changed.host.publish(Program::create(life, 1, 2, 5), block));
            for (auto* v : {&changed, &reference})
                if (block == 0)
                    v->run({noteOn(source, 1, 60), noteOn(source, 1, 64, 20)});
                else if (block == 7)
                    v->run({noteOff(source, 1, 60, 11)});
                else
                    v->run();
        }
        require(changed.left == reference.left && changed.right == reference.right &&
                    changed.host.activeRevision() == 11 && !changed.host.endingVoices(),
                "identical samples across three replacements");
        require(changed.synth.setRenderer({}) == Status::transition_in_progress,
                "setRenderer keeps its contract while voices sound");
        // Incompatible state: the held note ends on its version, new attacks use the new one.
        Voices v(options(2, 0, 2));
        ok(v.host.publish(Program::create(life, 1, 2, 5), 1));
        v.run({noteOn(source, 1, 69, 0, 127)});
        ok(v.host.publish(Program::create(life, .25, 2, 6), 2));
        const auto from = v.left.size();
        v.run();
        for (std::size_t i = from; i < v.left.size(); ++i)
            require(std::abs(v.left[i] - std::sqrt(.5) * std::sin(2 * std::numbers::pi * 440 /
                                                                  48000 * static_cast<double>(i))) <
                        1e-5,
                    "held note unchanged");
        require(v.host.endingVoices() == 1 && v.host.activeRevision() == 2, "two versions");
        // Both slots are busy: a third version is refused and playing goes on.
        auto third = Program::create(life, .5, 2, 6);
        require(v.host.publish(third, 3) == Status::update_queue_full, "bounded coexistence");
        v.run({noteOff(source, 1, 69), noteOn(source, 1, 69, 0, 127)});
        require(!v.host.endingVoices() && std::abs(v.peak() - .25 * std::sqrt(.5)) < .02,
                "new attack on the new version");
        ok(v.host.publish(third, 3));
        v.run();
        require(v.host.activeRevision() == 3 && !v.host.endingVoices(), "accepted afterwards");
        v.synth.reset();
        // An old version that lasts too long fades out; the key stays down, silent.
        Voices limited(options(2, 128));
        ok(limited.host.publish(Program::create(life, 1, 2), 1));
        limited.run({noteOn(source, 1, 69, 0, 127)});
        ok(limited.host.publish(Program::create(life, 1, 2), 2));
        limited.run();
        limited.run();
        require(limited.host.endingVoices() == 1 && limited.peak() > .5, "allowed two blocks");
        limited.run();
        require(!limited.host.endingVoices() && limited.audio.block().channel(0)[40] == 0 &&
                    largestStep(limited.left) < .1,
                "faded out without a click");
        limited.run({noteOn(source, 1, 72, 0, 127)});
        require(limited.synth.activeVoices() == 2 && limited.peak() > .5, "still playable");
        limited.run({noteOff(source, 1, 69), noteOff(source, 1, 72)});
        require(!limited.synth.activeVoices(), "keys lifted");
        // Burst while notes are held: nothing is lost, only the newest is heard.
        for (std::uint64_t r = 10; r < 200; ++r) {
            const auto m = Program::create(life, 1, 2);
            const auto status = limited.host.publish(m, r);
            if (status != Status::ok) {
                require(status == Status::update_queue_full, "refused cleanly");
                m.destroy(m.context);
            }
            if (r % 3 == 0)
                limited.run(
                    {r % 2 ? noteOn(source, 1, 60 + r % 12) : noteOff(source, 1, 60 + r % 12)});
            require(life.alive <= 12, "bounded versions");
        }
        limited.synth.reset();
        limited.run();
        require(!limited.host.endingVoices(), "settled");
    }
    require(!life.alive && !life.misuse, "starts, stops and destructions match");
}
// Identity, expression and equivalence of the typed input of the synthesizer.
void typedNotes() {
    Synthesizer<double> a, b;
    for (auto* s : {&a, &b}) {
        ok(s->prepare({48000, 64, 2}, 8));
        ok(s->setMpeZones(0, 0));
    }
    AudioBuffer<double> x, y;
    ok(x.resize(2, 64));
    ok(y.resize(2, 64));
    UmpBuffer ump;
    ok(ump.prepare(8));
    const UmpPacket packets[] = {umpNote(true, 3, 2, 60, 0x1234), umpPitch(3, 2, 0xa0000000u, 60),
                                 umpController(3, 2, 64, 0xffffffffu), umpNote(false, 3, 2, 60, 0)};
    std::vector<ProcessEvent> events;
    for (std::uint32_t i = 0; i < 4; ++i) {
        ok(ump.add(i * 10, packets[i]));
        events.push_back(umpEvent(i * 10, source, packets[i]));
    }
    ok(a.process(x.block(), nullptr, &ump));
    ok(b.processEvents(y.block(), events));
    for (std::size_t ch = 0; ch < 2; ++ch)
        for (std::size_t i = 0; i < 64; ++i)
            require(x.block().channel(ch)[i] == y.block().channel(ch)[i], "same render as UMP");
    b.reset();
    ProcessEvent n;
    n.kind = ProcessEventKind::noteOn;
    n.channel = 1;
    n.key = 69;
    n.value = 1;
    n.noteId = 1;
    auto m = n;
    m.noteId = 2;
    auto tune = m;
    tune.kind = ProcessEventKind::noteExpression;
    tune.id = static_cast<std::uint32_t>(NoteExpression::tuning);
    tune.value = 12;
    events = {n, m, tune};
    ok(b.processEvents(y.block(), events));
    require(b.activeVoices() == 2 && b.voice(0).noteId == 1 && b.voice(0).frequency == 440 &&
                std::abs(b.voice(1).frequency - 880) < 1e-9,
            "expression reaches one note");
    n.kind = ProcessEventKind::noteChoke;
    n.key = -1;
    events = {n};
    ok(b.processEvents(y.block(), events));
    require(b.activeVoices() == 1 && b.voice(1).active, "choked by identity");
    auto late = m;
    late.frame = 64;
    events = {late};
    require(b.processEvents(y.block(), events) == Status::invalid_argument, "outside the block");
}
// Publishing, collecting and rendering at the same time, as an editor and a callback do.
void threads() {
    Life life;
    {
        Voices v(options(2, 256));
        std::atomic<bool> done{false};
        std::uint64_t accepted = 0;
        std::thread control([&] {
            for (std::uint64_t r = 1; r < 3000; ++r) {
                const auto m = Program::create(life, 1, 1 + r % 2, r % 5 ? 5 : 0);
                if (v.host.publish(m, r) == Status::ok)
                    accepted = r;
                else
                    m.destroy(m.context);
                if (r % 4 == 0)
                    (void)v.host.collect();
                if (r % 16 == 0)
                    std::this_thread::yield();
            }
            done = true;
        });
        std::string failure;
        try {
            for (unsigned block = 0; !done || block < 200; ++block) {
                v.left.clear();
                v.right.clear();
                const auto key = 60 + block % 7;
                block % 3 ? v.run({noteOn(source, 1, key)}) : v.run({noteOff(source, 1, key)});
            }
        } catch (const std::exception& e) {
            failure = e.what();
        }
        control.join();
        require(failure.empty(), failure);
        v.synth.reset();
        for (int i = 0; i < 8; ++i)
            v.run();
        require(v.host.activeRevision() == accepted, "the last accepted version is active");
    }
    require(!life.alive && !life.misuse, "no version used after its end");
}
void audit() {
    Life life;
    {
        struct Work {
            Voices voices{options(2, 128, 16)};
            ProcessModuleHost<float> effect;
            bool good = true;
        } w;
        unsigned events = 0;
        ProcessModuleOptions effects;
        effects.maxBlockFrames = Voices::frames;
        effects.inputs = effects.outputs = {stereoPort};
        effects.fadeFrames = 100;
        ok(w.effect.prepare(effects));
        ok(w.voices.host.publish(Program::create(life, 1, 2, 5), 1));
        ok(w.effect.publish(Effect::create(1, events), 1));
        const auto cycle = [](void* p) noexcept {
            auto& w = *static_cast<Work*>(p);
            const ProcessEvent list[] = {noteOn(source, 1, 60), noteOn(source, 1, 64, 9),
                                         noteOff(source, 1, 60, 20),
                                         controller(source, 1, 1, 3, 30)};
            for (unsigned i = 0; i < 8; ++i) {
                w.voices.host.beginBlock(Voices::frames);
                w.good &= w.voices.synth.processEvents(w.voices.audio.block(), list) == Status::ok;
                ProcessView<float> view;
                view.frames = Voices::frames;
                const ProcessInput<float> input{w.voices.audio.block()};
                ProcessOutput<float> output{w.voices.audio.block()};
                view.inputs = {&input, 1};
                view.outputs = {&output, 1};
                view.events = list;
                w.good &= w.effect.process(view) == Status::ok;
            }
        };
        for (std::uint64_t r = 2; r < 10; ++r) { // Publication allocates, adoption must not.
            ok(w.voices.host.publish(Program::create(life, 1, 1 + r % 2, r % 3 ? 5 : 0), r));
            ok(w.effect.publish(Effect::create(1, events, r % 2 ? 4 : 0), r));
            runRealtimeAudit(cycle, &w);
        }
        require(w.good && w.voices.host.activeRevision() == 9 && w.effect.activeRevision() == 9,
                "audited replacements");
        w.voices.synth.reset();
    }
    require(!life.alive && !life.misuse, "audited versions");
}
} // namespace
void liveModulesRegression() {
    exchange();
    eventRules();
    effects();
    stereoVoices();
    voiceReplacement();
    typedNotes();
    threads();
    audit();
}
