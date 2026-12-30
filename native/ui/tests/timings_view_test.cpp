/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "timings_view.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
using namespace druta::ui;
static unsigned checks = 0;
#define CHECK(x) do{++checks;if(!(x)){std::fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#x);std::abort();}}while(false)
namespace {
bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
// A GeForce GTX 780 Ti at P0 that Druta holds there.
struct Page {
    TimingsViewState state;
    LiveData data;
    std::shared_ptr<TimingViewData> timings = std::make_shared<TimingViewData>();
    bool busy = false, unlocked = true, connected = true, adaptive_shown = false;
    float width = 1400;
    std::string text;
    float bottom = 0;
    Page() {
        data.connected = true; data.clock_architecture = DC_ARCH_KEPLER;
        data.telemetry_valid = true; data.telemetry.present = DC_T_PSTATE | DC_T_MEM; data.telemetry.mem = 3500;
        data.frequency.legacy_available = data.frequency.legacy_known = true;
        data.frequency.adaptive_known = data.frequency.adaptive_available = data.frequency.adaptive_on = true;
        timings->driver.status = TimingDriverStatus::ready;
        auto& s = timings->snapshot; s.ok = s.writable = s.top_band = true; s.codename = "GK110B";
        const auto& layout = timing_layout(TimingLayoutKind::legacy);
        for (const auto& reg : layout.registers) s.broadcast.push_back({reg.name, layout.base + reg.offset, 0});
        for (const auto& f : layout.fields) s.fields.push_back({f.name, f.reg, f.description, f.lo, f.lo + f.width - 1u, (1u << f.width) - 1u, f.structural});
        set("RC", 71); set("FAW", 32);
        data.timings = timings;
        force(true);
    }
    void force(bool on) { data.frequency.ownership.mode = on ? FrequencyLockMode::legacy_p0 : FrequencyLockMode::none; data.frequency.ownership.confirmed = on; }
    void set(const char* name, uint32_t value) {
        const auto* field = timing_field(timings->snapshot, name); CHECK(field);
        for (auto& w : timings->snapshot.broadcast) if (w.name == field->reg) w.value = (w.value & ~(field->maximum << field->lo)) | value << field->lo;
    }
    TimingsContext context() const {
        FrequencyLockViewContext f; f.connected = connected; f.busy = busy; f.unlocked = unlocked;
        return {data, f, 7, false, adaptive_shown};
    }
    TimingsViewOutput draw() {
        ImGui::NewFrame(); ImGui::SetNextWindowSize({width, 1000}); ImGui::Begin("page"); ImGui::LogToBuffer(0);
        auto out = draw_timings(state, context());
        bottom = ImGui::GetCursorPosY();
        text = ImGui::GetCurrentContext()->LogBuffer.c_str(); ImGui::LogFinish(); ImGui::End(); ImGui::Render();
        return out;
    }
    TimingsViewOutput press(const char* label) { ImGui::ActivateItemByID(ImGui::FindWindowByName("page")->GetID(label)); return draw(); }
};
bool one(const TimingsViewOutput& out, Command::Operation operation) { return out.commands.size() == 1 && out.commands[0].operation == operation; }
void table() {
    Page p; auto out = p.draw();
    CHECK(out.commands.empty() && out.frequency.empty());
    CHECK(has(p.text, "GK110B") && has(p.text, "P0 is forced") && has(p.text, "RC") && has(p.text, "71") && has(p.text, "T12_LO"));
    for (const auto& field : p.timings->snapshot.fields) CHECK(field.structural || has(p.text, field.name.c_str()));
    // Typing a value keeps it until Apply; the value the card has is no change.
    edit_timing(p.state, p.timings->snapshot, "RC", 70); CHECK(p.state.edits.size() == 1);
    edit_timing(p.state, p.timings->snapshot, "RC", 9999); CHECK(p.state.edits[0].value == 255);
    edit_timing(p.state, p.timings->snapshot, "RC", 71); CHECK(p.state.edits.empty());
    edit_timing(p.state, p.timings->snapshot, "NOPE", 1); CHECK(p.state.edits.empty());
    CHECK(p.press("###apply_timings").commands.empty());
    edit_timing(p.state, p.timings->snapshot, "RC", 70); edit_timing(p.state, p.timings->snapshot, "FAW", 28);
    p.draw(); CHECK(has(p.text, "Apply timings (2)"));
    out = p.press("###apply_timings");
    CHECK(one(out, Command::Operation::timings_apply) && out.commands[0].timing_editor && out.commands[0].timing_editor->fields == p.state.edits);
    // The card has them now: nothing is left to apply. A new card drops everything.
    p.set("RC", 70); p.draw(); CHECK(p.state.edits.size() == 1 && p.state.edits[0].field == "FAW");
    p.press("Discard changes"); CHECK(p.state.edits.empty());
    edit_timing(p.state, p.timings->snapshot, "FAW", 28); sync_timings_view(p.state, p.timings.get(), 8); CHECK(p.state.edits.empty());
}
void greyed_unless_p0() {
    Page p; p.draw(); CHECK(timing_table_blocked(p.context()).empty() && timing_p0_method(p.data) == TimingP0::legacy);
    p.force(false); edit_timing(p.state, p.timings->snapshot, "RC", 70);
    p.draw(); CHECK(has(p.text, "Force P0 to change timings") && has(p.text, "P0 is not forced") && has(p.text, "RFC"));
    CHECK(p.press("###apply_timings").commands.empty() && p.state.edits.size() == 1);
    auto out = p.press("Force P0"); CHECK(out.frequency.size() == 1 && out.frequency[0].action == FrequencyLockAction::legacy_p0);
    p.force(true); out = p.press("Force P0"); CHECK(out.frequency.size() == 1 && out.frequency[0].action == FrequencyLockAction::release);
    p.force(false);
    // Each other way to hold P0.
    p.data.frequency.adaptive_on = false; CHECK(timing_p0_method(p.data) == TimingP0::adaptive_off && timing_table_blocked(p.context()).empty());
    p.data.frequency.adaptive_on = true;
    p.data.tuning.owned = p.data.tuning.confirmed = true; CHECK(timing_p0_method(p.data) == TimingP0::vf_hold && timing_table_blocked(p.context()).empty()); p.data.tuning = {};
    p.data.frequency.current = FrequencyRange{1500, 1500}; CHECK(timing_p0_method(p.data) == TimingP0::clock_lock); p.data.frequency.current.reset();
    CHECK(!timing_table_blocked(p.context()).empty());
    // The card still has to be there; one failed P-state read does not take the table away.
    p.force(true); p.data.telemetry.pstate = 8; CHECK(has(timing_table_blocked(p.context()), "not reached P0"));
    p.data.telemetry.present = DC_T_MEM; CHECK(timing_table_blocked(p.context()).empty()); p.data.telemetry.present |= DC_T_PSTATE; p.data.telemetry.pstate = 2;
    CHECK(timing_table_blocked(p.context()).empty()); p.data.telemetry.pstate = 0;
    p.unlocked = false; CHECK(has(timing_table_blocked(p.context()), "Unlock controls")); p.unlocked = true;
    p.connected = false; CHECK(!timing_table_blocked(p.context()).empty());
}
void other_cards() {
    // Volta and newer: before any read a message alone; with values the table stays greyed.
    Page p; p.data.clock_architecture = 10; p.data.timings.reset(); p.draw();
    CHECK(has(p.text, "GeForce GTX 10 and older") && !has(p.text, "RFC") && !has(p.text, "Start timing driver"));
    p.data.timings = p.timings; p.timings->snapshot.writable = false; p.draw();
    CHECK(has(p.text, "GeForce GTX 10 and older") && has(p.text, "RFC") && !has(p.text, "Force P0"));
    edit_timing(p.state, p.timings->snapshot, "RC", 70); CHECK(p.press("###apply_timings").commands.empty());
    // An unknown generation is not refused for that.
    Page q; q.data.clock_architecture.reset(); CHECK(timing_table_blocked(q.context()).empty());
    // Tesla has its own list before the first read.
    Page t; t.data.clock_architecture = DC_ARCH_TESLA; t.data.timings.reset(); t.draw();
    for (const auto& field : timing_layout(TimingLayoutKind::tesla).fields) CHECK(field.structural || has(t.text, field.name));
}
void driver_and_buttons() {
    Page p; p.timings->snapshot = {}; p.timings->driver = {TimingDriverStatus::stopped, "The timing driver (nvtunedrv) is not running"};
    p.draw(); CHECK(has(p.text, "is not running") && has(p.text, "RFC") && has(p.text, "--"));
    p.timings->available = false; p.timings->read_error = "The memory timings of this card are unavailable"; p.draw();
    CHECK(!has(p.text, "Start timing driver") && has(timing_table_blocked(p.context()), "unavailable")); p.timings->available = true; p.timings->read_error.clear(); p.draw();
    CHECK(one(p.press("Start timing driver"), Command::Operation::timings_start_driver));
    CHECK(p.press("Choose driver file...").choose_driver && p.press("Test signing setup...").test_signing_setup);
    CHECK(p.press("Refresh").commands.empty() && !p.press("Load...").load_profile && !p.press("Save...").save_profile);
    Page q; q.draw(); CHECK(!has(q.text, "Start timing driver"));
    CHECK(one(q.press("Refresh"), Command::Operation::timings_read) && q.press("Load...").load_profile && q.press("Save...").save_profile);
    CHECK(q.press("Undo").commands.empty() && q.press("Restore stock").commands.empty());
    q.timings->undo_available = true; q.timings->initial = {{"RC", 73}};
    CHECK(one(q.press("Undo"), Command::Operation::timings_undo) && one(q.press("Restore stock"), Command::Operation::timings_restore_initial));
    auto keep = q.press("Keep applying timings"); CHECK(one(keep, Command::Operation::timings_keep) && keep.commands[0].enabled);
    // It can be turned off wherever the card is.
    q.timings->keep_applying = true; q.force(false); keep = q.press("Keep applying timings");
    CHECK(one(keep, Command::Operation::timings_keep) && !keep.commands[0].enabled);
    q.timings->snapshot.top_band = false; CHECK(!q.press("Save...").save_profile);
    // The adaptive clocking button is not drawn twice where the page has it already.
    Page r; r.draw(); CHECK(has(r.text, "Adaptive clocking: on")); r.adaptive_shown = true; r.draw(); CHECK(!has(r.text, "Adaptive clocking: on"));
    // A card without the P0 request gets the clock lock window instead.
    r.data.frequency.legacy_available = false; r.force(false); CHECK(r.press("Frequency locks...").frequency_locks);
}
void results_and_movement() {
    Page p; p.draw(); const float quiet = p.bottom;
    // An Apply, its result, a failed read: nothing on the page moves.
    p.busy = true; p.draw(); CHECK(p.bottom == quiet); p.busy = false;
    p.timings->message = "Timings applied and read back"; p.timings->message_ok = true; p.timings->revision = 1; p.draw();
    CHECK(p.bottom == quiet && has(p.text, "Timings applied and read back"));
    p.timings->message = "The card ignored the write"; p.timings->message_ok = false; p.timings->read_error = "The card is busy"; p.draw();
    CHECK(p.bottom == quiet && has(p.text, "The card ignored the write. Showing the last values read")); p.timings->message_ok = true; p.draw(); CHECK(p.bottom == quiet && has(p.text, "Showing the last values read") && has(p.text, "71")); p.timings->read_error.clear();
    p.force(false); p.draw(); CHECK(p.bottom == quiet); p.force(true);
    p.data.telemetry.present = 0; p.draw(); CHECK(p.bottom == quiet); p.data.telemetry.present = DC_T_PSTATE | DC_T_MEM;
    // The page's own notice gives way to the next result.
    note_timings(p.state, p.timings.get(), "file note", false); p.draw(); CHECK(has(p.text, "file note") && !has(p.text, "applied and read back"));
    ++p.timings->revision; p.draw(); CHECK(!has(p.text, "file note"));
    // Narrow windows use fewer columns and still show everything.
    for (const float width : {1400.0f, 700.0f, 300.0f}) { p.width = width; p.draw(); p.draw(); for (const auto& f : p.timings->snapshot.fields) CHECK(f.structural || has(p.text, f.name.c_str())); }
}
void files() {
    Page p; p.draw();
    load_timing_values(p.state, *p.timings, ProfileJson{{"fields", {{"RC", 65}, {"FAW", 32}}}});
    CHECK(p.state.edits == std::vector<TimingRequest>({{"RC", 65}})); p.draw(); CHECK(has(p.text, "loaded into the table"));
    // Away from P0 the card holds other timings: a value that equals one of them there is still wanted.
    p.timings->snapshot.top_band = false; load_timing_values(p.state, *p.timings, ProfileJson{{"fields", {{"RC", 65}, {"FAW", 32}}}});
    p.draw(); CHECK(p.state.edits.size() == 2);
    { const auto whole = p.timings->snapshot; p.timings->snapshot.broadcast.clear(); p.timings->snapshot.fields.clear(); p.draw(); CHECK(p.state.edits.size() == 2); p.timings->snapshot = whole; } // no register answered
    p.timings->snapshot.top_band = true; p.draw(); CHECK(p.state.edits == std::vector<TimingRequest>({{"RC", 65}}));
    p.timings->snapshot.memory_after_mhz = 3500; load_timing_values(p.state, *p.timings, ProfileJson{{"format", "druta-native-timing"}, {"codename", "GK110B"}, {"band", {{"memory_mhz", 3000}}}, {"fields", ProfileJson::array({{{"field", "RC"}, {"value", 65}}})}});
    CHECK(has(p.state.notice, "3000") && has(p.state.notice, "3500") && !p.state.notice_ok && p.state.edits.size() == 1);
    // A file that does not fit leaves the table as it is.
    bool refused = false; try { load_timing_values(p.state, *p.timings, ProfileJson{{"fields", {{"RC", 999}}}}); } catch (const std::runtime_error&) { refused = true; }
    CHECK(refused && p.state.edits.size() == 1);
}
}
int main() {
    ImGui::CreateContext(); auto& io = ImGui::GetIO(); io.IniFilename = nullptr; io.DisplaySize = {1500, 1100}; io.DeltaTime = 1.0f / 60;
    unsigned char* pixels = nullptr; int w = 0, h = 0; io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    table(); greyed_unless_p0(); other_cards(); driver_and_buttons(); results_and_movement(); files();
    ImGui::DestroyContext();
    std::printf("timings_view_test: %u checks passed\n", checks);
}
