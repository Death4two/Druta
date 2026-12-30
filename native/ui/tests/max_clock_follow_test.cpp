// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "max_clock_follow.h"
#include <cstdio>
using namespace druta::ui;
namespace {
int failures = 0;
void check(bool ok, const char* why) { if (!ok) { ++failures; std::printf("FAIL: %s\n", why); } }
// A connected, idle session with a readable curve.
struct Card {
    SessionSnapshot s;
    MaxClockFollow follow;
    Card() {
        s.generation = 1;
        s.data.connected = s.data.hold_available = true;
        for (const double mv : {1050.0, 1075.0, 1100.0}) {
            dc_vf_point point{};
            point.volt_mv = mv;
            point.freq_mhz = 2000 + mv;
            s.data.curve.push_back(point);
        }
    }
    std::optional<double> due(bool boost_lock = true, bool allowed = true) { return follow.due(s, boost_lock, allowed); }
    void done(Command::Operation operation, bool ok = true, bool changed = true) {
        ++s.completed_actions;
        s.last_action_may_have_changed = changed;
        s.last_action_operation = operation;
        s.last_action_ok = ok;
    }
    void hold(double cap_mv = 1080) {
        s.data.tuning = {};
        s.data.tuning.owned = s.data.tuning.confirmed = true;
        s.data.tuning.voltage_uv = 1075000;
        s.data.tuning.max_point_cap_mv = cap_mv;
    }
    void take() {  // submits the due hold and lets it succeed
        follow.submitted(s);
        hold();
        done(Command::Operation::hold_max_point);
    }
    void make_way() {  // for another write, as the backend does
        s.data.tuning.owned = s.data.tuning.confirmed = s.data.tuning.steady = false;
        s.data.tuning.yielded = true;
        done(Command::Operation::apply);
    }
};
void holds_and_comes_back_after_other_writes() {
    Card c;
    check(!c.due(), "nothing is held before it is asked for");
    c.follow.start(1);
    check(!c.due(true, false) && c.follow.wanted(), "locked controls only postpone it");
    c.s.data.curve.clear();
    check(!c.due() && c.follow.wanted(), "an unread curve is waited for");
    c.s.data.curve = Card().s.data.curve;
    check(c.due() == 0.0, "the first hold is bounded by the card's limit alone");
    c.follow.submitted(c.s);
    check(!c.due(), "one request at a time");
    c.take();
    const auto held = held_max_point(c.s.data);
    check(!c.due() && held && held->volt_mv == 1075 && held->freq_mhz == 3075, "the held point is shown");
    for (int round = 0; round < 2; ++round) {
        c.make_way();
        c.s.busy = true;
        check(!c.due(), "a busy session is left alone");
        c.s.busy = false;
        check(!held_max_point(c.s.data) && c.due() == 1080.0, "it comes back, no higher than the limit it started with");
        c.take();
        check(!c.due() && c.follow.wanted(), "and stays");
    }
}
void takes_the_steady_setting_over() {
    Card c;
    c.follow.start(1);
    c.due();
    c.take();
    const auto due = [&](bool steady, bool allowed = true) { return c.follow.due(c.s, true, allowed, steady); };
    check(!due(false) && !due(true, false) && due(true) == 1080.0, "a new setting takes the hold again, no higher than before");
    c.follow.submitted(c.s);
    check(!due(true), "once");
    c.take();
    c.s.data.tuning.steady = true;
    c.s.data.tuning.steady_mhz = 3060;
    const auto held = held_max_point(c.s.data);
    check(!due(true) && held && held->freq_mhz == 3060 && held->volt_mv == 1075, "the steady clock is shown");
    check(due(false) == 1080.0, "and back");
    c.follow.submitted(c.s);
    c.done(Command::Operation::hold_max_point, false);
    check(!due(false) && c.follow.wanted() && held_max_point(c.s.data), "a refusal is not repeated, and the hold that is still there stays");
    check(!due(true) && due(false) == 1080.0, "setting it anew asks again");
    c.make_way();
    check(due(false) == 1080.0, "and it still comes back after other writes");
    Card left;
    left.follow.start(1);
    left.s.data.tuning.steady = true;
    check(!left.due() && left.follow.wanted(), "leftovers are waited for");
    left.s.data.tuning = {};
    check(left.due() == 0.0, "then it is taken");
}
void leaves_other_locks_alone() {
    const auto disturb = [](Card& c, int kind) {
        auto& f = c.s.data.frequency;
        if (kind == 0) { f.current_known = true; f.current = FrequencyRange{2000, 2000}; }  // of another program
        if (kind == 1) f.ownership = {FrequencyLockMode::nvml, true, false, FrequencyRange{1000, 2500}};
        if (kind == 2) c.s.data.tuning.owned = true;  // a hold of a point that the user picked
        if (kind == 3) c.s.data.i2c.clock_owned = true;
    };
    for (int kind = 0; kind < 4; ++kind) {
        Card c;
        c.follow.start(1);
        disturb(c, kind);
        check(!c.due() && !c.follow.wanted(), "an existing lock or hold is not replaced");
        Card later;
        later.follow.start(1);
        later.due();
        later.take();
        later.due();
        later.s.data.tuning = {};
        disturb(later, kind);
        check(!later.due() && !later.follow.wanted(), "nor one that replaced it");
    }
    for (int kind = 0; kind < 3; ++kind) {
        Card c;
        c.follow.start(1);
        c.due();
        c.take();
        c.due();
        if (kind == 0) c.s.data.tuning = {};  // Release or Reset controls
        if (kind == 1) { c.s.generation = 2; c.s.data.tuning = {}; }
        check(!c.due(kind != 2) && !c.follow.wanted(), "it ends with its hold, its session and Boost Lock+");
        c.s.data.tuning = {};
        check(!c.due(), "and does not come back by itself");
    }
}
void stops_after_a_refusal_and_joins_the_users_press() {
    Card c;
    c.follow.start(1);
    check(c.due().has_value(), "due");
    c.follow.submitted(c.s);
    c.done(Command::Operation::hold_max_point, false);
    check(!c.due() && !c.follow.wanted() && !c.due(), "a refused hold is not repeated");
    c.take();
    check(!c.due() && c.follow.wanted(), "Lock maximum clock starts it again");
}
}
void repeats_a_failed_read() {
    const auto fail = [](Card& c, bool changed) { c.follow.submitted(c.s); c.done(Command::Operation::hold_max_point, false, changed); };
    Card c;
    c.follow.start(1);
    c.due();
    c.take();
    c.due();
    c.make_way();
    for (int round = 0; round < 2; ++round) {
        check(c.due() == 1080.0, "asked for");
        fail(c, false);
        check(c.due() == 1080.0, "a read that failed once does not end it");
        fail(c, false);
        check(c.due() == 1080.0, "nor twice");
        if (!round) { c.take(); c.due(); c.make_way(); }
    }
    fail(c, false);
    check(!c.due() && !c.follow.wanted(), "then it ends");
    // The hold is still there: only its change to a steady clock failed.
    Card there;
    there.follow.start(1);
    there.due();
    there.take();
    int asked = 0;
    for (int i = 0; i < 6; ++i)
        if (there.follow.due(there.s, true, true, true)) { ++asked; fail(there, false); }
    check(asked == 3 && there.follow.wanted(), "bounded there too, and the hold is kept");
    // Bringing it back is also repeated when the failed try had changed something and undone it.
    Card back;
    back.follow.start(1);
    back.due();
    back.take();
    back.due();
    back.make_way();
    for (asked = 0; asked < 9 && back.due(); ++asked) fail(back, true);
    check(asked == 3 && !back.follow.wanted(), "three times at most");
    // The user's release is final, also when a part of it fails.
    Card released;
    released.follow.start(1);
    released.due();
    released.take();
    released.due();
    released.s.data.tuning.max_point_cap_mv = 0;
    released.s.data.tuning.confirmed = false;
    released.done(Command::Operation::release_hold, false);
    check(!released.follow.due(released.s, true, true, true) && !released.follow.wanted(), "nothing is taken again");
    // Saving a profile makes it give way too, which locked controls allow.
    Card locked;
    locked.follow.start(1);
    check(!locked.follow.due(locked.s, true, true, false, false) && locked.follow.wanted(), "locked controls postpone the first one");
    locked.due();
    locked.take();
    check(!locked.follow.due(locked.s, true, true, true, false), "and a change of the setting");
    locked.make_way();
    check(locked.follow.due(locked.s, true, true, false, false) == 1080.0, "but not its return");
    // A press of the user that fails is not repeated.
    Card press;
    press.done(Command::Operation::hold_max_point, false, false);
    check(!press.due() && !press.follow.wanted(), "not asked for");
}
int main() {
    holds_and_comes_back_after_other_writes(); takes_the_steady_setting_over(); leaves_other_locks_alone(); stops_after_a_refusal_and_joins_the_users_press(); repeats_a_failed_read();
    std::printf("Maximum clock follow: %d failures\n", failures);
    return failures ? 1 : 0;
}
