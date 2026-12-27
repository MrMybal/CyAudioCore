# Licensing and provenance

Original CyAudioCore interfaces, service algorithms and host/editor/IPC code use
the MIT license. Copyright (c) 2026 MrMybal CyberAlien. The root LICENSE is installed
with the package. CyDSP is a separately distributed MIT dependency; retain its notices
when distributing its linked code. No JUCE implementation was imported.

`RenderCrew` (`include/cyaudio/core/RenderCrew.h`, `src/core/RenderCrew.cpp` and
`tests/RenderCrewRegression.cpp`) is adapted from the files of the same name in CyDaw,
commit `6f34ca7`. CyDaw is distributed under AGPL-3.0; its owner, the only author of
these files in Git, agreed on 2026-12-26 to release the code reused here under MIT.
Nothing else comes from CyDaw.

Optional CyInsightLib instrumentation uses a separate MIT package pinned to
`bc844721f2c1be0d037cc506be4f7d0d921329a4` (0.1.1, copyright (c) 2026 Cyberalien).
No upstream runtime sources are vendored here. Preserve its exact installed
`share/CyInsightLib/LICENSE` when distributing instrumented binaries. Integration
and validation instructions are in `docs/CyInsightIntegration.md` in the source checkout.

## Optional private backends

Original CyAudioCore interfaces/adapters remain MIT. Dependencies retain their own grants;
permissive dependencies do not require opening the consuming application's code.
The installed `share/CyAudioCore/licenses` and dependency `share/CyDSP/licenses` directories must accompany binary distributions
as required by the retained notices. No JUCE implementation, header or binary is
used by these modules.

| Component | Exact license selection | Built use |
| --- | --- | --- |
| miniaudio | MIT-0 alternative | Audio devices; no engine or built-in codecs compiled |
| RtMidi | MIT | MIDI1 devices, private WinMM/CoreMIDI/optional ALSA backend |
| Microsoft Windows MIDI Services native declarations | MIT | Adapted private COM ABI/GUID declarations; no service/driver binary bundled |
| CHOC | ISC | WAV/FLAC/Ogg/MP3 wrappers and required header closure |
| FLAC embedded in CHOC (libFLAC 1.3.1, corrected locally) | BSD 3-clause | FLAC decoding and encoding |
| Ogg/Vorbis embedded in CHOC (wrapper corrected locally) | BSD 3-clause, plus retained Degener/Bormann notice | Vorbis decoding and encoding |
| minimp3 embedded in CHOC | Upstream public-domain dedication | MP3 decoding only |
| CLAP pinned C interfaces | MIT | Original host, stable extension controls, preset discovery and original ABI fixtures |
| Current Steinberg VST3 pluginterfaces | MIT | Original processor/controller/editor host adapter and original ABI fixture |

The manifest pins every imported file, including embedded codec headers, by commit,
URL and SHA-256. Two imported headers are corrected locally, see below. Optional IPP,
Accelerate and PFFFT integrations are not enabled.
AIFF PCM, MIDI protocol/SMF, effects and new public adapters are original CyAudioCore code.
Pinned MIT CLAP and VST3 interface headers are imported privately; no GUI framework is imported. RtAudio, nlohmann/json, pugixml and
rigtorp/SPSCQueue are candidates rather than dependencies: the current modules use
miniaudio, CHOC JSON internally and an original bounded SPSC queue.

### Local corrections to CHOC's FLAC and Ogg headers

`third_party/choc/choc/audio/choc_AudioFileFormat_FLAC.h` differs from the pinned CHOC
revision in seven places, marked `CyAudioCore:` in the file. The manifest records both
hashes: `sha256` for the archived file, `upstreamSha256` for the original.

- The reader kept the wrong block after a seek (CHOC wrapper).
- The reader never reported the end of the stream to libFLAC, which then searched forever
  (CHOC wrapper).
- An assertion read the last decoded frame before there was one, which stopped Debug builds
  when a first seek started its search inside the last frame of a file (libFLAC).
- The bounds check that libFLAC 1.3.4 added for CVE-2020-0499 was missing (libFLAC 1.3.1).
- The reader copied as many channels as the file header announces, even from a frame that
  holds fewer, and read through invalid pointers (CHOC wrapper).
- The writer kept a deleted encoder when libFLAC refused the format, for example more than
  eight channels, and crashed on the first write (CHOC wrapper).
- The writer let `tellp()` and `seekp()` throw after a failed write, through libFLAC and out
  of its destructor, which ended the program. Its callbacks now return the failure to
  libFLAC and `appendFrames` reports it (CHOC wrapper).

`choc_AudioFileFormat_Ogg.h`, in the same folder, differs in four places:

- Chained streams may have different channel counts, and the reader took the count of the
  first one for all of them. A mono stream is now heard in every channel and extra channels
  are dropped.
- The writer never freed its encoder after a failed write that throws, as with libstdc++.
- Vorbis orders the channels of a surround stream in its own way, for example left, centre,
  right, surrounds, LFE for a 5.1. The reader and the writer now give and take the order of a
  WAV file, as every other format does.
- The search for a position compared a number of frames with a number of bytes, a line that CHOC
  added to libvorbis. A file whose sound fits in one Ogg page could not be read from most
  positions (`ov_pcm_seek_page`).

Updating CHOC would not have brought them: on 2026-12-22 its main branch still embeds
libFLAC 1.3.1, and the pinned revision already contains the latest upstream change to this
FLAC header. The licenses, the public API and the other formats are unchanged. When CHOC is
updated, compare both headers with these points before dropping the corrections;
the `io` and `channelFormats` test suites cover them.

Only CVE-2020-0499 was reviewed and backported. libFLAC 1.3.2 to 1.4.x contain other
fuzzing fixes that this embedded copy does not have.

Native UMP adapters, MIDI-CI state machines and UMP Stream negotiation are original
CyAudioCore implementations. The private Windows ABI header retains Microsoft's copyright
and full MIT notice with its pinned IDL provenance. Platform SDKs are build/runtime
requirements rather than vendored dependencies. No MIDI specification PDF or code
from another MIDI-CI implementation is included in the package.


The original AIFC/CAF and native Media Foundation/AudioToolbox adapters are MIT
CyAudioCore code. OS codecs are discovered at runtime and are not redistributed in this
repository. Missing native encoders return an unsupported status. No JUCE,
LAME/FFmpeg or other copyleft implementation was imported for this expansion.
The bundled Windows MIDI builder references remain byte-exact,
pinned and covered by their original MIT notices and manifest records.


Plugin interfaces and the original worker keep the original MIT grant. Exact SDK
revisions and notices are pinned in the manifest. No AAX/ASIO/VST2 SDK, JUCE implementation, JUCE JSFX wrapper or copyleft LV2
host is bundled. External providers retain
their own terms. OS/native or separately licensed SDK access is not granted by
CyDSP MIT. The built-in hosts are not a GUI framework or a complete DAW.


## LV2 and JSFX

LV2, Lilv, Serd, Sord, Sratom and Zix are pinned ISC components compiled privately
inside CyAudioCore::Plugins. ysfx is Apache2.0, with embedded WDL/EEL2/LICE (Zlib-style), ISC
Base64 helpers, MIT dr_libs and stb's published licensing choices. All original
source notices remain intact; the installed ysfx notice collects embedded grants.

The generated EEL2 parser has GPL-2.0-or-later WITH Bison-exception-2.2. The
exception explicitly permits a larger work under its own license when it is not a
parser generator using this skeleton. CyAudioCore uses it as a language runtime; it is
not a Bison-style parser generator. The complete exception and GPL2 text are
retained. This does not require CyDSP or a consuming commercial DAW to adopt GPL.
The complete combined expression and per-file hashes are in the manifest; an
Apache repository label alone is not substituted for the dependency review.

Original CyAudioCore host/editor/IPC code remains MIT. Adapted runtime files retain their
upstream grants, marked modifications and notice links. The complete distribution
therefore includes licenses besides MIT; imported components are not relicensed
by changing the library's top-level license. Plugin/script redistribution is a
separate question from implementing the host. No third-party effects are bundled;
fixtures are original CyDSP test code.

The DSP-specific Signalsmith production code and upstream comparison sources belong
to CyDSP, not this repository. The manifest here inventories only the 14 service
components; it is the authority for files actually bundled here.

## PortAudio

Optional PortAudio v19.7.0 is pinned to 147dd722548358763a8b649b3e4b41dfffbcfbb6.
The permissive MIT-style grant and nonbinding requests are preserved byte-exactly
in LICENSE.txt and the installed portaudio notice, together with source attributions.
All imported files retain their upstream notices and manifest SHA-256 hashes.
An original static-only CMake recipe selects system backends explicitly; no ASIO
SDK, upstream example, test, or implicit proprietary SDK discovery is used.
See [build options and platform dependencies](PortAudio.fr.md).

## Documentation reader

The generated manual uses CyDoc 0.2.0, revision
9837f815cdaa67e3206f68e15d04f4700f040dbf, under MIT. Its exact notice is retained in
[the generated reader](../Documentation/DocData/assets/licenses/CyDoc.txt).
CyDoc is a documentation dependency, separate from the static audio modules.
The authoring configuration and generator provenance are under `.CyDocBuild`;
CMake installs the complete generated `Documentation` folder without running Node,
npm, a generator, a download or a server. Marked 17.0.6, PrismJS 1.30.0 and esbuild
0.25.12 are generation tools; their notices are also retained in the export.
