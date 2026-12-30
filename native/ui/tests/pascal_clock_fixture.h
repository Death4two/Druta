// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../pascal_clock_table.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace druta::ui::test {
// Different identity, clocks, program indices and performance row ordering
// from the GP107 validation board. All nine HAL2 slots are present.
inline std::vector<uint8_t> pascal_clock_fixture() {
    std::vector<uint8_t> b(4096, 0);
    const auto u16 = [&](size_t pos, unsigned value) {
        b[pos] = static_cast<uint8_t>(value);
        b[pos + 1] = static_cast<uint8_t>(value >> 8);
    };
    const auto u32 = [&](size_t pos, uint32_t value) {
        u16(pos, value);
        u16(pos + 2, value >> 16);
    };
    const auto put = [&](size_t pos, std::initializer_list<uint8_t> data) {
        std::copy(data.begin(), data.end(), b.begin() + pos);
    };
    put(0, {0x55, 0xaa});
    u16(24, 64);
    put(64, {'P', 'C', 'I', 'R'});
    u16(68, 0x10de); u16(70, 0x1bbc); u16(74, 24); u16(80, 8);
    put(128, {0xff, 0xb8, 'B', 'I', 'T', 0, 0, 1, 12, 6, 3});
    for (int i = 128; i < 139; ++i) b[139] -= b[i];
    put(140, {'C', 2, 16, 0, 0xc0, 0});
    put(146, {'P', 2, 4, 0, 0xd0, 0});
    put(152, {'i', 2, 5, 0, 0xd8, 0});
    u32(0xd8, 0x86070102); b[0xdc] = 0x22;
    constexpr size_t c = 0x100, programs = 0x200, p = 0x300;
    u32(0xc8, c); u32(0xcc, programs); u32(0xd0, p);
    put(c, {0x10, 7, 9, 9, 2, 0, 0});
    for (int i = 0; i < 9; ++i) put(c + 7 + i * 9, {0, 255, 255});
    put(c + 7, {1, 1, 1});
    put(c + 16, {2, 2, 2});
    put(c + 34, {2, 0, 0});
    put(programs, {0x10, 8, 13, 3, 3, 2, 2, 1});
    constexpr size_t stride = 21, sys = programs + 8, gpc = sys + stride, xbar = gpc + stride;
    b[sys] = 0x22; u16(sys + 1, 3500);
    b[gpc] = 0xa0; u16(gpc + 1, 3900);
    b[xbar] = 0xa2; u16(xbar + 1, 3700);
    put(gpc + 13, {3, 90, 0xe6, 1, 95, 0x4a});
    put(p, {0x50, 10, 3, 4, 6, 9});
    for (int i = 0; i < 4; ++i) {
        const size_t row = p + 10 + 57 * i;
        constexpr uint8_t levels[] = {10, 255, 15, 7};
        b[row] = levels[i];
        for (int d = 0; d < 9; ++d) {
            const size_t at = row + 3 + 6 * d;
            const unsigned nominal = i == 3 ? 1050 : 1250;
            const unsigned max_p0 = d == 0 ? 3800u : d == 1 ? 3600u : 3400u;
            const unsigned maximum = i == 0 ? 1800 : i == 3 ? 1200 : max_p0;
            u16(at, 0xc000 | nominal);
            u32(at + 2, 0xb0000000u | (maximum << 14) | 1000u);
        }
    }
    return b;
}

inline std::vector<uint8_t> pascal_rail_clamp_fixture() {
    auto b = pascal_clock_fixture();
    const auto put = [&](size_t at, std::initializer_list<uint8_t> bytes) {
        std::copy(bytes.begin(), bytes.end(), b.begin() + at);
    };
    // Move the BIT P directory and preserve its original performance-table pointer.
    put(148, {0x6c, 0, 0, 7});
    put(0x700, {0, 3, 0, 0});
    put(0x720, {0, 9, 0, 0});
    put(0x768, {0, 8, 0, 0});
    put(0x800, {0x10, 5, 7, 2, 1});
    put(0x805, {0, 0, 0, 0, 3, 1, 0xff});
    put(0x80c, {0, 0, 0, 0, 0xff, 2, 0xff});
    put(0x900, {0x30, 7, 25, 1, 24, 4, 0});
    b[0x907] = 3;
    const float upper[] = {600000, 1125125, 821750, 1012375};
    for (size_t i = 0; i < 4; ++i) {
        const size_t row = 0x920 + 24 * i;
        put(row, {1, 0, 0xff});
        std::memcpy(&b[row + 7], &upper[i], sizeof(float));
        b[row + 23] = 0xa2;
    }
    return b;
}

inline PascalTimingSample pascal_full_timing_sample() {
    PascalTimingSample sample{3504,0x2966c296,0x220038aa};
    sample.set_word(0,0x1b58c147);sample.set_word(2,0x881c0900);
    sample.set_word(4,0xd5838032);sample.set_word(5,0xa6b270d2);
    return sample;
}

// Two different bands, multiple strap columns, and header-declared padding.
inline std::vector<uint8_t> pascal_timing_fixture() {
    auto b=pascal_clock_fixture();
    auto u32=[&](size_t at,uint32_t v){for(unsigned j=0;j<4;++j)b[at+j]=uint8_t(v>>(j*8));};
    auto put=[&](size_t at,std::initializer_list<uint8_t> bytes){std::copy(bytes.begin(),bytes.end(),b.begin()+at);};
    b[148]=12; b[150]=0xe0; // Relocate the BIT P payload to fit three pointers.
    u32(0xe0,0x300);u32(0xe4,0x600);u32(0xe8,0x700);
    put(0x600,{0x11,8,4,2,3,2});
    put(0x608,{0,0,0xe8,3,0,7,1,7,255,7});
    put(0x612,{0xe9,3,0xa0,15,1,8,2,8,2,8});
    put(0x700,{0x20,8,32,0,0,3});
    u32(0x708+32+4,0xba987654);u32(0x708+32+12,0x11221855);
    const auto sample=pascal_full_timing_sample();
    for(unsigned i=0;i<6;++i)u32(0x748+i*4,sample.word(i));
    return b;
}

inline std::vector<uint8_t> legacy_clock_fixture(uint32_t architecture) {
    constexpr size_t perf = 0x300;
    // Recorded GTX 770 and GM107 P0/P8 values and flags, with disabled
    // slots and arbitrary reserved words in a synthetic PCI image.
    const bool kepler = architecture == 2;
    const size_t header = kepler ? 30 : 33;
    const size_t row_header = kepler ? 25 : 32;
    const size_t stride = row_header + 9 * 4;
    auto rom = pascal_clock_fixture();
    std::fill(rom.begin() + 0xc8, rom.begin() + 0xd0, uint8_t(0)); // No Pascal clock-program pointers.
    rom[perf] = 0x40;
    rom[perf + 1] = static_cast<uint8_t>(header);
    rom[perf + 2] = static_cast<uint8_t>(row_header);
    rom[perf + 3] = 4;
    rom[perf + 4] = 9;
    rom[perf + 5] = 4;
    rom[147] = kepler ? 1 : 2; // BIT P token versions both locate PERF.
    const size_t p0 = perf + header + 3 * stride;
    const size_t p8 = perf + header;
    rom[p8] = 7;
    rom[p8 + stride] = rom[p8 + 2 * stride] = 0xff;
    rom[p0] = 15;
    const unsigned p0_clocks[]{1080, 1165, kepler ? 1115u : 1130u, kepler ? 3505u : 900u,
        kepler ? 1134u : 1120u, 1080, 540, 324, kepler ? 540u : 648u};
    const unsigned p8_clocks[]{810, 810, 810, kepler ? 324u : 405u, 810, 648, 405, 324, kepler ? 540u : 405u};
    for (size_t domain = 0; domain < 9; ++domain) {
        const size_t high = p0 + row_header + domain * 4;
        const size_t low = p8 + row_header + domain * 4;
        const unsigned p0_flags = domain < 5 ? 0x4000 : 0;
        const unsigned p8_flags = kepler && domain < 5 && domain != 3 ? 0x8000 : 0;
        rom[high] = static_cast<uint8_t>(p0_clocks[domain]);
        rom[high + 1] = static_cast<uint8_t>((p0_clocks[domain] | p0_flags) >> 8);
        rom[high + 2] = 0xA5;
        rom[high + 3] = 0x5A;
        rom[low] = static_cast<uint8_t>(p8_clocks[domain]);
        rom[low + 1] = static_cast<uint8_t>((p8_clocks[domain] | p8_flags) >> 8);
        rom[low + 2] = 0xC3;
        rom[low + 3] = 0x3C;
    }
    return rom;
}

// Fermi and later Tesla cards: performance table 0x40 whose header names a column list and the columns in use.
constexpr size_t column_perf_at = 0x300, column_header = 27, column_row = 20;
inline std::vector<uint8_t> column_clock_fixture(unsigned list, unsigned used, const std::vector<unsigned>& p0,
                                                 const std::vector<unsigned>& p8) {
    auto rom = pascal_clock_fixture();
    const auto put = [&](size_t at, std::initializer_list<unsigned> words) {
        for (const unsigned word : words) {
            rom[at++] = static_cast<uint8_t>(word);
            rom[at++] = static_cast<uint8_t>(word >> 8);
        }
    };
    put(148, {8, 0x600});  // BIT P: the performance table and the memory bands
    put(0x600, {column_perf_at, 0, 0x6c0, 0});
    put(0x6c0, {0x0610, 0x0004, 0x0200});
    put(0x6c6, {0, 540, 541, 3000});
    const size_t stride = column_row + p0.size() * 4;
    std::fill(rom.begin() + column_perf_at, rom.begin() + column_perf_at + column_header + 3 * stride, uint8_t(0));
    const uint8_t header[]{0x40, column_header, column_row, 4, uint8_t(p0.size()), 3, 0,
                           uint8_t(list), uint8_t(used), uint8_t(used >> 8)};
    std::copy(std::begin(header), std::end(header), rom.begin() + column_perf_at);
    for (unsigned state = 0; state < 3; ++state) {
        const size_t row = column_perf_at + column_header + state * stride;
        rom[row] = state == 0 ? 7 : state == 1 ? 0xff : 15;
        const auto& clocks = state == 0 ? p8 : p0;
        for (size_t i = 0; i < clocks.size(); ++i) {
            put(row + column_row + i * 4, {clocks[i] | (clocks[i] > 541 ? 0x4000u : 0u), 0x5aa5});
        }
    }
    return rom;
}

// Tesla: performance table 0x35, one row of words for each state. The clocks are a GTX 280's.
constexpr size_t tesla_perf_at = 0x300, tesla_header = 12, tesla_stride = 29 + 8 * 11;
inline std::vector<uint8_t> tesla_clock_fixture() {
    auto rom = pascal_clock_fixture();
    std::fill(rom.begin() + 0xc8, rom.begin() + 0xd0, uint8_t(0));
    rom[147] = 1;
    std::fill(rom.begin() + tesla_perf_at, rom.begin() + tesla_perf_at + tesla_header + 3 * tesla_stride, uint8_t(0xa5));
    const uint8_t header[]{0x35, tesla_header, 3, 29, 8, 11, 0xff, 0, 8, 0x18, 2, 0};
    std::copy(std::begin(header), std::end(header), rom.begin() + tesla_perf_at);
    const unsigned rows[3][8]{{7, 400, 800, 300, 450, 450, 0, 0}, {0xff}, {15, 602, 1296, 1107, 450, 450, 277, 0}};
    for (size_t i = 0; i < 3; ++i) {
        const size_t row = tesla_perf_at + tesla_header + i * tesla_stride;
        rom[row] = static_cast<uint8_t>(rows[i][0]);
        for (size_t word = 0; word < 7; ++word) {
            rom[row + 8 + word * 2] = static_cast<uint8_t>(rows[i][word + 1]);
            rom[row + 9 + word * 2] = static_cast<uint8_t>(rows[i][word + 1] >> 8);
        }
    }
    return rom;
}

// The same image with the voltages of its states, a voltage table and a timing table. P0 has two timing rows,
// one of them unused by P8, and one of its memory settings names a row that the table does not have.
constexpr size_t tesla_volts_at = 0x700, tesla_timings_at = 0x740, tesla_timing_stride = 21;
constexpr size_t tesla_timing_row(unsigned index) { return tesla_timings_at + 6 + index * tesla_timing_stride; }
inline std::vector<uint8_t> tesla_bios_fixture() {
    auto rom = tesla_clock_fixture();
    const auto put = [&](size_t at, std::initializer_list<unsigned> bytes) { for (const unsigned byte : bytes) rom[at++] = static_cast<uint8_t>(byte); };
    put(148, {0x14, 0, 0x00, 0x06});  // a longer BIT P payload that also locates the two tables
    put(0x600, {0x00, 0x03, 0, 0, 0x40, 0x07, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x07, 0, 0});
    put(tesla_volts_at, {0x20, 6, 3, 4, 0, 3, 105, 1, 0, 0, 115, 0, 0, 0, 118, 3, 0, 0, 130, 2, 0, 0});  // the last row is not counted
    put(tesla_timings_at, {0x10, 6, 5, tesla_timing_stride, 0, 0});
    put(tesla_timing_row(0), {9, 5, 7, 18, 0, 17, 0, 10, 0, 5, 5, 3, 4, 7, 0});
    put(tesla_timing_row(1), {14, 7, 11, 42, 0, 56, 0, 30, 0, 15, 16, 10, 10, 8, 2});
    put(tesla_timing_row(3), {13, 7, 15, 41, 0, 52, 0, 28, 0, 13, 40, 9, 9, 11, 2});  // tRCDRD beyond its register field
    put(tesla_timing_row(4), {1, 1, 1, 1, 0, 1, 0, 1, 0, 1, 1, 1, 1, 1, 1});          // no state uses it
    for (const auto& [state, volts] : {std::pair{0u, 110u}, {2u, 115u}}) {
        const size_t row = tesla_perf_at + tesla_header + state * tesla_stride;
        rom[row + 7] = static_cast<uint8_t>(volts);
        for (size_t strap = 0; strap < 8; ++strap) rom[row + 29 + strap * 11 + 1] = 0xff;
        rom[row + 29 + 2 * 11 + 1] = state ? 1 : 0;
        rom[row + 29 + 3 * 11 + 1] = state ? 3 : 0;
        rom[row + 29 + 4 * 11 + 1] = state ? 2 : 9;  // row 2 is empty, row 9 is none
    }
    return rom;
}

// The same image with a memory frequency map and a boost table, whose values are a GTX 980's:
// P8, P0, the display limits for every state, and two disabled entries.
constexpr size_t legacy_boost_at = 0x700, legacy_boost_stride = 6 + 4 * 6;
inline std::vector<uint8_t> legacy_boost_fixture(uint32_t architecture) {
    auto rom = legacy_clock_fixture(architecture);
    const auto put = [&](size_t at, std::initializer_list<unsigned> words) {
        for (const unsigned word : words) {
            rom[at++] = static_cast<uint8_t>(word);
            rom[at++] = static_cast<uint8_t>(word >> 8);
        }
    };
    put(148, {0x34, 0x600});  // a longer BIT P payload that also locates the two tables
    put(0x600, {0x300, 0, 0x6c0, 0});
    put(0x630, {legacy_boost_at, 0});
    put(0x6c0, {0x0611, 0x0004, 0x0200});  // header 6, entry 4, no sub-entries, 2 bands
    put(0x6c6, {0, 540, 1300, 4000});
    constexpr size_t at = legacy_boost_at;
    put(at, {0x0611, 0x0606, 0x0504});
    const auto entry = [&](unsigned index, unsigned word, unsigned low, unsigned high) {
        put(at + 6 + index * legacy_boost_stride, {word, low, high, 0x10, 0, 0, 0x10, 0, 0, 0x10, 0, 0, 0x10, 0, 0});
        return at + 6 + index * legacy_boost_stride + 6;
    };
    put(entry(0, 0x00e0, 270, 810), {4 | 92 << 8, 810, 810, 1 | 90 << 8, 810, 810, 2 | 89 << 8, 810, 810});
    put(entry(1, 0x01b0, 270, 2785), {16 | 92 << 8, 1080, 2785});
    put(entry(2, 0x01e0, 270, 2785), {4 | 92 << 8, 1080, 2563, 1 | 90 << 8, 1080, 2507, 2 | 89 << 8, 1080, 2479});
    entry(3, 0x0208, 405, 1080);
    entry(4, 0x0210, 0, 0);
    return rom;
}

// The same image with a power table, a voltage map and a voltage table. The values are a GTX 780 Ti's, and the
// Maxwell table adds a row in mA. The upper bits of the voltages are not part of them.
constexpr size_t legacy_power_at = 0x900, legacy_voltage_at = 0xb00;
constexpr size_t legacy_power_row(uint32_t architecture, size_t row) {
    return legacy_power_at + (architecture == 2 ? 10 + row * 0x23 : 11 + row * 0x2e);
}
constexpr size_t legacy_voltage_row(size_t row) { return legacy_voltage_at + 13 + row * 0x22; }
inline std::vector<uint8_t> legacy_limits_fixture(uint32_t architecture) {
    auto rom = legacy_boost_fixture(architecture);
    rom[147] = 2;
    const auto u32 = [&](size_t at, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) rom[at + i] = static_cast<uint8_t>(value >> (i * 8));
    };
    const bool kepler = architecture == 2;
    u32(0x60c, 0xc80);
    u32(0x620, legacy_voltage_at);
    u32(0x62c, legacy_power_at);
    rom[legacy_power_at] = kepler ? 0x20 : 0x30;
    rom[legacy_power_at + 1] = kepler ? 10 : 11;
    rom[legacy_power_at + 2] = kepler ? 0x23 : 0x2e;
    rom[legacy_power_at + 3] = 4;
    rom[legacy_power_at + (kepler ? 9 : 10)] = 2;
    const auto limit = [&](size_t row, unsigned type, uint32_t low, uint32_t rated, uint32_t high) {
        const size_t at = legacy_power_row(architecture, row);
        rom[at] = static_cast<uint8_t>(type);
        u32(at + 2, low); u32(at + 6, rated); u32(at + 10, high);
        rom[at + 14] = 0xa5;
    };
    limit(0, 1, 10000, 66000, 75000);
    limit(1, 7, 1, 2, 3);
    limit(2, 2, 150000, 250000, 265000);
    limit(3, kepler ? 0 : 0x11, 1000, 20000, 30000);
    const uint8_t map[]{0x20, 13, 0x22, 4, 0, 0, 0, 2, 0, 3, 0, 0, 1};
    std::copy(std::begin(map), std::end(map), rom.begin() + legacy_voltage_at);
    const auto voltage = [&](size_t row, uint32_t low, uint32_t high) {
        u32(legacy_voltage_row(row) + 2, low | 0xa4c00000u);
        u32(legacy_voltage_row(row) + 6, high | 0x5a400000u);
    };
    voltage(0, 1212500, 1212500);
    voltage(1, 1175000, 1212500);
    voltage(2, 1137500, 1200000);
    voltage(3, 0, 0);
    rom[0xc80] = 0x50; rom[0xc81] = 18;
    u32(0xc80 + 10, 825000); u32(0xc80 + 14, 1250000);
    return rom;
}

// The same image with voltage map rows for six clock steps. Steps 0 and 1 share row 4, step 4 uses the row of REL,
// and step 5 belongs to a clock that has no performance state.
constexpr size_t legacy_step_at = 0xd00;
constexpr size_t legacy_step_row(size_t step) { return legacy_step_at + 7 + 3 * 8 + step * 5; }
inline std::vector<uint8_t> legacy_step_fixture(uint32_t architecture) {
    auto rom = legacy_limits_fixture(architecture);
    const auto u32 = [&](size_t at, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) rom[at + i] = static_cast<uint8_t>(value >> (i * 8));
    };
    rom[148] = 0x38;  // BIT P reaches the step table pointer
    u32(0x634, legacy_step_at);
    rom[legacy_voltage_at + 3] = 8;
    const auto voltage = [&](size_t row, uint32_t low, uint32_t high) {
        u32(legacy_voltage_row(row) + 2, low | 0xa4c00000u);
        u32(legacy_voltage_row(row) + 6, high | 0x5a400000u);
    };
    voltage(4, 850000, 900000);
    voltage(5, 950000, 1112500);
    voltage(6, 962500, 1306250);
    voltage(7, 825000, 850000);
    const uint8_t table[]{0x10, 7, 8, 3, 5, 6, 0,
        0xe0, 0x00, 0, 0, 0, 0, 0, 0,  0xe0, 0x01, 1, 4, 0, 0, 0, 0,  0x10, 0x02, 5, 5, 0, 0, 0, 0,
        0x88, 0x02, 0x1a, 0x01, 4,  0x2a, 0x03, 0, 1, 4,  0x74, 0x07, 0, 1, 5,  0xa8, 0x07, 0, 1, 6,
        0xc2, 0x07, 0, 1, 2,  0x1c, 0x02, 0, 2, 7};
    std::copy(std::begin(table), std::end(table), rom.begin() + legacy_step_at);
    return rom;
}
}
