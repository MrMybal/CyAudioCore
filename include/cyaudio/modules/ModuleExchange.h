#pragma once
#include "cyaudio/core/DspTypes.h"
#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>
namespace cyaudio {
// Optional small state that lets a new version continue where the previous one stopped. It is
// moved only between versions that announce the same non-zero kind and the same size, on the
// audio thread, at a block boundary: save and load follow the rules of processing. load returns
// false, and changes nothing, when it cannot use the bytes. instance is a voice number, or 0.
struct ModuleState {
    std::uint64_t kind = 0;
    std::uint32_t bytes = 0;
    bool (*save)(void*, std::size_t instance, std::span<std::byte>) noexcept = nullptr;
    bool (*load)(void*, std::size_t instance, std::span<const std::byte>) noexcept = nullptr;
    [[nodiscard]] bool valid() const noexcept {
        return !kind || (bytes && save && load);
    }
    [[nodiscard]] bool compatible(const ModuleState& other) const noexcept {
        return kind && kind == other.kind && bytes == other.bytes;
    }
};
template <class M>
concept ExchangeableModule =
    std::is_trivially_copyable_v<M> && std::is_default_constructible_v<M> && requires(M m) {
        { m.context } -> std::convertible_to<void*>;
        m.destroy(m.context);
    };
// Hands prepared versions of a module from one control thread to one audio thread, and brings
// the retired ones back to the control thread to be destroyed. A module is a table of functions
// and a context, all prepared beforehand; where the code comes from does not matter here.
//
// Ownership: once publish returns ok, the exchange owns the context and calls destroy exactly
// once, on the control thread (publish, collect or destruction). Otherwise the caller keeps it.
// Only the newest waiting version matters: publishing again before the audio thread has looked
// destroys the one that was never used, so a burst cannot fill anything. Versions still in use
// or not yet collected keep their slot; without a free slot publish returns update_queue_full
// and the current version goes on. The audio thread never waits, allocates or frees.
template <ExchangeableModule Module> class ModuleExchange {
  public:
    static constexpr std::size_t maximumVersions = 16;
    ModuleExchange() = default;
    ModuleExchange(const ModuleExchange&) = delete;
    ModuleExchange& operator=(const ModuleExchange&) = delete;
    ~ModuleExchange() {
        clear();
    }
    // Versions alive at once: the active one, the waiting one and those still ending their
    // voices or fade. Audio and control must be idle; destroys what the exchange still owns.
    Status prepare(std::size_t versions = 4) noexcept {
        if (versions < 2 || versions > maximumVersions)
            return Status::invalid_spec;
        clear();
        versions_ = versions;
        last_ = 0;
        return Status::ok;
    }
    // Control thread. revision grows with each edit of the program: a compilation that ends after
    // a newer one is refused with incompatible_version. The first revision is at least 1.
    Status publish(const Module& module, std::uint64_t revision) noexcept {
        if (!versions_)
            return Status::not_prepared;
        if (revision <= last_)
            return Status::incompatible_version;
        collect();
        auto slot = find(State::free);
        if (slot < 0) {
            slot = waiting_.exchange(-1, std::memory_order_acq_rel);
            if (slot < 0)
                return Status::update_queue_full;
            destroy(slot);
        }
        auto& s = slots_[static_cast<std::size_t>(slot)];
        s.module = module;
        s.revision = revision;
        s.state.store(State::owned, std::memory_order_relaxed);
        last_ = revision;
        const auto superseded = waiting_.exchange(slot, std::memory_order_acq_rel);
        if (superseded >= 0)
            destroy(superseded);
        return Status::ok;
    }
    // Control thread, regularly. Destroys the versions the audio thread has finished with.
    std::size_t collect() noexcept {
        std::size_t count = 0;
        for (auto slot = find(State::retired); slot >= 0; slot = find(State::retired), ++count)
            destroy(slot);
        return count;
    }
    // Audio thread, at a block boundary. Slot of the newest version not seen yet, or -1.
    int take() noexcept {
        return waiting_.load(std::memory_order_relaxed) < 0
                   ? -1
                   : waiting_.exchange(-1, std::memory_order_acq_rel);
    }
    // Audio thread, once nothing will call this version again.
    void retire(int slot) noexcept {
        slots_[static_cast<std::size_t>(slot)].state.store(State::retired,
                                                           std::memory_order_release);
    }
    [[nodiscard]] const Module& module(int slot) const noexcept {
        return slots_[static_cast<std::size_t>(slot)].module;
    }
    [[nodiscard]] std::uint64_t revision(int slot) const noexcept {
        return slots_[static_cast<std::size_t>(slot)].revision;
    }

  private:
    enum class State : std::uint32_t { free, owned, retired };
    struct Slot {
        Module module{};
        std::uint64_t revision = 0;
        std::atomic<State> state{State::free};
    };
    static_assert(std::atomic<int>::is_always_lock_free && std::atomic<State>::is_always_lock_free);
    int find(State wanted) const noexcept {
        for (std::size_t i = 0; i < versions_; ++i)
            if (slots_[i].state.load(std::memory_order_acquire) == wanted)
                return static_cast<int>(i);
        return -1;
    }
    void destroy(int slot) noexcept {
        auto& s = slots_[static_cast<std::size_t>(slot)];
        if (s.module.destroy)
            s.module.destroy(s.module.context);
        s.module = {};
        s.state.store(State::free, std::memory_order_relaxed);
    }
    void clear() noexcept {
        waiting_.store(-1);
        for (std::size_t i = 0; i < versions_; ++i)
            if (slots_[i].state.load() != State::free)
                destroy(static_cast<int>(i));
    }
    std::array<Slot, maximumVersions> slots_{};
    std::atomic<int> waiting_{-1};
    std::size_t versions_ = 0;
    std::uint64_t last_ = 0;
};
} // namespace cyaudio
