#pragma once
#include "cyaudio/core/DspTypes.h"
#include "cyaudio/midi/ProcessEvent.h"
#include "cyaudio/midi/Ump.h"
#include <memory>
namespace cyaudio {
struct AudioClockAnchor {
    std::uint64_t monotonicNanoseconds = 0, firstFrame = 0;
    double sampleRate = 48000;
};
enum class LateMidiPolicy { clampToFirstFrame, drop };
struct MidiCollectorOptions {
    std::size_t messages = 1024, maximumMessageBytes = 4096;
    LateMidiPolicy late = LateMidiPolicy::clampToFirstFrame;
};
// One device/control producer, one audio consumer. Arrival timestamps and anchors
// share steady_clock nanoseconds. No OS clock is queried by collection itself.
class MidiEventCollector {
  public:
    MidiEventCollector();
    ~MidiEventCollector();
    MidiEventCollector(MidiEventCollector&&) noexcept;
    MidiEventCollector& operator=(MidiEventCollector&&) noexcept;
    Status prepare(const MidiCollectorOptions& = {}) noexcept;
    Status pushMidi(std::uint64_t nanoseconds, std::span<const std::uint8_t>) noexcept;
    // Once a packet of a UMP SysEx is lost, the rest of that message is refused as well.
    Status pushUmp(std::uint64_t nanoseconds, const UmpPacket&) noexcept;
    // Value already decoded by the host, OSC for example. The control number is resolved
    // beforehand and an OSC date is converted to this clock. Only the typed collect delivers
    // it: the MidiBuffer/UmpBuffer form drops it and returns unsupported_format.
    Status pushControl(std::uint64_t nanoseconds, std::uint32_t control, double value,
                       ControlGesture = ControlGesture::value) noexcept;
    // Appends to prepared output buffers. Future events remain queued; stable
    // arrival ordering resolves equal timestamps. Output saturation retains the event
    // (update_queue_full). An event larger than the whole MidiBuffer can never be delivered:
    // it is dropped and counted, and block_too_large is returned after the rest was collected.
    Status collect(const AudioClockAnchor&, std::uint32_t frames, MidiBuffer&, UmpBuffer&) noexcept;
    // Appends typed events, in arrival order whatever their protocol. They carry the port given
    // here and the generation of the connection (epoch + 1). Same clock, future events and
    // saturation as above, and no release is ever lost:
    // - a new epoch first emits sourceReleased at frame 0;
    // - a release that found the queue full emits sourceReleased once the older events are out,
    //   and so does the first collect after reset;
    // - LateMidiPolicy::drop still delivers late releases, at the first frame.
    // Use one form of collect or the other on a given collector.
    Status collect(const AudioClockAnchor&, std::uint32_t frames, std::uint16_t port,
                   ProcessEventBuffer&) noexcept;
    // Consumer. Takes the arrival/invalidation snapshot the next collect will use and returns
    // its epoch, so an epoch change can be handled before the first event of the new epoch.
    std::uint32_t syncEpoch() noexcept;
    void invalidate() noexcept; // Producer invalidates old connection events.
    void reset() noexcept;      // Both owners idle; retains storage.
    [[nodiscard]] std::uint32_t overflows() const noexcept;
    [[nodiscard]] std::uint32_t lateMessages() const noexcept;
    [[nodiscard]] std::uint32_t oversizedMessages() const noexcept;

  private:
    // MidiInputBank merges several collectors event by event.
    friend class MidiInputBank;
    void beginEvents() noexcept;
    bool nextEvent(const AudioClockAnchor&, std::uint32_t frames, std::uint32_t& frame) noexcept;
    Status takeEvent(std::uint32_t frame, std::uint16_t port, ProcessEventBuffer&) noexcept;
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace cyaudio
