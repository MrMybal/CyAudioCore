#include "SourceEngine.h"
#include "core/ChannelConversion.h"
#include <algorithm>
#include <cmath>
namespace cyaudio::detail {
namespace {
constexpr std::uint64_t never = std::numeric_limits<std::uint64_t>::max();
constexpr std::size_t largestInput = 1048576;
// A pitch curve is a time map whose speed is one; its ends hold their pitch.
Status pitchCurve(std::span<const SourcePitchPoint> points, SourceTimeMap& result) {
    constexpr double most = 96; // The sum with the map is checked against the real limits.
    std::vector<SourceTimePoint> nodes;
    nodes.reserve(points.size() + 2);
    if (points.empty() || points[0].outputFrame)
        nodes.push_back({0, 0, points.empty() ? 0 : points[0].pitchSemitones});
    for (const auto& point : points)
        nodes.push_back({point.outputFrame, double(point.outputFrame), point.pitchSemitones});
    if (nodes.size() == 1)
        nodes.push_back({1, 1, nodes[0].pitchSemitones});
    return result.prepare(nodes, {.5, 2, -most, most});
}
FrameRange differenceOf(const SourceTimeMap& a, const SourceTimeMap& b) noexcept {
    const auto same = [&](std::uint64_t frame) {
        SourceTimePosition x, y;
        (void)a.evaluate(double(frame), x);
        (void)b.evaluate(double(frame), y);
        return x.sourceFrame == y.sourceFrame && x.pitchSemitones == y.pitchSemitones;
    };
    const auto p = a.points(), q = b.points();
    std::size_t i = 0, j = 0;
    std::uint64_t left = 0;
    FrameRange range{never, 0};
    bool equal = same(0);
    if (!equal)
        range = {0, 1};
    // Both are straight between two consecutive nodes of either.
    while (i < p.size() || j < q.size()) {
        const auto x = i < p.size() ? p[i].outputFrame : never,
                   y = j < q.size() ? q[j].outputFrame : never;
        const auto node = std::min(x, y);
        i += x == node;
        j += y == node;
        const auto now = same(node);
        if (!now || !equal) {
            range.first = std::min(range.first, left);
            range.end = node + 1;
        }
        equal = now;
        left = node;
    }
    if (!equal || !same(left + 1048576)) { // Beyond the last node, the end speeds go on.
        range.first = std::min(range.first, left);
        range.end = never;
    }
    return range.first == never ? FrameRange{} : range;
}
} // namespace
Status makeSourcePlan(const SourceShape& shape, std::span<const SourceTimePoint> points,
                      std::span<const std::vector<SourcePitchPoint>> channelPitch,
                      SourcePlan& result) {
    const auto& caps = shape.capabilities;
    if (points.back().sourceFrame > double(shape.resampledFrames))
        return Status::invalid_argument;
    SourcePlan plan;
    auto status =
        plan.map.prepare(points, {1 / caps.maximumDurationRatio, 1 / caps.minimumDurationRatio,
                                  caps.minimumPitch, caps.maximumPitch});
    if (status != Status::ok)
        return status;
    if ((!caps.timeCurves && plan.map.minimumSpeed() != plan.map.maximumSpeed()) ||
        (!caps.pitchCurves && plan.map.variablePitch()))
        return Status::unsupported_format;
    if (!channelPitch.empty()) {
        if (!shape.stretched() || shape.external)
            return Status::unsupported_format;
        if (channelPitch.size() != shape.channels)
            return Status::channel_mismatch;
        plan.pitch.resize(shape.channels);
        for (std::size_t ch = 0; ch < shape.channels; ++ch) {
            status = pitchCurve(channelPitch[ch], plan.pitch[ch]);
            if (status != Status::ok)
                return status;
            const auto within = [&](std::uint64_t frame) {
                SourceTimePosition own;
                (void)plan.pitch[ch].evaluate(double(frame), own);
                const auto sum = own.pitchSemitones + plan.at(frame).pitchSemitones;
                return sum >= caps.minimumPitch && sum <= caps.maximumPitch;
            };
            for (const auto& node : plan.pitch[ch].points())
                if (!within(node.outputFrame))
                    return Status::invalid_argument;
            for (const auto& node : plan.map.points())
                if (!within(node.outputFrame))
                    return Status::invalid_argument;
        }
    }
    auto& policy = plan.policy;
    policy.mode = shape.mode;
    policy.seek = shape.seek;
    policy.tails = shape.tails;
    policy.capabilities = caps;
    policy.controlQuantumFrames = shape.controlQuantum;
    policy.externalProvider = shape.external;
    policy.timelineFrames = plan.frames = plan.map.outputFrames();
    const auto page = double(shape.pageFrames);
    if (shape.stretched()) {
        const auto speed = plan.map.maximumSpeed();
        const auto future = std::ceil(double(shape.outputLatency) * speed);
        const auto needed =
            std::max(std::ceil(page * speed) + 2, double(shape.inputLatency) + future + 2);
        if (!isFinite(needed) || needed > double(largestInput))
            return Status::block_too_large;
        plan.inputFrames = std::size_t(needed);
        policy.primePastFrames = shape.inputLatency;
        policy.primeFutureFrames = std::size_t(future);
        if (shape.tails == SourceTailPolicy::includeAlgorithmTail) {
            const auto tail = std::ceil(double(shape.inputLatency) / plan.map.minimumSpeed()) +
                              double(shape.outputLatency);
            if (!isFinite(tail) || tail > double(largestInput))
                return Status::block_too_large;
            policy.tailFrames = std::uint64_t(tail);
            plan.frames += policy.tailFrames;
        }
        if (plan.frames > 4503599627370495ull - shape.outputLatency)
            return Status::invalid_argument;
    }
    if (shape.repitch()) {
        plan.step = plan.map.maximumSpeed() * double(shape.inputRate) / shape.outputRate;
        const auto needed = std::ceil(page * plan.step) + 514;
        if (!isFinite(needed) || needed > double(largestInput) || plan.step > 768000)
            return Status::block_too_large;
        plan.inputFrames = std::size_t(needed);
        policy.repitchAntiAliasMaximumStep = plan.step;
    }
    result = std::move(plan);
    return Status::ok;
}
FrameRange sourcePlanDifference(const SourceShape& shape, const SourcePlan& a,
                                const SourcePlan& b) noexcept {
    // Another anti-aliasing filter, or channels no longer stretched together, change it all.
    if ((shape.repitch() && a.step != b.step) || a.pitch.empty() != b.pitch.empty())
        return {0, never};
    auto range = differenceOf(a.map, b.map);
    const auto add = [&](FrameRange other) {
        if (other.first >= other.end)
            return;
        range = range.first >= range.end ? other
                                         : FrameRange{std::min(range.first, other.first),
                                                      std::max(range.end, other.end)};
    };
    for (std::size_t ch = 0; ch < a.pitch.size(); ++ch)
        add(differenceOf(a.pitch[ch], b.pitch[ch]));
    if (range.first < range.end && shape.stretched()) {
        // The stretch reads ahead of the frame it plays, and remembers what came before.
        range.first -= std::min<std::uint64_t>(range.first, shape.outputLatency);
        if (range.end != never)
            range.end += shape.inputLatency + shape.outputLatency;
    }
    if (a.frames != b.frames)
        add({std::min(a.frames, b.frames), never});
    return range;
}
template <Sample T> Status measureStretch(SourceShape& shape, SourcePools<T>& pools) noexcept {
#if CYAUDIOCORE_SOURCES_STRETCH
    const StretchKey key{double(shape.outputRate), shape.formant, shape.pageFrames,
                         shape.channels,           shape.cheaper, shape.backend};
    std::unique_ptr<TimeStretch<T>> stretch;
    const auto status = pools.stretches.borrow(key, stretch, [&](TimeStretch<T>& made) {
        const auto r = made.prepare({key.rate, largestInput, key.channels}, key.frames, key.cheaper,
                                    true, key.backend);
        return r == Status::ok ? made.setFormant(key.formant) : r;
    });
    if (status != Status::ok)
        return status;
    shape.inputLatency = stretch->inputLatency();
    shape.outputLatency = stretch->outputLatency();
    pools.stretches.giveBack(key, std::move(stretch));
    return Status::ok;
#else
    (void)shape;
    (void)pools;
    return Status::unsupported_backend;
#endif
}
// Conversions work on pieces of this size, whatever the speed asks for.
template <Sample T> std::size_t SourceEngine<T>::chunk() const noexcept {
    return std::max<std::size_t>(shape_.pageFrames, 1024);
}
template <Sample T> StretchKey SourceEngine<T>::voiceKey(bool perChannel) const noexcept {
    return {double(shape_.outputRate),        shape_.formant, shape_.pageFrames,
            perChannel ? 1 : shape_.channels, shape_.cheaper, shape_.backend};
}
template <Sample T> ConverterKey SourceEngine<T>::rateKey() const noexcept {
    return {double(shape_.outputRate),
            double(shape_.inputRate),
            chunk(),
            shape_.fileChannels,
            64,
            shape_.backend};
}
template <Sample T> void SourceEngine<T>::returnVoices() noexcept {
    for (auto& voice : voices_)
        pools_.stretches.giveBack(voiceKey(perChannel_), std::move(voice));
    voices_.clear();
}
template <Sample T> Status SourceEngine<T>::voices(bool perChannel) noexcept {
#if CYAUDIOCORE_SOURCES_STRETCH
    if (!voices_.empty() && perChannel_ == perChannel)
        return Status::ok;
    returnVoices();
    restart();
    perChannel_ = perChannel;
    const auto key = voiceKey(perChannel);
    try {
        voices_.reserve(perChannel ? shape_.channels : 1);
    } catch (...) {
        return Status::allocation_failed;
    }
    while (voices_.size() < (perChannel ? shape_.channels : 1)) {
        Voice voice;
        const auto status = pools_.stretches.borrow(key, voice, [&](TimeStretch<T>& made) {
            const auto r = made.prepare({key.rate, largestInput, key.channels}, key.frames,
                                        key.cheaper, true, key.backend);
            return r == Status::ok ? made.setFormant(key.formant) : r;
        });
        if (status != Status::ok) {
            returnVoices();
            return status;
        }
        voices_.push_back(std::move(voice));
    }
    return Status::ok;
#else
    (void)perChannel;
    return Status::unsupported_backend;
#endif
}
template <Sample T> std::size_t SourceEngine<T>::bytes(const SourcePlan& plan) const noexcept {
    std::size_t frames = 0;
    if (shape_.repitch())
        return (plan.inputFrames + shape_.pageFrames) * shape_.fileChannels * sizeof(T);
    if (shape_.inputRate != shape_.outputRate)
        frames += std::size_t(double(chunk()) * shape_.inputRate / shape_.outputRate) + 67;
    if (shape_.fileChannels != shape_.channels)
        frames += chunk();
    return (frames * shape_.fileChannels + plan.inputFrames * shape_.channels) * sizeof(T);
}
template <Sample T> Status SourceEngine<T>::open(const SourcePlan& plan) noexcept {
    const auto fit = [](AudioBuffer<T>& buffer, std::size_t channels, std::size_t frames) {
        return buffer.block().frames() >= frames ? Status::ok : buffer.resize(channels, frames);
    };
    auto status = Status::ok;
    if (!open_) {
        status = VectorOps::create(shape_.backend, ops_);
        if (status != Status::ok)
            return status;
        status = reader_.open(shape_.path, largestInput);
        if (status != Status::ok)
            return status;
        const auto& file = *reader_.info();
        if (file.sampleRate != shape_.inputRate || file.channels != shape_.fileChannels ||
            file.frames != shape_.fileFrames) {
            reader_.close();
            return Status::io_error; // Not the file that was prepared.
        }
        open_ = true;
        restart();
        if (shape_.inputRate != shape_.outputRate && !shape_.repitch())
            status = input_.resize(
                shape_.fileChannels,
                std::size_t(std::ceil(double(chunk()) * shape_.inputRate / shape_.outputRate)) +
                    66);
        if (status == Status::ok && shape_.fileChannels != shape_.channels)
            try {
                status = decoded_.resize(shape_.fileChannels, chunk());
                std::vector<double> coefficients(shape_.fileChannels * shape_.channels);
                if (status == Status::ok)
                    status = channelConversion(shape_.fileFormat, shape_.fileChannels,
                                               shape_.format, shape_.channels, coefficients);
                if (status == Status::ok)
                    status =
                        matrix_.prepare({double(shape_.outputRate), chunk(), shape_.fileChannels},
                                        shape_.channels, coefficients, shape_.backend);
            } catch (...) {
                status = Status::allocation_failed;
            }
    }
    if (status == Status::ok && shape_.stretched()) {
        status = fit(stretchInput_, shape_.channels, plan.inputFrames);
        if (status == Status::ok && !provider_)
            status = voices(!plan.pitch.empty());
    }
    if (status == Status::ok && shape_.repitch()) {
        status = fit(repitchInput_, shape_.fileChannels, plan.inputFrames);
        if (status == Status::ok)
            status = fit(repitchOutput_, shape_.fileChannels, shape_.pageFrames);
        try {
            positions_.resize(shape_.pageFrames);
        } catch (...) {
            status = Status::allocation_failed;
        }
    }
    if (status != Status::ok)
        close();
    return status;
}
template <Sample T> void SourceEngine<T>::close() noexcept {
    returnVoices();
    reader_.close();
    for (auto* buffer : {&input_, &decoded_, &stretchInput_, &repitchInput_, &repitchOutput_})
        *buffer = {};
    matrix_ = {};
    positions_ = {};
    restart();
    open_ = false;
}
template <Sample T>
Status SourceEngine<T>::decode(std::uint64_t first, AudioBlock<T> out) noexcept {
    if (shape_.inputRate == shape_.outputRate) {
        std::size_t n = 0;
        const auto result = reader_.read(first, out, n);
        return result == Status::end_of_stream ? Status::ok : result;
    }
    const auto inputRate = shape_.inputRate, outputRate = shape_.outputRate;
    const auto quotient = first / outputRate, remainder = first % outputRate;
    if (quotient > never / inputRate)
        return Status::invalid_argument;
    const auto product = remainder * inputRate;
    const auto base = quotient * inputRate, extra = product / outputRate;
    if (extra > never - base)
        return Status::invalid_argument;
    const auto whole = base + extra;
    const auto fraction = static_cast<double>(product % outputRate) / outputRate;
    constexpr std::size_t left = 31;
    const auto prefix = whole < left ? left - static_cast<std::size_t>(whole) : 0;
    const auto inputFirst = whole < left ? 0 : whole - left;
    auto source = input_.block();
    for (std::size_t ch = 0; ch < source.channels(); ++ch)
        ops_.fill(source.channel(ch), T{});
    std::size_t read = 0;
    const auto result =
        reader_.read(inputFirst, source.subBlock(prefix, source.frames() - prefix), read);
    if (result != Status::ok && result != Status::end_of_stream)
        return result;
    return converter_->process(source, static_cast<double>(left) + fraction, out);
}
template <Sample T>
Status SourceEngine<T>::mapped(std::uint64_t first, AudioBlock<T> out) noexcept {
    for (std::size_t done = 0; done < out.frames();) {
        const auto n = std::min(chunk(), out.frames() - done);
        auto piece = out.subBlock(done, n);
        auto status = Status::ok;
        if (shape_.fileChannels == shape_.channels)
            status = decode(first + done, piece);
        else {
            auto raw = decoded_.block(n);
            status = decode(first + done, raw);
            if (status == Status::ok)
                status = matrix_.process(raw, piece);
        }
        if (status != Status::ok)
            return status;
        done += n;
    }
    return Status::ok;
}
template <Sample T>
Status SourceEngine<T>::repitch(const SourcePlan& plan, std::uint64_t first,
                                AudioBlock<T> out) noexcept {
    const auto ratio = double(shape_.inputRate) / shape_.outputRate;
    const auto start = plan.at(first).sourceFrame * ratio;
    const auto end = plan.at(first + out.frames() - 1).sourceFrame * ratio;
    if (start < 0 || !isFinite(end))
        return Status::invalid_argument;
    constexpr std::size_t left = 255, taps = 512;
    const auto whole = std::uint64_t(std::floor(start));
    const auto prefix = whole < left ? left - std::size_t(whole) : 0;
    const auto inputFirst = whole < left ? 0 : whole - left;
    const auto length = std::size_t(std::ceil(end - double(whole))) + taps + 2;
    if (length > repitchInput_.block().frames())
        return Status::block_too_large;
    auto raw = repitchInput_.block(length);
    for (std::size_t ch = 0; ch < raw.channels(); ++ch)
        ops_.fill(raw.channel(ch), T{});
    std::size_t read = 0;
    auto r = reader_.read(inputFirst, raw.subBlock(prefix, length - prefix), read);
    if (r != Status::ok && r != Status::end_of_stream)
        return r;
    for (std::size_t i = 0; i < out.frames(); ++i)
        positions_[i] = double(left) + plan.at(first + i).sourceFrame * ratio - double(whole);
    auto interpolated = repitchOutput_.block(out.frames());
    r = converter_->processPositions(raw, {positions_.data(), out.frames()}, interpolated);
    if (r != Status::ok)
        return r;
    if (shape_.fileChannels != shape_.channels)
        return matrix_.process(interpolated, out);
    for (std::size_t ch = 0; ch < shape_.channels; ++ch)
        (void)ops_.copy(interpolated.channel(ch), out.channel(ch));
    return Status::ok;
}
template <Sample T>
Status SourceEngine<T>::pitch(const SourcePlan& plan, std::uint64_t frame) noexcept {
    const auto common = plan.at(frame).pitchSemitones;
    for (std::size_t v = 0; v < voices_.size(); ++v) {
        SourceTimePosition own;
        if (perChannel_)
            (void)plan.pitch[v].evaluate(double(frame), own);
        const auto status =
            voices_[v]->setPitchSemitones(common + own.pitchSemitones, shape_.tonalityLimit);
        if (status != Status::ok)
            return status;
    }
    return Status::ok;
}
template <Sample T>
Status SourceEngine<T>::prime(const SourcePlan& plan, std::uint64_t first) noexcept {
    const auto latency = shape_.outputLatency, past = shape_.inputLatency;
    const auto target = std::uint64_t(std::floor(plan.at(first).sourceFrame));
    const auto future = std::uint64_t(std::floor(plan.at(first + latency).sourceFrame)) - target;
    const auto length = past + std::size_t(future);
    const auto prefix = target < past ? past - std::size_t(target) : 0;
    auto history = stretchInput_.block(length);
    for (std::size_t ch = 0; ch < shape_.channels; ++ch)
        ops_.fill(history.channel(ch), T{});
    auto r = Status::ok;
    if (shape_.seek == SourceSeekPolicy::primeHistory)
        r = mapped(target < past ? 0 : target - past, history.subBlock(prefix, length - prefix));
    else if (future)
        r = mapped(target, history.subBlock(past, std::size_t(future)));
    if (r != Status::ok)
        return r;
    if (provider_)
        r = provider_->prime(history, {&plan.map, first, target < past ? 0 : target - past,
                                       shape_.formant, shape_.tonalityLimit, prefix});
    else {
        r = pitch(plan, first);
        for (std::size_t v = 0; r == Status::ok && v < voices_.size(); ++v)
            r = voices_[v]->prime(perChannel_ ? AudioBlock<const T>(AudioBlock<T>(
                                                    history.channelData() + v, 1, history.frames()))
                                              : AudioBlock<const T>(history));
    }
    if (r != Status::ok)
        return r;
    cursor_ = target + future;
    next_ = first;
    return Status::ok;
}
template <Sample T>
Status SourceEngine<T>::render(const SourcePlan& plan, std::uint64_t first,
                               AudioBlock<T> out) noexcept {
    // Held for this call only: the sources of a service share a few converters.
    struct Held {
        SourceEngine& engine;
        ConverterKey key;
        ~Held() {
            engine.pools_.converters.giveBack(key, std::move(engine.converter_));
        }
    } held{*this, shape_.repitch() ? repitchKey(shape_, plan) : rateKey()};
    if (shape_.repitch() || shape_.inputRate != shape_.outputRate) {
        const auto status = pools_.converter(held.key, converter_);
        if (status != Status::ok)
            return status;
    }
    if (shape_.repitch())
        return repitch(plan, first, out);
    if (!shape_.stretched())
        return mapped(first, out);
    if (next_ != first) {
        const auto r = prime(plan, first);
        if (r != Status::ok)
            return r;
    }
    for (std::size_t offset = 0; offset < out.frames();) {
        const auto frames = std::min(shape_.controlQuantum, out.frames() - offset);
        const auto outputFirst = first + offset;
        const auto end = std::uint64_t(
            std::floor(plan.at(outputFirst + shape_.outputLatency + frames).sourceFrame));
        if (end < cursor_ || end - cursor_ > stretchInput_.block().frames())
            return Status::block_too_large;
        auto in = stretchInput_.block(std::size_t(end - cursor_));
        auto r = mapped(cursor_, in);
        if (r != Status::ok)
            return r;
        const auto piece = out.subBlock(offset, frames);
        if (provider_)
            r = provider_->process(
                in, piece, {&plan.map, outputFirst, cursor_, shape_.formant, shape_.tonalityLimit});
        else {
            r = pitch(plan, outputFirst);
            for (std::size_t v = 0; r == Status::ok && v < voices_.size(); ++v) {
                if (!perChannel_) {
                    r = voices_[v]->process(in, piece);
                    continue;
                }
                T* const sound = piece.channel(v).data();
                r = voices_[v]->process(
                    AudioBlock<const T>(AudioBlock<T>(in.channelData() + v, 1, in.frames())),
                    AudioBlock<T>(&sound, 1, frames));
            }
        }
        if (r != Status::ok)
            return r;
        cursor_ = end;
        offset += frames;
        next_ = outputFirst + frames;
    }
    return Status::ok;
}
template class SourceEngine<float>;
template class SourceEngine<double>;
template Status measureStretch<float>(SourceShape&, SourcePools<float>&) noexcept;
template Status measureStretch<double>(SourceShape&, SourcePools<double>&) noexcept;
} // namespace cyaudio::detail
