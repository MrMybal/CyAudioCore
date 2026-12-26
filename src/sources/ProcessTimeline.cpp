#include "cyaudio/sources/ProcessTimeline.h"
#include <algorithm>
#include <limits>
#include <stdexcept>
namespace cyaudio {
namespace {
constexpr std::uint64_t lastFrame = 9007199254740991ull; // Exact in a double, as in TempoMap.
}
Status ProcessTimeline::prepare(const TempoMap& map, std::size_t segments) noexcept {
    if (map.sampleRate() <= 0 || !segments || segments > 65536)
        return Status::invalid_argument;
    try {
        auto copy = map;
        std::vector<ProcessSegment> next(segments);
        map_ = std::move(copy);
        segments_.swap(next);
        loop_ = playing_ = recording_ = false;
        loopFirst_ = loopEnd_ = 0;
        reset();
        return Status::ok;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    } catch (const std::length_error&) {
        return Status::invalid_argument;
    }
}
void ProcessTimeline::reset() noexcept {
    song_ = render_ = blockFrame_ = 0;
    count_ = 0;
    jump_ = true;
}
void ProcessTimeline::play(bool playing, bool recording) noexcept {
    jump_ = jump_ || playing != playing_;
    playing_ = playing;
    recording_ = recording;
}
Status ProcessTimeline::seek(std::uint64_t songFrame) noexcept {
    if (songFrame > lastFrame)
        return Status::invalid_argument;
    jump_ = jump_ || songFrame != song_;
    song_ = songFrame;
    return Status::ok;
}
Status ProcessTimeline::setLoop(std::uint64_t first, std::uint64_t end, bool enabled) noexcept {
    if (enabled && (first >= end || end > lastFrame))
        return Status::invalid_argument;
    loopFirst_ = first;
    loopEnd_ = end;
    loop_ = enabled;
    return Status::ok;
}
ProcessTransport ProcessTimeline::at(std::uint64_t songFrame) const noexcept {
    const auto p = map_.position(songFrame);
    ProcessTransport t;
    t.songFrame = static_cast<std::int64_t>(songFrame);
    t.beats = p.beat;
    t.seconds = static_cast<double>(songFrame) / map_.sampleRate();
    t.tempo = p.bpm;
    t.barStart = p.beat - p.beatInBar;
    t.barNumber = static_cast<std::int32_t>(
        std::min<std::int64_t>(p.bar, std::numeric_limits<std::int32_t>::max()));
    t.numerator = static_cast<std::uint16_t>(p.numerator);
    t.denominator = static_cast<std::uint16_t>(p.denominator);
    t.hasSongFrame = t.hasBeats = t.hasSeconds = t.hasTempo = t.hasSignature = true;
    t.playing = playing_;
    t.recording = recording_;
    t.looping = loop_;
    if (loop_) {
        t.loopStartBeats = map_.position(loopFirst_).beat;
        t.loopEndBeats = map_.position(loopEnd_).beat;
        t.loopStartSeconds = static_cast<double>(loopFirst_) / map_.sampleRate();
        t.loopEndSeconds = static_cast<double>(loopEnd_) / map_.sampleRate();
    }
    return t;
}
Status ProcessTimeline::advance(std::uint32_t frames) noexcept {
    if (segments_.empty())
        return Status::not_prepared;
    count_ = 0;
    blockFrame_ = render_;
    auto result = Status::ok;
    for (std::uint32_t done = 0; done < frames;) {
        auto length = static_cast<std::uint64_t>(frames - done);
        if (playing_) {
            if (song_ >= lastFrame - frames) { // Past any real project: stop instead of wrapping.
                playing_ = false;
                jump_ = true;
                continue;
            }
            length = std::min(length, map_.nextChange(song_) - song_);
            if (loop_ && song_ < loopEnd_)
                length = std::min(length, loopEnd_ - song_);
        }
        if (count_ < segments_.size())
            segments_[count_++] = {done, static_cast<std::uint32_t>(length), at(song_), jump_};
        else
            result = Status::block_too_large;
        jump_ = false;
        done += static_cast<std::uint32_t>(length);
        if (playing_) {
            song_ += length;
            if (loop_ && song_ == loopEnd_) {
                song_ = loopFirst_;
                jump_ = true;
            }
        }
    }
    render_ += frames;
    return result;
}
ProcessTransport transportAt(std::span<const ProcessSegment> segments, double sampleRate,
                             std::uint32_t frame) noexcept {
    if (segments.empty() || !isFinite(sampleRate) || sampleRate <= 0)
        return {};
    auto where =
        std::upper_bound(segments.begin(), segments.end(), frame,
                         [](std::uint32_t f, const ProcessSegment& s) { return f < s.frame; });
    if (where != segments.begin())
        --where;
    auto t = where->transport;
    if (!t.playing || frame <= where->frame)
        return t;
    const auto n = static_cast<double>(frame - where->frame);
    if (t.hasSongFrame)
        t.songFrame += frame - where->frame;
    if (t.hasSeconds)
        t.seconds += n / sampleRate;
    if (t.hasTempo) {
        const auto beats = (t.tempo * n + t.tempoIncrement * n * (n - 1) / 2) / (60 * sampleRate);
        t.tempo += t.tempoIncrement * n;
        if (t.hasBeats) {
            t.beats += beats;
            const auto bar = t.numerator * 4.0 / t.denominator;
            if (t.hasSignature && t.numerator && t.denominator)
                while (t.beats >= t.barStart + bar) {
                    t.barStart += bar;
                    ++t.barNumber;
                }
        }
    }
    return t;
}
} // namespace cyaudio
