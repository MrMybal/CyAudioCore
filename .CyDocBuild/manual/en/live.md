---
id: live
title: Live routing and module changes
description: Route held notes, send controller feedback and replace a multi-port effect.
section: Guides
order: 4.5
revision: 1
parent: midi
previous: midi
next: plugins
kind: guide
---

## Try the keyboard without a device {#keyboard}

Play key 48 with a transposition of +12. The bass receives note 60. While the key is down, switch to +7 and change the voice program. When you lift the key, the bass must receive a release for **60**. Recalculating the note from the new rule would send 55 and leave 60 sounding.

The `cyaudio_live_keyboard` example simulates this sequence in 10 ms blocks. It uses only `CyAudioCore::Core` and a compatible [CyDSP checkout](doc:setup#requirements). From the CyAudioCore source directory on Windows x64, with CyDSP next to it, run the following commands.

```sh
cmake -S . -B build/live -G "Visual Studio 17 2022" -A x64 "-DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP" -DCYAUDIOCORE_BUILD_LIVE_EXAMPLE=ON
cmake --build build/live --config Release --target cyaudio_live_keyboard
./build/live/Release/cyaudio_live_keyboard.exe
```

Look for `one 60, released` and `All as expected.` in the console. The program renders to memory and produces no speaker output. Follow the scenario in `examples/LiveKeyboard.cpp` and the engine in `examples/LiveKeyboard.h`.

## Route each block {#routing}

Prepare the input bank, event buffer, router, rules and instruments before starting audio. Keep the `EventRouter` alive across rule changes. It remembers which destinations received each attack.

1. Give each `MidiInputBank` port a single producer. Timestamp MIDI bytes with `ingest`, UMP packets with `ingestUmp` and controls already decoded by the application with `ingestControl`.
2. On the audio thread, reset the prepared `ProcessEventBuffer` and call `bank.collect(anchor, frames, events)` once. It appends events in frame order, then by port and arrival order. If it returns `update_queue_full`, process the collected events. The rest stay queued.
3. Call `router.begin(frames)` and pass the events to `EventChain::process` with the router in the context. In a rule, use `send` for attacks, `follow` for per-note expression and `release` for releases. Feed each `router.output(i).events()` to its instrument’s `processEvents`.
4. On disconnect, call `invalidate(port)` from the producer. The typed event stream delivers `sourceReleased` so the router can release that port’s notes and pedals while other players continue.

For feedback, drain `ControlOutbox` on the control thread. Check `ControlFeedback::accept` before applying a change and publish the value the host actually uses. Preserve the origin to avoid sending it back to the same controller. If the host corrects a value, publish the correction with `hostOrigin` so the sender receives it too.

## Replace a multi-port effect {#ports}

For a compressor with a stereo input and a mono sidechain, declare two input ports and one stereo output. Use `AudioPort::named` for speaker layouts or `AudioPort::discrete` for independent channels. Keep the port arrays alive for the lifetime of the module.

| When | What to do |
| --- | --- |
| Prepare the host | Pass `ProcessModuleOptions` to `ProcessModuleHost::prepare`. Set `inputs`, `outputs` and the maximum `latencyFrames` across versions. |
| Prepare each version | Set `ProcessModule::inputs` and `outputs` to match the host in order, ID, channel count and format. Report its own latency in `timing.latencyFrames`. |
| Process a block | Replace `view.input` and `view.output` with `view.inputs[0].audio` and `view.outputs[0].audio`. Check `view.inputs[1].connected` before using the sidechain. A connected input may still be `silent`. |
| Publish a change | Call `publish` with an increasing revision on the control thread. After success, the host owns the version. Call `collect` regularly on that thread to reclaim retired versions. |

During the fade the host aligns both outputs to its fixed latency. Only the new version receives events. If `publish` returns `channel_mismatch`, check the ports. For `block_too_large`, check the latency budget. A rejected module remains yours to dispose of and the current version keeps playing.

Use `EventModuleHost` for routing rules and `VoiceModuleHost` for voice programs. Install the voice host’s renderer once before playing. Calling `Synthesizer::setRenderer` while voices are active returns `transition_in_progress`.

## Share independent render tasks {#crew}

Start `RenderCrew` on the control thread while audio is idle. Use `recommendedHelpers()` as a starting point. In `run`, give each task a separate track buffer and combine them after the call returns. The caller also runs tasks, and their order can vary. Keep every task bounded and free of allocation, locks and I/O. Stop the crew when rendering is idle. For reading and writing files, use [StreamService](doc:sources#shared).
