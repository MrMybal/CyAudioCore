#pragma once
// Private: prepared converters and stretch processors, kept for the next source that needs the
// same one. A sinc table takes half a megabyte and milliseconds to compute; only one per thread
// is in use at a time, whatever the number of sources.
#include "cyaudio/core/DspTypes.h"
#include "cyaudio/sources/SourceStretch.h"
#include <memory>
#include <mutex>
#include <vector>
namespace cyaudio::detail {
template <class Key, class Object> class PreparedPool {
  public:
    explicit PreparedPool(std::size_t kept) : kept_(kept) {}
    template <class Make>
    Status borrow(const Key& key, std::unique_ptr<Object>& result, Make&& make) noexcept {
        try {
            {
                const std::lock_guard lock(mutex_);
                for (auto it = idle_.rbegin(); it != idle_.rend(); ++it)
                    if (it->key == key) {
                        result = std::move(it->object);
                        idle_.erase(std::next(it).base());
                        return Status::ok;
                    }
            }
            auto next = std::make_unique<Object>();
            const auto status = make(*next);
            if (status == Status::ok)
                result = std::move(next);
            return status;
        } catch (...) {
            return Status::allocation_failed;
        }
    }
    void giveBack(const Key& key, std::unique_ptr<Object> object) noexcept {
        if (!object)
            return;
        std::unique_ptr<Object> oldest; // Freed after the lock.
        try {
            const std::lock_guard lock(mutex_);
            idle_.push_back({key, std::move(object)});
            if (idle_.size() > kept_) {
                oldest = std::move(idle_.front().object);
                idle_.erase(idle_.begin());
            }
        } catch (...) { // Without room to keep it, it is simply freed.
        }
    }

  private:
    struct Entry {
        Key key;
        std::unique_ptr<Object> object;
    };
    std::mutex mutex_;
    std::vector<Entry> idle_;
    std::size_t kept_;
};
struct ConverterKey {
    double outputRate = 0, inputRate = 0;
    std::size_t frames = 0, channels = 0, taps = 0;
    CpuBackend backend = CpuBackend::automatic;
    bool operator==(const ConverterKey&) const = default;
};
struct StretchKey {
    double rate = 0, formant = 1;
    std::size_t frames = 0, channels = 0;
    bool cheaper = false;
    CpuBackend backend = CpuBackend::automatic;
    bool operator==(const StretchKey&) const = default;
};
// Of the built-in beats and texture.
struct ClipKey {
    SourceStretchMode mode = SourceStretchMode::beats;
    double rate = 0, maximumSpeed = 0, maximumPitch = 0;
    std::size_t frames = 0, channels = 0;
    CpuBackend backend = CpuBackend::automatic;
    bool operator==(const ClipKey&) const = default;
};
template <Sample T> struct ClipVoice {
    std::unique_ptr<SourceStretchProcessor<T>> stretch;
};
template <Sample T> struct SourcePools {
    PreparedPool<ConverterKey, SincInterpolator<T>> converters{8};
    PreparedPool<StretchKey, TimeStretch<T>> stretches{16};
    PreparedPool<ClipKey, ClipVoice<T>> clips{8};
    Status converter(const ConverterKey& key,
                     std::unique_ptr<SincInterpolator<T>>& result) noexcept {
        return converters.borrow(key, result, [&](SincInterpolator<T>& made) {
            return made.prepare({key.outputRate, key.frames, key.channels}, key.inputRate, key.taps,
                                1024, key.backend);
        });
    }
};
} // namespace cyaudio::detail
