// Shared threads on this machine, without any device, in about a minute.
//   crew     longest block of a live graph, alone or with helpers, while a render fills the machine
//   streams  a thousand prepared sources and two hundred played, with one service or with one
//            thread for each source
#include "StreamFixtures.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cyaudio/core/RenderCrew.h>
#include <iostream>
#include <vector>
namespace {
using namespace cyaudio;
using namespace streamTests;
using Clock = std::chrono::steady_clock;
constexpr std::size_t block = 256;
constexpr double rate = 48000;
double micros(Clock::time_point from) {
    return std::chrono::duration<double, std::micro>(Clock::now() - from).count();
}
struct Times {
    std::vector<double> values;
    [[nodiscard]] double at(double q) {
        std::sort(values.begin(), values.end());
        return values[std::size_t(q * double(values.size() - 1))];
    }
    void print() {
        std::printf(" samples=%zu medianUs=%.1f p99Us=%.1f maxUs=%.1f", values.size(), at(.5),
                    at(.99), at(1));
    }
};
// The callback of a sound card has this priority.
void beUrgent() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
#endif
}
struct Work {
    std::vector<AudioBuffer<float>> sound;
    std::size_t turns = 1;
    explicit Work(std::size_t tasks) : sound(tasks) {
        for (auto& buffer : sound) {
            ok(buffer.resize(1, block));
            std::fill_n(buffer.block().channel(0).begin(), block, .1f);
        }
    }
    static void task(void* context, std::size_t index) noexcept {
        auto& work = *static_cast<Work*>(context);
        const auto x = work.sound[index].block().channel(0);
        float a = 0, b = 0;
        for (std::size_t turn = 0; turn < work.turns; ++turn)
            for (auto& value : x) {
                a += .1f * (value - a);
                b += .1f * (a - b);
                value = value * .999f + b * .001f;
            }
    }
};
void crew(double seconds) {
    constexpr std::size_t tasks = 64;
    std::thread([&] {
        beUrgent();
        Work live(tasks);
        for (double cost = 0; cost < 30; live.turns += live.turns / 4 + 1) {
            const auto start = Clock::now();
            Work::task(&live, 0);
            cost = micros(start);
        }
        for (const bool busy : {false, true})
            for (const auto helpers : {std::size_t{0}, RenderCrew::recommendedHelpers()}) {
                RenderCrew crew, offline;
                ok(crew.start(helpers));
                std::atomic<std::uint64_t> rendered{0};
                std::thread render;
                if (busy) {
                    // One background thread for each core: nothing of the machine stays free.
                    const auto cores = std::max(2u, std::thread::hardware_concurrency());
                    ok(offline.start(cores - 1, CrewPriority::background));
                    render = std::thread([&] {
                        Work work(cores * 8);
                        work.turns = live.turns * 8;
                        while (offline.run(&Work::task, &work, work.sound.size()))
                            ++rendered;
                    });
                }
                Times times;
                Pace pace(rate);
                unsigned late = 0;
                for (double t = 0; t < seconds; t += block / rate) {
                    const auto start = Clock::now();
                    crew.run(&Work::task, &live, tasks);
                    const auto cost = micros(start);
                    times.values.push_back(cost);
                    late += cost > block / rate * 1e6;
                    pace.wait(block);
                }
                if (busy) {
                    offline.interrupt();
                    render.join();
                }
                std::printf("crew helpers=%zu prioritized=%d background=%d", helpers,
                            crew.prioritized(), busy);
                times.print();
                std::printf(" limitUs=%.0f late=%u backgroundPasses=%llu\n", block / rate * 1e6,
                            late, static_cast<unsigned long long>(rendered.load()));
                std::fflush(stdout);
            }
    }).join();
}
void streams(double seconds) {
    constexpr std::size_t files = 40, frames = 96000, prepared = 1000, playing = 200;
    Folder folder;
    const auto name = [&](std::size_t i) {
        return folder.root / ("m" + std::to_string(i % files) + ".wav");
    };
    for (std::size_t i = 0; i < files; ++i)
        writeFile(name(i), 2, frames,
                  [&](std::size_t ch, std::size_t n) { return named(i, (n + ch) % 100000); });
#if defined(_WIN32)
    // Alone, each source keeps its file open: beyond 512 the C runtime refuses by default.
    require(_setmaxstdio(2048) == 2048, "open files");
#endif
    for (const bool shared : {true, false}) {
        const auto before = processThreads();
        StreamService service;
        ReadAheadOptions options;
        options.pages = 16;
        if (shared) {
            ok(service.start());
            options.service = &service;
        }
        std::vector<ReadAheadSource<float>> sources(prepared);
        const auto start = Clock::now();
        for (std::size_t i = 0; i < prepared; ++i) {
            ok(sources[i].prepare(name(i), options));
            ok(sources[i].cue(0, 4096));
        }
        require(eventually([&] {
                    return std::all_of(sources.begin(), sources.end(),
                                       [](const auto& s) { return s.cued(); });
                }),
                "prepared");
        const auto preparing = micros(start) * 1e-3;
        const auto threads = processThreads() - before;
        const auto resting = service.info().memory;
        AudioBuffer<float> out;
        ok(out.resize(2, block));
        Times one, all;
        std::size_t missing = 0;
        std::thread([&] {
            beUrgent();
            Pace pace(rate);
            std::vector<std::uint64_t> frame(playing, 0);
            for (double t = 0; t < seconds; t += block / rate) {
                const auto whole = Clock::now();
                for (std::size_t i = 0; i < playing; ++i) {
                    if (frame[i] + block > frames)
                        frame[i] = 0; // Launched again, from its kept beginning.
                    std::size_t read = 0;
                    const auto single = Clock::now();
                    (void)sources[i * 5].readAt(frame[i], out.block(), read);
                    one.values.push_back(micros(single));
                    missing += block - read;
                    frame[i] += block;
                }
                all.values.push_back(micros(whole));
                pace.wait(block);
            }
        }).join();
        const auto info = service.info();
        // All of them jump at the same time to a place that nothing keeps ready.
        Times jump;
        for (std::uint64_t turn = 0; turn < 10; ++turn) {
            const auto at = 20000 + turn * 5000;
            std::vector<bool> done(playing, false);
            const auto begin = Clock::now();
            for (std::size_t left = playing; left;)
                for (std::size_t i = 0; i < playing; ++i) {
                    std::size_t read = 0;
                    if (done[i])
                        continue;
                    (void)sources[i * 5].readAt(at, out.block(), read);
                    if (read == block) {
                        done[i] = true;
                        --left;
                        jump.values.push_back(micros(begin));
                    }
                }
        }
        std::printf("streams shared=%d prepared=%zu playing=%zu threads=%zu preparingMs=%.0f "
                    "restingMiB=%.1f peakMiB=%.1f openFiles=%zu missingFrames=%zu\n",
                    shared, prepared, playing, threads, preparing, double(resting) / 1048576,
                    double(info.memoryPeak) / 1048576, info.openFiles, missing);
        std::printf("streams shared=%d measure=readAt", shared);
        one.print();
        std::printf("\nstreams shared=%d measure=allReads", shared);
        all.print();
        std::printf("\nstreams shared=%d measure=jumpOfAll", shared);
        jump.print();
        std::printf("\n");
        std::fflush(stdout);
    }
}
} // namespace
int main(int count, char** arguments) {
    try {
        const auto wanted = [&](const char* name) {
            return count < 2 || !std::strcmp(arguments[1], name);
        };
        if (wanted("crew"))
            crew(6);
        if (wanted("streams"))
            streams(8);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
