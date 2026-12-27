#pragma once
#include "cyaudio/core/DspTypes.h"
#include <cstddef>
#include <cstdint>
#include <memory>
namespace cyaudio {
struct StreamServiceOptions {
    unsigned threads = 0;              // 0 selects recommendedThreads(); at most 64.
    std::size_t memoryLimit = 0;       // Bytes; 0 sets no limit. See StreamServiceInfo::memory.
    std::size_t maximumStreams = 8192; // Sources and recorders attached at the same time.
};
struct StreamServiceInfo {
    unsigned threads = 0;
    std::size_t streams = 0;   // Attached sources and recorders.
    std::size_t openFiles = 0; // Files of these sources and recorders open now.
    // Pages, kept beginnings, conversion buffers and recorder queues. What a codec or the
    // stretch algorithm allocates for itself is extra, and only exists while a file is open.
    std::size_t memory = 0, memoryPeak = 0, memoryLimit = 0;
    std::uint64_t postponed = 0; // Allocations the limit has put off or refused.
};
// Link CyAudioCore::Sources. A few threads that read and write files for any number of
// ReadAheadSource and BackgroundRecorder. The one that will run out of data first is served
// first. Give the service to ReadAheadOptions::service or to BackgroundRecorder::prepare.
// Control thread. Attached streams share the ownership: when this object goes away first, the
// threads end with the last stream that uses them.
class StreamService {
  public:
    StreamService();
    ~StreamService();
    StreamService(StreamService&&) noexcept;
    StreamService& operator=(StreamService&&) noexcept;
    [[nodiscard]] static unsigned recommendedThreads() noexcept;
    Status start(const StreamServiceOptions& = {}) noexcept;
    void stop() noexcept; // Attached streams go on; new ones are refused with not_prepared.
    [[nodiscard]] StreamServiceInfo info() const noexcept;
    struct State;
    [[nodiscard]] const std::shared_ptr<State>& state() const noexcept { // For the streams.
        return state_;
    }

  private:
    std::shared_ptr<State> state_;
};
} // namespace cyaudio
