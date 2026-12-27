#pragma once
#include "cyaudio/io/AudioDevice.h"
#include <cstddef>
#include <cstdint>
#include <cydsp/processors/Resampler.h>
#include <memory>
#include <span>
namespace cyaudio {
// A channel of a device and a virtual channel, joined with a gain. In the table of the inputs the
// sound goes from the device to the virtual channel, in the table of the outputs the other way.
struct IoLink {
    std::uint32_t device = 0, deviceChannel = 0, virtualChannel = 0;
    float gain = 1;
};
struct VirtualIoOptions {
    std::uint32_t sampleRate = 48000;    // Of the virtual channels.
    std::size_t maximumFrames = 512;     // Longest block given to the render function.
    std::size_t inputs = 2, outputs = 2; // Virtual channels. Either may be zero, not both.
    std::size_t maximumDevices = 8;      // Up to VirtualAudioIo::deviceLimit.
    std::size_t maximumLinks = 256;      // In each table.
    std::size_t rampFrames = 256;        // Of a link, of a start and of an end.
    // Reserve of the devices that do not give the clock, beyond one block of each side. It covers
    // late callbacks and grows by itself when it was not enough. With more than lossSeconds, they
    // go on without a cut even when the device that gives the clock is lost.
    double marginSeconds = 0.003;
    double maximumDelaySeconds = 0.25; // The reserve and the blocks never go beyond.
    double lossSeconds = 0.05;         // Without a callback for this long, a device is lost.
    cydsp::ResampleQuality quality = cydsp::ResampleQuality::balanced;
};
// What the device was opened with: the same rate, channels and maxCallbackFrames.
struct IoDeviceFormat {
    std::uint32_t sampleRate = 48000;
    std::size_t inputs = 0, outputs = 2, maximumFrames = 512;
};
enum class IoDeviceState {
    absent,  // Nothing attached under this number.
    waiting, // Attached, no callback yet.
    running,
    lost // Its callbacks stopped: silence on its channels until they come back.
};
struct IoDeviceStatus {
    IoDeviceState state = IoDeviceState::absent;
    bool clock = false;  // It gives the clock.
    double driftPpm = 0; // Measured speed of its clock against the one that gives the time.
    double inputDelay = 0, outputDelay = 0; // Seconds added here, zero for a direct device.
    std::uint32_t underruns = 0, overruns = 0;
};
// Joins the channels of several devices to one set of virtual channels.
//
// One device gives the clock: its callback runs the render function, which sees only virtual
// channels. Its sound goes straight through when its rate is that of the virtual channels. The
// others keep a small reserve and are resampled all the time, at the speed measured between the
// two clocks: no frame is lost or repeated. A lost device leaves silence on its channels and
// comes back by itself. When the lost one gave the clock, another takes its place, and keeps it
// until the next setClock.
//
// Threads: process belongs to the callback of its device, and several devices may call it at once.
// It never waits, allocates or frees. Everything else is for one control thread. The device
// numbers are chosen by the application, and the links name them: they stay when a device leaves.
class VirtualAudioIo {
  public:
    static constexpr std::size_t deviceLimit = 32;
    VirtualAudioIo();
    ~VirtualAudioIo(); // Every device must be stopped.
    VirtualAudioIo(VirtualAudioIo&&) noexcept;
    VirtualAudioIo& operator=(VirtualAudioIo&&) noexcept;
    // Forgets the devices and the links; the devices must be stopped. The render function has the
    // form of a device callback. It runs in the callback of the device that gives the clock, which
    // may change: never twice at once. Its clock counts the virtual frames, without a hole when
    // the device changes; generation changes with the device. Its outputs start silent.
    Status prepare(const VirtualIoOptions&, AudioDeviceContextCallback render,
                   void* context) noexcept;
    // Before the device starts. would_block: a device is already there.
    Status attach(std::size_t device, const IoDeviceFormat&) noexcept;
    // Once AudioDevice::stop or close has returned. Waits for the end of the running block.
    Status detach(std::size_t device) noexcept;
    // This device gives the clock from its next callback, now or when it comes. The first device
    // that runs takes the clock if none was asked for. The one that loses it is silent for the
    // time of its new reserve.
    Status setClock(std::size_t device) noexcept;
    // Both tables, whole. Gains, new links and removed ones move over rampFrames, and no device is
    // opened again. Several links on one channel add up. A link to a device or a channel that is
    // not there waits for it. invalid_argument: the same link twice, a virtual channel or a
    // device number out of range, a gain that is not finite. block_too_large: more than
    // maximumLinks.
    Status setLinks(std::span<const IoLink> inputs, std::span<const IoLink> outputs) noexcept;
    // For AudioDevice::openWithContext(…, VirtualAudioIo::deviceCallback, io.port(device)). The
    // port is valid until the next prepare, and moves with the object.
    [[nodiscard]] void* port(std::size_t device) const noexcept;
    static Status deviceCallback(void* port, AudioBlock<const float>, AudioBlock<float>,
                                 const AudioCallbackContext&) noexcept;
    // The same without a port. Only the time of the context is used, so that a simulated device
    // may give any time; without a valid clock, the steady clock is read.
    Status process(std::size_t device, AudioBlock<const float>, AudioBlock<float>,
                   const AudioCallbackContext&) noexcept;
    // now is a time of the steady clock in nanoseconds; zero reads it.
    [[nodiscard]] IoDeviceStatus status(std::size_t device, std::uint64_t now = 0) const noexcept;
    // Blocks for which the render function returned an error; they were silent.
    [[nodiscard]] std::uint32_t renderErrors() const noexcept;

  private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace cyaudio
