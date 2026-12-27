#include "LiveTestSupport.h"
#include <cmath>
#include <cyaudio/modules/ProcessModule.h>
#include <deque>
#include <numbers>
#include <vector>
namespace {
using namespace livetest;
constexpr EventSource source{0, 1};
constexpr auto stereo = ChannelFormat::stereo;

void formats() {
    const struct {
        const char* name;
        const char* order;
    } expected[] = {{"discrete", ""},
                    {"mono", "M"},
                    {"stereo", "L R"},
                    {"lcr", "L R C"},
                    {"quad", "L R Ls Rs"},
                    {"5.0", "L R C Ls Rs"},
                    {"5.1", "L R C LFE Ls Rs"},
                    {"7.0", "L R C Lb Rb Ls Rs"},
                    {"7.1", "L R C LFE Lb Rb Ls Rs"}};
    const char* names[] = {"M", "L", "R", "C", "LFE", "Lb", "Rb", "Ls", "Rs"};
    for (std::size_t i = 0; i < std::size(expected); ++i) {
        const auto format = static_cast<ChannelFormat>(i);
        std::string order;
        for (const auto speaker : channelFormatInfo(format).order())
            order += std::string(order.empty() ? "" : " ") + names[static_cast<int>(speaker)];
        auto parsed = ChannelFormat::lcr;
        require(channelFormatInfo(format).name == expected[i].name && order == expected[i].order &&
                    parseChannelFormat(expected[i].name, parsed) && parsed == format,
                std::string("format ") + expected[i].name);
    }
    auto kept = ChannelFormat::quad;
    require(!parseChannelFormat("5.1.4", kept) && kept == ChannelFormat::quad, "unknown format");
    require(AudioPort::named(3, ChannelFormat::surround51).channels == 6 &&
                AudioPort::discrete(1, 6).valid() && !AudioPort::discrete(1, 0).valid() &&
                !AudioPort{1, 3, stereo}.valid(),
            "a named format fixes the channel count");
}

// Several modules in one: gain by port, latency, and what the host told it.
struct Unit {
    std::vector<AudioPort> inputs, outputs;
    std::size_t latency = 0;
    int* alive = nullptr;
    void (*render)(Unit&, const ProcessView<float>&) noexcept = nullptr;
    std::vector<std::deque<float>> history; // By output channel, for the latency.
    unsigned blocks = 0, connected = 0, silent = 0, nulls = 0, events = 0;
    QualityProfile quality = QualityProfile::economy;
    double value = 0, target = 0;
    std::uint32_t remaining = 0;
    bool quiet = false;

    static ProcessModule<float> create(Unit unit, std::size_t tail = 0) {
        auto* self = new Unit(std::move(unit));
        std::size_t channels = 0;
        for (const auto& port : self->outputs)
            channels += port.channels;
        self->history.assign(channels, std::deque<float>(self->latency));
        if (self->alive)
            ++*self->alive;
        ProcessModule<float> m;
        m.context = self;
        m.inputs = self->inputs;
        m.outputs = self->outputs;
        m.timing = {self->latency, tail};
        m.process = [](void* p, const ProcessView<float>& view) noexcept {
            auto& u = *static_cast<Unit*>(p);
            ++u.blocks;
            u.quality = view.quality;
            u.events += static_cast<unsigned>(view.events.size());
            u.connected = u.silent = 0;
            for (std::size_t i = 0; i < view.inputs.size(); ++i) {
                const auto& in = view.inputs[i];
                u.connected |= unsigned(in.connected) << i;
                u.silent |= unsigned(in.silent) << i;
                u.nulls += !in.audio.isValid() || in.audio.channels() != u.inputs[i].channels ||
                           in.audio.frames() != view.frames;
            }
            u.render(u, view);
            std::size_t line = 0;
            for (const auto& out : view.outputs)
                for (std::size_t ch = 0; ch < out.audio.channels(); ++ch, ++line)
                    if (u.latency)
                        for (auto& x : out.audio.channel(ch)) {
                            u.history[line].push_back(x);
                            x = u.history[line].front();
                            u.history[line].pop_front();
                        }
            return Status::ok;
        };
        m.destroy = [](void* p) noexcept {
            auto* unit = static_cast<Unit*>(p);
            if (unit->alive)
                --*unit->alive;
            delete unit;
        };
        return m;
    }
};
void copyMain(Unit&, const ProcessView<float>& v) noexcept {
    for (std::size_t ch = 0; ch < v.outputs[0].audio.channels(); ++ch) {
        const auto in = v.inputs[0].audio.channel(ch);
        const auto out = v.outputs[0].audio.channel(ch);
        if (in.data() != out.data())
            std::copy(in.begin(), in.end(), out.begin());
    }
}
// Level of the side input taken away from the main one.
void duck(Unit&, const ProcessView<float>& v) noexcept {
    for (std::size_t i = 0; i < v.frames; ++i) {
        const auto key = std::abs(v.inputs[1].audio.channel(0)[i]);
        for (std::size_t ch = 0; ch < 2; ++ch)
            v.outputs[0].audio.channel(ch)[i] = v.inputs[0].audio.channel(ch)[i] * (1 - key);
    }
}
// The input on the first output, twice as loud and swapped on the second.
void split(Unit&, const ProcessView<float>& v) noexcept {
    for (std::size_t i = 0; i < v.frames; ++i) {
        const auto left = v.inputs[0].audio.channel(0)[i], right = v.inputs[0].audio.channel(1)[i];
        v.outputs[0].audio.channel(0)[i] = left;
        v.outputs[0].audio.channel(1)[i] = right;
        v.outputs[1].audio.channel(0)[i] = 2 * right;
        v.outputs[1].audio.channel(1)[i] = 2 * left;
    }
}
struct Buffers {
    std::vector<AudioBuffer<float>> storage;
    std::vector<ProcessInput<float>> inputs;
    std::vector<ProcessOutput<float>> outputs;
    ProcessView<float> view;
    Buffers(const ProcessModuleOptions& options) {
        for (const auto* ports : {&options.inputs, &options.outputs})
            for (const auto& port : *ports) {
                storage.emplace_back();
                ok(storage.back().resize(port.channels, options.maxBlockFrames));
            }
        inputs.resize(options.inputs.size());
        outputs.resize(options.outputs.size());
        frames(options.maxBlockFrames);
    }
    void frames(std::size_t count) {
        for (std::size_t i = 0; i < inputs.size(); ++i)
            inputs[i].audio = storage[i].block(count);
        for (std::size_t i = 0; i < outputs.size(); ++i)
            outputs[i].audio = storage[inputs.size() + i].block(count);
        view.frames = static_cast<std::uint32_t>(count);
        view.inputs = inputs;
        view.outputs = outputs;
    }
    std::span<float> in(std::size_t port, std::size_t ch) {
        return storage[port].block(view.frames).channel(ch);
    }
    std::span<float> out(std::size_t port, std::size_t ch) {
        return outputs[port].audio.channel(ch);
    }
};
ProcessModuleOptions stereoOptions(std::size_t frames, std::size_t latency, std::size_t fade) {
    ProcessModuleOptions o;
    o.maxBlockFrames = frames;
    o.inputs = o.outputs = {AudioPort::named(1, stereo)};
    o.latencyFrames = latency;
    o.fadeFrames = fade;
    return o;
}

void sidechain() {
    ProcessModuleOptions options;
    options.maxBlockFrames = 32;
    options.inputs = {AudioPort::named(1, stereo), AudioPort::named(2, ChannelFormat::mono)};
    options.outputs = {AudioPort::named(1, stereo)};
    options.quality = QualityProfile::offline;
    ProcessModuleHost<float> host;
    ok(host.prepare(options));
    Unit unit;
    unit.inputs = options.inputs;
    unit.outputs = options.outputs;
    unit.render = &duck;
    const auto module = Unit::create(unit, endlessTail);
    const auto& seen = *static_cast<Unit*>(module.context);
    require(host.timing().tailFrames == 0, "nothing announced yet");
    ok(host.publish(module, 1));
    Buffers b(options);
    for (std::size_t i = 0; i < 32; ++i) {
        b.in(0, 0)[i] = 1;
        b.in(0, 1)[i] = -2;
        b.in(1, 0)[i] = i % 2 ? -.75f : 0;
    }
    ok(host.process(b.view));
    for (std::size_t i = 0; i < 32; ++i)
        require(b.out(0, 0)[i] == (i % 2 ? .25f : 1) && b.out(0, 1)[i] == (i % 2 ? -.5f : -2),
                "side input");
    require(seen.connected == 3 && seen.silent == 0 && seen.quality == QualityProfile::offline &&
                host.timing().tailFrames == endlessTail && host.timing().latencyFrames == 0,
            "the module knows its inputs and quality, the host its tail");
    // The same prepared module without a cable: silence to read, never a null pointer.
    b.inputs[1] = {{}, false};
    ok(host.process(b.view));
    for (std::size_t i = 0; i < 32; ++i)
        require(b.out(0, 0)[i] == 1 && b.out(0, 1)[i] == -2, "side input not connected");
    require(seen.connected == 1 && seen.silent == 2 && !seen.nulls && seen.blocks == 2,
            "unconnected input reported");
    b.frames(32);
    b.inputs[1].connected = true;
    b.inputs[1].silent = true;
    std::fill_n(b.in(1, 0).begin(), 32, 0.f);
    ok(host.process(b.view));
    require(seen.connected == 3 && seen.silent == 2, "connected but silent");
    // The view must have the shape of the host.
    b.view.inputs = {b.inputs.data(), 1};
    require(host.process(b.view) == Status::channel_mismatch, "missing port");
    b.view.inputs = b.inputs;
    b.inputs[1].audio = b.storage[0].block();
    require(host.process(b.view) == Status::channel_mismatch, "wrong channel count");
    b.inputs[1].audio = b.storage[1].block(16);
    require(host.process(b.view) == Status::invalid_argument, "wrong length");
}

void severalOutputs() {
    ProcessModuleOptions options;
    options.maxBlockFrames = 48;
    options.inputs = {AudioPort::named(1, stereo)};
    options.outputs = {AudioPort::named(1, stereo), AudioPort::named(2, stereo)};
    options.latencyFrames = 5;
    options.fadeFrames = 40;
    ProcessModuleHost<float> host;
    ok(host.prepare(options));
    const auto make = [&](std::size_t latency) {
        Unit unit;
        unit.inputs = options.inputs;
        unit.outputs = options.outputs;
        unit.latency = latency;
        unit.render = &split;
        return Unit::create(unit);
    };
    ok(host.publish(make(5), 1));
    Buffers b(options);
    // In place on the first output, as an effect on a track.
    b.outputs[0].audio = b.storage[0].block();
    const auto signal = [](std::int64_t i, std::size_t ch) {
        return i < 0 ? 0.f : static_cast<float>((i * 37 + 11 * std::int64_t(ch)) % 101);
    };
    for (std::int64_t block = 0; block < 12; ++block) {
        if (block == 3)
            ok(host.publish(make(0), 2));
        for (std::size_t i = 0; i < 48; ++i)
            for (std::size_t ch = 0; ch < 2; ++ch)
                b.in(0, ch)[i] = signal(block * 48 + std::int64_t(i), ch);
        ok(host.process(b.view));
        for (std::size_t i = 0; i < 48; ++i) {
            const auto at = block * 48 + std::int64_t(i) - 5;
            require(b.out(0, 0)[i] == signal(at, 0) && b.out(0, 1)[i] == signal(at, 1) &&
                        b.out(1, 0)[i] == 2 * signal(at, 1) && b.out(1, 1)[i] == 2 * signal(at, 0),
                    "two stereo outputs, aligned across a replacement");
        }
    }
    require(host.activeRevision() == 2 && !host.fading(), "replaced");
}

void refusals() {
    int alive = 0;
    {
        auto options = stereoOptions(16, 64, 0);
        options.inputs.push_back(AudioPort::named(2, stereo));
        ProcessModuleHost<float> host;
        auto wrong = options;
        wrong.inputs[1].id = 1;
        require(host.prepare(wrong) == Status::invalid_spec, "two ports with one id");
        wrong = options;
        wrong.outputs[0].channels = 3;
        require(host.prepare(wrong) == Status::invalid_spec, "stereo with three channels");
        ok(host.prepare(options));
        const auto refused = [&](Unit unit, Status expected, const char* why) {
            unit.alive = &alive;
            unit.render = &copyMain;
            const auto m = Unit::create(unit);
            require(host.publish(m, 9) == expected, why);
            m.destroy(m.context);
        };
        Unit good;
        good.inputs = options.inputs;
        good.outputs = options.outputs;
        good.latency = 64;
        good.alive = &alive;
        good.render = &copyMain;
        ok(host.publish(Unit::create(good), 1));
        Buffers b(options);
        ok(host.process(b.view));
        auto unit = good;
        unit.inputs.pop_back();
        refused(unit, Status::channel_mismatch, "one input less");
        unit = good;
        unit.inputs[1].id = 7;
        refused(unit, Status::channel_mismatch, "another port id");
        unit = good;
        std::swap(unit.inputs[0], unit.inputs[1]);
        refused(unit, Status::channel_mismatch, "another order");
        unit = good;
        unit.outputs[0] = AudioPort::discrete(1, 2);
        refused(unit, Status::channel_mismatch, "same channels without the format");
        unit = good;
        unit.latency = 65;
        refused(unit, Status::block_too_large, "latency that cannot be aligned");
        ok(host.process(b.view));
        require(host.activeRevision() == 1 && alive == 1, "the version in place goes on");
    }
    require(alive == 0, "destroyed once");
}

// Whatever the latencies and the blocks, the host is a constant delay of the input.
void latency() {
    for (const std::size_t fade : {0u, 1u, 100u})
        for (const std::size_t block : {1u, 17u, 64u, 100u}) {
            const auto options = stereoOptions(block, 64, fade);
            ProcessModuleHost<float> host;
            ok(host.prepare(options));
            Buffers b(options);
            std::uint64_t revision = 0;
            const auto publish = [&](std::size_t latency) {
                Unit unit;
                unit.inputs = options.inputs;
                unit.outputs = options.outputs;
                unit.latency = latency;
                unit.render = &copyMain;
                ok(host.publish(Unit::create(unit), ++revision));
            };
            const auto held = [](std::int64_t i) {
                return i < 0 ? 0.f
                             : static_cast<float>(
                                   std::sin(2 * std::numbers::pi * 440 / 48000 * double(i)));
            };
            const std::size_t latencies[] = {0, 64, 0, 32, 64};
            std::int64_t at = 0;
            for (const auto value : latencies) {
                publish(value);
                for (const auto end = at + 700; at < end; at += std::int64_t(block)) {
                    for (std::size_t i = 0; i < block; ++i)
                        b.in(0, 0)[i] = b.in(0, 1)[i] = held(at + std::int64_t(i));
                    ok(host.process(b.view));
                    for (std::size_t i = 0; i < block; ++i)
                        require(std::abs(b.out(0, 1)[i] - held(at + std::int64_t(i) - 64)) < 1e-6,
                                "held sound, without a hole nor an echo");
                }
                require(host.activeRevision() == revision && !host.fading(), "adopted");
            }
        }
}
// A cut with latency: each click of an instrument is heard once, exactly on time.
void clicks() {
    const auto options = stereoOptions(16, 40, 0);
    ProcessModuleHost<float> host;
    ok(host.prepare(options));
    Buffers b(options);
    const auto publish = [&](std::size_t latency, std::uint64_t revision) {
        Unit unit;
        unit.inputs = options.inputs;
        unit.outputs = options.outputs;
        unit.latency = latency;
        unit.render = [](Unit&, const ProcessView<float>& v) noexcept {
            for (std::size_t ch = 0; ch < 2; ++ch)
                std::fill_n(v.outputs[0].audio.channel(ch).begin(), v.frames, 0.f);
            for (const auto& e : v.events)
                v.outputs[0].audio.channel(0)[e.frame] = 1;
        };
        ok(host.publish(Unit::create(unit), revision));
    };
    publish(40, 1);
    std::vector<float> heard;
    for (std::uint32_t block = 0; block < 60; ++block) {
        if (block == 10)
            publish(0, 2);
        if (block == 30)
            publish(25, 3);
        const ProcessEvent e = noteOn(source, 1, 60, block % 16);
        b.view.events = {&e, 1};
        ok(host.process(b.view));
        heard.insert(heard.end(), b.out(0, 0).begin(), b.out(0, 0).end());
    }
    for (std::size_t i = 0; i < heard.size(); ++i) {
        const auto sent = i < 40 ? 1 : i - 40; // Click of block n at n * 16 + n % 16.
        require(heard[i] == (sent / 16 % 16 == sent % 16 && i >= 40 ? 1.f : 0.f),
                "one click for each event");
    }
}
void silence() {
    const auto options = stereoOptions(16, 40, 0);
    ProcessModuleHost<float> host;
    ok(host.prepare(options));
    Buffers b(options);
    require(host.process(b.view) == Status::not_prepared && b.outputs[0].silent, "no version");
    Unit unit;
    unit.inputs = options.inputs;
    unit.outputs = options.outputs;
    unit.render = [](Unit& u, const ProcessView<float>& v) noexcept {
        for (std::size_t ch = 0; ch < 2; ++ch)
            std::fill_n(v.outputs[0].audio.channel(ch).begin(), v.frames, u.quiet ? 0.f : 1.f);
        v.outputs[0].silent = u.quiet;
    };
    unit.quiet = true;
    const auto m = Unit::create(unit);
    auto& module = *static_cast<Unit*>(m.context);
    ok(host.publish(m, 1));
    // The mark follows the delay: sound for blocks 2 to 3, heard until frame 64 + 40.
    for (std::size_t block = 0; block < 10; ++block) {
        module.quiet = block < 2 || block > 3;
        ok(host.process(b.view));
        bool zero = true;
        for (const auto x : b.out(0, 0))
            zero = zero && x == 0;
        require(!b.outputs[0].silent || zero, "a silent output only holds zeros");
        require(b.outputs[0].silent == (block < 2 || block > 6),
                "silence reported after the delay");
    }
}
// Values and offsets with a ramp give the same samples whatever the blocks.
void ramps() {
    const auto render = [](std::size_t block) {
        const auto options = stereoOptions(block, 0, 0);
        ProcessModuleHost<float> host;
        ok(host.prepare(options));
        Buffers b(options);
        Unit unit;
        unit.inputs = options.inputs;
        unit.outputs = options.outputs;
        unit.render = [](Unit& u, const ProcessView<float>& v) noexcept {
            std::size_t next = 0;
            for (std::uint32_t i = 0; i < v.frames; ++i) {
                for (; next < v.events.size() && v.events[next].frame == i; ++next) {
                    u.target = v.events[next].value;
                    u.remaining = v.events[next].ramp;
                    if (!u.remaining)
                        u.value = u.target;
                }
                if (u.remaining)
                    u.value += (u.target - u.value) / u.remaining--;
                for (std::size_t ch = 0; ch < 2; ++ch)
                    v.outputs[0].audio.channel(ch)[i] = static_cast<float>(u.value);
            }
        };
        ok(host.publish(Unit::create(unit), 1));
        ProcessEventBuffer events;
        ok(events.prepare(8, 8));
        std::vector<float> out;
        for (std::size_t first = 0; first < 1200; first += block) {
            events.reset();
            for (const auto& [frame, value, ramp] :
                 {std::tuple{10u, 1., 0u}, {100u, 3., 500u}, {400u, -1., 250u}})
                if (frame >= first && frame < first + block) {
                    ProcessEvent e;
                    e.kind = ProcessEventKind::parameterValue;
                    e.frame = static_cast<std::uint32_t>(frame - first);
                    e.value = value;
                    e.ramp = ramp;
                    ok(events.add(e));
                }
            b.view.events = events.events();
            ok(host.process(b.view));
            out.insert(out.end(), b.out(0, 0).begin(), b.out(0, 0).end());
        }
        out.resize(1200);
        return out;
    };
    const auto reference = render(1200);
    require(reference[10] == 1 && std::abs(reference[349] - 2) < 1e-5 && reference[1199] == -1,
            "the ramp crosses its middle");
    for (const std::size_t block : {1u, 17u, 256u})
        require(render(block) == reference, "same samples in other blocks");
}
void audit() {
    const auto options = stereoOptions(64, 64, 100);
    static ProcessModuleHost<float> host;
    ok(host.prepare(options));
    for (std::uint64_t r = 1; r < 3; ++r) {
        Unit unit;
        unit.inputs = options.inputs;
        unit.outputs = options.outputs;
        unit.render = &copyMain; // Without latency of its own: a deque would allocate.
        ok(host.publish(Unit::create(unit), r));
        Buffers b(options);
        b.inputs[0].connected = r == 1;
        runRealtimeAudit(
            [](void* p) noexcept {
                for (int i = 0; i < 6; ++i)
                    (void)host.process(static_cast<Buffers*>(p)->view);
            },
            &b);
        require(host.activeRevision() == r && !host.fading(), "audited a whole replacement");
    }
}
} // namespace
void modulePortsRegression() {
    formats();
    sidechain();
    severalOutputs();
    refusals();
    latency();
    clicks();
    silence();
    ramps();
    audit();
}
