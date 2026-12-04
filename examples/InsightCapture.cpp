// Explicit device-free host example. The application owns the only session.
#include <CyInsightLib/CyInsight.hpp>
#include <cyaudio/synthesis/Synthesizer.h>
#include <cydsp/processors/Gain.h>
#include <array>
#include <iostream>

int main(int argc, char** argv) {
    cyi::Session session;
    cyi::Config config;
    config.file = argc > 1 ? argv[1] : "cyaudio.cytrace";
    config.background_thread = false;
    config.events_per_thread = 4096;
    std::string error;
    const bool tracing = session.Start(config, error);
    if (!tracing) std::cerr << "Trace unavailable: " << error << '\n';

    // Prepare everything on control before the audio callback.
    cyaudio::Synthesizer<float> synth;
    cydsp::Gain<float> gain;
    cydsp::AudioBuffer<float> output;
    cyaudio::MidiBuffer midi;
    const cydsp::ProcessSpec spec{48000, 256, 2};
    auto status = synth.prepare(spec, 8);
    if (status == cydsp::Status::ok) status = gain.prepare(spec);
    if (status == cydsp::Status::ok) status = gain.setGain(.5f);
    if (status == cydsp::Status::ok) status = output.resize(2, 256);
    if (status == cydsp::Status::ok) status = midi.prepare(8, 64);
    const std::array<std::uint8_t, 3> note{0x90, 60, 100};
    if (status == cydsp::Status::ok) status = midi.add(0, note);

    CYI_THREAD_NAME("Audio example");
    for (std::uint64_t block = 0; block < 128 && status == cydsp::Status::ok; ++block) {
        // This scope represents one prepared callback. It performs no collection or I/O.
        CYI_FRAME_BEGIN(block);
        {
            CYI_SCOPE("Application.audioBlock");
            status = synth.process(output.block(), block == 0 ? &midi : nullptr);
            if (status == cydsp::Status::ok) status = gain.process(output.block(), output.block());
        }
        CYI_FRAME_END();
        // In a real application, Pump/Read run on control, outside the audio callback.
        if (tracing) session.Pump();
    }
    // Join any application producers and destroy/join library workers before Stop.
    session.Stop();
    if (tracing) {
        const auto snapshot = session.Read();
        std::cout << "Trace: " << config.file << "; events=" << snapshot.events
                  << "; dropped=" << snapshot.dropped << "; oversized=" << snapshot.oversized
                  << "; live_dropped=" << snapshot.live_dropped
                  << "; scope_errors=" << snapshot.scope_errors << '\n';
        if (!snapshot.error.empty()) std::cerr << snapshot.error << '\n';
    }
    return status == cydsp::Status::ok ? 0 : 1;
}
