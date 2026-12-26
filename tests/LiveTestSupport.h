#pragma once
#include <cyaudio/midi/EventRouter.h>
#include <map>
#include <stdexcept>
#include <string>
#include <tuple>
void runRealtimeAudit(void (*)(void*) noexcept, void*);
namespace livetest {
using namespace cydsp;
using namespace cyaudio;
inline void require(bool condition, const std::string& why) {
    if (!condition)
        throw std::runtime_error(why);
}
inline void ok(Status status, const std::string& why = "live status") {
    require(status == Status::ok,
            why + " (status " + std::to_string(static_cast<int>(status)) + ")");
}
inline ProcessEvent noteOn(EventSource s, unsigned channel, unsigned key, std::uint32_t frame = 0,
                           unsigned velocity = 100) {
    return midiEvent(frame, s, midiNoteOn(channel, key, velocity).bytes());
}
inline ProcessEvent noteOff(EventSource s, unsigned channel, unsigned key,
                            std::uint32_t frame = 0) {
    return midiEvent(frame, s, midiNoteOff(channel, key).bytes());
}
inline ProcessEvent controller(EventSource s, unsigned channel, unsigned index, unsigned value,
                               std::uint32_t frame = 0) {
    return midiEvent(frame, s, midiController(channel, index, value).bytes());
}
// An instrument that complains about anything it could not have received legitimately.
class Sink {
  public:
    unsigned attacks = 0, releases = 0, others = 0;
    void take(const ProcessEventBuffer& buffer) {
        std::uint32_t last = 0;
        for (const auto& e : buffer.events()) {
            require(e.frame >= last, "sink event order");
            last = e.frame;
            const auto g = noteGesture(e);
            const Key key{g.note.group, g.note.channel, g.note.key, g.note.noteId};
            ControllerChange c;
            if (g.action == NoteAction::press) {
                ++attacks;
                require(++sounding_[key] == 1, "attack of a note already sounding");
            } else if (g.action != NoteAction::none) {
                ++releases;
                require(sounding_[key]-- == 1, "release of a silent note");
            } else {
                ++others;
                if (controllerChange(e, c) && isPedal(c.index))
                    pedals_[{c.group, c.channel, c.index, 0}] = c.down;
            }
        }
    }
    [[nodiscard]] unsigned sounding() const {
        unsigned n = 0;
        for (const auto& [key, count] : sounding_)
            n += static_cast<unsigned>(count);
        return n;
    }
    [[nodiscard]] unsigned pedals() const {
        unsigned n = 0;
        for (const auto& [key, down] : pedals_)
            n += down;
        return n;
    }

  private:
    using Key = std::tuple<int, int, int, int>;
    std::map<Key, int> sounding_;
    std::map<Key, bool> pedals_;
};
} // namespace livetest
