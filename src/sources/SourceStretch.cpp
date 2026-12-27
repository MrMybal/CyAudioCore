#include "cyaudio/sources/SourceStretch.h"
#include "cyaudio/core/DspTypes.h"
#include <algorithm>
#include <cmath>
#include <cydsp/core/Version.h>
#if CYDSP_VERSION_MAJOR > 0 || CYDSP_VERSION_MINOR >= 7
#include <cydsp/processors/ClipStretch.h>
#define CYAUDIOCORE_WITH_CLIP_STRETCH 1
#else
#define CYAUDIOCORE_WITH_CLIP_STRETCH 0
#endif
namespace cyaudio {
SourceStretchCapabilities sourceStretchCapabilities(SourceStretchMode mode) noexcept {
    SourceStretchCapabilities c;
    if (mode == SourceStretchMode::none) {
        c.available = true;
        c.minimumDurationRatio = c.maximumDurationRatio = 1;
        c.minimumPitch = c.maximumPitch = 0;
        c.minimumFormant = c.maximumFormant = 1;
    } else if (mode == SourceStretchMode::repitch) {
        c.available = true;
        c.timeCurves = true;
        c.minimumPitch = c.maximumPitch = 0;
        c.minimumFormant = c.maximumFormant = 1;
    } else if (mode == SourceStretchMode::automatic || mode == SourceStretchMode::tonal ||
               mode == SourceStretchMode::complex) {
        c.available = CYAUDIOCORE_WITH_STRETCH != 0;
        c.timeCurves = c.pitchCurves = true;
    } else if (mode == SourceStretchMode::beats || mode == SourceStretchMode::texture) {
        c.available = CYAUDIOCORE_WITH_CLIP_STRETCH != 0;
        c.timeCurves = c.pitchCurves = c.available;
        c.minimumFormant = c.maximumFormant = 1;
    }
    return c;
}
namespace {
#if CYAUDIOCORE_WITH_CLIP_STRETCH
template <Sample T> class ClipProcessor final : public SourceStretchProcessor<T> {
  public:
    ClipProcessor(SourceStretchMode mode, const ClipStretchLimits& limits) : limits_(limits) {
        config_.mode = mode == SourceStretchMode::beats ? cydsp::ClipStretchMode::beats
                                                        : cydsp::ClipStretchMode::texture;
        // The slowest speed only sizes what ClipStretch calls its output latency, which would
        // read far too much at the other speeds: inputNeeded is followed instead.
        config_.minimumSpeed = config_.maximumSpeed = limits.maximumSpeed;
        config_.maximumPitchSemitones = limits.maximumPitch;
    }
    SourceStretchCapabilities capabilities() const noexcept override {
        auto c = sourceStretchCapabilities(SourceStretchMode::beats);
        c.minimumDurationRatio = 1 / limits_.maximumSpeed;
        c.maximumPitch = limits_.maximumPitch;
        c.minimumPitch = -limits_.maximumPitch;
        return c;
    }
    Status prepare(const ProcessSpec& input, std::size_t maximumOutput,
                   CpuBackend backend) noexcept override {
        if (!input.isValid() || !maximumOutput)
            return Status::invalid_spec;
        // What it reads ahead depends on the mode, the rate and the pitch only: a small one
        // tells it, then the real one gets the memory it needs and no more.
        Stretch probe;
        auto status = probe.prepare({input.sampleRate, 1, 1}, 1, config_, backend);
        if (status != Status::ok)
            return status;
        const auto still = probe.inputNeeded({nullptr, &advance<0>}, 0);
        const auto moving = probe.inputNeeded({nullptr, &advance<1>}, 0);
        const auto past = probe.inputLatency(), lookahead = std::size_t(still),
                   latency = std::size_t(moving - still);
        const auto most =
            std::max(double(past + lookahead) + std::ceil(double(latency) * limits_.maximumSpeed),
                     std::ceil(double(maximumOutput) * limits_.maximumSpeed)) +
            2;
        Stretch next;
        status = next.prepare({input.sampleRate,
                               std::size_t(std::min(most, double(input.maxBlockFrames))),
                               input.channels},
                              maximumOutput, config_, backend);
        if (status != Status::ok)
            return status;
        stretch_ = std::move(next);
        past_ = past;
        lookahead_ = lookahead;
        latency_ = latency;
        return Status::ok;
    }
    std::size_t inputLatency() const noexcept override {
        return past_;
    }
    std::size_t outputLatency() const noexcept override {
        return latency_;
    }
    std::size_t inputLookahead() const noexcept override {
        return lookahead_;
    }
    void reset() noexcept override {
        stretch_.reset();
    }
    Status prime(AudioBlock<const T> history,
                 const SourceStretchControl& control) noexcept override {
        const Reading reading{control.mapping, limits_.maximumPitch};
        return control.mapping ? stretch_.prime(history, reading.timeline(), control.outputFirst)
                               : Status::invalid_argument;
    }
    Status process(AudioBlock<const T> input, AudioBlock<T> output,
                   const SourceStretchControl& control) noexcept override {
        const Reading reading{control.mapping, limits_.maximumPitch};
        return control.mapping ? stretch_.process(input, output, reading.timeline())
                               : Status::invalid_argument;
    }

  private:
    using Stretch = cydsp::ClipStretch<T>;
    template <int speed> static cydsp::StretchPoint advance(const void*, double frame) noexcept {
        return {speed * frame, 0};
    }
    struct Reading {
        const SourceTimeMap* map;
        double maximumPitch;
        [[nodiscard]] cydsp::StretchTimeline timeline() const noexcept {
            return {this, [](const void* context, double frame) noexcept {
                        const auto& self = *static_cast<const Reading*>(context);
                        SourceTimePosition p;
                        (void)self.map->evaluate(frame, p);
                        // The end of a curve may be past the limit by a rounding.
                        const auto over = std::abs(p.pitchSemitones) - self.maximumPitch;
                        if (over > 0 && over < 1e-9)
                            p.pitchSemitones = std::copysign(self.maximumPitch, p.pitchSemitones);
                        return cydsp::StretchPoint{p.sourceFrame, p.pitchSemitones};
                    }};
        }
    };
    ClipStretchLimits limits_;
    cydsp::ClipStretchConfig config_;
    Stretch stretch_;
    std::size_t past_ = 0, latency_ = 0, lookahead_ = 0;
};
#endif
template <Sample T>
Status make(SourceStretchMode mode, const ClipStretchLimits& limits,
            std::unique_ptr<SourceStretchProcessor<T>>& result) noexcept {
    if (mode != SourceStretchMode::beats && mode != SourceStretchMode::texture)
        return Status::unsupported_format;
    if (!(limits.maximumSpeed >= 1 && limits.maximumSpeed <= 64) ||
        !(limits.maximumPitch >= 0 && limits.maximumPitch <= 48))
        return Status::invalid_argument;
#if CYAUDIOCORE_WITH_CLIP_STRETCH
    try {
        result = std::make_unique<ClipProcessor<T>>(mode, limits);
        return Status::ok;
    } catch (...) {
        return Status::allocation_failed;
    }
#else
    (void)result;
    return Status::unsupported_backend;
#endif
}
} // namespace
Status makeClipStretch(SourceStretchMode mode, const ClipStretchLimits& limits,
                       std::unique_ptr<SourceStretchProcessor<float>>& result) noexcept {
    return make(mode, limits, result);
}
Status makeClipStretch(SourceStretchMode mode, const ClipStretchLimits& limits,
                       std::unique_ptr<SourceStretchProcessor<double>>& result) noexcept {
    return make(mode, limits, result);
}
} // namespace cyaudio
