#include <cyaudio/CyAudioCore.h>
#include <cydsp/processors/Gain.h>
#include "detail/AudioCallbackAdapter.h"
#if CYAUDIOCORE_INSIGHT_TRACE
#include <CyInsightLib/Trace.hpp>
#else
#include "detail/Insight.h"
#define CYI_SCOPE(...) ((void)0)
#define CYI_FRAME_BEGIN(...) ((void)0)
#define CYI_FRAME_END() ((void)0)
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cfenv>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>

void assertNoRealtimeAllocations(void (*)(void*) noexcept, void*);
namespace {
using namespace cyaudio;
constexpr std::size_t frames = 128, iterations = 32;
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void ok(Status status) { require(status == Status::ok, "audio operation failed"); }

template <class T> struct Chain {
    AudioBuffer<T> data, output;
    MemoryAudioSource<T> source;
    AudioTransport<T> transport;
    Synthesizer<T> synth;
    MidiEventCollector collector;
    MidiBuffer midi;
    UmpBuffer ump;
    cydsp::Gain<T> gain;
    Status status = Status::ok;
    std::uint64_t block = 0;
    Chain() {
        const ProcessSpec spec{48000, frames, 2};
        ok(data.resize(2, frames * 4)); ok(output.resize(2, frames));
        for (std::size_t ch = 0; ch < 2; ++ch)
            for (std::size_t i = 0; i < frames * 4; ++i)
                data.block().channel(ch)[i] = T(int((i + ch * 7) % 31) - 15) / T{64};
        ok(source.prepare(data.block(), 48000));
        ok(transport.prepare(spec, source));
        ok(transport.enqueue({TransportAction::setLoop, 0, frames * 4, true}));
        ok(transport.enqueue({TransportAction::play}));
        ok(synth.prepare(spec, 8)); ok(gain.prepare(spec)); ok(gain.setGain(T{0.5}));
        ok(midi.prepare(16, 128)); ok(ump.prepare(16)); ok(collector.prepare({16, 128}));
        const std::array<std::uint8_t, 3> note{0x90, 60, 100};
        ok(collector.pushMidi(0, note));
    }
    static void callback(void* ptr) noexcept {
        auto& self = *static_cast<Chain*>(ptr);
        CYI_FRAME_BEGIN(self.block);
        {
            CYI_SCOPE("Application.audioBlock");
            self.midi.reset(); self.ump.reset();
            self.status = self.collector.collect({self.block * frames * 1000000000ull / 48000,
                                                  self.block * frames, 48000}, frames, self.midi, self.ump);
            if (self.status == Status::ok) self.status = self.transport.process(self.output.block());
            if (self.status == Status::ok) self.status = self.synth.process(self.output.block(), &self.midi, &self.ump, true);
            if (self.status == Status::ok) self.status = self.gain.process(self.output.block(), self.output.block());
        }
        CYI_FRAME_END();
        ++self.block;
    }
    static void reset(void* ptr) noexcept {
        auto& self = *static_cast<Chain*>(ptr);
        self.transport.reset(); self.synth.reset(); self.collector.reset(); self.gain.reset();
    }
    void verify() const {
        ok(status);
        for (std::size_t ch = 0; ch < 2; ++ch)
            for (auto sample : output.block().channel(ch)) require(std::isfinite(sample), "non-finite sample");
    }
};

template <class T, class Collect> void render(Chain<T>& chain, Collect collect, std::ofstream* audio = nullptr) {
    for (std::size_t i = 0; i < iterations; ++i) {
        const auto rounding = std::fegetround();
        assertNoRealtimeAllocations(Chain<T>::callback, &chain);
        require(std::fegetround() == rounding, "tracing changed floating-point rounding");
        chain.verify();
        if (audio) for (std::size_t ch = 0; ch < 2; ++ch) {
            const auto samples = chain.output.block().channel(ch);
            audio->write(reinterpret_cast<const char*>(samples.data()), samples.size_bytes());
        }
        collect(); // Control operation, outside the audited callback.
    }
    assertNoRealtimeAllocations(Chain<T>::reset, &chain);
}

struct Backend final : PluginBackend {
    PluginDescription ports;
    Backend() { ports.inputs.push_back({1, 2}); ports.outputs.push_back({2, 2}); ports.float64 = true; }
    const PluginDescription& description() const noexcept override { return ports; }
    Status activate(const PluginPrepareOptions&) noexcept override { return Status::ok; }
    Status deactivate() noexcept override { return Status::ok; }
    Status start() noexcept override { return Status::ok; }
    void stop() noexcept override {}
    Status reset() noexcept override { return Status::ok; }
    template <class T> Status run(const PluginProcess<T>& p) noexcept {
        for (std::size_t ch = 0; ch < 2; ++ch)
            std::copy_n(p.inputs[0].channel(ch).begin(), p.frames, p.outputs[0].channel(ch).begin());
        return Status::ok;
    }
    Status process(const PluginProcess<float>& p) noexcept override { return run(p); }
    Status process(const PluginProcess<double>& p) noexcept override { return run(p); }
};

// Every module participates in the same process, without opening a device or a foreign plugin.
void modules() {
    AudioBuffer<float> data, out;
    ok(data.resize(2, frames)); ok(out.resize(2, frames));
    for (std::size_t ch = 0; ch < 2; ++ch)
        std::fill(data.block().channel(ch).begin(), data.block().channel(ch).end(), .25f);
    AudioFileInfo info; info.sampleRate = 48000; info.channels = 2; info.encoding = AudioEncoding::float32;
    AudioFileWriter writer;
    ok(writer.open("input.wav", AudioFileFormat::wav, info, {}, frames));
    ok(writer.write(AudioBlock<const float>(data.block()))); ok(writer.close());
    ReadAheadSource<float> source;
    ok(source.prepare("input.wav", 48000, frames, 4)); ok(source.prefill(0, frames));
    struct Read { ReadAheadSource<float>* source; AudioBlock<float> out; Status status{}; std::size_t count = 0; } read{&source, out.block()};
    assertNoRealtimeAllocations([](void* ptr) noexcept {
        auto& r = *static_cast<Read*>(ptr); r.status = r.source->readAt(0, r.out, r.count);
    }, &read);
    ok(read.status); require(read.count == frames, "read-ahead short read"); source.close();
    BackgroundRecorder<float> recorder;
    ok(recorder.prepare("record.wav", AudioFileFormat::wav, info, frames, 4));
    struct Record { BackgroundRecorder<float>* recorder; AudioBlock<const float> in; Status status{}; } record{&recorder, data.block()};
    assertNoRealtimeAllocations([](void* ptr) noexcept {
        auto& r = *static_cast<Record*>(ptr); r.status = r.recorder->push(r.in);
    }, &record);
    ok(record.status); ok(recorder.finish());
    AudioFileReader reader; ok(reader.open("record.wav"));
    std::size_t count = 0; ok(reader.read(0, out.block(), count));
    require(count == frames, "recording truncated"); reader.close();
    for (std::size_t ch = 0; ch < 2; ++ch)
        for (auto sample : out.block().channel(ch)) require(sample == .25f, "source/recording changed audio");

    PluginInstance plugin; ok(PluginInstance::adopt(std::make_unique<Backend>(), plugin));
    PluginPrepareOptions options; options.maximumFrames = frames;
    ok(plugin.activate(options)); ok(plugin.start());
    const std::array<AudioBlock<const float>, 1> inputs{data.block()};
    const std::array<AudioBlock<float>, 1> outputs{out.block()};
    struct PluginCall { PluginInstance* plugin; PluginProcess<float> block; Status status{}; } call{&plugin, {inputs, outputs, frames}};
    assertNoRealtimeAllocations([](void* ptr) noexcept {
        auto& c = *static_cast<PluginCall*>(ptr); c.status = c.plugin->process(c.block);
    }, &call);
    ok(call.status); ok(plugin.stop()); ok(plugin.deactivate()); ok(plugin.close());

    detail::AudioCallbackAdapter adapter;
    AudioDeviceConfig config; config.inputChannels = 0; config.outputChannels = 2; config.maxCallbackFrames = frames;
    ok(adapter.prepare(config, [](void*, auto, auto, std::uint64_t) noexcept { return Status::io_error; }, nullptr, nullptr, 0, 2));
    std::array<float, frames * 2> native{};
    struct AdapterCall { detail::AudioCallbackAdapter* adapter; float* output; } device{&adapter, native.data()};
    assertNoRealtimeAllocations([](void* ptr) noexcept {
        auto& c = *static_cast<AdapterCall*>(ptr); c.adapter->render(nullptr, c.output, frames, false, 0, {}, true);
    }, &device);
    const auto diagnostics = adapter.diagnostics(true);
    require(diagnostics.callbacks == 1 && diagnostics.callbackErrors == 1 && diagnostics.deviceXruns == 1, "adapter error path changed");
    for (auto sample : native) require(sample == 0, "adapter error did not silence output");
}

#if CYAUDIOCORE_INSIGHT_TRACE
cyi::Config settings() {
    cyi::Config config; config.max_threads = 16; config.events_per_thread = 8192;
    config.history_frames = iterations * 2; config.background_thread = false;
    return config;
}
void start(cyi::Session& session, const cyi::Config& config) {
    std::string error; require(session.Start(config, error), error.c_str());
}
std::uint64_t scopeCount(const cyi::Snapshot& snapshot, const char* name) {
    std::uint64_t count = 0;
    for (const auto& scope : snapshot.latest_scopes) if (scope.name == name) count += scope.count;
    return count;
}
void complete(const cyi::Snapshot& snapshot) {
    require(snapshot.error.empty() && snapshot.events > 0 && snapshot.dropped == 0 && snapshot.oversized == 0 &&
                snapshot.live_dropped == 0 && snapshot.history_misses == 0 && snapshot.scope_errors == 0,
            "normal capture lost events or reported scope errors");
    for (const auto* name : {"Application.audioBlock", "CyAudioCore.AudioTransport.process", "CyAudioCore.Synthesizer.process",
                             "CyAudioCore.MidiEventCollector.collect", "CyDSP.Gain.process"})
        require(scopeCount(snapshot, name) == iterations * 2, "host/Core/CyDSP not in one session");
    for (const auto* name : {"CyAudioCore.AudioFileReader.read", "CyAudioCore.AudioFileWriter.write",
                             "CyAudioCore.ReadAheadSource.readAt", "CyAudioCore.BackgroundRecorder.push",
                             "CyAudioCore.PluginInstance.process", "CyAudioCore.AudioCallbackAdapter.render"})
        require(scopeCount(snapshot, name) > 0, "missing module instrumentation");
    require(snapshot.frames.size() == iterations * 2, "missing frames");
    for (const auto& frame : snapshot.frames) require(frame.complete, "incomplete audio frame");
    for (const auto* name : {"CyAudioCore.audio.callbacks", "CyAudioCore.audio.errors", "CyAudioCore.audio.xruns"}) {
        bool found = false;
        for (const auto& value : snapshot.values) if (value.name == name) found = value.value.AsSigned() == 1;
        require(found, "missing or incorrect callback counter");
    }
}
struct Capture : cyi::TraceVisitor {
    std::map<std::uint64_t, std::string> sites;
    std::vector<cyi::TraceEvent> scopes;
    std::vector<cyi::TraceEvent> runs;
    void Site(const cyi::SiteInfo& site) override { sites[site.id] = site.name; }
    void Event(const cyi::TraceEvent& event) override {
        if (event.kind == cyi::Kind::Scope) scopes.push_back(event);
        if (event.kind == cyi::Kind::TrackRun) runs.push_back(event);
    }
};
void verifyFile() {
    Capture capture; cyi::TraceSummary summary; std::string error;
    require(cyi::ReadTrace("integration.cytrace", capture, summary, error, false), "cannot read trace");
    require(summary.complete && summary.dropped == 0 && summary.warning.empty() &&
                summary.version_minor == 1 && summary.scope_errors == 0, "incomplete or invalid format 1.1 trace");
    std::map<std::pair<std::uint32_t, std::uint64_t>, const cyi::TraceEvent*> roots;
    for (const auto& scope : capture.scopes)
        if (capture.sites.at(scope.site) == "Application.audioBlock") roots[{scope.thread, scope.scope}] = &scope;
    require(roots.size() == iterations * 2, "missing host roots");
    std::size_t children = 0;
    for (const auto& scope : capture.scopes) {
        const auto parent = roots.find({scope.thread, scope.parent});
        if (parent == roots.end()) continue;
        require(scope.frame == parent->second->frame && scope.depth == parent->second->depth + 1 &&
                    scope.timestamp_ns >= parent->second->timestamp_ns && scope.end_ns <= parent->second->end_ns,
                "library scope escaped host frame");
        ++children;
    }
    require(children == iterations * 2 * 4, "incorrect host/Core/CyDSP hierarchy");
}
void migratingTrack(cyi::Session& session) {
    // Registry preparation may allocate/lock and is deliberately outside audio.
    const auto* site = cyi::MakeSite("Application.task", "validation", 1, "audio-task");
    auto* track = cyi::TrackCreate("Migrating audio task");
    require(site && track, "track preparation failed");
    auto config = settings(); config.file = "tracks.cytrace";
    start(session, config);
    Chain<float> chain;
    struct Job {
        cyi::Track* track;
        const cyi::Site* site;
        Chain<float>* chain;
        cyi::ScopeToken token{};
        bool valid = true;
    } job{track, site, &chain};
    auto worker = [&](bool first) {
        try {
            struct Call { Job* job; bool first; } call{&job, first};
            assertNoRealtimeAllocations([](void* ptr) noexcept {
                auto& call = *static_cast<Call*>(ptr);
                auto& j = *call.job;
                if (!cyi::TrackEnter(j.track)) { j.valid = false; return; }
                if (call.first) j.token = cyi::ScopeBegin(j.site);
                Chain<float>::callback(j.chain);
                if (!call.first) cyi::ScopeEnd(j.token);
                cyi::TrackLeave(j.track);
            }, &call);
        } catch (...) { job.valid = false; }
    };
    // One audio task suspends on the first thread and resumes on another.
    std::jthread first([&] { worker(true); }); first.join(); session.Pump();
    std::jthread second([&] { if (job.valid) worker(false); }); second.join();
    session.Stop();
    const auto snapshot = session.Read();
    cyi::TrackDestroy(track); // Producers are joined; destruction stays on control.
    require(job.valid && chain.status == Status::ok && snapshot.error.empty() && snapshot.dropped == 0 &&
                snapshot.scope_errors == 0 && snapshot.tracks.size() == 1 && snapshot.tracks[0].runs == 2,
            "migrating audio task failed");
    require(scopeCount(snapshot, "Application.task") == 1 &&
                scopeCount(snapshot, "CyAudioCore.Synthesizer.process") == 2 &&
                scopeCount(snapshot, "CyDSP.Gain.process") == 2, "track lost host/Core/CyDSP scopes");
    for (const auto& scope : snapshot.latest_scopes)
        if (scope.name == "Application.task")
            require(scope.track != 0 && scope.category == "audio-task" && scope.suspended_total_ns <= scope.total_ns,
                    "logical scope metadata or suspension is invalid");
    Capture capture; cyi::TraceSummary summary; std::string error;
    require(cyi::ReadTrace("tracks.cytrace", capture, summary, error, false) && summary.complete &&
                summary.version_minor == 1 && summary.extended_events > 0 && summary.scope_errors == 0 &&
                summary.dropped == 0 && summary.warning.empty(), "track trace is incomplete");
    require(capture.runs.size() == 2 && capture.runs[0].track != 0 &&
                capture.runs[0].track == capture.runs[1].track && capture.runs[0].thread != capture.runs[1].thread,
            "trace did not retain the logical track across threads");
    for (const auto& scope : capture.scopes)
        if (capture.sites.at(scope.site) == "Application.audioBlock" ||
            capture.sites.at(scope.site) == "CyAudioCore.Synthesizer.process" ||
            capture.sites.at(scope.site) == "CyDSP.Gain.process")
            require(scope.track == capture.runs[0].track, "library scope escaped the application's track");
}
void stress(cyi::Session& session) {
    auto config = settings(); config.background_thread = true;
    start(session, config);
    Chain<float> a; Chain<double> b; std::atomic<unsigned> finished{0}; std::atomic<bool> valid{true};
    auto work = [&](auto& chain) {
        try { render(chain, [] {}); } catch (...) { valid.store(false); }
        finished.fetch_add(1);
    };
    // The first producer event on each thread is inside the new/delete audit.
    std::jthread first([&] { work(a); }); std::jthread second([&] { work(b); });
    while (finished.load() != 2) { require(session.Read().error.empty(), "concurrent snapshot failed"); std::this_thread::yield(); }
    first.join(); second.join(); session.Stop();
    require(valid.load() && session.Read().dropped == 0 && scopeCount(session.Read(), "Application.audioBlock") == iterations * 2,
            "concurrent or first-use producer failed");
    config = settings(); config.events_per_thread = 2; start(session, config);
    render(a, [] {}); session.Stop(); require(session.Read().dropped > 0, "ring losses not reported");
    config = settings(); config.max_threads = 1; start(session, config);
    CYI_THREAD_NAME("Control");
    std::jthread exhausted([&] { work(a); }); exhausted.join(); session.Stop();
    require(valid.load() && session.Read().dropped > 0, "thread capacity losses not reported");
    config = settings(); config.file = "missing-directory/capture.cytrace";
    std::string error; require(!session.Start(config, error) && !error.empty(), "invalid trace path accepted");
    render(a, [] {}); // Failure to trace must not prevent processing.
    start(session, settings()); cyi::Session competing;
    require(!competing.Start(settings(), error), "two sessions acquired one runtime");
    assertNoRealtimeAllocations(Chain<float>::callback, &a); session.Stop();
    require(scopeCount(session.Read(), "Application.audioBlock") == 1, "session restart lost producer");
}
#endif
}

int main() {
    try {
        std::ofstream audio("samples.bin", std::ios::binary); require(audio.good(), "cannot write audio artifact");
#if CYAUDIOCORE_INSIGHT_TRACE
        cyi::Session session; auto config = settings(); config.file = "integration.cytrace"; start(session, config);
        auto collect = [&] { session.Pump(); };
#else
        int effects = 0;
        CYAUDIO_INSIGHT_SCOPE(++effects);
        CYAUDIO_INSIGHT_COUNTER_ADD(undefinedMetric, ++effects);
        require(effects == 0, "OFF evaluated macro arguments");
        auto collect = [] {};
#endif
        Chain<float> single; Chain<double> dual; dual.block = iterations;
        render(single, collect, &audio); render(dual, collect, &audio); modules(); collect();
        audio.close(); require(audio.good(), "audio artifact incomplete");
#if CYAUDIOCORE_INSIGHT_TRACE
        session.Stop(); complete(session.Read()); verifyFile(); stress(session); migratingTrack(session);
#endif
        std::cout << "PASS CyAudioCore/CyDSP insight, ON=" << CYAUDIOCORE_INSIGHT_TRACE << "; audio, allocation audit, modules\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL CyAudioCore insight: " << error.what() << '\n'; return 1;
    }
}
