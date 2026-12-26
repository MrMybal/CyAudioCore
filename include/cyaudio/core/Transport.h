#pragma once
#include <cstdint>
namespace cyaudio {
// Host transport at one instant, shared by plug-ins and in-process modules. Each group of
// fields counts only when its has* flag is set. songFrame, beats and seconds are positions
// in the project: they go back at a loop or a seek, unlike the absolute render frame.
// tempoIncrement is a tempo change in BPM per frame. The historical name is kept so that
// existing sources and archives still match; ProcessTransport is the same type.
struct PluginTransport {
    std::int64_t songFrame = 0;
    double beats = 0, seconds = 0, tempo = 120, tempoIncrement = 0;
    double loopStartBeats = 0, loopEndBeats = 0, loopStartSeconds = 0, loopEndSeconds = 0;
    double barStart = 0;
    std::int32_t barNumber = 0;
    std::uint16_t numerator = 4, denominator = 4;
    bool hasSongFrame = false, hasBeats = false, hasSeconds = false, hasTempo = false,
         hasSignature = false, playing = false, recording = false, looping = false, preRoll = false;
};
using ProcessTransport = PluginTransport;
} // namespace cyaudio
