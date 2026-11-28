---
id: quickstart
title: First audio block
description: Build a small application and check its first render without a device.
section: Guides
order: 1.5
revision: 1
parent: setup
previous: setup
next: audio
kind: guide
---

## Goal and prerequisites {#goal}

Render 64 stereo frames at 48 kHz from memory, then check the first output sample. You need a C++20 compiler, CMake 3.24+ and matching installed CyAudioCore/CyDSP packages from [Build and link](doc:setup#build). This exercise opens no physical device, file or plugin. Success is an exit code of `0`; the program prints nothing and makes no sound.

## Create the application {#project}

```steps
{"items":[{"title":"Create a separate folder","body":"Create a folder named `MyAudioApp` outside the library source tree. Save the [CMake example](doc:setup#link) as `CMakeLists.txt` there.","result":"The folder contains your application's build definition, which links `CyAudioCore::CyAudioCore`.","troubleshooting":"If CMake reports a missing source later, check that the filename is `CMakeLists.txt` and that you run the commands from `MyAudioApp`."},{"title":"Add the complete example","body":"Copy the complete [Render in memory example](doc:setup#first-block) into `main.cpp` beside `CMakeLists.txt`.","result":"The source prepares two buffers, a memory source and a transport, enqueues play and renders one block.","troubleshooting":"Use the complete example, including its public header. Rebuild matching headers and archives if you encounter an ABI or unresolved-symbol error."}]}
```

## Configure, build and run {#run}

From `MyAudioApp`, use this Windows x64 example. Replace `C:/SDK/CyAudio` with the absolute installation prefix containing both packages. If the packages use separate prefixes, pass both in the quoted, semicolon-separated `CMAKE_PREFIX_PATH` value.

```sh
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_PREFIX_PATH="C:/SDK/CyAudio"
cmake --build build --config Release
```

Run the program and inspect its exit code in PowerShell:

```powershell
.\build\Release\MyAudioApp.exe
$LASTEXITCODE
```

**Expected result:** `0`. The first sample equals `0.25f`. Exit code `1` identifies buffer preparation failure, `2` a failed source/transport operation, and `3` an unexpected sample. While debugging, split the combined checks and inspect the exact returned `Status` outside audio processing. For configuration errors, use [package troubleshooting](doc:troubleshooting#cmake).

## Understand what happened {#understand}

```diagram
{"type":"flow","title":"Prepare once, render a block","description":"Preparation owns allocation. The source borrows immutable samples; the transport writes into already prepared output.","nodes":[{"id":"samples","label":"Prepared samples","x":0,"y":0},{"id":"source","label":"MemoryAudioSource","x":260,"y":0},{"id":"transport","label":"AudioTransport","x":520,"y":0},{"id":"output","label":"Prepared output","x":780,"y":0}],"edges":[{"from":"samples","to":"source","label":"borrow"},{"from":"source","to":"transport","label":"read"},{"from":"transport","to":"output","label":"render"}]}
```

The source contains 128 frames per channel and the output holds 64. `enqueue(play)` requests playback; `process` applies that request and renders the first block. The sample buffers outlive the source and transport, and the source outlives its transport use. Preparation may allocate; repeated prepared rendering reuses the storage.

The constant sample value makes the result easy to inspect. Use a suitable audio signal when moving to an output device. The [silent device example](doc:audio#callback) teaches the device lifecycle; connecting this transport to that callback is an application integration step. Continue with [audio devices](doc:audio), [file playback](doc:sources#playback) or [ownership and errors](doc:lifecycle).
