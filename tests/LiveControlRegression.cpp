#include "LiveTestSupport.h"
#include <cmath>
#include <cyaudio/control/Control.h>
#include <cyaudio/modules/EventChain.h>
#include <limits>
#include <vector>
namespace {
using namespace livetest;
ControlChange value(std::uint32_t target, double v, std::uint32_t origin = hostOrigin) {
    return {target, origin, ControlGesture::value, v, 0};
}
ControlChange press(std::uint32_t target, std::uint32_t origin = hostOrigin) {
    return {target, origin, ControlGesture::press, 1, 0};
}
void outbox() {
    ControlOutbox box;
    ControlOutboxOptions options;
    options.commands = 8;
    options.reserved = 2;
    options.targets = 20;
    ok(box.prepare(options));
    ControlChange c;
    for (unsigned i = 0; i <= 1000; ++i)
        ok(box.post(value(3, i / 1000.)));
    require(!box.next(c), "continuous values wait for the end of the block");
    box.flush();
    require(box.next(c) && c.target == 3 && c.value == 1 && !box.next(c), "only the last one");
    // Values leave before the press that follows them, and presses are never merged.
    ok(box.post(value(1, .5)));
    ok(box.post(press(2)));
    ok(box.post({2, hostOrigin, ControlGesture::release, 0, 0}));
    ok(box.post(press(2)));
    ok(box.post(value(1, .6)));
    box.flush();
    std::string order;
    while (box.next(c))
        order += std::to_string(c.target) + (c.gesture == ControlGesture::value   ? "v"
                                             : c.gesture == ControlGesture::press ? "p"
                                                                                  : "r");
    require(order == "1v2p2r2p1v", "order " + order);
    // Saturation: the reserve stays for gestures, and the last values arrive later.
    for (unsigned i = 0; i < 20; ++i)
        ok(box.post(value(100 + i, 1)));
    require(box.post(value(200, 1)) == Status::update_queue_full && box.lost() == 1, "bounded");
    ok(box.post(press(2)));
    ok(box.post(press(2)));
    require(box.post(press(2)) == Status::update_queue_full && box.lost() == 2,
            "a lost press is reported");
    for (unsigned i = 0; i < 20; ++i)
        ok(box.post(value(100 + i, 2)));
    unsigned last = 0, presses = 0;
    for (unsigned turn = 0; turn < 10; ++turn) {
        while (box.next(c))
            c.gesture == ControlGesture::value ? last += c.value == 2 : ++presses;
        box.flush();
    }
    require(last == 20 && presses == 2, "every target ends on its last value");
    auto bad = value(1, 0);
    bad.value = std::numeric_limits<double>::infinity();
    require(box.post(bad) == Status::invalid_argument, "finite values only");
}
void feedback() {
    ControlFeedback f;
    ControlFeedbackOptions options;
    options.subscribers = 3;
    options.targets = 4;
    options.gestures = 2;
    ok(f.prepare(options));
    ok(f.subscribe(0, 1, 127));
    ok(f.subscribe(1, 1, 0));
    ControlChange c;
    // Mouse: everyone. Tablet: everyone but the tablet.
    ok(f.publish(value(1, .5)));
    require(f.next(0, c) && c.value == .5 && f.next(1, c) && !f.next(0, c) && !f.next(1, c) &&
                !f.next(2, c),
            "subscribers only, once");
    require(f.accept(value(1, .75, 1)), "tablet change");
    ok(f.publish(value(1, .75, 1)));
    require(f.next(0, c) && c.value == .75 && !f.next(1, c), "not sent back to its origin");
    // Two surfaces that repeat all they receive: the exchange ends by itself.
    ok(f.publish(value(1, .3)));
    unsigned messages = 0;
    for (bool busy = true; busy; require(messages < 10, "feedback loop")) {
        busy = false;
        for (std::uint32_t s = 0; s < 2; ++s)
            while (f.next(s, c)) {
                ++messages;
                busy = true;
                const auto echo = value(1, s ? c.value : std::round(c.value * 127) / 127, s);
                if (f.accept(echo))
                    ok(f.publish(echo));
            }
    }
    require(messages == 2, "each surface told once");
    // A knob sweep keeps the last value only; the sender is corrected when the host clamps.
    for (unsigned i = 0; i <= 100; ++i)
        ok(f.publish(value(1, i / 100.)));
    require(f.next(0, c) && c.value == 1 && !f.next(0, c), "last value");
    require(f.accept(value(1, .9, 0)), "surface change");
    ok(f.publish(value(1, .8)));
    require(f.next(0, c) && c.value == .8, "the sender learns the corrected value");
    while (f.next(1, c)) {
    }
    // Presses and releases are all delivered, in order, and bounded.
    ok(f.publish(press(1)));
    ok(f.publish(value(1, .1)));
    ok(f.publish({1, hostOrigin, ControlGesture::release, 0, 0}));
    ok(f.publish(value(1, .2)));
    require(f.publish(press(1)) == Status::update_queue_full && f.lost() == 2, "bounded gestures");
    std::string order;
    while (f.next(1, c))
        order += c.gesture == ControlGesture::value   ? 'v'
                 : c.gesture == ControlGesture::press ? 'p'
                                                      : 'r';
    require(order == "pvrv", "order " + order);
    f.disconnect(0);
    ok(f.publish(value(1, 0)));
    require(!f.next(0, c) && f.next(1, c), "disconnected surface forgotten");
    ok(f.subscribe(0, 1, 127));
    ok(f.publish(value(1, 0)));
    require(f.next(0, c), "a new surface shows nothing yet");
    // A press is no value to compare: only its origin tells who must not hear it again.
    require(!f.next(1, c) && f.accept(press(1, 1)), "surface press");
    ok(f.publish(press(1, 1)));
    require(f.next(0, c) && c.gesture == ControlGesture::press && !f.next(1, c),
            "a press is not sent back to its origin");
}
struct Path {
    std::vector<ProcessEvent> seen;
    int claimsKey = -1;
    std::uint32_t claimsControl = 0;
    unsigned begins = 0;
    EventPath path() {
        return {this,
                [](void* self, EventContext&) noexcept { ++static_cast<Path*>(self)->begins; },
                [](void* self, const ProcessEvent& e, EventContext& context) noexcept {
                    auto& p = *static_cast<Path*>(self);
                    p.seen.push_back(e);
                    const auto g = noteGesture(e);
                    const bool mine = e.kind == ProcessEventKind::control
                                          ? e.id == p.claimsControl
                                          : g.note.key == p.claimsKey;
                    if (mine && context.commands)
                        (void)context.commands->post(value(9, e.value, e.source.port));
                    return mine ? EventClaim::claimed : EventClaim::passed;
                }};
    }
    unsigned take() {
        const auto n = static_cast<unsigned>(seen.size());
        seen.clear();
        return n;
    }
};
// A learnt mapping and a script listen to the same control: one command, not two.
void priority() {
    Path learnt, script, usual;
    for (auto* p : {&learnt, &script, &usual})
        p->seen.reserve(64);
    learnt.claimsControl = script.claimsControl = 5;
    learnt.claimsKey = script.claimsKey = 60;
    EventChain chain;
    const EventPath paths[] = {learnt.path(), script.path(), usual.path()};
    ok(chain.prepare(paths, 2));
    ControlOutbox commands;
    ok(commands.prepare());
    EventRouter router;
    ok(router.prepare());
    EventContext context;
    context.frames = 32;
    context.commands = &commands;
    context.router = &router;
    ProcessEventBuffer events;
    ok(events.prepare(16, 16));
    const auto run = [&](std::initializer_list<ProcessEvent> list, Status expected = Status::ok) {
        events.reset();
        for (const auto& e : list)
            ok(events.add(e));
        router.begin(32);
        require(chain.process(events.events(), context) == expected, "chain status");
    };
    const auto commandCount = [&] {
        unsigned n = 0;
        ControlChange c;
        while (commands.next(c))
            ++n;
        return n;
    };
    const EventSource a{0, 1}, b{1, 1};
    run({controlEvent(0, a, 5, .5), controlEvent(0, a, 6, .5)});
    require(learnt.take() == 2 && script.take() == 1 && usual.take() == 1 && commandCount() == 1 &&
                chain.unclaimed() == 1 && learnt.begins == 1,
            "one claim, one command; the free control goes on");
    const std::uint8_t scriptFirst[] = {1, 0, 2}, twice[] = {1, 1}, scriptOff[] = {0, 2};
    ok(chain.setOrder(scriptFirst));
    require(chain.setOrder(twice) == Status::invalid_argument, "invalid order refused");
    run({noteOn(a, 1, 60)});
    require(script.take() == 1 && !learnt.take(), "the host chooses the priority");
    // The script is disabled while its key is down: it still gets this release, alone.
    ok(chain.setOrder(scriptOff));
    const std::uint8_t pressure[] = {0xa0, 60, 40};
    run({midiEvent(0, a, pressure), noteOn(b, 1, 60, 1), noteOff(a, 1, 60, 2)});
    require(script.take() == 2 && learnt.take() == 1, "press, expression and release together");
    run({noteOff(b, 1, 60)});
    require(!script.take() && learnt.take() == 1, "each source has its own claim");
    run({noteOn(a, 1, 60), noteOn(b, 1, 60), noteOn(a, 2, 60)}, Status::update_queue_full);
    require(learnt.take() == 2, "too many presses: reported, offered to no one");
    (void)usual.take();
    ProcessEvent gone;
    gone.kind = ProcessEventKind::sourceReleased;
    gone.source = {0, 2};
    run({gone, noteOn({0, 2}, 1, 60)});
    require(learnt.take() == 2 && script.take() == 1 && usual.take() == 1,
            "a lost source is shown to every path and frees its claims");
    require(chain.process(std::vector<ProcessEvent>{noteOn(a, 1, 1, 32)}, context) ==
                Status::invalid_argument,
            "events outside the block");
}
void audit() {
    struct Work {
        ControlOutbox box;
        unsigned received = 0;
    } w;
    ok(w.box.prepare());
    runRealtimeAudit(
        [](void* p) noexcept {
            auto& w = *static_cast<Work*>(p);
            ControlChange c;
            for (unsigned i = 0; i < 1000; ++i) {
                (void)w.box.post(value(i % 100, i));
                if (i % 7 == 0)
                    (void)w.box.post(press(1));
                if (i % 50 == 0)
                    w.box.flush();
                if (i % 200 == 0)
                    while (w.box.next(c))
                        ++w.received;
            }
        },
        &w);
    require(w.received > 0, "audited commands");
}
} // namespace
void liveControlRegression() {
    outbox();
    feedback();
    priority();
    audit();
}
