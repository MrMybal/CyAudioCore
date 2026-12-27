#include "cyaudio/io/VirtualAudioIo.h"
#include "detail/Insight.h"
#include "io/DriftLane.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <new>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <vector>
namespace cyaudio {
namespace {
using detail::DriftLane;
double seconds(std::uint64_t from, std::uint64_t to) noexcept {
    return to >= from ? double(to - from) * 1e-9 : -double(from - to) * 1e-9;
}
std::uint64_t steadyNow() noexcept {
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count());
}
// Zero channels are allowed here, AudioBuffer has at least one.
class Planes {
  public:
    Status resize(std::size_t channels, std::size_t frames) noexcept {
        return channels ? buffer_.resize(channels, frames) : Status::ok;
    }
    AudioBlock<float> block(std::size_t frames) noexcept {
        return buffer_.block().channels() ? buffer_.block(frames)
                                          : AudioBlock<float>(nullptr, 0, frames);
    }

  private:
    AudioBuffer<float> buffer_;
};
void clear(AudioBlock<float> block) noexcept {
    for (std::size_t ch = 0; ch < block.channels(); ++ch)
        std::fill(block.channel(ch).begin(), block.channel(ch).end(), 0.f);
}
auto key(const IoLink& link) noexcept {
    return std::tie(link.device, link.deviceChannel, link.virtualChannel);
}
// A link as it is heard: its gain moves towards the one of the table.
struct Link {
    IoLink link;
    float gain = 0, step = 0, last = 0;
    std::size_t left = 0;
    bool leaving = false;
    void aim(float target, std::size_t frames) noexcept {
        link.gain = target;
        left = gain == target ? 0 : frames;
        step = left ? (target - gain) / float(left) : 0;
        if (!left)
            gain = target;
    }
    void skip(std::size_t frames) noexcept {
        const auto count = std::min(left, frames);
        gain += step * float(count);
        left -= count;
        if (!left)
            gain = link.gain;
    }
    void add(const VectorOps& ops, std::span<const float> from, std::span<float> to) noexcept {
        const auto count = std::min(left, from.size());
        for (std::size_t i = 0; i < count; ++i)
            to[i] += from[i] * (gain + step * float(i + 1));
        skip(count);
        if (gain != 0 && count < from.size())
            (void)ops.addScaled(from.subspan(count), to.subspan(count), gain);
        last = from.back() * gain;
    }
};
struct Tables {
    std::vector<IoLink> inputs, outputs;
};
} // namespace

struct VirtualAudioIo::State {
    struct Device {
        IoDeviceFormat format;
        std::uint64_t serial = 0;
        bool sameRate = false;
        double ratio = 1; // Virtual frames for one of its frames.
        std::unique_ptr<DriftLane> in, out;
        // Used by the thread that renders.
        Planes inBlock, outBlock;
        std::size_t mixLeft = 0; // Of the change from the lanes to the direct sound.
        double owed = 0;         // Virtual frames to render, when it gives a clock of another rate.
        bool fed = false;        // The last block was written in its output lane.
        // Used by its own thread.
        Planes laneBlock;
        std::uint64_t previous = 0;
        bool started = false, sends = false;
        // Read by anyone.
        std::atomic<std::uint64_t> time{0};
    };
    struct Port {
        State* state = nullptr;
        std::size_t device = 0;
    };

    VirtualIoOptions options;
    AudioDeviceContextCallback render = nullptr;
    void* context = nullptr;
    VectorOps ops;
    std::array<Port, deviceLimit> ports{};
    std::array<std::atomic<Device*>, deviceLimit> devices{};
    std::uint64_t serials = 0;

    // Who renders. busy is held for one block and never waited for on an audio thread.
    std::atomic<int> clock{-1}, asked{-1};
    std::atomic<bool> busy{false};
    std::atomic<std::uint32_t> blocks{0}, errors{0};
    std::atomic<std::uint64_t> beat{0}, patience{0}; // Nanoseconds.

    // The tables travel through three places: the control thread fills one, the renderer reads
    // another, and the third holds the last one given. The flag says it was not seen yet.
    std::array<Tables, 3> tables;
    static constexpr int unseen = 4;
    int filled = 0, current = 1;
    std::atomic<int> given{2};

    // Used by the thread that renders.
    std::array<Device*, deviceLimit> present{};
    std::array<std::uint64_t, deviceLimit> known{};
    std::vector<Link> inputs, outputs, merged;
    Planes virtualIn, virtualOut;
    std::vector<float> tails;           // One for each virtual input,
    std::vector<std::size_t> tailsLeft; // for the links whose device went away.
    std::uint64_t frame = 0, rendered = 0;
    std::uint32_t generation = 0;

    ~State() {
        for (auto& device : devices)
            delete device.load();
    }

    [[nodiscard]] double lossNanoseconds(const Device& device) const noexcept {
        // A device without outputs takes the clock only when no other one does.
        return options.lossSeconds * 1e9 * (device.format.outputs ? 1 : 2);
    }
    [[nodiscard]] bool takes(std::size_t index, const Device& device,
                             std::uint64_t time) const noexcept {
        const auto now = clock.load(std::memory_order_relaxed);
        if (now == int(index) || now < 0 || asked.load(std::memory_order_relaxed) == int(index))
            return true;
        const auto last = beat.load(std::memory_order_relaxed);
        return time > last &&
               double(time - last) > std::max(lossNanoseconds(device),
                                              double(patience.load(std::memory_order_relaxed)));
    }

    void merge(std::vector<Link>& links, const std::vector<IoLink>& table) noexcept {
        const auto ramp = frame ? options.rampFrames : 0; // Nothing was heard yet.
        merged.clear();
        auto old = links.begin();
        const auto drop = [&](Link& link) {
            link.leaving = true;
            link.aim(0, ramp);
            merged.push_back(link);
        };
        for (const auto& wanted : table) {
            for (; old != links.end() && key(old->link) < key(wanted); ++old)
                drop(*old);
            Link link;
            if (old != links.end() && key(old->link) == key(wanted))
                link = *old++;
            else
                link.link = wanted;
            link.aim(wanted.gain, ramp);
            merged.push_back(link);
        }
        for (; old != links.end(); ++old)
            drop(*old);
        links.swap(merged);
    }
    void takeTables() noexcept {
        const auto left = [](const Link& link) { return link.leaving; };
        const auto done = [](const Link& link) { return link.leaving && !link.left; };
        for (auto* links : {&inputs, &outputs})
            if (std::any_of(links->begin(), links->end(), left)) {
                std::erase_if(*links, done);
                if (std::any_of(links->begin(), links->end(), left))
                    return; // The last change ends first: there is room for one at a time.
            }
        if (!(given.load(std::memory_order_relaxed) & unseen))
            return;
        current = given.exchange(current, std::memory_order_acq_rel) & ~unseen;
        merge(inputs, tables[std::size_t(current)].inputs);
        merge(outputs, tables[std::size_t(current)].outputs);
    }

    // The renderer sees each device once in a block, so detach only has to wait for one block.
    void look() noexcept {
        for (std::size_t i = 0; i < options.maximumDevices; ++i) {
            auto* device = devices[i].load(std::memory_order_seq_cst);
            const auto serial = device ? device->serial : 0;
            if (known[i] != serial) {
                known[i] = serial;
                for (auto& link : inputs)
                    if (link.link.device == i && link.last != 0) {
                        const auto ch = link.link.virtualChannel;
                        const auto rest = float(tailsLeft[ch]) / float(options.rampFrames);
                        tails[ch] = tails[ch] * rest + link.last;
                        tailsLeft[ch] = options.rampFrames;
                        link.last = 0;
                    }
            }
            present[i] = device;
        }
    }

    // Adds the links of a device; those of a device that is not there only move their gain.
    template <class Add>
    static void eachLink(std::vector<Link>& links, std::size_t& at, std::size_t device,
                         Add&& add) noexcept {
        for (; at < links.size() && links[at].link.device == device; ++at)
            add(links[at]);
    }

    // in and out are those of the device self, when its sound goes straight through.
    void renderBlock(std::size_t self, bool direct, std::size_t mixLeft, std::size_t frames,
                     AudioBlock<const float> in, AudioBlock<float> out,
                     const AudioCallbackContext& callback) noexcept {
        const auto virtualInputs = virtualIn.block(frames),
                   virtualOutputs = virtualOut.block(frames);
        clear(virtualInputs);
        clear(virtualOutputs);
        const auto share = [&](std::size_t i) { // Of the direct sound.
            return i < mixLeft ? 1 - float(mixLeft - i) / float(options.rampFrames) : 1.f;
        };
        std::size_t at = 0;
        for (std::size_t i = 0; i < options.maximumDevices; ++i) {
            auto* device = present[i];
            if (!device || !device->in) {
                eachLink(inputs, at, i, [&](Link& link) { link.skip(frames); });
                continue;
            }
            const auto lane = device->inBlock.block(frames);
            AudioBlock<const float> sound = lane;
            if (direct && i == self) {
                if (mixLeft) {
                    device->in->read(lane);
                    for (std::size_t ch = 0; ch < lane.channels(); ++ch)
                        for (std::size_t n = 0; n < frames; ++n)
                            lane.channel(ch)[n] +=
                                share(n) * (in.channel(ch)[n] - lane.channel(ch)[n]);
                    device->in->remember(lane);
                } else
                    sound = in;
            } else
                device->in->read(lane);
            eachLink(inputs, at, i, [&](Link& link) {
                if (link.link.deviceChannel < sound.channels())
                    link.add(ops, sound.channel(link.link.deviceChannel),
                             virtualInputs.channel(link.link.virtualChannel));
                else
                    link.skip(frames);
            });
        }
        for (std::size_t ch = 0; ch < virtualInputs.channels(); ++ch) {
            const auto to = virtualInputs.channel(ch);
            const auto count = std::min(tailsLeft[ch], frames);
            for (std::size_t n = 0; n < count; ++n)
                to[n] += tails[ch] * float(tailsLeft[ch] - 1 - n) / float(options.rampFrames);
            tailsLeft[ch] -= count;
        }
        if (render(context, virtualInputs, virtualOutputs, callback) != Status::ok) {
            errors.fetch_add(1, std::memory_order_relaxed);
            clear(virtualOutputs);
        }
        frame += frames;
        at = 0;
        for (std::size_t i = 0; i < options.maximumDevices; ++i) {
            auto* device = present[i];
            if (!device || !device->out) {
                eachLink(outputs, at, i, [&](Link& link) { link.skip(frames); });
                continue;
            }
            const auto straight = direct && i == self;
            const auto sound = straight ? out : device->outBlock.block(frames);
            clear(sound);
            eachLink(outputs, at, i, [&](Link& link) {
                if (link.link.deviceChannel < sound.channels())
                    link.add(ops, virtualOutputs.channel(link.link.virtualChannel),
                             sound.channel(link.link.deviceChannel));
                else
                    link.skip(frames);
            });
            if (!straight) {
                if (!device->fed)
                    device->out->restart();
                device->fed = true;
                device->out->write(sound);
            }
        }
    }

    void become(std::size_t index, Device& device) noexcept {
        clock.store(int(index), std::memory_order_relaxed);
        auto wanted = int(index);
        asked.compare_exchange_strong(wanted, -1, std::memory_order_relaxed);
        ++generation;
        device.mixLeft = device.started ? options.rampFrames : 0;
        for (auto* other : present) {
            if (other && other->in)
                other->in->forgetReadBlock();
            if (other && other->out)
                other->out->forgetBlock();
        }
    }

    // One callback of the device that gives the clock.
    void drive(std::size_t index, Device& device, AudioBlock<const float> in, AudioBlock<float> out,
               std::size_t frames, std::uint64_t time,
               const AudioCallbackContext& source) noexcept {
        look();
        const auto rate = double(options.sampleRate);
        const auto taken = clock.load(std::memory_order_relaxed) != int(index);
        // Virtual time goes on at the same pace when another device gives it: the new one renders
        // what has passed since the last block, up to its own length.
        const auto passed = frame ? std::max(0., seconds(rendered, time)) * rate : 1e9;
        if (taken)
            become(index, device);
        takeTables();
        const auto direct = device.sameRate;
        std::size_t skipped = 0, total = frames;
        if (direct) {
            if (taken && passed < double(frames))
                skipped = frames - std::size_t(passed);
            total = frames - skipped;
            device.sends = device.fed = false;
        } else {
            if (device.in)
                send(device, in, time);
            const auto length = double(frames) * device.ratio;
            device.owed = taken ? std::min(passed, length) : device.owed + length;
            total = std::size_t(std::max(0., device.owed));
            if (device.out) {
                const auto needed = device.out->required(frames) + 4;
                const auto held = device.fed ? device.out->available() : 0;
                total = std::max(total, needed > held ? needed - held : 0);
            }
            device.owed -= double(total);
        }
        if (total)
            for (std::size_t i = 0; i < options.maximumDevices; ++i)
                if (auto* other = present[i]; other && other->in) {
                    if (i != index)
                        other->in->begin(time, total);
                    else if (!direct)
                        other->in->beginLocked(total);
                    else if (device.mixLeft)
                        other->in->begin(time, total);
                }
        auto callback = source;
        callback.generation = generation;
        callback.clockValid = callback.nativeCallbackSizeKnown = true;
        const auto mixed = device.mixLeft;
        for (std::size_t done = 0; done < total;) {
            const auto count = std::min(options.maximumFrames, total - done);
            const auto start = double(direct ? skipped + done : done) * 1e9 / rate;
            callback.clock = {time + std::uint64_t(start), frame, rate};
            callback.nativeCallbackFrames = std::uint32_t(count);
            const auto part = [&](auto block) {
                using Block = decltype(block);
                return block.channels() ? block.subBlock(skipped + done, count)
                                        : Block(nullptr, 0, count);
            };
            renderBlock(index, direct, device.mixLeft, count,
                        direct ? part(in) : AudioBlock<const float>(),
                        direct ? part(out) : AudioBlock<float>(), callback);
            if (direct)
                device.mixLeft -= std::min(device.mixLeft, count);
            done += count;
        }
        if (total)
            for (std::size_t i = 0; i < options.maximumDevices; ++i)
                if (auto* other = present[i]; other && other->out && (i != index || !direct))
                    other->out->mark(time, total);
        if (!direct) {
            if (device.out) {
                device.out->beginLocked(frames);
                device.out->read(out);
            }
        } else
            finishDirect(device, in, out, frames, time, skipped, mixed);
        rendered = time;
        patience.store(std::uint64_t(4e9 * double(frames) / device.format.sampleRate),
                       std::memory_order_relaxed);
        beat.store(time, std::memory_order_relaxed);
    }

    void finishDirect(Device& device, AudioBlock<const float> in, AudioBlock<float> out,
                      std::size_t frames, std::uint64_t time, std::size_t skipped,
                      std::size_t mixed) noexcept {
        if (device.out) {
            for (std::size_t ch = 0; ch < out.channels(); ++ch)
                std::fill_n(out.channel(ch).begin(), skipped, 0.f);
            if (mixed) {
                const auto lane = device.laneBlock.block(frames);
                device.out->begin(time, frames);
                device.out->read(lane);
                const auto end = std::min(frames, skipped + mixed);
                for (std::size_t ch = 0; ch < out.channels(); ++ch) {
                    const auto from = lane.channel(ch);
                    const auto to = out.channel(ch);
                    for (std::size_t i = 0; i < end; ++i) {
                        const auto part = i < skipped ? 0.f
                                                      : 1 - float(mixed - (i - skipped)) /
                                                                float(options.rampFrames);
                        to[i] = to[i] * part + from[i] * (1 - part);
                    }
                }
            }
            if (device.mixLeft)
                device.out->remember(out);
            else
                device.out->follow(out);
        }
        if (device.in && !device.mixLeft)
            device.in->follow(in);
    }

    static void send(Device& device, AudioBlock<const float> in, std::uint64_t time) noexcept {
        if (!device.sends)
            device.in->restart();
        device.sends = true;
        device.in->write(in);
        device.in->mark(time, in.frames());
    }

    Status process(std::size_t index, AudioBlock<const float> in, AudioBlock<float> out,
                   const AudioCallbackContext& source) noexcept {
        if (index >= options.maximumDevices)
            return Status::invalid_argument;
        auto* device = devices[index].load(std::memory_order_acquire);
        if (!device)
            return Status::not_prepared;
        const auto& format = device->format;
        if (in.channels() != format.inputs || out.channels() != format.outputs)
            return Status::channel_mismatch;
        const auto frames = format.outputs ? out.frames() : in.frames();
        if (frames > format.maximumFrames)
            return Status::block_too_large;
        if (!in.isValid() || !out.isValid() || (format.inputs && in.frames() != frames))
            return Status::invalid_argument;
        if (!frames)
            return Status::ok;
        const auto time = source.clockValid && source.clock.monotonicNanoseconds
                              ? source.clock.monotonicNanoseconds
                              : steadyNow();
        if (device->started && seconds(device->previous, time) > options.lossSeconds) {
            device->sends = false;
            if (device->out)
                device->out->stop();
        }
        device->previous = time;
        device->time.store(time, std::memory_order_relaxed);
        auto drove = false;
        if (takes(index, *device, time) && !busy.exchange(true, std::memory_order_seq_cst)) {
            if (takes(index, *device, time)) {
                drive(index, *device, in, out, frames, time, source);
                drove = true;
            }
            // detach may leave on this alone: it orders the end of this block before the release of
            // the device, and the next block after its removal.
            blocks.fetch_add(1, std::memory_order_seq_cst);
            busy.store(false, std::memory_order_seq_cst);
        }
        if (!drove) {
            if (device->in)
                send(*device, in, time);
            if (device->out) {
                device->out->begin(time, frames);
                device->out->read(out);
            }
        }
        device->started = true;
        return Status::ok;
    }
};

VirtualAudioIo::VirtualAudioIo() = default;
VirtualAudioIo::~VirtualAudioIo() = default;
VirtualAudioIo::VirtualAudioIo(VirtualAudioIo&&) noexcept = default;
VirtualAudioIo& VirtualAudioIo::operator=(VirtualAudioIo&&) noexcept = default;

Status VirtualAudioIo::prepare(const VirtualIoOptions& options, AudioDeviceContextCallback render,
                               void* context) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.VirtualAudioIo.prepare");
    if (!render)
        return Status::invalid_argument;
    const auto positive = [](double value) { return std::isfinite(value) && value > 0; };
    if (!options.sampleRate || !options.maximumFrames || (!options.inputs && !options.outputs) ||
        !options.maximumDevices || options.maximumDevices > deviceLimit || !options.maximumLinks ||
        !options.rampFrames || !positive(options.marginSeconds) || !positive(options.lossSeconds) ||
        !positive(options.maximumDelaySeconds) || options.maximumDelaySeconds > 10 ||
        options.marginSeconds >= options.maximumDelaySeconds ||
        options.quality > cydsp::ResampleQuality::high)
        return Status::invalid_spec;
    try {
        auto next = std::make_unique<State>();
        next->options = options;
        next->render = render;
        next->context = context;
        auto status = VectorOps::create(CpuBackend::automatic, next->ops);
        if (status == Status::ok)
            status = next->virtualIn.resize(options.inputs, options.maximumFrames);
        if (status == Status::ok)
            status = next->virtualOut.resize(options.outputs, options.maximumFrames);
        if (status != Status::ok)
            return status;
        for (auto& table : next->tables) {
            table.inputs.reserve(options.maximumLinks);
            table.outputs.reserve(options.maximumLinks);
        }
        for (auto* links : {&next->inputs, &next->outputs, &next->merged})
            links->reserve(options.maximumLinks * 2);
        next->tails.assign(options.inputs, 0.f);
        next->tailsLeft.assign(options.inputs, 0);
        for (std::size_t i = 0; i < deviceLimit; ++i)
            next->ports[i] = {next.get(), i};
        state_ = std::move(next);
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    } catch (const std::length_error&) {
        return Status::invalid_spec;
    }
    return Status::ok;
}

Status VirtualAudioIo::attach(std::size_t index, const IoDeviceFormat& format) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.VirtualAudioIo.attach");
    if (!state_)
        return Status::not_prepared;
    auto& state = *state_;
    if (index >= state.options.maximumDevices)
        return Status::invalid_argument;
    if (!format.sampleRate || !format.maximumFrames || (!format.inputs && !format.outputs))
        return Status::invalid_spec;
    if (state.devices[index].load())
        return Status::would_block;
    try {
        auto device = std::make_unique<State::Device>();
        const auto& options = state.options;
        device->format = format;
        device->serial = ++state.serials;
        device->sameRate = format.sampleRate == options.sampleRate;
        device->ratio = double(options.sampleRate) / format.sampleRate;
        detail::LaneOptions lane;
        lane.rampFrames = options.rampFrames;
        lane.margin = options.marginSeconds;
        lane.maximumDelay = options.maximumDelaySeconds;
        lane.loss = options.lossSeconds;
        lane.quality = options.quality;
        auto status = Status::ok;
        if (format.inputs) {
            lane.writerRate = format.sampleRate;
            lane.readerRate = options.sampleRate;
            lane.channels = format.inputs;
            lane.readerFrames = options.maximumFrames;
            device->in = std::make_unique<DriftLane>();
            status = device->in->prepare(lane);
            if (status == Status::ok)
                status = device->inBlock.resize(format.inputs, options.maximumFrames);
        }
        if (format.outputs && status == Status::ok) {
            lane.writerRate = options.sampleRate;
            lane.readerRate = format.sampleRate;
            lane.channels = format.outputs;
            lane.readerFrames = format.maximumFrames;
            device->out = std::make_unique<DriftLane>();
            status = device->out->prepare(lane);
            if (status == Status::ok)
                status = device->outBlock.resize(format.outputs, options.maximumFrames);
            if (status == Status::ok)
                status = device->laneBlock.resize(format.outputs, format.maximumFrames);
        }
        if (status != Status::ok)
            return status;
        state.devices[index].store(device.release(), std::memory_order_seq_cst);
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    }
    return Status::ok;
}

Status VirtualAudioIo::detach(std::size_t index) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.VirtualAudioIo.detach");
    if (!state_)
        return Status::not_prepared;
    auto& state = *state_;
    if (index >= state.options.maximumDevices)
        return Status::invalid_argument;
    std::unique_ptr<State::Device> device(
        state.devices[index].exchange(nullptr, std::memory_order_seq_cst));
    if (!device)
        return Status::not_prepared;
    // A block that began before may still use it; the next ones no longer see it.
    const auto block = state.blocks.load(std::memory_order_seq_cst);
    while (state.busy.load(std::memory_order_seq_cst) &&
           state.blocks.load(std::memory_order_seq_cst) == block)
        std::this_thread::yield();
    auto gone = int(index);
    state.clock.compare_exchange_strong(gone, -1);
    return Status::ok;
}

Status VirtualAudioIo::setClock(std::size_t index) noexcept {
    if (!state_)
        return Status::not_prepared;
    if (index >= state_->options.maximumDevices)
        return Status::invalid_argument;
    state_->asked.store(state_->clock.load() == int(index) ? -1 : int(index));
    return Status::ok;
}

Status VirtualAudioIo::setLinks(std::span<const IoLink> inputs,
                                std::span<const IoLink> outputs) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.VirtualAudioIo.setLinks");
    if (!state_)
        return Status::not_prepared;
    auto& state = *state_;
    if (inputs.size() > state.options.maximumLinks || outputs.size() > state.options.maximumLinks)
        return Status::block_too_large;
    auto& tables = state.tables[std::size_t(state.filled)];
    const auto fill = [&](std::span<const IoLink> from, std::vector<IoLink>& to,
                          std::size_t channels) {
        for (const auto& link : from)
            if (link.device >= state.options.maximumDevices || link.virtualChannel >= channels ||
                !std::isfinite(link.gain))
                return false;
        to.assign(from.begin(), from.end()); // Within what prepare reserved.
        std::sort(to.begin(), to.end(),
                  [](const IoLink& a, const IoLink& b) { return key(a) < key(b); });
        return std::adjacent_find(to.begin(), to.end(), [](const IoLink& a, const IoLink& b) {
                   return key(a) == key(b);
               }) == to.end();
    };
    if (!fill(inputs, tables.inputs, state.options.inputs) ||
        !fill(outputs, tables.outputs, state.options.outputs))
        return Status::invalid_argument;
    state.filled = state.given.exchange(state.filled | State::unseen, std::memory_order_acq_rel) &
                   ~State::unseen;
    return Status::ok;
}

void* VirtualAudioIo::port(std::size_t index) const noexcept {
    return state_ && index < state_->options.maximumDevices ? &state_->ports[index] : nullptr;
}

Status VirtualAudioIo::deviceCallback(void* port, AudioBlock<const float> in, AudioBlock<float> out,
                                      const AudioCallbackContext& context) noexcept {
    if (!port)
        return Status::invalid_argument;
    const auto& to = *static_cast<State::Port*>(port);
    return to.state->process(to.device, in, out, context);
}

Status VirtualAudioIo::process(std::size_t index, AudioBlock<const float> in, AudioBlock<float> out,
                               const AudioCallbackContext& context) noexcept {
    return state_ ? state_->process(index, in, out, context) : Status::not_prepared;
}

IoDeviceStatus VirtualAudioIo::status(std::size_t index, std::uint64_t now) const noexcept {
    IoDeviceStatus result;
    if (!state_ || index >= state_->options.maximumDevices)
        return result;
    // Only this thread attaches and detaches.
    const auto* device = state_->devices[index].load();
    if (!device)
        return result;
    const auto time = device->time.load(std::memory_order_relaxed);
    result.clock = state_->clock.load(std::memory_order_relaxed) == int(index);
    result.state = !time ? IoDeviceState::waiting
                   : seconds(time, now ? now : steadyNow()) > state_->options.lossSeconds
                       ? IoDeviceState::lost
                       : IoDeviceState::running;
    if (const auto* lane = device->in.get()) {
        result.inputDelay = lane->delay();
        result.driftPpm = lane->speed() * 1e6;
        result.underruns += lane->underruns();
        result.overruns += lane->overruns();
    }
    if (const auto* lane = device->out.get()) {
        result.outputDelay = lane->delay();
        result.driftPpm = -lane->speed() * 1e6;
        result.underruns += lane->underruns();
        result.overruns += lane->overruns();
    }
    return result;
}

std::uint32_t VirtualAudioIo::renderErrors() const noexcept {
    return state_ ? state_->errors.load(std::memory_order_relaxed) : 0;
}
} // namespace cyaudio
