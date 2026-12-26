#include "cyaudio/modules/EventModule.h"
#include <stdexcept>
#include <vector>
namespace cyaudio {
struct EventModuleHost::State {
    ModuleExchange<EventModule> versions;
    std::vector<std::byte> scratch;
    int active = -1;
    std::atomic<int> published{-1}; // Copy of active for the control thread.
    void swap() noexcept {
        const auto next = versions.take();
        if (next < 0)
            return;
        const auto old = active;
        active = next;
        published.store(next, std::memory_order_release); // Before old can be recycled.
        if (old >= 0) {
            const auto& from = versions.module(old);
            const auto& to = versions.module(next);
            const std::span<std::byte> bytes(scratch.data(), from.state.bytes);
            if (from.state.compatible(to.state) && from.state.save(from.context, 0, bytes))
                (void)to.state.load(to.context, 0, bytes);
            versions.retire(old);
        }
    }
};
EventModuleHost::EventModuleHost() = default;
EventModuleHost::~EventModuleHost() = default;
Status EventModuleHost::prepare(std::size_t versions, std::size_t maximumStateBytes) noexcept {
    if (maximumStateBytes > 16777216)
        return Status::invalid_spec;
    try {
        auto next = std::make_unique<State>();
        next->scratch.resize(maximumStateBytes);
        const auto status = next->versions.prepare(versions);
        if (status == Status::ok)
            state_.swap(next);
        return status;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    }
}
EventPath EventModuleHost::path() noexcept {
    EventPath result;
    result.context = this;
    result.begin = [](void* self, EventContext& context) noexcept {
        auto* s = static_cast<EventModuleHost*>(self)->state_.get();
        if (!s)
            return;
        s->swap();
        if (s->active < 0)
            return;
        const auto& m = s->versions.module(s->active);
        if (m.begin)
            m.begin(m.context, context);
    };
    result.event = [](void* self, const ProcessEvent& e, EventContext& context) noexcept {
        auto* s = static_cast<EventModuleHost*>(self)->state_.get();
        if (!s || s->active < 0)
            return EventClaim::passed;
        const auto& m = s->versions.module(s->active);
        return m.event(m.context, e, context);
    };
    return result;
}
Status EventModuleHost::publish(const EventModule& module, std::uint64_t revision) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (!module.event || !module.state.valid() || module.state.bytes > state_->scratch.size())
        return Status::invalid_argument;
    return state_->versions.publish(module, revision);
}
std::size_t EventModuleHost::collect() noexcept {
    return state_ ? state_->versions.collect() : 0;
}
std::uint64_t EventModuleHost::activeRevision() const noexcept {
    const auto slot = state_ ? state_->published.load(std::memory_order_acquire) : -1;
    return slot < 0 ? 0 : state_->versions.revision(slot);
}
} // namespace cyaudio
