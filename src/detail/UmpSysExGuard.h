#pragma once
#include "cyaudio/midi/Ump.h"
#include <array>
#include <bitset>
namespace cyaudio::detail {
// SysEx in UMP is a run of packets. Once one is lost, the rest of that message is refused until
// the next one starts: a receiver then sees an unfinished message, never a shortened one that
// looks complete. SysEx7 has one run per group, SysEx8 one per group and stream.
class UmpSysExGuard {
  public:
    // False for a fragment of a message that already lost one.
    bool accept(const UmpPacket& p) noexcept {
        if (!fragment(p))
            return true;
        auto broken = flag(p);
        if (p.status() < 2) // 0 complete message, 1 start.
            broken = false;
        return !broken;
    }
    void lost(const UmpPacket& p) noexcept {
        if (fragment(p) && p.status() && p.status() < 3)
            flag(p) = true;
    }
    void reset() noexcept {
        for (auto& group : broken_)
            group.reset();
    }

  private:
    static bool fragment(const UmpPacket& p) noexcept {
        return p.type() == 3 || (p.type() == 5 && p.status() < 4);
    }
    std::bitset<257>::reference flag(const UmpPacket& p) noexcept {
        return broken_[p.group()][p.type() == 3 ? 256 : (p.words[0] >> 8) & 255];
    }
    std::array<std::bitset<257>, 16> broken_{}; // 256 SysEx8 streams, then SysEx7.
};
} // namespace cyaudio::detail
