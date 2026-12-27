// Devices joined to virtual channels, with simulated devices only: each has its own clock, its own
// callback size and its own irregular callbacks. The time is simulated too, so that every run is
// the same, except in the last test where real threads call.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cyaudio/io/VirtualAudioIo.h>
#include <functional>
#include <iostream>
#include <memory>
#include <numbers>
#include <source_location>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
void runRealtimeAudit(void (*)(void*) noexcept, void*);
namespace {
using namespace cyaudio;
void require(bool value, const std::string& what,
             const std::source_location at = std::source_location::current()) {
    if (!value)
        throw std::runtime_error(what + ", line " + std::to_string(at.line()));
}
// Without a string: this one is also called where allocations are counted.
void require(bool value, const char* what,
             const std::source_location at = std::source_location::current()) {
    if (!value)
        throw std::runtime_error(std::string(what) + ", line " + std::to_string(at.line()));
}
void ok(Status status, const std::source_location at = std::source_location::current()) {
    if (status != Status::ok)
        require(false, "status " + std::to_string(unsigned(status)), at);
}

// Four channels that tell which frame they are: two turns, of 64 and of 4096 frames.
constexpr std::size_t markChannels = 4;
const std::vector<float>& wave() {
    static const auto table = [] {
        std::vector<float> values(4096);
        for (std::size_t i = 0; i < values.size(); ++i)
            values[i] = float(std::sin(2 * std::numbers::pi * double(i) / 4096));
        return values;
    }();
    return table;
}
float mark(std::size_t channel, std::uint64_t frame) {
    const auto at = channel < 2 ? frame * 64 : frame;
    return wave()[(at + (channel & 1 ? 0 : 1024)) & 4095];
}
// Follows the position in the received sound. A frame lost or repeated moves it by one.
class Follower {
  public:
    double position = 0, largestStep = 0;
    std::uint64_t seen = 0;
    bool locked = false;
    // ratio: frames of the sender for one received here. False when the sound is not a mark.
    bool take(AudioBlock<const float> in, std::size_t i, double advance) {
        const auto fineSin = in.channel(1)[i], fineCos = in.channel(0)[i];
        const auto level = fineSin * fineSin + fineCos * fineCos;
        if (level < .98f || level > 1.02f) {
            locked = false;
            return false;
        }
        const auto turn = [](double s, double c, double length) {
            return std::atan2(s, c) / (2 * std::numbers::pi) * length;
        };
        const auto nearest = [](double value, double length) {
            return value - length * std::round(value / length);
        };
        const auto fine = turn(fineSin, fineCos, 64);
        const auto coarse = turn(in.channel(3)[i], in.channel(2)[i], 4096);
        if (!locked) {
            const auto expected = position + advance;
            const auto rough = expected + nearest(coarse - expected, 4096);
            position = rough + nearest(fine - rough, 64);
            locked = true;
            return true;
        }
        const auto expected = position + advance;
        const auto moved = nearest(fine - expected, 64);
        position = expected + moved;
        largestStep = std::max(largestStep, std::abs(moved));
        if (std::abs(nearest(coarse - position, 4096)) > 2)
            largestStep = 64; // Whole turns, which the fine channels do not show.
        ++seen;
        return true;
    }
};

class Bench;
struct Device {
    std::size_t index = 0;
    IoDeviceFormat format;
    double ppm = 0, jitter = 0, start = 0; // jitter in seconds: a callback is late by up to this.
    std::vector<std::size_t> periods{480};
    // What it plays into the virtual inputs, and what is done with what it receives.
    std::function<float(std::size_t channel, std::uint64_t frame)> microphone;
    std::function<void(AudioBlock<const float>, double time)> speaker;
    bool silent = false; // Its callbacks do not come any more.

    std::uint64_t frame = 0;
    std::size_t calls = 0;
    double due = 0, called = 0;
    AudioBuffer<float> in, out;
    [[nodiscard]] double rate() const {
        return format.sampleRate * (1 + ppm * 1e-6);
    }
    [[nodiscard]] double timeOf(double position) const {
        return start + position / rate();
    }
};
class Bench {
  public:
    VirtualAudioIo io;
    std::vector<std::unique_ptr<Device>> devices;
    std::function<void(AudioBlock<const float>, AudioBlock<float>, const AudioCallbackContext&)>
        render;
    double now = 0;
    bool audited = false;
    std::uint64_t virtualFrames = 0;
    unsigned random = 12345;

    void prepare(VirtualIoOptions options) {
        ok(io.prepare(options, &Bench::callback, this));
    }
    Device& add(std::size_t index, IoDeviceFormat format, double ppm = 0,
                std::vector<std::size_t> periods = {480}) {
        auto device = std::make_unique<Device>();
        device->index = index;
        device->format = format;
        device->ppm = ppm;
        device->periods = std::move(periods);
        device->start = device->due = device->called = now;
        if (format.inputs)
            ok(device->in.resize(format.inputs, format.maximumFrames));
        if (format.outputs)
            ok(device->out.resize(format.outputs, format.maximumFrames));
        ok(io.attach(index, format));
        devices.push_back(std::move(device));
        return *devices.back();
    }
    // Runs the callbacks in their order until this time.
    void run(double until) {
        for (;;) {
            Device* next = nullptr;
            for (auto& device : devices)
                if (!next || device->called < next->called)
                    next = device.get();
            if (!next || next->called >= until)
                break;
            call(*next);
        }
        now = until;
    }
    void call(Device& device) {
        const auto frames = device.periods[device.calls++ % device.periods.size()];
        now = device.called;
        if (!device.silent) {
            struct Call {
                Bench* bench;
                Device* device;
                AudioBlock<const float> in;
                AudioBlock<float> out;
                AudioCallbackContext context;
                Status status;
            } one{this, &device, {}, {}, {}, Status::ok};
            if (device.format.inputs) {
                const auto block = device.in.block(frames);
                for (std::size_t ch = 0; ch < block.channels(); ++ch)
                    for (std::size_t i = 0; i < frames; ++i)
                        block.channel(ch)[i] =
                            device.microphone ? device.microphone(ch, device.frame + i) : 0;
                one.in = block;
            } else
                one.in = AudioBlock<const float>(nullptr, 0, frames);
            if (device.format.outputs) {
                one.out = device.out.block(frames);
                for (std::size_t ch = 0; ch < one.out.channels(); ++ch)
                    std::fill_n(one.out.channel(ch).begin(), frames, 99.f);
            }
            one.context.clock = {std::uint64_t(1e9 + device.called * 1e9), device.frame,
                                 double(device.format.sampleRate)};
            one.context.clockValid = true;
            const auto body = [](void* context) noexcept {
                auto& c = *static_cast<Call*>(context);
                c.status = VirtualAudioIo::deviceCallback(c.bench->io.port(c.device->index), c.in,
                                                          c.out, c.context);
            };
            if (audited)
                runRealtimeAudit(body, &one);
            else
                body(&one);
            ok(one.status);
            if (device.speaker)
                device.speaker(one.out, device.called);
        }
        device.frame += frames;
        // The frames are captured and played at the pace of the device; the callback may be late.
        device.due = device.start + double(device.frame) / device.rate();
        random = random * 1664525 + 1013904223;
        device.called =
            std::max(device.called, device.due + device.jitter * double(random >> 8) / 16777216.);
    }
    [[nodiscard]] std::uint64_t clockTime() const {
        return std::uint64_t(1e9 + now * 1e9);
    }
    [[nodiscard]] IoDeviceStatus status(std::size_t index) const {
        return io.status(index, clockTime());
    }

  private:
    static Status callback(void* context, AudioBlock<const float> in, AudioBlock<float> out,
                           const AudioCallbackContext& at) noexcept {
        auto& bench = *static_cast<Bench*>(context);
        if (at.clock.firstFrame != bench.virtualFrames || !at.clockValid)
            bench.broken = true;
        bench.virtualFrames += at.nativeCallbackFrames;
        if (bench.render)
            bench.render(in, out, at);
        return Status::ok;
    }

  public:
    bool broken = false; // The virtual clock jumped.
};
std::vector<IoLink> straight(std::uint32_t device, std::size_t channels,
                             std::uint32_t firstVirtual = 0) {
    std::vector<IoLink> links;
    for (std::uint32_t ch = 0; ch < channels; ++ch)
        links.push_back({device, ch, firstVirtual + ch, 1});
    return links;
}
std::vector<IoLink> operator+(std::vector<IoLink> a, const std::vector<IoLink>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

void refusals() {
    VirtualAudioIo io;
    const auto render = [](void*, AudioBlock<const float>, AudioBlock<float>,
                           const AudioCallbackContext&) noexcept { return Status::ok; };
    require(io.attach(0, {}) == Status::not_prepared && io.port(0) == nullptr &&
                io.setLinks({}, {}) == Status::not_prepared &&
                io.process(0, {}, {}, {}) == Status::not_prepared,
            "nothing before prepare");
    VirtualIoOptions options;
    options.maximumLinks = 2;
    for (auto change : {+[](VirtualIoOptions& o) { o.sampleRate = 0; },
                        +[](VirtualIoOptions& o) { o.maximumFrames = 0; },
                        +[](VirtualIoOptions& o) { o.inputs = o.outputs = 0; },
                        +[](VirtualIoOptions& o) { o.maximumDevices = 33; },
                        +[](VirtualIoOptions& o) { o.rampFrames = 0; },
                        +[](VirtualIoOptions& o) { o.marginSeconds = o.maximumDelaySeconds; },
                        +[](VirtualIoOptions& o) { o.lossSeconds = NAN; }}) {
        auto wrong = options;
        change(wrong);
        require(io.prepare(wrong, render, nullptr) == Status::invalid_spec, "wrong options");
    }
    require(io.prepare(options, nullptr, nullptr) == Status::invalid_argument, "no function");
    ok(io.prepare(options, render, nullptr));
    require(io.attach(8, {}) == Status::invalid_argument &&
                io.attach(0, {48000, 0, 0, 512}) == Status::invalid_spec,
            "wrong devices");
    ok(io.attach(0, {}));
    require(io.attach(0, {}) == Status::would_block, "one device for a number");
    require(io.status(0).state == IoDeviceState::waiting &&
                io.status(1).state == IoDeviceState::absent,
            "states before the start");
    const std::array<IoLink, 2> twice{IoLink{0, 0, 0, 1}, IoLink{0, 0, 0, .5f}};
    const std::array<IoLink, 3> many{IoLink{0, 0, 0}, IoLink{0, 0, 1}, IoLink{0, 1, 0}};
    const std::array<IoLink, 1> far{IoLink{0, 0, 2}}, nobody{IoLink{8, 0, 0}},
        endless{IoLink{0, 0, 0, INFINITY}};
    require(io.setLinks(twice, {}) == Status::invalid_argument &&
                io.setLinks({}, far) == Status::invalid_argument &&
                io.setLinks(nobody, {}) == Status::invalid_argument &&
                io.setLinks({}, endless) == Status::invalid_argument &&
                io.setLinks(many, {}) == Status::block_too_large,
            "wrong links");
    AudioBuffer<float> out;
    ok(out.resize(2, 600));
    AudioCallbackContext context;
    require(io.process(0, {}, out.block(), context) == Status::block_too_large, "a long block");
    require(io.process(0, out.block(16), out.block(16), context) == Status::channel_mismatch,
            "other channels");
    require(io.process(1, {}, out.block(16), context) == Status::not_prepared, "no device");
    ok(io.process(0, {}, out.block(16), context)); // Without a clock: the steady one.
    require(io.status(0).state == IoDeviceState::running && io.status(0).clock, "it runs");
    ok(io.detach(0));
    require(io.detach(0) == Status::not_prepared && !io.status(0).clock, "gone");
}

// One device: exact samples from the first frame, any routing, any callback size.
void direct() {
    Bench bench;
    VirtualIoOptions options;
    options.inputs = 3;
    options.outputs = 3;
    options.maximumFrames = 256;
    bench.prepare(options);
    bench.audited = true;
    // Input 0 feeds two virtual inputs; two virtual inputs make the third; output 1 is a sum.
    const std::array<IoLink, 4> in{IoLink{0, 0, 0, 1}, IoLink{0, 0, 1, .5f}, IoLink{0, 1, 2, 2},
                                   IoLink{0, 2, 2, -1}};
    const std::array<IoLink, 4> out{IoLink{0, 0, 0, 1}, IoLink{0, 1, 0, 1}, IoLink{0, 1, 1, 1},
                                    IoLink{0, 3, 2, .25f}};
    ok(bench.io.setLinks(in, out));
    auto& device = bench.add(0, {48000, 3, 5, 2048}, 0, {480, 1, 2048, 100, 257});
    const auto sound = [](std::size_t ch, std::uint64_t frame) {
        return float((frame * 7 + ch * 1001) % 4096) / 4096 - .5f;
    };
    device.microphone = sound;
    std::uint64_t expected = 0;
    std::size_t longest = 0;
    bench.render = [&](AudioBlock<const float> from, AudioBlock<float> to,
                       const AudioCallbackContext& at) {
        longest = std::max(longest, from.frames());
        for (std::size_t i = 0; i < from.frames(); ++i, ++expected) {
            require(from.channel(0)[i] == sound(0, expected) &&
                        from.channel(1)[i] == .5f * sound(0, expected) &&
                        from.channel(2)[i] == 2 * sound(1, expected) - sound(2, expected),
                    "the virtual inputs");
            for (std::size_t ch = 0; ch < 3; ++ch) {
                require(to.channel(ch)[i] == 0, "the outputs start silent");
                to.channel(ch)[i] = from.channel(ch)[i];
            }
        }
        require(at.nativeCallbackFrames == from.frames() && at.generation == 1, "the context");
    };
    std::uint64_t played = 0;
    device.speaker = [&](AudioBlock<const float> heard, double) {
        for (std::size_t i = 0; i < heard.frames(); ++i, ++played) {
            const auto a = sound(0, played), b = .5f * a,
                       c = 2 * sound(1, played) - sound(2, played);
            require(heard.channel(0)[i] == a && heard.channel(1)[i] == a + b &&
                        heard.channel(2)[i] == 0 && heard.channel(3)[i] == c * .25f &&
                        heard.channel(4)[i] == 0,
                    "the outputs of the device");
        }
    };
    bench.run(2);
    require(played > 90000 && played == expected && longest == 256 && !bench.broken,
            "everything went through");
    const auto status = bench.status(0);
    require(status.clock && status.state == IoDeviceState::running && status.inputDelay == 0 &&
                status.outputDelay == 0 && status.driftPpm == 0 && !status.underruns,
            "a direct device adds nothing");
}

// Changes of the links during playback, on a direct device and on a resampled one.
void ramps() {
    Bench bench;
    VirtualIoOptions options;
    options.inputs = options.outputs = 2;
    bench.prepare(options);
    bench.audited = true;
    auto& first = bench.add(0, {48000, 1, 2, 512});
    auto& second = bench.add(1, {44100, 1, 2, 512}, 80, {441});
    first.microphone = second.microphone = [](std::size_t, std::uint64_t) { return 1.f; };
    std::array<float, 2> heardIn{};
    std::array<std::array<float, 2>, 2> heardOut{};
    const auto limit = 1.f / 256 + .0005f;
    bench.render = [&](AudioBlock<const float> in, AudioBlock<float> out,
                       const AudioCallbackContext&) {
        for (std::size_t ch = 0; ch < 2; ++ch)
            for (std::size_t i = 0; i < in.frames(); ++i) {
                const auto value = in.channel(ch)[i];
                // Two links and the start of a device may move together.
                require(std::abs(value - heardIn[ch]) < 3 * limit, "an input moves smoothly");
                heardIn[ch] = value;
                out.channel(ch)[i] = 1;
            }
    };
    for (std::size_t d = 0; d < 2; ++d)
        bench.devices[d]->speaker = [&, d](AudioBlock<const float> heard, double) {
            for (std::size_t ch = 0; ch < 2; ++ch)
                for (const auto value : heard.channel(ch)) {
                    require(std::abs(value - heardOut[d][ch]) < 3 * limit,
                            "an output moves smoothly");
                    heardOut[d][ch] = value;
                }
        };
    bench.run(.2); // Without links: silence.
    require(heardIn[0] == 0 && heardOut[0][0] == 0 && heardOut[1][1] == 0, "no link, no sound");
    const auto near = [](float a, float b) { return std::abs(a - b) < 2e-4f; };
    ok(bench.io.setLinks(std::vector<IoLink>{{0, 0, 0, .5f}, {1, 0, 0, .25f}, {1, 0, 1, 1}},
                         std::vector<IoLink>{{0, 0, 0, 1}, {0, 0, 1, .5f}, {1, 1, 0, .5f}}));
    bench.run(.4);
    require(near(heardIn[0], .75f) && near(heardIn[1], 1) && near(heardOut[0][0], 1.5f) &&
                heardOut[0][1] == 0 && heardOut[1][0] == 0 && near(heardOut[1][1], .5f),
            "links that come");
    ok(bench.io.setLinks(std::vector<IoLink>{{0, 0, 0, -.5f}, {1, 0, 1, 0}},
                         std::vector<IoLink>{{1, 0, 1, 1}}));
    bench.run(.6);
    require(heardIn[0] == -.5f && heardIn[1] == 0 && heardOut[0][0] == 0 &&
                near(heardOut[1][0], 1) && heardOut[1][1] == 0,
            "links that change and go");
    // A change at every callback: the last one wins, and nothing jumps.
    unsigned random = 1;
    for (double t = .6; t < 3; t += .003) {
        std::vector<IoLink> in, out;
        for (std::uint32_t d = 0; d < 2; ++d)
            for (std::uint32_t v = 0; v < 2; ++v) {
                random = random * 1664525 + 1013904223;
                if (random >> 31)
                    in.push_back({d, 0, v, float(random >> 8 & 255) / 512});
                if (random >> 30 & 1)
                    out.push_back({d, v, v, float(random >> 16 & 255) / 512});
            }
        ok(bench.io.setLinks(in, out));
        bench.run(t);
    }
    ok(bench.io.setLinks({}, {}));
    bench.run(3.2);
    require(heardIn[0] == 0 && heardIn[1] == 0 && heardOut[0][0] == 0 && heardOut[1][0] == 0 &&
                heardOut[1][1] == 0 && !bench.broken,
            "every link gone");
    require(bench.status(1).underruns == 0, "no cut");
}

struct DriftCase {
    std::uint32_t virtualRate, clockRate, rate;
    double ppm, jitter, seconds;
    std::vector<std::size_t> clockPeriods, periods;
    std::size_t stride; // One sample out of so many is looked at.
    cydsp::ResampleQuality quality = cydsp::ResampleQuality::balanced;
};
// The second device carries marks in both ways; both ends follow them frame by frame.
void drift(const DriftCase& c) {
    Bench bench;
    VirtualIoOptions options;
    options.sampleRate = c.virtualRate;
    options.quality = c.quality;
    options.inputs = options.outputs = markChannels;
    bench.prepare(options);
    ok(bench.io.setLinks(straight(1, markChannels), straight(1, markChannels)));
    auto& clock = bench.add(0, {c.clockRate, 0, 1, 1024}, 0, c.clockPeriods);
    auto& other = bench.add(1, {c.rate, markChannels, markChannels, 1024}, c.ppm, c.periods);
    clock.jitter = c.jitter;
    other.jitter = c.jitter;
    other.start = other.called = .0037;
    other.microphone = mark;
    Follower into, outOf;
    const auto settle = std::min(60., c.seconds / 2);
    double least[2]{1e9, 1e9}, most[2]{}, first[2]{-1, -1}, last[2]{}, from[2]{}, to[2]{};
    std::uint64_t cuts[2]{};
    const auto follow = [&](int way, Follower& follower, AudioBlock<const float> in, double time,
                            double receiverRate, double senderRate, std::size_t& phase) {
        const auto advance = senderRate / receiverRate * double(c.stride);
        for (; phase < in.frames(); phase += c.stride) {
            const auto was = follower.locked;
            if (!follower.take(in, phase, advance))
                cuts[way] += was;
            else if (time > settle) {
                // When the frame was captured or rendered, against now.
                const auto sent =
                    way ? follower.position / senderRate : other.timeOf(follower.position);
                const auto delay = time + double(phase) / receiverRate - sent;
                least[way] = std::min(least[way], delay);
                most[way] = std::max(most[way], delay);
                if (first[way] < 0) {
                    first[way] = follower.position;
                    from[way] = time + double(phase) / receiverRate;
                    follower.largestStep = 0;
                }
                last[way] = follower.position;
                to[way] = time + double(phase) / receiverRate;
            }
        }
        phase -= in.frames();
    };
    std::size_t phaseIn = 0, phaseOut = 0;
    std::uint64_t written = 0;
    bench.render = [&](AudioBlock<const float> in, AudioBlock<float> out,
                       const AudioCallbackContext& at) {
        for (std::size_t ch = 0; ch < markChannels; ++ch)
            for (std::size_t i = 0; i < out.frames(); ++i)
                out.channel(ch)[i] = mark(ch, written + i);
        written += out.frames();
        follow(0, into, in, double(at.clock.monotonicNanoseconds) * 1e-9 - 1, c.virtualRate,
               other.rate(), phaseIn);
    };
    other.speaker = [&](AudioBlock<const float> out, double time) {
        follow(1, outOf, out, time, other.rate(), c.virtualRate, phaseOut);
    };
    bench.run(c.seconds);
    const auto status = bench.status(1);
    const auto name = std::to_string(c.rate) + " Hz " + std::to_string(int(c.ppm)) + " ppm: ";
    std::cout << name << "drift " << status.driftPpm << " ppm, delay in " << least[0] * 1e3 << ".."
              << most[0] * 1e3 << " ms, out " << least[1] * 1e3 << ".." << most[1] * 1e3
              << " ms, largest step " << std::max(into.largestStep, outOf.largestStep)
              << " frames, underruns " << status.underruns << std::endl;
    require(!cuts[0] && !cuts[1] && !status.underruns && !status.overruns, name + "no cut");
    require(into.seen > 1000 && outOf.seen > 1000, name + "marks were followed");
    require(into.largestStep < .1 && outOf.largestStep < .1, name + "no frame lost or repeated");
    require(!bench.broken, name + "the virtual clock has no hole");
    // Whole count over the run: as many frames as the sender's clock has made.
    require(std::abs((last[0] - first[0]) - (to[0] - from[0]) * other.rate()) <
                .002 * c.rate + c.jitter * c.rate,
            name + "frames of the input");
    require(std::abs((last[1] - first[1]) - (to[1] - from[1]) * c.virtualRate) <
                .002 * c.virtualRate + c.jitter * c.virtualRate,
            name + "frames of the output");
    const auto longest = [](const std::vector<std::size_t>& p) {
        return double(*std::max_element(p.begin(), p.end()));
    };
    const auto bound = longest(c.clockPeriods) / c.clockRate + 2 * longest(c.periods) / c.rate +
                       options.marginSeconds + 64. / std::min(c.rate, c.virtualRate) + c.jitter +
                       longest(c.clockPeriods) / c.clockRate;
    require(most[0] < bound && most[1] < bound, name + "the delay is bounded");
    require(std::abs(status.driftPpm - c.ppm) < 10 + c.jitter * 1e5, name + "measured drift");
}
void drifts() {
    drift({48000, 48000, 48000, 200, 0, 60, {480}, {480}, 1});
    drift({48000, 48000, 48000, -200, .001, 60, {480}, {441}, 1});
    drift({48000, 48000, 44100, 120, .001, 40, {256}, {441, 512, 100}, 1});
    drift({48000, 48000, 96000, -90, .0005, 30, {64}, {128}, 1});
    // The clock itself has another rate than the virtual channels.
    drift({48000, 44100, 48000, 50, .001, 40, {441, 100, 512}, {480}, 1});
}

// A lost device: silence on its channels, and not one sample changes on the others.
void loss() {
    struct Heard {
        std::vector<float> speaker, third, inputs, lostInput, lostOutput;
    };
    const auto play = [](bool lose) {
        Bench bench;
        VirtualIoOptions options;
        options.inputs = 3;
        options.outputs = 1;
        bench.prepare(options);
        ok(bench.io.setLinks(straight(0, 1) + straight(1, 1, 1) + straight(2, 1, 2),
                             std::vector<IoLink>{{0, 0, 0}, {1, 0, 0}, {2, 0, 0}}));
        Heard heard;
        const auto tone = [](std::size_t, std::uint64_t frame) {
            return .5f * wave()[(frame * 16) & 4095];
        };
        for (std::size_t d = 0; d < 3; ++d)
            bench.add(d, {48000, 1, 1, 512}, double(d) * 130 - 130).microphone = tone;
        std::uint64_t frame = 0;
        bench.render = [&](AudioBlock<const float> in, AudioBlock<float> out,
                           const AudioCallbackContext&) {
            for (std::size_t i = 0; i < in.frames(); ++i, ++frame) {
                heard.inputs.push_back(in.channel(0)[i]);
                heard.inputs.push_back(in.channel(2)[i]);
                heard.lostInput.push_back(in.channel(1)[i]);
                out.channel(0)[i] = tone(0, frame);
            }
        };
        const auto keep = [](std::vector<float>& to) {
            return [&to](AudioBlock<const float> out, double) {
                to.insert(to.end(), out.channel(0).begin(), out.channel(0).end());
            };
        };
        bench.devices[0]->speaker = keep(heard.speaker);
        bench.devices[1]->speaker = keep(heard.lostOutput);
        bench.devices[2]->speaker = keep(heard.third);
        bench.run(3);
        bench.devices[1]->silent = lose;
        bench.run(5);
        if (lose) {
            require(bench.status(1).state == IoDeviceState::lost, "seen as lost");
            require(std::all_of(heard.lostInput.end() - 4800, heard.lostInput.end(),
                                [](float v) { return v == 0; }),
                    "its input is silent");
        }
        bench.devices[1]->silent = false; // It comes back on its own.
        bench.run(6);
        require(bench.status(1).state == IoDeviceState::running && bench.status(0).clock,
                "it is back, and the clock stayed");
        // Opened again: another number of frames, the same links.
        if (lose) {
            bench.devices[1]->silent = true;
            ok(bench.io.detach(1));
            bench.devices.erase(bench.devices.begin() + 1);
            bench.run(7);
            auto& again = bench.add(1, {48000, 1, 1, 512}, 40, {128});
            again.microphone = tone;
            again.speaker = keep(heard.lostOutput);
        }
        bench.run(9);
        return heard;
    };
    const auto reference = play(false), heard = play(true);
    require(reference.speaker == heard.speaker, "the clock device hears no change");
    require(reference.third == heard.third, "the other device hears no change");
    require(reference.inputs == heard.inputs, "their inputs do not change");
    const auto check = [](const std::vector<float>& sound, const char* what) {
        float step = 0;
        for (std::size_t i = 1; i < sound.size(); ++i)
            step = std::max(step, std::abs(sound[i] - sound[i - 1]));
        require(step < .5f * .0246f + .0045f,
                std::string(what) + " without a click, step " + std::to_string(step));
        require(std::any_of(sound.end() - 2000, sound.end(), [](float v) { return v > .45f; }),
                std::string(what) + " comes back");
    };
    check(heard.lostInput, "the lost input");
    check(std::vector<float>(heard.lostOutput.begin(), heard.lostOutput.begin() + 3 * 48000),
          "the output before the loss");
    require(heard.lostOutput.size() > 6 * 48000, "it played again");
}

// The device that gives the clock is lost.
void clockLoss(double margin, bool seamless, std::uint32_t otherRate, std::uint32_t thirdRate) {
    Bench bench;
    VirtualIoOptions options;
    options.inputs = options.outputs = markChannels;
    options.marginSeconds = margin;
    bench.prepare(options);
    ok(bench.io.setLinks(straight(2, markChannels),
                         straight(1, markChannels) + straight(2, markChannels)));
    bench.add(0, {48000, 0, 2, 512});
    auto& second = bench.add(1, {otherRate, 0, markChannels, 512}, 150, {otherRate / 100});
    auto& third = bench.add(2, {thirdRate, markChannels, markChannels, 512}, -150, {256});
    third.microphone = mark;
    std::uint64_t written = 0;
    Follower into;
    unsigned inputCuts = 0;
    bench.render = [&](AudioBlock<const float> in, AudioBlock<float> out,
                       const AudioCallbackContext&) {
        for (std::size_t i = 0; i < in.frames(); ++i, ++written) {
            for (std::size_t ch = 0; ch < markChannels; ++ch)
                out.channel(ch)[i] = mark(ch, written);
            const auto was = into.locked;
            if (!into.take(in, i, thirdRate / 48000.))
                inputCuts += was;
        }
    };
    struct Ear {
        Follower follower;
        unsigned cuts = 0;
        std::size_t silent = 0, worst = 0;
    } ears[2];
    const auto listen = [](Ear& ear, double advance) {
        return [&ear, advance](AudioBlock<const float> out, double) {
            for (std::size_t i = 0; i < out.frames(); ++i) {
                const auto was = ear.follower.locked;
                if (!ear.follower.take(out, i, advance)) {
                    ear.cuts += was;
                    ear.worst = std::max(ear.worst, ++ear.silent);
                } else
                    ear.silent = 0;
            }
        };
    };
    second.speaker = listen(ears[0], 48000. / otherRate);
    third.speaker = listen(ears[1], 48000. / thirdRate);
    bench.run(3);
    require(bench.status(0).clock && !ears[0].cuts && !ears[1].cuts && !inputCuts, "at rest");
    bench.devices[0]->silent = true;
    for (auto& ear : ears)
        ear.worst = 0;
    const auto before = written;
    bench.run(6);
    require(!bench.status(0).clock && (bench.status(1).clock || bench.status(2).clock),
            "another device gives the clock");
    require(written > before + 2.9 * 48000, "the virtual channels go on");
    require(!bench.broken, "the virtual frames stay in order");
    std::cout << "clock lost, margin " << margin * 1e3 << " ms, " << otherRate << " and "
              << thirdRate << " Hz: cuts " << ears[0].cuts << '/' << ears[1].cuts << '/'
              << inputCuts << ", longest " << double(ears[0].worst) * 1e3 / otherRate << '/'
              << double(ears[1].worst) * 1e3 / thirdRate << " ms" << std::endl;
    if (seamless) {
        // The one that takes the clock crosses over to its shorter way; the other hears nothing.
        const auto taker = bench.status(1).clock ? 0 : 1;
        require(!ears[1 - taker].cuts && ears[taker].worst < 300, "nothing is cut");
        require(ears[1 - taker].follower.largestStep < .1, "nothing is lost");
        // With another rate than the virtual channels, it keeps the way it had.
        require((taker ? thirdRate : otherRate) == 48000 ||
                    (!ears[taker].cuts && !inputCuts && ears[taker].follower.largestStep < .1 &&
                     into.largestStep < .1),
                "nothing is lost on any of them");
    } else
        require(double(ears[0].worst) / otherRate < .15 && double(ears[1].worst) / thirdRate < .15,
                "short cuts");
    // The lost one comes back as an ordinary device, and the others do not hear it.
    for (auto& ear : ears)
        ear.cuts = 0;
    inputCuts = 0;
    bench.devices[0]->silent = false;
    bench.run(9);
    require(!bench.status(0).clock && bench.status(0).state == IoDeviceState::running &&
                !ears[0].cuts && !ears[1].cuts && !inputCuts,
            "it comes back without the clock");
    // The application gives it the clock again.
    ok(bench.io.setClock(0));
    bench.run(12);
    require(bench.status(0).clock && !bench.broken, "it has the clock again");
    require(double(ears[0].worst) / otherRate < .15 && double(ears[1].worst) / thirdRate < .15,
            "a short pause at most");
    const auto cuts = ears[0].cuts + ears[1].cuts;
    bench.run(15);
    require(cuts == ears[0].cuts + ears[1].cuts, "and then nothing more");
}

// Real threads and the steady clock: devices come and go, links and clock change.
void threads() {
    VirtualIoOptions options;
    options.inputs = options.outputs = 2;
    options.sampleRate = 48000;
    struct Shared {
        std::atomic<int> inside{0};
        std::atomic<bool> twice{false}, order{false};
        std::uint64_t expected = 0;
    } shared;
    VirtualAudioIo io;
    ok(io.prepare(
        options,
        [](void* context, AudioBlock<const float> in, AudioBlock<float> out,
           const AudioCallbackContext& at) noexcept {
            auto& s = *static_cast<Shared*>(context);
            if (s.inside.fetch_add(1))
                s.twice = true;
            if (at.clock.firstFrame != s.expected)
                s.order = true;
            s.expected += out.frames();
            for (std::size_t ch = 0; ch < out.channels(); ++ch)
                std::copy(in.channel(ch).begin(), in.channel(ch).end(), out.channel(ch).begin());
            s.inside.fetch_sub(1);
            return Status::ok;
        },
        &shared));
    struct Player {
        std::atomic<bool> stop{false};
        std::atomic<std::uint32_t> failures{0};
        std::thread thread;
        void start(VirtualAudioIo& io, std::size_t index, std::uint32_t rate) {
            stop = false;
            thread = std::thread([this, port = io.port(index), rate] {
                AudioBuffer<float> in, out;
                ok(in.resize(2, 256));
                ok(out.resize(2, 256));
                for (auto due = std::chrono::steady_clock::now(); !stop;) {
                    if (VirtualAudioIo::deviceCallback(port, in.block(), out.block(), {}) !=
                        Status::ok)
                        ++failures;
                    due += std::chrono::nanoseconds(256'000'000'000 / rate);
                    std::this_thread::sleep_until(due);
                }
            });
        }
        void end() {
            stop = true;
            thread.join();
        }
    } players[3];
    const std::uint32_t rates[]{48000, 48000, 44100};
    for (std::size_t d = 0; d < 3; ++d) {
        ok(io.attach(d, {rates[d], 2, 2, 256}));
        players[d].start(io, d, rates[d]);
    }
    unsigned random = 5;
    for (int turn = 0; turn < 60; ++turn) {
        std::vector<IoLink> links;
        for (std::uint32_t i = 0; i < 6; ++i) {
            random = random * 1664525 + 1013904223;
            if (random >> 31)
                links.push_back({i / 2, i % 2, random >> 30 & 1, .5f});
        }
        ok(io.setLinks(links, links));
        if (turn % 7 == 3)
            ok(io.setClock(std::size_t(turn) % 3));
        if (turn % 10 == 5) {
            const auto d = std::size_t(turn / 10) % 3;
            players[d].end();
            ok(io.detach(d));
            ok(io.attach(d, {rates[d], 2, 2, 256}));
            players[d].start(io, d, rates[d]);
        }
        (void)io.status(std::size_t(turn) % 3);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    for (auto& player : players)
        player.end();
    require(!shared.twice, "the render function never runs twice at once");
    require(!shared.order && shared.expected > 10000, "the virtual frames stay in order");
    for (auto& player : players)
        require(!player.failures, "every callback was served");
}
} // namespace

void virtualIoRegression() {
    refusals();
    direct();
    ramps();
    loss();
    clockLoss(.003, false, 48000, 48000);
    clockLoss(.08, true, 48000, 48000);
    clockLoss(.08, true, 44100, 48000);
    clockLoss(.08, true, 44100, 44100);
    threads();
    std::cout << "PASS virtual inputs and outputs: links, ramps, losses, clock changes\n";
}
void virtualIoDriftRegression() {
    drifts();
    std::cout << "PASS devices with other clocks and other rates\n";
}
// One hour, 200 ppm apart and one millisecond of irregular callbacks. 8 kHz keeps it short: the
// distance the clocks travel, 0.72 s, does not depend on the rate.
void virtualIoHourRegression() {
    drift({8000, 8000, 8000, 200, .001, 3600, {80}, {64}, 16, cydsp::ResampleQuality::economy});
    std::cout << "PASS one hour between two clocks 200 ppm apart\n";
}
