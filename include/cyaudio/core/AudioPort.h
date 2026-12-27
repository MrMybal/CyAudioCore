#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
namespace cyaudio {
enum class Speaker : std::uint8_t {
    mono,
    left,
    right,
    centre,
    lowFrequency,
    leftBack,
    rightBack,
    leftSurround,
    rightSurround
};
// The names and the channel order are those of CyDSP and CyAL. discrete: channels that have no
// position, such as six separate signals.
enum class ChannelFormat : std::uint8_t {
    discrete,
    mono,
    stereo,
    lcr,
    quad,
    surround50,
    surround51,
    surround70,
    surround71
};
struct ChannelFormatInfo {
    std::string_view name;
    std::size_t channels = 0; // 0 for discrete: the port gives the count.
    std::array<Speaker, 8> speakers{};
    // In channel order; empty for discrete.
    [[nodiscard]] constexpr std::span<const Speaker> order() const noexcept {
        return {speakers.data(), channels};
    }
};
namespace detail {
inline constexpr std::array<ChannelFormatInfo, 9> channelFormats = [] {
    using enum Speaker;
    return std::array<ChannelFormatInfo, 9>{{
        {"discrete", 0, {}},
        {"mono", 1, {mono}},
        {"stereo", 2, {left, right}},
        {"lcr", 3, {left, right, centre}},
        {"quad", 4, {left, right, leftSurround, rightSurround}},
        {"5.0", 5, {left, right, centre, leftSurround, rightSurround}},
        {"5.1", 6, {left, right, centre, lowFrequency, leftSurround, rightSurround}},
        {"7.0", 7, {left, right, centre, leftBack, rightBack, leftSurround, rightSurround}},
        {"7.1",
         8,
         {left, right, centre, lowFrequency, leftBack, rightBack, leftSurround, rightSurround}},
    }};
}();
} // namespace detail
[[nodiscard]] constexpr const ChannelFormatInfo& channelFormatInfo(ChannelFormat f) noexcept {
    const auto index = static_cast<std::size_t>(f);
    return detail::channelFormats[index < detail::channelFormats.size() ? index : 0];
}
// The format taken when only a channel count is known: 1 mono, 2 stereo, 3 lcr, 4 quad, 5 "5.0",
// 6 "5.1", 7 "7.0", 8 "7.1", discrete otherwise. A count cannot tell a 5.1 from six separate
// signals, nor a 7.0 from a 6.1: name the format, or discrete, wherever it is known.
[[nodiscard]] constexpr ChannelFormat channelFormatFor(std::size_t channels) noexcept {
    for (std::size_t i = 1; i < detail::channelFormats.size(); ++i)
        if (detail::channelFormats[i].channels == channels)
            return static_cast<ChannelFormat>(i);
    return ChannelFormat::discrete;
}
// False, and format unchanged, for an unknown name.
[[nodiscard]] constexpr bool parseChannelFormat(std::string_view name,
                                                ChannelFormat& format) noexcept {
    for (std::size_t i = 0; i < detail::channelFormats.size(); ++i)
        if (detail::channelFormats[i].name == name) {
            format = static_cast<ChannelFormat>(i);
            return true;
        }
    return false;
}
// One audio input or output of a module. The id names it whatever its place in the list.
struct AudioPort {
    std::uint32_t id = 0;
    std::size_t channels = 2;
    ChannelFormat format = ChannelFormat::stereo;
    [[nodiscard]] static constexpr AudioPort named(std::uint32_t id, ChannelFormat f) noexcept {
        return {id, channelFormatInfo(f).channels, f};
    }
    [[nodiscard]] static constexpr AudioPort discrete(std::uint32_t id, std::size_t n) noexcept {
        return {id, n, ChannelFormat::discrete};
    }
    // At least one channel, and the count of the format when it has a name.
    [[nodiscard]] constexpr bool valid() const noexcept {
        return channels && static_cast<std::size_t>(format) < detail::channelFormats.size() &&
               (format == ChannelFormat::discrete ||
                channels == channelFormatInfo(format).channels);
    }
    friend constexpr bool operator==(const AudioPort&, const AudioPort&) = default;
};
} // namespace cyaudio
