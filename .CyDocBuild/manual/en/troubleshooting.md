---
id: troubleshooting
title: Troubleshooting
description: Diagnose package errors, silence, underruns, plugin workers and MIDI disconnects.
section: Help
order: 10
revision: 2
previous: lifecycle
next:
kind: guide
---

## Start with the failing operation {#diagnose}

Capture its exact `Status`, prepared rate/channel/frame bounds and relevant connection generation. Inspect diagnostics on the control owner. Never add logging, file I/O or waits to the audio callback to diagnose a failure. The [status reference](doc:lifecycle#errors) explains the common responses.

## CMake cannot find or accept a package {#cmake}

**Check:** the installation prefix contains `lib/cmake/CyAudioCore` and the CyDSP package. `CMAKE_PREFIX_PATH` names the prefix, not the source checkout or an individual archive. An installed Core requests the exact CyDSP version used to build it; the minimum supported source version is not a substitute for that match.

**Remedy:** install the matching CyDSP package or rebuild Core against the intended dependency. Use a fresh application build directory after changing architecture, compiler/runtime or package prefixes. If `Sources` or another component is missing, build/install that module and its requirements. See [build and link](doc:setup#requirements).

**Success:** CMake configures the application and the [first-block tutorial](doc:quickstart#run) exits with `0`.

## The stream opens but nothing is audible {#silent-audio}

**Check:** the [device example](doc:audio#callback) deliberately leaves the prepared output silent. The [memory example](doc:setup#first-block) opens no device. Neither example automatically connects the transport to a device callback.

**Remedy:** first confirm the memory example, then route your prepared engine into the callback's output view. Check play state, sample rate, channel layout, active output mapping and returned statuses. Confirm the intended provider/backend and device on the control owner. A requested unavailable backend fails explicitly; inspect that failure before changing providers.

**Success:** the callback receives valid blocks and your engine fills the intended output channels. Check any actual listening setup at a low level; constant test samples are not a listening signal.

## Playback drops data or recording loses blocks {#underruns}

**Check:** prepare and prefill `ReadAheadSource` while the consumer is idle. Inspect transport underruns and `BackgroundRecorder::droppedBlocks()` outside the callback. Confirm prepared block, channel and queue limits.

**Remedy:** budget read-ahead pages and recorder queues for the workload, keep disk work in workers and choose `UnderrunPolicy` deliberately. `hold` and `silenceAndAdvance` have different timeline behavior. Stop audio access before re-preparing capacities. Do not wait for disk or call `prefill`/`finish` in the callback.

**Success:** the counters stop increasing under the intended workload, playback follows the chosen timeline policy, and recorder `finish()` succeeds after the producer stops. See [files and sources](doc:sources).

## A plugin worker fails to load or misses output {#plugin-worker}

**Check:** `PluginIsolationOptions::workerExecutable` is an absolute path to the matching worker executable. Built-in providers require it. Match architecture, C++ runtime, ABI and protocol version 5. Plugin module paths must identify a real module of the explicitly selected format.

**Remedy:** build/install the worker with `CYAUDIOCORE_BUILD_PLUGIN_WORKER=ON`; inspect scan/activation status, bus layout and prepared mailbox limits on the control owner. In pipelined mode the first block is silent and `process()` uses the fixed activation size. In same-cycle mode use `submit`/`collect`/`discard`, not ordinary `process()`; `would_block` is not permission to wait or spin. Keep pumping main-thread requests and health outside audio. A plugin that holds its own main thread, for example with a modal menu, keeps playing; explicit state, parameter and editor calls wait for it and terminate the worker after `controlTimeoutMs`.

**Success:** scanning returns descriptors, activation succeeds and output follows the selected scheduling contract. A crash still requires your application's explicit recovery policy. Read [plugin loading](doc:plugins#load) and [worker scheduling](doc:workers).

## MIDI reconnects but notes remain held {#midi}

**Check:** call `poll(nowMs)` regularly on the serialized control/worker owner and compare the connection generation and connected flag. Old port indices and old-epoch events are not valid identities for the new connection.

**Remedy:** release held voices when connection state or generation changes. Resolve a supported identity against the current catalogue, handle ambiguity and collect new events using the current audio clock anchor. Do not wait for lost note-off messages.

**Success:** held voices are released and new events use the current generation. See [MIDI reconnection](doc:midi#reconnect).

## A manual link, search or graph seems incomplete {#manual}

**Check:** open `Documentation.html` from the complete exported folder with `DocData` beside it. Keep the hash route, including page and anchor, when copying a help link. Clear search code-language/content-type filters if needed.

**Remedy:** restore the entire matching export instead of copying only the HTML. In a graph, open **Text view: nodes and connections** to find a node or activate **Explore graph** to pan and zoom. Escape leaves exploration or closes enlargement. Switch language from the reader to keep the current destination.

**Success:** both languages show the same topic, search reaches the intended section and [the playback graph](doc:sources#signal-flow) offers its nodes and links.
