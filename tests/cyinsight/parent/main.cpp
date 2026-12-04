#include <CyInsightLib/CyInsight.hpp>
#include <cyaudio/synthesis/Synthesizer.h>
int main() {
    cyi::Session session;
    cyi::Config config; config.background_thread = false;
    std::string error;
    if (!session.Start(config, error)) return 1;
    cyaudio::Synthesizer<float> synth;
    cydsp::AudioBuffer<float> output;
    if (synth.prepare({48000, 32, 1}, 4) != cyaudio::Status::ok ||
        output.resize(1, 32) != cyaudio::Status::ok ||
        synth.process(output.block()) != cyaudio::Status::ok) return 2;
    session.Stop();
    const auto snapshot = session.Read();
    if (!snapshot.error.empty() || snapshot.dropped || snapshot.scope_errors) return 3;
    for (const auto& scope : snapshot.latest_scopes)
        if (scope.name == "CyAudioCore.Synthesizer.process" && scope.count == 1) return 0;
    return 4;
}
