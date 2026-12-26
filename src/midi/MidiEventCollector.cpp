#include "detail/Insight.h"
#include "detail/UmpSysExGuard.h"
#include "cyaudio/core/DspTypes.h"
#include "cyaudio/midi/MidiEventCollector.h"
#include "cydsp/core/SpscQueue.h"
#include <algorithm>
#include <atomic>
#include <cmath>
namespace cyaudio {
namespace {
bool validClock(const AudioClockAnchor& clock, std::uint32_t frames) noexcept {
    return isFinite(clock.sampleRate) && clock.sampleRate > 0 && clock.sampleRate <= 1e9 &&
           clock.firstFrame <= std::numeric_limits<std::uint64_t>::max() - frames;
}
// Frame offset from the first frame of the block; the caller handles late events.
long double blockOffset(const AudioClockAnchor& clock, std::uint64_t time) noexcept {
    return std::floor(static_cast<long double>(time - clock.monotonicNanoseconds) *
                      clock.sampleRate / 1000000000.0L);
}
} // namespace
struct MidiEventCollector::State {
    enum class SlotKind : std::uint8_t { midi, ump, control };
    struct Slot {
        std::vector<std::uint8_t> bytes;
        std::size_t size = 0;
        UmpPacket packet;
        std::uint64_t time = 0, sequence = 0;
        double value = 0;
        std::uint32_t epoch = 0, control = 0;
        SlotKind kind = SlotKind::midi;
        ControlGesture gesture = ControlGesture::value;
        ProcessEvent event(std::uint32_t frame, EventSource source) const noexcept {
            return kind == SlotKind::ump ? umpEvent(frame, source, packet)
                   : kind == SlotKind::midi
                       ? midiEvent(frame, source, {bytes.data(), size})
                       : controlEvent(frame, source, control, value, gesture);
        }
    };
    SpscQueue<std::size_t> free, ready;
    std::vector<Slot> slots;
    std::vector<std::size_t> heap;
    std::size_t used = 0;
    std::uint64_t sequence = 0;
    std::atomic<std::uint32_t> overflows{0}, late{0}, oversized{0}, epoch{0};
    LateMidiPolicy policy = LateMidiPolicy::clampToFirstFrame;
    // Consumer side: epoch the heap was last filtered on, whether an arrival of another epoch
    // entered it since, and whether syncEpoch already took the snapshot for the next collect.
    std::uint32_t current = 0;
    bool stale = false, latched = false;
    // Producer side: UMP SysEx cut by a full queue, and the last arrival queued before a
    // release was lost. Consumer side: losses already seen, older arrivals still to deliver.
    detail::UmpSysExGuard guard;
    std::atomic<std::uint32_t> losses{0}, lostAfter{0}; // lostAfter: low bits of a sequence.
    std::uint32_t seenLosses = 0, delivered = 0; // delivered: generation of the typed output.
    std::uint32_t lossSequence = 0;
    std::size_t olderThanLoss = 0;
    bool releaseOwed = false, renewed = false, lateNext = false;
    bool beforeLoss(const Slot& slot) const noexcept {
        return static_cast<std::int32_t>(static_cast<std::uint32_t>(slot.sequence) -
                                         lossSequence) <= 0;
    }
    bool after(std::size_t a, std::size_t b) const noexcept {
        return slots[a].time > slots[b].time ||
               (slots[a].time == slots[b].time && slots[a].sequence > slots[b].sequence);
    }
    void drain() noexcept {
        std::size_t id;
        while (used < heap.size() && ready.pop(id)) {
            stale = stale || slots[id].epoch != current;
            heap[used++] = id;
            std::push_heap(heap.begin(), heap.begin() + std::ptrdiff_t(used),
                           [&](auto a, auto b) { return after(a, b); });
        }
    }
    void consume() noexcept {
        if (releaseOwed && olderThanLoss && beforeLoss(slots[heap[0]]))
            --olderThanLoss;
        std::pop_heap(heap.begin(), heap.begin() + std::ptrdiff_t(used),
                      [&](auto a, auto b) { return after(a, b); });
        (void)free.push(heap[--used]);
    }
    // Arrivals are drained before the epoch is read, so no queued event can be newer than it.
    // The heap is rebuilt only when the epoch moved or an older arrival slipped in afterwards.
    // Losses are read before the drain, which then holds every arrival older than them.
    std::uint32_t sync() noexcept {
        const auto lost = losses.load(std::memory_order_acquire);
        if (lost != seenLosses) {
            seenLosses = lost;
            lossSequence = lostAfter.load(std::memory_order_relaxed);
            releaseOwed = true;
        }
        drain();
        const auto now = epoch.load(std::memory_order_acquire);
        if (now != current || stale) {
            auto kept = std::size_t(0);
            for (std::size_t i = 0; i < used; ++i) {
                const auto id = heap[i];
                if (slots[id].epoch == now)
                    heap[kept++] = id;
                else
                    (void)free.push(id);
            }
            used = kept;
            std::make_heap(heap.begin(), heap.begin() + std::ptrdiff_t(used),
                           [&](auto a, auto b) { return after(a, b); });
            current = now;
            stale = false;
        }
        return now;
    }
    // Producer. A slot to fill then push on ready, or the account of the loss.
    Slot* reserve(std::uint64_t time, SlotKind kind, std::size_t& id) noexcept {
        if (!free.pop(id)) {
            ++overflows;
            return nullptr;
        }
        auto& slot = slots[id];
        slot.epoch = epoch.load(std::memory_order_relaxed);
        slot.time = time;
        slot.sequence = ++sequence;
        slot.kind = kind;
        return &slot;
    }
    void releaseLost() noexcept {
        lostAfter.store(static_cast<std::uint32_t>(sequence), std::memory_order_relaxed);
        losses.fetch_add(1, std::memory_order_release);
    }
};
MidiEventCollector::MidiEventCollector() = default;
MidiEventCollector::~MidiEventCollector() = default;
MidiEventCollector::MidiEventCollector(MidiEventCollector&&) noexcept = default;
MidiEventCollector& MidiEventCollector::operator=(MidiEventCollector&&) noexcept = default;
Status MidiEventCollector::prepare(const MidiCollectorOptions& options) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.MidiEventCollector.prepare");
    if (!options.messages || options.messages > 65536 || !options.maximumMessageBytes ||
        options.maximumMessageBytes > 1048576 ||
        options.messages > 1073741824 / options.maximumMessageBytes ||
        static_cast<unsigned>(options.late) > static_cast<unsigned>(LateMidiPolicy::drop))
        return Status::invalid_spec;
    try {
        auto next = std::make_unique<State>();
        next->slots.resize(options.messages);
        next->heap.resize(options.messages);
        next->policy = options.late;
        auto r = next->free.prepare(options.messages);
        if (r != Status::ok)
            return r;
        r = next->ready.prepare(options.messages);
        if (r != Status::ok)
            return r;
        for (std::size_t i = 0; i < options.messages; ++i) {
            next->slots[i].bytes.resize(options.maximumMessageBytes);
            (void)next->free.push(i);
        }
        state_.swap(next);
        return Status::ok;
    } catch (...) {
        return Status::allocation_failed;
    }
}
Status MidiEventCollector::pushMidi(std::uint64_t time,
                                    std::span<const std::uint8_t> data) noexcept {
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    if (!MidiMessageView(data).valid())
        return Status::invalid_argument;
    if (data.size() > s.slots[0].bytes.size())
        return Status::block_too_large;
    std::size_t id;
    auto* slot = s.reserve(time, State::SlotKind::midi, id);
    if (!slot) {
        if (isRelease(midiEvent(0, {}, data)))
            s.releaseLost();
        return Status::update_queue_full;
    }
    slot->size = data.size();
    std::copy(data.begin(), data.end(), slot->bytes.begin());
    (void)s.ready.push(id);
    return Status::ok;
}
Status MidiEventCollector::pushUmp(std::uint64_t time, const UmpPacket& received) noexcept {
    if (!state_)
        return Status::not_prepared;
    // Device data: reserved fields are ignored (cleared), everything else must be valid.
    auto packet = received;
    if (!umpAcceptReceived(packet))
        return Status::invalid_argument;
    auto& s = *state_;
    if (!s.guard.accept(packet)) {
        ++s.overflows;
        return Status::update_queue_full;
    }
    std::size_t id;
    auto* slot = s.reserve(time, State::SlotKind::ump, id);
    if (!slot) {
        s.guard.lost(packet);
        if (isRelease(umpEvent(0, {}, packet)))
            s.releaseLost();
        return Status::update_queue_full;
    }
    slot->packet = packet;
    (void)s.ready.push(id);
    return Status::ok;
}
Status MidiEventCollector::pushControl(std::uint64_t time, std::uint32_t control, double value,
                                       ControlGesture gesture) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (!controlEvent(0, {}, control, value, gesture).valid())
        return Status::invalid_argument;
    auto& s = *state_;
    std::size_t id;
    auto* slot = s.reserve(time, State::SlotKind::control, id);
    if (!slot) {
        if (gesture == ControlGesture::release)
            s.releaseLost();
        return Status::update_queue_full;
    }
    slot->control = control;
    slot->value = value;
    slot->gesture = gesture;
    (void)s.ready.push(id);
    return Status::ok;
}
Status MidiEventCollector::collect(const AudioClockAnchor& clock, std::uint32_t frames,
                                   MidiBuffer& midi, UmpBuffer& ump) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.MidiEventCollector.collect");
    if (!state_)
        return Status::not_prepared;
    if (!validClock(clock, frames))
        return Status::invalid_argument;
    if (!frames)
        return Status::ok;
    auto& s = *state_;
    if (!s.latched)
        (void)s.sync();
    s.latched = false;
    auto result = Status::ok;
    for (std::size_t emitted = 0; s.used && emitted < s.slots.size(); ++emitted) {
        const auto& slot = s.slots[s.heap[0]];
        const bool late = slot.time < clock.monotonicNanoseconds;
        const auto offset = late ? 0.0L : blockOffset(clock, slot.time);
        if (offset >= frames)
            break;
        if (slot.kind == State::SlotKind::control) {
            s.consume();
            result = Status::unsupported_format;
            continue;
        }
        if (late && s.policy == LateMidiPolicy::drop) {
            ++s.late;
            s.consume();
            continue;
        }
        const auto frame = static_cast<std::uint32_t>(offset);
        const auto r = slot.kind == State::SlotKind::ump
                           ? ump.add(frame, slot.packet)
                           : midi.add(frame, {slot.bytes.data(), slot.size});
        if (r == Status::block_too_large) {
            // Larger than the caller's whole MidiBuffer: retaining it would stall every later
            // event behind it. Drop, count and report once the rest of the block is collected.
            s.oversized.fetch_add(1, std::memory_order_relaxed);
            s.consume();
            result = r;
            continue;
        }
        if (r != Status::ok)
            return r;
        if (late)
            ++s.late;
        s.consume();
    }
    return result;
}
void MidiEventCollector::beginEvents() noexcept {
    auto& s = *state_;
    if (!s.latched)
        (void)s.sync();
    s.latched = false;
    if (s.delivered != s.current + 1) {
        s.renewed = s.delivered != 0; // The first connection has nothing to release.
        if (!s.renewed)
            s.delivered = s.current + 1;
    }
    if (s.releaseOwed) {
        s.olderThanLoss = 0;
        for (std::size_t i = 0; i < s.used; ++i)
            s.olderThanLoss += s.beforeLoss(s.slots[s.heap[i]]);
    }
}
bool MidiEventCollector::nextEvent(const AudioClockAnchor& clock, std::uint32_t frames,
                                   std::uint32_t& frame) noexcept {
    auto& s = *state_;
    if (s.renewed) {
        frame = 0;
        return true;
    }
    while (s.used) {
        const auto& slot = s.slots[s.heap[0]];
        const bool late = slot.time < clock.monotonicNanoseconds;
        const auto offset = late ? 0.0L : blockOffset(clock, slot.time);
        if (offset >= frames)
            break;
        if (late && s.policy == LateMidiPolicy::drop && !isRelease(slot.event(0, {}))) {
            ++s.late;
            s.consume();
            continue;
        }
        frame = static_cast<std::uint32_t>(offset);
        s.lateNext = late;
        return true;
    }
    frame = frames - 1; // Only a release without a later event to precede.
    return s.releaseOwed && !s.olderThanLoss;
}
Status MidiEventCollector::takeEvent(std::uint32_t frame, std::uint16_t port,
                                     ProcessEventBuffer& out) noexcept {
    auto& s = *state_;
    const EventSource source{port, s.current + 1};
    if (s.renewed || (s.releaseOwed && !s.olderThanLoss)) {
        ProcessEvent e;
        e.frame = frame;
        e.source = source;
        e.kind = ProcessEventKind::sourceReleased;
        const auto r = out.add(e);
        if (r == Status::ok) {
            if (s.renewed)
                s.delivered = s.current + 1;
            else
                s.releaseOwed = false;
            s.renewed = false;
        }
        return r;
    }
    const auto& slot = s.slots[s.heap[0]];
    const auto r = out.add(slot.event(frame, source));
    if (r == Status::block_too_large) {
        s.oversized.fetch_add(1, std::memory_order_relaxed);
        s.consume();
    } else if (r == Status::ok) {
        if (s.lateNext)
            ++s.late;
        s.consume();
    }
    return r;
}
Status MidiEventCollector::collect(const AudioClockAnchor& clock, std::uint32_t frames,
                                   std::uint16_t port, ProcessEventBuffer& out) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.MidiEventCollector.collect");
    if (!state_)
        return Status::not_prepared;
    if (!validClock(clock, frames))
        return Status::invalid_argument;
    if (!frames)
        return Status::ok;
    beginEvents();
    auto result = Status::ok;
    std::uint32_t frame = 0;
    while (nextEvent(clock, frames, frame)) {
        const auto r = takeEvent(frame, port, out);
        if (r != Status::ok)
            result = r;
        if (r == Status::update_queue_full || r == Status::not_prepared)
            break; // The rest stays queued for the next block.
    }
    return result;
}
std::uint32_t MidiEventCollector::syncEpoch() noexcept {
    if (!state_)
        return 0;
    state_->latched = true;
    return state_->sync();
}
void MidiEventCollector::invalidate() noexcept {
    if (state_)
        state_->epoch.fetch_add(1, std::memory_order_release);
}
void MidiEventCollector::reset() noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.MidiEventCollector.reset");
    if (!state_)
        return;
    auto& s = *state_;
    s.drain();
    while (s.used)
        s.consume();
    s.sequence = 0;
    s.stale = s.latched = false;
    s.guard.reset();
    s.seenLosses = s.losses.load();
    // Whatever the typed output already delivered may still be held downstream.
    s.releaseOwed = s.delivered != 0;
    s.lossSequence = 0;
    s.renewed = false;
    s.overflows.store(0);
    s.late.store(0);
    s.oversized.store(0);
}
std::uint32_t MidiEventCollector::overflows() const noexcept {
    return state_ ? state_->overflows.load(std::memory_order_relaxed) : 0;
}
std::uint32_t MidiEventCollector::lateMessages() const noexcept {
    return state_ ? state_->late.load(std::memory_order_relaxed) : 0;
}
std::uint32_t MidiEventCollector::oversizedMessages() const noexcept {
    return state_ ? state_->oversized.load(std::memory_order_relaxed) : 0;
}
} // namespace cyaudio
