#include "cyaudio/plugins/ProcessEvents.h"
#include "detail/Insight.h"
#include <limits>
namespace cyaudio {
namespace {
void keep(Status& result, Status status) noexcept {
    if (status != Status::ok && (result == Status::ok || result == Status::unsupported_format))
        result = status;
}
static_assert(static_cast<int>(PluginEventKind::parameterModulation) -
                  static_cast<int>(PluginEventKind::noteOn) ==
              static_cast<int>(ProcessEventKind::parameterModulation) -
                  static_cast<int>(ProcessEventKind::noteOn));
bool identified(ProcessEventKind kind) noexcept {
    return kind >= ProcessEventKind::noteOn && kind <= ProcessEventKind::parameterModulation;
}
bool identified(PluginEventKind kind) noexcept {
    return kind >= PluginEventKind::noteOn && kind <= PluginEventKind::parameterModulation;
}
constexpr int kindOffset =
    static_cast<int>(ProcessEventKind::noteOn) - static_cast<int>(PluginEventKind::noteOn);
} // namespace
Status toPluginEvents(std::span<const ProcessEvent> events,
                      std::span<const ProcessSegment> timeline, PluginEventBuffer& output,
                      std::int16_t notePort) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.toPluginEvents");
    if (notePort < 0)
        return Status::invalid_argument;
    auto result = Status::ok;
    std::size_t segment = 1;
    const auto transports = [&](std::uint32_t last) noexcept {
        for (; segment < timeline.size() && timeline[segment].frame <= last; ++segment) {
            PluginEvent e;
            e.kind = PluginEventKind::transport;
            e.frame = timeline[segment].frame;
            e.time = timeline[segment].transport;
            keep(result, output.add(e));
        }
    };
    for (const auto& in : events) {
        transports(in.frame);
        PluginEvent e;
        e.frame = in.frame;
        e.port = notePort;
        if (in.kind == ProcessEventKind::midi1) {
            e.kind = PluginEventKind::midi1;
            e.bytes = in.midi.bytes();
        } else if (in.kind == ProcessEventKind::sysex) {
            e.kind = PluginEventKind::sysex;
            e.bytes = in.sysex;
        } else if (in.kind == ProcessEventKind::ump) {
            e.kind = PluginEventKind::ump;
            e.packet = in.packet;
        } else if (identified(in.kind) && !in.group) {
            e.kind = static_cast<PluginEventKind>(static_cast<int>(in.kind) - kindOffset);
            e.channel = static_cast<std::int16_t>(in.channel - 1);
            e.key = in.key;
            e.noteId = in.noteId;
            e.id = in.id;
            e.value = in.value;
            // A parameter that names no note is global.
            if (in.kind >= ProcessEventKind::parameterValue && !in.channel && in.key < 0 &&
                in.noteId < 0)
                e.port = -1;
        } else {
            keep(result, Status::unsupported_format);
            continue;
        }
        keep(result, output.add(e));
    }
    transports(std::numeric_limits<std::uint32_t>::max());
    return result;
}
Status fromPluginEvents(const PluginEventBuffer& events, EventSource source,
                        ProcessEventBuffer& output, std::int16_t notePort) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.fromPluginEvents");
    auto result = Status::ok;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& in = *events.event(i);
        if (notePort >= 0 && in.port >= 0 && in.port != notePort)
            continue;
        ProcessEvent e;
        if (in.kind == PluginEventKind::midi1 || in.kind == PluginEventKind::sysex)
            e = midiEvent(in.frame, source, in.bytes);
        else if (in.kind == PluginEventKind::ump)
            e = umpEvent(in.frame, source, in.packet);
        else if (identified(in.kind)) {
            e.kind = static_cast<ProcessEventKind>(static_cast<int>(in.kind) + kindOffset);
            e.frame = in.frame;
            e.source = source;
            e.channel = static_cast<std::uint8_t>(in.channel + 1);
            e.key = in.key;
            e.noteId = in.noteId;
            e.id = in.id;
            e.value = in.value;
        } else {
            keep(result, Status::unsupported_format);
            continue;
        }
        keep(result, output.add(e));
    }
    return result;
}
} // namespace cyaudio
