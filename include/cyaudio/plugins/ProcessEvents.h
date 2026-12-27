#pragma once
#include "cyaudio/midi/ProcessEvent.h"
#include "cyaudio/plugins/Plugin.h"
#include "cyaudio/sources/ProcessTimeline.h"
namespace cyaudio {
// Bridge between the events of in-process modules and those of a plug-in. Both functions append
// in frame order, neither allocates, and both go on after an event they cannot carry; the first
// failure is returned at the end, a full buffer before anything else. Give the destination at
// least the capacity of the source: a release that finds it full is lost.
//
// Channels 1..16 become 0..15 and an unspecified channel becomes the wildcard -1. Every segment
// of the timeline after the first becomes a transport event, before the events of its frame; pass
// the first one through PluginProcess::transport. unsupported_format: control, sourceReleased,
// and note kinds of a UMP group other than 0, which plug-in notes cannot express. Plug-in events
// have no ramp: the parameter gets its final value at the frame of the event. A host that wants a
// slope cuts it into several events beforehand.
Status toPluginEvents(std::span<const ProcessEvent>, std::span<const ProcessSegment> timeline,
                      PluginEventBuffer&, std::int16_t notePort = 0) noexcept;
// source identifies the plug-in, one of its note ports when notePort is not -1 (the events of
// the others are then left out). unsupported_format: gestures and transport.
Status fromPluginEvents(const PluginEventBuffer&, EventSource source, ProcessEventBuffer&,
                        std::int16_t notePort = -1) noexcept;
} // namespace cyaudio
