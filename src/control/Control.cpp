#include "cyaudio/control/Control.h"
#include "cydsp/core/SpscQueue.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <stdexcept>
namespace cyaudio {
namespace {
bool validChange(const ControlChange& c) noexcept {
    return isFinite(c.value) && c.gesture <= ControlGesture::release;
}
} // namespace
struct ControlOutbox::State {
    SpscQueue<ControlChange> queue;
    std::vector<ControlChange> pending; // Audio side: last value per target, oldest target first.
    std::size_t pendingCount = 0, commands = 0, reserved = 0;
    std::uint32_t sent = 0;
    std::atomic<std::uint32_t> taken{0}, lost{0};
    std::size_t queued() const noexcept {
        return sent - taken.load(std::memory_order_acquire);
    }
    bool push(const ControlChange& c, std::size_t kept) noexcept {
        if (queued() + kept >= commands || !queue.push(c))
            return false;
        ++sent;
        return true;
    }
    void flush() noexcept {
        std::size_t done = 0;
        while (done < pendingCount && push(pending[done], reserved))
            ++done;
        std::copy(pending.begin() + std::ptrdiff_t(done),
                  pending.begin() + std::ptrdiff_t(pendingCount), pending.begin());
        pendingCount -= done;
    }
};
ControlOutbox::ControlOutbox() = default;
ControlOutbox::~ControlOutbox() = default;
ControlOutbox::ControlOutbox(ControlOutbox&&) noexcept = default;
ControlOutbox& ControlOutbox::operator=(ControlOutbox&&) noexcept = default;
Status ControlOutbox::prepare(const ControlOutboxOptions& o) noexcept {
    if (!o.commands || o.commands > 65536 || o.reserved >= o.commands || !o.targets ||
        o.targets > 65536)
        return Status::invalid_spec;
    try {
        auto next = std::make_unique<State>();
        next->pending.resize(o.targets);
        next->commands = o.commands;
        next->reserved = o.reserved;
        const auto status = next->queue.prepare(o.commands);
        if (status != Status::ok)
            return status;
        state_.swap(next);
        return Status::ok;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    } catch (const std::length_error&) {
        return Status::invalid_spec;
    }
}
Status ControlOutbox::post(const ControlChange& c) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (!validChange(c))
        return Status::invalid_argument;
    auto& s = *state_;
    if (c.gesture == ControlGesture::value) {
        const auto end = s.pending.begin() + std::ptrdiff_t(s.pendingCount);
        const auto same = std::find_if(s.pending.begin(), end, [&](const ControlChange& other) {
            return other.target == c.target;
        });
        if (same != end) {
            *same = c;
            return Status::ok;
        }
        if (s.pendingCount < s.pending.size()) {
            s.pending[s.pendingCount++] = c;
            return Status::ok;
        }
    } else {
        s.flush();
        if (s.push(c, 0))
            return Status::ok;
    }
    ++s.lost;
    return Status::update_queue_full;
}
void ControlOutbox::flush() noexcept {
    if (state_)
        state_->flush();
}
bool ControlOutbox::next(ControlChange& c) noexcept {
    if (!state_ || !state_->queue.pop(c))
        return false;
    state_->taken.fetch_add(1, std::memory_order_release);
    return true;
}
std::uint32_t ControlOutbox::lost() const noexcept {
    return state_ ? state_->lost.load(std::memory_order_relaxed) : 0;
}

struct ControlFeedback::State {
    struct Shown {
        double value = 0;
        std::uint32_t steps = 0;
        bool subscribed = false, known = false;
        std::size_t pending = 0; // One plus its place among the pending changes, 0 when none.
        [[nodiscard]] bool same(double other) const noexcept {
            return known && (steps ? std::round(value * steps) == std::round(other * steps)
                                   : value == other);
        }
    };
    struct Subscriber {
        std::vector<Shown> targets;
        std::vector<ControlChange> pending;
        std::size_t count = 0, gestures = 0;
    };
    std::vector<Subscriber> subscribers;
    std::size_t gestures = 0;
    std::uint32_t lost = 0;
    Shown* shown(std::size_t subscriber, std::uint32_t target) noexcept {
        if (subscriber >= subscribers.size() || target >= subscribers[subscriber].targets.size())
            return nullptr;
        auto& t = subscribers[subscriber].targets[target];
        return t.subscribed ? &t : nullptr;
    }
};
ControlFeedback::ControlFeedback() = default;
ControlFeedback::~ControlFeedback() = default;
ControlFeedback::ControlFeedback(ControlFeedback&&) noexcept = default;
ControlFeedback& ControlFeedback::operator=(ControlFeedback&&) noexcept = default;
Status ControlFeedback::prepare(const ControlFeedbackOptions& o) noexcept {
    if (!o.subscribers || o.subscribers > 4096 || !o.targets || o.targets > 1048576 ||
        o.gestures > 65536)
        return Status::invalid_spec;
    try {
        auto next = std::make_unique<State>();
        next->subscribers.resize(o.subscribers);
        next->gestures = o.gestures;
        for (auto& s : next->subscribers) {
            s.targets.resize(o.targets);
            // One value per target, plus one more after each gesture that separates them.
            s.pending.resize(o.targets + 2 * o.gestures);
        }
        state_.swap(next);
        return Status::ok;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    } catch (const std::length_error&) {
        return Status::invalid_spec;
    }
}
Status ControlFeedback::subscribe(std::size_t subscriber, std::uint32_t target,
                                  std::uint32_t steps) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (subscriber >= state_->subscribers.size() ||
        target >= state_->subscribers[subscriber].targets.size())
        return Status::invalid_argument;
    auto& t = state_->subscribers[subscriber].targets[target];
    t.subscribed = true;
    t.steps = steps;
    return Status::ok;
}
void ControlFeedback::disconnect(std::size_t subscriber) noexcept {
    if (!state_ || subscriber >= state_->subscribers.size())
        return;
    auto& s = state_->subscribers[subscriber];
    std::fill(s.targets.begin(), s.targets.end(), State::Shown{});
    s.count = s.gestures = 0;
}
bool ControlFeedback::accept(const ControlChange& c) noexcept {
    if (!state_ || !validChange(c))
        return false;
    auto* t = state_->shown(c.origin, c.target);
    if (!t || c.gesture != ControlGesture::value)
        return true;
    if (t->same(c.value))
        return false;
    t->value = c.value; // What it shows now, whatever the host makes of it.
    t->known = true;
    return true;
}
Status ControlFeedback::publish(const ControlChange& c) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (!validChange(c))
        return Status::invalid_argument;
    auto result = Status::ok;
    for (std::size_t i = 0; i < state_->subscribers.size(); ++i) {
        auto* t = state_->shown(i, c.target);
        if (!t)
            continue;
        auto& s = state_->subscribers[i];
        const bool gesture = c.gesture != ControlGesture::value;
        if (i == c.origin) {
            // It already shows its own change: an older pending value must not undo it.
            if (!gesture) {
                if (t->pending)
                    s.pending[t->pending - 1] = c;
                t->value = c.value;
                t->known = true;
            }
            continue;
        }
        if (gesture) {
            if (s.gestures == state_->gestures) {
                ++state_->lost;
                result = Status::update_queue_full;
                continue;
            }
            ++s.gestures;
            s.pending[s.count++] = c;
            t->pending = 0; // Later values stay after this gesture.
            continue;
        }
        if (t->same(c.value))
            continue;
        t->value = c.value;
        t->known = true;
        if (!t->pending) {
            s.pending[s.count++] = c;
            t->pending = s.count;
        } else
            s.pending[t->pending - 1] = c;
    }
    return result;
}
bool ControlFeedback::next(std::size_t subscriber, ControlChange& c) noexcept {
    if (!state_ || subscriber >= state_->subscribers.size())
        return false;
    auto& s = state_->subscribers[subscriber];
    while (s.count) {
        c = s.pending[0];
        std::copy(s.pending.begin() + 1, s.pending.begin() + std::ptrdiff_t(s.count),
                  s.pending.begin());
        --s.count;
        for (auto& t : s.targets)
            t.pending -= t.pending != 0;
        if (c.gesture != ControlGesture::value) {
            --s.gestures;
            return true;
        }
        if (c.origin != subscriber)
            return true;
    }
    return false;
}
std::uint32_t ControlFeedback::lost() const noexcept {
    return state_ ? state_->lost : 0;
}
} // namespace cyaudio
