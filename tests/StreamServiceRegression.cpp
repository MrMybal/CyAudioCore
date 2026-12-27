#include "StreamFixtures.h"
#include <algorithm>
#include <iostream>
#include <mutex>
#include <vector>
void runRealtimeAudit(void (*)(void*) noexcept, void*);
namespace {
using namespace streamTests;
constexpr std::size_t fileFrames = 131072, files = 8;
std::filesystem::path nameOf(const Folder& folder, std::size_t file) {
    return folder.root / ("input" + std::to_string(file) + ".wav");
}
void writeFiles(const Folder& folder) {
    for (std::size_t file = 0; file < files; ++file)
        writeFile(nameOf(folder, file), 1, fileFrames,
                  [&](std::size_t, std::size_t i) { return named(file, i); });
}
// Reads without allocating nor blocking, checked on the calling thread.
struct Read {
    ReadAheadSource<float>& source;
    std::uint64_t first;
    AudioBlock<float> out;
    std::size_t count = 0;
    Status status = Status::not_prepared;
};
Read readAudited(ReadAheadSource<float>& source, std::uint64_t first, AudioBlock<float> out) {
    Read read{source, first, out};
    runRealtimeAudit(
        [](void* context) noexcept {
            auto& r = *static_cast<Read*>(context);
            r.status = r.source.readAt(r.first, r.out, r.count);
        },
        &read);
    return read;
}
// A thousand sources with their beginning in memory, two hundred of them launched in the same
// block: the threads do not change, the files are only open for those that play.
void manySources() {
    Folder folder;
    writeFiles(folder);
    constexpr std::size_t prepared = 1000, playing = 200, block = 256;
    const auto before = processThreads();
    StreamService service;
    ok(service.start({3, 256u << 20, prepared}));
    require(processThreads() == before + 3, "threads of the service");
    require(roomFor(prepared), "room for every file before the playback");
    std::vector<ReadAheadSource<float>> sources(prepared);
    ReadAheadOptions options;
    options.service = &service;
    options.pages = 16;
    const auto start = [](std::size_t i) { return std::uint64_t(i * 37 % 20000); };
    for (std::size_t i = 0; i < prepared; ++i) {
        ok(sources[i].prepare(nameOf(folder, i % files), options));
        ok(sources[i].cue(start(i), 8192));
    }
    ReadAheadSource<float> extra;
    require(extra.prepare(nameOf(folder, 0), options) == Status::not_prepared,
            "no more streams than asked for");
    require(eventually([&] {
                return std::all_of(sources.begin(), sources.end(),
                                   [](const auto& s) { return s.cued(); });
            }),
            "every beginning is in memory");
    require(eventually([&] { return service.info().openFiles == 0; }), "files closed at rest");
    const auto resting = service.info().memory;
    require(resting == prepared * 8192 * sizeof(float), "memory of the beginnings only");
    require(processThreads() == before + 3, "threads with a thousand sources");
    AudioBuffer<float> out;
    ok(out.resize(1, block));
    std::vector<std::uint64_t> frame(playing);
    for (std::size_t i = 0; i < playing; ++i)
        frame[i] = start(i * 5);
    Pace pace(48000 * paceFactor);
    std::size_t missing = 0, opened = 0;
    for (unsigned turn = 0; turn < 48000 * 3 / 2 / block; ++turn) {
        for (std::size_t i = 0; i < playing; ++i) {
            const auto read = readAudited(sources[i * 5], frame[i], out.block());
            require(read.status == Status::ok || read.status == Status::would_block, "read status");
            for (std::size_t n = 0; n < read.count; ++n)
                require(out.block().channel(0)[n] == float(named(i * 5 % files, frame[i] + n)),
                        "exact samples");
            frame[i] += read.count;
            missing += block - read.count;
        }
        opened = std::max(opened, service.info().openFiles);
        pace.wait(block);
    }
    require(processThreads() == before + 3, "threads while two hundred play");
    require(!missing, "two hundred sources without a gap");
    require(opened == playing, "one open file for each source that plays");
    for (std::size_t i = 0; i < playing; ++i)
        ok(sources[i * 5].rest());
    require(eventually([&] {
                const auto info = service.info();
                return info.openFiles == 0 && info.memory == resting;
            }),
            "files and pages given back");
    // Launched again, at once, from what stayed in memory.
    for (std::size_t i = 0; i < playing; ++i) {
        const auto read = readAudited(sources[i * 5], start(i * 5), out.block());
        require(read.status == Status::ok && read.count == block, "served from memory");
    }
    for (auto& source : sources)
        source.uncue();
    for (std::size_t i = 0; i < playing; ++i)
        ok(sources[i * 5].rest());
    require(eventually([&] { return service.info().memory == 0; }), "uncue gives the memory back");
    sources.clear();
    require(service.info().streams == 0, "closed sources leave the service");
    service.stop();
    require(processThreads() == before, "the threads end with the service");
}
// One thread, busy; three sources ask for pages meanwhile. Then they get them in the order in
// which they will need them, not in the order in which they asked.
class OrderProvider final : public SourceStretchProvider {
    struct Processor final : SourceStretchProcessor<float> {
        OrderProvider& owner;
        int name;
        Processor(OrderProvider& o, int n) : owner(o), name(n) {}
        SourceStretchCapabilities capabilities() const noexcept override {
            SourceStretchCapabilities c;
            c.available = true;
            return c;
        }
        Status prepare(const ProcessSpec&, std::size_t, CpuBackend) noexcept override {
            return Status::ok;
        }
        std::size_t inputLatency() const noexcept override {
            return 0;
        }
        std::size_t outputLatency() const noexcept override {
            return 0;
        }
        Status prime(AudioBlock<const float>, const SourceStretchControl&) noexcept override {
            return Status::ok;
        }
        Status process(AudioBlock<const float> in, AudioBlock<float> out,
                       const SourceStretchControl&) noexcept override {
            if (name == 0) {
                owner.entered = true;
                owner.hold.wait(true);
            }
            const std::lock_guard lock(owner.mutex);
            owner.order.push_back(name);
            std::copy(in.channel(0).begin(), in.channel(0).end(), out.channel(0).begin());
            return Status::ok;
        }
    };

  public:
    int next = 0;
    std::atomic<bool> hold{true}, entered{false};
    std::mutex mutex;
    std::vector<int> order;
    Status create(SourceStretchMode,
                  std::unique_ptr<SourceStretchProcessor<float>>& out) noexcept override {
        out = std::make_unique<Processor>(*this, next++);
        return Status::ok;
    }
    Status create(SourceStretchMode,
                  std::unique_ptr<SourceStretchProcessor<double>>&) noexcept override {
        return Status::unsupported_format;
    }
};
void mostUrgentFirst() {
    Folder folder;
    writeFiles(folder);
    StreamService service;
    ok(service.start({1}));
    OrderProvider provider;
    provider.order.reserve(256);
    ReadAheadOptions options;
    options.service = &service;
    options.provider = &provider;
    options.mode = SourceStretchMode::external;
    options.pageFrames = options.controlQuantumFrames = 1024;
    options.pages = 8;
    std::vector<ReadAheadSource<float>> sources(4);
    for (auto& source : sources)
        ok(source.prepare(nameOf(folder, 0), options));
    ok(sources[0].preload(0));
    require(eventually([&] { return provider.entered.load(); }), "the thread is busy");
    ok(sources[1].preload(0, 60));
    ok(sources[2].preload(0, 30));
    ok(sources[3].preload(0, 10));
    provider.hold = false;
    provider.hold.notify_all();
    require(eventually([&] {
                const std::lock_guard lock(provider.mutex);
                return provider.order.size() == 32;
            }),
            "every page is read");
    const std::lock_guard lock(provider.mutex);
    std::vector<int> expected;
    for (const int name : {0, 3, 2, 1})
        expected.insert(expected.end(), 8, name);
    require(provider.order == expected, "the most urgent pages first");
}
// More sources than the limit can hold: it is never passed, and what a source gives back lets
// another one go on.
void memoryLimit() {
    Folder folder;
    writeFiles(folder);
    constexpr std::size_t count = 40, page = 1024 * sizeof(float), limit = 60 * page;
    StreamService service;
    ok(service.start({2, limit}));
    ReadAheadOptions options;
    options.service = &service;
    std::vector<ReadAheadSource<float>> sources(count);
    for (std::size_t i = 0; i < count; ++i) {
        ok(sources[i].prepare(nameOf(folder, i % files), options));
        ok(sources[i].preload(100));
    }
    // How much more than that depends on the order in which they started.
    require(eventually([&] { return service.info().memory >= count * page; }),
            "a page at least for each source");
    AudioBuffer<float> out;
    ok(out.resize(1, 256));
    // Every source reaches its end of the passage, some only once others have left.
    for (std::size_t i = 0; i < count; ++i) {
        std::uint64_t frame = 100;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        const auto passage = [&](auto&& step) {
            while (!step()) {
                if (std::chrono::steady_clock::now() > until)
                    return false;
                std::this_thread::yield();
            }
            return true;
        };
        require(passage([&] {
                    const auto read = readAudited(sources[i], frame, out.block());
                    require(read.status == Status::ok || read.status == Status::would_block,
                            "waiting for memory is not a failure");
                    for (std::size_t n = 0; n < read.count; ++n)
                        require(out.block().channel(0)[n] == float(named(i % files, frame + n)),
                                "exact samples under the limit");
                    frame += read.count;
                    return frame >= 20000;
                }),
                "memory comes back to the sources that wait");
        ok(sources[i].rest());
    }
    require(service.info().memoryPeak <= limit, "limit never passed");
    require(eventually([&] { return service.info().memory == 0; }), "all memory given back");
    BackgroundRecorder<float> recorder;
    AudioFileInfo format;
    format.sampleRate = 48000;
    format.channels = 1;
    format.encoding = AudioEncoding::float32;
    const auto path = folder.root / "record.wav";
    require(recorder.prepare(path, AudioFileFormat::wav, format, 1024, 61, CpuBackend::automatic,
                             &service) == Status::allocation_failed &&
                !std::filesystem::exists(path),
            "a recorder that does not fit is refused, and writes nothing");
    require(service.info().postponed > 0, "the refusal is counted");
    ok(recorder.prepare(path, AudioFileFormat::wav, format, 1024, 32, CpuBackend::automatic,
                        &service));
    ok(recorder.finish());
}
// A clip launched, moved and looped at random around its kept beginning. A mirror knows the
// frame of every sample, and what the beginning holds is always there.
template <bool alone> void launches() {
    Folder folder;
    writeFiles(folder);
    StreamService service;
    ok(service.start({2}));
    ReadAheadOptions options;
    options.service = alone ? nullptr : &service;
    options.pageFrames = 256;
    ReadAheadSource<float> source;
    ok(source.prepare(nameOf(folder, 1), options));
    constexpr std::uint64_t cue = 5000, kept = 2048;
    ok(source.cue(cue, kept));
    require(eventually([&] { return source.cued(); }), "beginning in memory");
    AudioBuffer<float> out;
    ok(out.resize(1, 128));
    Random random(20261227);
    std::uint64_t frame = 0, first = 0, end = 0, sinceLaunch = kept, held = 0, played = 0;
    unsigned changes = 0;
    bool resting = true;
    const auto inside = [&](std::uint64_t at) { return at >= cue && at < cue + kept; };
    for (unsigned turn = 0; turn < 6000; ++turn) {
        const auto choice = random(40);
        // Time for the worker to read ahead: more than the beginning must be played too.
        if (choice < 8 && ++changes % 16 == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        if (choice < 3) {
            // From the cue, or a little further: both are in memory.
            frame = cue + (random(2) ? 0 : random(kept));
            sinceLaunch = 0;
            resting = false;
        } else if (choice == 3) {
            frame = random(fileFrames - 4096);
            sinceLaunch = kept;
            resting = false;
        } else if (choice == 4) {
            if (source.rest() == Status::ok) {
                resting = true;
                continue;
            }
        } else if (choice < 8) {
            const auto length = 1 + random(random(2) ? 90 : 3000);
            first = random(3) ? cue + random(kept) : random(fileFrames - 4096);
            end = random(4) ? first + length : first;
            source.setLoop(first, end);
            // A loop set outside its range has no effect before the playback enters it.
            if (!inside(first) || end > cue + kept)
                sinceLaunch = kept;
        }
        if (resting)
            continue;
        if (end > first && frame == end)
            frame = first;
        const auto wrap = frame < end ? end - frame : fileFrames;
        const auto wanted = std::size_t(std::min<std::uint64_t>(1 + random(128), wrap));
        const auto read = readAudited(source, frame, out.block(wanted));
        require(read.status == Status::ok || read.status == Status::would_block, "launch status");
        for (std::size_t n = 0; n < read.count; ++n)
            require(out.block().channel(0)[n] == float(named(1, frame + n)), "launch samples");
        if (sinceLaunch + wanted <= kept && inside(frame) && frame + wanted <= cue + kept) {
            require(read.count == wanted, "the kept beginning plays at once");
            ++held;
        } else
            sinceLaunch = kept;
        sinceLaunch += read.count;
        played += read.count;
        frame += read.count;
        if (end > first && frame == end)
            frame = first;
        if (read.count < wanted && random(3) == 0) { // The transport skips the missing part.
            frame += wanted - read.count;
            if (end > first && frame == end)
                frame = first;
            source.skipUnderrun(frame);
        }
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(200);
        while (random(2) && std::chrono::steady_clock::now() < until)
            std::this_thread::yield();
    }
    require(held > 400 && played > 150000, "enough launches and playback");
}
// The thread is held in a slow read while the changes fill their queue. What the beginning holds
// plays all the same, and rest does not claim to have given back what the thread still uses.
void lateThread() {
    Folder folder;
    writeFiles(folder);
    StreamService service;
    ok(service.start({1}));
    PositionProvider provider;
    ReadAheadOptions options;
    options.service = &service;
    options.provider = &provider;
    options.mode = SourceStretchMode::external;
    ReadAheadSource<float> source;
    ok(source.prepare(nameOf(folder, 0), options));
    constexpr std::uint64_t cue = 5000, kept = 4096;
    constexpr std::size_t block = 256;
    ok(source.cue(cue, kept));
    require(eventually([&] { return source.cued(); }), "beginning in memory");
    provider.log.closed = true;
    auto status = source.preload(60000);
    const bool held = eventually([&] { return provider.log.waiting == 1; });
    for (unsigned i = 0; i < 1000 && status == Status::ok; ++i)
        status = source.preload(60000 + i);
    AudioBuffer<float> out;
    const auto resized = out.resize(1, block);
    std::uint64_t played = 0;
    bool exact = true;
    while (held && resized == Status::ok && played < kept) {
        const auto read = readAudited(source, cue + played, out.block());
        for (std::size_t n = 0; n < read.count; ++n)
            exact = exact && out.block().channel(0)[n] == float(cue + played + n + 1);
        played += read.count;
        if (read.status != Status::ok)
            break;
    }
    const auto misses = source.underruns();
    const auto rested = source.rest();
    provider.log.closed = false; // Before any check: the thread must be able to end.
    provider.log.closed.notify_all();
    ok(resized);
    require(held && status == Status::update_queue_full, "thread held, queue full");
    require(played == kept && exact && !misses, "the beginning does not wait for the thread");
    require(rested == Status::update_queue_full, "rest asks to be called again");
    require(eventually([&] { return source.rest() == Status::ok; }), "rest once there is room");
    require(eventually([&] {
                const auto info = service.info();
                return !info.openFiles && info.memory == kept * sizeof(float);
            }),
            "only the beginning stays");
    source.uncue();
    require(eventually([&] { return !service.info().memory; }), "nothing stays");
}
// Each page takes some 15 ms, as on a disk that has a lot to do.
void slowDisk() {
    Folder folder;
    writeFiles(folder);
    StreamService service;
    ok(service.start({4}));
    PositionProvider provider;
    ReadAheadOptions options;
    options.service = &service;
    options.provider = &provider;
    options.mode = SourceStretchMode::external;
    options.pageFrames = options.controlQuantumFrames = 4096;
    options.pages = 6;
    constexpr std::size_t count = 12, block = 512;
    std::vector<ReadAheadSource<float>> sources(count);
    provider.log.sleepMilliseconds = 10;
    for (std::size_t i = 0; i < count; ++i) {
        ok(sources[i].prepare(nameOf(folder, i % files), options));
        ok(sources[i].cue(i * 100, 16384));
    }
    require(eventually([&] {
                return std::all_of(sources.begin(), sources.end(),
                                   [](const auto& s) { return s.cued(); });
            }),
            "beginnings read from the slow disk");
    AudioBuffer<float> out;
    ok(out.resize(1, block));
    Pace pace(48000);
    for (std::uint64_t frame = 0; frame < 72000; frame += block) {
        for (std::size_t i = 0; i < count; ++i) {
            const auto read = readAudited(sources[i], i * 100 + frame, out.block());
            require(read.count == block, "no gap on a slow disk");
            for (std::size_t n = 0; n < block; ++n)
                require(out.block().channel(0)[n] == float(i * 100 + frame + n + 1),
                        "samples from the slow disk");
        }
        pace.wait(block);
    }
}
void recorders() {
    Folder folder;
    writeFiles(folder);
    const auto before = processThreads();
    StreamService service;
    ok(service.start({2}));
    constexpr std::size_t count = 24, block = 256, blocks = 200;
    std::vector<BackgroundRecorder<float>> recorders(count);
    AudioFileInfo format;
    format.sampleRate = 48000;
    format.channels = 1;
    format.encoding = AudioEncoding::float32;
    const auto pathOf = [&](std::size_t i) {
        return folder.root / ("record" + std::to_string(i) + ".wav");
    };
    for (std::size_t i = 0; i < count; ++i)
        ok(recorders[i].prepare(pathOf(i), AudioFileFormat::wav, format, block, 64,
                                CpuBackend::automatic, &service));
    // A source plays meanwhile, from the same threads.
    ReadAheadOptions options;
    options.service = &service;
    ReadAheadSource<float> source;
    ok(source.prepare(nameOf(folder, 0), options));
    ok(source.prefill(0, 4096));
    require(processThreads() == before + 2, "no thread for a recorder");
    require(service.info().openFiles == count + 1, "open files");
    AudioBuffer<float> sound, out;
    ok(sound.resize(1, block));
    ok(out.resize(1, block));
    for (std::size_t b = 0; b < blocks; ++b) {
        for (std::size_t i = 0; i < count; ++i) {
            for (std::size_t n = 0; n < block; ++n)
                sound.block().channel(0)[n] = float(named(i, b * block + n));
            require(eventually([&] {
                        return recorders[i].push(AudioBlock<const float>(sound.block())) ==
                               Status::ok;
                    }),
                    "the queue empties");
        }
        std::size_t read = 0;
        (void)source.readAt(b * block, out.block(), read);
        for (std::size_t n = 0; n < read; ++n)
            require(out.block().channel(0)[n] == float(named(0, b * block + n)), "source samples");
    }
    for (std::size_t i = 0; i < count; ++i)
        if (i % 2)
            ok(recorders[i].finish());
        else // Destroyed without finish: the file is complete all the same.
            recorders[i] = {};
    for (std::size_t i = 0; i < count; ++i) {
        AudioFileReader reader;
        ok(reader.open(pathOf(i), block));
        require(reader.info()->frames == block * blocks, "recorded length");
        for (std::size_t b = 0; b < blocks; b += 7) {
            std::size_t read = 0;
            ok(reader.read(b * block, out.block(), read));
            for (std::size_t n = 0; n < block; ++n)
                require(out.block().channel(0)[n] == float(named(i, b * block + n)),
                        "recorded samples");
        }
    }
}
void lifetime() {
    Folder folder;
    writeFiles(folder);
    std::thread([] {}).join(); // A race detector starts its own thread with the first one.
    const auto before = processThreads();
    ReadAheadSource<float> source;
    ReadAheadOptions options;
    AudioBuffer<float> out;
    ok(out.resize(1, 512));
    std::size_t read = 0;
    {
        StreamService service;
        options.service = &service;
        require(source.prepare(nameOf(folder, 0), options) == Status::not_prepared,
                "a stopped service takes no source");
        ok(service.start());
        require(service.start() == Status::transition_in_progress, "started once");
        ok(source.prepare(nameOf(folder, 0), options));
    }
    ok(source.prefill(3000, 2048));
    ok(source.readAt(3000, out.block(), read));
    require(out.block().channel(0)[5] == float(named(0, 3005)), "reads after its service is gone");
    source.close();
    require(processThreads() == before, "the last source ends the threads");
    // A file that goes away while the source rests is an error of the source only.
    StreamService service;
    ok(service.start({1}));
    options.service = &service;
    const auto lost = folder.root / "lost.wav";
    std::filesystem::copy_file(nameOf(folder, 2), lost);
    ReadAheadSource<float> other;
    ok(source.prepare(lost, options));
    ok(other.prepare(nameOf(folder, 1), options));
    std::filesystem::remove(lost);
    require(source.prefill(0, 512) == Status::io_error, "missing file");
    ok(other.prefill(0, 512));
}
} // namespace
void streamServiceRegression() {
    lifetime();
    mostUrgentFirst();
    memoryLimit();
    lateThread();
    launches<false>();
    launches<true>();
    recorders();
    slowDisk();
    manySources();
    std::cout << "PASS shared streaming service: thousand sources, limit, urgency, slow disk\n";
}
