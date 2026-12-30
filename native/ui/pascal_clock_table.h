// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace druta::ui {

enum class PascalClockDomain {
    gpc, xbar, sys, tfaw, trc, trfc, tras, trp, tcl, twl, trcd_rd, trcd_wr, rpre, wpre, cdlr,
    twr, w2r_bus, r2w_bus, pdex, pden2pdex, aond, tccdl, tccds, trefi, trrd, wrcrc,
    l2, memory, hub, video, pwr, display,
    core, shader, host, leg, vps, gpu_cache,  // Fermi and Tesla
    // Kepler and Maxwell limits. pstate is the row of the power table, and 0 for a voltage.
    power_limit, current_limit, volt_rel, volt_alt, volt_ov, volt_min,
    volt_step,  // the voltage of a core clock step; pstate is the step
    volt_state,  // the voltage of a performance state
    // Tesla memory timings. pstate is the row of the timing table.
    mem_wr, mem_wtr, mem_cl, mem_rc, mem_rfc, mem_ras, mem_rp, mem_rcdrd, mem_rcdwr, mem_rrd
};

// `limits` asks a view for power and voltage together; no field belongs to it.
enum class FirmwareGroup { clocks, power, voltage, timings, limits };
inline FirmwareGroup firmware_group(PascalClockDomain domain) {
    using D = PascalClockDomain;
    if (domain == D::power_limit || domain == D::current_limit) return FirmwareGroup::power;
    if (domain >= D::mem_wr && domain <= D::mem_rrd) return FirmwareGroup::timings;
    return domain == D::volt_rel || domain == D::volt_alt || domain == D::volt_ov || domain == D::volt_min ||
        domain == D::volt_step || domain == D::volt_state ?
        FirmwareGroup::voltage : FirmwareGroup::clocks;
}

// state: a performance-state value, or Pascal's shared ratio at pstate -1.
// The others come from the Kepler and Maxwell boost table; there pstate -1 means every state.
// Pascal has one of them: the maximum of the XBAR and SYS clock programs, for every state.
// A power or current limit has its rated value as state, beside its minimum and maximum.
enum class PascalClockKind { state, minimum, maximum, ratio };
inline bool pascal_clock_percent(int pstate, PascalClockKind kind) {
    return kind == PascalClockKind::ratio || (kind == PascalClockKind::state && pstate == -1);
}
// GPC, XBAR, L2, SYS and HUB are stored as twice their frequency.
inline bool pascal_clock_doubled(PascalClockDomain domain) {
    return domain == PascalClockDomain::gpc || domain == PascalClockDomain::xbar || domain == PascalClockDomain::l2 ||
           domain == PascalClockDomain::sys || domain == PascalClockDomain::hub;
}

struct PascalTimingField {
    PascalClockDomain domain;
    const char* key;
    const char* label;
    unsigned word, shift, width;
    bool writable;
};

const std::vector<PascalTimingField>& pascal_timing_fields();
const PascalTimingField* pascal_timing_field(PascalClockDomain domain);
const char* pascal_timing_label(PascalClockDomain domain);

// Both sides of this controller sample must have reported P0 at the same memory clock.
struct PascalTimingSample {
    int memory_mhz = 0;
    uint32_t config1 = 0, config3 = 0;
    uint32_t config0 = 0, config2 = 0, config4 = 0, config5 = 0;
    uint8_t present = 0x0a; // Older receipts captured CONFIG1 and CONFIG3.
    uint32_t word(unsigned index) const;
    void set_word(unsigned index, uint32_t value);
    bool operator==(const PascalTimingSample& rhs) const {
        if (memory_mhz != rhs.memory_mhz || present != rhs.present) return false;
        for (unsigned i=0; i<6; ++i)
            if ((present & (1u<<i)) && word(i)!=rhs.word(i)) return false;
        return true;
    }
    bool operator!=(const PascalTimingSample& rhs) const { return !(*this == rhs); }
};
bool matches_pascal_timing(const PascalTimingSample& sample, const PascalTimingSample& expected);
int pascal_timing_value(const PascalTimingSample& sample, PascalClockDomain domain);
PascalTimingSample with_pascal_timing(PascalTimingSample sample, PascalClockDomain domain, int value);
inline constexpr uint32_t pascal_tfaw_mask = 0x1fe00;
inline PascalTimingSample with_tfaw(PascalTimingSample sample, int cycles) {
    sample.config3 = (sample.config3 & ~pascal_tfaw_mask) | ((uint32_t(cycles) << 9) & pascal_tfaw_mask);
    return sample;
}

// pstate -1 denotes the shared master-program ratio in percent, or as kind maximum the
// XBAR or SYS program's own maximum for all states.
// State fields: HAL 2 maxima or v0x40 independent targets, in MHz or doubled MHz.
// Power is in mW, current in mA, voltage in uV and a Tesla memory timing in memory clocks.
struct PascalClockField {
    PascalClockDomain domain;
    int pstate, current, minimum, maximum;
    PascalClockKind kind = PascalClockKind::state;
    int step = 1;
    bool board = false;  // the power row that the table names as the board's total
    int clock = 0, clock_top = 0;  // lowest and highest GPC clock that uses this step voltage, in doubled MHz
    uint32_t states = 0;  // the performance states that share this voltage or timing row, one bit each
    int added_low = 0, added_high = 0;  // what the linked rows add to this voltage, in uV
    std::vector<int> choices = {};  // the only values this field takes, in order; empty: every one in its range
};

struct PascalClockTable {
    bool ok = false;
    std::string message;
    std::vector<PascalClockField> fields;
    uint32_t selector_version = 0;
    uint8_t selector_oem = 0;
    uint16_t device_id = 0;
    bool state_targets = false;
    int regulator_top = 0;  // the highest voltage that the driver can ask the core regulator for, in uV; 0 if unknown
    std::optional<PascalTimingSample> timing_sample;
    std::vector<PascalClockField> timing_fields;
    std::string timing_message;
};

struct PascalClockEdit {
    PascalClockDomain domain;
    int pstate, expected, value;
    std::optional<PascalTimingSample> timing_sample = {};
    PascalClockKind kind = PascalClockKind::state;
};
template<class A, class B>
bool same_pascal_clock(const A& a, const B& b) {
    return a.domain == b.domain && a.pstate == b.pstate && a.kind == b.kind;
}
// Names in saved files. A state value has no kind name; a read-only timing field has no domain.
const char* pascal_clock_key(PascalClockDomain domain);
const char* pascal_clock_kind_key(PascalClockKind kind);
std::optional<PascalClockDomain> pascal_clock_domain(const std::string& key);
std::optional<PascalClockKind> pascal_clock_kind(const std::string& key);
// Why the edited fields cannot be written together, or null.
const char* pascal_clock_conflict(const std::vector<PascalClockField>& fields,
                                  const std::vector<PascalClockEdit>& edits);

struct PascalClockPlan {
    bool ok = false;
    std::string message;
    std::vector<uint8_t> image;
};

// Annotate a clock inspection with the selected GPU's independently observed P0 timing.
void inspect_pascal_tfaw(PascalClockTable&, const std::vector<uint8_t>& image,
                         uint32_t architecture, const PascalTimingSample& sample);
void inspect_pascal_timings(PascalClockTable&, const std::vector<uint8_t>& image,
                            uint32_t architecture, const PascalTimingSample& sample);

struct PascalClockPreview {
    std::optional<double> nominal_mhz;
    std::optional<double> ceiling_mhz;
};

// Pascal's global ratios use the P0 V/F peak under the configured NVVDD ceiling.
// Per-state ceiling fields and legacy independent MHz targets are separate.
PascalClockPreview pascal_clock_preview(const PascalClockTable& table,
    const std::vector<PascalClockEdit>& edits, PascalClockDomain domain, int pstate,
    std::optional<double> p0_peak_mhz = std::nullopt);

// The lowest P0 maximum that is below what the ratio gives, or none.
struct PascalClockHold { double mhz; bool all_states; };
std::optional<PascalClockHold> pascal_clock_hold(const PascalClockTable& table, const std::vector<PascalClockEdit>& edits,
                                                 PascalClockDomain domain, std::optional<double> p0_peak_mhz);

// Input is a PCI image starting at the legacy ROM header, as returned by the
// driver's complete image capture. No external file offsets or hardware I/O.
bool clock_override_architecture(uint32_t architecture);
PascalClockTable inspect_pascal_clocks(const std::vector<uint8_t>& image, uint32_t architecture = 4,
                                       const PascalClockTable* original_ranges = nullptr);
PascalClockPlan plan_pascal_clocks(const std::vector<uint8_t>& image,
                                  const std::vector<PascalClockEdit>& edits, uint32_t architecture = 4,
                                  const PascalClockTable* original_ranges = nullptr);
}
