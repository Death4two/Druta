// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "limits_switch.h"
#include <cstdio>
#include <cstdlib>
using namespace druta::ui;
using Op = Command::Operation;
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"%d: %s\n",__LINE__,#x);std::abort();}}while(false)
namespace {
SessionSnapshot card(std::uint64_t generation = 1) {
    SessionSnapshot s; s.generation = generation; s.data.connected = true;
    s.data.xoc_known = s.data.rail_mode_known = s.data.i2c.available = true;
    return s;
}
// The session runs the command; ok decides whether the mode follows.
Op run(LimitsFollow& follow, SessionSnapshot& s, bool ok = true) {
    const auto command = follow.next(s); CHECK(command);
    s.busy = true; CHECK(!follow.next(s)); s.busy = false;
    if (ok && command->operation == Op::set_xoc) s.data.xoc_enabled = command->enabled;
    if (ok && command->operation == Op::set_rail_mode) s.data.rail_mode_enabled = command->enabled;
    if (ok && command->operation == Op::i2c_gate) s.data.i2c.gate = command->enabled;
    return command->operation;
}
bool all_on(const SessionSnapshot& s) { return s.data.xoc_enabled && s.data.rail_mode_enabled && s.data.i2c.gate; }
// An RDNA 3 card, as an administrator sees it.
SessionSnapshot radeon(std::uint64_t generation, bool clocks, bool regulators) {
    SessionSnapshot s; s.generation = generation; s.data.connected = true; s.data.identity.admin = 1;
    auto data = std::make_shared<RadeonData>(); data->clocks_offered = true; data->clocks_ready = clocks; data->regulators_ready = regulators;
    s.data.radeon = std::move(data); return s;
}
void direct_access() {
    const auto is = [](const std::optional<Command>& c, Op op, bool quiet) { return c && c->operation == op && c->quiet == quiet; };
    { // A saved yes starts it once for every card that opens, and waits until the card is there.
        DirectAccessFollow follow; follow.set(true, false); auto s = radeon(1, false, false);
        s.opening = true; CHECK(!follow.next(s)); s.opening = false; s.busy = true; CHECK(!follow.next(s)); s.busy = false;
        for (int i = 0; i < 5; ++i) { CHECK(is(follow.next(s), Op::radeon_clock_start, true)); follow.refused(); }
        CHECK(follow.next(s) && !follow.next(radeon(1, true, true)));
        CHECK(is(follow.next(radeon(2, false, false)), Op::radeon_clock_start, true) && follow.wanted());
    }
    { // Never asked for, no administrator, another generation or another maker: nothing is started.
        DirectAccessFollow follow; follow.set(false, false); CHECK(!follow.next(radeon(1, false, false)) && !follow.next(radeon(1, true, true)));
        follow.set(true, false); auto s = radeon(1, false, false); s.data.identity.admin = 0; CHECK(!follow.next(s));
        auto old = std::make_shared<RadeonData>(); s = radeon(1, false, false); s.data.radeon = old; CHECK(!follow.next(s));
        CHECK(!follow.next(card()));
    }
    { // A failure, and a card whose regulators do not answer, get one more try and no endless ones.
        DirectAccessFollow follow; follow.set(true, true); CHECK(is(follow.next(radeon(1, false, false)), Op::radeon_clock_start, false));
        CHECK(follow.next(radeon(1, true, false)) && !follow.next(radeon(1, true, false)) && !follow.next(radeon(1, false, false)) && follow.wanted());
    }
    { // Off stops it once; a start with the page's button later is left alone. The next card does not get the stop.
        DirectAccessFollow follow; follow.set(true, false); follow.next(radeon(1, false, false)); follow.set(false, true);
        CHECK(is(follow.next(radeon(1, true, true)), Op::radeon_clock_stop, false) && !follow.next(radeon(1, false, false)) && !follow.next(radeon(1, true, true)));
        follow.set(false, true); CHECK(!follow.next(radeon(2, true, true)));
    }
}
}
int main() {
    direct_access();
    { // Never agreed: nothing is sent, and a mode that a profile turned on stays.
        LimitsFollow follow; follow.set(false, false); auto s = card(); s.data.xoc_enabled = true;
        CHECK(!follow.next(s) && follow.settled(s) && !follow.wanted());
    }
    { // A saved yes is applied to every card that opens, without lines in the log.
        LimitsFollow follow; follow.set(true, false); auto s = card(); s.opening = true;
        CHECK(!follow.next(s)); s.opening = false; CHECK(!follow.settled(s));
        const auto first = follow.next(s); CHECK(first && first->quiet && first->enabled); follow.refused(*first);
        CHECK(run(follow, s) == Op::set_xoc && run(follow, s) == Op::set_rail_mode && run(follow, s) == Op::i2c_gate);
        CHECK(all_on(s) && !follow.next(s) && follow.settled(s) && follow.missing(s).empty());
        auto other = card(2);
        for (int i = 0; i < 3; ++i) run(follow, other);
        CHECK(all_on(other) && !follow.next(other));
    }
    { // A card without XOC and without I2C still gets the rail limits, and the switch can name the rest.
        LimitsFollow follow; follow.set(true, true); auto s = card(); s.data.xoc_known = s.data.i2c.available = false;
        CHECK(run(follow, s) == Op::set_rail_mode && !follow.next(s) && follow.missing(s) == "XOC, I2C");
        s.data.xoc_known = true; CHECK(run(follow, s) == Op::set_xoc); // read again after a failed read
    }
    { // A mode that does not come on is tried twice and does not hold up the others. A refused submit is no attempt.
        LimitsFollow follow; follow.set(true, true); auto s = card();
        for (int i = 0; i < 5; ++i) { const auto c = follow.next(s); CHECK(c && c->operation == Op::set_xoc && !c->quiet); follow.refused(*c); }
        CHECK(run(follow, s, false) == Op::set_xoc && run(follow, s, false) == Op::set_xoc);
        CHECK(run(follow, s) == Op::set_rail_mode && run(follow, s) == Op::i2c_gate && !follow.next(s) && follow.missing(s) == "XOC");
        auto again = card(2); CHECK(run(follow, again) == Op::set_xoc);
    }
    { // Off goes the other way round, happens once, and leaves later changes alone.
        LimitsFollow follow; follow.set(true, false); auto s = card(); for (int i = 0; i < 3; ++i) run(follow, s);
        follow.set(false, true); CHECK(!follow.wanted() && !follow.settled(s));
        CHECK(run(follow, s) == Op::i2c_gate && run(follow, s) == Op::set_rail_mode && run(follow, s) == Op::set_xoc);
        CHECK(!follow.next(s) && !LimitsFollow::any_on(s.data));
        s.data.xoc_enabled = true; CHECK(!follow.next(s) && follow.settled(s));
    }
    { // An I2C voltage that could not be taken back keeps its mode visible.
        LimitsFollow follow; follow.set(true, false); auto s = card(); for (int i = 0; i < 3; ++i) run(follow, s);
        follow.set(false, true); run(follow, s, false); run(follow, s, false);
        CHECK(run(follow, s) == Op::set_rail_mode && run(follow, s) == Op::set_xoc && !follow.next(s) && LimitsFollow::any_on(s.data));
    }
    std::puts("limits_follow_test passed");
}
