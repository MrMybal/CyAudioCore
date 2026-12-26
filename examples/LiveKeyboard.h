#pragma once
// What a CyAPL "ClavierStudio" controller will do, written by hand on CyAudioCore::Core alone.
// Clocks, inputs and destinations are simulated: no device, file or network port is used.
//
// Notes below the split go to the bass, transposed; the others go to the lead. Controller 21
// and a tablet drive the volume of the selected track, a button on the tablet starts playback.
// Musical choices and names live here, in the application, and not in the library.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cyaudio/control/Control.h>
#include <cyaudio/midi/EventRouter.h>
#include <cyaudio/midi/MidiInputBank.h>
#include <cyaudio/modules/EventModule.h>
#include <cyaudio/synthesis/VoiceModule.h>
#include <memory>
#include <new>
#include <numbers>
#include <vector>
namespace live {
using cyaudio::Status;
// The application resolves names and OSC addresses to numbers before anything reaches audio.
enum Port : std::uint16_t { firstKeyboard, secondKeyboard, tablet, portCount };
enum Destination : std::size_t { bass, lead, destinationCount };
// "track/selected/volume", "transport/play"
enum Target : std::uint32_t { selectedVolume, transportPlay, targetCount };
// "/surface/play", "/surface/volume"
enum OscControl : std::uint32_t { oscPlay = 1, oscVolume };

// One immutable version of the rule. Its only state is whether each button is down, which a
// newer version takes over.
class KeyboardRule {
  public:
    KeyboardRule(int split, int transposition) : split_(split), transposition_(transposition) {}
    // The caller hands the result to EventModuleHost::publish, which then owns the rule.
    static cyaudio::EventModule create(int split, int transposition) noexcept {
        cyaudio::EventModule m;
        m.context = new (std::nothrow) KeyboardRule(split, transposition);
        if (!m.context)
            return m; // Without an event function publish refuses it.
        m.event = [](void* self, const cyaudio::ProcessEvent& e,
                     cyaudio::EventContext& context) noexcept {
            return static_cast<KeyboardRule*>(self)->event(e, context);
        };
        m.state.kind = 0x4c4b5231; // Changes with the meaning of the bytes.
        m.state.bytes = sizeof(down_);
        m.state.save = [](void* self, std::size_t, std::span<std::byte> out) noexcept {
            std::memcpy(out.data(), &static_cast<KeyboardRule*>(self)->down_, out.size());
            return true;
        };
        m.state.load = [](void* self, std::size_t, std::span<const std::byte> in) noexcept {
            std::memcpy(&static_cast<KeyboardRule*>(self)->down_, in.data(), in.size());
            return true;
        };
        m.destroy = [](void* self) noexcept { delete static_cast<KeyboardRule*>(self); };
        return m;
    }

  private:
    cyaudio::EventClaim event(const cyaudio::ProcessEvent& e,
                              cyaudio::EventContext& context) noexcept {
        using cyaudio::EventClaim;
        if (e.kind == cyaudio::ProcessEventKind::sourceReleased) {
            if (e.source.port < portCount)
                down_[e.source.port] = 0;
            return EventClaim::passed;
        }
        const auto gesture = cyaudio::noteGesture(e);
        if (gesture.action == cyaudio::NoteAction::press) {
            auto note = e;
            const bool low = gesture.note.key < split_;
            if (low && cyaudio::transposeNote(note, transposition_) != Status::ok)
                return EventClaim::claimed; // Outside 0..127: nothing to play or release.
            (void)context.router->send(low ? bass : lead, e, note);
            return EventClaim::claimed;
        }
        if (gesture.action != cyaudio::NoteAction::none) {
            (void)context.router->release(e); // Whatever this key really played.
            return EventClaim::claimed;
        }
        cyaudio::NoteAddress address;
        if (cyaudio::noteAddress(e, address)) {
            (void)context.router->follow(e);
            return EventClaim::claimed;
        }
        cyaudio::ControlChange change;
        change.origin = e.source.port;
        change.renderFrame = context.renderFrame + e.frame;
        cyaudio::ControllerChange controller;
        if (cyaudio::controllerChange(e, controller) && controller.index == 21) {
            change.target = selectedVolume;
            change.value = controller.value;
            (void)context.commands->post(change);
            return EventClaim::claimed;
        }
        if (e.kind == cyaudio::ProcessEventKind::control && e.source.port < portCount) {
            if (e.id == oscVolume) {
                change.target = selectedVolume;
                change.value = e.value;
                (void)context.commands->post(change);
                return EventClaim::claimed;
            }
            if (e.id == oscPlay) {
                const std::uint8_t now = e.value > .5;
                if (now && !down_[e.source.port]) {
                    change.target = transportPlay;
                    change.value = 1;
                    change.gesture = cyaudio::ControlGesture::press;
                    (void)context.commands->post(change);
                }
                down_[e.source.port] = now;
                return EventClaim::claimed;
            }
        }
        return EventClaim::passed;
    }
    int split_, transposition_;
    std::array<std::uint8_t, portCount> down_{};
};
// What the track does with everything the rule leaves alone.
inline cyaudio::EventClaim usualRouting(void*, const cyaudio::ProcessEvent& e,
                                        cyaudio::EventContext& context) noexcept {
    using cyaudio::EventClaim;
    if (e.kind == cyaudio::ProcessEventKind::sourceReleased ||
        e.kind == cyaudio::ProcessEventKind::control)
        return EventClaim::passed;
    const auto action = cyaudio::noteGesture(e).action;
    (void)(action == cyaudio::NoteAction::release || action == cyaudio::NoteAction::choke
               ? context.router->release(e)
               : context.router->send(lead, e));
    return EventClaim::claimed;
}
// Two harmonics, a little more of the second one on the right. The phases are the state of a
// voice: a version with another brightness goes on from them without a click.
class PairedTone {
  public:
    PairedTone(double sampleRate, std::size_t voices, double brightness)
        : phases_(voices), rate_(sampleRate), brightness_(brightness) {}
    static cyaudio::VoiceModule<float> create(double sampleRate, std::size_t voices,
                                              double brightness) {
        cyaudio::VoiceModule<float> m;
        m.context = new PairedTone(sampleRate, voices, brightness);
        m.channels = 2;
        m.voices = voices;
        m.start = [](void* self, const cyaudio::SynthVoiceInfo& v) noexcept {
            static_cast<PairedTone*>(self)->phases_[v.index] = 0;
        };
        m.render = [](void* self, const cyaudio::SynthVoiceInfo& v,
                      cyaudio::AudioBlock<float> out) noexcept {
            auto& tone = *static_cast<PairedTone*>(self);
            auto& phase = tone.phases_[v.index];
            for (std::size_t i = 0; i < out.frames(); ++i) {
                const auto first = std::sin(phase), second = std::sin(2 * phase) * tone.brightness_;
                out.channel(0)[i] = static_cast<float>(first + second * .5);
                out.channel(1)[i] = static_cast<float>(first + second);
                phase = std::fmod(phase + 2 * std::numbers::pi * v.frequency / tone.rate_,
                                  2 * std::numbers::pi);
            }
            return Status::ok;
        };
        m.state.kind = 0x50543031;
        m.state.bytes = sizeof(double);
        m.state.save = [](void* self, std::size_t voice, std::span<std::byte> out) noexcept {
            std::memcpy(out.data(), &static_cast<PairedTone*>(self)->phases_[voice], out.size());
            return true;
        };
        m.state.load = [](void* self, std::size_t voice, std::span<const std::byte> in) noexcept {
            std::memcpy(&static_cast<PairedTone*>(self)->phases_[voice], in.data(), in.size());
            return true;
        };
        m.destroy = [](void* self) noexcept { delete static_cast<PairedTone*>(self); };
        return m;
    }

  private:
    std::vector<double> phases_;
    double rate_, brightness_;
};
// Audio side: everything between the input ports and the stereo output.
class Engine {
  public:
    static constexpr std::size_t voices = 16;
    Status prepare(const cyaudio::ProcessSpec& spec) {
        spec_ = spec;
        cyaudio::MidiInputBankOptions inputs;
        inputs.ports = portCount;
        cyaudio::EventRouterOptions routing;
        routing.destinations = destinationCount;
        routing.ports = portCount;
        const cyaudio::EventPath paths[] = {rule.path(), {nullptr, nullptr, &usualRouting}};
        cyaudio::VoiceModuleOptions program;
        program.voices = voices;
        program.channels = 2;
        for (const auto status : {bank.prepare(inputs), events_.prepare(), router.prepare(routing),
                                  rule.prepare(), chain.prepare(paths), commands.prepare()})
            if (status != Status::ok)
                return status;
        for (std::size_t i = 0; i < destinationCount; ++i) {
            auto status = tones[i].prepare(program);
            if (status == Status::ok)
                status = synths[i].prepare(spec, voices);
            if (status == Status::ok)
                status = synths[i].setMpeZones(0, 0);
            if (status == Status::ok)
                status = synths[i].setRenderer(tones[i].renderer());
            if (status == Status::ok)
                status = tones[i].publish(PairedTone::create(spec.sampleRate, voices, .3), 1);
            if (status != Status::ok)
                return status;
        }
        return Status::ok;
    }
    // Audio callback. blockNanoseconds is the arrival time that corresponds to the first frame.
    Status process(std::uint64_t blockNanoseconds, cyaudio::AudioBlock<float> out) noexcept {
        const auto frames = static_cast<std::uint32_t>(out.frames());
        events_.reset();
        auto status =
            bank.collect({blockNanoseconds, renderFrame_, spec_.sampleRate}, frames, events_);
        router.begin(frames);
        cyaudio::EventContext context;
        context.frames = frames;
        context.sampleRate = spec_.sampleRate;
        context.renderFrame = renderFrame_;
        context.router = &router;
        context.commands = &commands;
        if (const auto s = chain.process(events_.events(), context); s != Status::ok)
            status = s;
        for (std::size_t i = 0; i < destinationCount; ++i) {
            tones[i].beginBlock(frames);
            const auto s = synths[i].processEvents(out, router.output(i).events(), i != 0);
            if (s != Status::ok)
                status = s;
        }
        renderFrame_ += frames;
        return status;
    }
    [[nodiscard]] std::uint64_t renderFrame() const noexcept {
        return renderFrame_;
    }
    cyaudio::MidiInputBank bank;
    cyaudio::EventModuleHost rule;
    cyaudio::EventChain chain;
    cyaudio::EventRouter router;
    cyaudio::ControlOutbox commands;
    std::array<cyaudio::VoiceModuleHost<float>, destinationCount> tones;
    std::array<cyaudio::Synthesizer<float>, destinationCount> synths;

  private:
    cyaudio::ProcessSpec spec_;
    cyaudio::ProcessEventBuffer events_;
    std::uint64_t renderFrame_ = 0;
};
// Control side: the state of the project and what the surfaces are told about it.
class Host {
  public:
    double volume = .5;
    bool playing = false;
    unsigned volumeChanges = 0, playCommands = 0;
    // Each keyboard shows the volume on 7 bits; the tablet keeps the exact value.
    Status prepare() noexcept {
        cyaudio::ControlFeedbackOptions options;
        options.subscribers = portCount;
        options.targets = targetCount;
        auto status = feedback.prepare(options);
        for (const auto port : {firstKeyboard, secondKeyboard, tablet})
            if (status == Status::ok)
                status = feedback.subscribe(port, selectedVolume, port == tablet ? 0 : 127);
        return status;
    }
    // Mouse, automation and undo use hostOrigin; commands from audio carry their input port.
    void apply(const cyaudio::ControlChange& change) noexcept {
        if (!feedback.accept(change))
            return; // The surface repeats what it was just told.
        if (change.target == transportPlay) {
            playing = true;
            ++playCommands;
            return;
        }
        const auto wanted = std::clamp(change.value, 0.0, 1.0);
        if (wanted == volume)
            return;
        volume = wanted;
        ++volumeChanges;
        auto known = change;
        known.value = volume;
        if (volume != change.value)
            known.origin = cyaudio::hostOrigin; // The sender must learn the corrected value.
        (void)feedback.publish(known);
    }
    void drain(cyaudio::ControlOutbox& commands) noexcept {
        cyaudio::ControlChange change;
        while (commands.next(change))
            apply(change);
    }
    // Hands every pending return to the drivers: midi(port, message) or osc(address, value).
    template <class MidiOut, class OscOut> void sendFeedback(MidiOut&& midi, OscOut&& osc) {
        cyaudio::ControlChange change;
        for (const auto port : {firstKeyboard, secondKeyboard})
            while (feedback.next(port, change))
                midi(port, cyaudio::midiController(
                               1, 21, static_cast<unsigned>(std::lround(change.value * 127))));
        while (feedback.next(tablet, change))
            osc("/surface/volume", change.value);
    }
    cyaudio::ControlFeedback feedback;
};
} // namespace live
