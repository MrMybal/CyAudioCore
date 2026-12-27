#pragma once
#include "cyaudio/core/DspTypes.h"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cydsp/processors/Resampler.h>
#include <vector>
namespace cyaudio::detail {
struct LaneOptions {
    std::uint32_t writerRate = 48000, readerRate = 48000;
    std::size_t channels = 2;
    std::size_t readerFrames = 512; // Longest read.
    std::size_t rampFrames = 256;   // Reader frames.
    double margin = .003, maximumDelay = .25, loss = .05;
    cydsp::ResampleQuality quality = cydsp::ResampleQuality::balanced;
};
// Sound from one clock to another. The writer and the reader are two audio threads, each with its
// own clock; both date their blocks with the same steady clock. From these dates the reader knows
// where the writer is between two blocks, keeps the distance constant by reading a little faster
// or slower, and so learns the ratio of the two clocks. Every frame is read once, in order. Only
// an empty or an overfull lane breaks the sound: it then fades, and starts again by itself.
class DriftLane {
  public:
    Status prepare(const LaneOptions&) noexcept;
    // Writer. What follows restart does not continue what was written before.
    void restart() noexcept;
    void write(AudioBlock<const float>) noexcept;
    // Once the frames of a callback are written: its date and its length.
    void mark(std::uint64_t time, std::size_t frames) noexcept;
    void forgetBlock() noexcept {
        writeBlock_ = 0;
    }
    // Reader. begin or beginLocked comes before the reads of a callback, with their whole length.
    void begin(std::uint64_t time, std::size_t frames) noexcept;
    // Both sides are driven by the same clock: the ratio is exact and the sound starts at once.
    void beginLocked(std::size_t frames) noexcept;
    void read(AudioBlock<float>) noexcept;
    // The sound came from elsewhere, in part or whole. A read that follows fades from its end.
    void remember(AudioBlock<const float>) noexcept;
    void follow(AudioBlock<const float>) noexcept;
    void stop() noexcept; // After an absence of the reader: starts again, from silence.
    void forgetReadBlock() noexcept {
        readBlock_ = 0;
    }
    // Frames to have in the lane before reading so many, and frames it has.
    [[nodiscard]] std::size_t required(std::size_t frames) const noexcept;
    [[nodiscard]] std::size_t available() const noexcept;
    [[nodiscard]] bool running() const noexcept {
        return running_;
    }
    // Any thread.
    [[nodiscard]] double delay() const noexcept { // Seconds.
        return delay_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] double speed() const noexcept { // Of the writer against the reader, minus one.
        return speed_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint32_t underruns() const noexcept {
        return underruns_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint32_t overruns() const noexcept {
        return overruns_.load(std::memory_order_relaxed);
    }

  private:
    struct Anchor {
        std::uint64_t time = 0, written = 0;
        std::size_t block = 0;
    };
    bool readAnchor(Anchor&) const noexcept;
    void rejoin() noexcept;
    void startReading(double ratio) noexcept;
    void startTail(AudioBlock<float>, std::size_t from) noexcept;
    void addTail(AudioBlock<float>, std::size_t from, std::size_t frames) noexcept;
    void correct(double error, double elapsed, double wanted, std::size_t frames) noexcept;

    LaneOptions options_;
    AudioBuffer<float> ring_, zeros_;
    std::vector<const float*> planes_;
    std::uint64_t mask_ = 0;
    double ratio_ = 1;   // Writer frames for one reader frame, at the nominal rates.
    double deepest_ = 0; // Longest delay, in writer frames.
    // Written by the writer, away from what the reader writes.
    std::array<std::byte, 64> writerSide_{};
    std::atomic<std::uint64_t> written_{0};
    std::atomic<std::uint64_t> hole_{0};   // Where the last break of the sound is.
    std::atomic<std::uint32_t> breaks_{0}; // How many there were.
    std::atomic<std::uint32_t> anchorTurn_{0};
    std::atomic<std::uint64_t> anchorTime_{0}, anchorWritten_{0}, anchorBlock_{0};
    std::atomic<std::uint32_t> overruns_{0};
    std::size_t writeBlock_ = 0;
    bool dropping_ = false;
    // Written by the reader.
    std::array<std::byte, 64> readerSide_{};
    std::atomic<std::uint64_t> read_{0};
    std::atomic<float> delay_{0}, speed_{0};
    std::atomic<std::uint32_t> underruns_{0};
    cydsp::Resampler<float> resampler_;
    std::uint64_t consumed_ = 0, lastTime_ = 0, starvedAt_ = 0;
    std::uint32_t seenBreaks_ = 0;
    std::size_t readBlock_ = 0, preroll_ = 0;
    bool running_ = false, starved_ = false, locked_ = false, adopt_ = false;
    double margin_ = 0;               // Writer frames.
    double target_ = 0;               // Delay to keep, writer frames.
    double error_ = 0, integral_ = 0; // Seconds, seconds for a second.
    double strays_ = 0;               // Sum of the measures left out in a row.
    int strayCount_ = 0;
    std::size_t mute_ = 0;            // Frames left before the filter holds only sound.
    std::size_t fade_ = 0, tail_ = 0; // Frames done, frames left.
    std::vector<float> last_, tailFrom_;
};
} // namespace cyaudio::detail
