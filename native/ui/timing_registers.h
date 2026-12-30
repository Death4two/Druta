/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Memory timing registers per memory controller layout. Registers, fields and
 * descriptions follow nvtune, Copyright (C) 2026 Sebastian Marrufo
 * (GPL-3.0-or-later); the Kepler offsets agree with nouveau's ramgk104.c. */
#pragma once
#include <cstdint>
#include <string>
#include <vector>
namespace druta::ui {
// tesla: GeForce 8 to 300; legacy: Fermi to Maxwell; modern: Pascal and newer.
enum class TimingLayoutKind { none, tesla, legacy, modern };
struct TimingFieldInfo {
    const char* name; const char* reg; uint8_t lo, width; const char* description;
    // Part of a split value or a mode bit: read, never offered for editing.
    bool structural = false;
};
struct TimingRegisterInfo { const char* name; uint32_t offset; }; // from the layout's base
struct TimingLayout {
    TimingLayoutKind kind = TimingLayoutKind::none;
    uint32_t base = 0; // broadcast window: one write reaches every memory partition
    std::vector<TimingRegisterInfo> registers;
    std::vector<TimingFieldInfo> fields; // in the order the page shows them
};
struct TimingChip {
    uint32_t id = 0;       // BOOT_0 bits 28:20
    std::string codename;  // empty: not a chip this table names
    std::string family;
    TimingLayoutKind layout = TimingLayoutKind::none;
    // Pascal and earlier take timing writes. Later memory controllers belong
    // to signed firmware, which ignores or reverts them.
    bool writable = false;
};
TimingChip timing_chip(uint32_t boot0);
const TimingLayout& timing_layout(TimingLayoutKind kind);
// By the architecture the driver reports (DC_ARCH_*), before any register read.
bool timing_architecture_writable(uint32_t architecture);
}
