---
id: sources
title: Files, playback and recording
description: Keep file access in workers and render from prepared sources.
section: Guides
order: 3
revision: 9
parent: overview
previous: audio
next: midi
kind: guide
---

## Select the right boundary {#files}

`AudioFileReader` and `AudioFileWriter` perform I/O and can allocate. Use them on control or worker threads. Query `audioFileFormats()` for actual read/write capabilities, channel limits and writable encodings. Platform codecs depend on the installed OS encoders; an enum entry does not guarantee an available encoder.

WAV/AIFF/AIFC/CAF integer PCM uses normalized sample conventions. Integer exports round and clip to the destination range. Empty metadata remains empty; path writes commit a completed temporary file on close. Check `write`, `flush` and `close` failures, including final replacement errors.

For FLAC, `AudioFileReader::read(first, block, count)` starts at the requested frame, even inside the last compressed block. If the request extends past the end, the reader returns `Status::end_of_stream`, sets `count` to the number of frames read and fills the remainder with silence. If a truncated file is missing frames within its declared length, the read returns `Status::io_error`. You can still read an earlier intact part of the file.

A FLAC frame with fewer channels than the header declares also returns `Status::io_error`. If the FLAC encoder rejects the channel count or sample rate, opening the writer returns `Status::unsupported_format` and leaves the destination intact.

For chained Ogg Vorbis files, size the output block for the first stream. A later mono stream plays on both stereo channels. If the first stream is mono, a later stereo stream contributes its left channel.

On Windows, the Media Foundation reader decodes from the beginning of the open file for backward reads of AAC, M4A and WMA. For frequent seeks during editing, use a PCM proxy to avoid repeated decoding.

A failed FLAC or Ogg Vorbis write returns `Status::io_error`. Check the result of `close` even when every block succeeded. A stream can still fail while the encoder finalizes the file.

## Prepare file playback {#playback}

`ReadAheadSource` owns decoding/resampling work in its worker. Prepare and prefill while its audio consumer is idle. This helper prepares a stereo source and transport; it does not start playback or open an audio device.

```cpp
#include <cyaudio/sources/ReadAheadSource.h>
#include <cyaudio/sources/AudioTransport.h>

cyaudio::Status preparePlayback(const std::filesystem::path& path,
                               cyaudio::ReadAheadSource<float>& source,
                               cyaudio::AudioTransport<float>& transport) {
    cyaudio::ReadAheadOptions options;
    options.outputRate = 48000;
    options.outputChannels = 2;
    auto status = source.prepare(path, options);
    if (status != cyaudio::Status::ok) return status;
    status = source.prefill(0, 512);
    if (status != cyaudio::Status::ok) return status;
    return transport.prepare({48000, 512, 2}, source);
}
```

Enqueue `TransportAction::play` from the single control producer; `AudioTransport::process` applies commands on its audio owner. Stop the consumer before closing the source. The source outlives the transport. Short source reads report their exact frame count and zero-pad their tail.

`ReadAheadOptions` also controls page capacity, output channels/rate, time maps and stretching policy. `SourceStretchMode` distinguishes automatic, resampling and stretching choices; inspect `stretchInfo()` rather than assuming a mode or latency. Prefill can wait and must stay outside the callback. Track underruns and choose the transport's `UnderrunPolicy` deliberately.

## Choose a stretching mode {#stretch}

| `SourceStretchMode` | Use it for |
| --- | --- |
| `repitch` | Speed and pitch together, as on a tape |
| `complex`, `tonal` | Mixes, voices and pitched sounds |
| `beats` | Drums: each slice plays as it is, from where the time map puts its attack |
| `texture` | Pads and noises, up to very long stretches. It changes the sound, even at normal speed |

`beats` and `texture` need CyDSP 0.7 or later. Check `sourceStretchCapabilities(mode).available` first: with CyDSP 0.6, `prepare` returns `unsupported_format`. Both follow speed and pitch curves. They have no formant control and accept no pitch per channel. A `SourceStretchProvider` replaces the built-in algorithm of any mode with your own.

## Loop a file {#loops}

On the control thread, call `transport.enqueue({cyaudio::TransportAction::setLoop, first, end, true})` before queuing playback. Use source frames with `first < end` and `end <= source.info().frames`. The loop includes `first` and excludes `end`. Check the return status of each command. To disable looping, enqueue `{cyaudio::TransportAction::setLoop, 0, 0, false}`.

At the next block boundary, the transport calls `AudioSource::setLoop(first, end)`. Equal bounds tell a custom source to stop looping. Treat this as a hint for future reads. Keep `readAt` positional and avoid allocation, I/O and waits in the notification.

`ReadAheadSource` prepares the start of the loop while reading its end. If you change the loop just before it wraps, the worker may miss the first wrap. Set the bounds early and monitor [underruns](doc:troubleshooting#underruns).

## Share a few threads between many files {#shared}

By default each `ReadAheadSource` and each `BackgroundRecorder` has its own thread. With a `StreamService`, a few threads serve all of them, and the source that will run out of data first is served first. Link `CyAudioCore::Sources`.

```cpp
#include <cyaudio/sources/ReadAheadSource.h>
#include <cyaudio/sources/StreamService.h>

cyaudio::Status prepareClip(const std::filesystem::path& path,
                            const cyaudio::StreamService& service,
                            cyaudio::ReadAheadSource<float>& source) {
    cyaudio::ReadAheadOptions options;
    options.outputRate = 48000;
    options.service = &service; // Already started by the application.
    const auto status = source.prepare(path, options);
    if (status != cyaudio::Status::ok) return status;
    return source.cue(0, 24000); // Half a second stays in memory.
}
```

`cue` keeps the beginning in memory, so a clip starts at once while its file opens; `cued()` tells when it is ready. Call `preload` before a known start, and `rest` from the reader once the sound has stopped: it gives the pages back and closes the file. `StreamServiceOptions::memoryLimit` bounds pages, kept beginnings and queues, but not what codecs and the stretch allocate for themselves. Pass the service as the last argument of `BackgroundRecorder::prepare` to record with the same threads.

Call `preload` on the control thread while the reader is idle. If `rest()` returns `Status::update_queue_full`, retry it on a later consumer pass. The worker has not received the request to close the file. Avoid spinning in the callback.

## Change the time map during playback {#live-map}

`setTimeMap(points)` replaces the time map from the control thread while the source plays. The old map plays until the new one is ready, then a short fade joins them. `setTimeMap(points, frame)` waits for the playback to reach that frame. Only the last map waits, and a seek always plays it.

Prepare the source with a [mode](doc:sources#stretch) that follows a map or the call returns `unsupported_format`. A rejected map leaves playback unchanged. After a successful call, read `info().frames` again. If the clip is now shorter than the end of the loop, set [new loop bounds](doc:sources#loops) or the loop will stop repeating.

## Record without callback I/O {#recording}

Prepare `BackgroundRecorder` with file format, encoding, maximum block size and queue capacity. Its audio producer calls `push`; a block is accepted or rejected as a whole. Monitor `droppedBlocks()`. After stopping the producer, call `finish()` on the control owner to drain/join the worker and finalize the file. Destruction is not an audio-thread operation.

Memory sources, PCM proxies, waveform caches and instrument assets use the same public [buffers and ownership conventions](doc:api#buffers).

## Follow the samples {#signal-flow}

The `ReadAheadSource` worker reads and decodes the file. The transport consumes prepared frames; the device callback receives the application engine’s output. Connections show data transfer, not blocking calls. This graph explains the design: CyAudioCore does not wire these objects automatically.

```graph
{"id":"playback-flow","title":"Playback: file to callback","controls":"minimal","nodes":[{"id":"file","title":"File · worker","description":"Read and decode outside the callback.","x":0,"y":0,"outputs":[{"id":"decoded","label":"PCM","type":"data"}],"link":"doc:sources#files"},{"id":"read-ahead","title":"ReadAheadSource","description":"Prepared pages; prefill before playback.","x":290,"y":0,"inputs":[{"id":"decoded","label":"PCM","type":"data"}],"outputs":[{"id":"frames","label":"Frames","type":"float"}],"link":"doc:sources#playback"},{"id":"transport","title":"AudioTransport","description":"Consume the source and apply transport commands on the audio owner.","x":580,"y":0,"inputs":[{"id":"frames","label":"Frames","type":"float"}],"outputs":[{"id":"output","label":"Output","type":"float"}],"link":"doc:setup#first-block"},{"id":"callback","title":"Callback · audio","description":"The application engine writes device output without waiting for the worker.","x":870,"y":0,"inputs":[{"id":"output","label":"Output","type":"float"}],"link":"doc:audio#callback"}],"links":[{"from":["file","decoded"],"to":["read-ahead","decoded"]},{"from":["read-ahead","frames"],"to":["transport","frames"]},{"from":["transport","output"],"to":["callback","output"]}]}
```

**Explore graph** enables pan and zoom; Escape leaves that mode. The **text view** supplies each node’s description and documentation link without manipulating the canvas. If data runs short, see [underrun troubleshooting](doc:troubleshooting#underruns).

## Convert channel formats {#formats}

`ReadAheadSource` and `Synthesizer::setSample` convert a sound when the output channel count differs. In a 5.1 to stereo mix, the center goes to both sides at −3 dB and each surround goes to its own side at −3 dB. The mix omits the LFE channel.

A file only gives a channel count, so CyAudioCore deduces the format from it, with `channelFormatFor`:

| Channels | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 and more |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Format | mono | stereo | lcr | quad | 5.0 | 5.1 | 7.0 | 7.1 | discrete |

Name the formats when this rule is wrong, for example for stems or an ambisonic recording. With `discrete`, channels keep their number and the extra ones are lost.

```cpp
#include <cyaudio/sources/ReadAheadSource.h>

cyaudio::ReadAheadOptions stemOptions() {
    cyaudio::ReadAheadOptions options;
    options.outputChannels = 2;
    options.fileFormat = cyaudio::ChannelFormat::discrete; // Four stems, not a quad.
    return options;
}
```

`ImpulseResponse::load` deduces nothing: four channels are often a stereo-to-stereo matrix. Name both `fileFormat` and `outputFormat` in `ImpulseLoadOptions` to convert between speaker formats.

A seven-channel FLAC or Ogg Vorbis file is a 6.1, which has no named format: read it as `discrete`, or without changing its channel count. A mono file goes to the left and right channels of a surround output only.

Files always give and take channels in the order of a WAV file: left, right, center, LFE, backs, sides. The library reorders Ogg Vorbis files, and CAF, AIFF and AIFC files that carry an Apple channel layout.

**Upgrading an existing project?** Re-export Ogg Vorbis files with 3 channels or at least 5 channels that an earlier CyAudioCore wrote. Start from the original audio. Regenerate PCM proxies and waveform caches for affected Ogg Vorbis, CAF, AIFF and AIFC files so that cached audio and previews follow the corrected order.
