#include "LiveTestSupport.h"
#include <atomic>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cyaudio/core/RenderCrew.h>
#include <cydsp/processors/Biquad.h>
#include <cydsp/processors/MultiBusGraph.h>
#include <memory>
#include <thread>
#include <vector>
namespace {
using namespace livetest;

struct Work {
    std::vector<std::atomic<int>> done;
    std::atomic<int> helped{0};
    std::thread::id caller = std::this_thread::get_id();
    int turns = 0;
    explicit Work(std::size_t count, int length = 0) : done(count), turns(length) {}
    static void task(void* context, std::size_t index) noexcept {
        auto& work = *static_cast<Work*>(context);
        auto value = 1.0;
        for (int i = 0; i < work.turns; ++i)
            value = std::sin(value + static_cast<double>(index));
        work.done[index].fetch_add(value < 1.5 ? 1 : 2); // Never 2: the sum has to be kept.
        if (std::this_thread::get_id() != work.caller)
            work.helped.fetch_add(1);
    }
    void once(const char* why) const {
        for (const auto& n : done)
            require(n.load() == 1, why);
    }
};
// Whatever the number of helpers and of tasks, each one runs once and all are over on return.
// The work is gone at the next turn, so a late helper would be seen by AddressSanitizer.
void everyTaskOnce() {
    for (const std::size_t helpers : {0u, 1u, 3u, 8u})
        for (const auto priority : {CrewPriority::audio, CrewPriority::background}) {
            RenderCrew crew;
            ok(crew.start(helpers, priority));
            require(crew.helpers() == helpers, "helpers asked for");
            for (int run = 0; run < 1500; ++run) {
                Work work(1 + static_cast<std::size_t>(run) % 23, run % 5 * 20);
                require(crew.run(&Work::task, &work, work.done.size()), "not interrupted");
                work.once("a task was left out or done twice");
            }
        }
    RenderCrew idle;
    Work work(5);
    require(idle.run(&Work::task, &work, 5), "without threads");
    RenderCrew::execute(nullptr, &Work::task, nullptr, 0);
    work.once("a crew never started does everything on the caller");
    require(idle.start(257) == Status::invalid_argument, "bounded");
}
void helpersHelp() {
    RenderCrew crew;
    for (int round = 0; round < 12; ++round) { // Started, resized and stopped between runs.
        ok(crew.start(static_cast<std::size_t>(round) % 4));
        Work work(9, 50);
        require(crew.run(&Work::task, &work, 9), "resized");
        work.once("whatever the size");
    }
    ok(crew.start(3));
    Work work(64, 20000);
    for (int run = 0; run < 50 && !work.helped; ++run)
        (void)crew.run(&Work::task, &work, 64);
    require(work.helped > 0, "helpers take tasks");
    crew.stop();
    require(!crew.helpers(), "stopped");
}
// The caller never waits for a helper that is not there: here the only helper is held by a
// run of another thread, and this run is over long before.
void independentCallers() {
    RenderCrew crew;
    ok(crew.start(1));
    struct Hold {
        std::atomic<int> inside{0};
        std::atomic<bool> leave{false};
    } hold;
    std::thread other([&] {
        (void)crew.run(
            [](void* p, std::size_t) noexcept {
                auto& h = *static_cast<Hold*>(p);
                h.inside.fetch_add(1);
                while (!h.leave)
                    std::this_thread::yield();
            },
            &hold, 2);
    });
    while (hold.inside < 2)
        std::this_thread::yield();
    Work work(30);
    const bool complete = crew.run(&Work::task, &work, 30);
    const auto helped = work.helped.load();
    hold.leave = true;
    other.join();
    require(complete && !helped, "a second caller works alone");
    work.once("second caller");
    // A task may itself ask for a run.
    struct Nested {
        RenderCrew* crew;
        std::atomic<int> count{0};
    } nested{&crew};
    require(crew.run(
                [](void* p, std::size_t) noexcept {
                    auto& n = *static_cast<Nested*>(p);
                    (void)n.crew->run(
                        [](void* q, std::size_t) noexcept {
                            static_cast<Nested*>(q)->count.fetch_add(1);
                        },
                        p, 7);
                },
                &nested, 6) &&
                nested.count == 42,
            "nested runs");
}
void interruption() {
    for (const std::size_t helpers : {0u, 3u}) {
        RenderCrew crew;
        ok(crew.start(helpers, CrewPriority::background));
        struct Job {
            RenderCrew* crew;
            std::atomic<int> begun{0}, over{0};
        } job{&crew};
        const auto complete = crew.run(
            [](void* p, std::size_t index) noexcept {
                auto& j = *static_cast<Job*>(p);
                j.begun.fetch_add(1);
                if (index == 20)
                    j.crew->interrupt();
                std::this_thread::yield();
                j.over.fetch_add(1);
            },
            &job, 100000);
        require(!complete && crew.interrupted() && job.begun == job.over && job.begun < 100000 &&
                    job.begun > 20,
                "stops early, with nothing left halfway");
        Work none(8), whole(8);
        require(!crew.run(&Work::task, &none, 8) && none.done[0] == 0, "stays interrupted");
        RenderCrew::execute(&crew, &Work::task, &whole, 8);
        whole.once("a graph always gets its whole block");
        crew.resume();
        require(crew.run(&Work::task, &none, 8), "resumed");
        none.once("resumed");
    }
}
// Independent tracks through CyDSP graphs: bit for bit the same with any number of threads,
// even when the caller uses another rounding mode.
struct Track {
    MultiBusGraph<float> graph;
    Biquad<float> filter;
    AudioBuffer<float> input, output;
    Status status = Status::ok;
};
struct Song {
    std::vector<std::unique_ptr<Track>> tracks;
    static constexpr std::size_t frames = 64;
    explicit Song(std::size_t count) {
        for (std::size_t t = 0; t < count; ++t) {
            auto track = std::make_unique<Track>();
            const ProcessSpec spec{48000, frames, 2};
            ok(track->filter.prepare(spec));
            BiquadCoefficients c;
            ok(designBiquad(BiquadType::lowPass, 48000, 200 + 90. * double(t), .7, c));
            ok(track->filter.setCoefficients(c));
            ok(track->input.resize(2, frames));
            ok(track->output.resize(2, frames));
            const DspBus bus{1, 2};
            DspNode<float> node;
            node.id = 1;
            node.context = &track->filter;
            node.inputs = node.outputs = {&bus, 1};
            node.process = [](void* p, std::span<const AudioBlock<const float>> in,
                              std::span<AudioBlock<float>> out) noexcept {
                return static_cast<Biquad<float>*>(p)->process(in[0], out[0]);
            };
            const DspConnection wires[] = {{graphInputNode, 1, 1, 1, .7},
                                           {1, 1, graphOutputNode, 1, .9}};
            ok(track->graph.prepare(spec, {&bus, 1}, {&bus, 1}, {&node, 1}, wires));
            tracks.push_back(std::move(track));
        }
    }
    static void task(void* p, std::size_t index) noexcept {
        auto& t = *static_cast<Song*>(p)->tracks[index];
        const AudioBlock<const float> in[] = {t.input.block()};
        AudioBlock<float> out[] = {t.output.block()};
        t.status = t.graph.process(in, out);
    }
    std::vector<float> render(RenderCrew& crew, unsigned blocks) {
        std::vector<float> mix;
        for (unsigned b = 0; b < blocks; ++b) {
            for (std::size_t t = 0; t < tracks.size(); ++t)
                for (std::size_t ch = 0; ch < 2; ++ch)
                    for (std::size_t i = 0; i < frames; ++i)
                        tracks[t]->input.block().channel(ch)[i] =
                            static_cast<float>((b * frames + i) * (t + 3 + ch) % 97) / 97 - .5f;
            RenderCrew::execute(&crew, &task, this, tracks.size());
            for (std::size_t i = 0; i < frames; ++i) {
                float sum = 0;
                for (const auto& t : tracks)
                    sum += t->output.block().channel(i % 2)[i];
                mix.push_back(sum);
            }
        }
        for (const auto& t : tracks)
            ok(t->status);
        return mix;
    }
};
void sameSamples() {
    std::vector<float> expected[2];
    for (const int rounding : {FE_TONEAREST, FE_UPWARD}) {
        auto& reference = expected[rounding == FE_UPWARD];
        for (std::size_t helpers = 0; helpers <= 8; ++helpers) {
            RenderCrew crew;
            ok(crew.start(helpers));
            Song song(24);
            std::fesetround(rounding);
            auto mix = song.render(crew, 40);
            std::fesetround(FE_TONEAREST);
            if (!helpers)
                reference = std::move(mix);
            else
                require(mix == reference, "same samples with " + std::to_string(helpers));
        }
    }
    require(expected[0] != expected[1], "the rounding mode matters to this comparison");
}
#ifdef CYAUDIO_TEST_GRAPH_EXECUTOR
// One graph shared by the crew: four chains of six filters, with crossings between them, joined at
// the end. Same samples as the graph alone, bit for bit, and nothing forbidden to an audio thread.
struct Shared {
    static constexpr std::size_t chains = 4, depth = 6, frames = 128;
    std::vector<std::unique_ptr<Biquad<double>>> filters;
    MultiBusGraph<double> graph;
    AudioBuffer<double> input, output;
    Status status = Status::ok;
    explicit Shared(RenderCrew* crew) {
        const ProcessSpec spec{48000, frames, 2};
        static constexpr DspBus bus{1, 2};
        std::vector<DspNode<double>> nodes;
        std::vector<DspConnection> wires;
        for (std::uint32_t c = 0; c < chains; ++c)
            for (std::uint32_t d = 0; d < depth; ++d) {
                auto filter = std::make_unique<Biquad<double>>();
                ok(filter->prepare(spec));
                BiquadCoefficients set;
                ok(designBiquad(BiquadType::allPass, 48000, 150. * (1 + c) * (1 + d), .8, set));
                ok(filter->setCoefficients(set));
                DspNode<double> node;
                node.id = 1 + c * depth + d;
                node.context = filter.get();
                node.inputs = node.outputs = {&bus, 1};
                node.process = [](void* p, std::span<const AudioBlock<const double>> in,
                                  std::span<AudioBlock<double>> out) noexcept {
                    return static_cast<Biquad<double>*>(p)->process(in[0], out[0]);
                };
                if (d) {
                    wires.push_back({node.id - 1, 1, node.id, 1, .6});
                    wires.push_back({1 + (c + 1) % chains * depth + d - 1, 1, node.id, 1, .3});
                } else
                    wires.push_back({graphInputNode, 1, node.id, 1, .7});
                if (d + 1 == depth)
                    wires.push_back({node.id, 1, graphOutputNode, 1, .25});
                nodes.push_back(node);
                filters.push_back(std::move(filter));
            }
        GraphOptions options;
        if (crew)
            options.executor = {crew, &RenderCrew::execute, crew->helpers() + 1};
        ok(graph.prepare(spec, {&bus, 1}, {&bus, 1}, nodes, wires, options));
        ok(input.resize(2, frames));
        ok(output.resize(2, frames));
    }
    void block(unsigned b) noexcept {
        for (std::size_t ch = 0; ch < 2; ++ch)
            for (std::size_t i = 0; i < frames; ++i)
                input.block().channel(ch)[i] = double((b * frames + i) * (ch + 5) % 101) / 101 - .5;
        const AudioBlock<const double> in[] = {input.block()};
        AudioBlock<double> out[] = {output.block()};
        status = graph.process(in, out);
    }
};
void sharedGraph() {
    for (std::size_t helpers = 0; helpers <= 8; ++helpers) {
        RenderCrew crew;
        ok(crew.start(helpers));
        Shared alone(nullptr), shared(&crew);
        double energy = 0;
        for (unsigned b = 0; b < 200; ++b) {
            alone.block(b);
            shared.block(b);
            require(alone.status == Status::ok && shared.status == Status::ok, "graph status");
            for (std::size_t ch = 0; ch < 2; ++ch)
                for (std::size_t i = 0; i < Shared::frames; ++i) {
                    const auto expected = alone.output.block().channel(ch)[i];
                    energy += expected * expected;
                    require(shared.output.block().channel(ch)[i] == expected,
                            "same graph with " + std::to_string(helpers) + " helpers");
                }
        }
        require(energy > 1, "the graph sounds");
        runRealtimeAudit(
            [](void* p) noexcept {
                for (unsigned b = 0; b < 50; ++b)
                    static_cast<Shared*>(p)->block(b);
            },
            &shared);
    }
}
#endif
// A live crew and a background one at work together, from two threads.
void twoCrews() {
    RenderCrew live, background;
    ok(live.start(2));
    ok(background.start(2, CrewPriority::background));
    std::atomic<bool> stop{false};
    std::atomic<unsigned> rendered{0};
    std::thread bake([&] {
        for (; !stop; ++rendered) {
            Work work(16, 200);
            (void)background.run(&Work::task, &work, 16);
        }
    });
    for (int block = 0; block < 400 || !rendered; ++block) {
        Work work(12, 50);
        require(live.run(&Work::task, &work, 12), "live");
        work.once("live block during a background render");
    }
    background.interrupt();
    stop = true;
    bake.join();
}
void audit() {
    static RenderCrew crew;
    ok(crew.start(3));
    static Song song(8);
    runRealtimeAudit(
        [](void*) noexcept {
            for (int i = 0; i < 100; ++i)
                RenderCrew::execute(&crew, &Song::task, &song, 8);
        },
        nullptr);
    crew.stop();
}
} // namespace
void renderCrewRegression() {
    everyTaskOnce();
    helpersHelp();
    independentCallers();
    interruption();
    sameSamples();
#ifdef CYAUDIO_TEST_GRAPH_EXECUTOR
    sharedGraph();
#endif
    twoCrews();
    audit();
}
