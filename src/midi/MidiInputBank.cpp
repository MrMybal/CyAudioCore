#include "cyaudio/core/DspTypes.h"
#include "cyaudio/midi/MidiInputBank.h"
#include <array>
namespace cyaudio {
struct MidiInputBank::State {
    struct Port {
        MidiEventCollector collector;
        MidiStreamParser parser;
        MidiBuffer midi;
        UmpBuffer ump;
        std::uint32_t seen = 1; // Audio side: collector epoch + 1 of the last block.
        std::uint64_t arrival = 0;
        Status error = Status::ok;
        bool release = false;
        static void message(void* context, std::span<const std::uint8_t> data, double) noexcept {
            auto& p = *static_cast<Port*>(context);
            const auto r = p.collector.pushMidi(p.arrival, data);
            if (r != Status::ok)
                p.error = r;
        }
        void releaseMidi() noexcept {
            midi.reset();
            ump.reset();
            release = true;
            for (unsigned channel = 1; channel <= 16; ++channel)
                for (unsigned cc : {64u, 123u, 120u})
                    (void)midi.add(0, midiController(channel, cc, 0).bytes());
        }
    };
    std::vector<std::unique_ptr<Port>> ports;
};
MidiInputBank::MidiInputBank() = default;
MidiInputBank::~MidiInputBank() = default;
MidiInputBank::MidiInputBank(MidiInputBank&&) noexcept = default;
MidiInputBank& MidiInputBank::operator=(MidiInputBank&&) noexcept = default;
Status MidiInputBank::prepare(const MidiInputBankOptions& o) noexcept {
    if (!o.ports || o.ports > 64 || !o.messagesPerPort || o.messagesPerPort > 65536 ||
        !o.maximumMessageBytes || o.maximumMessageBytes > 1048576 ||
        o.messagesPerPort > 268435456 / o.maximumMessageBytes / o.ports ||
        static_cast<unsigned>(o.late) > static_cast<unsigned>(LateMidiPolicy::drop))
        return Status::invalid_spec;
    try {
        auto next = std::make_unique<State>();
        for (std::size_t i = 0; i < o.ports; ++i) {
            auto p = std::make_unique<State::Port>();
            auto r = p->collector.prepare({o.messagesPerPort, o.maximumMessageBytes, o.late});
            if (r != Status::ok)
                return r;
            r = p->parser.prepare(o.maximumMessageBytes);
            if (r != Status::ok)
                return r;
            r = p->midi.prepare(o.messagesPerPort + 48,
                                o.messagesPerPort * o.maximumMessageBytes + 144);
            if (r != Status::ok)
                return r;
            r = p->ump.prepare(o.messagesPerPort);
            if (r != Status::ok)
                return r;
            next->ports.push_back(std::move(p));
        }
        state_.swap(next);
        return Status::ok;
    } catch (...) {
        return Status::allocation_failed;
    }
}
Status MidiInputBank::ingest(std::size_t id, std::uint64_t time,
                             std::span<const std::uint8_t> fragments) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (id >= ports())
        return Status::invalid_argument;
    auto& p = *state_->ports[id];
    p.arrival = time;
    p.error = Status::ok;
    const auto r = p.parser.feed(fragments, 0, &State::Port::message, &p);
    return r == Status::ok ? p.error : r;
}
Status MidiInputBank::ingestUmp(std::size_t id, std::uint64_t time,
                                const UmpPacket& packet) noexcept {
    if (!state_)
        return Status::not_prepared;
    return id < ports() ? state_->ports[id]->collector.pushUmp(time, packet)
                        : Status::invalid_argument;
}
Status MidiInputBank::ingestControl(std::size_t id, std::uint64_t time, std::uint32_t control,
                                    double value, ControlGesture gesture) noexcept {
    if (!state_)
        return Status::not_prepared;
    return id < ports() ? state_->ports[id]->collector.pushControl(time, control, value, gesture)
                        : Status::invalid_argument;
}
Status MidiInputBank::invalidate(std::size_t id) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (id >= ports())
        return Status::invalid_argument;
    auto& p = *state_->ports[id];
    p.parser.reset();
    p.collector.invalidate();
    return Status::ok;
}
Status MidiInputBank::collect(const AudioClockAnchor& anchor, std::uint32_t frames) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (!isFinite(anchor.sampleRate) || anchor.sampleRate <= 0 || anchor.sampleRate > 1e9 ||
        anchor.firstFrame > std::numeric_limits<std::uint64_t>::max() - frames)
        return Status::invalid_argument;
    if (!frames)
        return Status::ok;
    Status result = Status::ok;
    for (auto& value : state_->ports) {
        auto& p = *value;
        p.midi.reset();
        p.ump.reset();
        p.release = false;
        // One collector snapshot decides both the release and the events of this block: an
        // invalidation racing with the block can neither let old events follow the release
        // nor wipe events that already belong to the new connection.
        const auto generation = p.collector.syncEpoch() + 1;
        if (generation != p.seen) {
            p.releaseMidi();
            p.seen = generation;
        }
        const auto r = p.collector.collect(anchor, frames, p.midi, p.ump);
        if (r != Status::ok)
            result = r;
    }
    return result;
}
Status MidiInputBank::collect(const AudioClockAnchor& anchor, std::uint32_t frames,
                              ProcessEventBuffer& out) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (!isFinite(anchor.sampleRate) || anchor.sampleRate <= 0 || anchor.sampleRate > 1e9 ||
        anchor.firstFrame > std::numeric_limits<std::uint64_t>::max() - frames)
        return Status::invalid_argument;
    if (!frames)
        return Status::ok;
    // Each port already delivers in frame order: always take the earliest, lowest port first.
    std::array<std::uint32_t, 64> next{};
    std::array<bool, 64> ready{};
    const auto count = ports();
    for (std::size_t i = 0; i < count; ++i) {
        auto& collector = state_->ports[i]->collector;
        collector.beginEvents();
        ready[i] = collector.nextEvent(anchor, frames, next[i]);
    }
    auto result = Status::ok;
    for (;;) {
        auto chosen = count;
        for (std::size_t i = 0; i < count; ++i)
            if (ready[i] && (chosen == count || next[i] < next[chosen]))
                chosen = i;
        if (chosen == count)
            return result;
        auto& collector = state_->ports[chosen]->collector;
        const auto r = collector.takeEvent(next[chosen], static_cast<std::uint16_t>(chosen), out);
        if (r != Status::ok)
            result = r;
        if (r == Status::update_queue_full || r == Status::not_prepared)
            return result;
        ready[chosen] = collector.nextEvent(anchor, frames, next[chosen]);
    }
}
MidiInputPortBlock MidiInputBank::block(std::size_t id) const noexcept {
    if (!state_ || id >= ports())
        return {};
    const auto& p = *state_->ports[id];
    return {&p.midi, &p.ump, p.seen, p.release};
}
std::size_t MidiInputBank::ports() const noexcept {
    return state_ ? state_->ports.size() : 0;
}
std::uint32_t MidiInputBank::overflows(std::size_t id) const noexcept {
    return state_ && id < ports() ? state_->ports[id]->collector.overflows() : 0;
}
std::uint32_t MidiInputBank::lateMessages(std::size_t id) const noexcept {
    return state_ && id < ports() ? state_->ports[id]->collector.lateMessages() : 0;
}
} // namespace cyaudio
