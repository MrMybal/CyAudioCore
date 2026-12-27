---
id: overview
title: CyAudioCore
description: Choose the services for your audio application.
section: Guides
order: 0
revision: 5
previous:
next: setup
kind: guide
---

## Build an audio application {#purpose}

CyAudioCore 0.2.1 is a C++20 library for audio engines, workstations and music applications. It supplies audio and MIDI devices, file services, transport, instruments and plugin hosting. CyDSP supplies the numerical processing. Your application owns its GUI, event loop and audio scheduler.

```diagram
{"type":"flow","title":"Library responsibilities","nodes":[{"id":"app","label":"Application","x":0,"y":0},{"id":"core","label":"CyAudioCore services","x":260,"y":0},{"id":"dsp","label":"CyDSP processing","x":520,"y":0}],"edges":[{"from":"app","to":"core"},{"from":"core","to":"dsp"}],"description":"The application owns its interface and scheduler. CyAudioCore organizes audio services and calls public CyDSP APIs for numerical processing."}
```

This version is **in development** and distributed as source. Check the [CyDSP requirements](doc:setup#requirements) before building. Use matching static archives for your application’s ABI and evaluate your devices and plugins on your target system.

## Choose a starting point {#start}

| Your goal | Suggested path |
| --- | --- |
| First C++ project | [Build and link](doc:setup) → [First audio block](doc:quickstart) → [Connect audio](doc:audio) |
| Player or recorder | [Files and sources](doc:sources) → [Resource ownership](doc:lifecycle#owners) |
| MIDI and instruments | [Connect MIDI](doc:midi) → [Release voices on reconnect](doc:midi#reconnect) |
| Live performance | [Try the keyboard](doc:live#keyboard) → [Replace a multi-port effect](doc:live#ports) |
| Several devices or many clips | [Route virtual channels](doc:audio#virtual) → [Share file workers](doc:sources#shared) → [Edit a time map](doc:sources#live-map) |
| Plugin host | [Load a plugin](doc:plugins#load) → [CLAP contracts](doc:clap) → [Schedule workers](doc:workers) |
| Public API reference | [Modules and buffers](doc:api) → [Lifetimes and failures](doc:lifecycle) |
| Error or missing sound | [Troubleshooting by symptom](doc:troubleshooting) |

## Work with this manual {#navigation}

Open `Documentation.html` with the complete `DocData` folder beside it. Reading needs no server or Node.js. Use the page tree, contents, language selector and search; Ctrl+K opens search. English and French use the same page and section identifiers, so contextual links can change language without changing their destination.

Search can filter content type and code language; clear those filters if a result is missing. **Previous/Next** follows the suggested learning path, while breadcrumbs and the tree show the topic hierarchy. **My space** holds your local bookmarks and notes. Enlarge diagrams inside the reader; Escape returns to the page.
