#include "cyaudio/modules/EventChain.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <stdexcept>
namespace cyaudio {
struct EventChain::State {
    static constexpr std::size_t maximumPaths = 32;
    struct Claim {
        std::uint16_t port = 0;
        std::uint8_t path = 0;
        bool control = false;
        std::uint32_t id = 0, generation = 0;
        NoteAddress note;
    };
    std::vector<EventPath> paths;
    std::vector<Claim> claims; // Oldest first.
    std::array<std::uint8_t, maximumPaths> order{};
    std::size_t ordered = 0, held = 0;
    std::atomic<std::uint32_t> unclaimed{0};

    // The press this event belongs to, or held when there is none.
    std::size_t find(const ProcessEvent& e, const NoteAddress& note) const noexcept {
        std::size_t i = 0;
        for (; i < held; ++i) {
            const auto& c = claims[i];
            if (c.port != e.source.port || c.generation != e.source.generation ||
                c.control != (e.kind == ProcessEventKind::control))
                continue;
            if (c.control ? c.id == e.id
                : c.note.noteId >= 0 && note.noteId >= 0
                    ? c.note.noteId == note.noteId
                    : c.note.group == note.group &&
                          (!note.channel || c.note.channel == note.channel) &&
                          (note.key < 0 || c.note.key == note.key))
                break;
        }
        return i;
    }
    void forget(std::size_t index) noexcept {
        std::copy(claims.begin() + std::ptrdiff_t(index + 1), claims.begin() + std::ptrdiff_t(held),
                  claims.begin() + std::ptrdiff_t(index));
        --held;
    }
    template <class Match> void forgetIf(Match match) noexcept {
        const auto end =
            std::remove_if(claims.begin(), claims.begin() + std::ptrdiff_t(held), match);
        held = static_cast<std::size_t>(end - claims.begin());
    }
};
EventChain::EventChain() = default;
EventChain::~EventChain() = default;
EventChain::EventChain(EventChain&&) noexcept = default;
EventChain& EventChain::operator=(EventChain&&) noexcept = default;
Status EventChain::prepare(std::span<const EventPath> paths, std::size_t heldPresses) noexcept {
    if (paths.empty() || paths.size() > State::maximumPaths || !heldPresses ||
        heldPresses > 65536 ||
        std::any_of(paths.begin(), paths.end(), [](const EventPath& p) { return !p.event; }))
        return Status::invalid_argument;
    try {
        auto next = std::make_unique<State>();
        next->paths.assign(paths.begin(), paths.end());
        next->claims.resize(heldPresses);
        for (; next->ordered < paths.size(); ++next->ordered)
            next->order[next->ordered] = static_cast<std::uint8_t>(next->ordered);
        state_.swap(next);
        return Status::ok;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    } catch (const std::length_error&) {
        return Status::invalid_argument;
    }
}
Status EventChain::setOrder(std::span<const std::uint8_t> order) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (order.size() > state_->paths.size())
        return Status::invalid_argument;
    for (std::size_t i = 0; i < order.size(); ++i)
        if (order[i] >= state_->paths.size() ||
            std::find(order.begin(), order.begin() + std::ptrdiff_t(i), order[i]) !=
                order.begin() + std::ptrdiff_t(i))
            return Status::invalid_argument;
    std::copy(order.begin(), order.end(), state_->order.begin());
    state_->ordered = order.size();
    return Status::ok;
}
Status EventChain::process(std::span<const ProcessEvent> events, EventContext& context) noexcept {
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    std::uint32_t last = 0;
    for (const auto& e : events) {
        if (e.frame >= context.frames || e.frame < last)
            return Status::invalid_argument;
        last = e.frame;
    }
    auto result = Status::ok;
    for (const auto& path : s.paths)
        if (path.begin)
            path.begin(path.context, context);
    for (const auto& e : events) {
        const bool admitted = !context.router || context.router->admit(e);
        if (e.kind == ProcessEventKind::sourceReleased) {
            s.forgetIf([&](const State::Claim& c) { return c.port == e.source.port; });
            for (const auto& path : s.paths)
                (void)path.event(path.context, e, context);
            continue;
        }
        if (!admitted)
            continue;
        const auto gesture = noteGesture(e);
        const bool control = e.kind == ProcessEventKind::control;
        const bool press =
            control ? e.gesture == ControlGesture::press : gesture.action == NoteAction::press;
        const bool release =
            control ? e.gesture == ControlGesture::release
                    : gesture.action == NoteAction::release || gesture.action == NoteAction::choke;
        NoteAddress note;
        if (!press && (release || (!control && noteAddress(e, note)))) {
            if (!control)
                (void)noteAddress(e, note);
            const auto index = s.find(e, note);
            if (index < s.held) {
                const auto path = s.claims[index].path;
                if (release)
                    s.forget(index);
                (void)s.paths[path].event(s.paths[path].context, e, context);
                continue;
            }
        }
        if (press) // A host may change the generation without a sourceReleased event.
            s.forgetIf([&](const State::Claim& c) {
                return c.port == e.source.port && c.generation != e.source.generation;
            });
        if (press && s.held == s.claims.size()) {
            result = Status::update_queue_full;
            continue;
        }
        auto claimed = s.ordered;
        for (std::size_t i = 0; i < s.ordered && claimed == s.ordered; ++i) {
            const auto& path = s.paths[s.order[i]];
            if (path.event(path.context, e, context) == EventClaim::claimed)
                claimed = i;
        }
        if (claimed == s.ordered)
            s.unclaimed.fetch_add(1, std::memory_order_relaxed);
        else if (press)
            s.claims[s.held++] = {e.source.port, s.order[claimed],    control,
                                  e.id,          e.source.generation, gesture.note};
    }
    if (context.commands)
        context.commands->flush();
    return result;
}
void EventChain::reset() noexcept {
    if (state_)
        state_->held = 0;
}
std::uint32_t EventChain::unclaimed() const noexcept {
    return state_ ? state_->unclaimed.load(std::memory_order_relaxed) : 0;
}
} // namespace cyaudio
