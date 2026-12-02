// No CyInsight headers or explicit runtime link: archives export their dependency.
#include <cyaudio/synthesis/Synthesizer.h>
int main() {
    cyaudio::Synthesizer<float> synth;
    cydsp::AudioBuffer<float> output;
    if (synth.prepare({48000, 32, 1}, 4) != cyaudio::Status::ok ||
        output.resize(1, 32) != cyaudio::Status::ok) return 1;
    return synth.process(output.block()) == cyaudio::Status::ok ? 0 : 1;
}
