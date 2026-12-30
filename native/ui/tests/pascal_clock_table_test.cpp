// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../pascal_clock_table.h"
#include "pascal_clock_fixture.h"
#include <drutacore/drutacore.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>

namespace {
using namespace druta::ui;
using Domain = PascalClockDomain;
int checks = 0, failures = 0;
void check(bool condition, const char* why) {
    ++checks;
    if (!condition) { ++failures; std::fprintf(stderr, "%s\n", why); }
}
const PascalClockField* find(const PascalClockTable& table, Domain d, int state, PascalClockKind kind = PascalClockKind::state) {
    const auto it = std::find_if(table.fields.begin(), table.fields.end(), [&](const PascalClockField& field) {
        return field.domain == d && field.pstate == state && field.kind == kind;
    });
    return it == table.fields.end() ? nullptr : &*it;
}
bool near(std::optional<double> actual, double expected) {
    return actual && std::abs(*actual - expected) < 1e-8;
}
void timing() {
    const auto image=test::pascal_timing_fixture();
    const PascalTimingSample sample{3504,0x2966c296,0x38aa};
    const PascalClockEdit edit{Domain::tfaw,0,28,29,sample};
    auto table=inspect_pascal_clocks(image,4);
    inspect_pascal_tfaw(table,image,4,sample);
    check(table.ok && table.timing_sample==sample,"Resolve the P0 memory band and controller fingerprint");
    const auto plan=plan_pascal_clocks(image,{edit});
    auto expected=image;
    expected[0x755]^=2;
    check(plan.ok&&plan.image==expected,"Only one tFAW bit changes, with tCL, reserved CONFIG3 bits and all other rows preserved");
    const auto changed=with_tfaw(sample,29);
    check(plan.ok && plan_pascal_clocks(plan.image,{{Domain::tfaw,0,29,28,changed}}).image==image,"tFAW restores the exact source image");
    auto contradicts=sample;
    contradicts.config3|=0x31000000u;
    check(!plan_pascal_clocks(image,{{Domain::tfaw,0,28,29,contradicts}}).ok,
          "A reported nonzero CONFIG3 high byte must match the ROM");
    auto full=sample;
    full.config3|=0x22000000u;
    check(plan_pascal_clocks(image,{{Domain::tfaw,0,28,29,full}}).image==expected,
          "A complete matching controller word qualifies");
    auto other=image;
    other[0x60c]=2;
    check(!plan_pascal_clocks(other,{edit}).ok,"A row shared with another memory band cannot be changed here");
    other=image;
    std::copy_n(other.begin()+0x748,24,other.begin()+0x728);
    other[0x728+15]=0; // exact upper-byte match vs GP107's known masked counterpart
    check(!plan_pascal_clocks(other,{edit}).ok,"Indistinguishable strap rows are ambiguous");
    other=image;other[0x616]=5;
    check(!plan_pascal_clocks(other,{edit}).ok,"Malformed row indexes block timing changes without affecting normal clocks");
    check(!plan_pascal_clocks(image,{{Domain::tfaw,5,28,29,sample}}).ok &&
          !plan_pascal_clocks(image,{{Domain::tfaw,0,28,29}}).ok &&
          !plan_pascal_clocks(image,{{Domain::tfaw,0,28,256,sample}}).ok &&
          !plan_pascal_clocks(image,{{Domain::tfaw,0,28,-1,sample}}).ok &&
          !plan_pascal_clocks(image,{edit},7).ok,"Only qualified Pascal P0 and representable field encodings proceed");
}

// The GTX 1080 BIOS has the same clock programs with rows that are eight bytes shorter.
void short_program_rows() {
    const auto image = test::pascal_clock_fixture();
    auto small = image;
    small[0x202] = 5;
    std::fill(small.begin() + 0x208, small.begin() + 0x208 + 3 * 21, uint8_t(0));
    for (size_t row = 0; row < 3; ++row) {
        const auto from = image.begin() + 0x208 + row * 21;
        std::copy(from, from + 5, small.begin() + 0x208 + row * 13);
        std::copy(from + 13, from + 21, small.begin() + 0x208 + row * 13 + 5);
    }
    const auto a = inspect_pascal_clocks(image), b = inspect_pascal_clocks(small);
    check(a.ok && b.ok && a.fields.size() == b.fields.size() && std::equal(a.fields.begin(), a.fields.end(), b.fields.begin(), [](const auto& x, const auto& y) {
        return same_pascal_clock(x, y) && x.current == y.current && x.minimum == y.minimum && x.maximum == y.maximum; }), "Short clock program rows give the same clocks");
    const auto* ratio = find(b, Domain::xbar, -1);
    check(ratio != nullptr, "Short rows have the XBAR ratio");
    if (ratio) {
        const auto plan = plan_pascal_clocks(small, {{Domain::xbar, -1, ratio->current, ratio->current + 1}});
        unsigned changed = 0;
        for (size_t i = 0; plan.ok && i < small.size(); ++i) changed += i >= 0x200 && plan.image[i] != small[i];
        check(plan.ok && changed == 1 && inspect_pascal_clocks(plan.image).ok, "Only the ratio byte changes");
    }
    small[0x202] = 9;
    check(!inspect_pascal_clocks(small).ok, "An unknown row size is refused");
}

void all_timing_fields() {
    const auto image=test::pascal_timing_fixture();
    const auto sample=test::pascal_full_timing_sample();
    PascalClockTable table;
    inspect_pascal_timings(table,image,4,sample);
    check(table.timing_fields.size()==23 && table.timing_message.empty(),"All six matching words expose 22 timing controls and tCL");
    const std::vector<std::pair<Domain,uint32_t>> masks{
        {Domain::trc,0xff}, {Domain::trfc,0x1ff00}, {Domain::tras,0xfe0000}, {Domain::trp,0x7f000000},
        {Domain::tcl,0x7f}, {Domain::twl,0x3f80}, {Domain::trcd_rd,0xfc000}, {Domain::trcd_wr,0x3f00000},
        {Domain::rpre,0xf}, {Domain::wpre,0xf0}, {Domain::cdlr,0x7f00}, {Domain::twr,0x7f0000},
        {Domain::w2r_bus,0xf000000}, {Domain::r2w_bus,0xf0000000}, {Domain::pdex,0x1f},
        {Domain::pden2pdex,0x1e0}, {Domain::tfaw,0x1fe00}, {Domain::aond,0xfe0000},
        {Domain::tccdl,0xf000000}, {Domain::tccds,0xf0000000}, {Domain::trefi,0x7ff8},
        {Domain::trrd,0x1f8000}, {Domain::wrcrc,0x7f0}
    };
    auto expected=image;
    auto changed=sample;
    std::vector<PascalClockEdit> edits,restore;
    for(const auto& [domain,mask]:masks) {
        const auto& field=*pascal_timing_field(domain);
        const int current=pascal_timing_value(sample,domain);
        const int maximum=int(mask>>field.shift);
        if(domain==Domain::tcl) {
            check(!field.writable&&!plan_pascal_clocks(image,{{domain,0,current,current+1,sample}}).ok,
                  "A directly requested tCL change is always refused");
            continue;
        }
        check(field.writable && pascal_timing_label(domain)[0],"Qualified controller timing has an editable label");
        edits.push_back({domain,0,current,maximum,sample});
        changed=with_pascal_timing(changed,domain,maximum);
        for(unsigned j=0;j<4;++j)expected[0x748+field.word*4+j]|=static_cast<uint8_t>(mask>>(j*8));
        check(!plan_pascal_clocks(image,{{domain,0,current,maximum+1,sample}}).ok,"Field maximum protects adjacent bits");
    }
    const auto plan=plan_pascal_clocks(image,edits);
    check(plan.ok && plan.image==expected && pascal_timing_value(changed,Domain::tcl)==pascal_timing_value(sample,Domain::tcl),
          "Batch updates full-width adjacent fields, leaving tCL, reserved, training, and other rows unchanged");
    for(const auto& edit:edits)restore.push_back({edit.domain,0,edit.value,edit.expected,changed});
    check(plan.ok&&plan_pascal_clocks(plan.image,restore).image==image,"All firmware timing fields restore byte for byte");
    edits.push_back(edits.front());
    check(!plan_pascal_clocks(image,edits).ok,"Reject duplicate fields even within one controller word");

    auto partial=sample;
    partial.present&=~uint8_t(1u<<2);
    partial.config3&=0xffffff;
    partial.config5^=0x10;
    inspect_pascal_timings(table,image,4,partial);
    check(table.timing_fields.size()==14 && !table.timing_message.empty(),"Preserve other fields when CONFIG2 is missing, CCD is masked and WRCRC differs");
    for(const auto d:{Domain::twr,Domain::tccdl,Domain::tccds,Domain::wrcrc})
        check(!plan_pascal_clocks(image,{{d,0,0,1,partial}}).ok,"Unqualified field cannot enter a direct timing request");
    const PascalTimingSample legacy{3504,sample.config1,sample.config3};
    check(matches_pascal_timing(sample,legacy) && !matches_pascal_timing(legacy,sample),"Two-word legacy evidence can be verified by a six-word sample");

    const auto zero=with_pascal_timing(sample,Domain::tfaw,0);
    const auto zero_row=plan_pascal_clocks(image,{{Domain::tfaw,0,28,0,sample}});
    check(zero_row.ok,"A zero tFAW encoding is representable in a populated P0 row");
    inspect_pascal_timings(table,zero_row.image,4,zero);
    check(table.timing_fields.size()==23,"Zero tFAW leaves independently matched timings available");
    const auto raised=plan_pascal_clocks(zero_row.image,{{Domain::tfaw,0,0,1,zero},{Domain::trfc,0,pascal_timing_value(zero,Domain::trfc),511,zero}});
    const auto applied=with_pascal_timing(with_pascal_timing(zero,Domain::tfaw,1),Domain::trfc,511);
    check(raised.ok&&plan_pascal_clocks(raised.image,{{Domain::tfaw,0,1,0,applied},
          {Domain::trfc,0,511,pascal_timing_value(zero,Domain::trfc),applied}}).image==zero_row.image,
          "Mixed edits restore a captured zero timing byte for byte");
    auto empty=zero;empty.config1=0;empty.config3=0;
    inspect_pascal_timings(table,zero_row.image,4,empty);
    check(!table.timing_sample&&table.timing_fields.empty(),"An empty mandatory fingerprint still cannot identify a P0 row");
}

void run_legacy_targets() {
    for (uint32_t architecture : {2u, 3u}) {
        const auto rom = test::legacy_clock_fixture(architecture);
        const auto table = inspect_pascal_clocks(rom, architecture);
        const auto* xbar = find(table, Domain::xbar, 0);
        const auto* sys = find(table, Domain::sys, 0);
        const auto* low_xbar = find(table, Domain::xbar, 8);
        check(table.ok && table.state_targets && table.fields.size() == 18 && !find(table, Domain::xbar, -1) &&
              xbar && xbar->current == 1165 && xbar->minimum == 810 && xbar->maximum == 2330 &&
              sys && sys->current == (architecture == 2 ? 1134 : 1120) && low_xbar && low_xbar->current == 810,
              "Legacy plan decodes independent P0 and P8 targets and skips disabled rows");
        check(!inspect_pascal_clocks(rom, 4).ok && !inspect_pascal_clocks(rom, 6).ok &&
              !inspect_pascal_clocks(test::pascal_clock_fixture(), architecture).ok,
              "A legacy record cannot qualify the Pascal or newer architecture and vice versa");

        constexpr int draft = 1001;
        const auto changed = plan_pascal_clocks(rom, {{Domain::xbar, 0, 1165, draft}}, architecture);
        auto expected = rom;
        const size_t xbar_at = architecture == 2 ? 0x3f2 : 0x411;
        expected[xbar_at] = static_cast<uint8_t>(draft & 0xff);
        expected[xbar_at + 1] = static_cast<uint8_t>((expected[xbar_at + 1] & 0xc0) | (draft >> 8));
        check(changed.ok && changed.image == expected,
              "Legacy edit changes just the target bits and preserves neighboring flags, values and states");
        check(!plan_pascal_clocks(rom, {{Domain::xbar, 0, 1165, 2331}}, architecture).ok &&
              !plan_pascal_clocks(rom, {{Domain::xbar, 0, 1165, 809}}, architecture).ok,
              "Legacy writes stay between the lowest target and 200 percent of the highest");
        const auto* pwr = find(table, Domain::pwr, 0);
        const auto* display = find(table, Domain::display, 0);
        const auto* memory = find(table, Domain::memory, 0);
        check(pwr && pwr->current == 324 && pwr->minimum == 324 && pwr->maximum == 648 &&
              display && display->maximum == 2 * display->current &&
              find(table, Domain::l2, 0) && find(table, Domain::hub, 0)->current == 1080 && find(table, Domain::video, 0) &&
              memory && memory->maximum == memory->current,
              "All nine BIOS clocks are listed; memory stays in its programmed range without a frequency map");
        if (!changed.ok) continue;
        const auto recaptured = inspect_pascal_clocks(changed.image, architecture);
        const auto* recaptured_xbar = find(recaptured, Domain::xbar, 0);
        const auto installed = inspect_pascal_clocks(changed.image, architecture, &table);
        const auto* installed_xbar = find(installed, Domain::xbar, 0);
        const auto undo = plan_pascal_clocks(changed.image, {{Domain::xbar, 0, draft, 1165}}, architecture, &table);
        check(recaptured_xbar && recaptured_xbar->maximum == 2 * draft &&
              installed.ok && installed_xbar && installed_xbar->current == draft && installed_xbar->maximum == 2330 &&
              undo.ok && undo.image == rom,
              "Original ranges keep the highest target editable and allow exact restoration");
    }
}
void run_legacy_boost() {
    using Kind = PascalClockKind;
    for (uint32_t architecture : {2u, 3u}) {
        const auto rom = test::legacy_boost_fixture(architecture);
        const auto table = inspect_pascal_clocks(rom, architecture);
        const auto* high = find(table, Domain::gpc, 0, Kind::maximum);
        const auto* ratio = find(table, Domain::l2, 0, Kind::ratio);
        const auto* display = find(table, Domain::display, -1, Kind::maximum);
        const auto* memory = find(table, Domain::memory, 0);
        // 18 targets, 8 limits and 3 ratios for each state, 2 display limits.
        check(table.ok && table.fields.size() == 18 + 2 * 11 + 2 && high && high->current == 2785 && high->minimum == 270 &&
              high->maximum == 5570 && ratio && ratio->current == 89 && ratio->minimum == 1 && ratio->maximum == 200 &&
              display && display->current == 1080 && display->maximum == 2160 &&
              memory && memory->maximum == (architecture == 2 ? 4000 : 900) && !find(table, Domain::gpc, 2, Kind::maximum),
              "Boost limits and ratios decode, disabled entries stay out, and memory reaches the end of its band");
        if (!table.ok) continue;
        const std::vector<PascalClockEdit> edits{{Domain::gpc, 0, 2785, 3001, {}, Kind::maximum},
                                                 {Domain::xbar, 0, 90, 105, {}, Kind::ratio},
                                                 {Domain::display, -1, 405, 540, {}, Kind::minimum}};
        const auto plan = plan_pascal_clocks(rom, edits, architecture);
        auto expected = rom;
        const auto entry = [](unsigned index) { return test::legacy_boost_at + 6 + index * test::legacy_boost_stride; };
        expected[entry(2) + 4] = 3001 & 0xff; expected[entry(2) + 5] = 3001 >> 8;
        expected[entry(2) + 6 + 6 + 1] = 105;
        expected[entry(3) + 2] = 540 & 0xff; expected[entry(3) + 3] = 540 >> 8;
        check(plan.ok && plan.image == expected, "A boost edit changes only the selected words");
        std::vector<PascalClockEdit> undo;
        for (const auto& edit : edits) undo.push_back({edit.domain, edit.pstate, edit.value, edit.expected, {}, edit.kind});
        check(plan.ok && plan_pascal_clocks(plan.image, undo, architecture, &table).image == rom, "Boost edits restore exactly");
        check(!plan_pascal_clocks(rom, {{Domain::gpc, 0, 270, 2786, {}, Kind::minimum}}, architecture).ok &&
              plan_pascal_clocks(rom, {{Domain::gpc, 0, 270, 2786, {}, Kind::minimum},
                                       {Domain::gpc, 0, 2785, 2786, {}, Kind::maximum}}, architecture).ok,
              "A boost minimum cannot pass its maximum");
        auto damaged = rom;
        damaged[test::legacy_boost_at] = 0x12;
        check(inspect_pascal_clocks(damaged, architecture).fields.size() == 18, "An unknown boost table leaves the targets editable");
        damaged = rom;
        damaged[test::legacy_boost_at + 5] = 32; damaged[0x633] = 0xff;
        check(inspect_pascal_clocks(damaged, architecture).fields.size() == 18, "A boost pointer outside the image is ignored");
    }
}
void run_legacy_limits() {
    using Kind = PascalClockKind;
    const auto count = [](const PascalClockTable& table, FirmwareGroup group) {
        return std::count_if(table.fields.begin(), table.fields.end(), [&](const auto& field) { return firmware_group(field.domain) == group; });
    };
    for (uint32_t architecture : {2u, 3u}) {
        const auto rom = test::legacy_limits_fixture(architecture);
        const auto table = inspect_pascal_clocks(rom, architecture);
        const auto* board = find(table, Domain::power_limit, 2);
        const auto* other = find(table, Domain::power_limit, 0, Kind::maximum);
        const auto* current = find(table, Domain::current_limit, 3, Kind::maximum);
        check(table.ok && count(table, FirmwareGroup::clocks) == 42 && count(table, FirmwareGroup::power) == (architecture == 2 ? 6 : 9) &&
              board && board->board && board->current == 250000 && board->maximum == 1999000 && other && !other->board &&
              other->current == 75000 && !find(table, Domain::power_limit, 1) && (architecture == 2 ? !current : current && current->current == 30000),
              "The power table lists its used rows, the board's row and the rows in mA");
        const auto* rel = find(table, Domain::volt_rel, 0, Kind::maximum);
        const auto* ov = find(table, Domain::volt_ov, 0, Kind::minimum);
        const auto* alt = find(table, Domain::volt_alt, 0, Kind::minimum);
        check(count(table, FirmwareGroup::voltage) == 6 && rel && rel->current == 1200000 && rel->minimum == 825000 && rel->maximum == 1250000 &&
              ov && ov->current == 1212500 && alt && alt->current == 1175000 && !find(table, Domain::volt_min, 0, Kind::minimum),
              "The voltage limits decode inside the regulator's range, and an unused one stays out");
        if (!board || !rel) continue;

        const std::vector<PascalClockEdit> edits{{Domain::power_limit, 2, 250000, 400000}, {Domain::power_limit, 2, 265000, 450000, {}, Kind::maximum},
                                                 {Domain::volt_rel, 0, 1200000, 1212500, {}, Kind::maximum}, {Domain::gpc, 0, 2785, 3001, {}, Kind::maximum}};
        const auto plan = plan_pascal_clocks(rom, edits, architecture);
        const auto word = [](const std::vector<uint8_t>& image, size_t at) {
            return image[at] | uint32_t(image[at + 1]) << 8 | uint32_t(image[at + 2]) << 16 | uint32_t(image[at + 3]) << 24;
        };
        const size_t row = test::legacy_power_row(architecture, 2), voltage = test::legacy_voltage_row(2) + 6;
        check(plan.ok && word(plan.image, row + 2) == 150000 && word(plan.image, row + 6) == 400000 && word(plan.image, row + 10) == 450000 &&
              plan.image[row + 14] == 0xa5 && word(plan.image, voltage) == (1212500u | 0x5a400000u),
              "Limits change with a clock in one edit, and the bits above a voltage stay as they are");
        if (!plan.ok) continue;
        auto reverse = edits;
        for (auto& edit : reverse) std::swap(edit.expected, edit.value);
        check(plan_pascal_clocks(plan.image, reverse, architecture, &table).image == rom, "Undoing the limits restores the exact image");

        check(!plan_pascal_clocks(rom, {{Domain::power_limit, 2, 250000, 270000}}, architecture).ok &&
              !plan_pascal_clocks(rom, {{Domain::power_limit, 2, 150000, 251000, {}, Kind::minimum}}, architecture).ok &&
              !plan_pascal_clocks(rom, {{Domain::volt_alt, 0, 1212500, 1168750, {}, Kind::maximum}}, architecture).ok,
              "Limits out of order are refused");
        check(!plan_pascal_clocks(rom, {{Domain::power_limit, 2, 265000, 2000000, {}, Kind::maximum}}, architecture).ok &&
              !plan_pascal_clocks(rom, {{Domain::volt_rel, 0, 1200000, 1256250, {}, Kind::maximum}}, architecture).ok &&
              !plan_pascal_clocks(rom, {{Domain::power_limit, 2, 265001, 300000, {}, Kind::maximum}}, architecture).ok,
              "Values outside the range and stale values are refused");

        // Each table stands alone.
        auto damaged = rom;
        damaged[test::legacy_power_at] = 0x40;
        auto partial = inspect_pascal_clocks(damaged, architecture);
        check(partial.ok && count(partial, FirmwareGroup::power) == 0 && count(partial, FirmwareGroup::voltage) == 6 &&
              count(partial, FirmwareGroup::clocks) == 42, "An unknown power table leaves clocks and voltages editable");
        damaged = rom;
        damaged[test::legacy_voltage_at] = 0x30;
        partial = inspect_pascal_clocks(damaged, architecture);
        check(partial.ok && count(partial, FirmwareGroup::voltage) == 0 && count(partial, FirmwareGroup::power) > 0,
              "An unknown voltage map leaves the rest editable");
        damaged = rom;
        damaged[0x300] = 0x7f;
        partial = inspect_pascal_clocks(damaged, architecture);
        check(partial.ok && count(partial, FirmwareGroup::power) > 0 && count(partial, FirmwareGroup::voltage) == 6 &&
              plan_pascal_clocks(damaged, {{Domain::power_limit, 2, 250000, 260000}}, architecture).ok,
              "An unknown performance table leaves the limits editable");
        damaged = rom;
        damaged[0xc80] = 0x40;
        partial = inspect_pascal_clocks(damaged, architecture);
        rel = find(partial, Domain::volt_rel, 0, Kind::maximum);
        check(rel && rel->minimum == 1137500 && rel->maximum == 1212500, "Without a regulator range the voltages stay inside the BIOS's own values");

        // The end of the driver's own list of voltages: only for a full header and the kinds that end at its maximum.
        check(table.regulator_top == 0 && partial.regulator_top == 0, "A short or unknown regulator table names no highest voltage");
        for (const auto& [kind, top] : {std::pair{2, 1250000}, {3, 1250000}, {0, 0}, {1, 0}}) {
            auto regulator = rom;
            regulator[0xc81] = 29;
            regulator[0xc84] = static_cast<uint8_t>(kind | 0x30);
            check(inspect_pascal_clocks(regulator, architecture).regulator_top == top, "The highest voltage that the driver can request");
        }
    }
}
void run_legacy_steps() {
    using Kind = PascalClockKind;
    const auto steps = [](const PascalClockTable& table) {
        return std::count_if(table.fields.begin(), table.fields.end(), [](const auto& field) { return field.domain == Domain::volt_step; });
    };
    for (uint32_t architecture : {2u, 3u}) {
        const auto rom = test::legacy_step_fixture(architecture);
        const auto table = inspect_pascal_clocks(rom, architecture);
        const auto* shared = find(table, Domain::volt_step, 0, Kind::minimum);
        const auto* low = find(table, Domain::volt_step, 2, Kind::minimum);
        const auto* high = find(table, Domain::volt_step, 2, Kind::maximum);
        const auto* rel = find(table, Domain::volt_rel, 0, Kind::maximum);
        check(table.ok && steps(table) == 6 && low && low->current == 950000 && high && high->current == 1112500 && high->clock == 1908 &&
              high->clock_top == 1908 && find(table, Domain::volt_step, 3, Kind::maximum),
              "Each core clock step lists the voltage range of its row");
        check(shared && shared->current == 850000 && shared->clock == 648 && shared->clock_top == 810 && !find(table, Domain::volt_step, 1, Kind::minimum),
              "Steps that share a row are one entry with both clocks");
        check(!find(table, Domain::volt_step, 4, Kind::minimum) && !find(table, Domain::volt_step, 5, Kind::minimum),
              "A row that is also REL and a step of another clock stay out");
        check(high && high->minimum == 825000 && high->maximum == 1306250 && rel && rel->maximum == 1250000,
              "A step above the regulator's range widens only the step sliders");
        if (!low || !high) continue;

        const std::vector<PascalClockEdit> edits{{Domain::volt_step, 2, 950000, 1125000, {}, Kind::minimum},
                                                 {Domain::volt_step, 2, 1112500, 1150000, {}, Kind::maximum}};
        const auto plan = plan_pascal_clocks(rom, edits, architecture);
        auto expected = rom;
        const auto put = [&](size_t at, uint32_t value) {
            for (unsigned i = 0; i < 4; ++i) expected[at + i] = static_cast<uint8_t>(value >> (i * 8));
        };
        put(test::legacy_voltage_row(5) + 2, 1125000u | 0xa4c00000u);
        put(test::legacy_voltage_row(5) + 6, 1150000u | 0x5a400000u);
        check(plan.ok && plan.image == expected, "A step edit changes only the voltage bits of its row");
        auto reverse = edits;
        for (auto& edit : reverse) std::swap(edit.expected, edit.value);
        check(plan.ok && plan_pascal_clocks(plan.image, reverse, architecture, &table).image == rom, "Undoing a step edit restores the exact image");
        check(!plan_pascal_clocks(rom, {edits[0]}, architecture).ok &&
              !plan_pascal_clocks(rom, {{Domain::volt_step, 2, 1112500, 1312500, {}, Kind::maximum}}, architecture).ok &&
              !plan_pascal_clocks(rom, {{Domain::volt_step, 4, 1137500, 1143750, {}, Kind::minimum}}, architecture).ok,
              "A step minimum above its maximum, a value out of range and an unlisted step are refused");

        const auto limits_only = [&](const std::vector<uint8_t>& image, const char* what) {
            const auto partial = inspect_pascal_clocks(image, architecture);
            check(partial.ok && steps(partial) == 0 && find(partial, Domain::volt_rel, 0, Kind::maximum) &&
                  partial.fields.size() + 6 == table.fields.size(), what);
        };
        auto damaged = rom;
        damaged[test::legacy_step_at] = 0x20;
        limits_only(damaged, "An unknown step table leaves the limits editable");
        damaged = rom;
        damaged[0x637] = 0xff;
        limits_only(damaged, "A step pointer outside the image leaves the limits editable");
        damaged = rom;
        damaged[0x634] = 0; damaged[0x635] = 0x0b;
        limits_only(damaged, "A step table on top of the voltage map is ignored");
        damaged = rom;
        damaged[test::legacy_step_row(2) + 4] = 0x40;
        const auto missing = inspect_pascal_clocks(damaged, architecture);
        check(steps(missing) == 4 && !find(missing, Domain::volt_step, 2, Kind::maximum), "A step whose voltage row is missing is left out alone");
    }
}
void run_legacy_states() {
    using Kind = PascalClockKind;
    for (uint32_t architecture : {2u, 3u}) {
        const auto fixture = [&](unsigned p0, unsigned p8) {
            auto rom = test::legacy_step_fixture(architecture);
            const size_t stride = rom[0x302] + rom[0x303] * rom[0x304];
            for (unsigned i = 0; i < rom[0x305]; ++i) {
                const size_t row = 0x300 + rom[0x301] + i * stride;
                rom[row + 2] = static_cast<uint8_t>(rom[row] == 15 ? p0 : p8);
            }
            rom[test::legacy_voltage_at + 3] = 11;
            const auto voltage = [&](size_t row, unsigned link, uint32_t low, uint32_t high) {
                rom[test::legacy_voltage_row(row) + 1] = static_cast<uint8_t>(link);
                for (unsigned i = 0; i < 4; ++i) {
                    rom[test::legacy_voltage_row(row) + 2 + i] = static_cast<uint8_t>((low | 0xa4c00000u) >> (i * 8));
                    rom[test::legacy_voltage_row(row) + 6 + i] = static_cast<uint8_t>((high | 0x5a400000u) >> (i * 8));
                }
            };
            voltage(8, 10, 856250, 856250);
            voltage(9, 255, 887500, 1300000);
            voltage(10, 255, 0, 62500);
            return rom;
        };
        const auto rom = fixture(8, 9);
        const auto table = inspect_pascal_clocks(rom, architecture);
        const auto* low = find(table, Domain::volt_state, 0, Kind::minimum);
        const auto* high = find(table, Domain::volt_state, 0, Kind::maximum);
        const auto* idle = find(table, Domain::volt_state, 8, Kind::maximum);
        check(low && low->current == 856250 && low->minimum == 825000 && low->maximum == 1187500 && low->added_low == 0 &&
              low->added_high == 62500 && low->states == 1, "A state voltage stops where its linked rows reach the regulator's top");
        check(idle && idle->current == 1300000 && idle->maximum == 1300000 && idle->added_high == 0,
              "A state voltage above the regulator's range stays readable and does not move the others");
        if (!low || !high) continue;
        const std::vector<PascalClockEdit> edits{{Domain::volt_state, 0, 856250, 1125000, {}, Kind::minimum},
                                                 {Domain::volt_state, 0, 856250, 1125000, {}, Kind::maximum}};
        const auto plan = plan_pascal_clocks(rom, edits, architecture);
        auto expected = rom;
        for (const auto& [offset, value] : {std::pair{2u, 1125000u | 0xa4c00000u}, {6u, 1125000u | 0x5a400000u}})
            for (unsigned i = 0; i < 4; ++i) expected[test::legacy_voltage_row(8) + offset + i] = static_cast<uint8_t>(value >> (i * 8));
        check(plan.ok && plan.image == expected, "A state edit changes only the voltage bits of its own row");
        auto reverse = edits;
        for (auto& edit : reverse) std::swap(edit.expected, edit.value);
        check(plan.ok && plan_pascal_clocks(plan.image, reverse, architecture, &table).image == rom, "Undoing a state edit restores the exact image");
        check(!plan_pascal_clocks(rom, {{Domain::volt_state, 0, 856250, 1193750, {}, Kind::maximum}}, architecture).ok,
              "A state voltage whose total passes the regulator's top is refused");

        const auto same = inspect_pascal_clocks(fixture(8, 8), architecture);
        const auto* both = find(same, Domain::volt_state, 0, Kind::minimum);
        check(both && (both->states & 1) && (both->states & (1u << 8)) && !find(same, Domain::volt_state, 8, Kind::minimum),
              "States that share a row are one entry");
        const auto listed = inspect_pascal_clocks(fixture(5, 2), architecture);
        check(listed.ok && find(listed, Domain::volt_step, 2, Kind::minimum) && !find(listed, Domain::volt_state, 0, Kind::minimum) &&
              !find(listed, Domain::volt_state, 8, Kind::minimum), "A state on the row of a clock step or a limit is not listed twice");
        auto damaged = rom;
        damaged[test::legacy_voltage_row(10) + 1] = 8;
        const auto loop = inspect_pascal_clocks(damaged, architecture);
        check(loop.ok && !find(loop, Domain::volt_state, 0, Kind::minimum) && find(loop, Domain::volt_state, 8, Kind::minimum),
              "Rows that link in a circle leave out that state alone");
    }
}
// One edit changes one word of the image, its undo restores the image, and the ranges stay the original ones.
bool round_trip(const std::vector<uint8_t>& rom, uint32_t architecture, Domain domain, size_t at) {
    const auto table = inspect_pascal_clocks(rom, architecture);
    const auto* field = find(table, domain, 0);
    if (!field || field->current + 9 > field->maximum) return false;
    const int value = field->current + 9;
    auto expected = rom;
    expected[at] = static_cast<uint8_t>(value);
    expected[at + 1] = static_cast<uint8_t>((expected[at + 1] & 0xc0) | (value >> 8));
    const auto plan = plan_pascal_clocks(rom, {{domain, 0, field->current, value}}, architecture);
    return plan.ok && plan.image == expected &&
        plan_pascal_clocks(plan.image, {{domain, 0, value, field->current}}, architecture, &table).image == rom;
}

void run_fermi_and_tesla() {
    using namespace test;
    // GTX 580: SYS2, HUB2, LEG, GPC2, L2, MEM, VIDEO, DISP, HOST, XCLK, PWR, XBAR2.
    const auto fermi = column_clock_fixture(1, 0x0cff, {1544, 1544, 540, 1664, 1747, 2100, 540, 540, 333, 100, 231, 1747},
                                            {810, 810, 405, 810, 810, 324, 405, 405, 333, 100, 231, 810});
    auto table = inspect_pascal_clocks(fermi, DC_ARCH_FERMI);
    const auto* gpc = find(table, Domain::gpc, 0);
    const auto* memory = find(table, Domain::memory, 0);
    check(table.ok && table.state_targets && table.fields.size() == 20 && gpc && gpc->current == 1664 && gpc->minimum == 810 &&
          gpc->maximum == 3328 && find(table, Domain::leg, 0)->current == 540 && find(table, Domain::xbar, 8)->current == 810 &&
          find(table, Domain::pwr, 0)->current == 231 && memory && memory->current == 2100 && memory->maximum == 3000,
          "Fermi lists its ten clocks in each state, memory up to the end of its band");
    check(!find(table, Domain::host, 0) && !find(inspect_pascal_clocks(column_clock_fixture(1, 0x04ff,
          {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}, {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}), DC_ARCH_FERMI), Domain::xbar, 0),
          "A column that the header marks as unused stays out");
    constexpr size_t fermi_p0 = column_perf_at + column_header + 2 * (column_row + 12 * 4) + column_row;
    check(round_trip(fermi, DC_ARCH_FERMI, Domain::gpc, fermi_p0 + 3 * 4) &&
          round_trip(fermi, DC_ARCH_FERMI, Domain::xbar, fermi_p0 + 11 * 4), "A Fermi edit keeps the flags and restores exactly");
    check(pascal_clock_doubled(Domain::gpc) && !pascal_clock_doubled(Domain::leg) && !pascal_clock_doubled(Domain::shader) &&
          !pascal_clock_doubled(Domain::core), "Only the clocks that count twice are halved on screen");
    auto damaged = fermi;
    damaged[column_perf_at + 7] = 9;
    check(!inspect_pascal_clocks(damaged, DC_ARCH_FERMI).ok, "An unknown column list is refused");

    const auto tesla = tesla_clock_fixture();
    table = inspect_pascal_clocks(tesla, DC_ARCH_TESLA);
    const auto* shader = find(table, Domain::shader, 0);
    memory = find(table, Domain::memory, 0);
    check(table.ok && table.fields.size() == 5 + 6 && find(table, Domain::core, 0)->current == 602 && shader &&
          shader->current == 1296 && shader->minimum == 800 && shader->maximum == 2592 && memory && memory->current == 1107 &&
          memory->maximum == 2214 && find(table, Domain::vps, 0)->current == 450 && find(table, Domain::video, 8)->current == 450 &&
          find(table, Domain::host, 0)->current == 277 && !find(table, Domain::display, 0),
          "Tesla lists the clocks its BIOS sets, and leaves out the ones it leaves at zero");
    constexpr size_t tesla_p0 = tesla_perf_at + tesla_header + 2 * tesla_stride;
    check(round_trip(tesla, DC_ARCH_TESLA, Domain::core, tesla_p0 + 8) && round_trip(tesla, DC_ARCH_TESLA, Domain::memory, tesla_p0 + 12),
          "A Tesla edit changes one word and restores exactly");
    auto early = tesla;
    early[tesla_perf_at] = 0x25;
    for (const size_t row : {tesla_perf_at + tesla_header, tesla_p0}) { early[row + 6] = 0x58; early[row + 7] = 2; }
    table = inspect_pascal_clocks(early, DC_ARCH_TESLA);
    check(table.ok && table.fields.size() == 6 && find(table, Domain::core, 0)->current == 600 && find(table, Domain::memory, 0)->current == 1107,
          "The older table has core, shader and memory");
    early[tesla_perf_at] = 0x24;
    check(!inspect_pascal_clocks(early, DC_ARCH_TESLA).ok && !inspect_pascal_clocks(tesla, DC_ARCH_FERMI).ok &&
          !inspect_pascal_clocks(tesla, DC_ARCH_KEPLER).ok && !inspect_pascal_clocks(fermi, DC_ARCH_KEPLER).ok,
          "Other table versions and generations are refused");

    // The voltage of each state, and the memory timings behind the states.
    const auto bios = tesla_bios_fixture();
    table = inspect_pascal_clocks(bios, DC_ARCH_TESLA);
    const auto* volts = find(table, Domain::volt_state, 8);
    const auto* top = find(table, Domain::volt_state, 0);
    check(table.ok && table.fields.size() == 11 + 2 + 3 * 10 && volts && volts->current == 1100000 && top && top->current == 1150000 &&
          top->choices == std::vector<int>{1050000, 1150000, 1180000} && volts->choices == std::vector<int>{1050000, 1100000, 1150000, 1180000},
          "A Tesla state offers the voltages that the BIOS table counts, and the one it has");
    const auto* cl = find(table, Domain::mem_cl, 1);
    const auto* rcdrd = find(table, Domain::mem_rcdrd, 3);
    check(cl && cl->current == 11 && cl->states == 1 && cl->choices == std::vector<int>{7, 11, 15} && find(table, Domain::mem_cl, 0)->states == 256 &&
          find(table, Domain::mem_rfc, 1)->current == 56 && find(table, Domain::mem_ras, 1)->current == 30 && find(table, Domain::mem_rc, 1)->maximum == 127 &&
          rcdrd && rcdrd->current == 40 && rcdrd->maximum == 40 && find(table, Domain::mem_rcdrd, 1)->maximum == 31 &&
          !find(table, Domain::mem_cl, 2) && !find(table, Domain::mem_cl, 4),
          "Tesla timings come from the rows that a state uses");
    const std::vector<PascalClockEdit> edits{{Domain::volt_state, 0, 1150000, 1180000}, {Domain::mem_cl, 1, 11, 7}, {Domain::mem_rfc, 1, 56, 50}, {Domain::core, 0, 602, 700}};
    auto wanted = bios;
    wanted[tesla_p0 + 7] = 118;
    wanted[tesla_timing_row(1) + 2] = 7;
    wanted[tesla_timing_row(1) + 5] = 50;
    wanted[tesla_p0 + 8] = 0xbc;
    wanted[tesla_p0 + 9] = 2;
    auto plan = plan_pascal_clocks(bios, edits, DC_ARCH_TESLA);
    check(plan.ok && plan.image == wanted, "Voltage, timing and clock edits change their own bytes together");
    // Row 1 no longer has 11 for CL, but a second change can still go back to it.
    plan = plan_pascal_clocks(plan.image, {{Domain::volt_state, 0, 1180000, 1150000}, {Domain::mem_cl, 1, 7, 11}, {Domain::mem_rfc, 1, 50, 56}, {Domain::core, 0, 700, 602}},
                              DC_ARCH_TESLA, &table);
    check(plan.ok && plan.image == bios, "The original values stay available after an edit");
    check(!plan_pascal_clocks(bios, {{Domain::volt_state, 0, 1150000, 1100000}}, DC_ARCH_TESLA).ok &&
          !plan_pascal_clocks(bios, {{Domain::mem_cl, 1, 11, 12}}, DC_ARCH_TESLA).ok && !plan_pascal_clocks(bios, {{Domain::mem_rfc, 1, 56, 128}}, DC_ARCH_TESLA).ok &&
          !plan_pascal_clocks(bios, {{Domain::mem_rfc, 1, 56, 0}}, DC_ARCH_TESLA).ok, "Values that the table or the registers do not have are refused");
    const auto count = [&](size_t at, uint8_t value, Domain domain) {
        auto changed = bios;
        changed[at] = value;
        const auto result = inspect_pascal_clocks(changed, DC_ARCH_TESLA);
        check(result.ok && find(result, Domain::core, 0), "An unknown table leaves the clocks editable");
        return std::count_if(result.fields.begin(), result.fields.end(), [&](const auto& field) { return field.domain == domain; });
    };
    check(!count(tesla_volts_at, 0x40, Domain::volt_state) && count(tesla_volts_at, 0x40, Domain::mem_cl) == 3 &&
          !count(tesla_timings_at, 0x20, Domain::mem_cl) && count(tesla_timings_at, 0x20, Domain::volt_state) == 2 &&
          !count(tesla_timings_at + 3, 17, Domain::mem_cl) && !count(147, 2, Domain::volt_state) && !count(147, 2, Domain::mem_cl) &&
          !count(0x611, 0x7f, Domain::volt_state), "A table with another version or place is left out alone");
    auto other = bios;  // version 0x30: the voltage has ten bits
    const uint8_t words[]{0x30, 6, 2, 2, 0, 3, 105, 1 << 2, 118, 0};
    std::copy(std::begin(words), std::end(words), other.begin() + tesla_volts_at);
    table = inspect_pascal_clocks(other, DC_ARCH_TESLA);
    check(find(table, Domain::volt_state, 0)->choices == std::vector<int>{1050000, 1150000, 1180000}, "The later voltage table decodes");
    other[tesla_volts_at + 4] = 0x40;
    check(!find(inspect_pascal_clocks(other, DC_ARCH_TESLA), Domain::volt_state, 0), "A table in steps of 1 mV is left out");
    other = bios;  // the older performance table keeps the voltage in another byte
    other[tesla_perf_at] = 0x25;
    for (const size_t row : {tesla_perf_at + tesla_header, tesla_p0}) { other[row + 5] = 105; other[row + 6] = 0x58; other[row + 7] = 2; }
    table = inspect_pascal_clocks(other, DC_ARCH_TESLA);
    check(find(table, Domain::volt_state, 0)->current == 1050000 && find(table, Domain::mem_cl, 1), "The older performance table has voltages and timings too");

    // GeForce 200 and 300 chips of the last Tesla kind use the column table with two lists of their own.
    const std::vector<unsigned> p0{589, 1402, 790, 540, 540, 277, 405, 405, 810}, p8{405, 810, 324, 405, 405, 277, 405, 405, 810};
    table = inspect_pascal_clocks(column_clock_fixture(0, 0x1ff, p0, p8), DC_ARCH_TESLA);
    check(table.ok && table.fields.size() == 12 && find(table, Domain::shader, 0)->current == 1402 &&
          find(table, Domain::memory, 0)->maximum == 3000 && find(table, Domain::video, 0)->current == 540, "GT21x columns decode");
    table = inspect_pascal_clocks(column_clock_fixture(2, 0x7f, p0, p8), DC_ARCH_TESLA);
    check(table.ok && find(table, Domain::gpu_cache, 0)->current == 790 && !find(table, Domain::memory, 0), "MCP89 columns decode");

    // The header of a GTX 980 leaves out the video column.
    auto maxwell = legacy_clock_fixture(3);
    maxwell[column_perf_at + 7] = 3; maxwell[column_perf_at + 8] = 0xbf; maxwell[column_perf_at + 9] = 1;
    table = inspect_pascal_clocks(maxwell, 3);
    check(table.ok && table.fields.size() == 16 && !find(table, Domain::video, 0) && find(table, Domain::display, 0),
          "A Maxwell clock that the table marks as unused has no slider");
}
void run_clock_previews() {
    const auto table = inspect_pascal_clocks(test::pascal_clock_fixture());
    constexpr double p0_peak = 1835;
    const auto missing = pascal_clock_preview(table, {}, Domain::xbar, 0);
    check(!missing.nominal_mhz && near(missing.ceiling_mhz, 1800),
          "The independent firmware ceiling is available without the P0 curve peak");
    const auto current = pascal_clock_preview(table, {}, Domain::xbar, 0, p0_peak);
    check(near(current.nominal_mhz, 1743.25) && near(current.ceiling_mhz, 1800),
          "The current XBAR ratio uses the supplied P0 curve peak");

    const std::vector<PascalClockEdit> drafts{{Domain::xbar, -1, 95, 200},
        {Domain::xbar, 0, 3600, 3001}, {Domain::gpc, 0, 3800, 3201}};
    const auto xbar = pascal_clock_preview(table, drafts, Domain::xbar, 0, p0_peak);
    check(near(xbar.nominal_mhz, 3670) && near(xbar.ceiling_mhz, 1500.5),
          "The 200 percent ratio estimate and staged half-MHz XBAR ceiling remain independent");
    const auto gpc = pascal_clock_preview(table, drafts, Domain::gpc, 0, p0_peak);
    check(near(gpc.nominal_mhz, p0_peak) && near(gpc.ceiling_mhz, 1600.5),
          "The GPC estimate reports the P0 curve peak beside the staged ceiling");
    const auto moved = pascal_clock_preview(table, drafts, Domain::xbar, 0, 1800);
    check(near(moved.nominal_mhz, 3600), "A different P0 peak updates the ratio estimate");
    const auto p8 = pascal_clock_preview(table, drafts, Domain::xbar, 8);
    check(!p8.nominal_mhz && near(p8.ceiling_mhz, 600),
          "P8 retains its own ceiling without a supplied P0 peak");
    const auto peer = pascal_clock_preview(table, drafts, Domain::sys, 0, p0_peak);
    check(near(peer.nominal_mhz, 1651.5), "Only XBAR uses the staged ratio");
    auto both = drafts;
    both.push_back({Domain::sys, -1, 90, 200});
    const auto sys = pascal_clock_preview(table, both, Domain::sys, 0, p0_peak);
    check(near(sys.nominal_mhz, 3670) && near(sys.ceiling_mhz, 1700),
          "SYS independently estimates 200 percent of the P0 peak");

    const auto unavailable = pascal_clock_preview(table, {}, Domain::xbar, 2);
    check(!unavailable.nominal_mhz && !unavailable.ceiling_mhz, "An unqualified state never fabricates frequencies");
    const auto stale = pascal_clock_preview(table, {{Domain::xbar, -1, 94, 100}}, Domain::xbar, 0, p0_peak);
    check(!stale.nominal_mhz && stale.ceiling_mhz, "Stale ratio drafts leave the independent ceiling available");
    auto ratio_only = table;
    ratio_only.fields.erase(std::remove_if(ratio_only.fields.begin(), ratio_only.fields.end(),
        [](const PascalClockField& field) { return field.pstate >= 0; }), ratio_only.fields.end());
    const auto ratio_peak = pascal_clock_preview(ratio_only, {}, Domain::xbar, 0, 1200);
    check(near(ratio_peak.nominal_mhz, 1140) && !ratio_peak.ceiling_mhz,
          "An adapter with only a qualified ratio can estimate from a known P0 peak");
    for (const double invalid : {0.0, -1.0, std::numeric_limits<double>::infinity()}) {
        const auto estimate = pascal_clock_preview(table, {}, Domain::xbar, 0, invalid);
        check(!estimate.nominal_mhz && near(estimate.ceiling_mhz, 1800),
              "An invalid P0 peak leaves the estimate unavailable");
    }

    PascalClockTable independent;
    independent.ok = true;
    independent.state_targets = true;
    independent.fields = {{Domain::gpc, 0, 1200, 900, 1200}, {Domain::xbar, 0, 1100, 900, 1100},
                          {Domain::sys, 0, 1000, 900, 1000}, {Domain::xbar, 8, 900, 810, 900}};
    const std::vector<PascalClockEdit> independent_drafts{{Domain::gpc, 0, 1200, 1050},
                                                       {Domain::xbar, 0, 1100, 1001}};
    const auto older = pascal_clock_preview(independent, independent_drafts, Domain::xbar, 0, p0_peak);
    check(near(older.nominal_mhz, 500.5) && !older.ceiling_mhz,
          "An independent firmware target previews its own staged single-rate MHz without a ratio or ceiling");
    check(near(pascal_clock_preview(independent, independent_drafts, Domain::sys, 0, p0_peak).nominal_mhz, 500) &&
          near(pascal_clock_preview(independent, independent_drafts, Domain::xbar, 8).nominal_mhz, 450),
          "A legacy draft leaves peer domains and other states at their programmed targets");
}
// XBAR and SYS have a second maximum in their clock programs, above every state's own.
void run_program_maxima() {
    using Kind = PascalClockKind;
    const auto rom = test::pascal_clock_fixture();
    const auto table = inspect_pascal_clocks(rom);
    const auto* xbar = find(table, Domain::xbar, -1, Kind::maximum);
    check(xbar && xbar->current == 3700 && xbar->minimum == 3700 && xbar->maximum == 7400 &&
          find(table, Domain::sys, -1, Kind::maximum) && !find(table, Domain::gpc, -1, Kind::maximum),
          "XBAR and SYS list the maximum of their program, up to 200 percent");

    // At a 1950 MHz peak and 100 percent, first the P0 maximum of 1800 MHz holds XBAR, then the program's 1850 MHz.
    std::vector<PascalClockEdit> edits{{Domain::xbar, -1, 95, 100}};
    auto hold = pascal_clock_hold(table, edits, Domain::xbar, 1950);
    check(hold && !hold->all_states && near(hold->mhz, 1800), "The P0 maximum is named first");
    edits.push_back({Domain::xbar, 0, 3600, 4000});
    hold = pascal_clock_hold(table, edits, Domain::xbar, 1950);
    check(hold && hold->all_states && near(hold->mhz, 1850), "Then the program's maximum is named");
    edits.push_back({Domain::xbar, -1, 3700, 4000, {}, Kind::maximum});
    check(!pascal_clock_hold(table, edits, Domain::xbar, 1950) && !pascal_clock_hold(table, edits, Domain::xbar, {}),
          "Nothing holds XBAR once both are above the ratio, and nothing is claimed without a peak");

    constexpr size_t program = 0x200 + 8 + 2 * 21 + 1;
    auto flagged = rom;
    flagged[program + 1] |= 0x40;  // a bit above the frequency stays
    const auto original = inspect_pascal_clocks(flagged);
    check(!find(original, Domain::xbar, -1, Kind::maximum), "A maximum outside the known 14 bits is not offered");
    const auto plan = plan_pascal_clocks(rom, {{Domain::xbar, -1, 3700, 4000, {}, Kind::maximum}});
    auto expected = rom;
    expected[program] = 4000 & 0xff; expected[program + 1] = 4000 >> 8;
    check(plan.ok && plan.image == expected, "Raising it changes only its own word");
    const auto both = plan_pascal_clocks(rom, edits);
    const auto running = inspect_pascal_clocks(both.image, 4, &table);
    const auto* raised = find(running, Domain::xbar, -1, Kind::maximum);
    check(both.ok && raised && raised->current == 4000 && raised->minimum == 3700 && raised->maximum == 7400 &&
          find(running, Domain::xbar, 0)->current == 4000, "The running table keeps the original range");
    std::vector<PascalClockEdit> undo;
    for (const auto& edit : edits) undo.push_back({edit.domain, edit.pstate, edit.value, edit.expected, {}, edit.kind});
    check(both.ok && plan_pascal_clocks(both.image, undo, 4, &table).image == rom, "All three go back exactly");
    check(!plan_pascal_clocks(rom, {{Domain::xbar, -1, 3700, 3699, {}, Kind::maximum}}).ok &&
          !plan_pascal_clocks(rom, {{Domain::xbar, -1, 3700, 7401, {}, Kind::maximum}}).ok, "Only values inside the range are taken");
}
void run() {
    run_clock_previews();
    run_program_maxima();
    run_legacy_targets();
    run_legacy_boost();
    run_legacy_limits();
    run_legacy_steps();
    run_legacy_states();
    run_fermi_and_tesla();
    constexpr int ratio_max = 200;
    constexpr size_t sys_ratio_byte = 0x200 + 8 + 21 + 14, xbar_ratio_byte = sys_ratio_byte + 3;
    const auto rom = test::pascal_clock_fixture();
    const auto t = inspect_pascal_clocks(rom);
    check(t.ok && t.fields.size() == 13 && t.device_id == 0x1bbc &&
          t.selector_version == 0x86070102 && t.selector_oem == 0x22,
          "Three independent domains across three states, two shared ratios and two program maxima");
    const auto sys = find(t, Domain::sys, 0);
    check(sys && sys->minimum == 1250 && sys->current == 3400 && sys->maximum == 7000,
          "State nominal and 200 percent program ceiling use the selected card");
    const auto p8 = find(t, Domain::xbar, 8);
    check(p8 && p8->current == 1200 && p8->minimum == 1050, "P8 is decoded by its level, independently of P0");
    for (const auto& field : t.fields) {
        if (field.pstate < 0) continue;
        const auto raised = plan_pascal_clocks(rom, {{field.domain, field.pstate, field.current, field.maximum}});
        check(raised.ok, "Every state and domain accepts its 200 percent endpoint");
        if (!raised.ok) continue;
        const auto installed = inspect_pascal_clocks(raised.image, 4, &t);
        const auto* after = find(installed, field.domain, field.pstate);
        check(after && after->current == field.maximum && after->maximum == field.maximum,
              "Reinspection retains the original upper range and installed value");
        const auto revised = plan_pascal_clocks(raised.image,
            {{field.domain, field.pstate, field.maximum, field.current}}, 4, &t);
        check(revised.ok && revised.image == rom, "A raised field can be restored exactly");
    }
    auto large_cap = rom;
    large_cap[0x200 + 8 + 21 + 1] = 0xff;
    large_cap[0x200 + 8 + 21 + 2] = 0x3f;
    const auto bounded = inspect_pascal_clocks(large_cap);
    const auto* bounded_gpc = find(bounded, Domain::gpc, 0);
    check(bounded_gpc && bounded_gpc->maximum == 0x3fff &&
          plan_pascal_clocks(large_cap, {{Domain::gpc, 0, bounded_gpc->current, 0x3fff}}).ok,
          "Ceiling stops at the representable 14-bit maximum");
    auto foreign = rom;
    const size_t sys_packed = 0x300 + 10 + 2 * 57 + 3 + 3 * 6 + 2;
    const uint32_t foreign_word = 0xb0000000u | (7500u << 14) | 1000u;
    for (unsigned i = 0; i < 4; ++i) foreign[sys_packed + i] = uint8_t(foreign_word >> (8 * i));
    check(!find(inspect_pascal_clocks(foreign), Domain::sys, 0) &&
          !plan_pascal_clocks(foreign, {{Domain::sys, 0, 7500, 7250}}).ok,
          "Unowned out-of-program capture cannot authorize an edit");
    const auto foreign_with_original = inspect_pascal_clocks(foreign, 4, &t);
    const auto* foreign_sys = find(foreign_with_original, Domain::sys, 0);
    check(foreign_sys && foreign_sys->current == 7500 && foreign_sys->maximum == 7000 &&
          !plan_pascal_clocks(foreign, {{Domain::sys, 0, 7500, 7250}}, 4, &t).ok &&
          !plan_pascal_clocks(foreign, {{Domain::sys, 0, 7500, 6900}}, 4, &t).ok,
          "A readback beyond the original range cannot extend or authorize it");
    auto partial_stock = rom;
    const uint32_t partial_word = 0xb0000000u | (3600u << 14) | 1000u;
    for (unsigned i = 0; i < 4; ++i) partial_stock[sys_packed + i] = uint8_t(partial_word >> (8 * i));
    const auto partial_original = inspect_pascal_clocks(partial_stock);
    const auto partial_edit = plan_pascal_clocks(partial_stock, {{Domain::gpc, 0, 3800, 7800}});
    check(partial_original.ok && !find(partial_original, Domain::sys, 0) && partial_edit.ok,
          "An unqualified sibling does not prevent an independent edit");
    if (partial_edit.ok) {
        const auto partial_installed = inspect_pascal_clocks(partial_edit.image, 4, &partial_original);
        const auto* gpc = find(partial_installed, Domain::gpc, 0);
        check(partial_installed.ok && !find(partial_installed, Domain::sys, 0) && gpc &&
              gpc->current == 7800 && gpc->maximum == 7800 &&
              partial_installed.fields.size() == partial_original.fields.size(),
              "Active reinspection retains qualified fields and omits the original unqualified sibling");
    }
    const auto result = plan_pascal_clocks(rom, {{Domain::sys, 0, 3400, 2701}});
    check(result.ok && result.image.size() == rom.size(), "Plan a P0 SYS edit");
    if (result.ok) {
        auto expected = rom;
        const size_t packed = 0x300 + 10 + 2 * 57 + 3 + 3 * 6 + 2;
        expected[packed + 1] = uint8_t((expected[packed + 1] & 0x3f) | ((2701u & 3) << 6));
        expected[packed + 2] = uint8_t((2701u >> 2) & 255);
        expected[packed + 3] = uint8_t((expected[packed + 3] & 0xf0) | (2701u >> 10));
        check(result.image == expected, "Only the three intersecting bytes can differ and all adjacent bits survive");
        const auto undo = plan_pascal_clocks(result.image, {{Domain::sys, 0, 2701, 3400}});
        check(undo.ok && undo.image == rom, "Exact image restoration");
    }
    const auto combined = plan_pascal_clocks(rom, {{Domain::gpc, 5, 1800, 1349},
        {Domain::xbar, 8, 1200, 1167}, {Domain::sys, -1, 90, 89}});
    const auto changed = inspect_pascal_clocks(combined.image);
    bool values_match = combined.ok && changed.fields.size() == t.fields.size();
    for (const auto& f : t.fields) {
        const auto after = find(changed, f.domain, f.pstate, f.kind);
        const int expected = f.kind != PascalClockKind::state ? f.current : f.pstate == 5 && f.domain == Domain::gpc ? 1349 :
                             f.pstate == 8 && f.domain == Domain::xbar ? 1167 :
                             f.pstate == -1 && f.domain == Domain::sys ? 89 : f.current;
        values_match &= after && after->current == expected;
    }
    check(values_match, "Distinct state maxima and shared ratio apply independently");

    auto stock = rom;
    stock[xbar_ratio_byte] = stock[sys_ratio_byte] = 100;
    const auto stock_table = inspect_pascal_clocks(stock);
    const auto xbar_ratio = find(stock_table, Domain::xbar, -1);
    const auto sys_ratio = find(stock_table, Domain::sys, -1);
    check(stock_table.ok && xbar_ratio && xbar_ratio->current == 100 &&
          xbar_ratio->minimum == 1 && xbar_ratio->maximum == ratio_max &&
          sys_ratio && sys_ratio->current == 100 &&
          sys_ratio->minimum == 1 && sys_ratio->maximum == ratio_max,
          "Both stock ratios remain readable with the qualified range");
    auto expected = stock;
    expected[xbar_ratio_byte] = expected[sys_ratio_byte] = ratio_max;
    const auto raised = plan_pascal_clocks(stock, {{Domain::xbar, -1, 100, ratio_max},
                                                  {Domain::sys, -1, 100, ratio_max}});
    check(raised.ok && raised.image == expected, "Both ratios can reach 200 percent by changing their own bytes");
    const auto raised_table = inspect_pascal_clocks(raised.image);
    const auto raised_xbar = find(raised_table, Domain::xbar, -1);
    const auto raised_sys = find(raised_table, Domain::sys, -1);
    check(raised_table.ok && raised_table.fields.size() == t.fields.size() &&
          raised_xbar && raised_xbar->current == ratio_max && raised_sys && raised_sys->current == ratio_max,
          "Installed ratios at the new maxima preserve each domain's state fields");
    const auto restored = plan_pascal_clocks(raised.image, {{Domain::xbar, -1, ratio_max, 100},
                                                           {Domain::sys, -1, ratio_max, 100}});
    check(restored.ok && restored.image == stock, "Restore the original 100 percent ratios exactly");
    const auto lowered = plan_pascal_clocks(raised.image, {{Domain::xbar, -1, ratio_max, 1},
                                                          {Domain::sys, -1, ratio_max, 1}});
    const auto lower_table = inspect_pascal_clocks(lowered.image);
    const auto lower_xbar = find(lower_table, Domain::xbar, -1);
    const auto lower_sys = find(lower_table, Domain::sys, -1);
    check(lowered.ok && lower_xbar && lower_xbar->current == 1 && lower_sys && lower_sys->current == 1,
          "Lower ratio endpoints still apply and parse after a high ratio");
    for (const auto& bad : std::vector<std::vector<PascalClockEdit>>{
             {}, {{Domain::sys, 2, 3400, 3000}}, {{Domain::gpc, -1, 95, 89}},
             {{Domain::sys, 0, 3400, 7001}}, {{Domain::sys, 0, 3400, 1249}},
             {{Domain::sys, 0, 3399, 3200}}, {{Domain::xbar, -1, 95, 0}},
             {{Domain::xbar, -1, 95, ratio_max + 1}}, {{Domain::sys, -1, 90, ratio_max + 1}},
             {{Domain::sys, 0, 3400, 3100}, {Domain::sys, 0, 3400, 3200}},
             {{Domain::sys, 0, 3400, 3100}, {Domain::xbar, 8, 1201, 1100}}}) {
        const auto r = plan_pascal_clocks(rom, bad);
        check(!r.ok && r.image.empty(), "Invalid, stale or duplicate requests return no partial image");
    }
    auto b = rom;
    b[0x200 + 8 + 21 + 13] = 1; // both master slots now identify XBAR, neither identifies SYS
    auto partial = inspect_pascal_clocks(b);
    check(partial.ok && partial.fields.size() == 3 && find(partial, Domain::gpc, 5),
          "Missing and ambiguous dependent bindings leave independently qualified GPC available");
    for (int unqualified : {0, ratio_max + 1, 255}) {
        b = expected;
        b[sys_ratio_byte] = static_cast<uint8_t>(unqualified);
        partial = inspect_pascal_clocks(b);
        check(partial.ok && !find(partial, Domain::sys, -1) &&
              find(partial, Domain::xbar, -1) && find(partial, Domain::gpc, 0),
              "An unqualified installed SYS ratio leaves XBAR and GPC controls available");
    }
    b = rom;
    b[0x100 + 16 + 3] = 2; // XBAR owned by a different master
    partial = inspect_pascal_clocks(b);
    check(partial.ok && !find(partial, Domain::xbar, 0) && find(partial, Domain::sys, 5),
          "An unrelated dependent master cannot inherit GPC's ratio slot");
    b = rom;
    b[0x100 + 7 + 4 * 9 + 1] = b[0x100 + 7 + 4 * 9 + 2] = 2;
    partial = inspect_pascal_clocks(b);
    check(partial.ok && !find(partial, Domain::xbar, -1) && find(partial, Domain::sys, 0),
          "Shared clocks program rejects its ambiguous owner only");
    b = rom;
    b[0x300] = 0x40;
    partial = inspect_pascal_clocks(b);
    check(partial.ok && partial.fields.size() == 4 && find(partial, Domain::sys, -1),
          "Unrecognized separate performance layout retains qualified shared ratios and program maxima");
    b = rom;
    b[0x300 + 10 + 2 * 57 + 3 + 3 * 6 + 1] = 0xde; // oversized SYS P0 nominal
    partial = inspect_pascal_clocks(b);
    check(partial.ok && !find(partial, Domain::sys, 0) && find(partial, Domain::sys, 5) &&
          find(partial, Domain::xbar, 0), "Unordered tuple isolated to that field and state");
    b = rom; b[0x300 + 10 + 2 * 57] = 10;
    check(!inspect_pascal_clocks(b).ok, "Duplicate performance state rejected");
    b = rom; b[0x100 + 4] = 1;
    check(!inspect_pascal_clocks(b).ok, "Unrecognized HAL domain mapping refused");
    b = rom; b[0xcc] = 0; b[0xcd] = 1;
    check(!inspect_pascal_clocks(b).ok, "Aliased clock domains and programs refused");
    b = rom; b[0xd0] = 0x20; b[0xd1] = 2;
    check(!inspect_pascal_clocks(b).ok, "Performance table pointing inside a ratio program refused");
    b = rom; b[0xd0] = 0xff; b[0xd1] = 0x0f;
    check(!inspect_pascal_clocks(b).ok, "Truncated performance extent refused");
    b = rom; b[0xd3] = 0xff;
    check(!inspect_pascal_clocks(b).ok, "Pointer beyond host size refused");
    b = rom; b[139]++;
    check(!inspect_pascal_clocks(b).ok, "Bad BIT checksum refused");
    b = rom; b[152] = 'C';
    check(!inspect_pascal_clocks(b).ok, "Duplicate BIT token refused");
    b = rom; b.resize(692);
    check(!inspect_pascal_clocks(b).ok, "Incomplete legacy image refused");
}
}

int main(int argc, char** argv) {
    timing();
    short_program_rows();
    all_timing_fields();
    run();
    // Validate saved effective images with previously recorded hardware samples.
    if (argc == 4 && std::string(argv[1]) == "--timing-evidence") {
        const auto read=[](const char* path) {
            std::ifstream f(path,std::ios::binary);
            std::vector<uint8_t> b{std::istreambuf_iterator<char>(f),{}};
            for(size_t at=0;at+26<=b.size();at+=512) {
                if(b[at]!=0x55 || b[at+1]!=0xaa)continue;
                const size_t pci=at+b[at+24]+size_t(b[at+25])*256;
                if(pci+24<=b.size() && b[pci]=='P' && b[pci+1]=='C' && b[pci+2]=='I' && b[pci+3]=='R'
                   && b[pci+4]==0xde && b[pci+5]==0x10 && b[pci+20]==0)
                    return std::vector<uint8_t>(b.begin()+at,b.end());
            }
            return std::vector<uint8_t>{};
        };
        const auto gp=read(argv[2]),ga=read(argv[3]);
        const PascalTimingSample sample{3504,0x2966c296,0x38aa};
        const auto plan=plan_pascal_clocks(gp,{{Domain::tfaw,0,28,29,sample}},4);
        auto expected=gp;
        if(expected.size()>0x2dd81)expected[0x2dd81]^=2;
        check(plan.ok && gp!=expected && plan.image==expected, "GP107: reproduce the recorded row 9 one-bit edit");
        check(plan.ok && plan_pascal_clocks(plan.image,{{Domain::tfaw,0,29,28,with_tfaw(sample,29)}}).image==gp,
              "GP107: exact full-image restore");
        // The independent P0 inventory on 2026-11-20 read CONFIG0..5 on this GPU.
        auto offline=sample;
        offline.set_word(0,0x1b58c147);
        offline.set_word(2,0x881c0900);
        offline.set_word(4,0xd5838032);
        offline.set_word(5,0xa6b270d2);
        PascalClockTable inventory;
        inspect_pascal_timings(inventory,gp,4,offline);
        check(inventory.timing_fields.size()==21,"GP107: six-word offline inventory omits the masked CCD fields");
        std::vector<PascalClockEdit> alternatives,undo;
        auto projected=offline;
        for(const auto& field:inventory.timing_fields) {
            if(!pascal_timing_field(field.domain)->writable)continue;
            const int value=field.current==field.maximum?field.current-1:field.current+1;
            alternatives.push_back({field.domain,0,field.current,value,offline});
            projected=with_pascal_timing(projected,field.domain,value);
        }
        for(const auto& edit:alternatives)undo.push_back({edit.domain,0,edit.value,edit.expected,projected});
        const auto batch=plan_pascal_clocks(gp,alternatives);
        check(alternatives.size()==20&&batch.ok&&plan_pascal_clocks(batch.image,undo).image==gp,
              "GP107: all twenty offline-qualified writable fields restore the exact saved image");
        const PascalTimingSample ampere{9501,0x79e9839e,0x2300294c};
        PascalClockTable unsupported;
        inspect_pascal_tfaw(unsupported,ga,7,ampere);
        check(!ga.empty() && !plan_pascal_clocks(ga,{{Domain::tfaw,0,20,21,ampere}},7).ok && !unsupported.timing_sample &&
              unsupported.timing_message.find("only on Pascal")!=std::string::npos,
              "GA104: no BIOS tFAW write path");
        if(!plan.ok)std::fprintf(stderr,"GP107 parser: %s\n",plan.message.c_str());
    }
    // Optional, strictly offline capture check. Do not bundle a board ROM.
    if (argc == 2) {
        std::ifstream file(argv[1], std::ios::binary);
        std::vector<uint8_t> image{std::istreambuf_iterator<char>(file), {}};
        const auto t = druta::ui::inspect_pascal_clocks(image);
        check(t.ok, t.message.c_str());
        for (const auto& f : t.fields) {
            std::printf("domain=%d state=%d current=%d range=%d..%d\n",
                        int(f.domain), f.pstate, f.current, f.minimum, f.maximum);
            if (f.current <= f.minimum) continue;
            const auto patch = druta::ui::plan_pascal_clocks(image, {{f.domain, f.pstate, f.current, f.current - 1}});
            const auto restore = druta::ui::plan_pascal_clocks(patch.image, {{f.domain, f.pstate, f.current - 1, f.current}});
            check(patch.ok && patch.image != image && restore.ok && restore.image == image, "Capture field round trip");
        }
    }
    std::printf("Pascal clock table: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
