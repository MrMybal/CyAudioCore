#pragma once
#include "cyaudio/core/DspTypes.h"
#include "cyaudio/core/Transport.h"
#include "cyaudio/sources/AudioTransport.h"
#include <span>
#include <vector>
namespace cyaudio {
// Part of a block where the project position moves without a break at one tempo.
struct ProcessSegment {
    std::uint32_t frame = 0, frames = 0; // Offset in the block and length.
    ProcessTransport transport;          // At the first frame of the segment.
    bool jump = false;                   // Loop, seek or start: not the end of the previous one.
};
// Four clocks stay separate:
// - arrival, in steady nanoseconds: only collectors use it, through AudioClockAnchor;
// - renderFrame, the absolute position of the output, which never goes back;
// - frame, the offset in the block, in [0, frames[;
// - the project position in the segments, which goes back at a loop or a seek.
//
// Builds the segments of each block from a tempo map and a loop, for hosts without their own
// transport, tests and offline rendering. A host that has one fills the segments itself. One
// audio owner; prepare allocates, everything else is bounded and does not. Changes made between
// two calls to advance apply to the first frame of the next block.
class ProcessTimeline {
  public:
    Status prepare(const TempoMap&, std::size_t maximumSegments = 64) noexcept; // Copies the map.
    void play(bool playing, bool recording = false) noexcept;
    Status seek(std::uint64_t songFrame) noexcept;
    // The interval is [first, end[. A position already at or past end is not brought back.
    Status setLoop(std::uint64_t first, std::uint64_t end, bool enabled = true) noexcept;
    // block_too_large: more segments than prepared. The first ones are kept, and the position
    // still moves by the whole block, so the next one is right.
    Status advance(std::uint32_t frames) noexcept;
    [[nodiscard]] std::span<const ProcessSegment> segments() const noexcept {
        return {segments_.data(), count_};
    }
    // First absolute frame of the block described by segments().
    [[nodiscard]] std::uint64_t renderFrame() const noexcept {
        return blockFrame_;
    }
    void reset() noexcept; // Position and absolute frame return to zero; keeps map and loop.

  private:
    ProcessTransport at(std::uint64_t songFrame) const noexcept;
    TempoMap map_;
    std::vector<ProcessSegment> segments_;
    std::size_t count_ = 0;
    std::uint64_t song_ = 0, render_ = 0, blockFrame_ = 0, loopFirst_ = 0, loopEnd_ = 0;
    bool playing_ = false, recording_ = false, loop_ = false, jump_ = true;
};
// Transport at one frame of the block: the segment that holds it, moved forward with its tempo
// and tempoIncrement. Fields without a valid flag are left as they are.
[[nodiscard]] ProcessTransport transportAt(std::span<const ProcessSegment>, double sampleRate,
                                           std::uint32_t frame) noexcept;
} // namespace cyaudio
