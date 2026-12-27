#include "StreamFixtures.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <iostream>
#include <numbers>
#include <vector>
void runRealtimeAudit(void (*)(void*) noexcept, void*);
namespace {
using namespace streamTests;
using Points = std::vector<SourceTimePoint>;
constexpr std::uint64_t length = 288000; // Six seconds.
double tone(double frame, double hz) {
    return .4 * std::sin(2 * std::numbers::pi * hz * frame / 48000);
}
bool available(SourceStretchMode mode) {
    return sourceStretchCapabilities(mode).available;
}
struct Files {
    Folder folder;
    std::filesystem::path path = folder.root / "tones.wav";
    Files() {
        writeFile(
            path, 2, length,
            [](std::size_t ch, std::size_t i) { return tone(double(i), ch ? 330 : 220); }, 48000,
            AudioEncoding::float64);
    }
};
template <class T> struct Read {
    ReadAheadSource<T>& source;
    std::uint64_t first;
    AudioBlock<T> out;
    std::size_t count = 0;
    Status status = Status::not_prepared;
};
template <class T>
Read<T> readAudited(ReadAheadSource<T>& source, std::uint64_t first, AudioBlock<T> out) {
    Read<T> read{source, first, out};
    runRealtimeAudit(
        [](void* context) noexcept {
            auto& r = *static_cast<Read<T>*>(context);
            r.status = r.source.readAt(r.first, r.out, r.count);
        },
        &read);
    return read;
}
Points anchored(std::uint64_t at, double source) {
    return {{0, 0, 0}, {at, source, 0}, {length, double(length), 0}};
}
double evaluate(const SourceTimeMap& map, std::uint64_t frame) {
    SourceTimePosition p;
    ok(map.evaluate(double(frame), p));
    return p.sourceFrame + 1; // As written by PositionStretch.
}
SourceTimeMap mapOf(const Points& points) {
    SourceTimeMap map;
    ok(map.prepare(points));
    return map;
}
// An anchor moved a hundred times while the sound plays, near the playback: no missing frame
// and no jump in the wave, with each engine, alone and with a service.
void hundredMoves() {
    Files files;
    StreamService service;
    ok(service.start({2}));
    PositionProvider provider;
    struct Player {
        ReadAheadSource<double> source;
        std::array<double, 2> last{};
        double steepest = 0;
    };
    std::vector<Player> players(available(SourceStretchMode::beats) ? 9 : 5);
    for (std::size_t i = 0; i < players.size(); ++i) {
        ReadAheadOptions options;
        options.timeMap = anchored(96000, 96000);
        options.mode = i < 2   ? SourceStretchMode::repitch
                       : i < 5 ? SourceStretchMode::complex
                       : i < 7 ? SourceStretchMode::beats
                               : SourceStretchMode::texture;
        if (i == 4) {
            options.mode = SourceStretchMode::external;
            options.provider = &provider;
        }
        options.service = i % 2 ? &service : nullptr;
        ok(players[i].source.prepare(files.path, options));
        ok(players[i].source.prefill(0, 8192));
    }
    constexpr std::size_t block = 256, moves = 100;
    constexpr std::uint64_t total = 192000;
    AudioBuffer<double> out;
    ok(out.resize(2, block));
    Random random(7);
    Points points;
    Pace pace(48000);
    std::size_t moved = 0;
    std::uint64_t changes = 0;
    double offset = 0;
    for (std::uint64_t frame = 0; frame < total; frame += block) {
        if (moved < moves && frame >= moved * (total - 24000) / moves) {
            const auto at = 48000 + frame / 2 + random(48000);
            points = anchored(at, double(at) + double(random(9000)) - 4500);
            for (auto& player : players)
                ok(player.source.setTimeMap(points));
            ++moved;
        }
        for (std::size_t i = 0; i < players.size(); ++i) {
            auto& player = players[i];
            const auto read = readAudited(player.source, frame, out.block());
            require(read.status == Status::ok && read.count == block, "no gap while it moves");
            for (std::size_t ch = 0; ch < 2; ++ch)
                for (std::size_t n = 0; n < block; ++n) {
                    const auto value = out.block().channel(ch)[n];
                    if (frame + n)
                        player.steepest =
                            std::max(player.steepest, std::abs(value - player.last[ch]));
                    player.last[ch] = value;
                }
            if (i == 4) {
                const auto now = player.last[0] - double(frame + block);
                changes += std::abs(now - offset) > 40;
                offset = now;
            }
        }
        pace.wait(block);
    }
    require(moved == moves, "every move published");
    require(changes > 40, "the moves are heard one after the other");
    const auto last = mapOf(points);
    require(players[4].last[0] == evaluate(last, total - 1), "the last position is the one heard");
    for (std::size_t i = 0; i < players.size(); ++i) {
        if (i == 4)
            continue;
        // The steepest slope of the tones at the fastest speed, and that of a fade. Beats joins
        // its slices in a shorter one, and a texture is louder at times.
        const auto bound = .4 * 2 * std::numbers::pi * 330 * 1.25 / 48000 + .8 * 1.5 / 256;
        require(players[i].steepest < bound * (i < 2   ? 1
                                               : i < 5 ? 1.5
                                                       : 3),
                "no click between two maps");
        require(players[i].source.underruns() == 0, "no underrun");
    }
}
// One change, then a long time without any: the worker goes on by itself, without waiting for a
// later call to wake it. No clock here: the reader takes what is ready and waits for the rest, so
// a busy machine only makes it slower.
void oneMoveIsEnough() {
    Files files;
    StreamService service;
    ok(service.start({1}));
    AudioBuffer<double> out;
    ok(out.resize(2, 256));
    for (const auto mode : {SourceStretchMode::repitch, SourceStretchMode::complex,
                            SourceStretchMode::beats, SourceStretchMode::texture})
        for (auto* shared : {static_cast<StreamService*>(nullptr), &service}) {
            if (!available(mode))
                continue;
            ReadAheadSource<double> source;
            ReadAheadOptions options;
            options.timeMap = anchored(96000, 96000);
            options.mode = mode;
            options.service = shared;
            ok(source.prepare(files.path, options));
            ok(source.prefill(0, 1024));
            for (std::uint64_t frame = 0, move = 0; frame < 264000;) {
                if (frame >= move * 33000) {
                    const auto at = frame + 20000;
                    ok(source.setTimeMap(anchored(at, double(at) + (move % 2 ? 1500 : -1500))));
                    ++move;
                }
                std::size_t count = 0;
                require(eventually([&] {
                            const auto read = readAudited(source, frame, out.block());
                            count = read.count;
                            require(read.status == Status::ok || read.status == Status::would_block,
                                    "it only waits");
                            return count != 0;
                        }),
                        "the worker goes on after a single change");
                frame += count;
            }
        }
}
// After a seek, bit for bit the sound of a source that never had another map.
void seekPlaysTheLastMap() {
    Files files;
    StreamService service;
    ok(service.start({2}));
    const auto first = anchored(60000, 66000), middle = anchored(70000, 50000);
    Points last{{0, 0, 0}, {50000, 60000, 3}, {200000, 190000, -2}, {260000, 270000, 0}};
    const std::vector<std::vector<SourcePitchPoint>> curves{{{0, 0}, {100000, 7}}, {{0, -5}}};
    AudioBuffer<float> a, b;
    ok(a.resize(2, 4096));
    ok(b.resize(2, 4096));
    for (unsigned variant = 0; variant < 18; ++variant) {
        ReadAheadOptions options;
        options.mode = variant < 4    ? SourceStretchMode::repitch
                       : variant < 8  ? SourceStretchMode::complex
                       : variant < 10 ? SourceStretchMode::tonal
                       : variant < 14 ? SourceStretchMode::beats
                                      : SourceStretchMode::texture;
        if (!available(options.mode))
            continue;
        options.outputRate = variant % 4 < 2 ? 48000 : 44100;
        options.service = variant % 2 ? &service : nullptr;
        const bool perChannel = variant >= 6 && variant < 10;
        auto points = last;
        if (variant < 4)
            for (auto& point : points)
                point.pitchSemitones = 0;
        if (options.outputRate == 44100)
            for (auto& point : points) {
                point.outputFrame = point.outputFrame * 9 / 10;
                point.sourceFrame *= .9;
            }
        const std::span<const std::vector<SourcePitchPoint>> pitch =
            perChannel ? std::span<const std::vector<SourcePitchPoint>>(curves)
                       : std::span<const std::vector<SourcePitchPoint>>();
        ReadAheadSource<float> live, direct;
        options.timeMap = {{0, 0, 0}, {60000, 66000, 0}, {240000, 240000, 0}};
        ok(live.prepare(files.path, options));
        options.timeMap = points;
        if (perChannel)
            options.channelPitch = curves;
        ok(direct.prepare(files.path, options));
        ok(live.cue(30000, 4096));
        ok(live.prefill(1000, 4096));
        std::size_t read = 0;
        ok(live.readAt(1000, a.block(), read));
        ok(live.setTimeMap(Points{{0, 0, 0}, {70000, 50000, 0}, {240000, 240000, 0}}));
        (void)live.readAt(1000 + read, a.block(), read);
        ok(live.setTimeMap(points, ReadAheadSource<float>::soon, pitch));
        require(live.info().frames == direct.info().frames, "length of the last map");
        const auto same = [&](std::uint64_t frame, std::size_t frames) {
            ok(live.prefill(frame, 4096, 10000));
            ok(direct.prefill(frame, 4096, 10000));
            std::size_t x = 0, y = 0;
            ok(live.readAt(frame, a.block(), x));
            ok(direct.readAt(frame, b.block(), y));
            for (std::size_t ch = 0; ch < 2; ++ch)
                require(std::equal(a.block().channel(ch).begin(),
                                   a.block().channel(ch).begin() + std::ptrdiff_t(frames),
                                   b.block().channel(ch).begin()),
                        "the sound of the last map after a seek");
        };
        for (const std::uint64_t frame : {120000u, 40u, 200000u})
            same(frame, 4096);
        // The kept beginning too, up to where the pages take over from it.
        require(eventually([&] { return live.cued(); }), "beginning rendered again");
        same(30000, options.mode == SourceStretchMode::repitch ? 4096 : 4096 - 256);
    }
}
// At a given frame: the old map to the last frame before it, then the fade, then the new one.
void fromAFrame() {
    Files files;
    PositionProvider provider;
    ReadAheadOptions options;
    options.provider = &provider;
    options.mode = SourceStretchMode::external;
    options.pages = 16; // 170 ms ahead at the pace below, whatever else the machine does.
    options.timeMap = anchored(100000, 100000);
    ReadAheadSource<double> source;
    ok(source.prepare(files.path, options));
    ok(source.prefill(0, 8192));
    AudioBuffer<double> out;
    ok(out.resize(2, 128));
    const auto next = anchored(100000, 130000), later = anchored(100000, 80000);
    const auto before = mapOf(options.timeMap), after = mapOf(next), last = mapOf(later);
    constexpr std::uint64_t from = 20011, soon = 40000;
    ok(source.setTimeMap(next, from));
    std::uint64_t heard = 0;
    Pace pace(96000);
    for (std::uint64_t frame = 0; frame < 60000; frame += 128) {
        if (frame == 39936)
            ok(source.setTimeMap(later));
        const auto read = readAudited(source, frame, out.block());
        require(read.count == 128, "no gap at the given frame");
        for (std::size_t n = 0; n < 128; ++n) {
            const auto at = frame + n;
            const auto value = out.block().channel(1)[n];
            if (at < from)
                require(value == evaluate(before, at), "the old map before the frame");
            else if (at >= from + 256 && at < 39936)
                require(value == evaluate(after, at), "the new map after the fade");
            else if (at < 39936)
                require(value > evaluate(before, at) && value < evaluate(after, at), "the fade");
            else if (!heard && value != evaluate(after, at))
                heard = at;
            else if (heard && at >= heard + 256)
                require(value == evaluate(last, at), "the last map");
        }
        pace.wait(128);
    }
    require(heard && heard < soon + 6000, "as soon as possible is soon");
    require(provider.log.primes == 3, "one start for each map");
}
// What the new map plays in the same way is not read again.
void keptPages() {
    Files files;
    PositionProvider provider;
    ReadAheadOptions options;
    options.provider = &provider;
    options.mode = SourceStretchMode::external;
    options.pages = 16;
    options.timeMap = {{0, 0, 0}, {30000, 30000, 0}, {60000, 60000, 0}, {200000, 200000, 0}};
    ReadAheadSource<double> source;
    ok(source.prepare(files.path, options));
    ok(source.prefill(0, 8192));
    AudioBuffer<double> out;
    ok(out.resize(2, 512));
    auto points = options.timeMap;
    points[2].sourceFrame = 70000;
    const auto map = mapOf(points);
    ok(source.setTimeMap(points));
    Pace pace(96000);
    for (std::uint64_t frame = 0; frame < 80000; frame += 512) {
        const auto read = readAudited(source, frame, out.block());
        require(read.count == 512, "no gap");
        for (std::size_t n = 0; n < 512; ++n)
            require(out.block().channel(0)[n] == evaluate(map, frame + n), "one single path");
        pace.wait(512);
    }
    require(provider.log.primes == 1, "the stream goes on where the maps part");
    // A loop that the change does not touch.
    source.setLoop(80000, 84000);
    points[2].sourceFrame = 55000;
    points[1].sourceFrame = 27000;
    points.insert(points.begin() + 3, {75000, 78000, 0});
    points.insert(points.begin() + 4, {90000, 92000, 0});
    ok(source.setTimeMap(points));
    ok(source.prefill(80000, 8192));
    std::size_t count = 0;
    ok(source.readAt(80000, out.block(), count));
    // Every turn of the loop starts the stretching again: wait until all the pages are full.
    const auto settled = [&] {
        const auto calls = provider.log.calls.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        return calls == provider.log.calls;
    };
    require(eventually(settled), "every page is read");
    const auto primes = provider.log.primes.load();
    points[1].sourceFrame = 29000;
    ok(source.setTimeMap(points));
    require(eventually(settled), "idle");
    require(provider.log.primes == primes, "nothing starts again for a part that is not played");
}
// Maps, loops, seeks and given frames at random. Each sample must come from one of the maps
// published since the last seek, never an older one after a newer one, with short fades only.
template <bool alone> void anything() {
    Files files;
    StreamService service;
    ok(service.start({1}));
    PositionProvider provider;
    ReadAheadOptions options;
    options.provider = &provider;
    options.mode = SourceStretchMode::external;
    options.pageFrames = options.controlQuantumFrames = 256;
    options.service = alone ? nullptr : &service;
    options.timeMap = anchored(100000, 100000);
    ReadAheadSource<double> source;
    ok(source.prepare(files.path, options));
    std::vector<SourceTimeMap> maps{mapOf(options.timeMap)};
    ok(source.cue(4000));
    AudioBuffer<double> out;
    ok(out.resize(2, 128));
    Random random(alone ? 11 : 12);
    std::uint64_t frame = 0, first = 0, end = 0, played = 0, faded = 0;
    std::size_t oldest = 0, stuck = 0, run = 0, switches = 0;
    const auto randomMap = [&] {
        const auto total = 40000 + random(length - 40000);
        const auto at = 1000 + random(total - 2000);
        const auto speed = .8 + double(random(1000)) / 2500;
        const auto source_ = double(at) * speed;
        const auto rest = std::min(double(length) - source_, double(total - at) * 1.1);
        Points points{{0, 0, 0}, {at, source_, 0}, {total, source_ + rest, 0}};
        // Often only the end moves, as when an anchor is dragged.
        if (random(2) && maps.back().points()[1].outputFrame < total - 1000) {
            const auto& kept = maps.back().points()[1];
            points[1] = kept;
            points[2].sourceFrame =
                std::min(double(length), kept.sourceFrame + double(total - kept.outputFrame));
        }
        return points;
    };
    for (unsigned turn = 0; turn < 12000; ++turn) {
        const auto choice = random(100);
        if (choice < 5) {
            const auto points = randomMap();
            const auto from = random(3)
                                  ? ReadAheadSource<double>::soon
                                  : frame + random(4000) - std::min<std::uint64_t>(frame, 500);
            const auto status = source.setTimeMap(points, from);
            if (status == Status::ok)
                maps.push_back(mapOf(points));
            else
                require(status == Status::invalid_argument, "only a wrong map is refused");
        } else if (choice < 9) {
            const auto size = 1 + random(random(2) ? 200 : 5000);
            first = random(3) ? frame - std::min(frame, random(size + 1)) : random(60000);
            end = random(4) ? first + size : first;
            if (end > source.info().frames)
                first = end = 0;
            source.setLoop(first, end);
        } else if (choice == 9 || frame >= source.info().frames) {
            frame = random(2) ? 4000 + random(1500) : random(source.info().frames);
            // Even to the same place: a seek would be missed if it continued the stream.
            (void)source.rest();
            oldest = maps.size() - 1;
            run = 0;
        }
        if (end > first && frame == end)
            frame = first;
        const auto wrap = frame < end ? end - frame : length * 4;
        const auto wanted = std::size_t(std::min<std::uint64_t>(1 + random(128), wrap));
        const auto read = readAudited(source, frame, out.block(wanted));
        if (read.status != Status::would_block && read.status != Status::end_of_stream)
            ok(read.status);
        for (std::size_t n = 0; n < read.count; ++n) {
            const auto value = out.block().channel(0)[n];
            const auto at = frame + n;
            auto match = oldest;
            auto low = evaluate(maps[oldest], at), high = low;
            while (match < maps.size() && evaluate(maps[match], at) != value) {
                low = std::min(low, evaluate(maps[match], at));
                high = std::max(high, evaluate(maps[match], at));
                ++match;
            }
            if (match < maps.size()) {
                switches += match != oldest;
                oldest = match;
                run = 0;
            } else {
                require(value >= low - 1e-6 && value <= high + 1e-6, "between two maps");
                require(++run <= 256, "a short fade");
                ++faded;
            }
        }
        frame += read.count;
        played += read.count;
        stuck = read.count ? 0 : stuck + 1;
        require(stuck < 4000, "the playback goes on");
        if (read.status == Status::end_of_stream)
            frame = source.info().frames;
        else if (read.count < wanted) {
            if (random(4) == 0) {
                frame += wanted - read.count;
                if (end > first && frame == end)
                    frame = first;
                source.skipUnderrun(frame);
            }
            // Not a sleep, which can last 15 ms.
            const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(100);
            while (std::chrono::steady_clock::now() < until)
                std::this_thread::yield();
        }
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(150);
        while (random(3) && std::chrono::steady_clock::now() < until)
            std::this_thread::yield();
    }
    require(played > 200000 && faded > 2000 && switches > 60, "enough of everything");
}
// Each channel follows its own pitch, also when it changes during playback.
void pitchPerChannel() {
    Folder folder;
    const auto path = folder.root / "same.wav";
    writeFile(
        path, 2, length, [](std::size_t, std::size_t i) { return tone(double(i), 1000); }, 48000,
        AudioEncoding::float64);
    ReadAheadOptions options;
    options.mode = SourceStretchMode::complex;
    options.timeMap = anchored(100000, 100000);
    options.channelPitch = {{}, {{0, 12}}};
    ReadAheadSource<double> source;
    ok(source.prepare(path, options));
    AudioBuffer<double> out;
    ok(out.resize(2, 8192));
    const auto check = [&](double left, double right) {
        ok(source.prefill(48000, 8192, 10000));
        std::size_t read = 0;
        ok(source.readAt(48000, out.block(), read));
        for (std::size_t ch = 0; ch < 2; ++ch) {
            const auto level = [&](double hz) {
                std::complex<double> sum = 0;
                for (std::size_t i = 0; i < 8192; ++i)
                    sum += out.block().channel(ch)[i] *
                           std::polar(1., -2 * std::numbers::pi * hz * double(i) / 48000);
                return std::abs(sum) * 2 / 8192;
            };
            require(level(ch ? right : left) > .25, "each channel at its pitch");
            require(level(ch ? left : right) < .05, "and not at the other");
        }
    };
    check(1000, 2000);
    const std::vector<std::vector<SourcePitchPoint>> swapped{{{0, 12}}, {{0, -12}}};
    ok(source.setTimeMap(options.timeMap, ReadAheadSource<double>::soon, swapped));
    check(2000, 500);
    const std::vector<std::vector<SourcePitchPoint>> high{{{0, 40}}, {{0, 0}, {500, 60}}};
    require(source.setTimeMap(options.timeMap, 0, high) == Status::invalid_argument,
            "a pitch beyond the limits");
    require(source.setTimeMap(options.timeMap, 0, {swapped.data(), 1}) == Status::channel_mismatch,
            "one curve for each channel");
}
void refusals() {
    Files files;
    ReadAheadSource<float> source;
    require(source.setTimeMap(anchored(10, 10)) == Status::not_prepared, "not prepared");
    ok(source.prepare(files.path));
    require(source.setTimeMap(anchored(10, 10)) == Status::unsupported_format, "no map mode");
    ReadAheadOptions options;
    options.mode = SourceStretchMode::repitch;
    ok(source.prepare(files.path, options));
    require(source.setTimeMap({}) == Status::invalid_argument, "no point");
    require(source.setTimeMap(Points{{0, 0, 0}, {10, 1e9, 0}}) == Status::invalid_argument,
            "beyond the file");
    const std::vector<std::vector<SourcePitchPoint>> curves(2);
    require(source.setTimeMap(anchored(1000, 1000), 0, curves) == Status::unsupported_format,
            "no separate pitch without a stretch");
    require(source.info().frames == length, "a refused map changes nothing");
    ok(source.setTimeMap(Points{{0, 0, 0}, {1000, 1000, 0}}));
    require(source.info().frames == 1000 && source.stretchInfo().timelineFrames == 1000, "length");
    AudioBuffer<float> out;
    ok(out.resize(2, 512));
    std::size_t read = 0;
    ok(source.prefill(800, 200));
    require(source.readAt(800, out.block(), read) == Status::end_of_stream && read == 200,
            "the new end");
}
} // namespace
void liveTimeMapRegression() {
    refusals();
    pitchPerChannel();
    fromAFrame();
    keptPages();
    seekPlaysTheLastMap();
    anything<true>();
    anything<false>();
    oneMoveIsEnough();
    hundredMoves();
    std::cout << "PASS live time maps: hundred moves, seeks, given frames, random changes\n";
}
