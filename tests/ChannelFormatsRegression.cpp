// Channel formats: the order of the channels that files give, and what stays heard when a sound
// does not have the channel count of its output.
// tests/fixtures/channels holds files made by ffmpeg 7.1, one steady tone per channel (toneOf),
// for instance: ffmpeg -f lavfi -i "aevalsrc=0.2*sin(2*PI*400*t)|...:s=8000:c=5.1:d=0.25"
// -c:a libvorbis -q:a 2 tones-5.1.ogg. They do not depend on the writers tested here.
#include "StreamFixtures.h"
#include <array>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <numbers>
#include <numeric>
#include <optional>
#include <sstream>
#include <vector>
void runRealtimeAudit(void (*)(void*) noexcept, void*);
namespace {
using namespace streamTests;
using Format = std::optional<ChannelFormat>;
using Matrix = std::vector<std::vector<double>>; // [output][input]
constexpr double half = std::numbers::sqrt2 / 2; // -3 dB
static_assert(channelFormatFor(0) == ChannelFormat::discrete &&
              channelFormatFor(1) == ChannelFormat::mono &&
              channelFormatFor(2) == ChannelFormat::stereo &&
              channelFormatFor(3) == ChannelFormat::lcr &&
              channelFormatFor(4) == ChannelFormat::quad &&
              channelFormatFor(5) == ChannelFormat::surround50 &&
              channelFormatFor(6) == ChannelFormat::surround51 &&
              channelFormatFor(7) == ChannelFormat::surround70 &&
              channelFormatFor(8) == ChannelFormat::surround71 &&
              channelFormatFor(9) == ChannelFormat::discrete);
bool within(double a, double b, double tolerance = 1e-6) {
    return std::abs(a - b) <= tolerance;
}
void same(const Matrix& got, const Matrix& wanted, const char* what,
          const std::source_location at = std::source_location::current()) {
    require(got.size() == wanted.size(), what, at);
    for (std::size_t out = 0; out < got.size(); ++out) {
        require(got[out].size() == wanted[out].size(), what, at);
        for (std::size_t in = 0; in < got[out].size(); ++in)
            require(within(got[out][in], wanted[out][in]),
                    (std::string(what) + ": input " + std::to_string(in) + " to output " +
                     std::to_string(out) + " is " + std::to_string(got[out][in]))
                        .c_str(),
                    at);
    }
}
// What the library did before channels had formats.
Matrix byNumber(std::size_t inputs, std::size_t outputs) {
    std::vector<double> flat(inputs * outputs);
    ok(defaultChannelMatrix(inputs, outputs, flat));
    Matrix m(outputs, std::vector<double>(inputs));
    for (std::size_t out = 0; out < outputs; ++out)
        for (std::size_t in = 0; in < inputs; ++in)
            m[out][in] = flat[out * inputs + in];
    return m;
}
// A file where each channel sounds alone, one after the other: reading it gives every gain.
constexpr std::size_t turn = 256;
std::filesystem::path turns(const Folder& folder, std::size_t channels) {
    const auto path = folder.root / ("turns-" + std::to_string(channels) + ".wav");
    if (!std::filesystem::exists(path))
        writeFile(path, channels, turn * channels,
                  [](std::size_t ch, std::size_t i) { return i / turn == ch ? .5 : 0.; });
    return path;
}
template <Sample T>
Matrix gains(const Folder& folder, std::size_t inputs, const ReadAheadOptions& options) {
    ReadAheadSource<T> source;
    ok(source.prepare(turns(folder, inputs), options));
    const auto outputs = source.info().channels;
    AudioBuffer<T> sound;
    ok(sound.resize(outputs, turn * inputs));
    ok(source.prefill(0, turn * inputs));
    std::size_t got = 0;
    ok(source.readAt(0, sound.block(), got));
    require(got == turn * inputs, "a short file is read at once");
    Matrix m(outputs, std::vector<double>(inputs));
    for (std::size_t out = 0; out < outputs; ++out)
        for (std::size_t in = 0; in < inputs; ++in)
            m[out][in] = double(sound.block().channel(out)[in * turn + turn / 2]) / .5;
    return m;
}
ReadAheadOptions to(std::size_t channels, Format file = {}, Format output = {}) {
    ReadAheadOptions options;
    options.outputChannels = channels;
    options.pageFrames = 1024;
    options.pages = 8;
    options.fileFormat = file;
    options.outputFormat = output;
    return options;
}
//                          L  R  C     LFE Ls    Rs
const Matrix from51to2 = {{1, 0, half, 0, half, 0}, {0, 1, half, 0, 0, half}};
//                          L  R  C     LFE Lb    Rb    Ls    Rs
const Matrix from71to2 = {{1, 0, half, 0, half, 0, half, 0}, {0, 1, half, 0, 0, half, 0, half}};
const Matrix from71to51 = {{1, 0, 0, 0, 0, 0, 0, 0}, {0, 1, 0, 0, 0, 0, 0, 0},
                           {0, 0, 1, 0, 0, 0, 0, 0}, {0, 0, 0, 1, 0, 0, 0, 0},
                           {0, 0, 0, 0, 1, 0, 1, 0}, {0, 0, 0, 0, 0, 1, 0, 1}};
template <Sample T> void sources(const Folder& folder) {
    using enum ChannelFormat;
    // Nothing given: the counts give the formats.
    same(gains<T>(folder, 6, to(2)), from51to2, "5.1 to stereo");
    same(gains<T>(folder, 8, to(2)), from71to2, "7.1 to stereo");
    same(gains<T>(folder, 8, to(6)), from71to51, "7.1 to 5.1");
    same(gains<T>(folder, 3, to(2)), {{1, 0, half}, {0, 1, half}}, "lcr to stereo");
    same(gains<T>(folder, 4, to(2)), {{1, 0, half, 0}, {0, 1, 0, half}}, "quad to stereo");
    same(gains<T>(folder, 6, to(1)), {{.5, .5, half, 0, half / 2, half / 2}}, "5.1 to mono");
    same(gains<T>(folder, 1, to(6)), {{1}, {1}, {0}, {0}, {0}, {0}}, "mono to 5.1");
    // Named: the same, and the name gives the count of the output.
    same(gains<T>(folder, 6, to(2, surround51, stereo)), from51to2, "named 5.1 to stereo");
    same(gains<T>(folder, 8, to(0, surround71, surround51)), from71to51, "named 7.1 to 5.1");
    same(gains<T>(folder, 6, to(0, {}, stereo)), from51to2, "5.1 to a named stereo");
    // Mono and stereo as before, and any count when a side is discrete.
    for (const std::size_t in : {1u, 2u, 4u, 6u, 8u, 9u})
        for (const std::size_t out : {1u, 2u, 4u, 6u, 9u}) {
            const auto before = byNumber(in, out);
            same(gains<T>(folder, in, to(out, discrete)), before, "discrete file");
            same(gains<T>(folder, in, to(out, {}, discrete)), before, "discrete output");
            if ((in <= 2 && out <= 2) || in == out || in > 8 || out > 8)
                same(gains<T>(folder, in, to(out)), before, "same as before");
        }
    // The other paths of the engine: resampling, and a speed that changes the pitch.
    for (const bool repitch : {false, true}) {
        auto options = to(2);
        if (repitch) {
            options.mode = SourceStretchMode::repitch;
            options.durationRatio = 2;
        } else
            options.outputRate = 96000;
        const auto path = turns(folder, 6);
        ReadAheadSource<T> source;
        ok(source.prepare(path, options));
        AudioBuffer<T> sound;
        ok(sound.resize(2, turn * 12));
        ok(source.prefill(0, turn * 12));
        std::size_t got = 0;
        ok(source.readAt(0, sound.block(), got));
        for (std::size_t in = 0; in < 6; ++in)
            for (std::size_t out = 0; out < 2; ++out)
                require(within(double(sound.block().channel(out)[(2 * in + 1) * turn]) / .5,
                               from51to2[out][in], 5e-3),
                        "the centre is heard after resampling and repitch");
    }
    // The stretching modes work on the converted channels: as a file that was already in stereo.
    constexpr std::size_t length = 24000;
    const auto channel = [](std::size_t ch, std::size_t i) {
        const auto t = double(i) / 48000, since = std::fmod(t, .125);
        return .2 * std::exp(-since * 30) *
               std::sin(t * 2 * std::numbers::pi * 110 * double(ch + 2));
    };
    const auto wide = folder.root / "hits-6.wav", narrow = folder.root / "hits-2.wav";
    if (!std::filesystem::exists(wide)) {
        writeFile(wide, 6, length, channel);
        writeFile(narrow, 2, length, [&](std::size_t out, std::size_t i) {
            double sum = 0;
            for (std::size_t in = 0; in < 6; ++in)
                sum += from51to2[out][in] * channel(in, i);
            return sum;
        });
    }
    for (const auto mode :
         {SourceStretchMode::complex, SourceStretchMode::beats, SourceStretchMode::texture}) {
        if (!sourceStretchCapabilities(mode).available)
            continue;
        std::array<AudioBuffer<T>, 2> sounds;
        for (std::size_t i = 0; i < 2; ++i) {
            auto options = to(2);
            options.mode = mode;
            options.durationRatio = 1.5;
            options.pages = 40;
            ReadAheadSource<T> source;
            ok(source.prepare(i ? narrow : wide, options));
            ok(sounds[i].resize(2, length));
            ok(source.prefill(0, length));
            std::size_t got = 0;
            ok(source.readAt(0, sounds[i].block(), got));
            require(got == length, "the stretched sound is read at once");
        }
        double loudest = 0, apart = 0;
        for (std::size_t ch = 0; ch < 2; ++ch)
            for (std::size_t i = 0; i < length; ++i) {
                const auto a = double(sounds[0].block().channel(ch)[i]);
                loudest = std::max(loudest, std::abs(a));
                apart = std::max(apart, std::abs(a - double(sounds[1].block().channel(ch)[i])));
            }
        require(loudest > .05 && apart < 1e-4, "5.1 to stereo, then stretched");
    }
    // A format that the sound does not have.
    ReadAheadSource<T> source;
    for (const auto& options : {to(2, surround71), to(2, {}, surround51), to(2, stereo, stereo),
                                to(2, static_cast<ChannelFormat>(200))})
        require(source.prepare(turns(folder, 6), options) == Status::channel_mismatch,
                "a format with another count is refused");
}
// The names are the only link between the formats of the two libraries.
void names() {
    constexpr std::array<std::string_view, 9> speakers{"M",  "L",  "R",  "C", "LFE",
                                                       "Lb", "Rb", "Ls", "Rs"};
    for (unsigned f = 1; f <= 8; ++f) {
        const auto& info = channelFormatInfo(static_cast<ChannelFormat>(f));
        const auto* layout = cydsp::findLayout(info.name);
        require(layout && layout->channels() == info.channels, "a format of CyDSP");
        for (std::size_t ch = 0; ch < info.channels; ++ch)
            require(cydsp::speakerName(layout->speakers[ch]) ==
                        speakers[std::size_t(info.order()[ch])],
                    "the order of CyDSP");
    }
}
template <Sample T> void impulses(const Folder& folder) {
    using enum ChannelFormat;
    const auto load = [&](std::size_t inputs, std::size_t outputs, Format file, Format output,
                          Matrix& m) {
        ImpulseLoadOptions options;
        options.channels = outputs;
        options.fileFormat = file;
        options.outputFormat = output;
        ImpulseResponse<T> response;
        const auto status = response.load(turns(folder, inputs), options);
        if (status != Status::ok)
            return status;
        const auto sound = response.samples();
        m.assign(sound.channels(), std::vector<double>(inputs));
        for (std::size_t out = 0; out < m.size(); ++out)
            for (std::size_t in = 0; in < inputs; ++in)
                m[out][in] = double(sound.channel(out)[in * turn + turn / 2]) / .5;
        return Status::ok;
    };
    Matrix m;
    // Nothing is deduced: four channels may be a stereo to stereo matrix.
    for (std::size_t in = 1; in <= 8; ++in)
        for (std::size_t out = 1; out <= 8; ++out) {
            ok(load(in, out, {}, {}, m));
            same(m, byNumber(in, out), "an impulse response without a format");
            ok(load(in, out, discrete, discrete, m));
            same(m, byNumber(in, out), "a discrete impulse response");
        }
    ok(load(4, 2, quad, stereo, m));
    same(m, {{1, 0, half, 0}, {0, 1, 0, half}}, "a named quad response");
    ok(load(6, 0, surround51, stereo, m));
    same(m, from51to2, "a named 5.1 response");
    ok(load(4, 0, quad, {}, m)); // No conversion: one name is enough.
    require(m.size() == 4, "a response that keeps its channels");
    require(load(4, 2, quad, {}, m) == Status::invalid_argument &&
                load(4, 2, {}, stereo, m) == Status::invalid_argument,
            "a conversion needs both names");
    require(load(4, 2, surround51, stereo, m) == Status::channel_mismatch &&
                load(4, 2, quad, surround51, m) == Status::channel_mismatch,
            "a format with another count is refused");
}
// The output of one note on a sample where a single channel sounds.
template <Sample T>
std::vector<std::vector<T>> note(std::size_t inputs, std::size_t outputs, std::size_t hot,
                                 Format format, bool audit = false) {
    AudioBuffer<T> sound;
    ok(sound.resize(inputs, 4096));
    for (auto& v : sound.block().channel(hot))
        v = T(.5);
    SampleData<T> data;
    ok(data.prepare(AudioBlock<const T>(sound.block()), 48000, 60));
    Synthesizer<T> synth;
    ok(synth.prepare({48000, 256, outputs}, 4));
    ok(synth.setSample(&data, format));
    AudioBuffer<T> out;
    ok(out.resize(outputs, 256));
    MidiBuffer midi;
    ok(midi.prepare(8, 64));
    const auto on = midiNoteOn(1, 60, 100);
    ok(midi.add(0, on.bytes()));
    ok(synth.process(out.block(), &midi));
    std::vector<std::vector<T>> result;
    for (std::size_t ch = 0; ch < outputs; ++ch)
        result.emplace_back(out.block().channel(ch).begin(), out.block().channel(ch).end());
    if (audit) {
        struct Call {
            Synthesizer<T>& synth;
            AudioBlock<T> out;
            Status status;
        } call{synth, out.block(), Status::not_prepared};
        runRealtimeAudit(
            [](void* p) noexcept {
                auto& c = *static_cast<Call*>(p);
                c.status = c.synth.process(c.out);
            },
            &call);
        ok(call.status);
    }
    return result;
}
template <Sample T> void samples() {
    using enum ChannelFormat;
    const auto reference = note<T>(2, 2, 0, {})[0];
    const auto level = [&](const std::vector<T>& sound) {
        const auto at = std::size_t(255);
        require(reference[at] > T(.001), "the note sounds");
        return double(sound[at]) / double(reference[at]);
    };
    const auto check = [&](std::size_t inputs, std::size_t outputs, Format format,
                           const Matrix& wanted, const char* what) {
        Matrix m(outputs, std::vector<double>(inputs));
        for (std::size_t in = 0; in < inputs; ++in) {
            const auto sound = note<T>(inputs, outputs, in, format, in == 2);
            for (std::size_t out = 0; out < outputs; ++out)
                m[out][in] = level(sound[out]);
        }
        same(m, wanted, what);
    };
    check(6, 2, {}, from51to2, "a 5.1 sample in stereo");
    check(6, 2, surround51, from51to2, "a named 5.1 sample in stereo");
    check(8, 2, {}, from71to2, "a 7.1 sample in stereo");
    check(6, 2, discrete, byNumber(6, 2), "a discrete sample");
    for (std::size_t in = 1; in <= 2; ++in)
        for (std::size_t out = 1; out <= 2; ++out)
            for (std::size_t hot = 0; hot < in; ++hot)
                require(note<T>(in, out, hot, {}) == note<T>(in, out, hot, discrete),
                        "mono and stereo samples are unchanged");
    AudioBuffer<T> sound;
    ok(sound.resize(6, 64));
    SampleData<T> data;
    ok(data.prepare(AudioBlock<const T>(sound.block()), 48000, 60));
    Synthesizer<T> synth;
    ok(synth.prepare({48000, 64, 2}, 1));
    require(synth.setSample(&data, quad) == Status::channel_mismatch,
            "a format with another count is refused");
    ok(synth.setSample(nullptr, quad));
}

// ---- The order of the channels in files.
constexpr std::array<double, 8> toneOf{400, 600, 900, 60, 1300, 1900, 2800, 3500};
double toneLevel(std::span<const float> sound, double frequency, double rate) {
    double re = 0, im = 0;
    for (std::size_t i = 0; i < sound.size(); ++i) {
        const auto window =
            1 - std::cos(2 * std::numbers::pi * (double(i) + .5) / double(sound.size()));
        const auto angle = 2 * std::numbers::pi * frequency * double(i) / rate;
        re += window * sound[i] * std::cos(angle);
        im += window * sound[i] * std::sin(angle);
    }
    return 2 * std::hypot(re, im) / double(sound.size());
}
AudioBuffer<float> readAll(const std::filesystem::path& path, AudioFileInfo& info) {
    AudioFileReader reader;
    ok(reader.open(path, 65536));
    info = *reader.info();
    AudioBuffer<float> sound;
    ok(sound.resize(info.channels, std::size_t(info.frames)));
    std::size_t got = 0;
    ok(reader.read(0, sound.block(), got));
    return sound;
}
// Channel ch must hold its own tone at about .2, and no other one.
void tonesInOrder(const std::filesystem::path& path, std::size_t channels,
                  std::span<const double> tones = toneOf) {
    AudioFileInfo info;
    const auto sound = readAll(path, info);
    const auto name = path.filename().string();
    require(info.channels == channels, (name + ": channel count").c_str());
    for (std::size_t ch = 0; ch < channels; ++ch)
        for (std::size_t t = 0; t < channels; ++t) {
            const auto level = toneLevel(sound.block().channel(ch), tones[t], info.sampleRate);
            require(t == ch ? level > .15 && level < .25 : level < .02,
                    (name + ": tone " + std::to_string(t) + " in channel " + std::to_string(ch) +
                     " at " + std::to_string(level))
                        .c_str());
        }
}
void referenceFiles() {
    const std::filesystem::path folder = CYAUDIO_TEST_CHANNEL_FILES;
    for (const char* name :
         {"tones-5.1.wav", "tones-5.1.flac", "tones-5.1.aiff", "tones-5.1.caf", "tones-5.1.ogg"})
        tonesInOrder(folder / name, 6);
    for (const char* name : {"tones-7.1.flac", "tones-7.1.ogg"})
        tonesInOrder(folder / name, 8);
    for (const auto& c : audioFileFormats()) // Decoded by the system, where it can.
        if (c.read && (c.format == AudioFileFormat::m4a || c.format == AudioFileFormat::aac))
            tonesInOrder(
                folder / (c.format == AudioFileFormat::m4a ? "tones-5.1.m4a" : "tones-5.1.aac"), 6);
}
std::string bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
void writeSteps(const std::filesystem::path& path, AudioFileFormat format, std::size_t channels,
                std::string metadata = {}) {
    AudioFileInfo info;
    info.sampleRate = 48000;
    info.channels = channels;
    info.encoding = AudioEncoding::pcm16;
    info.metadataJson = std::move(metadata);
    AudioBuffer<double> sound;
    ok(sound.resize(channels, 64));
    for (std::size_t ch = 0; ch < channels; ++ch)
        for (auto& v : sound.block().channel(ch))
            v = double(ch + 1) / 128; // The code (ch + 1) * 256: high byte ch + 1.
    AudioFileWriter writer;
    ok(writer.open(path, format, info));
    ok(writer.write(AudioBlock<const double>(sound.block())));
    ok(writer.close());
}
void stepsInOrder(const std::filesystem::path& path, std::size_t channels) {
    AudioFileInfo info;
    const auto sound = readAll(path, info);
    require(info.channels == channels, "channel count");
    for (std::size_t ch = 0; ch < channels; ++ch)
        for (const auto v : sound.block().channel(ch))
            require(within(v, double(ch + 1) / 128, 1e-4),
                    (path.filename().string() + ": channel " + std::to_string(ch)).c_str());
}
void writtenFiles(const Folder& folder) {
    for (std::size_t channels = 1; channels <= 8; ++channels) {
        const auto name = std::to_string(channels);
        for (const auto& [format, suffix] :
             {std::pair{AudioFileFormat::wav, ".wav"}, std::pair{AudioFileFormat::flac, ".flac"},
              std::pair{AudioFileFormat::aiff, ".aiff"}, std::pair{AudioFileFormat::aifc, ".aifc"},
              std::pair{AudioFileFormat::caf, ".caf"}}) {
            const auto path = folder.root / ("steps-" + name + suffix);
            writeSteps(path, format, channels);
            stepsInOrder(path, channels);
        }
        // The encoder narrows the band of the channel that Vorbis keeps for the LFE.
        auto tones = toneOf;
        if (channels == 7) // A 6.1: left, right, centre, LFE, back centre, sides.
            tones = {400, 600, 900, 60, 1300, 1900, 2800, 0};
        if (channels == 5)
            tones = {400, 600, 900, 1300, 1900, 0, 0, 0};
        const auto path = folder.root / ("tones-" + name + ".ogg");
        AudioFileInfo info;
        info.sampleRate = 8000;
        info.channels = channels;
        info.encoding = AudioEncoding::float32;
        AudioBuffer<float> sound;
        ok(sound.resize(channels, 4000));
        for (std::size_t ch = 0; ch < channels; ++ch)
            for (std::size_t i = 0; i < 4000; ++i)
                sound.block().channel(ch)[i] = float(
                    .2 * std::sin(2 * std::numbers::pi * tones[ch] * double(i) / info.sampleRate));
        AudioFileWriter writer;
        ok(writer.open(path, AudioFileFormat::oggVorbis, info));
        ok(writer.write(AudioBlock<const float>(sound.block())));
        ok(writer.close());
        tonesInOrder(path, channels, std::span(tones).first(channels));
    }
}
std::string hex(std::initializer_list<std::uint32_t> words) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (const auto word : words)
        for (int shift = 28; shift >= 0; shift -= 4)
            text += digits[(word >> shift) & 15];
    return text;
}
std::string layoutChunk(AudioFileFormat format, const std::string& body) {
    return std::string(R"([{"type":")") + (format == AudioFileFormat::caf ? "chan" : "CHAN") +
           R"(","hex":")" + body + R"("}])";
}
// Channels of the file, as numbers of the order that the application uses.
void layoutInFile(const Folder& folder, AudioFileFormat format, const std::string& body,
                  std::vector<int> order, const char* what,
                  const std::source_location at = std::source_location::current()) {
    const auto path = folder.root / "layout.bin", copy = folder.root / "copy.bin";
    writeSteps(path, format, order.size(), layoutChunk(format, body));
    const auto raw = bytes(path);
    const auto data = raw.find(format == AudioFileFormat::caf ? "data" : "SSND");
    require(data != std::string::npos, what, at);
    // 16-bit big-endian frames; the header is 16 bytes long in the three containers.
    for (std::size_t ch = 0; ch < order.size(); ++ch)
        require(raw.at(data + 16 + 2 * ch) == char(order[ch] + 1), what, at);
    stepsInOrder(path, order.size());
    // Written again with the metadata it was read with, the file still tells the truth.
    AudioFileInfo info;
    (void)readAll(path, info);
    writeSteps(copy, format, order.size(), info.metadataJson);
    require(bytes(copy) == raw, "a second generation", at);
}
void layoutsInFiles(const Folder& folder) {
    for (const auto format : {AudioFileFormat::caf, AudioFileFormat::aiff, AudioFileFormat::aifc}) {
        const auto check = [&](std::uint32_t tag, std::vector<int> order, const char* what) {
            layoutInFile(folder, format, hex({tag, 0, 0}), std::move(order), what);
        };
        //                                 L R C LFE Ls Rs = 0 to 5
        check(0x00790006, {0, 1, 2, 3, 4, 5}, "MPEG 5.1 A");
        check(0x007a0006, {0, 1, 4, 5, 2, 3}, "MPEG 5.1 B");
        check(0x007b0006, {0, 2, 1, 4, 5, 3}, "MPEG 5.1 C");
        check(0x007c0006, {2, 0, 1, 4, 5, 3}, "MPEG 5.1 D");
        check(0x00720003, {2, 0, 1}, "MPEG 3.0 B");
        check(0x006d0005, {0, 1, 3, 4, 2}, "pentagonal");
        check(0x00760005, {0, 1, 3, 4, 2}, "MPEG 5.0 B");
        check(0x00770005, {0, 2, 1, 3, 4}, "MPEG 5.0 C");
        check(0x00780005, {2, 0, 1, 3, 4}, "MPEG 5.0 D");
        //                                 L R C Lb Rb Ls Rs = 0 to 6
        check(0x008c0007, {0, 1, 5, 6, 2, 3, 4}, "Audio Unit 7.0");
        check(0x008f0007, {2, 0, 1, 5, 6, 3, 4}, "AAC 7.0");
        //                                 L R C LFE Lb Rb Ls Rs = 0 to 7
        check(0x00800008, {0, 1, 2, 3, 6, 7, 4, 5}, "MPEG 7.1 C");
        check(0x00b70008, {2, 0, 1, 6, 7, 4, 5, 3}, "AAC 7.1 B");
        // Not a named format: the order of a WAV file with the same speakers.
        check(0x00740004, {2, 0, 1, 3}, "MPEG 4.0 B");
        check(0x007d0007, {0, 1, 2, 3, 5, 6, 4}, "MPEG 6.1 A");
        check(0x008e0007, {2, 0, 1, 5, 6, 4, 3}, "AAC 6.1");
        check(0x007f0008, {2, 6, 7, 0, 1, 4, 5, 3}, "MPEG 7.1 B");
        check(0x00810008, {0, 1, 4, 5, 2, 3, 6, 7}, "Emagic 7.1");
        // One description per channel: centre, left, right, LFE, side surrounds.
        layoutInFile(folder, format, hex({0, 0, 6, 3, 0, 0, 0,  0, 1, 0, 0, 0,  0, 2, 0, 0, 0,
                                          0, 4, 0, 0, 0, 0, 10, 0, 0, 0, 0, 11, 0, 0, 0, 0}),
                     {2, 0, 1, 3, 4, 5}, "descriptions");
        // Nothing usable: the channels stay where they are.
        const std::vector<int> still{0, 1, 2, 3, 4, 5};
        check(0x00010000, still, "a speaker mask is already in order");
        check(0x00780005, still, "a layout with another count");
        check(0x07ff0006, still, "an unknown layout");
        layoutInFile(folder, format, hex({0x007c0006}), still, "a short chunk");
        layoutInFile(folder, format, hex({0, 0, 6, 3, 0, 0, 0, 0}), still, "missing descriptions");
        layoutInFile(folder, format, hex({0, 0, 6, 3, 0, 0, 0, 0, 3, 0, 0, 0, 0, 2, 0, 0, 0,
                                          0, 4, 0, 0, 0, 0, 5, 0, 0, 0, 0, 6, 0, 0, 0, 0}),
                     still, "the same speaker twice");
        layoutInFile(folder, format, hex({0, 0, 2, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0}), {0, 1},
                     "stereo never moves");
    }
}
// An Ogg file whose sound fits in one page could not be read from most positions.
void shortOggFiles() {
    const std::filesystem::path folder = CYAUDIO_TEST_CHANNEL_FILES;
    for (const char* name : {"tones-5.1.ogg", "tones-7.1.ogg"}) {
        AudioFileInfo info;
        const auto whole = readAll(folder / name, info);
        AudioBuffer<float> part;
        ok(part.resize(info.channels, 64));
        for (std::size_t at = 0; at + 64 <= info.frames; at += 97) {
            AudioFileReader reader;
            ok(reader.open(folder / name, 64));
            std::size_t got = 0;
            ok(reader.read(at, part.block(), got));
            require(got == 64, "a short Ogg file is read from any position");
            for (std::size_t ch = 0; ch < info.channels; ++ch)
                for (std::size_t i = 0; i < 64; ++i)
                    require(within(part.block().channel(ch)[i], whole.block().channel(ch)[at + i]),
                            "the same sound from any position");
        }
    }
}
// A chained Ogg file: each stream has its own order, for its own count.
void chainedStreams(const Folder& folder) {
    const auto fixtures = std::filesystem::path(CYAUDIO_TEST_CHANNEL_FILES);
    const auto stereo = folder.root / "tones-2.ogg"; // From writtenFiles.
    const auto path = folder.root / "chained.ogg";
    AudioFileInfo first;
    (void)readAll(fixtures / "tones-5.1.ogg", first);
    std::ofstream(path, std::ios::binary) << bytes(fixtures / "tones-5.1.ogg") << bytes(stereo);
    AudioFileInfo info;
    const auto sound = readAll(path, info);
    require(info.channels == 6 && info.frames > first.frames, "both streams are there");
    const auto second = sound.block().subBlock(std::size_t(first.frames) + 256, 3000);
    for (std::size_t ch = 0; ch < 6; ++ch)
        for (std::size_t t = 0; t < 2; ++t) {
            const auto level = toneLevel(second.channel(ch), toneOf[t], info.sampleRate);
            require(t == ch ? level > .15 : level < .02, "a stereo stream stays left and right");
        }
}
} // namespace
void channelFormatsRegression() {
    Folder folder;
    names();
    sources<float>(folder);
    sources<double>(folder);
    impulses<float>(folder);
    impulses<double>(folder);
    samples<float>();
    samples<double>();
    referenceFiles();
    shortOggFiles();
    writtenFiles(folder);
    layoutsInFiles(folder);
    chainedStreams(folder);
}
