// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pascal_clock_view.h"
#include "pascal_clock_fixture.h"
#include <drutacore/drutacore.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <tuple>

using namespace druta::ui;

namespace {
void check(bool value, const char* message) {
    if (!value) {
        std::fprintf(stderr, "%s\n", message);
        std::abort();
    }
}

struct Frame {
    std::string text;
    PascalClockApply apply;
};

Frame frame(PascalClockViewState& state, const PascalClockTable* table, uint64_t generation,
            const char* click = nullptr, bool edit = true, bool apply = true,
            const std::optional<PascalClockReference>& reference = std::nullopt,
            std::optional<FirmwareGroup> group = {}) {
    constexpr const char* window = "Pascal clocks test";
    if (click) {
        const auto* w = ImGui::FindWindowByName(window);
        check(w != nullptr, "Missing test window");
        const auto pane = ImHashStr("PascalClockSliders", 0, w->ID);
        ImGui::ActivateItemByID(ImHashStr(click, 0, pane));
    }
    Frame f;
    ImGui::NewFrame();
    ImGui::SetNextWindowSize({1100, 740});
    ImGui::Begin(window);
    ImGui::LogToBuffer();
    f.apply = draw_pascal_clock_sliders(state, table, generation, edit, apply, reference, group);
    f.text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    ImGui::End();
    ImGui::Render();
    return f;
}

// The voltages go beside the power limits only where both fit.
void check_side_by_side(const PascalClockTable& table) {
    for (const bool wide : {false, true}) {
        ImGui::GetIO().DisplaySize = {1920, 1000};
        PascalClockViewState state;
        ImGui::NewFrame();
        ImGui::SetNextWindowSize({(wide ? 90 : 50) * ImGui::GetFontSize(), 740});
        ImGui::Begin(wide ? "Wide BIOS test" : "Narrow BIOS test");
        const auto panel = ImGui::GetID("PascalClockSliders");
        ImGui::LogToBuffer();
        draw_pascal_clock_sliders(state, &table, 1, true, true, std::nullopt, {});
        const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
        check((ImGui::TableFindByID(ImHashStr("firmware_columns", 0, panel)) != nullptr) == wide, "Two columns only in a wide page");
        check(text.find("BIOS power and current limits") != std::string::npos && text.find("BIOS voltage limits") != std::string::npos,
              "Both sections are drawn at every width");
        check((text.find("BIOS clocks") < text.find("BIOS voltage limits")) == wide, "The left column is finished before the right one");
        ImGui::End();
        ImGui::Render();
    }
}

void check_clock_column_widths(const PascalClockTable& clocks, float width, const ImGuiStyle& style) {
    const auto old_style = ImGui::GetStyle();
    ImGui::GetStyle() = style;
    ImGui::NewFrame();
    ImGui::SetNextWindowSize({width, 690});
    ImGui::Begin("Clock column sizing test");
    ImGui::LogToBuffer();
    const auto panel = ImGui::GetID("PascalClockSliders");
    PascalClockViewState state;
    draw_pascal_clock_sliders(state, &clocks, 1, true, true,
                             PascalClockReference{1800.0, 1037.5, 1056.25});
    const std::string text = ImGui::GetCurrentContext()->LogBuffer.c_str();
    ImGui::LogFinish();
    check(text.find("1764.0 MHz") != std::string::npos, "The narrow layout still shows the estimated ratio frequency");
    const float chrome = 2 * (ImGui::GetFrameHeight() + style.FramePadding.x + style.ItemInnerSpacing.x);
    const auto check_table = [&](const char* id, const char* digits) {
        const auto* table = ImGui::TableFindByID(ImHashStr(id, 0, panel));
        check(table != nullptr, "Clock table is rendered for the selected style");
        const auto& input = table->Columns[2];
        check(input.WorkMaxX - input.WorkMinX - chrome >= ImGui::CalcTextSize(digits).x,
              "The complete numeric value fits beside its two step buttons");
        if (table->Columns[1].WidthGiven < 3 * ImGui::GetFrameHeight())
            std::fprintf(stderr, "%s slider %.0f px in %.0f px (%g DPI, %g px frame)\n", id,
                         table->Columns[1].WidthGiven, table->WorkRect.GetWidth(), style.FontScaleDpi, ImGui::GetFrameHeight());
        check(table->Columns[1].WidthGiven >= 3 * ImGui::GetFrameHeight(),
              "The clock slider keeps usable space when the numeric input is widened");
    };
    check_table("state_ceilings", "1911.5");
    check_table("shared_ratios", "200");
    ImGui::End();
    ImGui::Render();
    ImGui::GetStyle() = old_style;
}
}

int main() {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {1280, 800};
    io.DeltaTime = 1.0f / 60;
    unsigned char* pixels;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

    {
        using Kind = PascalClockKind;
        PascalClockViewState view;
        PascalClockTable pascal;
        pascal.ok = true;
        pascal.fields = {{PascalClockDomain::xbar, 0, 3695, 1417, 7390}, {PascalClockDomain::xbar, -1, 97, 1, 200},
                         {PascalClockDomain::xbar, -1, 3695, 3695, 7390, Kind::maximum}};
        const std::optional<PascalClockReference> peak{PascalClockReference{1911.0, 1200.0, 1200.0}};
        view.sync(3);
        view.stage(pascal.fields[0], 4000);
        check(!view.has_ratio_edit(&pascal), "A state maximum alone offers no recovery boot");
        auto shown = frame(view, &pascal, 3, nullptr, true, true, peak);
        check(shown.text.find("XBAR and SYS maximum (all states)") != std::string::npos &&
              shown.text.find("XBAR should stop at 1847.5 MHz: raise its maximum for all states.") != std::string::npos,
              "The panel names the maximum that still holds XBAR");
        view.stage(pascal.fields[2], 4000);
        check(view.has_ratio_edit(&pascal) && !view.has_ratio_edit(), "Raising it offers the recovery boot");
        shown = frame(view, &pascal, 3, "Review clock changes", true, true, peak);
        check(shown.text.find("should stop at") == std::string::npos &&
              shown.text.find("All states  XBAR maximum   1847.5 to 2000.0 MHz") != std::string::npos, "The review lists it");
    }
    {
        using Kind = PascalClockKind;
        PascalClockViewState legacy;
        PascalClockTable targets;
        targets.ok = targets.state_targets = true;
        targets.fields = {{PascalClockDomain::hub, 0, 1080, 648, 2160}, {PascalClockDomain::pwr, 0, 324, 324, 648},
                          {PascalClockDomain::gpc, 0, 1080, 270, 5570, Kind::minimum},
                          {PascalClockDomain::gpc, 0, 2785, 270, 5570, Kind::maximum},
                          {PascalClockDomain::l2, 0, 89, 1, 200, Kind::ratio},
                          {PascalClockDomain::display, -1, 405, 405, 2160, Kind::minimum},
                          {PascalClockDomain::display, -1, 1080, 405, 2160, Kind::maximum}};
        const auto shown = frame(legacy, &targets, 1).text;
        for (const char* text : {"HUB", "PWR", "GPC min", "GPC max", "Boost limit", "Boost ratio to GPC", "L2", "All states", "DISP max"})
            check(shown.find(text) != std::string::npos, text);
        check(shown.find("P0 estimate") == std::string::npos && shown.find("SYS / Video") == std::string::npos,
              "The legacy table shows no Pascal ratio section");
        check(pascal_clock_display_value(targets.fields[0], 1080) == 540 && pascal_clock_display_value(targets.fields[1], 324) == 324 &&
              pascal_clock_raw_value(targets.fields[0], 600) == 1200 && pascal_clock_raw_value(targets.fields[1], 400) == 400,
              "Doubled and single-rate clocks both read in MHz");
        legacy.stage(targets.fields[2], 3000);
        check(!legacy.current(&targets) && frame(legacy, &targets, 1).text.find("A boost minimum is above its maximum.") != std::string::npos,
              "A minimum above its maximum cannot be reviewed");
        legacy.stage(targets.fields[3], 3200);
        legacy.stage(targets.fields[4], 95);
        check(legacy.current(&targets) && legacy.drafts.size() == 3 && !legacy.has_ratio_edit(), "Three fields of the state stage together");
        const auto review = frame(legacy, &targets, 1, "Review clock changes").text + frame(legacy, &targets, 1).text;
        check(review.find("1392.5 to 1600.0 MHz") != std::string::npos && review.find("89% to 95%") != std::string::npos,
              "The review names both the limit and the ratio");

        PascalClockViewState limits;
        targets.fields.insert(targets.fields.end(), {
            {PascalClockDomain::power_limit, 0, 66000, 0, 1999000, Kind::state, 1000},
            {PascalClockDomain::power_limit, 5, 150000, 0, 1999000, Kind::minimum, 1000, true},
            {PascalClockDomain::power_limit, 5, 250000, 0, 1999000, Kind::state, 1000, true},
            {PascalClockDomain::power_limit, 5, 265000, 0, 1999000, Kind::maximum, 1000, true},
            {PascalClockDomain::current_limit, 7, 20000, 0, 500000, Kind::state, 100},
            {PascalClockDomain::volt_rel, 0, 1137500, 825000, 1250000, Kind::minimum, 6250},
            {PascalClockDomain::volt_rel, 0, 1200000, 825000, 1250000, Kind::maximum, 6250}});
        const auto all = frame(limits, &targets, 1).text;
        for (const char* text : {"GPC max", "BIOS power and current limits", "Board power (250.0 W)", "Rated", "BIOS voltage limits", "REL max", "1200.00"})
            check(all.find(text) != std::string::npos, text);
        check_side_by_side(targets);
        const auto clocks = frame(limits, &targets, 1, nullptr, true, true, {}, FirmwareGroup::clocks).text;
        const auto power = frame(limits, &targets, 1, nullptr, true, true, {}, FirmwareGroup::power).text;
        const auto voltage = frame(limits, &targets, 1, nullptr, true, true, {}, FirmwareGroup::voltage).text;
        check(clocks.find("GPC max") != std::string::npos && clocks.find("Board power") == std::string::npos && clocks.find("REL") == std::string::npos &&
              power.find("Board power") != std::string::npos && power.find("GPC") == std::string::npos && power.find("REL") == std::string::npos &&
              voltage.find("REL min") != std::string::npos && voltage.find("Board power") == std::string::npos && voltage.find("GPC") == std::string::npos,
              "Each group shows only its own fields");
        const auto both = frame(limits, &targets, 1, nullptr, true, true, {}, FirmwareGroup::limits).text;
        check(both.find("Board power") != std::string::npos && both.find("REL min") != std::string::npos && both.find("GPC") == std::string::npos,
              "Power and voltage limits share a section without the clocks");
        auto unpowered = targets;
        unpowered.fields.erase(std::remove_if(unpowered.fields.begin(), unpowered.fields.end(),
            [](const auto& field) { return firmware_group(field.domain) == FirmwareGroup::power; }), unpowered.fields.end());
        const auto voltage_only = frame(limits, &unpowered, 1, nullptr, true, true, {}, FirmwareGroup::limits).text;
        check(voltage_only.find("This BIOS has no power limit") != std::string::npos && voltage_only.find("REL min") != std::string::npos,
              "A BIOS without a power table says so and keeps its voltage limits");
        limits.selected_limit = 7;
        check(frame(limits, &targets, 1, nullptr, true, true, {}, FirmwareGroup::power).text.find("Limit 7 (20.0 A)") != std::string::npos,
              "A current limit reads in amperes");
        check(pascal_clock_raw_value(targets.fields[9], 300) == 300000 && pascal_clock_raw_value(targets.fields[13], 1212.5) == 1212500 &&
              pascal_clock_display_value(targets.fields[13], 1200000) == 1200, "Limits read in W and mV");
        limits.stage(targets.fields[9], 300000);
        check(!limits.current(&targets) && frame(limits, &targets, 1).text.find("A power or current limit is out of order") != std::string::npos,
              "A rated limit above its maximum cannot be reviewed");
        limits.stage(targets.fields[10], 320000);
        limits.stage(targets.fields[13], 1212500);
        check(frame(limits, &targets, 1, nullptr, true, true, {}, FirmwareGroup::clocks).text.find("Review") == std::string::npos,
              "The clock section has no review for limits alone");
        const auto checked = frame(limits, &targets, 1, "Review BIOS changes").text + frame(limits, &targets, 1).text;
        check(checked.find("Board power  Rated   250.00 to 300.00 W") != std::string::npos &&
              checked.find("REL max   1200.00 to 1212.50 mV") != std::string::npos && checked.find("can damage the card") != std::string::npos,
              "The review names each limit in its unit and warns about damage");
        const auto applied = frame(limits, &targets, 1, "Apply and refresh selected GPU").apply;
        check(applied.edits.size() == 3, "Power and voltage limits apply together");

        PascalClockViewState steps;
        auto stepped = targets;
        for (const auto& [step, low, high, clock, top] : {std::tuple{0, 850000, 900000, 540, 810}, {36, 950000, 1112500, 1908, 1908}, {90, 1200000, 1212500, 9000, 9000}})
            for (const auto& [kind, value] : {std::pair{Kind::minimum, low}, {Kind::maximum, high}}) {
                PascalClockField field{PascalClockDomain::volt_step, step, value, 825000, 1250000, kind, 6250};
                field.clock = clock; field.clock_top = top;
                stepped.fields.push_back(field);
            }
        const auto panel = frame(steps, &stepped, 1, nullptr, true, true, {}, FirmwareGroup::limits).text;
        check(steps.selected_step == 36 && panel.find("CLK 36: 954.0 MHz (950.0 - 1112.5 mV)") != std::string::npos &&
              panel.find("REL max") != std::string::npos, "The clock steps open at the highest step within the P0 clock");
        steps.selected_step = 0;
        check(frame(steps, &stepped, 1, nullptr, true, true, {}, FirmwareGroup::voltage).text.find("CLK 0: 270.0 - 405.0 MHz") != std::string::npos,
              "A shared step voltage shows both clocks");
        check(voltage.find("Clock step") == std::string::npos, "A BIOS without clock steps shows no selector");
        auto topped = targets;
        topped.regulator_top = 1212500;
        check(frame(limits, &topped, 1, nullptr, true, true, {}, FirmwareGroup::voltage).text.find("at most 1212.50 mV") != std::string::npos &&
              voltage.find("The driver can ask for at most") == std::string::npos,
              "The voltage limits say how far the driver can go, if the BIOS tells");
        const auto step_field = [&](Kind kind) {
            return *std::find_if(stepped.fields.begin(), stepped.fields.end(), [&](const auto& field) {
                return field.domain == PascalClockDomain::volt_step && field.pstate == 36 && field.kind == kind; });
        };
        steps.stage(step_field(Kind::minimum), 1125000);
        check(!steps.current(&stepped), "A step minimum above its maximum cannot be reviewed");
        steps.stage(step_field(Kind::maximum), 1150000);
        const auto step_review = frame(steps, &stepped, 1, "Review BIOS changes").text + frame(steps, &stepped, 1).text;
        check(step_review.find("CLK 36: 954.0 MHz  Minimum   950.00 to 1125.00 mV") != std::string::npos &&
              step_review.find("Maximum   1112.50 to 1150.00 mV") != std::string::npos, "The review names the clock step");

        PascalClockViewState volts;
        for (const auto kind : {Kind::minimum, Kind::maximum}) {
            PascalClockField field{PascalClockDomain::volt_state, 0, 856250, 800000, 1125000, kind, 6250};
            field.states = 5; field.added_high = 62500;
            stepped.fields.push_back(field);
        }
        const auto floor = stepped.fields[stepped.fields.size() - 2], ceiling = stepped.fields.back();
        const auto states = frame(volts, &stepped, 1, nullptr, true, true, {}, FirmwareGroup::voltage).text;
        check(states.find("P0, P2 min") != std::string::npos && states.find("P0 total with the BIOS correction: 856.25 to 918.75 mV") != std::string::npos,
              "The state voltages name their states and the total");
        volts.stage(floor, 1125000);
        volts.stage(ceiling, 1125000);
        const auto state_review = frame(volts, &stepped, 1, "Review BIOS changes").text + frame(volts, &stepped, 1).text;
        check(state_review.find("P0, P2 min   856.25 to 1125.00 mV") != std::string::npos &&
              state_review.find("correction: 1125.00 to 1187.50 mV") != std::string::npos, "The review and the total follow the drafts");
    }
    {
        // A Tesla card: a list of voltages for each state, and memory timings in clocks, not thousandths.
        const auto tesla = inspect_pascal_clocks(test::tesla_bios_fixture(), DC_ARCH_TESLA);
        const auto field = [&](PascalClockDomain domain, int pstate) {
            return *std::find_if(tesla.fields.begin(), tesla.fields.end(), [&](const auto& f) { return f.domain == domain && f.pstate == pstate; });
        };
        PascalClockViewState view;
        const auto all = frame(view, &tesla, 1).text;
        check(all.find("BIOS memory timing") != std::string::npos && all.find("Row 1 (P0)") != std::string::npos && all.find("tRCDRD") != std::string::npos &&
              all.find("BIOS voltage limits") != std::string::npos && all.find("1150.00") != std::string::npos &&
              all.find("BIOS voltage limit |") == std::string::npos && all.find("Raise the minimum") == std::string::npos,
              "The BIOS page has the timings and state voltages of a Tesla card");
        check(view.selected_timing == 1, "The first timing row of P0 comes first");
        check(frame(view, &tesla, 1, nullptr, true, true, {}, FirmwareGroup::limits).text.find("tRCDRD") == std::string::npos &&
              frame(view, &tesla, 1, nullptr, true, true, {}, FirmwareGroup::timings).text.find("1150.00") == std::string::npos,
              "Limits and timings can be shown apart");
        view.stage(field(PascalClockDomain::mem_cl, 1), 12);
        check(view.drafts.empty(), "A value outside the list is not staged");
        view.stage(field(PascalClockDomain::mem_cl, 1), 7);
        view.stage(field(PascalClockDomain::mem_rfc, 1), pascal_clock_raw_value(field(PascalClockDomain::mem_rfc, 1), 50));
        view.stage(field(PascalClockDomain::volt_state, 0), 1180000);
        const auto review = frame(view, &tesla, 1, "Review BIOS changes").text + frame(view, &tesla, 1).text;
        check(review.find("Row 1 (P0)   CL   11 to 7") != std::string::npos && review.find("Row 1 (P0)   tRFC   56 to 50") != std::string::npos &&
              review.find("P0   1150.00 to 1180.00 mV") != std::string::npos && review.find("too tight") != std::string::npos, "The review names the timing row");
        const auto apply = frame(view, &tesla, 1, "Apply and refresh selected GPU").apply;
        check(apply.edits.size() == 3 && plan_pascal_clocks(test::tesla_bios_fixture(), apply.edits, DC_ARCH_TESLA).ok, "The reviewed edits can be written");
    }

    PascalClockViewState state;
    PascalClockTable table;
    table.ok = true;
    table.fields = {{PascalClockDomain::gpc, 8, 280, 270, 400},
                    {PascalClockDomain::gpc, 0, 3823, 1900, 4200},
                    {PascalClockDomain::sys, 0, 3417, 1300, 3600},
                    {PascalClockDomain::xbar, -1, 98, 1, 200},
                    {PascalClockDomain::sys, -1, 92, 1, 200}};
    auto first = frame(state, &table, 10);
    check(state.selected_pstate == 0 && first.text.find("SYS / Video") != std::string::npos,
          "Select P0 by default and display shared SYS / Video");
    check(first.text.find("all states") != std::string::npos && first.apply.edits.empty(), "Show global scope");
    check(first.text.find("P0 estimate needs a current V/F curve and NVVDD limit.") != std::string::npos &&
          first.text.find("1798.3 MHz") == std::string::npos,
          "Ratios remain available when the P0 peak is missing");

    const PascalClockReference p0_reference{1835.0, 1050.0, 1056.25};
    const auto estimates = frame(state, &table, 10, nullptr, true, true, p0_reference);
    check(estimates.text.find("1798.3 MHz") != std::string::npos &&
          estimates.text.find("1688.2 MHz") != std::string::npos &&
          estimates.text.find("P0 V/F peak is") != std::string::npos &&
          estimates.text.find("1050.00 mV") != std::string::npos &&
          estimates.text.find("1056.25 mV") != std::string::npos,
          "XBAR and SYS estimates use the given P0 peak and display its NVVDD evidence");

    check(pascal_clock_display_value(table.fields[1], 3823) == 1911.5 &&
          pascal_clock_raw_value(table.fields[1], 1800.5) == 3601 &&
          pascal_clock_raw_value(table.fields[1], 1800.20) == 3600, "Half-MHz precision");
    check(pascal_clock_display_value(table.fields[3], 98) == 98 &&
          pascal_clock_raw_value(table.fields[3], 97.2) == 97 &&
          pascal_clock_raw_value(table.fields[3], 201) == 200 &&
          pascal_clock_raw_value(table.fields[4], 201) == 200, "Whole-percent precision and ratio bounds");

    state.stage(table.fields[3], 201);
    state.stage(table.fields[4], 201);
    check(state.drafts.empty(), "Refuse either ratio above the table's upper bound");

    state.stage(table.fields[1], 3601);
    constexpr const char* recovery = "Use recovery boot for this Apply";
    check(frame(state, &table, 10).text.find(recovery) == std::string::npos,
          "Per-state ceilings do not offer a recovery boot");
    state.selected_pstate = 8;
    state.stage(table.fields[0], 279);
    state.stage(table.fields[3], 200);
    state.stage(table.fields[4], 200);
    auto early = frame(state, &table, 10, "Apply and refresh selected GPU");
    check(early.text.find(recovery) != std::string::npos && !state.arm_safe_mode,
          "Recovery boot is optional and off as soon as a ratio edit is staged");
    auto script = frame(state, &table, 10, "View recovery script");
    check(state.view_recovery_script_requested && !state.arm_safe_mode && script.apply.edits.empty(),
          "Inspecting the script only requests the text viewer");
    state.view_recovery_script_requested = false;
    frame(state, &table, 10, recovery);
    check(state.arm_safe_mode, "A ratio draft can select recovery before review");
    check(early.apply.edits.empty() && state.drafts.size() == 4, "Stage changes across states before review");
    auto staged_reference = p0_reference;
    staged_reference.staged = true;
    auto preview = frame(state, &table, 10, "Review clock changes", true, true, staged_reference);
    check(preview.apply.edits.empty() && state.reviewing, "Review does not apply");
    check(preview.text.find(recovery) != std::string::npos && state.arm_safe_mode,
          "The same recovery option remains visible at review");
    frame(state, &table, 10, recovery);
    check(!state.arm_safe_mode && state.reviewing, "Recovery can be deselected at review");
    check(preview.text.find("Estimated P0 target: 3670.0 MHz") != std::string::npos &&
          preview.text.find("--recover-clock-overrides") != std::string::npos,
          "Clock review shows the projected frequency and Safe Mode recovery before Apply");
    check(preview.text.find("P0  GPC maximum   1911.5 to 1800.5 MHz") != std::string::npos &&
          preview.text.find("P8  GPC maximum   140.0 to 139.5 MHz") != std::string::npos &&
          preview.text.find("All states  XBAR ratio   98% to 200%") != std::string::npos &&
          preview.text.find("All states  SYS / Video ratio   92% to 200%") != std::string::npos,
          "Review includes all states, units and both values");
    const std::string double_peak = "3670.0 MHz";
    const auto peak_first = preview.text.find(double_peak);
    check(peak_first != std::string::npos && preview.text.find(double_peak, peak_first + double_peak.size()) != std::string::npos &&
          preview.text.find("Staged P0 V/F peak is") != std::string::npos && state.selected_pstate == 8,
          "Both staged 200 percent ratios still use the P0 peak while viewing P8");
    auto locked = frame(state, &table, 10, "Apply and refresh selected GPU", true, false);
    check(locked.apply.edits.empty() && !state.reviewing && state.drafts.size() == 4, "Locked Apply retains drafts");
    frame(state, &table, 10, "Review clock changes");
    state.stage(table.fields[1], 3603);
    check(!state.reviewing && state.drafts.size() == 4, "Updating a draft requires new review");
    frame(state, &table, 10, "Review clock changes");
    auto applied = frame(state, &table, 10, "Apply and refresh selected GPU");
    check(!applied.apply.arm_safe_mode, "A manual Apply does not request a boot change");
    check(applied.apply.edits.size() == 4 && applied.apply.edits[0].value == 3603 &&
          applied.apply.edits[2].domain == PascalClockDomain::xbar && applied.apply.edits[2].pstate == -1 &&
          applied.apply.edits[2].value == 200 &&
          applied.apply.edits[3].domain == PascalClockDomain::sys && applied.apply.edits[3].pstate == -1 &&
          applied.apply.edits[3].value == 200 && !state.reviewing,
          "Confirm the reviewed batch once");
    check(frame(state, &table, 10, "Apply and refresh selected GPU").apply.edits.empty() && state.drafts.size() == 4,
          "A refused Apply keeps its drafts for another review");
    auto landed = table;
    for (auto& field : landed.fields)
        for (const auto& edit : applied.apply.edits)
            if (field.domain == edit.domain && field.pstate == edit.pstate) field.current = edit.value;
    frame(state, &landed, 10);
    check(state.drafts.empty(), "Drafts end once the clocks read back");

    state.stage(table.fields[1], 3601);
    auto stale = table;
    stale.fields[1].current = 3820;
    frame(state, &table, 10, "Review clock changes");
    auto mismatch = frame(state, &stale, 10, "Apply and refresh selected GPU");
    check(mismatch.apply.edits.empty() && !state.reviewing && state.drafts.size() == 1, "Refuse a stale preimage");
    frame(state, nullptr, 10);
    check(state.drafts.size() == 1, "A transient read keeps local drafts");
    frame(state, &stale, 10, "Discard drafts");
    check(state.drafts.empty(), "Discard stale drafts");

    state.stage(table.fields[1], 3601);
    state.stage(table.fields[1], table.fields[1].current);
    check(state.drafts.empty(), "Returning a slider to the read value removes its draft");
    state.stage(table.fields[3], 100);
    frame(state, &table, 10, recovery);
    frame(state, &table, 10, "Review clock changes");
    auto armed = frame(state, &table, 10, "Apply and refresh selected GPU");
    check(armed.apply.arm_safe_mode && armed.apply.edits.size() == 1 && !state.arm_safe_mode,
          "An explicitly opted-in Apply consumes the choice once");
    state.stage(table.fields[4], 94);
    frame(state, &table, 10, recovery);
    state.stage(table.fields[4], 95);
    check(!state.arm_safe_mode, "Changing the reviewed edit clears the old boot choice");
    frame(state, &table, 10, recovery);
    frame(state, &table, 10, "Discard drafts");
    check(!state.arm_safe_mode && state.drafts.empty(), "Discard clears the boot choice");
    state.stage(table.fields[4], 94);
    frame(state, &table, 10, recovery);
    state.stage(table.fields[4], table.fields[4].current);
    check(!state.arm_safe_mode && state.drafts.empty(), "Reverting the last ratio clears the boot choice");
    state.stage(table.fields[1], 3601);
    state.stage(table.fields[3], 100);
    frame(state, &table, 10, recovery);
    frame(state, &table, 10, "Review clock changes");
    auto switched = frame(state, &table, 11, "Apply and refresh selected GPU");
    check(switched.apply.edits.empty() && state.drafts.empty() && !state.arm_safe_mode && !state.reviewing && state.selected_pstate == 0,
          "A new adapter generation cannot apply previous drafts");
    PascalClockTable partial;
    partial.ok = true;
    partial.fields = {table.fields[0]};
    frame(state, &partial, 11);
    check(state.selected_pstate == 8, "Accept an adapter whose only shown state is P8");
    PascalClockViewState ratio_only_state;
    partial.fields = {table.fields[3]};
    auto ratio_only = frame(ratio_only_state, &partial, 12, nullptr, true, true, p0_reference);
    check(ratio_only.text.find("1798.3 MHz") != std::string::npos &&
          ratio_only.text.find("P0 V/F peak is") != std::string::npos,
          "A ratio-only layout uses the supplied P0 peak without a state selector");
    partial.fields = {{PascalClockDomain::gpc, 0, 3200, 3200, 3200}};
    auto fixed = frame(ratio_only_state, &partial, 12);
    check(!has_writable_pascal_clock(&partial, PascalClockDomain::gpc) && fixed.text.find("##slider") == std::string::npos &&
          fixed.text.find("Maximum") == std::string::npos, "Hide a fixed field instead of presenting a dead slider");
    ImGuiStyle focused;
    focused.FramePadding = {10, 7};
    focused.ItemInnerSpacing = {8, 6};
    check_clock_column_widths(table, 500, focused);
    ImGuiStyle classic;
    classic.ScaleAllSizes(1.5f);
    classic.FontScaleDpi = 1.5f;
    check_clock_column_widths(table, 500, classic);
    ImGui::DestroyContext();
    std::puts("Pascal clock slider view passed");
}
