#pragma once
#include "cyaudio/core/AudioPort.h"
#include "cyaudio/core/DspTypes.h"
#include "cyaudio/io/AudioFile.h"
#include "cyaudio/sources/AudioSource.h"
#include "cyaudio/sources/SourceStretch.h"
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <vector>
namespace cyaudio {
class StreamService;
struct SourcePitchPoint {
    std::uint64_t outputFrame = 0;
    double pitchSemitones = 0;
};
struct ReadAheadOptions {
    std::uint32_t outputRate = 0;
    std::size_t outputChannels = 0, pageFrames = 1024, pages = 8;
    double durationRatio = 1, pitchSemitones = 0, formant = 1;
    bool cheaperStretch = false;
    CpuBackend backend = CpuBackend::automatic;
    SourceStretchMode mode = SourceStretchMode::automatic;
    SourceSeekPolicy seek = SourceSeekPolicy::primeHistory;
    SourceTailPolicy tails = SourceTailPolicy::trimToTimeline;
    std::vector<SourceTimePoint> timeMap;
    std::size_t controlQuantumFrames = 64;
    double tonalityLimitHz = 3000;
    SourceStretchProvider* provider = nullptr; // Factory borrowed only during prepare.
    // One pitch curve per output channel, added to the pitch of the map; empty for none. Each
    // channel is then stretched alone, so the channels are no longer locked together: a sound
    // common to both sides of a stereo file can move or lose level in mono. tonal and complex
    // modes of the built-in stretch only.
    std::vector<std::vector<SourcePitchPoint>> channelPitch;
    // Borrowed only during prepare. Without one, the source has its own thread, keeps its file
    // open and allocates its pages at once. With one, the service opens the file when the source
    // is about to be read and closes it after rest; pages only exist in between.
    const StreamService* service = nullptr;
    // What the channels of the file and of the output are; channelFormatFor their count when empty.
    // They matter when the counts differ. Between two named formats every speaker keeps being
    // heard: the centre of a 5.1 goes to both sides of a stereo output, its LFE is dropped. When
    // one is discrete, channels keep their number and the extra ones are lost. An outputFormat
    // with a name also sets outputChannels. channel_mismatch: a format with another count.
    std::optional<ChannelFormat> fileFormat, outputFormat;
};
// Link CyAudioCore::Sources. A worker owns decoding/resampling; readAt is single-consumer
// realtime. The consumer methods are readAt, skipUnderrun, setLoop and rest; prefill and preload
// act in its place, from the control thread, while it is idle.
template <Sample T> class ReadAheadSource : public AudioSource<T> {
  public:
    ReadAheadSource();
    ~ReadAheadSource();
    ReadAheadSource(ReadAheadSource&&) noexcept;
    ReadAheadSource& operator=(ReadAheadSource&&) noexcept;
    Status prepare(const std::filesystem::path&, std::uint32_t outputRate = 0,
                   std::size_t pageFrames = 1024, std::size_t pages = 8,
                   CpuBackend = CpuBackend::automatic) noexcept;
    Status prepare(const std::filesystem::path&, const ReadAheadOptions&) noexcept;
    static constexpr std::uint64_t soon = std::numeric_limits<std::uint64_t>::max();
    // frames follows the last time map as soon as it is accepted.
    AudioSourceInfo info() const noexcept override;
    SourceStretchInfo stretchInfo() const noexcept; // Control thread.
    // Control thread, also during playback. Replaces the time map and the pitch curves of a
    // source prepared with a mode that follows one (unsupported_format otherwise); the rules of
    // prepare apply and a refused map changes nothing. The old map plays until the new one is
    // ready, then a short fade joins them, or nothing at all where both play the same. fromFrame
    // delays the change until the playback reaches that frame; soon, or a frame that the loop
    // never plays, applies it as early as possible. Only the last map waits: a change that comes
    // before the previous one has started replaces it. A seek always plays the last map. The new
    // length applies at once, and a loop that ends after it no longer turns.
    Status setTimeMap(std::span<const SourceTimePoint>, std::uint64_t fromFrame = soon,
                      std::span<const std::vector<SourcePitchPoint>> channelPitch = {}) noexcept;
    Status readAt(std::uint64_t, AudioBlock<T>, std::size_t& framesRead) noexcept override;
    void skipUnderrun(std::uint64_t nextFrame) noexcept override;
    // The worker follows the loop. Cached frames that the new loop still plays are kept.
    void setLoop(std::uint64_t first, std::uint64_t end) noexcept override;
    // Control thread only, while readAt is idle. Initiates a seek and waits up to timeoutMs.
    Status prefill(std::uint64_t first, std::size_t minimumFrames = 1024,
                   unsigned timeoutMs = 2000) noexcept;
    // Same, without waiting: opens the file and reads ahead, before the sources that will start
    // later than this one and after those already playing.
    Status preload(std::uint64_t first, double startsInSeconds = 0) noexcept;
    // Control thread, also during playback. Keeps the sound from this frame in memory until the
    // next cue or close, even at rest: a readAt that starts there is served at once, while the
    // file opens. 0 frames selects what the pages hold. A new time map renders it again. A source
    // with a provider waits for rest before it does. uncue gives the memory back.
    Status cue(std::uint64_t first, std::size_t frames = 0) noexcept;
    void uncue() noexcept;
    [[nodiscard]] bool cued() const noexcept; // The last cue is in memory, with the last map.
    // Consumer, once the sound has stopped. Gives the pages back, and lets a service close the
    // file; the next readAt or preload starts again. update_queue_full asks to call it later.
    Status rest() noexcept;
    [[nodiscard]] std::uint32_t underruns() const noexcept;
    void close() noexcept;

  private:
    struct State;
    std::unique_ptr<State> state_;
};
// Without a service, the recorder has its own thread.
template <Sample T> class BackgroundRecorder {
  public:
    BackgroundRecorder();
    ~BackgroundRecorder();
    BackgroundRecorder(BackgroundRecorder&&) noexcept;
    BackgroundRecorder& operator=(BackgroundRecorder&&) noexcept;
    Status prepare(const std::filesystem::path&, AudioFileFormat, const AudioFileInfo&,
                   std::size_t maxBlockFrames = 1024, std::size_t queuedBlocks = 16,
                   CpuBackend = CpuBackend::automatic, const StreamService* = nullptr) noexcept;
    Status
        push(AudioBlock<const T>) noexcept; // Audio producer; whole block is accepted or rejected.
    Status finish() noexcept; // Control thread, after producer is idle; drains and finalises file.
    [[nodiscard]] std::uint32_t droppedBlocks() const noexcept;

  private:
    struct State;
    std::unique_ptr<State> state_;
};
extern template class ReadAheadSource<float>;
extern template class ReadAheadSource<double>;
extern template class BackgroundRecorder<float>;
extern template class BackgroundRecorder<double>;
} // namespace cyaudio
