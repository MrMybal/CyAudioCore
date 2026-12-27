#pragma once
// Private: turns the frames of a file into the frames a source plays. What depends on the time
// map is in a plan, prepared by the control thread; the engine belongs to the worker.
#include "SourcePools.h"
#include "cyaudio/io/AudioFile.h"
#include "cyaudio/sources/ReadAheadSource.h"
#include "cydsp/processors/ChannelMatrix.h"
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <vector>
namespace cyaudio::detail {
// Chosen at preparation, the same for every time map.
struct SourceShape {
    std::filesystem::path path;
    std::uint32_t inputRate = 0, outputRate = 0;
    std::uint64_t fileFrames = 0, resampledFrames = 0;
    std::size_t fileChannels = 0, channels = 0, pageFrames = 0, controlQuantum = 64;
    ChannelFormat fileFormat = ChannelFormat::discrete, format = ChannelFormat::discrete;
    SourceStretchMode mode = SourceStretchMode::none;
    SourceSeekPolicy seek = SourceSeekPolicy::primeHistory;
    SourceTailPolicy tails = SourceTailPolicy::trimToTimeline;
    SourceStretchCapabilities capabilities;
    double formant = 1, tonalityLimit = 0;
    bool cheaper = false, external = false;
    CpuBackend backend = CpuBackend::automatic;
    std::size_t inputLatency = 0, outputLatency = 0; // Of the stretch processor.
    [[nodiscard]] bool repitch() const noexcept {
        return mode == SourceStretchMode::repitch && !external;
    }
    [[nodiscard]] bool stretched() const noexcept {
        return mode != SourceStretchMode::none && !repitch();
    }
};
struct SourcePlan {
    SourceTimeMap map;
    std::vector<SourceTimeMap> pitch; // One per channel or none; only their pitch is used.
    SourceStretchInfo policy;
    std::uint64_t frames = 0;    // Timeline and tail.
    std::size_t inputFrames = 0; // The most one call reads ahead of the stretch or converter.
    double step = 1;             // Largest advance in the file per output frame, for repitch.
    std::uint64_t from = 0;      // First frame it applies to; ReadAheadSource::soon otherwise.
    std::uint32_t serial = 0;
    [[nodiscard]] SourceTimePosition at(std::uint64_t frame) const noexcept {
        SourceTimePosition p;
        (void)map.evaluate(double(frame), p);
        return p;
    }
};
struct FrameRange {
    std::uint64_t first = 0, end = 0;
};
// May throw std::bad_alloc or std::length_error.
Status makeSourcePlan(const SourceShape&, std::span<const SourceTimePoint>,
                      std::span<const std::vector<SourcePitchPoint>>, SourcePlan&);
// The frames that the two plans play differently; empty when there are none.
FrameRange sourcePlanDifference(const SourceShape&, const SourcePlan&, const SourcePlan&) noexcept;
template <Sample T> class SourceEngine {
  public:
    SourceEngine(const SourceShape& shape, SourcePools<T>& pools) : shape_(shape), pools_(pools) {}
    ~SourceEngine() {
        close();
    }
    SourceEngine(const SourceEngine&) = delete;
    SourceEngine& operator=(const SourceEngine&) = delete;
    // Borrowed; it stays with the source when the engine closes.
    void use(SourceStretchProcessor<T>* provider) noexcept {
        provider_ = provider;
    }
    // Control or worker. Opening an open engine only makes its buffers fit the plan.
    Status open(const SourcePlan&) noexcept;
    void close() noexcept;
    [[nodiscard]] bool isOpen() const noexcept {
        return open_;
    }
    [[nodiscard]] std::size_t bytes(const SourcePlan&) const noexcept;
    // The next frames do not continue those just rendered.
    void restart() noexcept {
        next_ = std::numeric_limits<std::uint64_t>::max();
    }
    // At most pageFrames.
    Status render(const SourcePlan&, std::uint64_t first, AudioBlock<T> out) noexcept;
    [[nodiscard]] static ConverterKey repitchKey(const SourceShape& shape,
                                                 const SourcePlan& plan) noexcept {
        return {1, plan.step, shape.pageFrames, shape.fileChannels, 512, shape.backend};
    }

  private:
    using Voice = std::unique_ptr<TimeStretch<T>>;
    [[nodiscard]] std::size_t chunk() const noexcept;
    [[nodiscard]] StretchKey voiceKey(bool perChannel) const noexcept;
    [[nodiscard]] ConverterKey rateKey() const noexcept;
    Status voices(bool perChannel) noexcept;
    void returnVoices() noexcept;
    Status decode(std::uint64_t first, AudioBlock<T> out) noexcept;
    Status mapped(std::uint64_t first, AudioBlock<T> out) noexcept;
    Status repitch(const SourcePlan&, std::uint64_t first, AudioBlock<T> out) noexcept;
    Status prime(const SourcePlan&, std::uint64_t first) noexcept;
    Status pitch(const SourcePlan&, std::uint64_t frame) noexcept;

    const SourceShape& shape_;
    SourcePools<T>& pools_;
    SourceStretchProcessor<T>* provider_ = nullptr;
    AudioFileReader reader_;
    VectorOps ops_;
    ChannelMatrix<T> matrix_;
    AudioBuffer<T> input_, decoded_, stretchInput_, repitchInput_, repitchOutput_;
    std::vector<double> positions_;
    std::vector<Voice> voices_;
    std::unique_ptr<SincInterpolator<T>> converter_; // While a call runs; then in the pool.
    std::uint64_t next_ = std::numeric_limits<std::uint64_t>::max(), cursor_ = 0;
    bool open_ = false, perChannel_ = false;
};
// The latencies of the built-in stretch for this shape; zero in the other modes.
template <Sample T> Status measureStretch(SourceShape&, SourcePools<T>&) noexcept;
extern template class SourceEngine<float>;
extern template class SourceEngine<double>;
extern template Status measureStretch<float>(SourceShape&, SourcePools<float>&) noexcept;
extern template Status measureStretch<double>(SourceShape&, SourcePools<double>&) noexcept;
} // namespace cyaudio::detail
