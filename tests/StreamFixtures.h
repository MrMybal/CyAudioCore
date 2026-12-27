#pragma once
// Shared by the streaming tests and measurements: files whose samples name their position, and
// stretch providers that write the source position they were asked for.
#include "TestPaths.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cyaudio/CyAudioCore.h>
#include <filesystem>
#include <random>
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
#include <sstream>
#include <unistd.h>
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
    Folder() { // Never one that exists: another process may be running the same test.
        const auto parent = cyaudio::testSupport::temporaryDirectory();
        std::filesystem::create_directories(parent);
        std::random_device random;
        do
            root = parent / ("cyaudio-stream-" + std::to_string(random()));
        while (!std::filesystem::create_directory(root));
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
// The threads of the program that run. Windows and Linux can still list one some 100 ms after its
// join, and Windows starts and ends some of its own, for its thread pool, in any process.
inline std::size_t processThreads() {
#if defined(_WIN32)
    std::size_t count = 0;
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return 0;
    const auto system = GetModuleHandleW(L"ntdll.dll");
    using Query = LONG(WINAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    const auto query = reinterpret_cast<Query>(
        reinterpret_cast<void*>(GetProcAddress(system, "NtQueryInformationThread")));
    constexpr int startAddress = 9; // ThreadQuerySetWin32StartAddress.
    THREADENTRY32 entry{};
    entry.dwSize = sizeof entry;
    for (auto more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != GetCurrentProcessId())
            continue;
        const auto thread =
            OpenThread(SYNCHRONIZE | THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
        if (!thread)
            continue; // Gone since the list was made.
        void* start = nullptr;
        HMODULE module = nullptr;
        (void)query(thread, startAddress, &start, sizeof start, nullptr);
        (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                     GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 static_cast<const wchar_t*>(start), &module);
        count += WaitForSingleObject(thread, 0) == WAIT_TIMEOUT && module != system;
        CloseHandle(thread);
    }
    CloseHandle(snapshot);
    return count;
#else
    constexpr unsigned long exiting = 4; // PF_EXITING, in the flags of proc(5).
    std::size_t count = 0;
    std::error_code error;
    for (const auto& task : std::filesystem::directory_iterator("/proc/self/task", error)) {
        std::ifstream file(task.path() / "stat");
        std::string line, skipped;
        if (!std::getline(file, line))
            continue; // Gone since the list was read.
        std::istringstream fields(line.substr(line.rfind(')') + 1));
        for (int i = 0; i < 6; ++i)
            fields >> skipped;
        unsigned long flags = 0;
        fields >> flags;
        count += !(flags & exiting);
    }
    return count;
#endif
}
// Whether that many files can be open without Linux having to enlarge the table of the process.
inline bool roomFor([[maybe_unused]] std::size_t files) {
#if defined(__linux__)
    const auto most = ::sysconf(_SC_OPEN_MAX);
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);)
        if (line.starts_with("FDSize:"))
            return std::stoul(line.substr(7)) >=
                   (most > 0 ? std::min(files, std::size_t(most)) : files);
    return false;
#else
    return true;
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
// A race detector makes everything some ten times slower: real time is then out of reach.
#if defined(__SANITIZE_THREAD__)
#define CYAUDIO_TEST_RACE_DETECTOR 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define CYAUDIO_TEST_RACE_DETECTOR 1
#endif
#endif
#if defined(CYAUDIO_TEST_RACE_DETECTOR)
constexpr double paceFactor = .125;
#else
constexpr double paceFactor = 1;
#endif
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
