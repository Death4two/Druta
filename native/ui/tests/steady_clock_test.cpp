// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "safety_fixture.h"
#include "tuning_actions.h"
#include <cmath>
#include <cstring>
#include <functional>
using namespace safety;
namespace {
// A card with an RTX 50-like top of the curve, read in whole MHz on a 7.5 MHz grid.
constexpr int count = 8;
constexpr double volts[count] = {1045, 1050, 1060, 1065, 1070, 1075, 1085, 1100};
constexpr double base_mhz[count] = {3067.5, 3075, 3090, 3105, 3112.5, 3127.5, 3142.5, 3165};
struct Card {
    int64_t delta[count]{};
    int32_t floor_uv = 0, first_floor_uv = 0;
    bool held = false;
    uint32_t hold_uv = 0;
    bool coarse = false;  // a point with an offset is evaluated from a base on a 15 MHz grid, as seen on an RTX 5090
    bool floor_bounded = false;  // like the driver interface: nothing below the starting value
    bool floor_refused = false, curve_refused = false, unread = false, clear_refused = false;
    int writes = 0, first_point = 90;
    std::string order;
    std::function<void()> before_write;
    void written(const char* what) { if (before_write) before_write(); ++writes; order += what; }
    bool stock() const { for (auto d : delta) if (d) return false; return !held && !floor_uv; }
} card;
dc_gpu_identity id{};
dc_status DC_CALL ok_lock(dc_gpu*) { return DC_OK; }
TuningApi api(std::shared_ptr<SteadyRecords> records) {
    TuningApi a{};
    a.lock = ok_lock; a.unlock = ok_lock;
    a.identity = [](const dc_gpu*, dc_gpu_identity* p) -> dc_status { *p = id; return DC_OK; };
    a.vf_status = [](dc_gpu*, int32_t, int64_t, dc_vf_lock_status* out) -> dc_status { *out = {}; out->locked = card.held; out->lock = {6, 3, card.hold_uv, 1}; return card.unread ? DC_E_FAILED : DC_OK; };
    a.clock_status = [](dc_gpu*, dc_clk_lock_status* out) -> dc_status { *out = {}; return DC_OK; };
    a.vf_set = [](dc_gpu*, int64_t uv, int32_t, int64_t, dc_outcome* out) -> dc_status { card.written("H"); card.held = true; card.hold_uv = static_cast<uint32_t>(uv); out->ok = 1; return DC_OK; };
    a.vf_clear = [](dc_gpu*, int32_t, int64_t, int32_t, int64_t, dc_outcome* out) -> dc_status { card.written("h"); if (!card.clear_refused) card.held = false; out->ok = !card.clear_refused; return DC_OK; };
    a.recovery_pending = [](const dc_gpu*) -> int32_t { return 0; };
    a.recover = [](dc_gpu*, dc_outcome*) -> dc_status { return DC_E_FAILED; };
    a.limits = [](dc_gpu*, dc_rails_limit_set* out) -> dc_status { if (card.unread) return DC_E_FAILED; out->present = 1; out->rails[0].has_base = 1; out->rails[0].fields[3] = card.floor_uv / 1000.0; return DC_OK; };
    a.initial_get = [](dc_gpu*, int32_t, int32_t* has, int32_t* values) -> dc_status { *has = 1; values[3] = card.first_floor_uv; return DC_OK; };
    a.initial_set = [](dc_gpu*, int32_t, const int32_t* values, int32_t*) -> dc_status { card.first_floor_uv = values[3]; return DC_OK; };
    a.snapshot = [](dc_gpu*, dc_vf_delta_snapshot* out) -> dc_status { if (card.unread) return DC_E_FAILED; out->freq_div = 1; out->count = count; for (int i = 0; i < count; ++i) out->deltas[i] = {card.first_point + i, card.delta[i]}; return DC_OK; };
    a.apply_deltas = [](dc_gpu*, const dc_vf_delta* rows, size_t n, dc_outcome* out) -> dc_status {
        card.written("c");
        for (size_t i = 0; i < n && !card.curve_refused; ++i) card.delta[rows[i].idx - card.first_point] = rows[i].delta_khz;
        out->ok = !card.curve_refused; return DC_OK; };
    a.set_limits = [](dc_gpu*, int32_t rail, const dc_rails_raw_request* q, int32_t enabled, int32_t xoc, dc_outcome* out, dc_rails_setter_writes*) -> dc_status {
        CHECK(rail == 0 && q->count == 1 && q->order[0] == 3 && q->passed[3] && enabled);
        card.written("f"); const double mv = 800 + q->uv[3] / 1000.0, bound = xoc ? 1500 : 1200;  // as the core has it, or the value now
        const bool refused = card.floor_refused || (mv > bound && q->uv[3] > card.floor_uv) || (card.floor_bounded && q->uv[3] < card.first_floor_uv); if (!refused) card.floor_uv = q->uv[3]; out->ok = !refused; return DC_OK; };
    a.steady = std::move(records);
    return a;
}
std::vector<dc_vf_point> points() {
    std::vector<dc_vf_point> out;
    for (int i = 0; i < count; ++i) {
        dc_vf_point p{}; p.idx = 90 + i; p.volt_mv = volts[i]; p.delta_khz = static_cast<decltype(p.delta_khz)>(card.delta[i]);
        const double base = card.coarse && card.delta[i] ? std::floor(base_mhz[i] / 15) * 15 : base_mhz[i];
        p.freq_mhz = std::floor(base + std::round(card.delta[i] / 7500.0) * 7.5); out.push_back(p);
    }
    return out;
}
SteadyPlan plan(double hold_mv = 1075) {
    std::string why;
    const auto made = plan_steady(points(), 1, 7500, 1000000, hold_mv, card.floor_uv, 800 + card.floor_uv / 1000.0, why);
    CHECK(made && why.empty());
    return *made;
}
struct Bench {
    Folder folder;
    Processes processes;
    Bench() { card = {}; processes.run(10, 5000); processes.run(20, 6000); }
    std::shared_ptr<SteadyRecords> records(std::uint32_t self) { return std::make_shared<SteadyRecords>(folder.path / "active", processes.as(self)); }
    TuningActions window(std::uint32_t self = 10) { return TuningActions(api(records(self)), reinterpret_cast<dc_gpu*>(1), id); }
    std::filesystem::path file() { return records(10)->path(id.uuid); }
};
bool steady(TuningActions& t, double hold_mv = 1075) {
    if (!t.flatten(plan(hold_mv)).ok || !t.hold(6, static_cast<uint32_t>(hold_mv * 1000), false, 0, false).ok) return false;
    t.mark_max_point(hold_mv + 5);
    return t.raise_floor().ok;
}

void plans() {
    card = {};
    // The curve values are those that were tried on an RTX 5090.
    auto p = plan();
    CHECK(p.mhz == 3090 && p.from_mv == 1045 && p.hold_uv == 1075000 && p.floor_written_uv == 275000 && p.points.size() == 7);
    const int64_t written[count] = {22500, 15000, 0, -15000, -22500, -37500, -52500, -75000};  // the two points below are raised
    for (const auto& point : p.points) CHECK(point.idx != 92 && point.written_khz == written[point.idx - 90]);
    p = plan(1100);
    CHECK(p.from_mv == 1070 && p.mhz == 3142 && p.points.size() == 3 && p.floor_written_uv == 300000);  // 1065 mV is out of reach
    CHECK(p.points[0].idx == 94 && p.points[0].written_khz == 30000 && p.points[1].written_khz == 15000 && p.points[2].written_khz == -22500);
    // The user's own offsets and floor are the starting point.
    for (auto& d : card.delta) d = 30000;
    card.floor_uv = 50000;
    p = plan();
    CHECK(p.mhz == 3120 && p.points[0].written_khz == 52500 && p.points[4].prior_khz == 30000 && p.points[4].written_khz == -7500 && p.floor_prior_uv == 50000 && p.floor_written_uv == 275000);
    card.floor_uv = 290000;  // already above it
    CHECK(plan().floor_written_uv == 290000);
    card = {};
    std::string why;
    CHECK(!plan_steady(points(), 1, 7500, 1000000, 1050, 0, 800, why) && !why.empty());   // nothing far enough below
    CHECK(!plan_steady(points(), 1, 7500, 30000, 1075, 0, 800, why));                    // beyond the range of an offset
    CHECK(!plan_steady(points(), 1, 7500, 29000, 1100, 0, 800, why) && plan_steady(points(), 1, 7500, 30000, 1100, 0, 800, why));
    CHECK(!plan_steady(points(), 1, 0, 1000000, 1075, 0, 800, why) && !plan_steady(points(), 0, 7500, 1000000, 1075, 0, 800, why));
    CHECK(!plan_steady(points(), 1, 7500, 1000000, 1075, 0, 0, why) && !plan_steady({}, 1, 7500, 1000000, 1075, 0, 800, why));
}
// What the driver evaluates decides, not what the offsets should give.
void corrections() {
    for (const int64_t offset : {0, 7500, 15000, 23000, 38000, -38000}) {
        card = {}; card.coarse = true;
        for (auto& d : card.delta) d = offset;
        auto p = plan(1100);
        const auto flat = [&] { for (const auto& q : points()) if (q.volt_mv >= p.from_mv && std::abs(q.freq_mhz - p.mhz) > 1) return false; return true; };
        const auto write = [&] { for (const auto& q : p.points) card.delta[q.idx - 90] = q.written_khz; };
        int tries = 0;
        for (write(); !flat() && tries < 4; ++tries) {
            const auto next = correct_steady(p, points(), 1, 7500, 1000000);
            CHECK(next); if (!next) return;
            p = *next; write();
        }
        CHECK(flat() && tries <= 1);
        for (const auto& q : p.points) CHECK(q.prior_khz == offset);
        CHECK(!correct_steady(p, points(), 1, 7500, 1000000));  // nothing left to move
    }
    card = {}; auto p = plan(1100);
    CHECK(!correct_steady(p, points(), 1, 7500, 20000) && !correct_steady(p, points(), 0, 7500, 1000000) && !correct_steady(p, points(), 1, 0, 1000000));
}
void taken_and_put_back() {
    Bench b;
    auto t = b.window();
    card.before_write = [&] { CHECK(std::filesystem::exists(b.file())); };  // evidence before every write
    CHECK(steady(t) && card.order == "cHf" && card.held && card.floor_uv == 275000);
    const auto flat = points();
    for (int i = 0; i < count; ++i) CHECK(flat[i].freq_mhz == 3090);
    CHECK(t.state().steady && t.state().steady_mhz == 3090 && t.state().yields() && t.maintain().ok && card.writes == 3);
    // Reads give the user's own requests.
    auto shown = flat; t.without_steady(shown, 1);
    CHECK(shown[5].freq_mhz == 3127 && shown[5].delta_khz == 0 && shown[1].freq_mhz == 3075 && shown[1].delta_khz == 0);
    CHECK(t.without_steady(0, 3, 275000) == 0 && t.without_steady(0, 3, 1) == 1 && t.without_steady(1, 3, 275000) == 275000 && t.without_steady(0, 2, 275000) == 275000);
    CHECK(t.yield().ok && card.stock() && card.order == "cHffhc" && t.state().yielded && !t.state().maintenance_needed());
    card.before_write = {};
    CHECK(!std::filesystem::exists(b.file()));
    t.follow_limit(); CHECK(t.state().max_point_cap_mv == 0 && t.state().yielded);
    // What the user had is what comes back.
    for (auto& d : card.delta) d = 15000;
    card.floor_uv = 25000;
    CHECK(steady(t) && t.release().ok && !t.state().yielded && card.floor_uv == 25000 && !card.held);
    for (auto d : card.delta) CHECK(d == 15000);
}
// The user's clocks are shown as they were read, also where the driver rounds those of the flat part.
void shown_clocks() {
    Bench b;
    auto t = b.window();
    card.coarse = true;
    const auto before = points();
    auto p = plan();
    CHECK(t.flatten(p).ok);
    const auto next = correct_steady(p, points(), 1, 7500, 1000000);
    CHECK(next && t.yield().ok && t.flatten(*next).ok);
    auto shown = points(); t.without_steady(shown, 1);
    for (int i = 0; i < count; ++i) CHECK(shown[i].freq_mhz == before[i].freq_mhz && shown[i].delta_khz == before[i].delta_khz);
    CHECK(t.release().ok && card.stock());
}
// A card whose voltage limits the user raised can be held above 1200 mV, and the floor follows.
void above_the_normal_bound() {
    Bench b;
    auto t = b.window();
    auto raised = points();
    for (auto& p : raised) p.volt_mv += 150;
    std::string why;
    const auto high = plan_steady(raised, 1, 7500, 1000000, 1225, 0, 800, why);
    CHECK(high && high->floor_written_uv == 425000);
    CHECK(t.flatten(*high).ok && t.hold(6, 1225000, false, 0, false).ok && t.raise_floor().ok && card.floor_uv == 425000);
    CHECK(t.release().ok && card.stock());
}
void failures_leave_nothing() {
    Bench b;
    auto t = b.window();
    card.curve_refused = true;
    CHECK(!t.flatten(plan()).ok && t.release().ok && card.stock() && !t.state().maintenance_needed() && !std::filesystem::exists(b.file()));
    card.curve_refused = false; card.floor_refused = true;
    CHECK(!steady(t) && card.held && t.release().ok && card.stock());
    card.floor_refused = false;
    // One part that does not go back keeps none of the others, and is tried again.
    CHECK(steady(t)); card.floor_refused = true;
    CHECK(!t.release().ok && !card.held && !card.delta[5] && card.floor_uv && t.state().steady && !t.state().yields() && hold_write_blocker(t.state()) && std::filesystem::exists(b.file()));
    CHECK(!t.maintain().ok && t.state().maintenance_needed());
    card.floor_refused = false;
    CHECK(t.maintain().ok && !t.state().yielded);  // it was a release
    // When it only makes way, it can still come back once the rest is off.
    CHECK(steady(t)); card.floor_refused = true;
    CHECK(!t.yield().ok && !card.held && t.state().yielded && t.state().steady && hold_write_blocker(t.state()));
    card.floor_refused = false;
    CHECK(t.maintain().ok && card.stock() && t.state().yielded && t.state().max_point_cap_mv == 1080 && !t.state().maintenance_needed());
    // So it can after a temporary hold for something else, and after a try that failed.
    const auto before_other = t.state();
    CHECK(t.hold(6, 900000, false, 0, false).ok && !t.state().yielded && t.release().ok); t.resume_yield(before_other);
    CHECK(t.state().yielded && t.state().max_point_cap_mv == 1080);
    card.curve_refused = true; CHECK(!t.flatten(plan()).ok && t.yield().ok && t.state().yielded && card.stock()); card.curve_refused = false;
    // A release that leaves the hold on the card is not taken for one that makes way.
    CHECK(steady(t)); card.clear_refused = true;
    CHECK(!t.release().ok && card.held && !t.state().yields() && !t.state().yielded && hold_write_blocker(t.state())); card.clear_refused = false;
    CHECK(t.release().ok && steady(t)); card.floor_refused = true; CHECK(!t.release().ok); card.floor_refused = false;
    CHECK(t.maintain().ok && card.stock() && !t.state().maintenance_needed() && !std::filesystem::exists(b.file()));
    CHECK(steady(t)); card.unread = true;
    CHECK(!t.release().ok && t.state().steady); card.unread = false;
    CHECK(t.release().ok && card.stock());
    CHECK(steady(t)); card.clear_refused = true;
    CHECK(!t.release().ok && card.held && !card.floor_uv && !card.delta[5] && std::filesystem::exists(b.file())); card.clear_refused = false;
    CHECK(!t.state().steady && t.state().maintenance_needed());  // only the hold is left, so it is not called steady
    CHECK(t.release().ok && card.stock() && !std::filesystem::exists(b.file()));
    auto none = TuningActions(api(nullptr), reinterpret_cast<dc_gpu*>(1), id);
    const int before = card.writes;
    CHECK(!none.flatten(plan()).ok && card.writes == before && none.recover_steady().ok);
}
void other_writers_win() {
    Bench b;
    auto t = b.window();
    // The hold ended elsewhere: the rest goes with it.
    CHECK(steady(t)); card.held = false;
    const auto ended = t.maintain();
    CHECK(ended.ok && !ended.message.empty() && card.stock() && !t.state().maintenance_needed() && !t.state().yielded);
    // A driver restart cleared everything: nothing is written.
    CHECK(steady(t)); card = {};
    CHECK(t.maintain().ok && card.stock() && !card.writes && !t.state().steady);
    // Values that another program set stay.
    CHECK(steady(t)); card.floor_uv = 100000; card.delta[5] = 60000;
    CHECK(t.release().ok && card.floor_uv == 100000 && card.delta[5] == 60000 && !card.delta[4] && !card.delta[7] && !card.held);
}
void after_a_crash() {
    Bench b;
    { auto crashed = b.window(10); CHECK(steady(crashed)); }
    card.first_floor_uv = card.floor_uv;  // the next session read it as the starting value
    const int writes = card.writes;
    auto next = b.window(20);
    CHECK(next.recover_steady().ok && card.writes == writes && !next.state().steady);  // the other window still runs
    // Its requests are not taken for the user's: not as the starting value, and not in what is saved.
    CHECK(next.check_marker() && !card.first_floor_uv && !next.check_marker() && card.writes == writes);
    CHECK(next.without_steady(0, 3, 275000) == 275000 && next.without_steady(0, 3, 275000, true) == 0 && next.without_steady(0, 3, 7, true) == 7);
    auto theirs = points(); next.without_steady(theirs, 1); CHECK(theirs[5].delta_khz != 0); next.without_steady(theirs, 1, true); CHECK(theirs[5].delta_khz == 0);
    card.first_floor_uv = card.floor_uv;
    CHECK(!next.flatten(plan()).ok && card.writes == writes);
    b.processes.end(10);
    CHECK(!next.flatten(plan()).ok && card.writes == writes);
    card.unread = true;
    CHECK(!next.recover_steady().ok && next.state().maintenance_needed() && !next.state().yields()); card.unread = false;
    CHECK(next.maintain().ok && card.stock() && !card.first_floor_uv && !next.state().maintenance_needed() && !std::filesystem::exists(b.file()));
    // In one step, with a word about it; and after a restart of the PC there is nothing to do or say.
    for (const bool restarted : {false, true}) {
        b.processes.run(10, 5000);
        { auto crashed = b.window(10); CHECK(steady(crashed)); }
        b.processes.end(10);
        if (restarted) card = {};
        const auto done = next.recover_steady();
        CHECK(done.ok && done.message.empty() == restarted && card.stock() && (!restarted || !card.writes) && !std::filesystem::exists(b.file()));
    }
    // A hold that somebody else took since is not the one that was left.
    b.processes.run(10, 5000);
    { auto crashed = b.window(10); CHECK(steady(crashed)); }
    b.processes.end(10); card.hold_uv = 900000;
    CHECK(next.recover_steady().ok && card.held && !card.floor_uv && !card.delta[5]); card.held = false;
    // The driver interface takes no value below the starting one, which was read with the floor in place.
    b.processes.run(10, 5000);
    { auto crashed = b.window(10); CHECK(steady(crashed)); }
    b.processes.end(10); card.first_floor_uv = card.floor_uv; card.floor_bounded = true;
    CHECK(next.recover_steady().ok && card.stock() && !card.first_floor_uv && !next.left_behind()); card.floor_bounded = false;
    // What cannot be taken off stays known as left behind, with its record for the next start.
    b.processes.run(10, 5000);
    { auto crashed = b.window(10); CHECK(steady(crashed)); }
    b.processes.end(10); card.floor_refused = true;
    CHECK(!next.recover_steady().ok && next.left_behind() && std::filesystem::exists(b.file())); card.floor_refused = false;
    CHECK(next.maintain().ok && card.stock() && !next.left_behind());
    // A plan that was made while another window's steady clock was on the card is not used.
    const auto made = plan();
    card.delta[5] = 7500; const int untouched = card.writes;
    CHECK(!next.flatten(made).ok && card.writes == untouched && !next.state().maintenance_needed() && !std::filesystem::exists(b.file()));
    card.delta[5] = 0; card.floor_uv = 25000;
    CHECK(!next.flatten(made).ok && card.writes == untouched && !std::filesystem::exists(b.file()));
    card = {}; CHECK(steady(next) && next.release().ok);
    // Another driver may list other points: what is not there cannot be left over, and the record goes.
    b.processes.run(10, 5000);
    { auto crashed = b.window(10); CHECK(steady(crashed)); }
    b.processes.end(10); card.first_point = 93; card.held = false;
    CHECK(next.recover_steady().ok && !next.state().maintenance_needed() && !card.floor_uv && !std::filesystem::exists(b.file()));
    card = {};
    // A record that cannot be judged is left alone, and nothing is written over it.
    put(b.file(), "{broken");
    const int before = card.writes;
    CHECK(next.recover_steady().ok && !next.flatten(plan()).ok && card.writes == before && text(b.file()) == "{broken");
}
void setting() {
    Folder folder;
    const auto file = folder.path / "steady-clock.json";
    CHECK(!load_steady_setting(file));
    save_steady_setting(file, true); CHECK(load_steady_setting(file));
    save_steady_setting(file, false); CHECK(!load_steady_setting(file));
    put(file, R"({"enabled":"yes"})"); CHECK(!load_steady_setting(file));
}
}
int main() {
    id.size = sizeof(id); id.nvapi_ok = 1; std::strcpy(id.slot, "0000:02:00.0"); std::strcpy(id.uuid, "GPU-steady");
    plans(); corrections(); taken_and_put_back(); shown_clocks(); above_the_normal_bound(); failures_leave_nothing(); other_writers_win(); after_a_crash(); setting();
    std::puts("Steady clock tests passed");
}
