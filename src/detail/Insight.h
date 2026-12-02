#pragma once
// Private instrumentation. The application owns the session, frames and collection.
// Sites use immutable static metadata; never build dynamic names on the audio thread.
// OFF needs neither upstream headers nor a runtime, and evaluates no arguments.
#if defined(CYAUDIOCORE_ENABLE_INSIGHT) && CYAUDIOCORE_ENABLE_INSIGHT
#include <CyInsightLib/Macros.hpp>
#if !CYINSIGHTLIB_ENABLED
#error "CYAUDIOCORE_ENABLE_INSIGHT requires an enabled CyInsightLib package"
#endif
#define CYAUDIO_INSIGHT_SCOPE(name) CYI_SCOPE(name)
#define CYAUDIO_INSIGHT_COUNTER_DEFINE(id, name, unit) CYI_COUNTER_DEFINE(id, name, unit)
#define CYAUDIO_INSIGHT_COUNTER_ADD(id, value) CYI_COUNTER_ADD(id, value)
#else
#define CYAUDIO_INSIGHT_SCOPE(...) ((void)0)
#define CYAUDIO_INSIGHT_COUNTER_DEFINE(...) static_assert(true, "")
#define CYAUDIO_INSIGHT_COUNTER_ADD(...) ((void)0)
#endif
