#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <cyaudio/CyAudioCore.h>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <thread>
void runRealtimeAudit(void (*)(void*) noexcept, void*);
namespace {
using namespace cydsp;
using namespace cyaudio;
void require(bool v, const char* m) {
    if (!v)
        throw std::runtime_error(m);
}
void ok(Status s) {
    require(s == Status::ok, "sources status");
}
struct Fixture {
    std::filesystem::path root;
    Fixture() {
        std::filesystem::path base;
#if defined(_MSC_VER)
        char* configured = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&configured, &length, "CYAUDIOCORE_TEST_TMP") == 0 && configured)
            base = configured;
        std::free(configured);
        if (base.empty())
            base = std::filesystem::temp_directory_path();
#else
        const auto* configured = std::getenv("CYAUDIOCORE_TEST_TMP");
        base =
            configured ? std::filesystem::path(configured) : std::filesystem::temp_directory_path();
#endif
        const auto key = std::chrono::steady_clock::now().time_since_epoch().count();
        root = base / ("cydsp-sources-" + std::to_string(key));
        std::filesystem::create_directories(root);
    }
    ~Fixture() {
        std::error_code e;
        std::filesystem::remove(root / "cache.peaks", e);
        std::filesystem::remove(root / "input.wav", e);
        std::filesystem::remove(root / "record.wav", e);
        std::filesystem::remove(root, e);
    }
};
template <Sample T> void sources() {
    Fixture fixture;
    constexpr std::size_t size = 8192;
    AudioBuffer<T> input, out;
    ok(input.resize(2, size));
    ok(out.resize(2, 256));
    for (std::size_t ch = 0; ch < 2; ++ch)
        for (std::size_t i = 0; i < size; ++i)
            input.block().channel(ch)[i] =
                static_cast<T>(.3 * std::sin(2 * std::numbers::pi * (ch ? 2000 : 1000) *
                                             static_cast<double>(i) / 48000));
    AudioFileWriter writer;
    AudioFileInfo info;
    info.sampleRate = 48000;
    info.channels = 2;
    info.encoding = AudioEncoding::float64;
    ok(writer.open(fixture.root / "input.wav", AudioFileFormat::wav, info, {}, size));
    ok(writer.write(AudioBlock<const T>(input.block())));
    ok(writer.close());
    WaveformPeakCache peaks;
    ok(peaks.build(fixture.root / "input.wav", 256));
    require(peaks.levels() == 6 && peaks.peaks(0).size() == 32, "waveform pyramid shape");
    for (std::size_t ch = 0; ch < 2; ++ch) {
        const auto level = peaks.peaks(ch, peaks.levels() - 1);
        double power = 0, min = 1, max = -1;
        for (auto value : input.block().channel(ch)) {
            power += double(value) * value;
            min = std::min(min, double(value));
            max = std::max(max, double(value));
        }
        require(level.size() == 1 && std::abs(level[0].minimum - min) < 1e-7 &&
                    std::abs(level[0].maximum - max) < 1e-7 &&
                    std::abs(level[0].rms - std::sqrt(power / size)) < 1e-7,
                "independent peak/RMS aggregation");
    }
    ok(peaks.save(fixture.root / "cache.peaks"));
    WaveformPeakCache loaded;
    ok(loaded.load(fixture.root / "cache.peaks", fixture.root / "input.wav"));
    require(loaded.info()->frames == size &&
                loaded.info()->formatName == peaks.info()->formatName &&
                loaded.selectLevel(1024) == 2,
            "persistent cache identity");
    {
        std::fstream corrupt(fixture.root / "cache.peaks",
                             std::ios::binary | std::ios::in | std::ios::out);
        corrupt.seekp(12);
        corrupt.put(char(99));
    }
    require(loaded.load(fixture.root / "cache.peaks", fixture.root / "input.wav") ==
                    Status::invalid_argument &&
                loaded.info()->frames == size,
            "cache corruption rejection");
    ImpulseResponse<T> ir;
    ImpulseLoadOptions irOptions;
    ok(ir.load(fixture.root / "input.wav", irOptions));
    require(ir.samples().channels() == 2 && ir.samples().frames() == size &&
                ir.sampleRate() == info.sampleRate, "IR native layout");
    for (std::size_t ch = 0; ch < 2; ++ch)
        require(std::equal(ir.samples().channel(ch).begin(), ir.samples().channel(ch).end(),
                           input.block().channel(ch).begin()), "IR native channel samples");
    irOptions.backend = static_cast<CpuBackend>(-1);
    require(ir.load(fixture.root / "input.wav", irOptions) == Status::unsupported_backend &&
                ir.samples().frames() == size, "IR native layout still validates the backend");
    irOptions.backend = CpuBackend::automatic;
    irOptions.sampleRate = 24000;
    ok(ir.load(fixture.root / "input.wav", irOptions));
    require(ir.samples().channels() == 2 && ir.samples().frames() == size / 2,
            "IR resampling with unchanged channels");
    for (std::size_t ch = 0; ch < 2; ++ch)
        for (std::size_t i = 128; i < 512; ++i)
            require(std::abs(double(ir.samples().channel(ch)[i]) - input.block().channel(ch)[2*i]) <
                        .001, "IR native channels retain their phase and order during resampling");
    irOptions.sampleRate = 0;
    irOptions.channels = 1;
    ok(ir.load(fixture.root / "input.wav", irOptions));
    require(ir.samples().channels() == 1 && ir.samples().frames() == size,
            "IR load/channel mapping");
    for (std::size_t i = 0; i < size; ++i)
        require(std::abs(double(ir.samples().channel(0)[i]) -
                         .5 * (double(input.block().channel(0)[i]) + input.block().channel(1)[i])) <
                    1e-7,
                "IR mono average oracle");
    irOptions.sampleRate = 24000;
    ok(ir.load(fixture.root / "input.wav", irOptions));
    require(ir.samples().frames() == size / 2 && ir.sampleRate() == 24000,
            "IR centered rate conversion");
    for (std::size_t i = 128; i < 512; ++i) {
        const auto expected = .15 * (std::sin(2 * std::numbers::pi * 1000 * double(i) / 24000) +
                                     std::sin(2 * std::numbers::pi * 2000 * double(i) / 24000));
        require(std::abs(double(ir.samples().channel(0)[i]) - expected) < .001,
                "IR resampling phase oracle");
    }
    irOptions.sampleRate = 0;
    irOptions.normalize = true;
    ok(ir.load(fixture.root / "input.wav", irOptions));
    double maximum = 0;
    for (auto v : ir.samples().channel(0))
        maximum = std::max(maximum, std::abs(double(v)));
    require(std::abs(maximum - 1) < 1e-6, "IR peak normalization");
    auto moved = std::move(ir);
    require(ir.sampleRate() == 0 && moved.samples().frames() == size, "IR moved-from ownership");
    ReadAheadSource<T> source;
    ok(source.prepare(fixture.root / "input.wav", 48000, 256, 8));
    ok(source.prefill(0, 1024));
    std::size_t read = 0;
    ok(source.readAt(0, out.block(), read));
    require(read == 256, "read-ahead native count");
    for (std::size_t ch = 0; ch < 2; ++ch)
        for (std::size_t i = 0; i < 256; ++i)
            require(out.block().channel(ch)[i] == input.block().channel(ch)[i],
                    "read-ahead exact native decode");
    for (std::uint64_t first : {5000u, 3u, 7000u, 1024u}) {
        ok(source.prefill(first, 2048));
        ok(source.readAt(first, out.block(), read));
        for (std::size_t i = 0; i < 256; ++i)
            require(out.block().channel(0)[i] ==
                        input.block().channel(0)[static_cast<std::size_t>(first) + i],
                    "read-ahead random seek/epochs");
    }
    // Queue seeks while the worker is active, without control-thread prefill.
    // Every returned prefix must belong to the requested epoch, including misses.
    for (std::uint64_t first : {103u, 6000u, 21u, 4097u, 1700u, 400u}) {
        std::size_t done = 0;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (done < 256 && std::chrono::steady_clock::now() < deadline) {
            const auto s =
                source.readAt(first + done, out.block().subBlock(done, 256 - done), read);
            require(s == Status::ok || s == Status::would_block, "read-ahead seek queue status");
            for (std::size_t i = 0; i < read; ++i)
                require(out.block().channel(0)[done + i] ==
                            input.block().channel(0)[static_cast<std::size_t>(first) + done + i],
                        "read-ahead no stale epoch data");
            done += read;
            if (done < 256)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(done == 256, "read-ahead queued seek completes");
    }
    ok(source.prefill(4096, 1024));
    struct Audit {
        ReadAheadSource<T>& source;
        AudioBuffer<T>& out;
        bool good = true;
    };
    Audit audit{source, out};
    runRealtimeAudit(
        [](void* p) noexcept {
            auto& a = *static_cast<Audit*>(p);
            std::size_t n = 0;
            a.good = a.source.readAt(4096, a.out.block(), n) == Status::ok && n == 256;
        },
        &audit);
    require(audit.good, "read-ahead realtime memory audit");
    source.close();
    ok(source.prepare(fixture.root / "input.wav", 44100, 256, 8));
    require(source.info().frames == (size * 44100 + 47999) / 48000,
            "read-ahead converted duration");
    for (std::uint64_t first : {111u, 2048u, 4000u}) {
        ok(source.prefill(first, 2048));
        ok(source.readAt(first, out.block(), read));
        for (std::size_t i = 0; i < 256; ++i) {
            const auto reference =
                .3 * std::sin(2 * std::numbers::pi * 1000 * static_cast<double>(first + i) / 44100);
            require(std::abs(out.block().channel(0)[i] - reference) < 2e-4,
                    "centered random-access sinc time/quality");
        }
    }
    const auto last = source.info().frames - 13;
    ok(source.prefill(last, 13));
    require(source.readAt(last, out.block(), read) == Status::end_of_stream && read == 13,
            "read-ahead converted EOS count");
    for (std::size_t i = 13; i < 256; ++i)
        require(out.block().channel(0)[i] == 0, "read-ahead EOS padding");
    // The destination is output-only: stale content must not survive an empty or short read.
    const auto stale = [&] {
        for (std::size_t ch = 0; ch < out.block().channels(); ++ch)
            std::fill(out.block().channel(ch).begin(), out.block().channel(ch).end(), T{9});
    };
    const auto cleared = [&](std::size_t from) {
        for (std::size_t ch = 0; ch < out.block().channels(); ++ch)
            for (std::size_t i = from; i < out.block().frames(); ++i)
                if (out.block().channel(ch)[i] != 0)
                    return false;
        return true;
    };
    stale();
    require(source.readAt(source.info().frames, out.block(), read) == Status::end_of_stream &&
                read == 0 && cleared(0),
            "read-ahead past-end clears destination");
    stale();
    const auto seek = source.readAt(0, out.block(), read);
    require((seek == Status::ok || seek == Status::would_block) && cleared(read),
            "read-ahead unprefetched seek clears unread tail");
    source.close();
    ReadAheadOptions options;
    options.outputChannels = 1;
    options.pageFrames = 256;
    options.pages = 16;
    ok(source.prepare(fixture.root / "input.wav", options));
    ok(source.prefill(2048, 1024));
    AudioBuffer<T> mono;
    ok(mono.resize(1, 256));
    ok(source.readAt(2048, mono.block(), read));
    for (std::size_t i = 0; i < 256; ++i)
        require(std::abs(double(mono.block().channel(0)[i]) -
                         .5 * (double(input.block().channel(0)[2048 + i]) +
                               input.block().channel(1)[2048 + i])) < 1e-7,
                "worker automatic mono mapping");
    source.close();
#if defined(CYAUDIOCORE_TEST_IO)
    options.durationRatio = 2;
    options.pitchSemitones = 12;
    ok(source.prepare(fixture.root / "input.wav", options));
    require(source.info().frames == size * 2 && source.info().channels == 1,
            "worker stretch duration/channel contract");
    ok(source.prefill(0, 1024, 5000));
    std::vector<T> rendered(size * 2);
    std::size_t position = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (position < rendered.size()) {
        const auto status = source.readAt(position, mono.block(), read);
        require(status == Status::ok || status == Status::would_block ||
                    status == Status::end_of_stream,
                "worker stretch status");
        std::copy_n(mono.block().channel(0).begin(), read, rendered.begin() + position);
        position += read;
        require(std::chrono::steady_clock::now() < deadline, "worker stretch completion timeout");
        if (!read)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    auto energy = [&](double hz) {
        std::complex<double> sum = 0;
        for (std::size_t i = 6000; i < 12000; ++i) {
            require(isFinite(rendered[i]), "worker finite output");
            sum += double(rendered[i]) *
                   std::polar(1.0, -2 * std::numbers::pi * hz * double(i) / 48000);
        }
        return std::abs(sum);
    };
    require(energy(2000) > 50 && energy(4000) > 50 && energy(2000) > energy(1000) * 10,
            "worker stretch/pitch spectral reference");
    ok(source.prefill(8192, 1024, 5000));
    ok(source.readAt(8192, mono.block(), read));
    double seekEnergy = 0;
    for (auto v : mono.block().channel(0))
        seekEnergy += double(v) * v;
    require(read == 256 && seekEnergy > .1, "worker stretch seek priming");
    source.close();
#endif
    BackgroundRecorder<T> recorder;
    ok(recorder.prepare(fixture.root / "record.wav", AudioFileFormat::wav, info, 256, 8));
    for (std::size_t i = 0; i < size; i += 256) {
        auto block = AudioBlock<const T>(input.block().subBlock(i, 256));
        for (;;) {
            const auto s = recorder.push(block);
            if (s == Status::ok)
                break;
            require(s == Status::update_queue_full, "recorder bounded backpressure");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    ok(recorder.finish());
    AudioFileReader reader;
    ok(reader.open(fixture.root / "record.wav", 256));
    require(reader.info()->frames == size, "recorder drain count");
    ok(reader.read(1024, out.block(), read));
    for (std::size_t i = 0; i < 256; ++i)
        require(out.block().channel(0)[i] == input.block().channel(0)[1024 + i],
                "recorder exact worker data");
    reader.close();
    // finish immediately after the final publication; it must acquire and drain it.
    for (unsigned run = 0; run < 12; ++run) {
        ok(recorder.prepare(fixture.root / "record.wav", AudioFileFormat::wav, info, 256, 2));
        ok(recorder.push(AudioBlock<const T>(input.block().subBlock(0, 256))));
        ok(recorder.finish());
        ok(reader.open(fixture.root / "record.wav", 256));
        require(reader.info()->frames == 256, "recorder immediate finish drains final block");
        reader.close();
    }
}
// The read-ahead worker follows the loop of the transport: no gap at the wraps, and the right
// frames whatever changes while it is ahead.
template <Sample T> void loops() {
    Fixture fixture;
    constexpr std::size_t size = 8192, capacity = 8 * 256;
    AudioBuffer<T> input, out;
    ok(input.resize(1, size));
    ok(out.resize(1, 128));
    for (std::size_t i = 0; i < size; ++i) // Each frame names its position; none is silent.
        input.block().channel(0)[i] = static_cast<T>(double(i + 1) / size);
    AudioFileInfo info;
    info.sampleRate = 48000;
    info.channels = 1;
    info.encoding = AudioEncoding::float64;
    AudioFileWriter writer;
    ok(writer.open(fixture.root / "input.wav", AudioFileFormat::wav, info, {}, size));
    ok(writer.write(AudioBlock<const T>(input.block())));
    ok(writer.close());
    ReadAheadSource<T> source;
    AudioTransport<T> player;
    const auto samples = out.block().channel(0);
    struct Audit {
        AudioTransport<T>& player;
        AudioBlock<T> out;
        UnderrunPolicy policy;
        Status status = Status::not_prepared;
    };
    const auto play = [&](std::size_t frames, UnderrunPolicy policy = UnderrunPolicy::hold) {
        Audit audit{player, out.block(frames), policy};
        runRealtimeAudit(
            [](void* p) noexcept {
                auto& a = *static_cast<Audit*>(p);
                a.status = a.player.process(a.out, a.policy);
            },
            &audit);
        ok(audit.status);
    };
    const auto prepare = [&] {
        ok(source.prepare(fixture.root / "input.wav", 48000, 256, 8));
        ok(player.prepare({48000, 128, 1}, source));
    };
    TransportPosition position;
    // Everything the cache holds is played without a miss, across long and tiny loops, and at
    // the very end of the file.
    for (const auto& [first, end] : std::initializer_list<std::pair<std::uint64_t, std::uint64_t>>{
             {1000, 1700}, {1000, 1001}, {5, 8}, {7000, size}, {0, size}, {300, 556}}) {
        prepare();
        ok(player.enqueue({TransportAction::setLoop, first, end, true}));
        play(128);                  // Still paused: only hands the loop to the source.
        const auto begin = end - 1; // The first wrap comes at once.
        ok(source.prefill(begin, capacity));
        ok(player.enqueue({TransportAction::seek, begin}));
        ok(player.enqueue({TransportAction::play}));
        std::uint64_t expected = begin;
        for (std::size_t block = 0; block < capacity / 128; ++block) {
            play(128);
            for (const auto v : samples) {
                require(v == input.block().channel(0)[std::size_t(expected)],
                        "gapless loop from the read-ahead cache");
                expected = expected + 1 == end ? first : expected + 1;
            }
        }
        ok(player.position(position));
        require(position.underruns == 0 && source.underruns() == 0 && position.frame == expected,
                "loop wraps without an underrun");
    }
    // Setting, changing and removing the loop during playback, at random. A mirror of the
    // transport knows which frame each output sample must be.
    prepare();
    std::uint64_t frame = 0, first = 0, end = 0;
    bool loop = false;
    std::uint32_t seed = 20261224;
    const auto random = [&](std::uint64_t below) {
        seed = seed * 1664525u + 1013904223u;
        return std::uint64_t(seed >> 8) % below;
    };
    std::uint64_t played = 0, kept = 0;
    ok(source.prefill(0, capacity));
    for (unsigned turn = 0; turn < 3000; ++turn) {
        if (random(6) == 0) {
            loop = random(4) != 0;
            // Around the position more often than not, short and long, so that the change falls
            // inside what is already cached.
            const auto length = 1 + random(random(2) ? 40 : 1500);
            first = random(3) ? frame - std::min(frame, random(length + 1)) : random(size - 2000);
            first = std::min<std::uint64_t>(first, size - length);
            end = first + length;
            ok(player.enqueue({TransportAction::setLoop, first, end, loop}));
        }
        if (random(60) == 0 || (!loop && frame > size - 2000)) {
            frame = random(size - 2000);
            ok(player.enqueue({TransportAction::seek, frame}));
        }
        ok(player.enqueue({TransportAction::play}));
        const auto policy = random(2) ? UnderrunPolicy::hold : UnderrunPolicy::silenceAndAdvance;
        const auto count = std::size_t(1 + random(128));
        play(count, policy);
        std::size_t silent = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (loop && (frame >= end || frame < first))
                frame = first;
            if (samples[i] != 0) {
                require(!silent || policy == UnderrunPolicy::silenceAndAdvance,
                        "hold keeps the frames together");
                require(samples[i] == input.block().channel(0)[std::size_t(frame)],
                        "right frame after a loop change");
                ++played;
            } else if (++silent && policy == UnderrunPolicy::hold)
                continue;
            ++frame;
            if (loop && frame == end)
                frame = first;
        }
        ok(player.position(position));
        if (position.frame != frame)
            throw std::runtime_error("transport position after a loop change");
        kept += silent == 0;
        // Not a sleep: it can last 15 ms, and the worker needs far less.
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(300);
        while ((silent || random(3) == 0) && std::chrono::steady_clock::now() < until)
            std::this_thread::yield();
    }
    require(played > 50000 && kept > 1000, "the source keeps up with the loop changes");
}
} // namespace
void sourcesRegression() {
    sources<float>();
    sources<double>();
    loops<float>();
    loops<double>();
}
