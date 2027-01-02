// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
// A synthetic VBIOS capture. Its layout is not that of any real card.
#pragma once

#include <cfloat>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "overrides/bios_fields.h"
#include "test.h"

namespace druta::ui::overrides::fixture {

inline void put16(Bytes& bytes, std::size_t at, unsigned value) {
    bytes[at] = static_cast<std::uint8_t>(value);
    bytes[at + 1] = static_cast<std::uint8_t>(value >> 8);
}
inline Bytes header(std::size_t size, std::initializer_list<std::uint8_t> first) {
    Bytes bytes(size);
    std::copy(first.begin(), first.end(), bytes.begin());
    return bytes;
}

// Legacy, EFI and metadata images and the start of an archive that is cut off.
inline constexpr std::size_t kBit = 0x100, kPointersP = 0x200, kPointersC = 0x380, kDirectory = 0x2200, kPower = 0x3800;
inline constexpr std::size_t kPolicies = 20;
constexpr std::size_t policy_at(std::size_t index) { return kPower + 0x38 + 0x66 * index; }

class Rom {
public:
    Rom() : bytes_(0x4400) {
        image(0, 0x1000, 0, 0x80);
        image(0x1000, 0x1000, 3, 0x80);
        image(0x2000, 0x1000, 0xE0, 0x700);
        image(0x3000, 0x10000, 0xE0, 0x80);
        bytes_[0x3080 + 21] = 0x80;  // the last one
        const Bytes bit = header(12, {0xFF, 0xB8, 'B', 'I', 'T', 0, 0, 0, 12, 6, 3});
        std::copy(bit.begin(), bit.end(), bytes_.begin() + kBit);
        std::uint8_t sum = 0;
        for (const std::uint8_t byte : bit) sum = static_cast<std::uint8_t>(sum + byte);
        bytes_[kBit + 11] = static_cast<std::uint8_t>(-sum);
        token(0, 'P', 0x130, kPointersP);
        token(1, 'i', 5, 0x360);
        token(2, 'C', 0x40, kPointersC);
        put32(bytes_, 0x360, 0x12345678);
        bytes_[0x364] = 0x9A;

        Bytes power = header(0x38 + 0x66 * kPolicies, {0x40, 0x38, 0x66, kPolicies});
        for (std::size_t i = 0; i < kPolicies; ++i) {
            const std::size_t row = 0x38 + 0x66 * i;
            power[row] = 12;
            power[row + 1] = 0xF0;  // policy flags beside the unit bit
            put32(power, row + 13, 100000);
            put32(power, row + 17, 360000);
            put32(power, row + 21, 450000);
        }
        add(kPointersP + 0x2C, 0x13, kPower, power);
    }
    Rom& add(std::size_t pointer, std::uint32_t owner, std::size_t at, const Bytes& table) {
        if (bytes_.size() < at + table.size()) bytes_.resize(at + table.size());
        std::copy(table.begin(), table.end(), bytes_.begin() + static_cast<std::ptrdiff_t>(at));
        put32(bytes_, pointer, static_cast<std::uint32_t>(at < 0x1000 ? at : at - 0x1000));
        if (at >= 0x1000) objects_.push_back({owner, at, table.size()});
        return *this;
    }
    Bytes bytes() const {
        Bytes result = bytes_;
        std::vector<BiosObject> all{{0xFB, 0x2700, 8}, {0xBE, 0x2700, 24}};
        all.insert(all.end(), objects_.begin(), objects_.end());
        const std::size_t base = kDirectory + 16 + 60 * all.size();
        put32(result, kDirectory, 3);
        put32(result, kDirectory + 4, 16);
        put32(result, kDirectory + 8, static_cast<std::uint32_t>(all.size()));
        put32(result, kDirectory + 12, 0x1234);
        for (std::size_t i = 0; i < all.size(); ++i) {
            const std::size_t at = kDirectory + 16 + 60 * i;
            put32(result, at, all[i].id);
            put32(result, at + 4, static_cast<std::uint32_t>(all[i].offset - base));
            put32(result, at + 8, static_cast<std::uint32_t>(all[i].size));
        }
        for (const std::size_t start : {0x0000, 0x1000}) {  // the bytes of the legacy and the EFI image sum to 0
            std::uint8_t sum = 0;
            for (std::size_t at = start; at < start + 0x1000; ++at) sum = static_cast<std::uint8_t>(sum + result[at]);
            result[start + 0xFFF] = static_cast<std::uint8_t>(result[start + 0xFFF] - sum);
        }
        return result;
    }

private:
    void image(std::size_t start, std::size_t size, std::uint8_t type, std::size_t header_at) {
        put16(bytes_, start, 0xAA55);
        put16(bytes_, start + 24, static_cast<unsigned>(header_at));
        const std::size_t at = start + header_at;
        std::memcpy(&bytes_[at], "PCIR", 4);
        put16(bytes_, at + 4, 0x10DE);
        put16(bytes_, at + 6, 0x1234);
        put16(bytes_, at + 10, 24);
        put16(bytes_, at + 16, static_cast<unsigned>(size / 512));
        bytes_[at + 20] = type;
    }
    void token(std::size_t index, char id, unsigned size, std::size_t offset) {
        const std::size_t at = kBit + 12 + 6 * index;
        bytes_[at] = static_cast<std::uint8_t>(id);
        bytes_[at + 1] = 2;
        put16(bytes_, at + 2, size);
        put16(bytes_, at + 4, static_cast<unsigned>(offset));
    }
    Bytes bytes_;
    std::vector<BiosObject> objects_;
};

// Power limits for each state of the power connector, as the newest cards have them.
struct SetLimit {
    std::size_t set;
    unsigned policy;
    bool standard;  // the default, or the maximum
    unsigned value;
};
inline constexpr std::size_t kLimitSets = 0x9000, kFirstLimitSet = 10 + 4 * 61;
inline Bytes limit_sets(const std::vector<SetLimit>& limits) {
    Bytes table = header(kFirstLimitSet + 16 * 73, {0x10, 10, 5, 4, 7, 8, 1, 16, 9, 8});
    for (const SetLimit& one : limits) {
        const std::size_t set = kFirstLimitSet + 73 * one.set;
        table[set] = 1;
        std::size_t at = set + 1;
        while (table[at]) at += 9;
        table[at] = 1;
        put32(table, at + 1, one.policy | (one.standard ? 0x100 : 0));
        put32(table, at + 5, one.value);
    }
    return table;
}

// The complete BIOS a capture is the start of.
inline Bytes whole_bios(Bytes capture) {
    capture.resize(0x13000, 0x5A);
    return capture;
}

inline Bytes applied(Bytes image, const Json& plan) {
    for (const Json& patch : plan.at("patches")) {
        const std::string before = patch.at("before"), after = patch.at("after");
        const Bytes old = unhex(before, before.size() / 2), next = unhex(after, after.size() / 2);
        const std::size_t at = patch.at("offset");
        for (std::size_t i = 0; i < next.size(); ++i) {
            CHECK_EQ(image.at(at + i), old.at(i));
            image[at + i] = next[i];
        }
    }
    return image;
}
// One rail: REL is a polynomial (equation 0), ALT adds a constant to it, OV,
// VMIN and an unclassified selector are constants of their own. unused adds
// inactive equations behind them, spare_terms empty polynomial terms.
inline constexpr std::size_t kVfe = 0x5000, kEquations = kVfe + 14 + 29 * 255;
constexpr std::size_t equation_at(std::size_t index) { return kEquations + 25 * index; }
inline Rom voltage_rom(std::size_t unused = 0, std::size_t spare_terms = 0) {
    Bytes rail(5 + 65, 0xFF);
    const Bytes fixed = header(7, {0x30, 5, 65, 1, 0, 1, 1});
    std::copy(fixed.begin(), fixed.end(), rail.begin());
    const std::pair<std::size_t, unsigned> selectors[] = {{13, 0}, {15, 1}, {17, 2}, {33, 3}, {19, 4}};
    for (const auto& [at, equation] : selectors) put16(rail, 5 + at, equation);
    constexpr std::size_t equations = 14 + 29 * 255, active = 5, terms = 8;
    const std::size_t count = active + unused;
    Bytes vfe = header(equations + 25 * count + 5 * (terms + spare_terms), {0x30, 14, 29, 255, 25, static_cast<std::uint8_t>(count)});
    vfe[11] = 5;
    vfe[12] = static_cast<std::uint8_t>(terms + spare_terms);
    const float volts[] = {0, 20000, 1200000, 900000, 750000};
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t at = equations + 25 * i;
        if (i >= active) vfe[at + 1] = 0xFF;
        vfe[at + 2] = vfe[at + 24] = 0xFF;
        if (i >= active) continue;
        vfe[at] = 1;
        for (const std::size_t delta : {3, 7, 11}) put_f32(vfe, at + delta, volts[i]);
        vfe[at + 23] = 2;
    }
    vfe[equations] = 7;
    put_f32(vfe, equations + 3, 900000);
    put_f32(vfe, equations + 7, 1120000);
    put32(vfe, equations + 11, 2 << 16);  // two variables from term 0, then six coefficients
    for (std::size_t i = 0; i < terms; ++i) vfe[equations + 25 * count + 5 * i] = i < 2 ? 2 : 1;
    vfe[equations + 25 + 2] = vfe[equations + 25 + 24] = 0;  // ALT continues with REL
    return Rom().add(kPointersP + 0x68, 0, 0x800, rail).add(kPointersP + 0x20, 0x14, kVfe, vfe);
}

// voltage_rom() with a core clock that follows the temperature. Variable 1 is the temperature, 3 how much
// warmer it is than another sensor, 2. Equation 5 is the core clock: 6 while the sensors agree and
// 7 after that; 7 is 6 plus a constant. Equation 8 is another clock and only looks for overheating.
//
// With followers, 9 is the crossbar clock, built the same way from temperature 6 and difference 7, and 12
// the SYS clock: 13 below 30 degrees, 14 above. 15, a voltage the memory needs, reads temperature 6 too.
inline constexpr std::size_t kClocks = 0x900, kClockProgramming = 0x7800, kCurveEquations = 16;
constexpr std::size_t variable_at(std::size_t index) { return kVfe + 14 + 29 * index; }
constexpr std::size_t term_at(std::size_t index) { return equation_at(kCurveEquations) + 5 * index; }
constexpr std::size_t programming_at(std::size_t row) { return kClockProgramming + 8 + 23 * row; }
inline void variable(Bytes& image, std::size_t index, std::uint8_t kind, float low, float high, std::uint8_t a = 0,
                     std::uint8_t b = 0) {
    const std::size_t at = variable_at(index);
    image[at] = kind, image[at + 9] = a, image[at + 10] = b;
    put_f32(image, at + 1, low);
    put_f32(image, at + 5, high);
}
inline Bytes core_curve_bios(float maximum = 105, float difference = FLT_MAX, bool followers = false) {
    struct Row { std::uint8_t entry; std::uint16_t name; };
    const std::vector<Row> rows = followers ? std::vector<Row>{{0, 0x43}, {2, 0x84}, {4, 0x182}, {3, 0xC5}}
                                            : std::vector<Row>{{0, 0x43}};
    Bytes clocks = header(13 + 15 * rows.size(), {0x50, 13, 15, static_cast<std::uint8_t>(rows.size())});
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const std::size_t at = 13 + 15 * i;
        clocks[at] = 2, clocks[at + 1] = clocks[at + 2] = rows[i].entry;
        put16(clocks, at + 9, rows[i].name);
    }
    const std::vector<unsigned> roots = followers ? std::vector<unsigned>{5, 8, 9, 12, 15} : std::vector<unsigned>{5, 8};
    Bytes programming = header(8 + 23 * roots.size(), {0x50, 8, 23, static_cast<std::uint8_t>(roots.size())});
    for (std::size_t row = 0; row < roots.size(); ++row) {
        programming[8 + 23 * row] = roots[row] == 15 ? 3 : 1;
        put16(programming, 8 + 23 * row + 3, roots[row]);
    }
    Bytes image = voltage_rom(kCurveEquations - 5, 16)
                      .add(kPointersC + 0x08, 4, kClocks, clocks)
                      .add(kPointersC + 0x0C, 4, kClockProgramming, programming)
                      .bytes();
    const auto compare = [&](std::size_t index, std::uint8_t of, float with, std::uint8_t yes, std::uint8_t no) {
        const std::size_t at = equation_at(index);
        image[at] = 3, image[at + 1] = of, image[at + 17] = 2, image[at + 23] = 1;
        put_f32(image, at + 11, with);
        image[at + 15] = yes, image[at + 16] = no, image[at + 19] = image[at + 20] = 0;
    };
    // One variable from term first, then three coefficients.
    const auto falling = [&](std::size_t index, std::uint8_t of, std::uint8_t first) {
        image[equation_at(index)] = 7;
        put_f32(image, equation_at(index) + 7, 3500);
        put32(image, equation_at(index) + 11, 1u << 16 | first);
        image[equation_at(index) + 23] = 1;
        const float terms[] = {0, 3000, -1.5f, 0};
        for (std::size_t i = 0; i < 4; ++i) {
            image[term_at(first + i)] = i ? 1 : 2;
            put_f32(image, term_at(first + i) + 1, terms[i]);
        }
        image[term_at(first) + 1] = of;
    };
    const auto constant = [&](std::size_t index, float value, std::uint8_t next) {
        image[equation_at(index)] = 1;
        for (const std::size_t delta : {3, 7, 11}) put_f32(image, equation_at(index) + delta, value);
        if (next) image[equation_at(index) + 2] = next, image[equation_at(index) + 24] = 0;
        image[equation_at(index) + 23] = 1;
    };
    variable(image, 0, 2, 0, 2000000);  // the voltage
    variable(image, 1, 3, -5, maximum);
    variable(image, 2, 3, -5, 105);
    variable(image, 3, 6, 0, difference, 1, 5);
    variable(image, 4, 9, -1, -1);
    variable(image, 5, 5, -FLT_MAX, FLT_MAX, 2, 4);
    compare(5, 3, 1, 7, 6);
    compare(8, 1, 101, 2, 2);
    falling(6, 1, 8);
    constant(7, -30, 6);
    if (!followers) return image;
    variable(image, 6, 3, -5, 105);
    variable(image, 7, 6, 0, FLT_MAX, 6, 5);
    compare(9, 7, 1, 11, 10);
    falling(10, 6, 12);
    constant(11, -20, 10);
    compare(12, 6, 30, 14, 13);
    falling(13, 6, 16);
    constant(14, 2000, 0);
    falling(15, 6, 20);
    return image;
}

// An RTX 20 BIOS: no object directory, clock tables of version 0x35 and a core clock in three steps of its
// equation graph. Equation 0 decides by the voltage between a constant, 1, and the smaller (2) of a constant, 3,
// and the sum 4 to 9. 5 and 9 follow the temperature, variable 1: 9 takes clock away below 35 degrees. 7 and 8
// follow its product with the speedo, variable 3, and with the voltage, variable 4. Equation 10 is the voltage
// the memory needs, which reads the same temperature, and 11 a voltage limit.
inline constexpr std::size_t kTuringEquations = 12, kTuringVariables = 6;
constexpr std::size_t turing_variable_at(std::size_t index) { return kVfe + 9 + 25 * index; }
constexpr std::size_t turing_equation_at(std::size_t index) {
    return turing_variable_at(kTuringVariables) + 24 * index;
}
constexpr std::size_t turing_program_at(std::size_t row) { return kClockProgramming + 10 + (13 + 6 + 1 + 2) * row; }
inline constexpr std::size_t kTuringRail = 0x980;
struct Quadratic {
    std::uint8_t variable, next;
    float low, high, coefficients[3];
    std::uint8_t output = 1;
};
inline void quadratic(Bytes& image, std::size_t index, const Quadratic& one) {
    const std::size_t at = turing_equation_at(index);
    image[at] = 1, image[at + 1] = one.variable, image[at + 2] = one.next, image[at + 23] = one.output;
    put_f32(image, at + 3, one.low);
    put_f32(image, at + 7, one.high);
    for (std::size_t i = 0; i < 3; ++i) put_f32(image, at + 11 + 4 * i, one.coefficients[i]);
}
inline Bytes turing_bios() {
    Bytes clocks = header(9 + 11 * 4, {0x35, 9, 11, 4, 3});
    const std::uint8_t rows[][3] = {{1, 0, 0}, {2, 2, 2}, {1, 1, 1}, {2, 2, 2}};  // core, crossbar, memory, SYS
    for (std::size_t i = 0; i < 4; ++i) std::copy(rows[i], rows[i] + 3, clocks.begin() + static_cast<std::ptrdiff_t>(9 + 11 * i));
    Bytes programs = header(10 + 22 * 3, {0x35, 10, 13, 3, 3, 2, 1, 1, 2, 1});
    const std::uint8_t entries[][8] = {  // kind, two shares of the core clock, equation
        {0xA0, 1, 0x60, 0, 3, 0x64, 0, 0}, {1, 1, 2, 0, 0xFF, 0, 0, 10}, {2, 0xFF, 0, 0, 0xFF, 0, 0, 0xFF}};
    for (std::size_t i = 0; i < 3; ++i) {
        const std::size_t at = 10 + 22 * i;
        programs[at] = entries[i][0];
        std::copy(entries[i] + 1, entries[i] + 8, programs.begin() + static_cast<std::ptrdiff_t>(at + 13));
        programs[at + 20] = programs[at + 21] = 0xFF;
    }
    Bytes rail = header(5 + 14, {0x10, 5, 14, 1, 0});
    const std::uint8_t selectors[] = {11, 11, 11, 0, 11, 11, 0xFF, 1, 0x10, 6};
    std::copy(std::begin(selectors), std::end(selectors), rail.begin() + 9);
    const Bytes vfe = header(9 + 25 * kTuringVariables + 24 * kTuringEquations,
                             {0x30, 9, 25, kTuringVariables, 24, kTuringEquations, 200});
    Bytes image = Rom().add(kPointersC + 0x08, 0, kClocks, clocks)
                      .add(kPointersC + 0x0C, 0, kClockProgramming, programs)
                      .add(kPointersP + 0x68, 0, kTuringRail, rail)
                      .add(kPointersP + 0x20, 0, kVfe, vfe)
                      .bytes();
    image[0x2000 + 0x700 + 20] = 0x70;  // what follows the EFI image is no signed metadata
    const auto variable = [&](std::size_t index, std::uint8_t kind, float low, float high, std::uint8_t a = 0, std::uint8_t b = 0) {
        const std::size_t at = turing_variable_at(index);
        image[at] = kind, image[at + 9] = a, image[at + 10] = b;
        put_f32(image, at + 1, low);
        put_f32(image, at + 5, high);
    };
    variable(0, 4, 1900, 2400);
    variable(1, 3, 0, 105);
    variable(2, 2, 450000, 1243750);
    variable(3, 5, -FLT_MAX, FLT_MAX, 0, 1);
    variable(4, 5, -FLT_MAX, FLT_MAX, 1, 2);
    variable(5, 3, 0, 105);
    const auto choice = [&](std::size_t index, std::uint8_t kind, std::uint8_t of) {
        const std::size_t at = turing_equation_at(index);
        image[at] = kind, image[at + 1] = of, image[at + 2] = 0xFF, image[at + 23] = 1;
        put_f32(image, at + 3, -FLT_MAX);
        put_f32(image, at + 7, FLT_MAX);
        return at + 11;
    };
    const std::size_t compared = choice(0, 3, 2);
    put_f32(image, compared, 500000);
    image[compared + 4] = 2, image[compared + 5] = 1, image[compared + 6] = 1;
    const std::size_t smaller = choice(2, 2, 0);
    image[smaller] = 3, image[smaller + 1] = 4;
    quadratic(image, 1, {0, 0xFF, 405, 405, {405, 0, 0}});
    quadratic(image, 3, {0, 0xFF, -FLT_MAX, FLT_MAX, {2100, 0, 0}});
    quadratic(image, 4, {0, 5, -FLT_MAX, FLT_MAX, {-9000, 1.25f, 0}});
    quadratic(image, 5, {1, 6, -FLT_MAX, FLT_MAX, {0, 7.125f, 0.0009765625f}});
    quadratic(image, 6, {2, 7, -FLT_MAX, FLT_MAX, {0, 0.0078125f, 0}});
    quadratic(image, 7, {3, 8, -FLT_MAX, FLT_MAX, {0, -0.001953125f, 0}});
    quadratic(image, 8, {4, 9, -FLT_MAX, FLT_MAX, {3, -0.00000762939453125f, 0}});
    quadratic(image, 9, {1, 0xFF, -60, 0, {-60, 1.7142857f, 0}});
    quadratic(image, 10, {1, 0xFF, 0, 75000, {50000, -714.2857f, 0}, 2});
    quadratic(image, 11, {5, 0xFF, 1068750, 1068750, {1068750, 0, 0}, 2});
    return image;
}

// Two channels with their own curves, and one curve (policy 4) for both.
inline Rom fan_rom(Rom base = {}) {
    Bytes cooler = header(9 + 26 * 4, {0x10, 9, 26, 4, 0, 1, 0xFF, 0xFF});
    Bytes policy = header(4 + 51 * 11, {0x20, 4, 51, 11}), mapping = header(4 + 5 * 4, {0x10, 4, 5, 4});
    Bytes control = header(4 + 13 * 4, {0x10, 4, 13, 4}), speed = header(4 + 6 * 4, {0x10, 4, 6, 4});
    for (std::uint8_t i = 0; i < 2; ++i) {
        const std::size_t c = 9 + 26 * i, m = 4 + 5 * i, l = 4 + 13 * i, s = 4 + 6 * i;
        cooler[c] = mapping[m] = control[l] = speed[s] = 1;
        cooler[c + 2] = 30, cooler[c + 3] = 100;
        put16(cooler, c + 11, 27000);
        put16(cooler, c + 14, 1000);
        put16(cooler, c + 16, 3000);
        mapping[m + 1] = control[l + 2] = speed[s + 1] = i;
        control[l + 5] = static_cast<std::uint8_t>(0x30 | 1 << i);
        put16(speed, s + 2, 1500);
    }
    for (const std::size_t i : {0, 1, 4}) {
        const std::size_t p = 4 + 51 * i;
        policy[p] = 1, policy[p + 1] = i < 4;
        policy[p + 14] = 30, policy[p + 15] = 70, policy[p + 16] = 100;
        for (unsigned j = 0; j < 3; ++j) {
            put16(policy, p + 18 + 4 * j, (40 + 20 * j) * 32);
            put16(policy, p + 20 + 4 * j, 1000 + 1000 * j);
        }
        put16(policy, p + 30, 30 * 32);
        put16(policy, p + 32, 35 * 32);
        policy[p + 50] = i < 4 ? 0x16 : 0x06;
    }
    return base
        .add(kPointersP + 0x58, 0x1D, 0x4400, cooler)
        .add(kPointersP + 0x5C, 0x1E, 0x4500, policy)
        .add(kPointersP + 0x64, 0x20, 0x4800, mapping)
        .add(kPointersP + 0xDC, 0x80, 0x4900, control)
        .add(kPointersP + 0xE0, 0x83, 0x4A00, speed);
}
// The same with GPIO pins for the first three channels, the third of them prepared but switched off.
inline Bytes spare_fan_bios(Rom base = {}) {
    Bytes image = fan_rom(base).bytes();
    put16(image, 0x36, 0xA00);
    put32(image, 0xA06, 0x4EDCBDCB);
    put16(image, 0xA0A, 0xA40);
    std::copy_n(image.begin() + 0x4504 + 51 * 4, 51, image.begin() + 0x4504 + 51 * 5);  // one more shared curve
    const Bytes gpio = header(6, {0x41, 6, 6, 5});
    std::copy(gpio.begin(), gpio.end(), image.begin() + 0xA40);
    for (std::uint8_t i = 0; i < 3; ++i) {
        const std::size_t c = 0x4409 + 26 * i;
        if (i == 2) {
            std::copy_n(image.begin() + 0x4409 + 26, 26, image.begin() + 0x4409 + 52);
            image[c] = 0;
            for (const auto& [table, size] : {std::pair{0x4504, 51}, {0x4804, 5}, {0x4904, 13}, {0x4A04, 6}})
                std::copy_n(image.begin() + table + size, size, image.begin() + table + 2 * size);
            image[0x4804 + 10] = image[0x4904 + 26] = 0;
            image[0x4804 + 11] = image[0x4904 + 28] = image[0x4A04 + 13] = 2;
            image[0x4904 + 31] = 0x34;
        }
        image[0x4804 + 5 * i + 3] = image[0x4904 + 13 * i + 3] = 1;  // the ranges of the mapping and the control
        image[c + 4] = static_cast<std::uint8_t>(9 + i);
        image[c + 10] = static_cast<std::uint8_t>(61 + i);
        for (const std::size_t j : {0, 1}) {
            image[0xA46 + 5 * (2 * i + j)] = static_cast<std::uint8_t>(2 * i + j);
            image[0xA47 + 5 * (2 * i + j)] = image[c + (j ? 10 : 4)];
        }
    }
    return image;
}

}  // namespace druta::ui::overrides::fixture
