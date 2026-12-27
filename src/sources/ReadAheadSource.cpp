#include "cyaudio/sources/ReadAheadSource.h"
#include "SourceEngine.h"
#include "StreamRunner.h"
#include "core/ChannelConversion.h"
#include "detail/Insight.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <stdexcept>
#include <utility>
namespace cyaudio {
using detail::SourceEngine;
using detail::SourcePlan;
using detail::streamTime;
namespace {
// Playback order of a source: end is followed by first. Equal bounds mean no loop, and a
// position at or after end is outside the loop and simply goes on.
struct LoopRange {
    std::uint64_t first = 0, end = 0;
    bool operator==(const LoopRange&) const = default;
    std::uint64_t untilWrap(std::uint64_t frame) const noexcept {
        return frame < end ? end - frame : std::numeric_limits<std::uint64_t>::max();
    }
    std::uint64_t advance(std::uint64_t frame, std::uint64_t count) const noexcept {
        const auto left = untilWrap(frame);
        return count < left ? frame + count : first + (count - left) % (end - first);
    }
};
// The stream counts the frames played since the last seek: unlike source frames, its positions
// never go back in a loop.
struct StreamRequest {
    enum class Kind { seek, loop, rest };
    Kind kind = Kind::seek;
    std::uint64_t frame = 0, position = 0; // Where the consumer is.
    std::uint64_t ready = 0;               // Frames from there that the kept beginning plays.
    std::uint64_t held = 0;                // The same, with those that overlap the next pages.
    std::uint32_t epoch = 0;
    std::uint32_t branch = 0; // The one the consumer plays; 0 before the first page.
    LoopRange loop;
};
// A page in the queue to the consumer. The serial tells whether it is still for the taking.
struct Published {
    std::size_t index = 0;
    std::uint32_t serial = 0;
};
struct CueOrder {
    std::uint64_t first = 0;
    std::size_t frames = 0;
    std::uint32_t serial = 0;
};
constexpr auto noPage = std::numeric_limits<std::size_t>::max();
constexpr auto never = std::numeric_limits<std::uint64_t>::max();
constexpr std::size_t longestFade = 256, reservePages = 3, essentialPages = 3;
constexpr std::int64_t second = 1000000000;
// Page indices in stream order, for one thread.
class PageList {
  public:
    void prepare(std::size_t capacity) {
        items_.resize(capacity);
    }
    [[nodiscard]] std::size_t count() const noexcept {
        return count_;
    }
    [[nodiscard]] std::size_t operator[](std::size_t i) const noexcept {
        return items_[(first_ + i) % items_.size()];
    }
    void push(std::size_t index) noexcept {
        items_[(first_ + count_++) % items_.size()] = index;
    }
    std::size_t pop() noexcept {
        const auto index = items_[first_];
        first_ = (first_ + 1) % items_.size();
        --count_;
        return index;
    }
    void swap(PageList& other) noexcept {
        items_.swap(other.items_);
        std::swap(first_, other.first_);
        std::swap(count_, other.count_);
    }

  private:
    std::vector<std::size_t> items_;
    std::size_t first_ = 0, count_ = 0;
};
} // namespace
// The worker renders the stream page by page. A new time map, or a kept beginning, starts a new
// branch of the stream: its first pages repeat positions that the consumer can already play, and
// the consumer goes from one to the other with a short fade once it holds enough of both. The
// worker starts another branch only when the consumer has adopted the last one.
template <Sample T> struct ReadAheadSource<T>::State final : detail::StreamJob {
    struct Page {
        AudioBuffer<T> audio;
        std::uint64_t start = 0, first = 0; // Position in the stream, and source frame there.
        LoopRange loop;
        std::size_t count = 0;
        std::uint32_t epoch = 0, branch = 0;
        bool fade = false; // Its branch does not sound exactly like the one before.
    };
    struct Head {
        AudioBuffer<T> audio;
        std::uint64_t first = 0;
        std::size_t count = 0, bytes = 0;
        std::atomic<std::uint32_t> map{0}; // The time map it was rendered with.
    };
    struct View {
        const Page* page = nullptr;
        const Head* head = nullptr;
        std::size_t offset = 0, frames = 0;
        const T* channel(std::size_t ch) const noexcept {
            return (page ? page->audio : head->audio).block().channel(ch).data() + offset;
        }
    };
    // Set by prepare.
    detail::SourceShape shape;
    std::size_t pageFrames = 0, pageCount = 0, reserve = 0, overlap = 0, pageBytes = 0;
    double rate = 0;
    VectorOps ops;
    std::vector<Page> pages;
    detail::SourcePools<T> ownPools;
    detail::SourcePools<T>* pools = &ownPools;
    std::unique_ptr<SourceStretchProcessor<T>> provider;
    // Between the threads.
    SpscQueue<std::size_t> free;
    SpscQueue<Published> ready;
    // One per page: the serial of its publication, or 0. The consumer takes a page, or the
    // worker takes it back when the source goes to rest, by setting it to 0.
    std::unique_ptr<std::atomic<std::uint32_t>[]> published;
    SpscQueue<StreamRequest> requests;
    SpscQueue<Head*> spent;
    std::atomic<SourcePlan*> planMail{nullptr};
    std::atomic<CueOrder*> cueMail{nullptr};
    std::atomic<Head*> headSlot{nullptr};    // Empty while the consumer plays it.
    std::atomic<std::uint64_t> headState{0}; // Serials of the cue and map in memory.
    std::atomic<std::uint64_t> frames{0};    // Of the last map.
    std::atomic<std::uint32_t> map{0};       // Serial of the last map.
    std::atomic<std::uint32_t> ack{0}, failure{0}, prefetched{0}, adopted{0}, misses{0};
    std::atomic<std::uint64_t> consumed{0}, produced{0}; // Stream positions.
    std::atomic<std::int64_t> playAt{0};                 // When position 0 is played.
    // Control thread.
    SourceStretchInfo policy;
    detail::ClipFit clipFit;
    std::uint32_t cueSerial = 0;
    bool cueWanted = false;
    // Audio consumer. After a short read the transport can retry at the end of the valid
    // prefix or skip the silent tail. Both positions continue the same worker stream.
    std::uint64_t expected = 0, afterUnderrun = 0, expectedAt = 0, afterUnderrunAt = 0;
    std::uint64_t cacheStart = 0; // Stream position the worker can fill its free pages from.
    std::size_t shortReadFrames = 0;
    LoopRange loop; // The worker receives it with each request.
    std::uint32_t epoch = 0, seekEpoch = 0, incomingEpoch = 0, branch = 0;
    PageList current, incoming; // The branch that plays, and the one that will.
    Head* head = nullptr;
    std::uint64_t headUntil = 0; // The head plays up to this stream position.
    std::size_t fadeLeft = 0, fadeLength = 1;
    // requested: the worker follows this stream. resting: it has nothing to give back.
    bool requested = false, released = false, resting = true;
    // Worker.
    std::unique_ptr<SourcePlan> plan, later; // The one that plays, and the one that waits.
    detail::FrameRange change;               // What differs between the two.
    std::unique_ptr<SourceEngine<T>> engine;
    std::size_t engineBytes = 0;
    std::vector<std::size_t> spare;
    std::size_t allocated = 0;
    LoopRange range;
    std::uint64_t next = 0, position = 0;              // Source frame and stream position to fill.
    std::uint64_t originFrame = 0, originPosition = 0; // A known point of the path.
    std::uint64_t branchStart = 0, branchLimit = 0;    // Its start, and the end of the one before.
    std::uint64_t limit = never;                       // Where the present map must stop.
    std::uint32_t generation = 0, stream = 0;          // Epoch and branch being filled.
    std::int64_t startCost = 0; // Nanoseconds to fill the first page of a branch.
    std::size_t extended = 0;
    std::uint32_t serial = 0; // Of the last published page.
    bool active = false, pending = false, fadeIn = false, starting = false;
    CueOrder cue;
    Head* lastHead = nullptr;
    bool headWanted = false;
    std::int64_t headDue = 0;
    detail::StreamRunner runner;

    ~State() {
        runner.stop();
        runner.reading(false);
        engine.reset();
        delete planMail.load(std::memory_order_acquire);
        delete cueMail.load(std::memory_order_acquire);
        auto bytes = engineBytes + allocated * pageBytes;
        const auto drop = [&](Head* old) {
            bytes += old ? old->bytes : 0;
            delete old;
        };
        Head* old = nullptr;
        while (spent.pop(old))
            drop(old);
        drop(headSlot.load(std::memory_order_acquire));
        drop(head);
        runner.give(bytes);
    }

    // ---- Audio consumer ----

    bool since(std::uint32_t value, std::uint32_t reference) const noexcept {
        return static_cast<std::int32_t>(value - reference) >= 0;
    }
    void release(std::size_t index) noexcept {
        (void)free.push(index);
        released = true;
    }
    void signal(std::uint64_t at) noexcept {
        released = false;
        if (!runner.shared()) {
            runner.signal(0);
            return;
        }
        const auto start = streamTime() - std::int64_t(double(at) * 1e9 / rate);
        playAt.store(start, std::memory_order_relaxed);
        runner.signal(dueAt(produced.load(std::memory_order_relaxed)));
    }
    std::int64_t dueAt(std::uint64_t at) const noexcept {
        return playAt.load(std::memory_order_relaxed) + std::int64_t(double(at) * 1e9 / rate);
    }
    // The frames that the kept beginning can play from this one, in playback order.
    std::uint64_t inHead(std::uint64_t frame) const noexcept {
        const auto end = head->first + head->count;
        if (frame < head->first || frame >= end)
            return 0;
        const auto left = end - frame, wrap = loop.untilWrap(frame);
        if (wrap > left || loop.first < head->first || loop.first >= end)
            return std::min(left, wrap);
        return std::max<std::uint64_t>(wrap, head->count); // It holds the whole loop.
    }
    void returnHead() noexcept {
        if (!head)
            return;
        Head* none = nullptr;
        if (!headSlot.compare_exchange_strong(none, head, std::memory_order_acq_rel))
            (void)spent.push(head); // The worker has made another one.
        head = nullptr;
        headUntil = 0;
        released = true;
    }
    std::uint64_t overlapOf(std::uint64_t held) const noexcept {
        return shape.stretched() ? std::min<std::uint64_t>(held, overlap) : 0;
    }
    // False when the queue is full, because the worker is late. What the kept beginning holds
    // plays all the same, and the next read asks again.
    bool request(std::uint64_t frame, std::int64_t startsIn = 0) noexcept {
        returnHead();
        head = headSlot.exchange(nullptr, std::memory_order_acq_rel);
        auto held = std::uint64_t(0);
        if (head &&
            head->map.load(std::memory_order_acquire) == map.load(std::memory_order_acquire))
            held = inHead(frame);
        if (!held)
            returnHead();
        const auto covered = held - overlapOf(held);
        consumed.store(0, std::memory_order_release);
        playAt.store(streamTime() + startsIn, std::memory_order_relaxed);
        requested =
            requests.push({StreamRequest::Kind::seek, frame, 0, covered, held, epoch + 1, 0, loop});
        if (requested)
            resting = false;
        else if (!held) {
            runner.signal(streamTime());
            return false;
        }
        epoch = seekEpoch = incomingEpoch = epoch + 1;
        expected = afterUnderrun = frame;
        expectedAt = afterUnderrunAt = 0;
        cacheStart = covered;
        headUntil = held;
        fadeLeft = 0;
        branch = 0;
        clear(current);
        clear(incoming);
        gather();
        released = false;
        runner.signal(dueAt(covered));
        return requested;
    }
    void clear(PageList& list) noexcept {
        while (list.count())
            release(list.pop());
    }
    // Sorts the published pages. Those of an earlier seek, or of a branch that has been
    // replaced, go straight back.
    void gather() noexcept {
        Published entry;
        for (std::size_t i = 0; i < ready.capacity() && ready.pop(entry); ++i) {
            const auto index = entry.index;
            if (!published[index].compare_exchange_strong(entry.serial, 0,
                                                          std::memory_order_acq_rel))
                continue;
            const auto& page = pages[index];
            if (!since(page.epoch, seekEpoch) ||
                (page.branch != branch && !since(page.epoch, incomingEpoch))) {
                release(index);
                continue;
            }
            if (!branch && !headUntil) { // The first page after a seek: nothing plays yet.
                branch = page.branch;
                adopted.store(branch, std::memory_order_release);
            }
            if (page.branch == branch) {
                current.push(index);
                continue;
            }
            if (incoming.count() && pages[incoming[0]].branch != page.branch)
                clear(incoming);
            incoming.push(index);
        }
    }
    View pageView(PageList& list, std::uint64_t frame, std::uint64_t at) noexcept {
        while (list.count()) {
            const auto& page = pages[list[0]];
            const auto end = page.start + page.count;
            if (at >= end) {
                if (&list == &current)
                    cacheStart = end;
                release(list.pop());
                continue;
            }
            const bool early = at < page.start;
            if (early && page.epoch == epoch)
                return {};
            // Pages read for an earlier loop are dropped from the point where the loops differ.
            const auto offset = early ? 0 : static_cast<std::size_t>(at - page.start);
            if (early || page.loop.advance(page.first, offset) != frame) {
                if (&list == &current)
                    cacheStart = at;
                release(list.pop());
                continue;
            }
            return {&page, nullptr, offset,
                    static_cast<std::size_t>(
                        std::min<std::uint64_t>(page.count - offset, page.loop.untilWrap(frame)))};
        }
        return {};
    }
    View oldView(std::uint64_t frame, std::uint64_t at) noexcept {
        if (!head)
            return pageView(current, frame, at);
        const auto end = head->first + head->count;
        if (at >= headUntil || frame < head->first || frame >= end)
            return {};
        return {nullptr, head, static_cast<std::size_t>(frame - head->first),
                static_cast<std::size_t>(
                    std::min({headUntil - at, end - frame, loop.untilWrap(frame)}))};
    }
    std::uint64_t ahead(const PageList& list, std::uint64_t at) const noexcept {
        auto end = at;
        for (std::size_t i = 0; i < list.count() && pages[list[i]].start <= end; ++i)
            end = std::max(end, pages[list[i]].start + pages[list[i]].count);
        return end - at;
    }
    void adopt() noexcept {
        clear(current);
        returnHead();
        current.swap(incoming);
        branch = pages[current[0]].branch;
        cacheStart = pages[current[0]].start;
        fadeLeft = 0;
        adopted.store(branch, std::memory_order_release);
        released = true;
    }
    std::size_t read(std::uint64_t first, std::uint64_t start, AudioBlock<T> out,
                     std::size_t wanted) noexcept {
        std::size_t count = 0;
        while (count < wanted) {
            gather();
            const auto frame = first + count, at = start + count;
            const auto old = oldView(frame, at);
            const auto fresh = pageView(incoming, frame, at);
            if (fresh.frames && (!old.frames || !fresh.page->fade)) {
                adopt();
                continue;
            }
            auto n = std::min(wanted - count, old.frames);
            if (fresh.frames && !fadeLeft) {
                const auto length =
                    std::min<std::uint64_t>(overlap, head ? headUntil - at : ahead(current, at));
                if (ahead(incoming, at) >= length)
                    fadeLeft = fadeLength = static_cast<std::size_t>(length);
            }
            if (fresh.frames && fadeLeft) {
                n = std::min({n, fresh.frames, fadeLeft});
                const auto done = fadeLength - fadeLeft;
                for (std::size_t ch = 0; ch < out.channels(); ++ch) {
                    const auto target = out.channel(ch).subspan(count, n);
                    const T *a = old.channel(ch), *b = fresh.channel(ch);
                    for (std::size_t i = 0; i < n; ++i) {
                        const auto x = T(done + i + 1) / T(fadeLength + 1);
                        const auto weight = x * x * (3 - 2 * x);
                        target[i] = a[i] + (b[i] - a[i]) * weight;
                    }
                }
                count += n;
                fadeLeft -= n;
                if (!fadeLeft)
                    adopt();
                continue;
            }
            if (!n)
                break;
            if (incoming.count() && pages[incoming[0]].start > at)
                n = static_cast<std::size_t>(
                    std::min<std::uint64_t>(n, pages[incoming[0]].start - at));
            for (std::size_t ch = 0; ch < out.channels(); ++ch)
                (void)ops.copy(std::span<const T>(old.channel(ch), n),
                               out.channel(ch).subspan(count, n));
            count += n;
            if (old.page && old.offset + n == old.page->count) {
                cacheStart = old.page->start + old.page->count;
                release(current.pop());
            }
        }
        return count;
    }

    // ---- Worker ----

    std::uint64_t frameAt(std::uint64_t at) const noexcept {
        return range.advance(originFrame, at - originPosition);
    }
    // First stream position, from this one, that plays one of these frames.
    std::uint64_t reach(std::uint64_t at, detail::FrameRange frames_) const noexcept {
        const auto frame = frameAt(at);
        const auto wrap = range.untilWrap(frame);
        const auto end = wrap == never ? never : range.end;
        if (std::max(frame, frames_.first) < std::min(end, frames_.end))
            return at + (std::max(frame, frames_.first) - frame);
        if (wrap != never && std::max(range.first, frames_.first) < std::min(end, frames_.end))
            return at + wrap + (std::max(range.first, frames_.first) - range.first);
        return never;
    }
    const SourcePlan& newest() const noexcept {
        return later ? *later : *plan;
    }
    void freeHead(Head* old) noexcept {
        if (!old)
            return;
        if (old == lastHead)
            lastHead = nullptr;
        const auto bytes = old->bytes;
        delete old;
        runner.give(bytes);
    }
    void receivePlan() noexcept {
        std::unique_ptr<SourcePlan> mail(planMail.exchange(nullptr, std::memory_order_acq_rel));
        if (!mail)
            return;
        if (lastHead && !headWanted) {
            const auto other = sourcePlanDifference(shape, newest(), *mail);
            if (other.first < lastHead->first + lastHead->count && lastHead->first < other.end) {
                headWanted = true;
                headDue = streamTime() + second;
            } else
                lastHead->map.store(mail->serial, std::memory_order_release);
        }
        change = sourcePlanDifference(shape, *plan, *mail);
        extended = 0;
        later = std::move(mail);
    }
    void receiveCue() noexcept {
        const std::unique_ptr<CueOrder> mail(cueMail.exchange(nullptr, std::memory_order_acq_rel));
        if (!mail)
            return;
        cue = *mail;
        headWanted = cue.frames != 0;
        headDue = streamTime() + second;
        if (!headWanted)
            lastHead = nullptr;
    }
    void receive() noexcept {
        for (std::size_t index = 0; free.pop(index);)
            spare.push_back(index);
        Head* old = nullptr;
        while (spent.pop(old))
            freeHead(old);
        StreamRequest request;
        bool changed = false, sought = false;
        for (std::size_t i = 0; i < requests.capacity() && requests.pop(request); ++i) {
            changed = true;
            generation = request.epoch;
            if (request.kind == StreamRequest::Kind::rest) {
                active = pending = false;
                // Published after the consumer had looked for the last time.
                for (std::size_t p = 0; p < pages.size(); ++p)
                    if (published[p].exchange(0, std::memory_order_acq_rel))
                        spare.push_back(p);
                continue;
            }
            if (request.kind == StreamRequest::Kind::seek) {
                position = request.ready;
                next = request.loop.advance(request.frame, position);
                prefetched.store(static_cast<std::uint32_t>(position), std::memory_order_relaxed);
                ++stream;
                branchStart = position;
                branchLimit = request.held;
                pending = request.held != 0;
                fadeIn = pending && shape.stretched();
                sought = starting = true;
                if (engine)
                    engine->restart();
            } else {
                const auto wraps = range == request.loop
                                       ? never
                                       : std::min(range.untilWrap(request.frame),
                                                  request.loop.untilWrap(request.frame));
                auto kept = position > request.position ? position - request.position : 0;
                if (pending && request.branch != stream) {
                    // The consumer drops the branch it has not started. Its start moves back to
                    // the first wrap that only one of the two loops makes.
                    if (!request.branch) {
                        kept = request.ready;
                        branchLimit = request.position + request.held;
                    } else {
                        kept = std::min(std::max(branchStart, request.position) - request.position,
                                        wraps);
                        if (wraps != never)
                            branchLimit = std::min(branchLimit, request.position + wraps);
                    }
                    ++stream;
                    branchStart = request.position + kept;
                } else {
                    // The published frames stay good up to that wrap. Go on from there, or from
                    // the end of what is published.
                    kept = std::min(kept, wraps);
                }
                next = request.loop.advance(request.frame, kept);
                position = request.position + kept;
            }
            range = request.loop;
            originFrame = request.frame;
            originPosition = request.position;
            produced.store(position, std::memory_order_relaxed);
            active = true;
        }
        // After the requests: a map given before a seek is there when the seek is seen.
        receivePlan();
        receiveCue();
        if (!cue.frames && !lastHead) // Given back after uncue.
            freeHead(headSlot.exchange(nullptr, std::memory_order_acq_rel));
        if (later && (sought || !active))
            usePlan();
        if (changed) {
            failure.store(0, std::memory_order_relaxed);
            ack.store(generation, std::memory_order_release);
        }
    }
    void usePlan() noexcept {
        const auto differs = [&](std::uint64_t frame) {
            return plan->at(frame).sourceFrame != later->at(frame).sourceFrame;
        };
        // What is left to render continues the sound, unless the maps are already apart there.
        if (active && (differs(next) || differs(next + plan->reach.ahead)))
            engine->restart();
        plan = std::move(later);
        limit = never;
        extended = 0;
    }
    // Stream frames that a new branch needs before the consumer comes to it.
    std::uint64_t guard() const noexcept {
        return pageFrames + std::uint64_t(3 * double(startCost) * rate / 1e9);
    }
    void branchAt(std::uint64_t start) noexcept {
        position = start;
        next = frameAt(start);
        starting = true;
        engine->restart();
    }
    // Goes from the present map to the one that waits, as soon as it can be done well.
    void changePlan() noexcept {
        limit = never;
        if (pending)
            return;
        const auto here = std::max(consumed.load(std::memory_order_acquire), originPosition);
        auto start = here;
        const auto asked =
            later->from == soon ? never : reach(here, {later->from, later->from + 1});
        if (asked != never)
            start = asked;
        auto first = reach(start, change);
        if (first == never) {
            if (asked == never)
                return usePlan(); // Nothing that is played changes.
            first = asked;
        }
        // The two maps part at first, or jump there from one to the other.
        const bool jump = first == asked && change.first < later->from && later->from < change.end;
        if (first >= position) {
            if (next >= plan->frames)
                return usePlan();
            if (!jump) {
                limit = first;
                if (first == position)
                    usePlan();
            }
            return;
        }
        // The present map goes on until there is enough of it for the fade, and to play while
        // the new one starts.
        const auto fill = std::min<std::uint64_t>(pageCount / 2, pageCount - 1) * pageFrames;
        if (next < plan->frames && ((jump && position < first + overlap) ||
                                    (position < here + fill && extended < pageCount)))
            return;
        const auto last = position > overlap ? position - overlap : 0;
        start = std::max({here, first, std::min(here + guard(), last)});
        usePlan();
        const auto end = position;
        if (frameAt(start) >= plan->frames) { // The new timeline is already over there.
            branchAt(start);
            return;
        }
        branchLimit = end;
        branchStart = start;
        branchAt(start);
        ++stream;
        pending = fadeIn = true;
    }
    // The consumer has come past a branch before it was there. It still plays the one before:
    // start again further on.
    void catchUp() noexcept {
        const auto here = consumed.load(std::memory_order_acquire);
        const auto start = here + 2 * guard();
        if (position <= here && start + overlap <= branchLimit)
            branchAt(branchStart = start);
    }
    std::int64_t step() noexcept override {
        receive();
        runner.reading(active && !ended());
        if (active) {
            if (pending && adopted.load(std::memory_order_acquire) == stream)
                pending = false;
            if (later)
                changePlan();
            if (pending)
                catchUp();
            const auto index = pageToFill();
            if (index != noPage)
                return fillPage(index);
        }
        if (headWanted && headAllowed())
            return renderHead();
        settle();
        return requests.peek() ? streamTime() : idle;
    }
    bool ended() const noexcept {
        return next >= plan->frames && !later;
    }
    std::size_t pageToFill() noexcept {
        // Under a memory limit, a source that holds more than its part gives pages back as they
        // are played.
        const auto part = std::max<std::size_t>(runner.share() / pageBytes, 1);
        if (allocated > part)
            freePages(allocated - part);
        if (next >= plan->frames || position >= limit || spare.size() <= (pending ? 0 : reserve))
            return noPage;
        const auto index = spare.back();
        if (!pages[index].audio.block().frames()) {
            if (allocated >= part)
                return noPage;
            if (!runner.take(pageBytes, allocated < essentialPages))
                return noPage; // Signalled when a page or some memory comes back.
            if (pages[index].audio.resize(shape.channels, pageFrames) != Status::ok) {
                runner.give(pageBytes);
                fail(Status::allocation_failed);
                return noPage;
            }
            ++allocated;
        }
        spare.pop_back();
        return index;
    }
    void freePages(std::size_t most) noexcept {
        std::size_t count = 0;
        for (std::size_t i = 0; i < spare.size() && count < most; ++i)
            if (auto& audio = pages[spare[i]].audio; audio.block().frames()) {
                audio = {};
                ++count;
            }
        // Those still allocated are used first, from the end.
        std::stable_partition(spare.begin(), spare.end(), [&](std::size_t index) {
            return !pages[index].audio.block().frames();
        });
        allocated -= count;
        runner.give(count * pageBytes);
    }
    void fail(Status status) noexcept {
        failure.store(static_cast<std::uint32_t>(status), std::memory_order_release);
        active = pending = false;
    }
    // The memory limit is not a failure: would_block, and the work resumes later.
    Status openEngine(SourceEngine<T>& which, std::size_t& bytes,
                      const SourcePlan& wanted) noexcept {
        const auto needed = which.bytes(wanted);
        if (needed > bytes) {
            if (!runner.take(needed - bytes, true))
                return Status::would_block;
            bytes = needed;
        }
        const bool wasOpen = which.isOpen();
        const auto status = which.open(wanted);
        if (which.isOpen() != wasOpen)
            runner.fileOpened(!wasOpen);
        return status;
    }
    void closeEngine(SourceEngine<T>& which, std::size_t& bytes) noexcept {
        if (which.isOpen())
            runner.fileOpened(false);
        which.close();
        runner.give(std::exchange(bytes, 0));
    }
    // Fills the page in playback order and moves following past it. After an error, the page
    // keeps the frames read before it.
    Status fill(Page& page, std::uint64_t& following) noexcept {
        page.first = following;
        page.loop = range;
        page.count = 0;
        const auto length = range.end - range.first;
        const auto most =
            static_cast<std::size_t>(std::min<std::uint64_t>(pageFrames, limit - position));
        while (page.count < most && following < plan->frames) {
            const auto n = std::size_t(std::min<std::uint64_t>(
                {most - page.count, plan->frames - following, range.untilWrap(following)}));
            auto out = page.audio.block().subBlock(page.count, n);
            // A short loop comes back to frames this page already holds.
            if (length && page.count >= length &&
                range.advance(page.first, page.count - length) == following) {
                const auto turn = page.audio.block().subBlock(page.count - std::size_t(length), n);
                for (std::size_t ch = 0; ch < shape.channels; ++ch)
                    (void)ops.copy(turn.channel(ch), out.channel(ch));
            } else {
                const auto r = engine->render(*plan, following, out);
                if (r != Status::ok)
                    return r;
            }
            page.count += n;
            following = range.advance(following, n);
        }
        return Status::ok;
    }
    std::int64_t fillPage(std::size_t index) noexcept {
        auto& page = pages[index];
        const auto begun = streamTime();
        auto following = next;
        page.count = 0;
        page.epoch = generation;
        page.start = position;
        page.branch = stream;
        page.fade = fadeIn;
        auto status = openEngine(*engine, engineBytes, *plan);
        if (status == Status::would_block) {
            spare.push_back(index);
            return idle;
        }
        if (status == Status::ok)
            status = fill(page, following);
        if (std::exchange(starting, false))
            startCost = std::max(startCost - startCost / 8, streamTime() - begun);
        // A seek may arrive while a codec or stretch provider is running. Keep the page for the
        // new stream instead of publishing stale audio.
        const auto* request = requests.peek();
        if (request && request->kind != StreamRequest::Kind::loop) {
            spare.push_back(index);
            return begun;
        }
        if (status != Status::ok)
            fail(status);
        if (!page.count) {
            spare.push_back(index);
            return idle;
        }
        next = following;
        position += page.count;
        ++extended;
        produced.store(position, std::memory_order_relaxed);
        prefetched.fetch_add(static_cast<std::uint32_t>(page.count), std::memory_order_relaxed);
        serial = serial + 1 ? serial + 1 : 1;
        published[index].store(serial, std::memory_order_release);
        (void)ready.push({index, serial}); // It has room for every page, twice.
        return dueAt(position);
    }
    // The stretch cannot leave a stream and take it up again. With a provider, which is alone,
    // the head waits for the end of the playback.
    bool headAllowed() const noexcept {
        return !active || ended() || !shape.external;
    }
    std::int64_t renderHead() noexcept {
        const auto& wanted = newest();
        auto made = std::unique_ptr<Head>(new (std::nothrow) Head);
        if (!made)
            return idle;
        made->first = cue.first;
        made->count = static_cast<std::size_t>(
            cue.first < wanted.frames
                ? std::min<std::uint64_t>(cue.frames, wanted.frames - cue.first)
                : 0);
        made->map.store(wanted.serial, std::memory_order_relaxed);
        const auto bytes = made->count * shape.channels * sizeof(T);
        if (!runner.take(bytes, false))
            return idle; // Signalled when some memory comes back.
        made->bytes = bytes;
        const bool apart = shape.stretched() && active && !ended();
        std::unique_ptr<SourceEngine<T>> own;
        std::size_t ownBytes = 0;
        if (apart)
            own.reset(new (std::nothrow) SourceEngine<T>(shape, *pools));
        auto& which = own ? *own : *engine;
        auto& whichBytes = own ? ownBytes : engineBytes;
        auto status = apart && !own ? Status::allocation_failed : Status::ok;
        bool interrupted = false;
        if (made->count && status == Status::ok) {
            status = made->audio.resize(shape.channels, made->count);
            if (status == Status::ok)
                status = openEngine(which, whichBytes, wanted);
            if (status == Status::ok)
                which.restart();
            for (std::size_t done = 0; done < made->count && status == Status::ok;) {
                const auto n = std::min(pageFrames, made->count - done);
                status =
                    which.render(wanted, made->first + done, made->audio.block().subBlock(done, n));
                done += n;
                interrupted = requests.peek() != nullptr;
                if (interrupted)
                    break; // The stream first.
            }
        }
        if (own)
            closeEngine(*own, ownBytes);
        if (interrupted || status != Status::ok) {
            runner.give(bytes);
            headWanted = interrupted || status == Status::would_block;
            return interrupted ? streamTime() : idle;
        }
        headWanted = false;
        lastHead = made.get();
        auto* old = headSlot.exchange(made.release(), std::memory_order_acq_rel);
        if (old) {
            const auto oldBytes = old->bytes;
            delete old;
            runner.give(oldBytes);
        }
        settle();
        return requests.peek() ? streamTime() : idle;
    }
    // At rest, a source of a service only keeps its beginning.
    void settle() noexcept {
        if (!headWanted && lastHead)
            headState.store(std::uint64_t(cue.serial) << 32 |
                                lastHead->map.load(std::memory_order_relaxed),
                            std::memory_order_release);
        if (!runner.shared() || (active && !ended()))
            return;
        closeEngine(*engine, engineBytes);
        freePages(spare.size());
    }
};
template <Sample T> ReadAheadSource<T>::ReadAheadSource() = default;
template <Sample T> ReadAheadSource<T>::~ReadAheadSource() = default;
template <Sample T> ReadAheadSource<T>::ReadAheadSource(ReadAheadSource&&) noexcept = default;
template <Sample T>
ReadAheadSource<T>& ReadAheadSource<T>::operator=(ReadAheadSource&&) noexcept = default;
template <Sample T>
Status ReadAheadSource<T>::prepare(const std::filesystem::path& path, std::uint32_t rate,
                                   std::size_t frames, std::size_t count,
                                   CpuBackend backend) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.ReadAheadSource.prepare");
    ReadAheadOptions options;
    options.outputRate = rate;
    options.pageFrames = frames;
    options.pages = count;
    options.backend = backend;
    return prepare(path, options);
}
template <Sample T>
Status ReadAheadSource<T>::prepare(const std::filesystem::path& path,
                                   const ReadAheadOptions& options) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.ReadAheadSource.prepare");
    const auto frames = options.pageFrames, count = options.pages;
    if (!frames || frames > 65536 || count < 2 || count > 128 || options.outputChannels > 256 ||
        !isFinite(options.durationRatio) || options.durationRatio <= 0 ||
        !isFinite(options.pitchSemitones) || !isFinite(options.formant) || options.formant <= 0 ||
        !options.controlQuantumFrames || options.controlQuantumFrames > 65536 ||
        !isFinite(options.tonalityLimitHz) || options.tonalityLimitHz < 0 ||
        static_cast<unsigned>(options.mode) > static_cast<unsigned>(SourceStretchMode::external) ||
        static_cast<unsigned>(options.seek) >
            static_cast<unsigned>(SourceSeekPolicy::resetHistory) ||
        static_cast<unsigned>(options.tails) >
            static_cast<unsigned>(SourceTailPolicy::includeAlgorithmTail))
        return Status::invalid_argument;
    if (options.service && !options.service->state())
        return Status::not_prepared;
    try {
        auto next = std::make_unique<State>();
        auto& shape = next->shape;
        {
            AudioFileReader reader;
            const auto status = reader.open(path, 1048576);
            if (status != Status::ok)
                return status;
            const auto& file = *reader.info();
            if (file.sampleRate < 1 || file.sampleRate > 768000 ||
                std::floor(file.sampleRate) != file.sampleRate)
                return Status::unsupported_format;
            shape.inputRate = static_cast<std::uint32_t>(file.sampleRate);
            shape.fileFrames = file.frames;
            shape.fileChannels = file.channels;
        }
        shape.path = path;
        shape.outputRate = options.outputRate ? options.outputRate : shape.inputRate;
        if (shape.outputRate > 768000)
            return Status::invalid_argument;
        const auto whole = shape.fileFrames / shape.inputRate,
                   remainder = shape.fileFrames % shape.inputRate;
        if (whole > never / shape.outputRate)
            return Status::invalid_argument;
        const auto base = whole * shape.outputRate;
        const auto extra = (remainder * shape.outputRate + shape.inputRate - 1) / shape.inputRate;
        if (extra > never - base)
            return Status::invalid_argument;
        shape.resampledFrames = base + extra;
        shape.pageFrames = frames;
        shape.formant = options.formant;
        shape.controlQuantum = std::min(options.controlQuantumFrames, frames);
        const auto named =
            options.outputFormat ? channelFormatInfo(*options.outputFormat).channels : 0;
        shape.channels = options.outputChannels ? options.outputChannels
                         : named                ? named
                                                : shape.fileChannels;
        shape.fileFormat = options.fileFormat.value_or(channelFormatFor(shape.fileChannels));
        shape.format = options.outputFormat.value_or(channelFormatFor(shape.channels));
        if (!detail::fits(shape.fileFormat, shape.fileChannels) ||
            !detail::fits(shape.format, shape.channels))
            return Status::channel_mismatch;
        shape.seek = options.seek;
        shape.tails = options.tails;
        shape.cheaper = options.cheaperStretch;
        shape.backend = options.backend;
        shape.mode = options.mode;
        if (shape.mode == SourceStretchMode::automatic)
            shape.mode =
                (options.durationRatio != 1 || options.pitchSemitones != 0 ||
                 options.formant != 1 || !options.timeMap.empty() || !options.channelPitch.empty())
                    ? SourceStretchMode::complex
                    : SourceStretchMode::none;
        auto& caps = shape.capabilities;
        caps = sourceStretchCapabilities(shape.mode);
        if (options.provider) {
            const auto status = options.provider->create(shape.mode, next->provider);
            if (status != Status::ok)
                return status;
            if (!next->provider)
                return Status::invalid_spec;
            caps = next->provider->capabilities();
            shape.external = true;
        }
        if (!caps.available)
            return Status::unsupported_format;
        if (!isFinite(caps.minimumDurationRatio) || caps.minimumDurationRatio <= 0 ||
            !isFinite(caps.maximumDurationRatio) ||
            caps.maximumDurationRatio < caps.minimumDurationRatio || !isFinite(caps.minimumPitch) ||
            !isFinite(caps.maximumPitch) || caps.minimumPitch > caps.maximumPitch ||
            !isFinite(caps.minimumFormant) || caps.minimumFormant <= 0 ||
            !isFinite(caps.maximumFormant) || caps.maximumFormant < caps.minimumFormant)
            return Status::invalid_spec;
        if (options.formant < caps.minimumFormant || options.formant > caps.maximumFormant)
            return Status::invalid_argument;
        shape.tonalityLimit = shape.mode == SourceStretchMode::tonal ? options.tonalityLimitHz : 0;
        if (shape.tonalityLimit > double(shape.outputRate) / 2)
            return Status::invalid_argument;
        if (!options.timeMap.empty() && (options.durationRatio != 1 || options.pitchSemitones != 0))
            return Status::invalid_argument;
        if (shape.mode == SourceStretchMode::none &&
            (!options.timeMap.empty() || options.durationRatio != 1 ||
             options.pitchSemitones != 0 || options.formant != 1 || next->provider))
            return Status::invalid_argument;
        if (std::ceil(double(std::max<std::size_t>(frames, 1024)) * shape.inputRate /
                      shape.outputRate) > 1048576 - 66)
            return Status::invalid_argument;
        if (options.service)
            next->pools = &options.service->state()->template pools<T>();
        auto status = VectorOps::create(options.backend, next->ops);
        if (status != Status::ok)
            return status;
        if (next->provider) {
            status = next->provider->prepare({double(shape.outputRate), 1048576, shape.channels},
                                             frames, options.backend);
            if (status != Status::ok)
                return status;
            shape.reach = {next->provider->inputLatency(), next->provider->outputLatency(),
                           next->provider->inputLookahead()};
        } else if (shape.stretched() && !shape.clip()) {
            status = detail::measureStretch(shape, *next->pools);
            if (status != Status::ok)
                return status;
        }
        next->plan = std::make_unique<SourcePlan>();
        if (!shape.resampledFrames) {
            if (shape.mode != SourceStretchMode::none)
                return Status::invalid_argument;
            next->plan->policy.mode = shape.mode;
            next->plan->policy.capabilities = caps;
        } else {
            std::vector<SourceTimePoint> points = options.timeMap;
            if (points.empty()) {
                if (options.durationRatio < caps.minimumDurationRatio ||
                    options.durationRatio > caps.maximumDurationRatio ||
                    options.pitchSemitones < caps.minimumPitch ||
                    options.pitchSemitones > caps.maximumPitch)
                    return Status::invalid_argument;
                const auto total = std::ceil(double(shape.resampledFrames) * options.durationRatio);
                if (!isFinite(total) || total < 1 || total > 4503599627370495.0)
                    return Status::invalid_argument;
                points = {{0, 0, options.pitchSemitones},
                          {std::uint64_t(total),
                           std::min(total / options.durationRatio, double(shape.resampledFrames)),
                           options.pitchSemitones}};
            }
            status = detail::makeSourcePlan(shape, *next->pools, points, options.channelPitch,
                                            next->clipFit, *next->plan);
            if (status != Status::ok)
                return status;
        }
        next->policy = next->plan->policy;
        next->frames.store(next->plan->frames);
        next->rate = double(shape.outputRate);
        next->pageFrames = frames;
        next->pageCount = count;
        next->reserve = shape.mode == SourceStretchMode::none ? 0 : reservePages;
        next->overlap = std::min(longestFade, frames);
        next->pageBytes = frames * shape.channels * sizeof(T);
        const auto total = count + next->reserve;
        next->pages.resize(total);
        next->spare.reserve(total);
        next->published = std::make_unique<std::atomic<std::uint32_t>[]>(total);
        next->current.prepare(total);
        next->incoming.prepare(total);
        for (const auto result : {next->free.prepare(total), next->ready.prepare(2 * total),
                                  next->requests.prepare(32), next->spent.prepare(8)})
            if (result != Status::ok)
                return result;
        for (std::size_t i = 0; i < total; ++i)
            next->spare.push_back(i);
        next->engine = std::make_unique<SourceEngine<T>>(shape, *next->pools);
        next->engine->use(next->provider.get());
        if (!options.service) {
            // Alone, everything is there from the start, and stays.
            for (auto& page : next->pages) {
                status = page.audio.resize(shape.channels, frames);
                if (status != Status::ok)
                    return status;
            }
            next->allocated = total;
            status = next->engine->open(*next->plan);
            if (status != Status::ok)
                return status;
        }
        status = next->runner.start(options.service ? options.service->state() : nullptr, *next);
        if (status != Status::ok)
            return status;
        state_.swap(next);
        return Status::ok;
    } catch (const std::bad_alloc&) {
        return Status::allocation_failed;
    } catch (const std::length_error&) {
        return Status::invalid_argument;
    } catch (...) {
        return Status::io_error;
    }
}
template <Sample T> AudioSourceInfo ReadAheadSource<T>::info() const noexcept {
    return state_ ? AudioSourceInfo{state_->rate, state_->frames.load(std::memory_order_acquire),
                                    state_->shape.channels}
                  : AudioSourceInfo{};
}
template <Sample T> SourceStretchInfo ReadAheadSource<T>::stretchInfo() const noexcept {
    return state_ ? state_->policy : SourceStretchInfo{};
}
template <Sample T>
Status ReadAheadSource<T>::setTimeMap(
    std::span<const SourceTimePoint> points, std::uint64_t fromFrame,
    std::span<const std::vector<SourcePitchPoint>> channelPitch) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.ReadAheadSource.setTimeMap");
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    if (s.shape.mode == SourceStretchMode::none)
        return Status::unsupported_format;
    if (points.empty())
        return Status::invalid_argument;
    try {
        auto next = std::make_unique<SourcePlan>();
        const auto status =
            detail::makeSourcePlan(s.shape, *s.pools, points, channelPitch, s.clipFit, *next);
        if (status != Status::ok)
            return status;
        if (s.shape.repitch()) { // Its filter takes long to compute: not on the worker.
            std::unique_ptr<SincInterpolator<T>> converter;
            const auto key = SourceEngine<T>::repitchKey(s.shape, *next);
            const auto prepared = s.pools->converter(key, converter);
            if (prepared != Status::ok)
                return prepared;
            s.pools->converters.giveBack(key, std::move(converter));
        }
        next->from = fromFrame;
        next->serial = s.map.load(std::memory_order_relaxed) + 1;
        s.policy = next->policy;
        const auto frames = next->frames;
        const auto serial = next->serial;
        delete s.planMail.exchange(next.release(), std::memory_order_acq_rel);
        s.frames.store(frames, std::memory_order_release);
        s.map.store(serial, std::memory_order_release);
        s.runner.signal(streamTime() + second / 100);
        return Status::ok;
    } catch (const std::length_error&) {
        return Status::invalid_argument;
    } catch (...) {
        return Status::allocation_failed;
    }
}
template <Sample T>
Status ReadAheadSource<T>::readAt(std::uint64_t first, AudioBlock<T> out,
                                  std::size_t& count) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.ReadAheadSource.readAt");
    count = 0;
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    const auto status = validateProcessBlocks<T>({s.rate, 1048576, s.shape.channels}, out, out);
    if (status != Status::ok)
        return status;
    if (!out.frames())
        return Status::ok;
    // Copied frames overwrite the destination; only the unread tail is cleared,
    // on every exit, instead of clearing everything before copying over it.
    const auto pad = [&]() noexcept {
        for (std::size_t ch = 0; ch < out.channels(); ++ch)
            s.ops.fill(out.channel(ch).subspan(count), T{});
    };
    const auto total = s.frames.load(std::memory_order_acquire);
    if (first >= total) {
        pad();
        return Status::end_of_stream;
    }
    if (!s.requested || (first != s.expected && first != s.afterUnderrun))
        if (!s.request(first) && !s.head) {
            ++s.misses;
            pad();
            return Status::would_block;
        }
    const auto start = first == s.expected ? s.expectedAt : s.afterUnderrunAt;
    count = s.read(first, start, out,
                   static_cast<std::size_t>(std::min<std::uint64_t>(out.frames(), total - first)));
    s.expected = s.afterUnderrun = s.loop.advance(first, count);
    s.expectedAt = s.afterUnderrunAt = start + count;
    s.consumed.store(s.expectedAt, std::memory_order_release);
    if (s.released)
        s.signal(s.expectedAt);
    if (count == out.frames())
        return Status::ok;
    pad();
    if (first + count >= total)
        return Status::end_of_stream;
    const auto error = s.failure.load(std::memory_order_acquire);
    if (error && s.ack.load(std::memory_order_acquire) == s.epoch)
        return static_cast<Status>(error);
    const auto skipped = std::min<std::uint64_t>(out.frames(), total - first);
    s.afterUnderrun = s.loop.advance(first, skipped);
    s.afterUnderrunAt = start + skipped;
    s.shortReadFrames = out.frames();
    ++s.misses;
    return Status::would_block;
}
template <Sample T> void ReadAheadSource<T>::skipUnderrun(std::uint64_t nextFrame) noexcept {
    if (!state_)
        return;
    auto& s = *state_;
    const auto total = s.frames.load(std::memory_order_acquire);
    if (nextFrame >= total || (s.requested && nextFrame == s.expected))
        return;
    // Keep enough room for another callback of the current size. If obsolete
    // pages would fill those slots, the worker can stay a partial block behind.
    const auto capacity = s.pageFrames * s.pageCount;
    const auto left = nextFrame < s.loop.end ? capacity : total - nextFrame;
    const auto wanted = std::min<std::uint64_t>({capacity, s.shortReadFrames, left});
    if (!s.requested || nextFrame != s.afterUnderrun || s.afterUnderrunAt < s.cacheStart ||
        s.afterUnderrunAt - s.cacheStart > capacity - wanted) {
        (void)s.request(nextFrame);
        return;
    }
    s.expected = nextFrame;
    s.expectedAt = s.afterUnderrunAt;
    s.consumed.store(s.expectedAt, std::memory_order_release);
}
template <Sample T>
void ReadAheadSource<T>::setLoop(std::uint64_t first, std::uint64_t end) noexcept {
    if (!state_)
        return;
    auto& s = *state_;
    const auto next = first < end && end <= s.frames.load(std::memory_order_acquire)
                          ? LoopRange{first, end}
                          : LoopRange{};
    if (next == s.loop)
        return;
    s.loop = next;
    if (!s.requested)
        return; // The next request carries it.
    s.afterUnderrun = s.expected;
    s.afterUnderrunAt = s.expectedAt;
    s.gather();
    StreamRequest request{
        StreamRequest::Kind::loop, s.expected, s.expectedAt, 0, 0, s.epoch + 1, s.branch, next};
    if (s.fadeLeft)
        request.branch = s.pages[s.incoming[0]].branch;
    else if (s.head) {
        // The kept beginning can still play what it holds of the new path.
        request.held = s.inHead(s.expected);
        request.ready = request.held - s.overlapOf(request.held);
        s.headUntil = s.expectedAt + request.held;
    }
    if (s.requests.push(request)) {
        ++s.epoch;
        if (!s.fadeLeft && (s.head || s.current.count())) {
            s.clear(s.incoming); // The worker starts it again, for the new path.
            s.incomingEpoch = s.epoch;
        }
    } else
        s.requested = false; // Too many changes at once: the next read seeks.
    s.signal(s.expectedAt);
}
template <Sample T>
Status ReadAheadSource<T>::prefill(std::uint64_t first, std::size_t minimum,
                                   unsigned timeout) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.ReadAheadSource.prefill");
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    if (minimum > s.pageFrames * s.pageCount || timeout > 60000)
        return Status::invalid_argument;
    const auto status = preload(first);
    if (status != Status::ok)
        return status;
    const auto wanted =
        first < s.loop.end ? minimum : std::min<std::uint64_t>(minimum, s.frames.load() - first);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);
    do {
        // An old in-flight read can publish after the request drained ready. Recycle stale
        // pages while waiting, otherwise a full-cache prefill could wait forever for the slot
        // occupied by that obsolete page.
        s.gather();
        if (s.released)
            s.signal(0);
        if (s.ack.load(std::memory_order_acquire) == s.epoch) {
            const auto failure = s.failure.load(std::memory_order_acquire);
            if (failure)
                return static_cast<Status>(failure);
            if (s.prefetched.load(std::memory_order_acquire) >= wanted)
                return Status::ok;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < until);
    return Status::would_block;
}
template <Sample T>
Status ReadAheadSource<T>::preload(std::uint64_t first, double startsIn) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.ReadAheadSource.preload");
    if (!state_)
        return Status::not_prepared;
    const auto total = state_->frames.load(std::memory_order_acquire);
    if (first > total || !isFinite(startsIn) || startsIn < 0 || startsIn > 86400)
        return Status::invalid_argument;
    if (first == total)
        return Status::end_of_stream;
    if (state_->request(first, std::int64_t(startsIn * 1e9)))
        return Status::ok;
    state_->returnHead();
    return Status::update_queue_full;
}
template <Sample T>
Status ReadAheadSource<T>::cue(std::uint64_t first, std::size_t frames) noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.ReadAheadSource.cue");
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    if (!frames)
        frames = s.pageFrames * s.pageCount;
    if (frames > 16777216 || first >= s.frames.load(std::memory_order_acquire))
        return Status::invalid_argument;
    auto* order = new (std::nothrow) CueOrder{first, frames, s.cueSerial + 1};
    if (!order)
        return Status::allocation_failed;
    ++s.cueSerial;
    s.cueWanted = true;
    delete s.cueMail.exchange(order, std::memory_order_acq_rel);
    s.runner.signal(streamTime() + second);
    return Status::ok;
}
template <Sample T> void ReadAheadSource<T>::uncue() noexcept {
    if (!state_ || !state_->cueWanted)
        return;
    auto& s = *state_;
    auto* order = new (std::nothrow) CueOrder{0, 0, s.cueSerial + 1};
    if (!order)
        return;
    ++s.cueSerial;
    s.cueWanted = false;
    delete s.cueMail.exchange(order, std::memory_order_acq_rel);
    s.runner.signal(streamTime() + second);
}
template <Sample T> bool ReadAheadSource<T>::cued() const noexcept {
    return state_ && state_->cueWanted &&
           state_->headState.load(std::memory_order_acquire) ==
               (std::uint64_t(state_->cueSerial) << 32 | state_->map.load());
}
template <Sample T> Status ReadAheadSource<T>::rest() noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.ReadAheadSource.rest");
    if (!state_)
        return Status::not_prepared;
    auto& s = *state_;
    if (s.resting) {
        s.returnHead();
        return Status::ok;
    }
    if (!s.requests.push({StreamRequest::Kind::rest, 0, 0, 0, 0, s.epoch + 1, 0, {}}))
        return Status::update_queue_full;
    s.resting = true;
    s.epoch = s.seekEpoch = s.incomingEpoch = s.epoch + 1;
    s.requested = false;
    s.branch = 0;
    s.fadeLeft = 0;
    s.clear(s.current);
    s.clear(s.incoming);
    s.returnHead();
    s.gather();
    s.released = false;
    s.runner.signal(streamTime() + second);
    return Status::ok;
}
template <Sample T> std::uint32_t ReadAheadSource<T>::underruns() const noexcept {
    return state_ ? state_->misses.load(std::memory_order_relaxed) : 0;
}
template <Sample T> void ReadAheadSource<T>::close() noexcept {
    CYAUDIO_INSIGHT_SCOPE("CyAudioCore.ReadAheadSource.close");
    state_.reset();
}
template class ReadAheadSource<float>;
template class ReadAheadSource<double>;
} // namespace cyaudio
