#include "io/DriftLane.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <new>
#include <stdexcept>
namespace cyaudio::detail {
namespace {
// The loop: critically damped, 0.05 Hz. Slow enough to leave no audible trace of the irregular
// dates, fast enough for the clocks of real devices, which move over minutes.
constexpr double loopFrequency = 2 * 3.14159265358979323846 * .05;
constexpr double proportional = 2 * loopFrequency, integral = loopFrequency * loopFrequency;
constexpr double smoothing = .3;   // Seconds, of the measured distance.
constexpr double stray = .002;     // Seconds. A callback this late says nothing about the clock,
constexpr int strayLimit = 8;      // unless so many in a row agree: then the distance has moved.
constexpr double slope = .001;     // How fast the wanted distance is reached: 1.7 cents.
constexpr double fastest = .005;   // Largest correction, 8.6 cents.
constexpr double envelope = .01;   // Prepared in the resampler.
constexpr std::size_t reserve = 4; // Frames kept by a locked lane, against the rounding.

double seconds(std::uint64_t from, std::uint64_t to) noexcept {
    return to >= from ? double(to - from) * 1e-9 : -double(from - to) * 1e-9;
}
} // namespace

Status DriftLane::prepare(const LaneOptions& options) noexcept {
    options_ = options;
    ratio_ = double(options.writerRate) / options.readerRate;
    deepest_ = options.maximumDelay * options.writerRate;
    margin_ = options.margin * options.writerRate;
    const auto longest = std::size_t(std::ceil(double(options.readerFrames) * ratio_ * 1.01)) + 8;
    const auto frames = std::bit_ceil(std::max(std::size_t(deepest_ * 2), longest * 4));
    mask_ = frames - 1;
    cydsp::ResampleSpec spec;
    spec.inputRate = options.writerRate;
    spec.outputRate = options.readerRate;
    spec.channels = options.channels;
    spec.maxInputFrames = frames;
    spec.maxOutputFrames = options.readerFrames;
    spec.minimumRatio = ratio_ * (1 - envelope);
    spec.maximumRatio = ratio_ * (1 + envelope);
    auto status = resampler_.prepare(cydsp::resampleSpecForQuality(spec, options.quality));
    if (status == Status::ok)
        status = ring_.resize(options.channels, frames);
    if (status == Status::ok)
        status = zeros_.resize(options.channels, longest + reserve);
    if (status != Status::ok)
        return status;
    try {
        planes_.assign(options.channels, nullptr);
        last_.assign(options.channels, 0.f);
        tailFrom_.assign(options.channels, 0.f);
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    } catch (const std::length_error&) {
        return Status::invalid_spec;
    }
    return Status::ok;
}

void DriftLane::restart() noexcept {
    hole_.store(written_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    breaks_.fetch_add(1, std::memory_order_release);
    writeBlock_ = 0;
}

void DriftLane::write(AudioBlock<const float> in) noexcept {
    const auto at = written_.load(std::memory_order_relaxed);
    const auto frames = in.frames();
    if (mask_ + 1 - (at - read_.load(std::memory_order_acquire)) < frames) {
        // Nobody reads any more: the lane keeps what it has, and the reader starts again after it.
        if (!dropping_)
            overruns_.fetch_add(1, std::memory_order_relaxed);
        dropping_ = true;
        return;
    }
    if (dropping_) {
        dropping_ = false;
        restart();
    }
    const auto first = std::size_t(at & mask_);
    const auto head = std::min(frames, std::size_t(mask_) + 1 - first);
    for (std::size_t ch = 0; ch < in.channels(); ++ch) {
        const auto from = in.channel(ch);
        const auto to = ring_.block().channel(ch);
        std::copy_n(from.data(), head, to.data() + first);
        std::copy_n(from.data() + head, frames - head, to.data());
    }
    written_.store(at + frames, std::memory_order_release);
}

void DriftLane::mark(std::uint64_t time, std::size_t frames) noexcept {
    writeBlock_ = std::max(writeBlock_, frames);
    const auto turn = anchorTurn_.load(std::memory_order_relaxed);
    anchorTurn_.store(turn + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    anchorTime_.store(time, std::memory_order_relaxed);
    anchorWritten_.store(written_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    anchorBlock_.store(writeBlock_, std::memory_order_relaxed);
    anchorTurn_.store(turn + 2, std::memory_order_release);
}

bool DriftLane::readAnchor(Anchor& anchor) const noexcept {
    for (int attempt = 0; attempt < 3; ++attempt) {
        const auto turn = anchorTurn_.load(std::memory_order_acquire);
        anchor.time = anchorTime_.load(std::memory_order_relaxed);
        anchor.written = anchorWritten_.load(std::memory_order_relaxed);
        anchor.block = std::size_t(anchorBlock_.load(std::memory_order_relaxed));
        std::atomic_thread_fence(std::memory_order_acquire);
        if (turn && !(turn & 1) && turn == anchorTurn_.load(std::memory_order_relaxed))
            return true;
    }
    return false;
}

std::size_t DriftLane::required(std::size_t frames) const noexcept {
    return std::size_t(std::ceil(double(frames) * ratio_ * (1 + fastest))) + 2;
}

std::size_t DriftLane::available() const noexcept {
    return std::size_t(written_.load(std::memory_order_acquire) - consumed_);
}

// The writer broke the sound: what is before the break is dropped.
void DriftLane::rejoin() noexcept {
    const auto breaks = breaks_.load(std::memory_order_acquire);
    if (breaks == seenBreaks_)
        return;
    seenBreaks_ = breaks;
    consumed_ = std::max(consumed_, hole_.load(std::memory_order_relaxed));
    read_.store(consumed_, std::memory_order_release);
    if (running_) {
        running_ = false;
        std::copy(last_.begin(), last_.end(), tailFrom_.begin());
        tail_ = options_.rampFrames;
    }
}

// The filter starts empty: until it is full, its sound begins abruptly and is not heard.
void DriftLane::startReading(double ratio) noexcept {
    (void)resampler_.setRatio(ratio);
    resampler_.reset();
    mute_ = std::size_t(std::ceil((2 * resampler_.latencyInputFrames() + 1) / ratio)) + 1;
    fade_ = 0;
    running_ = true;
}

void DriftLane::begin(std::uint64_t time, std::size_t frames) noexcept {
    readBlock_ = std::max(readBlock_, frames);
    const auto elapsed = lastTime_ ? std::clamp(seconds(lastTime_, time), 0., .25) : 0.;
    lastTime_ = time;
    rejoin();
    if (locked_) { // The two clocks part here: the distance they had is kept.
        locked_ = false;
        adopt_ = true;
    }
    Anchor anchor;
    if (!readAnchor(anchor))
        return;
    const auto rate = double(options_.writerRate);
    const auto age = seconds(anchor.time, time);
    if (age > 4 * double(anchor.block) / rate + options_.loss)
        return; // The writer is gone, its last date says nothing any more.
    // Where the writer would be if it wrote frame by frame. It has really written up to one block
    // less, and the reader takes a whole block at once: hence the two blocks of the delay.
    const auto delay = double(std::int64_t(anchor.written - consumed_)) + age * rate;
    const auto wanted =
        std::min(double(anchor.block) + double(readBlock_) * ratio_ + margin_, deepest_);
    if (running_ && delay > deepest_ * 1.5) {
        // Much too far behind, after a pause of the reader for example.
        running_ = false;
        std::copy(last_.begin(), last_.end(), tailFrom_.begin());
        tail_ = options_.rampFrames;
        underruns_.fetch_add(1, std::memory_order_relaxed);
    }
    if (!running_) {
        if (starved_ && delay >= wanted) {
            // Too late rather than lost: a longer reserve from now on.
            if (seconds(starvedAt_, time) < options_.loss + 2 * wanted / rate)
                margin_ = std::min(margin_ + std::max(double(anchor.block) / 2, rate * .001),
                                   deepest_ / 2);
            starved_ = false;
            return;
        }
        if (delay < wanted)
            return;
        const auto skipped = std::size_t(delay - wanted);
        if (available() < skipped + required(frames))
            return;
        consumed_ += skipped;
        read_.store(consumed_, std::memory_order_release);
        target_ = wanted;
        error_ = strays_ = 0;
        strayCount_ = 0;
        adopt_ = false;
        preroll_ = 0;
        startReading(ratio_ * (1 + integral_));
        delay_.store(float(wanted / rate + resampler_.latencyInputFrames() / rate),
                     std::memory_order_relaxed);
        return;
    }
    if (adopt_) {
        adopt_ = false;
        target_ = delay;
        error_ = strays_ = 0;
        strayCount_ = 0;
    }
    correct((delay - target_) / rate, elapsed, wanted, frames);
    delay_.store(float((delay + resampler_.latencyInputFrames()) / rate),
                 std::memory_order_relaxed);
}

void DriftLane::correct(double error, double elapsed, double wanted, std::size_t frames) noexcept {
    const auto rate = double(options_.writerRate);
    const auto surprise = error - error_;
    if (std::abs(surprise) > stray) {
        if ((strays_ < 0) != (surprise < 0))
            strays_ = 0, strayCount_ = 0;
        strays_ += surprise;
        if (++strayCount_ >= strayLimit) {
            target_ += strays_ / strayCount_ * rate;
            strays_ = 0;
            strayCount_ = 0;
        }
    } else {
        strays_ = 0;
        strayCount_ = 0;
        error_ += surprise * elapsed / (elapsed + smoothing);
    }
    const auto reach = slope * elapsed * rate;
    const auto step = std::clamp(wanted - target_, -reach, reach);
    target_ += step;
    integral_ = std::clamp(integral_ + integral * error_ * elapsed, -fastest, fastest);
    const auto towards = reach > 0 ? step / (elapsed * rate) : 0.;
    const auto correction =
        std::clamp(proportional * error_ + integral_ - towards, -fastest, fastest);
    (void)resampler_.setRatio(ratio_ * (1 + correction), frames);
    speed_.store(float(integral_), std::memory_order_relaxed);
}

void DriftLane::beginLocked(std::size_t frames) noexcept {
    readBlock_ = std::max(readBlock_, frames);
    lastTime_ = 0;
    starved_ = false;
    rejoin();
    if (!running_) {
        const auto held = available(), needed = required(frames) + reserve;
        preroll_ = needed > held ? needed - held : 0;
        if (held > needed) {
            consumed_ += held - needed;
            read_.store(consumed_, std::memory_order_release);
        }
        startReading(ratio_);
    } else if (!locked_)
        (void)resampler_.setRatio(ratio_, options_.readerRate / 10);
    locked_ = true;
    speed_.store(0, std::memory_order_relaxed);
    delay_.store(
        float((double(available()) + resampler_.latencyInputFrames()) / options_.writerRate),
        std::memory_order_relaxed);
}

void DriftLane::addTail(AudioBlock<float> out, std::size_t from, std::size_t frames) noexcept {
    const auto count = std::min(tail_, frames);
    const auto step = 1.f / float(options_.rampFrames);
    for (std::size_t ch = 0; ch < out.channels(); ++ch) {
        const auto to = out.channel(ch);
        for (std::size_t i = 0; i < count; ++i)
            to[from + i] += tailFrom_[ch] * float(tail_ - 1 - i) * step;
    }
    tail_ -= count;
}

void DriftLane::startTail(AudioBlock<float> out, std::size_t from) noexcept {
    for (std::size_t ch = 0; ch < out.channels(); ++ch)
        tailFrom_[ch] = from ? out.channel(ch)[from - 1] : last_[ch];
    tail_ = options_.rampFrames;
}

void DriftLane::read(AudioBlock<float> out) noexcept {
    const auto frames = out.frames();
    if (!frames)
        return;
    std::size_t done = 0;
    if (running_) {
        const auto end = written_.load(std::memory_order_acquire);
        while (done < frames) {
            const auto first = std::size_t(consumed_ & mask_);
            const auto count =
                preroll_ ? std::min(preroll_, zeros_.block().frames())
                         : std::min(std::size_t(end - consumed_), std::size_t(mask_) + 1 - first);
            for (std::size_t ch = 0; ch < planes_.size(); ++ch)
                planes_[ch] = preroll_ ? zeros_.block().channel(ch).data()
                                       : ring_.block().channel(ch).data() + first;
            const auto result =
                resampler_.process(AudioBlock<const float>(planes_.data(), planes_.size(), count),
                                   out.subBlock(done, frames - done));
            if (result.status != Status::ok || (!result.inputConsumed && !result.outputProduced))
                break;
            done += result.outputProduced;
            if (preroll_)
                preroll_ -= result.inputConsumed;
            else
                consumed_ += result.inputConsumed;
        }
        read_.store(consumed_, std::memory_order_release);
        const auto muted = std::min(mute_, done);
        mute_ -= muted;
        if (muted)
            for (std::size_t ch = 0; ch < out.channels(); ++ch)
                std::fill_n(out.channel(ch).begin(), muted, 0.f);
        if (fade_ < options_.rampFrames && done > muted) {
            const auto count = std::min(done - muted, options_.rampFrames - fade_);
            const auto step = 1.f / float(options_.rampFrames);
            for (std::size_t ch = 0; ch < out.channels(); ++ch) {
                const auto to = out.channel(ch);
                for (std::size_t i = 0; i < count; ++i)
                    to[muted + i] *= float(fade_ + i + 1) * step;
            }
            fade_ += count;
        }
    }
    for (std::size_t ch = 0; ch < out.channels(); ++ch)
        std::fill(out.channel(ch).begin() + std::ptrdiff_t(done), out.channel(ch).end(), 0.f);
    if (running_ && done < frames) {
        addTail(out, 0, done);
        startTail(out, done);
        addTail(out, done, frames - done);
        running_ = false;
        starved_ = true;
        starvedAt_ = lastTime_;
        underruns_.fetch_add(1, std::memory_order_relaxed);
    } else
        addTail(out, 0, frames);
    for (std::size_t ch = 0; ch < out.channels(); ++ch)
        last_[ch] = out.channel(ch)[frames - 1];
}

void DriftLane::remember(AudioBlock<const float> heard) noexcept {
    if (heard.frames())
        for (std::size_t ch = 0; ch < heard.channels(); ++ch)
            last_[ch] = heard.channel(ch)[heard.frames() - 1];
}

void DriftLane::follow(AudioBlock<const float> direct) noexcept {
    remember(direct);
    std::copy(last_.begin(), last_.end(), tailFrom_.begin());
    tail_ = options_.rampFrames;
    running_ = starved_ = locked_ = false;
    delay_.store(0, std::memory_order_relaxed);
    speed_.store(0, std::memory_order_relaxed);
}

void DriftLane::stop() noexcept {
    std::fill(last_.begin(), last_.end(), 0.f);
    tail_ = 0;
    running_ = starved_ = locked_ = false;
}
} // namespace cyaudio::detail
