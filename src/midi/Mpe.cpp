#include "cyaudio/core/DspTypes.h"
#include "cyaudio/midi/Mpe.h"
#include <algorithm>
#include <bit>
namespace cyaudio {
void MidiParameterParser::reset() noexcept {
    channels_.fill(State{});
}
void MidiParameterParser::reset(unsigned channel) noexcept {
    if (channel >= 1 && channel <= 16)
        channels_[channel - 1] = {};
}
bool MidiParameterParser::process(MidiMessageView m, MidiParameter& result) noexcept {
    if (!m.valid() || !m.channel() || (m.bytes()[0] & 0xf0) != 0xb0)
        return false;
    auto& s = channels_[m.channel() - 1];
    const auto cc = m.bytes()[1], value = m.bytes()[2];
    if (cc == 101 || cc == 100 || cc == 99 || cc == 98) {
        const bool reg = cc >= 100;
        if (s.registered != reg) {
            s = State{};
            s.registered = reg;
        }
        auto& selected = cc == 101 || cc == 99 ? s.msb : s.lsb;
        // A different parameter starts from a clean value; re-sending the current selection
        // keeps it, so increment/decrement still accumulate.
        if (selected != value)
            s.dataMsb = s.dataLsb = 0;
        selected = value;
        return false;
    }
    if (s.msb == 127 && s.lsb == 127)
        return false;
    if (cc == 6) {
        // Data Entry MSB restarts the value: an LSB left from an earlier entry is not part of it.
        s.dataMsb = value;
        s.dataLsb = 0;
    } else if (cc == 38)
        s.dataLsb = value;
    else if (cc == 96 || cc == 97) {
        auto v = (s.dataMsb << 7) | s.dataLsb;
        if (cc == 96)
            v = std::min(v + 1, 16383u);
        else if (v)
            --v;
        s.dataMsb = v >> 7;
        s.dataLsb = v & 127;
    } else
        return false;
    result = {m.channel(), (s.msb << 7) | s.lsb, (s.dataMsb << 7) | s.dataLsb, s.registered};
    return true;
}
MpeInstrument::MpeInstrument() noexcept {
    reset();
}
void MpeInstrument::resetChannel(unsigned index) noexcept {
    notes_[index].fill(MpeNote{});
    sostenuto_[index].fill(0);
    active_[index].fill(0);
    channels_[index] = {};
    channels_[index].range = master(index + 1) < 0 ? 2 : 48;
    parameters_.reset(index + 1);
}
void MpeInstrument::reset() noexcept {
    for (unsigned ch = 0; ch < 16; ++ch)
        resetChannel(ch);
    serial_ = 0;
}
Status MpeInstrument::setZones(unsigned lower, unsigned upper) noexcept {
    if (lower > 15 || upper > 15 || (lower && upper && lower + upper > 14))
        return Status::invalid_argument;
    for (const auto& ch : active_)
        if (ch[0] || ch[1])
            return Status::transition_in_progress;
    lower_ = lower;
    upper_ = upper;
    reset();
    return Status::ok;
}
int MpeInstrument::master(unsigned ch) const noexcept {
    if (lower_ && ch >= 2 && ch <= lower_ + 1)
        return 0;
    if (upper_ && ch >= 16 - upper_ && ch <= 15)
        return 15;
    return -1;
}
const MpeNote* MpeInstrument::note(unsigned ch, unsigned key) const noexcept {
    return ch >= 1 && ch <= 16 && key < 128 && notes_[ch - 1][key].active ? &notes_[ch - 1][key]
                                                                          : nullptr;
}
void MpeInstrument::expression(unsigned channel, std::uint32_t frame, MpeCallback callback,
                               void* context, bool updateChannelPressure) noexcept {
    for (unsigned ch = 0; ch < 16; ++ch) {
        const auto masterIndex = master(ch + 1);
        if (ch != channel && masterIndex != static_cast<int>(channel))
            continue;
        for (unsigned word = 0; word < 2; ++word)
            for (auto bits = active_[ch][word]; bits; bits &= bits - 1) {
                auto& n = notes_[ch][word * 64 + static_cast<unsigned>(std::countr_zero(bits))];
                n.pitchSemitones = channels_[ch].bend * channels_[ch].range;
                if (updateChannelPressure && ch == channel)
                    n.pressure = channels_[ch].pressure;
                n.timbre = channels_[ch].timbre;
                n.masterPressure = 0;
                if (masterIndex >= 0) {
                    n.pitchSemitones += channels_[static_cast<unsigned>(masterIndex)].bend *
                                        channels_[static_cast<unsigned>(masterIndex)].range;
                    n.masterPressure = channels_[static_cast<unsigned>(masterIndex)].pressure;
                }
                callback(context, MpeChange::expression, n, frame);
            }
    }
}
void MpeInstrument::release(unsigned channel, bool force, std::uint32_t frame, MpeCallback callback,
                            void* context) noexcept {
    for (unsigned ch = 0; ch < 16; ++ch) {
        const int m = master(ch + 1);
        if (ch != channel && m != static_cast<int>(channel))
            continue;
        const bool pedal =
            channels_[ch].sustain || (m >= 0 && channels_[static_cast<unsigned>(m)].sustain);
        for (unsigned word = 0; word < 2; ++word)
            for (auto bits = active_[ch][word]; bits; bits &= bits - 1) {
                const auto key = word * 64 + static_cast<unsigned>(std::countr_zero(bits));
                auto& n = notes_[ch][key];
                const bool sostenuto = sostenuto_[ch][key] != 0;
                if (force || (!n.keyDown && !pedal && !sostenuto)) {
                    n.active = false;
                    active_[ch][word] &= ~(std::uint64_t{1} << (key & 63));
                    callback(context, force ? MpeChange::allSoundOff : MpeChange::noteOff, n,
                             frame);
                }
            }
    }
}
Status MpeInstrument::process(MidiMessageView message, std::uint32_t frame, MpeCallback callback,
                              void* context) noexcept {
    if (!callback || !message.valid())
        return Status::invalid_argument;
    const auto c = message.channel();
    if (!c)
        return Status::ok;
    const auto ch = c - 1;
    auto& channel = channels_[ch];
    const auto data = message.bytes();
    MidiParameter parameter;
    if (parameters_.process(message, parameter) && parameter.registered) {
        if (parameter.number == 0) {
            const auto range = std::min(96.0, static_cast<double>(parameter.value >> 7) +
                                                  static_cast<double>(parameter.value & 127) / 100);
            const auto zone = master(c);
            if (zone < 0) {
                channel.range = range; // Manager channel, or a channel outside every zone.
                expression(ch, frame, callback, context);
            } else {
                // MPE: Pitch Bend Sensitivity received on any member channel sets the
                // per-note range of every member channel of that zone.
                for (unsigned member = 0; member < 16; ++member)
                    if (master(member + 1) == zone) {
                        channels_[member].range = range;
                        expression(member, frame, callback, context);
                    }
            }
        } else if (parameter.number == 6 && (c == 1 || c == 16)) {
            const auto members = std::min(15u, parameter.value >> 7);
            // The manager and the members of this zone, before and after. A channel taken from
            // the other zone enters this one; those the other zone keeps are left alone.
            std::array<bool, 16> affected{};
            const auto mark = [&]() noexcept {
                for (unsigned i = 0; i < 16; ++i)
                    affected[i] = affected[i] || i == ch || master(i + 1) == static_cast<int>(ch);
            };
            mark();
            if (c == 1) {
                lower_ = members;
                if (lower_ && upper_ && lower_ + upper_ > 14)
                    upper_ = lower_ >= 14 ? 0 : 14 - lower_;
            } else {
                upper_ = members;
                if (lower_ && upper_ && lower_ + upper_ > 14)
                    lower_ = upper_ >= 14 ? 0 : 14 - upper_;
            }
            mark();
            for (unsigned i = 0; i < 16; ++i)
                if (affected[i]) {
                    release(i, true, frame, callback, context);
                    resetChannel(i);
                }
        }
    }
    const auto status = data[0] & 0xf0;
    if (message.noteOn()) {
        auto& n = notes_[ch][message.note()];
        if (n.active) {
            n.active = false;
            callback(context, MpeChange::allSoundOff, n, frame);
        }
        active_[ch][message.note() >> 6] |= std::uint64_t{1} << (message.note() & 63);
        sostenuto_[ch][message.note()] = 0;
        n = {++serial_,
             c,
             message.note(),
             static_cast<double>(data[2]) / 127,
             0,
             channel.bend * channel.range,
             channel.pressure,
             channel.timbre,
             0,
             true,
             true};
        const auto m = master(c);
        if (m >= 0) {
            n.pitchSemitones += channels_[static_cast<unsigned>(m)].bend *
                                channels_[static_cast<unsigned>(m)].range;
            n.masterPressure = channels_[static_cast<unsigned>(m)].pressure;
        }
        callback(context, MpeChange::noteOn, n, frame);
    } else if (message.noteOff()) {
        auto& n = notes_[ch][message.note()];
        if (n.active) {
            n.keyDown = false;
            n.releaseVelocity = static_cast<double>(data[2]) / 127;
            release(ch, false, frame, callback, context);
        }
    } else if (status == 0xe0) {
        const auto value = unsigned(data[1]) | (unsigned(data[2]) << 7);
        channel.bend = value < 8192 ? (static_cast<double>(value) - 8192) / 8192
                                    : (static_cast<double>(value) - 8192) / 8191;
        expression(ch, frame, callback, context);
    } else if (status == 0xd0) {
        channel.pressure = static_cast<double>(data[1]) / 127;
        expression(ch, frame, callback, context, true);
    } else if (status == 0xa0) {
        auto& n = notes_[ch][data[1]];
        if (n.active) {
            n.pressure = static_cast<double>(data[2]) / 127;
            callback(context, MpeChange::expression, n, frame);
        }
    } else if (status == 0xb0) {
        const auto cc = data[1], v = data[2];
        if (cc == 74) {
            channel.timbre = static_cast<double>(v) / 127;
            expression(ch, frame, callback, context);
        } else if (cc == 64) {
            channel.sustain = v >= 64;
            release(ch, false, frame, callback, context);
        } else if (cc == 66) {
            const auto bit = static_cast<std::uint16_t>(1u << ch);
            if (v >= 64 && !channel.sostenuto)
                for (unsigned i = 0; i < 16; ++i)
                    if (i == ch || master(i + 1) == static_cast<int>(ch))
                        for (unsigned key = 0; key < 128; ++key)
                            if (notes_[i][key].keyDown)
                                sostenuto_[i][key] |= bit;
            if (v < 64)
                for (auto& row : sostenuto_)
                    for (auto& held : row)
                        held &= static_cast<std::uint16_t>(~bit);
            channel.sostenuto = v >= 64;
            release(ch, false, frame, callback, context);
        } else if (cc == 120)
            release(ch, true, frame, callback, context);
        else if (cc == 123) {
            for (unsigned i = 0; i < 16; ++i)
                if (i == ch || master(i + 1) == static_cast<int>(ch))
                    for (auto& n : notes_[i])
                        n.keyDown = false;
            release(ch, false, frame, callback, context);
        } else if (cc == 121) {
            channel.bend = channel.pressure = 0;
            channel.timbre = .5;
            channel.sustain = channel.sostenuto = false;
            for (auto& row : sostenuto_)
                for (auto& held : row)
                    held &= static_cast<std::uint16_t>(~(1u << ch));
            release(ch, false, frame, callback, context);
            expression(ch, frame, callback, context, true);
        }
    }
    return Status::ok;
}
} // namespace cyaudio
