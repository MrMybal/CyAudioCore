---
id: setup
title: Build and link
description: Install the static libraries and render your first block.
section: Guides
order: 1
revision: 12
parent: overview
previous: overview
next: quickstart
kind: guide
---

After installation, follow [First audio block](doc:quickstart) to compile and run this page’s example. Rendering in memory checks the integration before connecting a device. The [HRTF/SOFA options](doc:setup#hrtf) are optional and can wait.

## Requirements {#requirements}

Use CMake 3.24+, a C++20 compiler and CyDSP 0.6.x or 0.7.x. Obtain CyDSP separately. The reference build uses CyDSP 0.7.0 at revision `1506065`. On 27 December 2026 this revision was not yet in the public [CyDSP repository](https://github.com/MrMybal/CyDSP), whose 0.4.7 is no longer accepted.

Choose 0.7 for the built-in [beats and texture modes](doc:sources#stretch). Both series support [named channel formats](doc:sources#formats). The installed Core package requests the exact CyDSP version used to build it. Keep headers, static archives, C++ runtime and target architecture consistent across your application.

Optional tracing requires CyInsightLib 0.1.1 or later in a common installation. Enable `CYAUDIOCORE_ENABLE_INSIGHT` and `CYDSP_ENABLE_INSIGHT` when building the archives; the application owns the session and collects outside the audio callback. Both options default to OFF. Rebuild all instrumented modules against the same runtime headers and archives when upgrading.

## Upgrade an existing build {#upgrade}

CyDSP 0.3, 0.4 and 0.5 are no longer accepted. Install CyDSP 0.7, or 0.6, then rebuild the following components together. CMake looks for 0.7 first. A build folder configured earlier keeps the old list in its cache: pass `-DCYAUDIOCORE_CYDSP_SERIES="0.7;0.6"` once. If you are coming from CyAudioCore 0.1, first change your CMake package request to 0.2.

1. Rebuild CyDSP, for example from the [reference revision](doc:setup#requirements).
2. Rebuild Core, all libraries that implement `AudioSource` and the application. Adding the virtual [setLoop](doc:sources#loops) method changes the binary interface. Both `setLoop` and `skipUnderrun` have empty defaults, so sources that need neither notification can keep their existing code.
3. If you host plugins, rebuild and replace the [worker executable](doc:plugins#load). Check that `PluginIsolationOptions::workerExecutable` points to the new binary. A worker built for protocol 4 cannot serve a host using protocol 5.
4. Recompile custom `SourceStretchProcessor` implementations for the new virtual methods `inputLookahead` and `reset`. Both provide defaults. Rebuild consumers of `ProcessEvent`, `SynthVoiceRenderer`, `SynthVoiceInfo`, `ReadAheadOptions`, `ImpulseLoadOptions` and `Synthesizer::setSample`.
5. If you use `ProcessModule`, [declare the ports and update the block views](doc:live#ports) before compiling. Check the [channel order of existing multichannel assets](doc:sources#formats) before playing them.

## Build from source {#build}

From the CyAudioCore directory, with a neighboring CyDSP checkout on Windows x64:

```sh
cmake -S . -B build/release -G "Visual Studio 17 2022" -A x64 "-DCYAUDIOCORE_CYDSP_SOURCE_DIR=../CyDSP" -DCYAUDIOCORE_BUILD_PLUGIN_WORKER=ON
cmake --build build/release --config Release
cmake --install build/release --config Release --prefix build/install
```

An explicit `CYAUDIOCORE_CYDSP_SOURCE_DIR` consumes that checkout. Without it, CMake looks for an installed CyDSP package; an existing `CyDSP::CyDSP` target can also be supplied by a parent project. Configuration downloads nothing. Production libraries are static; tests and measurements remain opt-in. System backends require their native SDKs.

`CYAUDIOCORE_BUILD_PLUGIN_WORKER=ON` builds and installs `cyaudio_plugin_worker`; it does not execute it. Enable `CYAUDIOCORE_WITH_PORTAUDIO=ON` if you want the additional [audio provider](doc:audio#providers). `Sources` requires `Files` and uses the optional CyDSP stretching target when available.

## Link an application {#link}

With the packages installed in a common prefix, place this beside `main.cpp`:

```cmake
cmake_minimum_required(VERSION 3.24)
project(MyAudioApp LANGUAGES CXX)
find_package(CyAudioCore 0.2 CONFIG REQUIRED)
add_executable(MyAudioApp main.cpp)
target_link_libraries(MyAudioApp PRIVATE CyAudioCore::CyAudioCore)
```

Set `CMAKE_PREFIX_PATH` to the installation prefix when configuring your application. The aggregate target links the modules present in that package. Request required modules through `find_package(... COMPONENTS Core Files Devices Sources Plugins)` or link their [individual targets](doc:api#modules).

## Render in memory {#first-block}

This complete `main.cpp` opens no device or file. Preparation allocates its storage; the transport renders from a borrowed memory source.

```cpp
#include <cyaudio/sources/AudioTransport.h>

int main() {
    using namespace cyaudio;
    AudioBuffer<float> samples, output;
    if (samples.resize(2, 128) != Status::ok ||
        output.resize(2, 64) != Status::ok) return 1;
    for (std::size_t ch = 0; ch < 2; ++ch)
        for (auto& sample : samples.block().channel(ch)) sample = .25f;
    MemoryAudioSource<float> source;
    AudioTransport<float> transport;
    if (source.prepare(samples.block(), 48000) != Status::ok ||
        transport.prepare({48000, 64, 2}, source) != Status::ok ||
        transport.enqueue({TransportAction::play}) != Status::ok ||
        transport.process(output.block()) != Status::ok) return 2;
    return output.block().channel(0)[0] == .25f ? 0 : 3;
}
```

The source must outlive the transport and its samples must remain immutable. In a callback, reuse the prepared output storage and check each returned status. Continue with [audio devices](doc:audio) or [file playback](doc:sources).

## Optional HRTF assets and SOFA {#hrtf}

With CyDSP, prepare HRTF banks, analytic HRIRs and HOA decoders through its public API, then use their `process` calls in your graph callbacks. Preparation belongs on the control thread. Propagate the processor's reported latency and tail to the graph; the spectral HOA design and fractional-delay policies can add latency. Core does not choose a spatial quality profile or apply a renderer automatically.

HRTF preparation preserves measured arrival timing by default. Set `HrtfPreparation::removeCommonDelay` explicitly to subtract the earliest acoustic delay across the entire bank. `HrtfSet::removedCommonDelayFrames()` reports the advance in frames at the target sample rate, independently of renderer latency. Removing this common delay preserves timing differences between ears and directions. `HrirRenderConfig` selects direct, FFT or automatic convolution during preparation, without adding block latency.

The experimental `NeuralBinaural` renderer consumes a separately loaded `NeuralHrtfModel`; no trained model is selected or loaded by Core. Load weights and prepare the renderer outside audio processing, keep the model sample rate consistent and budget design updates, including their bounded history replay.

Decoded HRTF assets/cache and SOFA readers are separate, optional CyDSP targets. For a source build, `CYDSP_BUILD_HRTF_ASSETS=ON` enables `CyDSP::HrtfAssets`; `CYDSP_BUILD_SOFA=ON` also enables `CyDSP::Sofa`. Both are off by default. The compact reader is selected by `CYDSP_SOFA_COMPACT`; the complete reader requires the explicit `CYDSP_SOFA_COMPLETE` option and external HDF5/ZLIB SDKs. Obtain datasets separately and retain their licenses plus the notices distributed with CyDSP.

CyDSP's bundled SADIE II selection is separate from its static archives. `CYDSP_INSTALL_HRTF_DATA=ON` explicitly installs these measurements under Apache-2.0 with their original notices; this option is off by default. The installed CyDSP package then exposes `CyDSP_HRTF_DATA_DIR`. This does not enable a SOFA reader or choose a spatial processor.

For an installed Core built against a CyDSP with SOFA enabled:

```cmake
find_package(CyAudioCore 0.2 CONFIG REQUIRED)
find_package(CyDSP ${CyAudioCore_CYDSP_VERSION} EXACT CONFIG REQUIRED COMPONENTS Sofa)
target_link_libraries(MyAudioApp PRIVATE CyAudioCore::CyAudioCore CyDSP::Sofa)
```

Core's aggregate does not link the reader. The host explicitly imports from memory and prepares the resulting data before processing; file access, ownership and dataset selection remain the host's responsibility.
