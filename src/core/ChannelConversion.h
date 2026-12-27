#pragma once
// Private: the gains that take a sound to an output with another channel count. Control threads.
#include "cyaudio/core/AudioPort.h"
#include "cyaudio/core/DspTypes.h"
#include <span>
namespace cyaudio::detail {
[[nodiscard]] constexpr bool fits(ChannelFormat format, std::size_t channels) noexcept {
    return AudioPort{0, channels, format}.valid();
}
// Between two named formats, every speaker keeps being heard. With discrete, a channel only has a
// number: it goes to the output of the same number. The formats must fit the counts.
[[nodiscard]] inline Status channelConversion(ChannelFormat from, std::size_t inputs,
                                              ChannelFormat to, std::size_t outputs,
                                              std::span<double> coefficients) noexcept {
    if (from != ChannelFormat::discrete && to != ChannelFormat::discrete) {
        // By name: the Speaker enumerations of the two libraries have different numbers.
        const auto* source = cydsp::findLayout(channelFormatInfo(from).name);
        const auto* target = cydsp::findLayout(channelFormatInfo(to).name);
        return source && target ? cydsp::layoutMatrix(*source, *target, coefficients)
                                : Status::unsupported_format;
    }
    return defaultChannelMatrix(inputs, outputs, coefficients);
}
} // namespace cyaudio::detail
