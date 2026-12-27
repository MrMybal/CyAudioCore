# CyAudioCore 0.2.1

IN DEVELOPMENT. Source only, no binary release.

CyAudioCore provides audio services and uses the public CyDSP API for numerical processing. Existing persistent formats are preserved. See [architecture](docs/Architecture.md) and [validation](docs/Validation.md).

## Unreleased

- When a file worker falls behind, `ReadAheadSource` can still start a clip from its in-memory cue. If `rest()` returns `update_queue_full`, retry it later to let the worker close the file. On Linux, `StreamService::start` reserves space for file descriptors up to the process limit to reduce stalls during playback.

- Several audio ports: a `ProcessModule` announces its inputs and outputs, each with an id and a channel format. The host tells it which inputs are connected and silent, and keeps two versions of different latency aligned while they fade. **Breaking:** `ProcessView::input` and `output` become `inputs[i].audio` and `outputs[i].audio`, a module must announce its ports, and `ProcessModuleHost::prepare` takes `ProcessModuleOptions`. [Guide](docs/LiveServices.fr.md#effets-à-plusieurs-ports-audio)
- `ProcessEvent` has a new last member, `ramp`, the duration of a parameter ramp: rebuild Core and its consumers together. `CyAudioCore::Core` now needs the system thread library.
- Shared threads: `RenderCrew` shares the tasks of an audio block between a few threads, and `StreamService` reads and writes any number of files with a few threads. Without them, each source and recorder still has its own thread. [Guide, limits and measurements](docs/SharedServices.fr.md)
- `ReadAheadSource`: `setTimeMap` replaces the time map during playback, `cue` keeps the beginning of a clip in memory, `preload` opens it ahead of time and `rest` closes it. `info().frames` follows the last map.
- Channel formats: a sound converted to another channel count keeps all its speakers. A 5.1 file read in stereo loses neither its center nor its surrounds. `ReadAheadOptions`, `ImpulseLoadOptions` and `Synthesizer::setSample` take the formats, and `channelFormatFor` deduces them from a channel count. Impulse responses deduce nothing. **Sound changes**: files and samples with 3 to 8 channels that are converted, and mono sent to 3 channels or more, now heard on the left and right only. Mono and stereo are unchanged; `discrete` restores the previous result. Rebuild consumers. [Rule and limits](docs/DawIntegration.md#background-playback-and-assets)
- Channel order: Ogg Vorbis files with 3 channels or more, and CAF, AIFF and AIFC files whose Apple channel layout announces another order, are now read and written like a WAV file (left, right, center, LFE, backs, sides). Ogg Vorbis files with 3 channels or 5 and more that earlier versions wrote carry a wrong order: export them again from their source. Delete the PCM proxies and waveform files made from such Ogg, CAF or AIFF files.
- Ogg Vorbis files: a short file, whose sound fits in one Ogg page, could not be read from most positions and returned `io_error`.
- `beats` and `texture` are now built-in modes of `ReadAheadSource`, with CyDSP 0.7 or later. They follow speed and pitch curves, and `setTimeMap` during playback. With CyDSP 0.6, `sourceStretchCapabilities` announces them as unavailable. `makeClipStretch` gives the same processor to a host with its own reader. [Guide](docs/DawIntegration.md#integration-report-remediation)
- `SourceStretchProcessor` has two new virtual methods, `inputLookahead` and `reset`, with a default: rebuild Core and its consumers together. Existing source code compiles unchanged.
- `VirtualAudioIo` connects devices with independent clocks to virtual channels. Links can change during playback. If the clock device disconnects, another running device takes over after the loss timeout. A short gap is possible with the default buffer reserve. [Clock selection and routing](https://mrmybal.github.io/CyAudioCore/#/en/audio/virtual)
- Live playing: `CyAudioCore::Core` alone now takes notes and controls from input ports to sound. Typed events keep their port, connection, group, channel, precision and note identity; a router releases the notes really played, on the destination that played them; commands and feedback cross threads without echo or loop. [Guide, limits and measurements](docs/LiveServices.fr.md)
- Hot replacement: event rules, effects and voice programs prepared off the audio thread can be swapped at a block boundary while notes sound. A refused version leaves the current one playing. `Synthesizer::setRenderer` keeps refusing a change while voices are active.
- Synthesizer: voice renderers may be stereo, and `processEvents` accepts typed events. Existing mono renderers give the same samples.
- `SynthVoiceRenderer` and `SynthVoiceInfo` have a new last member, so rebuild Core and its consumers together. Existing source code compiles unchanged. `PluginTransport` moves to `cyaudio/core/Transport.h`, still included by `Plugin.h`.
- **Breaking:** CyDSP 0.3, 0.4 and 0.5 are no longer accepted, because named channel formats need the layouts of CyDSP 0.6. CMake looks for an installed 0.7, then 0.6. `CYAUDIOCORE_CYDSP_SERIES` changes that order and `CyDSP_DIR` always wins. An installed Core still requires the exact CyDSP version it was built with. [Verified versions](docs/LiveServices.fr.md#compatibilité-avec-cydsp)
- The reference build uses CyDSP 0.7.0 at revision `1506065`, not yet published on 27 December 2026. Rebuild CyDSP, Core and their consumers together. [Package validation](docs/CyDSPCurrent.fr.md)
- FLAC files: reading after a seek returned the block that follows the requested one, up to one block (about 0.1 s) late. `AudioFileReader::read` now returns the requested frames from any position.
- FLAC files: a seek into the last block, a file without a stored length and a truncated file could make the reader loop forever. The end of the file is now reported; missing data is an `io_error`, and the rest of the file stays readable.
- Security: the libFLAC 1.3.1 copy embedded by CHOC gets the bounds check of libFLAC 1.3.4 for CVE-2020-0499 (a read of 4 bytes past a heap buffer). [Local corrections and provenance](docs/Licensing.md#local-corrections-to-chocs-flac-and-ogg-headers)
- Files: three crashes are fixed. Creating a FLAC file with a layout libFLAC refuses (more than eight channels, some sample rates) returns `unsupported_format` and leaves the destination untouched; a FLAC frame with fewer channels than its header announces gives `io_error`; chained Ogg Vorbis streams may change their channel count.
- FLAC files: a write that fails, on a full disk for example, no longer ends the program while the file is being closed. It happened on Linux after any failed write, and on every system when the stream refused to go back to the header. `AudioFileWriter` returns `io_error` and leaves the destination untouched. Opening a WAV, AIFF, AIFC, CAF or FLAC file on a stream that cannot take its header also returns `io_error`, no longer `unsupported_format`.
- Ogg Vorbis files (Linux): a write that fails no longer leaks the memory of the encoder.
- Files (Windows): reading backwards in an AAC or WMA file no longer blocks forever from time to time, a defect of Media Foundation's in-place seek. The reader, also used for M4A, now starts again with a new decoder on the file it already holds open; the decoded samples are unchanged, and each backward read takes about 1 ms more.
- Sources: a file played in a loop through `ReadAheadSource` no longer has a gap at each wrap. This adds the virtual method `AudioSource::setLoop(first, end)`, changing the source ABI: rebuild precompiled source implementations and all consumers. [Contract](docs/DawIntegration.md#background-playback-and-assets)
- Isolated plugins: `pumpMainThread` no longer waits for the worker's main thread. A plugin that keeps it busy with a modal menu or a file dialog is no longer terminated, and a pump no longer costs about 13 ms per instance. Explicit control calls still wait up to `controlTimeoutMs`. The worker protocol becomes version 5: rebuild the library and its workers together.
- Isolated plugins: editor calls no longer discard the audio block in flight, `reset` on a format without a real-time reset returns `unsupported_format` at once instead of silencing the next blocks, and control waits leave `WM_QUIT` to the application.
- Synthesizer: pedal and channel mode messages no longer restart the release of a MIDI 2 voice; a key struck again while it still sounds takes over with the steal fade instead of a click; the voice of a sample without a loop is freed at the end of the sample.
- MIDI: Reset All Controllers follows RP-015 and keeps volume, pan, bank, sound controllers and effect depths. An MPE Configuration Message ends the notes and resets the state of its own zone only. MIDI files with chunks of unknown types are read.

## Changes in 0.2.1

- Update the reference dependency to CyDSP 0.4.7 and the optional tracing runtime to published CyInsightLib 0.1.1. Rebuild instrumented modules with matching runtime headers and archives. [Integration and validation](docs/CyInsightIntegration.md)
- Validate trace format 1.1, scope-error diagnostics and audio tasks that resume on another thread. Installed-package validation checks the actual dependency versions and selects the current installation explicitly.
- Serve the bilingual manual from `main` under `docs/`, using the same generated reader as the offline package.

## Changes in 0.2.0

- This minor version adds the virtual method `AudioSource::skipUnderrun(nextFrame)`, changing the source ABI. When the transport advances through an underrun, it calls this method so `ReadAheadSource` can refill the cache at the new playback position and resume audio. Existing source implementations can use the default empty method. Rebuild precompiled source implementations and all consumers with the 0.2.0 headers and archives. [Read-ahead and transport contract](docs/DawIntegration.md#background-playback-and-assets)
- CyDSP 0.4.6 was the reference dependency for this release. It fixes reverse grain playback in `SourceBatch` and bypass mixing in `MultiBusGraph`. [Dependency history](docs/CyDSPCurrent.fr.md)
- When an isolated plugin fills its MIDI output buffer, the host keeps the audio block and reports dropped events. Rejecting an invalid device configuration keeps the current stream running. Editing PCM proxies preserve the source’s exact sample rate, including fractional rates, when reopened.
- Impulse response loading reuses the decoded buffer when the channel count already matches. Flushing an inactive plugin sizes the input buffer to the request and reuses the worker’s output buffer across calls.

## Earlier changes

- CyDSP 0.4.5 compatibility: explicit HRTF common-delay removal and direct/FFT rendering through the transport and graph; matching installed archives, headers and workers. Support for installed 0.4 packages and exact static dependency version checks remains in place. See the [current integration](docs/CyDSPCurrent.fr.md).
- CyDSP 0.3.2 compatibility: rebuilt archives and exact-version installed-package validation; convolution composition through transport and graph callbacks with variable blocks and aliased buffers. See the [current dependency](docs/CyDSPCurrent.fr.md).

- Public plugin providers isolate every instance and scan; portable CLAP controls and preset discovery use IPC, with optional same-cycle scheduling and a dedicated worker executable. See [configuration and usage](docs/PluginIsolation.fr.md).

- CLAP becomes the primary format: stable 1.2.10 extension controls, port configurations, polyphonic modulation, presets, metadata and application services; see the [contract and boundaries](docs/Clap.fr.md).

- Requires CyDSP 0.3.0. The synthesizer renders envelopes and sampler voices through the CyDSP block forms `Adsr::process` and `SampleData::render`, with unchanged output; see [measurements](docs/Measurements.md).
- Sources: `ReadAheadSource::readAt` clears only the frames it does not write, and the read-ahead and recorder workers are woken by a non-blocking notification instead of polling every millisecond.
- Files: write failures are reported, integer PCM round-trips exactly and exports round to nearest, a file without metadata can be re-exported, path writes replace the destination only when complete, and benign RIFF/AIFF deviations are tolerated within the same bounds.
- MIDI: native MIDI 1 input no longer disconnects on an empty poll, an event that cannot fit the destination buffer is dropped and counted instead of blocking input, MIDI-CI evicts its least recently seen peer, Property Exchange completes rejected replies, and Flex Data Set Chord Name uses the standard packing (wire change).
- Plugins: the worker process runs audio on its own thread with an event wake-up (protocol version 4), keeps its bounds private from the child, recovers from a failed load and republishes latency; JSFX keeps @serialize state across activation and no longer runs @init at transport start; a rejected output event no longer silences the block.
- Plugins: automatic CLAP/finite-tail VST3 sleep, explicit quiet/disabled policies, generation-based wake requests and local silent worker blocks; protocol 4 requires matching rebuilt helpers.
- Tests: one CTest entry per suite; `cyaudio_tests <suite>...`, `--keep-going` and `--list` select and continue.

macOS and desktop Linux execution remain deferred. Physical audio/MIDI and universal plugin compatibility are unverified. SVE requires CPU/OS support. Previous monolithic validation does not establish this version’s results.
JSFX uses the portable bytecode backend; its native canvas is Windows-only. AU/AAX are provider boundaries, not built-in hosts. VST3 program/unit enumeration remains an integration gap.
