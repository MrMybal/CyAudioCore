#include "StreamFixtures.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <iostream>
#include <numbers>
#include <vector>
void runRealtimeAudit(void (*)(void*) noexcept, void*);
// CyDSP 0.7 or later: from CMake, not from the headers under test.
#if !defined(CYAUDIO_TEST_CLIP_STRETCH)
#define CYAUDIO_TEST_CLIP_STRETCH 0
#endif
#if CYAUDIO_TEST_CLIP_STRETCH
#include <cydsp/processors/ClipStretch.h>
#endif
namespace {
using namespace streamTests;
using Points = std::vector<SourceTimePoint>;
constexpr std::uint64_t length = 288000; // Six seconds.
constexpr std::array modes{SourceStretchMode::beats, SourceStretchMode::texture};
template <class T>
void read(ReadAheadSource<T>& source, std::uint64_t first, AudioBlock<T> out,
          const std::source_location at = std::source_location::current()) {
    struct Read {
        ReadAheadSource<T>& source;
        std::uint64_t first;
        AudioBlock<T> out;
        std::size_t count = 0;
        Status status = Status::not_prepared;
    } r{source, first, out};
    runRealtimeAudit(
        [](void* context) noexcept {
            auto& c = *static_cast<Read*>(context);
            c.status = c.source.readAt(c.first, c.out, c.count);
        },
        &r);
    ok(r.status, at);
    require(r.count == out.frames(), "every frame", at);
}
// Takes what is ready and waits for the rest: one stream, without a seek.
template <class T>
void play(ReadAheadSource<T>& source, std::uint64_t first, AudioBlock<T> out,
          std::size_t block = 480) {
    for (std::size_t done = 0; done < out.frames();) {
        std::size_t count = 0;
        const auto into = out.subBlock(done, std::min(block, out.frames() - done));
        require(eventually([&] {
                    const auto status = source.readAt(first + done, into, count);
                    require(status == Status::ok || status == Status::would_block, "it only waits");
                    return count != 0;
                }),
                "the sound goes on");
        done += count;
    }
}
template <class T> AudioBuffer<T> playAll(ReadAheadSource<T>& source) {
    AudioBuffer<T> out;
    ok(out.resize(source.info().channels, std::size_t(source.info().frames)));
    play(source, 0, out.block());
    return out;
}
template <class T> std::complex<double> turning(std::span<const T> sound, double hz) {
    std::complex<double> sum = 0;
    for (std::size_t i = 0; i < sound.size(); ++i) {
        const auto x = std::sin(std::numbers::pi * (double(i) + .5) / double(sound.size()));
        sum += double(sound[i]) * x * x *
               std::polar(1., -2 * std::numbers::pi * hz * double(i) / 48000);
    }
    return sum;
}
// The two modes exist from CyDSP 0.7 on; before, everything else goes on without them.
void availability(const std::filesystem::path& path) {
    constexpr bool expected = CYAUDIO_TEST_CLIP_STRETCH != 0;
    for (const auto mode : modes) {
        const auto caps = sourceStretchCapabilities(mode);
        require(caps.available == expected && caps.timeCurves == expected &&
                    caps.pitchCurves == expected,
                "announced as it is");
        std::unique_ptr<SourceStretchProcessor<float>> made;
        require(makeClipStretch(mode, {}, made) ==
                        (expected ? Status::ok : Status::unsupported_backend) &&
                    bool(made) == expected,
                "the processor alone");
        ReadAheadSource<float> source;
        ReadAheadOptions options;
        ok(source.prepare(path, options));
        options.mode = mode;
        if (!expected) {
            require(source.prepare(path, options) == Status::unsupported_format &&
                        source.info().frames == length,
                    "refused, and the source stays");
            continue;
        }
        ok(source.prepare(path, options));
        require(source.stretchInfo().mode == mode && !source.stretchInfo().externalProvider,
                "built in");
        options.formant = 1.2;
        require(source.prepare(path, options) == Status::invalid_argument, "no formant");
        options.formant = 1;
        options.channelPitch.resize(2);
        require(source.prepare(path, options) == Status::unsupported_format,
                "one pitch for all the channels");
        options.channelPitch.clear();
        options.durationRatio = 65;
        require(source.prepare(path, options) == Status::invalid_argument, "too slow");
        options.durationRatio = 1;
        options.pitchSemitones = 49;
        require(source.prepare(path, options) == Status::invalid_argument, "too high");
        const std::vector<std::vector<SourcePitchPoint>> curves(2);
        require(source.setTimeMap(Points{{0, 0, 0}, {1000, 1000, 0}}, 0, curves) ==
                    Status::unsupported_format,
                "during playback too");
    }
    std::unique_ptr<SourceStretchProcessor<double>> made;
    for (const auto mode : {SourceStretchMode::complex, SourceStretchMode::external})
        require(makeClipStretch(mode, {}, made) == Status::unsupported_format, "not these modes");
    for (const auto limits : {ClipStretchLimits{.5, 12}, ClipStretchLimits{65, 12},
                              ClipStretchLimits{4, 49}, ClipStretchLimits{4, -1}})
        require(makeClipStretch(SourceStretchMode::beats, limits, made) == Status::invalid_argument,
                "limits");
}
#if CYAUDIO_TEST_CLIP_STRETCH
// A drum every quarter of a second: a sharp attack, then a tone that dies away.
constexpr std::uint64_t beat = 12000;
constexpr double drumHz = 1000;
double drum(std::uint64_t frame) {
    const auto n = double(frame % beat);
    return .6 * std::exp(-n / 1500) * std::sin(2 * std::numbers::pi * drumHz * n / 48000 + .7);
}
double outputOf(const Points& points, double sourceFrame) {
    for (std::size_t i = 1; i < points.size(); ++i)
        if (sourceFrame <= points[i].sourceFrame)
            return double(points[i - 1].outputFrame) +
                   (sourceFrame - points[i - 1].sourceFrame) *
                       double(points[i].outputFrame - points[i - 1].outputFrame) /
                       (points[i].sourceFrame - points[i - 1].sourceFrame);
    return double(points.back().outputFrame);
}
double pitchAt(const Points& points, double frame) {
    SourceTimeMap map;
    ok(map.prepare(points));
    SourceTimePosition p;
    ok(map.evaluate(frame, p));
    return p.pitchSemitones;
}
// The attacks fall where the map says, sharp, and each drum keeps its own speed and has the pitch
// of the curve, whatever the speed of the map.
template <class T> void beatsFollowTheMap(const std::filesystem::path& path) {
    const Points speed{{0, 0, 0}, {96000, 48000, 0}, {192000, 192000, 0}, {264000, 288000, 0}};
    Points both = speed;
    both[1].pitchSemitones = 12;
    both[2].pitchSemitones = -7;
    both[3].pitchSemitones = 5;
    for (const auto& points : {speed, both}) {
        ReadAheadSource<T> source;
        ReadAheadOptions options;
        options.mode = SourceStretchMode::beats;
        options.timeMap = points;
        ok(source.prepare(path, options));
        const auto out = playAll(source);
        const auto left = std::span<const T>(out.block().channel(0));
        for (std::uint64_t attack = beat; attack + beat < length; attack += beat) {
            const auto expected = std::size_t(outputOf(points, double(attack)));
            // Nothing is left of the drum before: the first loud sample is the attack.
            std::size_t found = expected - 600;
            while (found < expected + 600 && std::abs(double(left[found])) < .2)
                ++found;
            require(found + 60 > expected && found < expected + 60, "an attack where it falls");
            const auto hz = drumHz * std::exp2(pitchAt(points, double(expected) + 600) / 12);
            const auto first = turning(left.subspan(expected + 88, 512), hz),
                       second = turning(left.subspan(expected + 600, 512), hz);
            const auto error = std::arg(second / first *
                                        std::polar(1., -2 * std::numbers::pi * hz * 512 / 48000)) *
                               48000 / (2 * std::numbers::pi * 512);
            require(std::abs(error) < hz * .02, "a drum at the pitch of the curve");
            require(std::abs(first) > 40, "as loud as in the file"); // 61 there, at pitch 0.
        }
    }
}
// A tone that becomes another one half-way: the time and the pitch of a texture, and its level.
template <class T> void textureFollowsTheMap(const Folder& folder) {
    const auto path = folder.root / "halves.wav";
    constexpr double low = 400, high = 1500;
    writeFile(path, 2, length, [](std::size_t, std::size_t i) {
        return .3 *
               std::sin(2 * std::numbers::pi * (i < length / 2 ? low : high) * double(i) / 48000);
    });
    const Points speed{{0, 0, 0}, {240000, 96000, 0}, {384000, 288000, 0}};
    Points both = speed;
    both[1].pitchSemitones = 7;
    both[2].pitchSemitones = -5;
    for (const auto& points : {speed, both}) {
        ReadAheadSource<T> source;
        ReadAheadOptions options;
        options.mode = SourceStretchMode::texture;
        options.timeMap = points;
        ok(source.prepare(path, options));
        const auto out = playAll(source);
        const auto change = std::size_t(outputOf(points, double(length) / 2));
        double heard = 0, count = 0;
        for (std::size_t at = 8192; at + 8192 < source.info().frames; at += 8192) {
            const auto part = std::span<const T>(out.block().channel(1)).subspan(at, 8192);
            double weighted = 0; // As turning() weighs it.
            for (std::size_t i = 0; i < 8192; ++i) {
                const auto x = std::sin(std::numbers::pi * (double(i) + .5) / 8192);
                const auto power = double(part[i]) * part[i];
                heard += power;
                weighted += power * x * x * x * x;
            }
            count += 8192;
            // Around the change, both.
            if (at + 8192 + 8192 > change && at < change + 8192)
                continue;
            const auto hz =
                (at < change ? low : high) * std::exp2(pitchAt(points, double(at) + 4096) / 12);
            // A random texture spreads each tone around its frequency.
            double around = 0;
            for (double k = -16; k <= 16; ++k)
                around += std::norm(turning(part, hz + k * 48000 / 8192));
            require(around * 2 / 8192 > .9 * weighted, "the tone that the map plays there");
            double elsewhere = 0;
            const auto wrong =
                (at < change ? high : low) * std::exp2(pitchAt(points, double(at) + 4096) / 12);
            for (double k = -16; k <= 16; ++k)
                elsewhere += std::norm(turning(part, wrong + k * 48000 / 8192));
            require(elsewhere < around * .01, "and not the other");
        }
        const auto level = 10 * std::log10(heard / count / (.3 * .3 / 2));
        require(std::abs(level) < 2, "as loud as the file");
    }
}
// The samples of cydsp::ClipStretch, whatever the pages and the blocks: nothing is lost between
// the file and the processor.
void sameAsCyDsp(const std::filesystem::path& path) {
    const Points points{{0, 0, 3}, {96000, 48000, -5}, {192000, 192000, 12}, {264000, 288000, 0}};
    std::vector<cydsp::StretchAnchor> anchors;
    for (const auto& p : points)
        anchors.push_back({double(p.outputFrame), p.sourceFrame, p.pitchSemitones});
    cydsp::StretchAnchors map;
    ok(map.prepare(anchors));
    AudioBuffer<float> file;
    ok(file.resize(2, length + 200000)); // Silence after the end.
    {
        AudioFileReader reader;
        ok(reader.open(path, length));
        std::size_t count = 0;
        ok(reader.read(0, file.block().subBlock(0, length), count));
    }
    for (const auto mode : modes) {
        cydsp::ClipStretch<float> stretch;
        cydsp::ClipStretchConfig config;
        config.mode = mode == SourceStretchMode::beats ? cydsp::ClipStretchMode::beats
                                                       : cydsp::ClipStretchMode::texture;
        ok(stretch.prepare({48000, 400000, 2}, 264, config));
        const auto past = stretch.inputLatency();
        auto cursor = std::size_t(stretch.inputNeeded(map.timeline(), 0));
        AudioBuffer<float> history, expected;
        ok(history.resize(2, past + cursor));
        ok(expected.resize(2, 264000));
        for (std::size_t ch = 0; ch < 2; ++ch)
            std::copy_n(file.block().channel(ch).begin(), cursor,
                        history.block().channel(ch).begin() + std::ptrdiff_t(past));
        ok(stretch.prime(history.block(), map.timeline(), 0));
        for (std::size_t frame = 0; frame < 264000; frame += 264) {
            const auto end = std::size_t(stretch.inputNeeded(map.timeline(), frame + 264));
            ok(stretch.process(AudioBlock<const float>(file.block().subBlock(cursor, end - cursor)),
                               expected.block().subBlock(frame, 264), map.timeline()));
            cursor = end;
        }
        for (const std::size_t page : {256u, 1000u, 4096u}) {
            ReadAheadSource<float> source;
            ReadAheadOptions options;
            options.mode = mode;
            options.timeMap = points;
            options.pageFrames = page;
            ok(source.prepare(path, options));
            const auto out = playAll(source);
            for (std::size_t ch = 0; ch < 2; ++ch)
                require(std::equal(out.block().channel(ch).begin(), out.block().channel(ch).end(),
                                   expected.block().channel(ch).begin(),
                                   expected.block().channel(ch).end()),
                        "bit for bit the processor alone");
        }
    }
}
// The same processor from a provider: the seam an application uses, and other blocks.
class ClipProvider final : public SourceStretchProvider {
  public:
    ClipStretchLimits limits{2, 12};
    Status create(SourceStretchMode mode,
                  std::unique_ptr<SourceStretchProcessor<float>>& out) noexcept override {
        return makeClipStretch(mode, limits, out);
    }
    Status create(SourceStretchMode mode,
                  std::unique_ptr<SourceStretchProcessor<double>>& out) noexcept override {
        return makeClipStretch(mode, limits, out);
    }
};
template <class T>
void same(ReadAheadSource<T>& a, ReadAheadSource<T>& b, std::uint64_t frame, std::size_t frames,
          std::size_t from = 0, const std::source_location at = std::source_location::current()) {
    AudioBuffer<T> x, y;
    ok(x.resize(2, frames));
    ok(y.resize(2, frames));
    ok(a.prefill(frame, frames, 10000), at);
    ok(b.prefill(frame, frames, 10000), at);
    read(a, frame, x.block(), at);
    read(b, frame, y.block(), at);
    double most = 0;
    for (std::size_t ch = 0; ch < 2; ++ch)
        for (std::size_t i = from; i < frames; ++i) {
            require(x.block().channel(ch)[i] == y.block().channel(ch)[i], "bit for bit", at);
            most = std::max(most, std::abs(double(x.block().channel(ch)[i])));
        }
    require(most > .01, "a sound to compare", at);
}
void fromAProvider(const std::filesystem::path& path) {
    ClipProvider provider;
    for (const auto mode : modes) {
        ReadAheadOptions options;
        options.mode = mode;
        options.timeMap = {{0, 0, 0}, {100000, 60000, 12}, {200000, 200000, -11.3}};
        ReadAheadSource<float> built, given;
        ok(built.prepare(path, options));
        options.provider = &provider;
        options.pageFrames = 1000;
        options.controlQuantumFrames = 77;
        ok(given.prepare(path, options));
        require(given.stretchInfo().externalProvider &&
                    given.stretchInfo().primeFutureFrames == built.stretchInfo().primeFutureFrames,
                "the same reach");
        same(built, given, 0, 8000);
        same(built, given, 90000, 8000);
        same(built, given, 193000, 7000); // Up to the end, where the pitch is at a limit.
        options.timeMap[1] = {50000, 150000, 0};
        require(given.prepare(path, options) == Status::invalid_argument, "beyond its limits");
    }
}
// A change of map that needs another processor, during playback: no gap, no click, and then the
// sound of the new map alone.
void anotherProcessor(const Folder& folder) {
    const auto path = folder.root / "quiet.wav";
    writeFile(path, 2, length, [](std::size_t ch, std::size_t i) {
        return .2 * std::sin(2 * std::numbers::pi * (ch ? 130. : 90.) * double(i) / 48000);
    });
    StreamService service;
    ok(service.start({1}));
    for (const auto mode : modes)
        for (auto* shared : {static_cast<StreamService*>(nullptr), &service}) {
            ReadAheadOptions options;
            options.mode = mode;
            options.service = shared;
            options.pages = 16;
            options.timeMap = {{0, 0, 0}, {250000, 250000, 0}};
            ReadAheadSource<double> source, direct;
            ok(source.prepare(path, options));
            ok(source.cue(30000, 4096));
            ok(source.prefill(0, 8192));
            const Points fast{
                {0, 0, 0}, {60000, 60000, 0}, {100000, 220000, 14}, {120000, 260000, 14}};
            AudioBuffer<double> out;
            ok(out.resize(2, 256));
            std::array<double, 2> last{};
            double steepest = 0;
            Pace pace(48000);
            for (std::uint64_t frame = 0; frame < 58000; frame += 256) {
                if (frame == 12800)
                    ok(source.setTimeMap(fast));
                if (frame == 32000)
                    ok(source.setTimeMap(options.timeMap));
                if (frame == 44800)
                    ok(source.setTimeMap(fast));
                read(source, frame, out.block());
                for (std::size_t ch = 0; ch < 2; ++ch)
                    for (const auto value : out.block().channel(ch)) {
                        if (frame)
                            steepest = std::max(steepest, std::abs(value - last[ch]));
                        last[ch] = value;
                    }
                pace.wait(256);
            }
            // A click is a step of the height of the sound, .2.
            require(steepest < .03, "no click from one processor to the other");
            require(source.underruns() == 0, "no underrun");
            options.timeMap = fast;
            ok(direct.prepare(path, options));
            same(source, direct, 90000, 8000);
            require(eventually([&] { return source.cued(); }), "the beginning for the new map");
            same(source, direct, 30000, 4096 - 256);
        }
}
// Every turn of a loop plays what a start from there plays, after the short fade that joins them.
void loops(const std::filesystem::path& path) {
    for (const auto mode : modes) {
        ReadAheadOptions options;
        options.mode = mode;
        options.timeMap = {{0, 0, 0}, {80000, 60000, 3}, {200000, 200000, 0}};
        ReadAheadSource<float> source, direct;
        ok(source.prepare(path, options));
        ok(direct.prepare(path, options));
        constexpr std::uint64_t first = 70001, end = 91003;
        AudioBuffer<float> start, out;
        ok(start.resize(2, end - first));
        ok(out.resize(2, end - first));
        play(direct, first, start.block());
        source.setLoop(first, end);
        for (unsigned turn = 0; turn < 3; ++turn) {
            play(source, first, out.block(), 333);
            for (std::size_t ch = 0; ch < 2; ++ch)
                for (std::size_t i = turn ? 64 : 0; i < end - first; ++i)
                    require(out.block().channel(ch)[i] == start.block().channel(ch)[i],
                            "each turn alike");
        }
    }
}
// The end of the sound after the end of the map: all of it is in the tail, and nothing after.
void tails(const Folder& folder) {
    const auto path = folder.root / "end.wav";
    writeFile(path, 2, 96000, [](std::size_t, std::size_t i) { return drum(i + 6000); });
    for (const auto mode : modes) {
        ReadAheadOptions options;
        options.mode = mode;
        options.tails = SourceTailPolicy::includeAlgorithmTail;
        options.timeMap = {{0, 0, 0}, {192000, 96000, -12}};
        ReadAheadSource<float> source;
        ok(source.prepare(path, options));
        const auto info = source.stretchInfo();
        require(info.timelineFrames == 192000 && info.tailFrames &&
                    source.info().frames == 192000 + info.tailFrames,
                "the length with its tail");
        const auto out = playAll(source);
        const auto channel = out.block().channel(0);
        const auto loudest = [&](std::size_t first, std::size_t count) {
            double most = 0;
            for (const auto value : channel.subspan(first, count))
                most = std::max(most, std::abs(double(value)));
            return most;
        };
        require(loudest(192000, 2000) > 1e-3, "the sound goes on after the map");
        require(loudest(channel.size() - 256, 256) < 1e-6, "and is over at the end");
    }
}
// Prepared once, the processor itself neither allocates nor waits.
template <class T> void processorAlone() {
    for (const auto mode : modes) {
        std::unique_ptr<SourceStretchProcessor<T>> stretch;
        ok(makeClipStretch(mode, {4, 12}, stretch));
        ok(stretch->prepare({48000, 65536, 2}, 512, CpuBackend::automatic));
        const Points points{{0, 0, 0}, {20000, 60000, 12}, {60000, 100000, -12}};
        SourceTimeMap map;
        ok(map.prepare(points));
        AudioBuffer<T> source, out;
        ok(source.resize(2, 200000));
        ok(out.resize(2, 512));
        for (std::size_t ch = 0; ch < 2; ++ch)
            for (std::size_t i = 0; i < 200000; ++i)
                source.block().channel(ch)[i] = T(drum(i));
        const auto past = stretch->inputLatency();
        AudioBuffer<T> history;
        const auto reach = [&](std::uint64_t end) {
            SourceTimePosition p;
            ok(map.evaluate(double(end + stretch->outputLatency()), p));
            return std::size_t(p.sourceFrame) + stretch->inputLookahead();
        };
        ok(history.resize(2, past + reach(0)));
        for (std::size_t ch = 0; ch < 2; ++ch)
            std::copy_n(source.block().channel(ch).begin(), reach(0),
                        history.block().channel(ch).begin() + std::ptrdiff_t(past));
        struct Call {
            SourceStretchProcessor<T>& stretch;
            AudioBlock<const T> in;
            AudioBlock<T> out;
            SourceStretchControl control;
            bool prime = true;
            Status status = Status::not_prepared;
        } call{*stretch, history.block(), out.block(), {&map}};
        const auto run = [&] {
            runRealtimeAudit(
                [](void* context) noexcept {
                    auto& c = *static_cast<Call*>(context);
                    if (c.prime)
                        c.stretch.reset();
                    c.status = c.prime ? c.stretch.prime(c.in, c.control)
                                       : c.stretch.process(c.in, c.out, c.control);
                },
                &call);
            ok(call.status);
        };
        run();
        call.prime = false;
        double most = 0;
        for (std::uint64_t frame = 0; frame < 60000; frame += 512) {
            const auto from = reach(frame);
            call.in = AudioBlock<const T>(source.block().subBlock(from, reach(frame + 512) - from));
            call.control.outputFirst = frame;
            call.control.inputFirst = from;
            run();
            for (const auto value : out.block().channel(1)) {
                require(isFinite(value), "finite");
                most = std::max(most, std::abs(double(value)));
            }
        }
        require(most > .2 && most < 3, "it plays");
    }
}
#endif
} // namespace
void clipModesRegression() {
    Folder folder;
    const auto path = folder.root / "drums.wav";
#if CYAUDIO_TEST_CLIP_STRETCH
    writeFile(path, 2, length, [](std::size_t, std::size_t i) { return drum(i); });
#else
    writeFile(path, 2, length, [](std::size_t, std::size_t) { return .1; });
#endif
    availability(path);
#if CYAUDIO_TEST_CLIP_STRETCH
    beatsFollowTheMap<float>(path);
    beatsFollowTheMap<double>(path);
    textureFollowsTheMap<float>(folder);
    textureFollowsTheMap<double>(folder);
    sameAsCyDsp(path);
    fromAProvider(path);
    anotherProcessor(folder);
    loops(path);
    tails(folder);
    processorAlone<float>();
    processorAlone<double>();
    std::cout << "PASS beats and texture: speed and pitch curves, provider, live maps, loops, "
                 "tails, allocation audit\n";
#else
    std::cout << "PASS beats and texture announced as unavailable with this CyDSP\n";
#endif
}
