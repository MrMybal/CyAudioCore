#pragma once
#include "cyaudio/core/DspTypes.h"
#include "cyaudio/midi/MidiEventCollector.h"
#include <memory>
namespace cyaudio {
struct MidiInputBankOptions {
    std::size_t ports = 8, messagesPerPort = 128, maximumMessageBytes = 4096;
    LateMidiPolicy late = LateMidiPolicy::clampToFirstFrame;
};
struct MidiInputPortBlock {
    const MidiBuffer* midi = nullptr;
    const UmpBuffer* ump = nullptr;
    std::uint32_t generation = 0;
    bool releaseVoices = false;
};
// Each port has exactly one producer; one audio consumer collects all ports.
// Different device producers never share an SPSC queue. prepare/destruction need all idle.
// Per-port views retain source identity, valid until the next collect/prepare.
class MidiInputBank {
  public:
    MidiInputBank();
    ~MidiInputBank();
    MidiInputBank(MidiInputBank&&) noexcept;
    MidiInputBank& operator=(MidiInputBank&&) noexcept;
    Status prepare(const MidiInputBankOptions& = {}) noexcept;
    Status ingest(std::size_t port, std::uint64_t arrivalNanoseconds,
                  std::span<const std::uint8_t> fragments) noexcept;
    Status ingestUmp(std::size_t port, std::uint64_t, const UmpPacket&) noexcept;
    // Decoded OSC or virtual control, see MidiEventCollector::pushControl. A surface may share
    // the port of its notes: both then keep their order.
    Status ingestControl(std::size_t port, std::uint64_t, std::uint32_t control, double value,
                         ControlGesture = ControlGesture::value) noexcept;
    // Producer only. Discards partial SysEx/old events. Audio receives voice-release
    // notification and MIDI1 sustain/all-notes/all-sound-off on all 16 channels.
    // UMP consumers must apply releaseVoices to ALL groups (not just MIDI group 0).
    Status invalidate(std::size_t port) noexcept;
    Status collect(const AudioClockAnchor&, std::uint32_t frames) noexcept;
    // Appends the events of every port to one buffer: by frame, then port number, then arrival
    // order within the port. A lost or saturated connection appears as sourceReleased instead
    // of controllers on 16 channels, so other sources sharing an instrument keep their notes.
    // A full buffer leaves the remaining events queued and returns update_queue_full. Use this
    // form or the previous one, not both; block() only describes the previous one.
    Status collect(const AudioClockAnchor&, std::uint32_t frames, ProcessEventBuffer&) noexcept;
    [[nodiscard]] MidiInputPortBlock block(std::size_t port) const noexcept;
    [[nodiscard]] std::size_t ports() const noexcept;
    [[nodiscard]] std::uint32_t overflows(std::size_t port) const noexcept;
    [[nodiscard]] std::uint32_t lateMessages(std::size_t port) const noexcept;

  private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace cyaudio
