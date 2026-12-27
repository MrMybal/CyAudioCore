#pragma once
// Shared by the streaming tests and measurements: files whose samples name their position, and
// stretch providers that write the source position they were asked for.
#include "TestPaths.h"
#include <atomic>
#include <chrono>
#include <cyaudio/CyAudioCore.h>
#include <filesystem>
#include <source_location>
#include <stdexcept>
#include <string>
#include <thread>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <tlhelp32.h> // After windows.h.
#else
#include <fstream>
#endif
namespace streamTests {
using namespace cyaudio;
inline void require(bool value, const char* what,
                    const std::source_location at = std::source_location::current()) {
    if (!value)
        throw std::runtime_error(std::string(what) + ", line " + std::to_string(at.line()));
}
inline void ok(Status status, const std::source_location at = std::source_location::current()) {
    if (status != Status::ok)
        throw std::runtime_error("status " + std::to_string(unsigned(status)) + ", line " +
                                 std::to_string(at.line()));
}
struct Folder {
    std::filesystem::path root;
    Folder() {
        const auto key = std::chrono::steady_clock::now().time_since_epoch().count();
        root =
            cyaudio::testSupport::temporaryDirectory() / ("cyaudio-stream-" + std::to_string(key));
        std::filesystem::create_directories(root);
    }
    ~Folder() { // Only what the test wrote, in the folder it made.
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
};
// Frame n of file k: never zero, exact in float32, different in every file.
inline double named(std::size_t file, std::uint64_t frame) {
    return double(1 + frame + file * 131072) / 4194304;
}
template <class Value>
void writeFile(const std::filesystem::path& path, std::size_t channels, std::size_t frames,
               Value&& value, double rate = 48000,
               AudioEncoding encoding = AudioEncoding::float32) {
    AudioBuffer<double> sound;
    ok(sound.resize(channels, frames));
    for (std::size_t ch = 0; ch < channels; ++ch)
        for (std::size_t i = 0; i < frames; ++i)
            sound.block().channel(ch)[i] = value(ch, i);
    AudioFileInfo info;
    info.sampleRate = rate;
    info.channels = channels;
    info.encoding = encoding;
    AudioFileWriter writer;
    ok(writer.open(path, AudioFileFormat::wav, info, {}, frames));
    ok(writer.write(AudioBlock<const double>(sound.block())));
    ok(writer.close());
}
inline std::size_t processThreads() {
#if defined(_WIN32)
    std::size_t count = 0;
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return 0;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof entry;
    for (auto more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry))
        count += entry.th32OwnerProcessID == GetCurrentProcessId();
    CloseHandle(snapshot);
    return count;
#else
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);)
        if (line.starts_with("Threads:"))
            return std::stoul(line.substr(8));
    return 0;
#endif
}
template <class Condition> bool eventually(Condition&& condition, unsigned seconds = 20) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!condition()) {
        if (std::chrono::steady_clock::now() > until)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}
// Calls blocks at the pace of a device. A short delay is caught up at once, as with a driver; a
// long one, when the machine is busy elsewhere, is time that a device would have lost too.
class Pace {
  public:
    explicit Pace(double framesPerSecond) : rate_(framesPerSecond) {}
    void wait(std::size_t frames) {
        done_ += frames;
        const auto due =
            start_ + std::chrono::nanoseconds(std::int64_t(double(done_) * 1e9 / rate_));
        const auto now = std::chrono::steady_clock::now();
        if (due > now)
            std::this_thread::sleep_until(due);
        else if (now - due > std::chrono::milliseconds(20))
            start_ += now - due;
    }

  private:
    double rate_;
    std::uint64_t done_ = 0;
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};
// Each output frame is the source frame that the map gives for it: the sound tells which map
// has rendered it. It can also be slow, as a disk would be.
struct PositionLog {
    std::atomic<unsigned> primes{0}, calls{0};
    std::atomic<unsigned> sleepMilliseconds{0};
    std::atomic<bool> closed{false}; // Holds the calls while true.
    std::atomic<unsigned> waiting{0};
};
template <class T> class PositionStretch final : public SourceStretchProcessor<T> {
  public:
    explicit PositionStretch(PositionLog& log) : log_(log) {}
    SourceStretchCapabilities capabilities() const noexcept override {
        SourceStretchCapabilities c;
        c.available = c.timeCurves = c.pitchCurves = true;
        return c;
    }
    Status prepare(const ProcessSpec&, std::size_t, CpuBackend) noexcept override {
        return Status::ok;
    }
    std::size_t inputLatency() const noexcept override {
        return 0;
    }
    std::size_t outputLatency() const noexcept override {
        return 0;
    }
    Status prime(AudioBlock<const T>, const SourceStretchControl&) noexcept override {
        ++log_.primes;
        return Status::ok;
    }
    Status process(AudioBlock<const T>, AudioBlock<T> out,
                   const SourceStretchControl& control) noexcept override {
        ++log_.calls;
        if (const auto pause = log_.sleepMilliseconds.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(pause));
        if (log_.closed.load()) {
            ++log_.waiting;
            log_.closed.wait(true);
            --log_.waiting;
        }
        for (std::size_t i = 0; i < out.frames(); ++i) {
            SourceTimePosition p;
            (void)control.mapping->evaluate(double(control.outputFirst + i), p);
            for (std::size_t ch = 0; ch < out.channels(); ++ch)
                out.channel(ch)[i] = T(p.sourceFrame + 1);
        }
        return Status::ok;
    }

  private:
    PositionLog& log_;
};
class PositionProvider final : public SourceStretchProvider {
  public:
    PositionLog log;
    Status create(SourceStretchMode,
                  std::unique_ptr<SourceStretchProcessor<float>>& out) noexcept override {
        out = std::make_unique<PositionStretch<float>>(log);
        return Status::ok;
    }
    Status create(SourceStretchMode,
                  std::unique_ptr<SourceStretchProcessor<double>>& out) noexcept override {
        out = std::make_unique<PositionStretch<double>>(log);
        return Status::ok;
    }
};
class Random {
  public:
    explicit Random(std::uint32_t seed) : seed_(seed) {}
    std::uint64_t operator()(std::uint64_t below) {
        seed_ = seed_ * 1664525u + 1013904223u;
        return std::uint64_t(seed_ >> 8) % below;
    }

  private:
    std::uint32_t seed_;
};
} // namespace streamTests
