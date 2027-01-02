/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Voltage rails of boards whose register layout belongs to the board, not to one chip: EVGA Classified and
 * K|NGP|N, Galax HOF, MSI Lightning, ASUS ROG and GT200 cards, and RTX 50 boards with an MPS MP29816. Every rail is a small table entry; one engine
 * does all writes. See docs/reference/i2c-controllers.md for the registers. */
#include "i2c_driver.h"
#include <drutacore/drutacore.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <cstdio>

namespace druta::ui {
namespace {
using Mv = std::optional<double>;
using State = std::vector<uint32_t>; // the raw register values that decide one rail
struct Step { uint8_t addr, reg; std::vector<uint8_t> bytes; State after; int page = -1; }; // page: of an MP29816
struct Rail {
    std::string key, label;
    double step = 1, low = 0, high = 0, xoc_low = 0, xoc_high = 0;
    double step_below = 0;    // the step below zero, where it is a coarser one
    bool offset = false;      // the value is added to the board's own voltage
    int gpu_rail = -1;        // the GPU steers this rail as long as decode() has no value
    std::function<bool(State&)> capture;
    std::function<Mv(const State&)> decode;                              // no value: GPU or board default
    std::function<std::optional<State>(double, const State&)> encode;    // rounds down
    std::function<State(const State&)> release;                          // automatic or zero; may be absent
    std::function<std::vector<Step>(const State&, const State&)> steps;
    std::function<Mv()> present;                                         // the voltage without a request
    bool measured = false;                                               // present() is a real output reading
    std::function<double(const State&)> floor;                           // replaces the GPU limit as the starting point
    std::function<std::pair<double, double>()> reach;                    // what the register can still express
    std::function<std::string()> blocked;                                // why writes are impossible, or empty
    std::vector<std::pair<std::string, double>> choices;
    std::string unit = "mV", detail;
    bool setting = false;                                                // not a voltage: one write, no voltage checks
    std::function<std::string()> unread;                                 // why the rail may not be readable now, or empty
    std::string xoc_only;                                                // why a value outside low..high needs XOC
};
struct Sensor { std::string key, label; double step; std::function<Mv()> read; std::function<std::string()> missing; };
constexpr double highest_mv = 2000, step_up_mv = 25, vout_margin_mv = 12.5, offset_margin_mv = 50;
constexpr uint32_t evga = 0x3842, galax = 0x1b4c, msi = 0x1462, asus = 0x1043, nvidia = 0x10de;

int down(double value, double step) { return static_cast<int>(std::floor(value / step + 1e-9)); }
std::string text(double mv) { char out[32]; std::snprintf(out, sizeof(out), "%.2f mV", mv); return out; }
// The most the GPU can ask for without raised limits, for cards whose driver reports no rail limit.
double generation_ceiling(uint32_t arch) {
    switch (arch) {
    case DC_ARCH_FERMI: return 1213;
    case DC_ARCH_KEPLER: return 1212.5;
    case DC_ARCH_MAXWELL: return 1281.25;
    case 7: return 1100;
    default: return 1093.75;
    }
}
double core_maximum(uint32_t arch) { return arch >= DC_ARCH_FERMI && arch <= DC_ARCH_MAXWELL ? 1300 : 1200; }

struct Change { size_t rail; std::optional<double> value; State before, target; }; // no value: the board's own setting
}
struct BoardVoltagePlanState { std::vector<Change> changes; };
struct BoardVoltageReceiptState { std::vector<Change> done; };
namespace {
class Board final : public ControllerDriver {
    ControllerIo& io; I2cRoute route; I2cFamily family;
    std::string name;
    uint32_t arch = 0;
    std::function<bool()> identity;
    std::vector<Rail> rails;
    std::vector<Sensor> sensors;
    struct Slot { std::optional<State> initial; std::vector<State> permitted, whole; Mv shown, base, start; }; // whole: permitted, and not halfway through a change; base: measured without the offset
    std::vector<Slot> slots;
    bool recovery = false, checked = false;
    std::map<unsigned, double> limits; // the driver's last answers, for a read that fails once
    std::string refused; // the last write the chip acknowledged but did not take

    // ---- bus ----
    bool bytes(uint8_t addr, uint8_t reg, size_t count, std::vector<uint8_t>& out) {
        for (int i = 0; i < 2; ++i) if (io.read_bytes({route.port, addr}, reg, count, out) && out.size() == count) return true;
        return false;
    }
    bool byte(uint8_t addr, uint8_t reg, uint32_t& value) {
        std::vector<uint8_t> b; if (!bytes(addr, reg, 1, b)) return false;
        value = b[0]; return true;
    }
    bool word(uint8_t addr, uint8_t reg, uint32_t& value) {
        std::vector<uint8_t> b; if (!bytes(addr, reg, 2, b)) return false;
        value = b[0] | uint32_t(b[1]) << 8; return true;
    }
    bool index(uint8_t reg, uint32_t& value) {
        uint8_t b = 0;
        for (int i = 0; i < 2; ++i) if (io.read_indexed({route.port, 0x46}, reg, b)) { value = b; return true; }
        return false;
    }
    bool id(uint8_t addr, uint8_t reg, uint32_t expected) { uint32_t v = 0; return byte(addr, reg, v) && v == expected; }
    bool paged(uint8_t page, uint8_t reg, uint32_t& value) {
        std::vector<uint8_t> b;
        for (int i = 0; i < 2; ++i) if (io.read_paged(route, page, reg, 2, b) && b.size() == 2) { value = b[0] | uint32_t(b[1]) << 8; return true; }
        return false;
    }
    bool send(const Step& step) {
        return step.page < 0 ? io.write_bytes(family, {route.port, step.addr}, step.reg, step.bytes) : io.write_paged(route, uint8_t(step.page), step.reg, step.bytes);
    }
    uint32_t vendor() const { return io.subsystem() & 0xffff; }
    uint32_t board() const { return io.subsystem() >> 16; }

    // ---- rail building blocks ----
    static std::vector<Step> one_byte(uint8_t addr, uint8_t reg, const State& to) { return {{addr, reg, {uint8_t(to[0])}, to}}; }
    // Two registers that form one value. Between the two writes the rail sees a mixture, so the order is
    // the one whose mixture stays closest to the old and new value. No value (automatic) is harmless.
    static std::vector<Step> two_bytes(uint8_t addr, uint8_t reg0, uint8_t reg1, const State& from, const State& to,
        const std::function<Mv(const State&)>& decode) {
        const auto a = decode(from), b = decode(to);
        const double low = std::min(a.value_or(b.value_or(0)), b.value_or(a.value_or(0)));
        const double high = std::max(a.value_or(b.value_or(0)), b.value_or(a.value_or(0)));
        const auto distance = [&](const State& s) { const auto v = decode(s); return !v ? 0.0 : *v < low ? low - *v : *v > high ? *v - high : 0.0; };
        const State first0{to[0], from[1]}, first1{from[0], to[1]};
        const double d0 = distance(first0), d1 = distance(first1);
        const bool zero_first = d0 != d1 ? d0 < d1 : decode(first0).value_or(0) <= decode(first1).value_or(0);
        const Step w0{addr, reg0, {uint8_t(to[0])}, zero_first ? first0 : to}, w1{addr, reg1, {uint8_t(to[1])}, zero_first ? to : first1};
        std::vector<Step> out;
        if (zero_first) { if (from[0] != to[0]) out.push_back(w0); if (from[1] != to[1]) out.push_back(w1); }
        else { if (from[1] != to[1]) out.push_back(w1); if (from[0] != to[0]) out.push_back(w0); }
        return out;
    }
    // A byte-wide offset or level in one register.
    Rail byte_rail(uint8_t addr, uint8_t reg, std::function<Mv(uint32_t)> decode, std::function<uint32_t(double)> encode, uint32_t zero) {
        Rail r;
        r.capture = [=](State& s) { s.assign(1, 0); return byte(addr, reg, s[0]); };
        r.decode = [=](const State& s) { return decode(s[0]); };
        r.encode = [=](double mv, const State&) { return std::optional<State>(State{encode(mv)}); };
        r.release = [=](const State&) { return State{zero}; };
        r.steps = [=](const State&, const State& to) { return one_byte(addr, reg, to); };
        return r;
    }
    static Rail& ranges(Rail& r, const char* key, const char* label, double step, double low, double high, double xoc_low, double xoc_high) {
        // A core or memory voltage above 2 V is a typing error, whatever the controller can do.
        if (!r.offset) { high = std::min(high, highest_mv); xoc_high = std::min(xoc_high, highest_mv); }
        r.key = key; r.label = label; r.step = step; r.low = low; r.high = high; r.xoc_low = xoc_low; r.xoc_high = xoc_high; return r;
    }
    Mv ir_vout() {
        uint32_t a, b; if (!byte(0x08, 0x9a, a) || !byte(0x08, 0x9b, b)) return {};
        const double mv = ((a << 8) | b) * 1000.0 / 2048;
        return mv > 300 && mv < 2500 ? Mv(mv) : Mv{};
    }

    Mv ir_memory_vout() {
        uint32_t v; if (!byte(0x08, 0x9c, v)) return {};
        const double mv = v * 1000.0 / 64;
        return mv >= 800 && mv <= 2500 ? Mv(mv) : Mv{};
    }
    Mv chl_vout() {
        uint32_t w; if (!word(0x46, 0x8b, w)) return {}; // LINEAR11 volts
        int mantissa = w & 0x7ff, exponent = w >> 11;
        if (mantissa & 0x400) mantissa -= 0x800;
        if (exponent & 0x10) exponent -= 0x20;
        const double mv = std::ldexp(mantissa, exponent) * 1000;
        return mv >= 500 && mv <= 2000 ? Mv(mv) : Mv{};
    }
    Mv mps_vout(uint8_t addr) { uint32_t w; return word(addr, 0x8b, w) && w > 300 && w < 2500 ? Mv(w) : Mv{}; }

    // CHL8318 core rail. Its state is {override on, nine-bit VID}, read back through the index registers.
    bool chl_core(uint8_t flags, uint32_t on_mask, double xoc_high) {
        uint32_t v;
        if (!chl_vout() || !index(0x69, v) || !index(0x6a, v)) return false; // plain read first, then the index
        Rail r; r.gpu_rail = 0; r.measured = true;
        ranges(r, "core", "Core voltage (NVVDD)", 6.25, 800, core_maximum(arch), 800, xoc_high);
        r.capture = [=](State& s) {
            uint32_t a, b; if (!index(0x69, a) || !index(0x6a, b)) return false;
            const bool on = (b & on_mask) == on_mask;
            s = {on, on ? a << 1 | b >> 7 : 0}; return true;
        };
        r.decode = [](const State& s) { return s[0] ? Mv((s[1] + 1) * 6.25) : Mv{}; };
        r.encode = [](double mv, const State&) -> std::optional<State> {
            const int code = down(mv, 6.25) - 1; if (code < 1 || code > 511) return {};
            return State{1, uint32_t(code)};
        };
        r.release = [](const State&) { return State{0, 0}; };
        r.steps = [=](const State&, const State& to) -> std::vector<Step> {
            if (!to[0]) return {{0x46, 0xd2, {0x20, 0}, to}};
            return {{0x46, 0xd2, {uint8_t(flags | to[1] >> 8), uint8_t(to[1])}, to}};
        };
        r.present = [this] { return chl_vout(); };
        rails.push_back(std::move(r)); return true;
    }
    // MPS controller: {VOUT_COMMAND, VOUT_MAX, 0x2A, 0xE1}, 6.25 mV per code.
    using Writes = std::vector<std::pair<int, uint32_t>>;
    static std::vector<Step> mps_steps(uint8_t addr, State now, const Writes& writes) {
        constexpr uint8_t regs[]{0x21, 0x24, 0x2a, 0xe1};
        std::vector<Step> out;
        for (const auto& [slot, value] : writes) {
            if (now[slot] == value) continue;
            now[slot] = value; out.push_back({addr, regs[slot], {uint8_t(value), uint8_t(value >> 8)}, now});
        }
        return out;
    }
    // The limit rises before the command and falls after it.
    static void mps_command(Writes& writes, const State& now, const State& to) {
        if ((to[0] & 0x1ff) > (now[1] & 0x1ff)) { writes.push_back({1, to[1]}); writes.push_back({0, to[0]}); }
        else { writes.push_back({0, to[0]}); writes.push_back({1, to[1]}); }
    }
    Rail mps_rail(uint8_t addr) {
        Rail r; r.measured = true; r.step = 6.25;
        r.capture = [=](State& s) {
            s.assign(4, 0); return word(addr, 0x21, s[0]) && word(addr, 0x24, s[1]) && word(addr, 0x2a, s[2]) && word(addr, 0xe1, s[3]);
        };
        r.present = [=] { return mps_vout(addr); };
        return r;
    }

    // ---- boards ----
    // EVGA's current outputs on the memory and PCIe rails: signed steps in a two-byte word.
    Rail evga_dac(uint8_t addr, double base, double gain) {
        Rail r;
        r.capture = [=](State& s) { s.assign(1, 0); return word(addr, 0x01, s[0]); };
        const auto decode = [](uint32_t w) { const int lo = w & 0x7f, hi = w >> 8 & 0x7f; return lo <= 0x40 ? lo + hi : 64 - lo; };
        r.decode = [=](const State& s) { return Mv(base + gain * decode(s[0])); };
        r.encode = [=](double mv, const State&) -> std::optional<State> {
            const int n = down(mv - base, gain); if (n < 0 || n > 126) return {};
            return State{n <= 63 ? uint32_t(n) : 63u | uint32_t(n - 63) << 8};
        };
        r.release = [](const State&) { return State{0}; };
        r.steps = [=](const State&, const State& to) { return std::vector<Step>{{addr, 0x01, {uint8_t(to[0]), uint8_t(to[0] >> 8)}, to}}; };
        return r;
    }
    void evga_pex(uint8_t addr, const char* key, const char* label, double base, double gain, int count) {
        auto r = evga_dac(addr, base, gain); const double top = base + gain * count;
        ranges(r, key, label, gain, base, top, base, top);
        for (int n = 0; n <= count; ++n) r.choices.emplace_back(text(base + gain * n), base + gain * n);
        rails.push_back(std::move(r));
    }
    void evga_memory(uint8_t addr, double base) {
        auto r = evga_dac(addr, base, 10); ranges(r, "memory", "Memory voltage (FBVDD)", 10, base, base + 100, base, base + 200);
        rails.push_back(std::move(r));
    }
    void evga_ir_core(bool type6) {
        uint32_t mode = 0; if (!byte(0x08, 0x1c, mode)) return; // the scale must be known
        const double step = !type6 && (mode >> 5 & 3) == 2 ? 5 : 6.25;
        Rail r; r.gpu_rail = 0; r.measured = true;
        ranges(r, "core", "Core voltage (NVVDD)", step, 800, 1300, 800, type6 ? 1850 : 1650);
        r.capture = [this](State& s) { s.assign(2, 0); return byte(0x08, 0x79, s[0]) && byte(0x08, 0x7a, s[1]); };
        const auto decode = [=](const State& s) { const int vid = s[0] >> 7 | s[1] << 1; return vid ? Mv((vid + 1) * step) : Mv{}; };
        r.decode = decode;
        r.encode = [=](double mv, const State& now) -> std::optional<State> {
            const int vid = down(mv, step) - 1; if (vid < 1 || vid > 511) return {};
            return State{(now[0] & 0x7f) | (uint32_t(vid) & 1) << 7, uint32_t(vid) >> 1};
        };
        r.release = [](const State& now) { return State{now[0] & 0x7f, 0}; };
        r.steps = [=](const State& from, const State& to) { return two_bytes(0x08, 0x79, 0x7a, from, to, decode); };
        r.present = [this] { return ir_vout(); };
        rails.push_back(std::move(r));
    }
    void evga_type6_memory_pex() {
        Rail m; ranges(m, "memory", "Memory voltage (FBVDD)", 5, 1500, 1700, 1500, 2100); m.measured = true;
        m.capture = [this](State& s) { s.assign(2, 0); return byte(0x0a, 0x8d, s[0]) && byte(0x0a, 0x6a, s[1]); };
        const auto decode = [](const State& s) -> Mv {
            const int code = (s[0] & 0x80 ? -int(s[0] & 0x7f) : int(s[0])) + int(s[1]);
            if (!code) return {};
            return 245 + 5.0 * ((11468 * (code + 49) / 1000 + 5) / 10 - 49);
        };
        m.decode = decode;
        m.encode = [=](double mv, const State&) -> std::optional<State> {
            const int n = down(mv - 245, 5); if (n < 251 || n > 371) return {};
            int code = (100000 * (n + 49) / 11468 + 5) / 10 - 49;
            const auto state = [](int c) { return c <= 255 ? State{0, uint32_t(c)} : State{uint32_t(c - 255), 255}; };
            while (code > 1 && *decode(state(code)) > mv + 1e-6) --code;
            return state(code);
        };
        m.release = [](const State&) { return State{0, 0}; };
        m.steps = [=](const State& from, const State& to) { return two_bytes(0x0a, 0x8d, 0x6a, from, to, decode); };
        m.present = [this]() -> Mv { uint32_t v; return byte(0x0a, 0x9a, v) && v ? Mv(v * 1000.0 / 128) : Mv{}; };
        rails.push_back(std::move(m));

        static constexpr int plain[]{1004, 1040, 1076, 1113, 1149, 1185, 1220, 1250, 1275, 1291, 1303};
        static constexpr int kingpin[]{1042, 1078, 1117, 1153, 1192, 1227, 1262, 1291, 1314, 1330, 1341};
        const int* table = board() == 0x5998 || board() == 0x5997 ? kingpin : plain;
        Rail p = byte_rail(0x31, 0x01, [=](uint32_t v) { return Mv(table[v & 0x80 ? 10 : v & 0x40 ? 0 : std::min(v, 10u)]); },
            [=](double mv) { uint32_t n = 0; while (n < 10 && table[n + 1] <= mv + 1e-6) ++n; return n; }, 0);
        p.release = {};
        // The top bit is a separate range: both of its bare values are written before the new level.
        p.steps = [](const State& from, const State& to) {
            std::vector<Step> out;
            if ((from[0] ^ to[0]) & 0x80) for (const uint32_t v : {from[0] & 0x80, to[0] & 0x80}) out.push_back({0x31, 0x01, {uint8_t(v)}, {v}});
            out.push_back({0x31, 0x01, {uint8_t(to[0])}, to}); return out;
        };
        ranges(p, "pex", "PCIe voltage (PEXVDD)", 1, table[0], table[10], table[0], table[10]);
        for (int n = 0; n <= 10; ++n) p.choices.emplace_back(text(table[n]), table[n]);
        rails.push_back(std::move(p));
    }
    bool build_evga() {
        if (vendor() != evga || arch < DC_ARCH_FERMI || arch > DC_ARCH_MAXWELL) return false;
        uint32_t v = 0;
        if (route.addr7 == 0x46) {
            if (!chl_core(0x30, 0x40, 1650)) return false;
            name = "EVGA Classified (CHL8318)";
            uint32_t chip = 0;
            const bool type4 = io.device() == 0x100a && (board() == 0x3888 || board() == 0x2888);
            if (!type4 && !index(0x38, chip)) return false;
            identity = [this] { return chl_vout().has_value(); };
            // An unknown chip revision keeps its core rail; the other rails' addresses depend on the revision.
            if (type4) { evga_memory(0x32, 1700); evga_pex(0x31, "pex", "PCIe voltage (PEXVDD)", 1050, 35, 6); }
            else if (chip == 0x6f) { evga_memory(0x32, 1600); evga_pex(0x31, "pex", "PCIe voltage (PEXVDD)", 1050, 64, 3); }
            else if (chip == 0x52) {
                evga_memory(0x33, 1600); evga_pex(0x31, "pex", "PCIe voltage 1 (PEXVDD)", 1055, 32, 5);
                evga_pex(0x32, "pex2", "PCIe voltage 2 (PEXVDD)", 1055, 32, 5);
            }
            return true;
        }
        if (route.addr7 != 0x08 || !byte(0x08, 0x75, v) || (v != 0x91 && v != 0x8b)) return false;
        name = "EVGA Classified (IR35xx)";
        const uint32_t chip = v; identity = [=] { return id(0x08, 0x75, chip); };
        evga_ir_core(v == 0x91);
        // The memory controller's address tells the two board layouts apart; one missed answer must not.
        const auto at_33 = [&] { for (int n = 0; n < 3; ++n) if (byte(0x33, 0x01, v)) return true; return false; };
        if (v == 0x91) evga_type6_memory_pex();
        else if (at_33()) { evga_memory(0x33, 1600); evga_pex(0x31, "pex", "PCIe voltage (PEXVDD)", 1050, 35, 6); }
        else { evga_memory(0x32, 1600); evga_pex(0x31, "pex", "PCIe voltage (PEXVDD)", 1050, 64, 3); }
        return true;
    }
    // 5 mV per code. The code a board starts with differs between boards (a GTX 970 HOF starts at 0, Galax's GTX 980
    // tool assumes 10), so zero is the code found on the first read, before Druta has written anything.
    Rail step_offset(uint8_t addr, uint8_t reg, int top) {
        const auto zero = std::make_shared<std::optional<int>>();
        auto r = byte_rail(addr, reg, [=](uint32_t v) { return Mv(5.0 * (int(v) - zero->value_or(int(v)))); }, {}, 0);
        r.capture = [=](State& s) {
            s.assign(1, 0); if (!byte(addr, reg, s[0])) return false;
            if (*zero) return true;
            uint32_t again; if (!byte(addr, reg, again) || again != s[0]) return false;
            *zero = int(again); return true;
        };
        r.encode = [=](double mv, const State& now) {
            const int start = zero->value_or(int(now[0]));
            return std::optional<State>(State{uint32_t(std::clamp(down(mv, 5) + start, 0, std::max(top, start)))});
        };
        r.release = [=](const State& now) { return State{uint32_t(zero->value_or(int(now[0])))}; };
        r.reach = [=] { const int start = zero->value_or(0); return std::pair(-5.0 * start, 5.0 * std::max(top - start, 0)); };
        r.offset = true; return r;
    }
    // A setting that is some bits of a register. The other bits have meanings of their own: they are read again
    // right before the write and go back unchanged.
    Rail bit_field(uint8_t addr, uint8_t reg, uint8_t mask, const char* key, const char* label, const char* unit, std::string detail,
        std::vector<std::pair<std::string, double>> choices, std::function<double(uint32_t)> decode, std::function<uint32_t(double)> encode) {
        Rail r; r.key = key; r.label = label; r.unit = unit; r.detail = std::move(detail); r.setting = true; r.step = 0;
        r.low = r.xoc_low = choices.front().second; r.high = r.xoc_high = choices.back().second; r.choices = std::move(choices);
        r.capture = [=](State& s) { s.assign(1, 0); if (!byte(addr, reg, s[0])) return false; s[0] &= mask; return true; };
        r.decode = [=](const State& s) { return Mv(decode(s[0])); };
        r.encode = [=](double value, const State&) { return std::optional<State>(State{encode(value) & mask}); };
        r.steps = [=](const State&, const State& to) -> std::vector<Step> {
            uint32_t a, b; if (!byte(addr, reg, a) || !byte(addr, reg, b) || a != b) return {};
            return {{addr, reg, {uint8_t((a & ~uint32_t(mask)) | to[0])}, to}};
        };
        return r;
    }

    void galax_ir_settings(bool protection) {
        std::vector<std::pair<std::string, double>> trims, frequencies;
        for (int n = -8; n <= 7; ++n) { char label[16]; std::snprintf(label, sizeof(label), n > 0 ? "+%d %%" : "%d %%", n * 5); trims.emplace_back(label, n * 5); }
        rails.push_back(bit_field(0x08, 0x73, 0xf0, "loadline", "Load line trim (NVVDD)", "%",
            "Changes how far the core voltage drops under load. Watch the measured core voltage while you change it.", std::move(trims),
            [](uint32_t v) { const int n = int(v >> 4); return 5.0 * (n < 8 ? n : n - 16); }, [](double value) { return uint32_t(int(std::lround(value / 5)) & 15) << 4; }));
        // A period of (8 + low three bits) << (next two bits), counted at 24 MHz. It gives all 21 frequencies of the tools.
        const auto khz = [](uint32_t code) { return 24000.0 / ((8 + (code & 7)) << (code >> 3 & 3)); };
        for (int code : {31, 30, 29, 28, 27, 26, 25, 24, 23, 22, 21, 20, 19, 18, 17, 15, 12, 10, 8, 7, 4}) {
            char label[24]; std::snprintf(label, sizeof(label), "%.1f kHz", khz(code)); frequencies.emplace_back(label, khz(code));
        }
        auto period = bit_field(0x08, 0x2b, 0x1f, "frequency", "Switching frequency (NVVDD)", "kHz",
            "How often each phase switches. Higher: less ripple, hotter power stages. Lower: the opposite.", std::move(frequencies),
            khz, [=](double value) { uint32_t best = 31; for (uint32_t c = 0; c < 32; ++c) if (std::abs(khz(c) - value) < std::abs(khz(best) - value)) best = c; return best; });
        period.low = 250; period.high = 1000; period.xoc_only = "Frequencies below 250 kHz or above 1000 kHz need XOC"; // a GTX 970 HOF runs at 1000
        rails.push_back(std::move(period));
        if (!protection) return;
        const auto guard = [&](uint8_t bit, const char* key, const char* label, const char* detail, const char* refusal) {
            auto r = bit_field(0x08, 0x7d, bit, key, label, "", detail, {{"Off", 0}, {"On", 1}},
                [](uint32_t v) { return v ? 1.0 : 0.0; }, [=](double value) { return value > 0.5 ? uint32_t(bit) : 0u; });
            r.low = 1; r.xoc_only = refusal; rails.push_back(std::move(r));
        };
        guard(0x04, "ovp", "Over-voltage protection (OVP)", "Off: the controller no longer shuts down when its output voltage is too high.", "Turning OVP off needs XOC");
        guard(0x20, "ocp", "Over-current protection (OCP)", "Off: the controller no longer shuts down when its current is too high.", "Turning OCP off needs XOC");
    }
    bool galax_mps(uint8_t addr, int gpu_rail, const char* key, const char* label) {
        auto r = mps_rail(addr); State s; const auto vout = mps_vout(addr);
        // The recorded limit must fit the 6.25 mV scale before that scale is used for a request.
        if (!vout || !r.capture(s) || (s[1] & 0x1ff) * 6.25 < *vout || (s[1] & 0x1ff) * 6.25 > 3200) return false;
        r.gpu_rail = gpu_rail;
        ranges(r, key, label, 6.25, 950, 1200, 950, gpu_rail == 0 && s[2] & 0x800 ? 3000 : 1600);
        r.decode = [](const State& x) { return x[2] & 0x1000 && x[3] & 0x10 ? Mv((x[0] & 0x1ff) * 6.25) : Mv{}; };
        r.encode = [](double mv, const State& now) {
            const uint32_t code = uint32_t(down(mv, 6.25)), limit = std::max(code, now[1] & 0x1ff);
            return std::optional<State>(State{(now[0] & ~0x1ffu) | code, (now[1] & ~0x1ffu) | limit, now[2] | 0x1000, now[3] | 0x10});
        };
        r.release = [](const State& now) { return State{now[0], now[1], now[2] & ~0x1000u, now[3] & ~0x10u}; };
        r.steps = [=](const State& now, const State& to) {
            Writes w; const Writes flags{{2, to[2]}, {3, to[3]}};
            if (!(to[3] & 0x10)) w = flags;
            mps_command(w, now, to);
            if (to[3] & 0x10) w.insert(w.end(), flags.begin(), flags.end());
            return mps_steps(addr, now, w);
        };
        rails.push_back(std::move(r)); return true;
    }
    // The memory controller of most Galax boards. One missed answer must not pass for its absence.
    bool galax_memory() {
        uint32_t v; bool there = false;
        for (int n = 0; n < 3 && !there; ++n) there = byte(0x30, 0x01, v);
        if (!there) return false;
        auto m = byte_rail(0x30, 0x01, [](uint32_t c) { return Mv(20.0 * c); }, [](double mv) { return uint32_t(std::clamp(down(mv, 20), 0, 20)); }, 0);
        m.offset = true; ranges(m, "memory", "Memory offset (FBVDD)", 20, 0, 100, 0, 400); rails.push_back(std::move(m));
        return true;
    }
    bool build_galax() {
        // The retail BIOS of the 780 Ti and 980 Ti HOF names NVIDIA as the maker, so there the chips must tell.
        const bool unnamed = vendor() == nvidia && arch <= DC_ARCH_MAXWELL;
        if ((vendor() != galax && !unnamed) || arch < DC_ARCH_KEPLER || arch > 7) return false;
        if (route.addr7 == 0x46) {
            if (arch != DC_ARCH_KEPLER || !chl_core(0x30, 0x40, 1650)) return false;
            name = "Galax HOF (CHL8318)"; identity = [this] { return chl_vout().has_value(); };
            // Other boards carry a CHL8318 too; the memory controller beside it marks this one.
            return galax_memory() || !unnamed;
        }
        if (route.addr7 == 0x21) {
            if (arch != 7 || !galax_mps(0x21, 0, "core", "Core voltage (NVVDD)")) return false;
            name = "Galax HOF (MPS)"; identity = [this] { return mps_vout(0x21).has_value(); };
            galax_mps(0x27, 1, "msvdd", "MSVDD voltage"); return true;
        }
        if (route.addr7 != 0x08 || arch < DC_ARCH_MAXWELL || !ir_vout()) return false;
        name = unnamed ? "Galax HOF layout (IR35xx; the BIOS names NVIDIA as the maker)" : "Galax HOF (IR35xx)"; identity = [this] { return ir_vout().has_value(); };
        const auto device = io.device();

        const bool gm204 = (device & 0xffc0) == 0x13c0;
        if (device == 0x1380 || gm204) {
            const int top = gm204 ? 210 : 170;
            auto r = step_offset(0x08, 0x6e, top); r.gpu_rail = 0; r.present = [this] { return ir_vout(); };
            ranges(r, "core", "Core offset (NVVDD)", 5, -50, 100, -50, 800); rails.push_back(std::move(r));
        } else {
            auto r = byte_rail(0x08, 0x7a, [](uint32_t v) { return v ? Mv(12.5 * v) : Mv{}; },
                [](double mv) { return uint32_t(std::clamp(down(mv, 12.5), 64, 184)); }, 0);
            r.gpu_rail = 0; r.measured = true; r.present = [this] { return ir_vout(); };
            ranges(r, "core", "Core voltage (NVVDD)", 12.5, 800, core_maximum(arch), 800, 2300); rails.push_back(std::move(r));
        }

        if (!galax_memory() && device != 0x17c8) {
            auto m = step_offset(0x08, 0x6f, 108); ranges(m, "memory", "Memory offset (FBVDD)", 5, -40, 100, -40, 400);
            rails.push_back(std::move(m));
        }
        if (arch <= 6) { 
            sensors.push_back({"memory", "", 1000.0 / 64, [this] { return ir_memory_vout(); }, [this]() -> std::string {
                uint32_t v; if (!byte(0x08, 0x9c, v)) return "No answer from register 0x9C";
                char shown[64]; std::snprintf(shown, sizeof(shown), "Register 0x9C holds 0x%02X, not a valid voltage", unsigned(v)); return shown;
            }});
            if (rails.back().key == "memory") rails.back().present = [this] { return ir_memory_vout(); };
            galax_ir_settings(device != 0x1380); // the GTX 750 Ti tool has no OVP and OCP switch
        }
        return true;
    }
    void msi_offset(uint8_t reg, const char* key, const char* label, double high, double xoc_high) {
        auto r = byte_rail(0x30, reg, [](uint32_t c) -> Mv {
            if (c <= 63) return 10.0 * c;
            if (c <= 80) return -50.0 * (c - 64);
            if (c < 128 || c > 208) return Mv{};
            return c < 192 ? 200.0 * (c - 128) : -400.0 * (c - 192);
        }, [](double mv) { return mv >= 0 ? uint32_t(std::min(down(mv, 10), 63)) : uint32_t(64 + std::min(-down(mv, 50), 16)); }, 0);
        r.offset = true; r.step_below = 50; ranges(r, key, label, 10, -100, high, -100, xoc_high);
        r.steps = [=](const State& from, const State& to) {
            std::vector<Step> out;
            if ((from[0] ^ to[0]) & 0x80 && from[0] && to[0]) out.push_back({0x30, reg, {0}, {0}}); // coarse range changes through zero
            out.push_back({0x30, reg, {uint8_t(to[0])}, to}); return out;
        };
        rails.push_back(std::move(r));
    }
    void msi_vid(uint8_t reg, uint8_t standard, const char* key, const char* label, double low, double high, double xoc_high) {
        auto r = byte_rail(0x08, reg, [](uint32_t v) { return v ? Mv(306.25 + 6.25 * v) : Mv{}; },
            [](double mv) { return uint32_t(std::clamp(down(mv - 306.25, 6.25), 1, 255)); }, 0);
        r.present = [=]() -> Mv { uint32_t v; return byte(0x08, standard, v) && v ? Mv(306.25 + 6.25 * v) : Mv{}; };
        ranges(r, key, label, 6.25, low, high, low, xoc_high); rails.push_back(std::move(r));
    }
    bool build_chl8318() {
        // EVGA and Galax boards have their own entry with the rest of their rails.
        if (route.addr7 != 0x46 || vendor() == evga || vendor() == galax || arch < DC_ARCH_FERMI || arch > DC_ARCH_MAXWELL) return false;
        if (!chl_core(0x38, 0x60, 2000)) return false;
        name = "CHL8318"; identity = [this] { return chl_vout().has_value(); };
        if (vendor() != msi || arch != DC_ARCH_KEPLER) return true;
        uint32_t v;
        if (id(0x08, 0x92, 0x43) && id(0x08, 0x8c, 0x16)) {
            name = "MSI Lightning (CHL8318, CHL8214)";
            msi_vid(0x62, 0x44, "memory", "Memory voltage (MVDDC)", 1300, 1700, 1900);
            msi_vid(0x64, 0x4b, "vddci", "Memory controller voltage (VDDCI)", 900, 1150, 1500);
        } else if (byte(0x30, 0x01, v) && byte(0x30, 0x02, v)) {
            name = "MSI Lightning (CHL8318, uP6262)";
            msi_offset(0x01, "memory", "Memory offset (MVDDC)", 100, 400);
            msi_offset(0x02, "pex", "PCIe offset (PEXVDD)", 50, 300);
        }
        return true;
    }
    bool build_vt1165() {
        if (arch != DC_ARCH_TESLA || route.addr7 != 0x70 || !id(0x70, 0x1a, 0x0a)) return false;
        name = "Volterra VT1165"; identity = [this] { return id(0x70, 0x1a, 0x0a); };
        Rail r; ranges(r, "core", "Core voltage (NVVDD)", 12.5, 900, 1250, 900, 1700); r.gpu_rail = 0;
        r.capture = [this](State& s) { s.assign(4, 0); for (int i = 0; i < 4; ++i) if (!byte(0x70, uint8_t(0x15 + i), s[i]) || s[i] > 0x7f) return false; return true; };
        // The GPU's VID pins choose among four setpoints; a request writes the same value to all of them.
        r.decode = [](const State& s) { return std::count(s.begin(), s.end(), s[0]) == 4 ? Mv(450 + 12.5 * s[0]) : Mv{}; };
        r.floor = [](const State& s) { return 450 + 12.5 * *std::max_element(s.begin(), s.end()); };
        r.encode = [](double mv, const State&) -> std::optional<State> {
            const int code = down(mv - 450, 12.5); if (code < 1 || code > 0x7f) return {};
            return State(4, uint32_t(code));
        };
        r.steps = [](const State& from, const State& to) {
            std::vector<Step> out; State now = from;
            for (int i = 0; i < 4; ++i) if (now[i] != to[i]) { now[i] = to[i]; out.push_back({0x70, uint8_t(0x15 + i), {uint8_t(to[i])}, now}); }
            return out;
        };
        rails.push_back(std::move(r)); return true;
    }
    bool build_kingpin_turing() {
        constexpr uint32_t armed = 0x2010;
        if (arch != 6 || route.addr7 != 0x20 || io.device() != 0x1e07 ||
            (vendor() != evga && io.subsystem() != (0x12fau << 16 | nvidia))) return false;
        // An MP2888A answers at the same address with the same registers. This board's own state of 0xE1
        // and its second controller tell them apart.
        const auto known = [this] { uint32_t v; return word(0x20, 0xe1, v) && (v & ~armed) == 0xc288 && mps_vout(0x20) && mps_vout(0x22); };
        if (!known()) return false;
        name = "EVGA K|NGP|N RTX 2080 Ti"; identity = known;
        auto r = mps_rail(0x20); r.gpu_rail = 0; ranges(r, "core", "Core voltage (NVVDD)", 6.25, 800, 1200, 800, 1600);
        r.decode = [](const State& s) { return (s[3] & armed) == armed ? Mv((s[0] & 0x1ff) * 6.25) : Mv{}; };
        r.encode = [](double mv, const State& now) {
            return std::optional<State>(State{(now[0] & ~0x1ffu) | uint32_t(down(mv, 6.25)), (now[1] & ~0x1ffu) | std::max(280u, now[1] & 0x1ff), 1, now[3] | armed});
        };
        r.release = [](const State& now) { return State{now[0], now[1], now[2], now[3] & ~armed}; };
        r.steps = [](const State& now, const State& to) {
            Writes w; const bool on = (now[3] & armed) == armed, next = (to[3] & armed) == armed;
            if (next && !on) { // EVGA's order: take over at 1200 mV or more, raise the limit, then the request
                const uint32_t start = (to[0] & ~0x1ffu) | std::max(192u, to[0] & 0x1ff);
                w.push_back({2, to[2]});
                if ((start & 0x1ff) > (now[1] & 0x1ff)) w.push_back({1, to[1]});
                w.insert(w.end(), {{0, start}, {3, to[3]}, {1, to[1]}, {0, to[0]}});
            } else {
                if (!next) w.push_back({3, to[3]});
                mps_command(w, now, to); w.push_back({2, to[2]}); w.push_back({3, to[3]});
            }
            // Each write is compared with the state the previous one leaves, so a register may appear twice.
            return mps_steps(0x20, now, w);
        };
        rails.push_back(std::move(r));
        Rail m; m.measured = true; ranges(m, "memory", "Memory voltage (FBVDD)", 6.25, 1200, 1350, 1200, 1750);
        m.capture = [this](State& s) { s.assign(2, 0); return word(0x22, 0x21, s[0]) && word(0x22, 0xe1, s[1]); };
        m.present = [this] { return mps_vout(0x22); };
        m.decode = [](const State& s) { return (s[1] & armed) == armed ? Mv(((s[0] & 0x1ff) + 4) * 6.25) : Mv{}; };
        m.encode = [](double mv, const State& now) { return std::optional<State>(State{(now[0] & ~0x1ffu) | uint32_t(down(mv, 6.25) - 4), now[1] | armed}); };
        m.release = [](const State& now) { return State{now[0], now[1] & ~armed}; };
        m.steps = [](const State& now, const State& to) {
            const Step command{0x22, 0x21, {uint8_t(to[0]), uint8_t(to[0] >> 8)}, {to[0], now[1]}};
            const Step mode{0x22, 0xe1, {uint8_t(to[1]), uint8_t(to[1] >> 8)}, {now[0], to[1]}};
            std::vector<Step> out; const bool release = (to[1] & armed) != armed;
            for (const Step& s : release ? std::array<Step, 2>{mode, command} : std::array<Step, 2>{command, mode}) {
                const bool is_mode = s.reg == 0xe1; if (is_mode ? now[1] == to[1] : now[0] == to[0]) continue;
                out.push_back(s);
            }
            if (!out.empty()) out.back().after = to;
            return out;
        };
        rails.push_back(std::move(m)); return true;
    }
    // uP6208 on the ASUS MATRIX GTX 285 (two boards): four registers hold the core offset, one for each voltage the
    // GPU can select. A change writes all of them. The memory has an offset chip of its own beside it.
    bool build_asus_gt200() {
        if (arch != DC_ARCH_TESLA) return false;
        const auto chip = [this] { return id(0x46, 0xb2, 0x01) && id(0x46, 0x0f, 0x11); };
        const bool matrix = board() == 0x82f9 || board() == 0x82e8;
        if (matrix) identity = [this] { uint32_t v; return byte(0x46, 0x05, v); };
        else if (chip()) identity = chip;
        else return false;
        name = matrix ? "ASUS MATRIX GTX 285 (uP6208)" : "ASUS (uP6208)";
        const auto mv = [](uint32_t v) { return (v & 0x80 ? 6.25 : -6.25) * (v & 0x7f); };
        Rail r; r.offset = true; r.gpu_rail = 0;
        ranges(r, "core", "Core offset (NVVDD)", 6.25, -250, 150, -250, 600);
        r.capture = [this](State& s) { s.assign(4, 0); for (int i = 0; i < 4; ++i) if (!byte(0x46, uint8_t(4 + i), s[i]) || s[i] == 0xff) return false; return true; };
        r.decode = [=](const State& s) { double top = mv(s[0]); for (const auto v : s) top = std::max(top, mv(v)); return Mv(top); };
        r.encode = [](double value, const State&) {
            const int n = down(value, 6.25);
            return std::optional<State>(State(4, n >= 0 ? uint32_t(0x80 | std::min(n, 127)) : uint32_t(std::min(-n, 127))));
        };
        r.release = [](const State&) { return State(4, 0); };
        r.steps = [](const State& from, const State& to) {
            std::vector<Step> out; State now = from;
            for (int i = 0; i < 4; ++i) if (now[i] != to[i]) { now[i] = to[i]; out.push_back({0x46, uint8_t(4 + i), {uint8_t(to[i])}, now}); }
            return out;
        };
        rails.push_back(std::move(r));
        uint32_t v;
        if (matrix && byte(0x30, 0x02, v)) {
            msi_offset(0x02, "memory", "Memory offset (FBVDD)", 0, 100);
            rails.back().detail = "This card's memory already runs at about 2.05 V. Raising it, to about 2.15 V at most, needs XOC";
        }
        return true;
    }
    bool build_asus() {
        if (vendor() != asus || (arch > 7 && arch != DC_ARCH_TESLA)) return false;
        const auto twos = [this](uint8_t addr, uint8_t reg, double step) {
            auto r = byte_rail(addr, reg, [=](uint32_t v) { return Mv(int8_t(v) * step); },
                [=](double mv) { return uint32_t(std::clamp(down(mv, step), -128, 127)) & 0xff; }, 0);
            r.offset = true; return r;
        };
        if (route.addr7 == 0x2c) {
            if (arch != DC_ARCH_KEPLER && arch != DC_ARCH_MAXWELL) return false;
            if (!id(0x2c, 0x1a, 0x43) || !id(0x2c, 0x1b, 0x10)) return false;
            name = "ASUS ROG"; identity = [this] { return id(0x2c, 0x1a, 0x43) && id(0x2c, 0x1b, 0x10); };
            // On a GTX 780 Ti, PEX code 0xFF (-10 mV) raised the rail from 1.04 V to 1.3 V, so nothing below zero is offered.
            const auto fine = [this](uint8_t reg) {
                auto r = byte_rail(0x2c, reg, [](uint32_t v) { return Mv(v & 0x80 ? 200.0 * (v & 0x7f) : v & 0x40 ? -25.0 * (v & 0x3f) : 10.0 * v); },
                    [](double mv) { return mv < 0 ? uint32_t(0x40 + std::min(-down(mv, 25), 16)) : uint32_t(std::min(down(mv, 10), 63)); }, 0);
                r.offset = true; return r;
            };
            const auto adc = [this](uint8_t reg, double divider = 1) { return [=]() -> Mv { uint32_t v; return byte(0x2c, reg, v) && v ? Mv(v * 13200.0 / 1024 * divider) : Mv{}; }; };
            auto core = twos(0x2c, 0x3b, 6.25); core.gpu_rail = 0; core.present = adc(0x24);
            ranges(core, "core", "Core offset (NVVDD)", 6.25, 0, 100, 0, 600); rails.push_back(std::move(core));
            auto memory = fine(0x3c); memory.present = adc(0x25);
            ranges(memory, "memory", "Memory offset (FBVDD)", 10, 0, 100, 0, 600); rails.push_back(std::move(memory));
            auto pex = twos(0x2c, 0x3d, 10); pex.present = adc(0x26);
            ranges(pex, "pex", "PCIe and PLL offset (PEXVDD)", 10, 0, 50, 0, 300); rails.push_back(std::move(pex));
            auto v33 = fine(0x3e); v33.present = adc(0x27, 2); // the chip measures half of this rail
            ranges(v33, "v33", "3.3 V offset", 10, 0, 100, 0, 200); rails.push_back(std::move(v33));
            return true;
        }
        if (route.addr7 == 0x46) return build_asus_gt200();
        if (route.addr7 == 0x44 && id(0x44, 0x4a, 0x29)) {
            name = "ASUS (uP9505)"; identity = [this] { return id(0x44, 0x4a, 0x29); };
            auto r = byte_rail(0x44, 0x0c, [](uint32_t v) { return Mv((v & 0x80 ? 6.25 : -6.25) * (v & 0x7f)); },
                [](double mv) { return mv >= 0 ? uint32_t(0x80 | std::min(down(mv, 6.25), 127)) : uint32_t(std::min(-down(mv, 6.25), 127)); }, 0);
            r.offset = true; r.gpu_rail = 0; ranges(r, "core", "Core offset (NVVDD)", 6.25, -100, 100, -100, 600);
            r.present = [this]() -> Mv { uint32_t v; return byte(0x44, 0x22, v) ? Mv(1550 - 6.25 * v) : Mv{}; };
            r.blocked = [this]() -> std::string { uint32_t v; if (!byte(0x44, 0x27, v)) return "The offset switch is unreadable"; return v == 0x9f ? "" : "The controller's offset function is switched off"; };
            rails.push_back(std::move(r)); return true;
        }
        if (route.addr7 == 0x30 && id(0x30, 0xfb, 0x5f)) {
            name = "ASUS (IR35217)"; identity = [this] { return id(0x30, 0xfb, 0x5f); };
            auto r = twos(0x30, 0xe1, 5); r.gpu_rail = 0;
            ranges(r, "core", "Core offset (NVVDD)", 5, -100, 100, -100, 600); rails.push_back(std::move(r)); return true;
        }
        return false;
    }
	
    bool build_mp29816() {
        const std::vector<uint8_t> expected{4, 0x16, 0xa8, 2, 0};
        const auto known = [=] { std::vector<uint8_t> b; return bytes(route.addr7, 0xad, 5, b) && b == expected; };
        if (route.addr7 < 0x08 || route.addr7 > 0x77 || !known()) return false;
        name = "MPS MP29816"; identity = known;
        const auto page_rail = [this](uint8_t page) {
            static constexpr double scales[]{6.25, 5, 2.5, 2, 1, 1.0 / 256, 1.0 / 512, 1.0 / 1024};
            Rail r; r.offset = true; // state: the register with the offset in its low byte, and the scale of this page
            const auto scale = [=](uint32_t& s) { if (!paged(page, 0x29, s)) return false; s = s >> 10 & 7; return true; };
            r.capture = [=](State& s) { s.assign(2, 0); return paged(page, 0x22, s[0]) && scale(s[1]); };
            r.decode = [](const State& s) { return s[1] == 1 ? Mv(5.0 * int8_t(s[0] & 0xff)) : Mv{}; };
            r.encode = [](double mv, const State& now) -> std::optional<State> {
                if (now[1] != 1) return {};
                return State{(now[0] & ~0xffu) | (uint32_t(std::clamp(down(mv, 5), -128, 127)) & 0xff), now[1]};
            };
            r.release = [](const State& now) { return State{now[0] & ~0xffu, now[1]}; };
            r.steps = [=](const State&, const State& to) { return std::vector<Step>{{route.addr7, 0x22, {uint8_t(to[0]), uint8_t(to[0] >> 8)}, to, page}}; };
            r.present = [=]() -> Mv {
                uint32_t v, s; if (!scale(s) || !paged(page, 0x8b, v)) return {};
                const double mv = (v & 0xfff) * scales[s]; return mv >= 200 && mv <= 2500 ? Mv(mv) : Mv{};
            };
            r.blocked = [=]() -> std::string { uint32_t s; if (!scale(s)) return "The controller's voltage scale is unreadable"; return s == 1 ? "" : "The size of an offset step is only known for this controller's 5 mV scale"; };
            r.unread = [this]() -> std::string { return io.may_select() ? "" : "Turn on XOC + Rail + I2C to read this voltage"; };
            return r;
        };
        auto core = page_rail(0); core.gpu_rail = 0; ranges(core, "core", "Core offset (NVVDD)", 5, -50, 100, -600, 600); rails.push_back(std::move(core));
        auto memory = page_rail(1); memory.detail = "Known from an MSI RTX 5090. On another board the controller's second output may be a different voltage";
        ranges(memory, "memory", "Memory offset (FBVDD)", 5, -50, 100, -100, 400);
        for (const auto& [key, rail] : {std::pair{"core", rails.front()}, std::pair{"memory", memory}}) sensors.push_back({key, "", 5, rail.present, rail.unread});
        rails.push_back(std::move(memory));

        const auto beside = [this] { for (int n = 0; n < 3; ++n) { uint32_t a, b; if (byte(0x22, 0x27, a) && byte(0x22, 0x28, b)) return a == 0x25 && b == 0x98; } return false; };
        if (route.addr7 == 0x22 || !beside()) return true;
        name = "MPS MP29816 and MP2988";
        Rail m; m.gpu_rail = 1; m.measured = true; ranges(m, "msvdd", "MSVDD voltage", 6.25, 800, 1200, 800, 1600);
        m.capture = [this](State& s) { s.assign(2, 0); return word(0x22, 0x41, s[0]) && byte(0x22, 0x43, s[1]); };
        m.decode = [](const State& s) { return s[1] & 1 && s[0] & 0x1ff ? Mv((s[0] & 0x1ff) * 6.25) : Mv{}; };
        m.encode = [](double mv, const State& now) { return std::optional<State>(State{(now[0] & ~0x1ffu) | uint32_t(std::min(down(mv, 6.25), 511)), now[1] | 1}); };
        m.release = [](const State& now) { return State{now[0], now[1] & ~1u}; };
        m.present = [this]() -> Mv { uint32_t v; return byte(0x22, 0x8b, v) && v * 12.5 >= 500 ? Mv(v * 12.5) : Mv{}; };
        // The voltage is in place before the override starts, and the override ends before the voltage changes back.
        m.steps = [](const State& now, const State& to) {
            std::vector<Step> out; State at = now;
            for (const bool value : {(to[1] & 1) != 0, (to[1] & 1) == 0}) {
                if (value ? at[0] == to[0] : at[1] == to[1]) continue;
                if (value) { at[0] = to[0]; out.push_back({0x22, 0x41, {uint8_t(to[0]), uint8_t(to[0] >> 8)}, at}); }
                else { at[1] = to[1]; out.push_back({0x22, 0x43, {uint8_t(to[1])}, at}); }
            }
            return out;
        };
        sensors.push_back({"msvdd", "", 12.5, m.present, {}}); rails.push_back(std::move(m)); return true;
    }
    bool build() {
        rails.clear(); sensors.clear(); identity = {}; name.clear();
        if (!io.controller_bound() || route.port > 7) return false;
        const auto generation = io.architecture(); if (!generation) return false;
        arch = *generation;
        switch (family) {
        case I2cFamily::mp29816: return build_mp29816();
        case I2cFamily::evga_classified: return build_evga();
        case I2cFamily::galax_hof: return build_galax();
        case I2cFamily::chl8318: return build_chl8318();
        case I2cFamily::vt1165: return build_vt1165();
        case I2cFamily::evga_kingpin: return build_kingpin_turing();
        case I2cFamily::asus_rog: return build_asus();
        default: return false;
        }
    }

    // Every rail the board measures gets a live reading, core first.
    void find_sensors() {
        for (size_t i = rails.size(); i-- > 0;) {
            const auto& r = rails[i];
            if (!r.present || !(r.measured || r.offset) || std::any_of(sensors.begin(), sensors.end(), [&](const Sensor& s) { return s.key == r.key; })) continue;
            sensors.insert(sensors.begin(), {r.key, "", r.key == "core" && family == I2cFamily::galax_hof && route.addr7 == 0x08 ? 1000.0 / 2048 : 0, r.present});
        }
        for (auto& s : sensors) s.label = s.key == "core" ? "Core (NVVDD)" : s.key == "memory" ? "Memory (FBVDD)" : s.key == "msvdd" ? "MSVDD" :
            s.key == "pex" ? "PCIe (PEXVDD)" : s.key == "v33" ? "3.3 V" : s.key;
    }

    // ---- engine ----
    bool present_board() { return io.controller_bound() && identity && identity(); }
    bool stable(const Rail& rail, State& out) {
        for (int i = 0; i < 3; ++i) { State a, b; if (rail.capture(a) && rail.capture(b) && a == b) { out = a; return true; } }
        return false;
    }
    bool has_owned() const { return std::any_of(slots.begin(), slots.end(), [](const Slot& s) { return s.initial.has_value(); }); }
    void drop(Slot& slot) { slot.initial.reset(); slot.permitted.clear(); if (!has_owned()) recovery = false; }
    static bool known(const Slot& slot, const State& s) { return std::find(slot.permitted.begin(), slot.permitted.end(), s) != slot.permitted.end(); }
    // A rail that shows its captured original again (power loss, or another tool) has nothing left to restore.
    void settle() {
        for (size_t i = 0; i < rails.size(); ++i) { State s; if (slots[i].initial && stable(rails[i], s) && s == *slots[i].initial) drop(slots[i]); }
        clear_recovery();
    }
    // A change that could not be checked is certain again once every changed rail shows a complete setting of Druta's.
    void clear_recovery() {
        if (!recovery) return;
        std::vector<State> now(rails.size());
        for (size_t i = 0; i < rails.size(); ++i) {
            const auto& whole = slots[i].whole;
            if (slots[i].initial && (!stable(rails[i], now[i]) || std::find(whole.begin(), whole.end(), now[i]) == whole.end())) return;
        }
        for (size_t i = 0; i < rails.size(); ++i) if (slots[i].initial) slots[i].permitted = {now[i]};
        recovery = false;
    }
    // Some of these chips do not answer for a while after a write.
    template <class F> bool patient(const F& done) {
        for (int i = 0; i < 5; ++i) { if (i) io.sleep_ms(20); if (done()) return true; }
        return false;
    }
    bool drops_writes() const { return family == I2cFamily::asus_rog && route.addr7 == 0x2c; }
    Mv limit_mv(unsigned rail) {
        if (const auto now = io.rail_limit_mv(rail)) limits[rail] = *now;
        const auto known = limits.find(rail); return known == limits.end() ? Mv{} : Mv(known->second);
    }
    // Highest value without XOC. Where the GPU itself may already ask for more than the usual top, for example with
    // an XOC BIOS, that top would leave nothing to choose. Goes by the driver's limit, not by a changing reading.
    double normal_top(const Rail& rail) {
        if (rail.gpu_rail != 0 || rail.offset || rail.floor) return rail.high;
        const auto limit = limit_mv(0);
        if (!limit || *limit < rail.high || *limit >= highest_mv) return rail.high;
        return std::min(rail.xoc_high, std::floor((*limit + 100) / rail.step + 1e-9) * rail.step);
    }
    // The most the GPU can ask for while it still steers the rail. The slider starts there, because a lower fixed
    // voltage can starve the GPU under load; the user may still choose one.
    Mv takeover(const Rail& rail, const State& now, double low) {
        if (rail.offset || rail.gpu_rail < 0 || rail.decode(now)) return {};
        double need = 0;
        if (rail.floor) need = rail.floor(now);
        else {
            const auto limit = limit_mv(unsigned(rail.gpu_rail));
            need = limit && *limit > 300 && *limit < 2000 ? *limit : generation_ceiling(arch);
            if (rail.present) need = std::max(need, rail.present().value_or(0));
            if (rail.gpu_rail == 0) need = std::max(need, io.reference_mv().value_or(0));
        }
        return std::max(low, std::ceil(need / rail.step - 1e-9) * rail.step);
    }
    bool dispatch(size_t i, State now, const State& target, bool& changed) {
        auto& slot = slots[i];
        if (now == target) return true;
        const bool complete = std::find(slot.whole.begin(), slot.whole.end(), now) != slot.whole.end();
        slot.whole = complete ? std::vector<State>{now, target} : std::vector<State>{target};
        for (const auto& step : rails[i].steps(now, target)) {
            State check; if (!patient([&] { return present_board() && rails[i].capture(check); }) || check != now) return false;
            slot.permitted = {now, step.after}; changed = true;
            const auto arrived = [&] { return rails[i].capture(check) && check == step.after; };
            bool ok = false;
            // The ASUS ROG chip acknowledges but drops writes for a while after it took one: on a GTX 780 Ti, a rise in
            // several steps stopped after the first, and the way back was dropped as well. The same byte is sent again
            // for as long as the register provably shows the old value.
            for (int attempt = 0; drops_writes() && attempt < 20 && !ok; ++attempt) {
                if (attempt) io.sleep_ms(100);
                if (!attempt || (rails[i].capture(check) && check == now)) { (void)send(step); io.sleep_ms(2); }
                ok = patient(arrived);
            }
            refused.clear();
            if (const auto kept = rails[i].decode(now), asked = rails[i].decode(step.after); drops_writes() && !ok && kept && asked && rails[i].capture(check) && check == now)
                refused = "The chip stayed at " + text(*kept) + " and did not go to " + text(*asked);
            for (int attempt = 0; !drops_writes() && attempt < 3 && !ok; ++attempt) {
                const bool sent = send(step);
                io.sleep_ms(2);
                ok = patient(arrived);
                // Only a refused write that provably changed nothing is sent again.
                if (!ok) refused = io.write_failure();
                if (!ok && (sent || !rails[i].capture(check) || check != now)) break;
            }
            if (!ok) return false;
            now = step.after; slot.permitted = {now};
        }
        return now == target;
    }
    // Droop only pulls the output below the command. A clearly higher reading means the scale is wrong.
    bool output_plausible(const Rail& rail, double command, std::string& why) {
        Mv last;
        for (int i = 0; i < 4; ++i) {
            io.sleep_ms(50); last = rail.present();
            if (last && *last <= command + vout_margin_mv) return true;
        }
        why = last ? "The output reads " + text(*last) + ", above the request" : "The output voltage could not be read";
        return false;
    }
    // An offset must not raise the output by clearly more than was asked. Only for rails the GPU does not move itself,
    // and only where the output could be read before.
    bool offset_plausible(const Rail& rail, double most, std::string& why) {
        Mv last;
        for (int i = 0; i < 4; ++i) {
            io.sleep_ms(50); last = rail.present();
            if (!last || *last <= most) return true;
        }
        why = "The output rose to " + text(*last) + ", more than was asked for";
        return false;
    }
    // A code below zero on a rail where those are not offered: the output can be far above the board's own voltage.
    static bool untrusted(const Rail& rail, const State& s) { return rail.offset && rail.release && rail.xoc_low >= 0 && rail.decode(s).value_or(0) < 0; }
    // Where a rail goes back to. Such a code is never written again; the rail gets zero instead.
    static State returnable(const Rail& rail, const State& before) { return untrusted(rail, before) ? rail.release(before) : before; }
    I2cResult move(size_t i, const State& before, const std::function<bool(State&, bool&, std::string&)>& work, const std::string& done) {
        auto& slot = slots[i]; bool changed = false; std::string why; State now = before; refused.clear();
        const State back = returnable(rails[i], before); const bool first = !slot.initial;
        if (first) slot.initial = back;
        slot.permitted = slot.whole = {before};
        if (work(now, changed, why)) { if (now == *slot.initial) drop(slot); return {true, changed, recovery, done}; }
        if (why.empty()) why = refused.empty() ? "The write did not read back" : refused;
        if (!changed) { if (first || before == *slot.initial) drop(slot); return {false, false, recovery, why + "; nothing was changed"}; }
        State found;
        if (patient([&] { return rails[i].capture(found); }) && known(slot, found) && dispatch(i, found, back, changed)) {
            if (back == *slot.initial) drop(slot);
            return {false, true, recovery, why + (back == before ? "; the previous setting is back" : "; the offset is at zero")};
        }
        recovery = true; return {false, true, true, why + "; use Release to restore, or cut the power"};
    }

public:
    Board(ControllerIo& bus, I2cRoute at, I2cFamily kind) : io(bus), route(at), family(kind) {}
    bool probe() override {
        if (has_owned()) return present_board();
        if (!build() || rails.empty()) return false;
        find_sensors();
        slots.assign(rails.size(), {});
        for (size_t i = 0; i < rails.size(); ++i) if (State s; rails[i].offset && stable(rails[i], s)) (void)present_now(i, rails[i].decode(s));
        // One rail that does not answer does not hide the others.
        return std::any_of(rails.begin(), rails.end(), [this](const Rail& r) { State s; return stable(r, s); });
    }
    ControllerView read(bool xoc) override {
        if (!rails.empty() && recovery && present_board()) clear_recovery();
        ControllerView view; view.name = name; view.owned = has_owned(); view.recovery = recovery; view.needs_verification = false; view.verified = checked;
        if (rails.empty() || !patient([&] { return present_board(); })) { view.stale = true; view.message = "Controller state unavailable"; return view; }
        for (size_t i = 0; i < rails.size(); ++i) {
            const auto& rail = rails[i]; State s;
            I2cField f; f.key = rail.key; f.label = rail.label; f.unit = rail.unit; if (rail.step > 0) f.step = rail.step; if (rail.step_below > 0) f.step_below = rail.step_below; f.choices = rail.choices;
            f.minimum = xoc ? rail.xoc_low : rail.low; f.maximum = xoc ? rail.xoc_high : normal_top(rail);
            if (rail.setting && rail.unit == "kHz") f.choices.erase(std::remove_if(f.choices.begin(), f.choices.end(),
                [&](const auto& c) { return c.second < *f.minimum || c.second > *f.maximum; }), f.choices.end());
            f.reset_label = rail.offset ? "Zero" : rail.gpu_rail >= 0 ? "Auto" : "Stock"; f.resettable = true;
            if (!stable(rail, s) && (io.sleep_ms(20), !stable(rail, s))) {
                f.stale = true; f.value = slots[i].shown; if (rail.unread) f.detail = rail.unread(); view.fields.push_back(f); continue;
            }
            view.readable = true;
            f.value = slots[i].shown = rail.decode(s);
            // The value in use is always listed, also one outside this range or between Galax's own entries.
            if (rail.setting && f.value && std::none_of(f.choices.begin(), f.choices.end(), [&](const auto& c) { return c.second == *f.value; })) {
                char label[24]; std::snprintf(label, sizeof(label), "%.1f %s", *f.value, rail.unit.c_str());
                f.choices.insert(std::find_if(f.choices.begin(), f.choices.end(), [&](const auto& c) { return c.second > *f.value; }), {label, *f.value});
            }
            if (rail.reach) { const auto [least, most] = rail.reach(); f.minimum = std::max(*f.minimum, least); f.maximum = std::min(*f.maximum, most); }
            f.start = takeover(rail, s, *f.minimum); f.maximum = std::max(*f.maximum, f.start.value_or(*f.minimum));
            // A rail the board steers by itself starts at its present voltage, not at the lowest one allowed. That first
            // reading stays, so that the slider does not move with the output.
            if (f.value) slots[i].start.reset();
            else if (!f.start && !rail.offset && !rail.setting && rail.present) {
                if (!slots[i].start) slots[i].start = rail.present();
                if (slots[i].start) f.start = std::clamp(std::round(*slots[i].start / rail.step) * rail.step, *f.minimum, *f.maximum);
            }
            f.detail = rail.setting ? rail.detail : f.value ? rail.reach ? "Change from the setting found when Druta connected" : rail.offset ? "Offset on top of the board's own voltage" : "Stored request, not a measurement" : "Auto";
            if (rail.offset && !rail.detail.empty()) f.detail = rail.detail;
            if (untrusted(rail, s)) f.detail = "Set below zero, which can raise this rail instead. Press Zero.";
            const auto blocked = rail.blocked ? rail.blocked() : std::string();
            f.writable = blocked.empty(); f.resettable = f.writable; if (!f.writable) f.detail = blocked;
            view.fields.push_back(f);
            if (rail.present && !rail.measured && !rail.offset) if (const auto mv = rail.present())
                view.readings.emplace_back(rail.label + ", board default", text(*mv));
        }
        view.live = live();
        view.capable = std::any_of(view.fields.begin(), view.fields.end(), [](const I2cField& f) { return f.writable; });
        view.stale = !view.readable;
        view.message = view.readable ? "Settings read; not tested by Druta on this board" : "Controller state unavailable";
        return view;
    }
    std::vector<I2cLiveVoltage> live() override {
        std::vector<I2cLiveVoltage> out;
        for (const auto& s : sensors) {
            const auto mv = s.read();
            out.push_back({s.key, s.label, mv, s.step, !mv, !mv && s.missing ? s.missing() : std::string()});
        }
        return out;
    }
    I2cResult verify(const ControllerContext&) override {
        checked = !rails.empty() && present_board() && std::all_of(rails.begin(), rails.end(), [this](const Rail& r) { State s; return stable(r, s); });
        return {checked, false, recovery, checked ? "Controller and all its settings read successfully" : "Controller or one of its settings unavailable"};
    }
    I2cResult apply(const ControllerRequest& request, const ControllerContext& context) override {
        Change change; std::string shown;
        auto result = check(request, context, change, shown);
        if (!result.ok || change.target == change.before) return result;
        auto& slot = slots[change.rail]; const bool held = slot.initial.has_value();
        result = carry_out(change, shown);
        // Stock for something Druta had not set, such as an offset left by a crash: Release must not bring that back.
        if (result.ok && request.reset && !held) drop(slot);
        return result;
    }

private:
    // Some chips have two codes for an offset of zero; either is the released state.
    static State released(const Rail& rail, const State& before) { return rail.offset && rail.decode(before) == Mv(0.0) ? before : rail.release(before); }
    // The voltage of this rail now. Where one reading of an offset rail fails, what the board
    // gave before stands in for it, so that the 2 V limit still holds.
    Mv present_now(size_t i, const Mv& offset) {
        const auto& rail = rails[i]; const auto mv = rail.present ? rail.present() : Mv{};
        if (!rail.offset || !offset) return mv;
        if (mv) slots[i].base = *mv - *offset;
        return mv ? mv : slots[i].base ? Mv(*slots[i].base + *offset) : Mv{};
    }
    // Everything a request must pass before the first write. target == before: nothing to do.
    I2cResult check(const ControllerRequest& request, const ControllerContext& context, Change& change, std::string& done) {
        if (!context.gate) return {false, false, recovery, "Unlock controls and enable I2C opt-in"};
        if (rails.empty() || !present_board()) return {false, false, recovery, "Controller state unavailable"};
        settle(); if (recovery) return {false, false, true, "Restore uncertain state first"};
        const auto found = std::find_if(rails.begin(), rails.end(), [&](const Rail& r) { return r.key == request.key; });
        if (found == rails.end()) return {false, false, false, "Unknown rail"};
        const size_t i = size_t(found - rails.begin()); const auto& rail = *found; auto& slot = slots[i];
        State before; if (!stable(rail, before)) return {false, false, false, "This rail could not be read; try again"};
        if (slot.initial && !known(slot, before)) return {false, false, false, "This rail was changed by another program"};
        change = {i, {}, before, before};
        auto result = aim(request, context, change, done);
        // A rail that cannot be changed now may still have what is asked for.
        if (result.ok && change.target == change.before) return result;
        if (rail.blocked) if (const auto why = rail.blocked(); !why.empty()) return {false, false, false, why};
        return result;
    }
    // The state this request leads to, from change.before.
    I2cResult aim(const ControllerRequest& request, const ControllerContext& context, Change& change, std::string& done) {
        const size_t i = change.rail; const auto& rail = rails[i]; const auto& slot = slots[i]; const State before = change.before;
        if (request.reset) {
            State target = slot.initial && !rail.offset && !rail.decode(*slot.initial) ? *slot.initial :
                rail.release ? released(rail, before) : slot.initial.value_or(before);
            if (target == before) return {true, false, false, "Already at its automatic setting"};
            change.target = target;
            done = rail.label + (rail.offset ? " set to zero" : rail.setting ? " set back to its original value" : " returned to its automatic setting");
            return {true, false, false, done};
        }
        change.value = request.value;
        double least = context.xoc ? rail.xoc_low : rail.low, most = context.xoc ? rail.xoc_high : normal_top(rail);
        if (rail.reach) { const auto [lowest, highest] = rail.reach(); least = std::max(least, lowest); most = std::min(most, highest); }
        const auto first = takeover(rail, before, least);
        const double low = least, high = std::max(most, first.value_or(least));
        if (rail.setting) {
            const auto shown = rail.decode(before);
            if (shown && std::abs(*shown - request.value) < 1e-6) return {true, false, false, rail.label + " already has this value"};
            const auto choice = std::find_if(rail.choices.begin(), rail.choices.end(), [&](const auto& c) { return std::abs(c.second - request.value) < 1e-6; });
            if (choice == rail.choices.end()) return {false, false, false, "Choose one of the listed values"};
            if (request.value < low - 1e-6 || request.value > high + 1e-6) return {false, false, false, rail.xoc_only};
            change.target = *rail.encode(request.value, before);
            done = rail.label + " set to " + choice->first; return {true, false, false, done};
        }
        if (!std::isfinite(request.value) || request.value < low - 1e-6 || request.value > high + 1e-6)
            return {false, false, false, "Choose " + text(low) + " to " + text(high)};
        const auto target = rail.encode(request.value, before); const auto shown = target ? rail.decode(*target) : Mv{};
        if (!shown || *shown > request.value + 1e-6) return {false, false, false, "This voltage has no code on this controller"};
        if (*target == before || (rail.offset && rail.decode(before) == shown)) return {true, false, false, rail.label + " already is " + text(*shown)};
        const auto old = rail.decode(before); const auto present = present_now(i, old);
        if (rail.offset && present && rail.key != "v33" && *present + request.value - old.value_or(0) > highest_mv && request.value > old.value_or(0))
            return {false, false, false, "This would raise the rail above " + text(highest_mv)};
        if (!old && !first && !present) return {false, false, false, "The present voltage could not be read; try again"};
        change.target = *target; done = rail.label + " set to " + text(*shown);
        return {true, false, false, done};
    }
    I2cResult carry_out(const Change& change, const std::string& done) {
        const size_t i = change.rail; const auto& rail = rails[i]; const auto& before = change.before;
        if (!change.value || rail.setting)
            return move(i, before, [&](State& now, bool& changed, std::string&) { if (!dispatch(i, now, change.target, changed)) return false; now = change.target; return true; }, done);
        const double value = *change.value;
        auto old = rail.decode(before); auto present = present_now(i, old);
        const auto first = takeover(rail, before, rail.xoc_low);
        // The GPU's rail is taken over at the most it can ask for, or straight at a lower request; any other rail
        // starts from its present voltage.
        if (!old && !first && !present) return {false, false, false, "The present voltage could not be read; try again"};
        const double start = old ? *old : first ? std::min(*first, value) - step_up_mv : std::min(*present, value);
        return move(i, before, [&](State& now, bool& changed, std::string& why) {
            double from = start;
            if (untrusted(rail, before)) { // straight to zero, not through the other codes below it
                const State zero = returnable(rail, before); if (!dispatch(i, now, zero, changed)) return false;
                now = zero; old = from = 0; io.sleep_ms(50); present = present_now(i, old);
            }
            for (double at = from; now != change.target;) {
                double next = std::min(at + step_up_mv, value);
                auto state = rail.encode(next, now); // one step up, or straight down
                while (state && *state == now && next < value) { next = std::min(next + rail.step, value); state = rail.encode(next, now); }
                // A coarse table may have no code yet for a value this close to its start.
                if (!state || rail.decode(*state).value_or(0) > next + 1e-6) { if (next >= value) return false; at = next; continue; }
                if (!dispatch(i, now, *state, changed)) return false;
                now = *state;
                if (!rail.offset && rail.measured && !output_plausible(rail, *rail.decode(now), why)) return false;
                if (rail.offset && rail.gpu_rail < 0 && old && present &&
                    !offset_plausible(rail, *present + std::max(rail.decode(now).value_or(*old) - *old, 0.0) + offset_margin_mv, why)) return false;
                if (next >= value) break;
                at = next;
            }
            if (now == change.target) return true;
            if (!dispatch(i, now, change.target, changed)) return false; // for a restore, also the bits beside the value
            now = change.target; return true;
        }, done);
    }

    // ---- profiles ----
    // A request on this rail, as opposed to what the board does by itself.
    bool requested(size_t i, const State& s) const {
        const auto& rail = rails[i];
        if (slots[i].initial) return true;
        const auto v = rail.decode(s);
        return !rail.setting && rail.gpu_rail >= 0 && v && !(rail.offset && *v == 0);
    }
    // Druta set nothing here, and nothing else could have been asked for: it is the board's own setting.
    bool untouched(size_t i) const { return !slots[i].initial && rails[i].gpu_rail < 0; }
    // Takes voltage away from clocks that may still need it. From or to Auto the level is only roughly known.
    bool lowers(const Rail& rail, const Change& c) const {
        const auto old = rail.decode(c.before), next = rail.decode(c.target);
        if (old && next) return *next < *old;
        if (next) { const auto present = rail.present ? rail.present() : Mv{}; return present && *next < *present; }
        return old && (rail.gpu_rail < 0 || *old > generation_ceiling(arch));
    }
    std::string named(const Rail& rail, const std::string& why) const { return rail.label + ": " + why; }
    // Before the clocks (below zero): protections off, settings, voltages up. After them the reverse.
    int rank(const Change& c, std::optional<bool> core_lowers) const {
        const auto& rail = rails[c.rail]; if (c.target == c.before) return -9;
        if (rail.key == "ovp" || rail.key == "ocp") return rail.decode(c.target).value_or(1) > 0.5 ? 3 : -3;
        if (rail.setting) return core_lowers.value_or(false) ? 2 : -2;
        return lowers(rail, c) ? 1 : -1;
    }

public:
    I2cResult capture_board(BoardVoltageValues& values, bool& requires_xoc) override {
        values.clear(); requires_xoc = false;
        if (rails.empty() || !present_board()) return {false, false, recovery, "Controller state unavailable"};
        settle(); if (recovery) return {false, false, true, "Restore uncertain state first"};
        for (size_t i = 0; i < rails.size(); ++i) {
            const auto& rail = rails[i]; State s;
            if (!stable(rail, s)) {
                if (untouched(i)) continue; // not Druta's doing, so the other rails are saved without it
                return {false, false, false, named(rail, "could not be read")};
            }
            const auto v = requested(i, s) && !untrusted(rail, s) ? rail.decode(s) : Mv{}; // a code below zero could not be loaded again
            if (v && (*v < rail.low - 1e-6 || *v > normal_top(rail) + 1e-6)) requires_xoc = true;
            values.emplace_back(rail.key, v);
        }
        if (values.empty()) return {false, false, false, "No rail of this controller could be read"};
        return {true, false, false, "Board voltages captured"};
    }
    I2cResult preview_board(const BoardVoltageValues& values, const ControllerContext& context, BoardVoltagePlan& first, BoardVoltagePlan& last) override {
        first = last = {};
        std::vector<std::pair<int, Change>> changes; std::vector<Change> wanted; std::optional<bool> core_lowers;
        for (const auto& [key, value] : values) {
            const auto found = std::find_if(rails.begin(), rails.end(), [&, k = key](const Rail& r) { return r.key == k; });
            if (found == rails.end()) {
                if (!value) continue;
                return {false, false, false, "This controller has no setting \"" + key + "\""};
            }
            const size_t i = size_t(found - rails.begin()); Change change; std::string done;
            if (!value && untouched(i)) continue;
            const auto request = check({key, value.value_or(0), !value}, context, change, done);
            if (!request.ok) {
                const bool range = value && !context.xoc && *value >= found->xoc_low - 1e-6 && *value <= found->xoc_high + 1e-6 && (*value < found->low - 1e-6 || *value > normal_top(*found) + 1e-6);
                return {false, false, request.recovery_pending, named(*found, range && !found->setting ? text(*value) + " needs XOC" : request.message)};
            }
            // Back to what Druta found, and never a guess where the GPU does not steer the rail.
            if (!value && found->gpu_rail < 0) change.target = slots[i].initial.value_or(change.before);
            if (value && !found->setting && std::abs(found->decode(change.target).value_or(-1e9) - *value) > 1e-6)
                return {false, false, false, named(*found, "no code for " + text(*value))};
            if (key == "core" && change.target != change.before) core_lowers = lowers(*found, change);
            wanted.push_back(std::move(change));
        }
        // One answer for each change: lowers() may read a voltage that moves.
        for (auto& c : wanted) { const int at = rank(c, core_lowers); changes.emplace_back(at, std::move(c)); }
        std::stable_sort(changes.begin(), changes.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        auto before = std::make_shared<BoardVoltagePlanState>(), after = std::make_shared<BoardVoltagePlanState>();
        for (auto& [at, c] : changes) (at < 0 ? before : after)->changes.push_back(std::move(c));
        first.state = std::move(before); if (!after->changes.empty()) last.state = std::move(after);
        return {true, false, false, "Board voltages checked"};
    }
    I2cResult apply_board(const BoardVoltagePlan& plan, const ControllerContext& context, const std::function<void(const BoardVoltageReceipt&)>& journal) override {
        if (!plan.state) return {false, false, recovery, "No board voltage plan"};
        BoardVoltageReceipt receipt; bool changed = false;
        for (const auto& c : plan.state->changes) {
            if (c.target == c.before) continue;
            const auto& rail = rails[c.rail]; State now;
            if (!context.gate || recovery || !present_board() || !stable(rail, now) || now != c.before || (slots[c.rail].initial && !known(slots[c.rail], now)))
                return {false, changed, recovery, named(rail, "changed since the check")};
            if (!receipt.state) { receipt.state = std::make_shared<BoardVoltageReceiptState>(); if (journal) journal(receipt); }
            receipt.state->done.push_back(c);
            const auto done = carry_out(c, rail.label + " set"); changed = changed || done.may_have_changed;
            if (!done.ok) { if (!done.may_have_changed) receipt.state->done.pop_back(); return {false, changed, recovery, named(rail, done.message)}; }
        }
        const auto result = verify_board(plan); return {result.ok, changed, recovery, result.message};
    }
    I2cResult verify_board(const BoardVoltagePlan& plan) override {
        if (!plan.state || rails.empty() || !present_board()) return {false, false, recovery, "Controller state unavailable"};
        for (const auto& c : plan.state->changes) { State s; if (!stable(rails[c.rail], s) || s != c.target) return {false, false, recovery, named(rails[c.rail], "does not have the value from the profile")}; }
        return {true, false, false, "Board voltages match the profile"};
    }
    I2cResult verify_board(const BoardVoltageReceipt& receipt, bool original) override {
        if (!receipt.state || rails.empty() || !present_board()) return {false, false, recovery, "Controller state unavailable"};
        for (const auto& c : receipt.state->done) { State s; if (!stable(rails[c.rail], s) || s != (original ? returnable(rails[c.rail], c.before) : c.target)) return {false, false, recovery, named(rails[c.rail], "changed")}; }
        return {true, false, false, "Board voltages verified"};
    }
    // Back to the settings from before the profile, which may be another profile's.
    I2cResult restore_board(const BoardVoltageReceipt& receipt, const ControllerContext& context) override {
        if (!receipt.state) return {false, false, recovery, "No board voltage receipt"};
        bool changed = false; const auto& done = receipt.state->done;
        for (size_t n = done.size(); n-- > 0;) {
            const auto& c = done[n]; const auto& rail = rails[c.rail]; const State before = returnable(rail, c.before); State now;
            if (!present_board() || !stable(rail, now)) return {false, changed, recovery, named(rail, "could not be read; try again")};
            if (now == before) continue;
            if (!context.gate) return {false, changed, recovery, "Turn on XOC + Rail + I2C first"};
            if (recovery) return {false, changed, true, "Use Release to restore the controller first"};
            if (slots[c.rail].initial ? !known(slots[c.rail], now) : now != c.target) return {false, changed, false, named(rail, "was changed by another program")};
            const auto back = carry_out({c.rail, rail.decode(before), now, before}, rail.label + " restored"); changed = changed || back.may_have_changed;
            if (!back.ok) return {false, changed, recovery, named(rail, back.message)};
        }
        return {true, changed, false, "Board voltages from before the profile restored"};
    }
    I2cResult restore() override {
        settle(); if (!has_owned()) return {true, false, false, "Rails already show their captured originals"};
        bool changed = false; std::string failed;
        for (size_t i = rails.size(); i-- > 0;) {
            auto& slot = slots[i]; if (!slot.initial) continue;
            State now;
            if (stable(rails[i], now) && known(slot, now) && dispatch(i, now, *slot.initial, changed)) { drop(slot); continue; }
            failed += (failed.empty() ? "" : ", ") + rails[i].label;
        }
        if (failed.empty()) { recovery = false; return {true, changed, false, "All changed rails restored"}; }
        recovery = true; return {false, changed, true, "Could not restore: " + failed};
    }
    I2cResult reset_board(const ControllerContext& context, bool raise_only) override {
        if (rails.empty() || !present_board()) return {false, false, recovery, "Controller state unavailable"};
        settle(); bool changed = false; std::string failed, done, unread;
        if (recovery) {
            if (raise_only) return {true, false, true, "Nothing raised"};
            const auto back = restore(); if (!back.ok) return back;
            changed = back.may_have_changed;
        }
        const auto fail = [&](const Rail& rail, const std::string& why) { failed += (failed.empty() ? "" : "; ") + named(rail, why); };
        std::vector<Change> changes; std::optional<bool> core_lowers;
        for (size_t i = 0; i < rails.size(); ++i) {
            const auto& rail = rails[i]; auto& slot = slots[i]; State before;
            if (!stable(rail, before)) {
                if (slot.initial) fail(rail, "could not be read");
                else unread += "; " + named(rail, "could not be read"); // not Druta's doing, and it may never answer
                continue;
            }
            if (slot.initial && !known(slot, before)) { fail(rail, "was changed by another program"); continue; }
            // Zero for an offset, the GPU's own control for a rail it steers. The boards start their other
            // voltages and settings at different values, so those return to what Druta found.
            State target = slot.initial.value_or(before);
            if (rail.release && (rail.offset || (rail.gpu_rail >= 0 && (!slot.initial || rail.decode(*slot.initial))))) target = released(rail, before);
            if (target == before) { if (!raise_only) drop(slot); continue; }
            if (const auto why = rail.blocked ? rail.blocked() : std::string(); !why.empty()) { fail(rail, why); continue; }
            changes.push_back({i, {}, before, std::move(target)});
            if (rail.key == "core") core_lowers = lowers(rail, changes.back());
        }
        if (!changes.empty() && !context.gate) return {false, changed, recovery, "Turn on XOC + Rail + I2C first"};
        // The order is fixed before the first write, because a write changes what lowers() goes by.
        std::vector<std::pair<int, Change>> ordered; for (auto& c : changes) { const int at = rank(c, core_lowers); ordered.emplace_back(at, std::move(c)); }
        std::stable_sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [at, c] : ordered) {
            if (raise_only && at >= 0) break;
            const auto& rail = rails[c.rail];
            const auto r = carry_out(c, rail.label); changed = changed || r.may_have_changed;
            if (!r.ok) { fail(rail, r.message); if (recovery) break; continue; }
            if (!raise_only) drop(slots[c.rail]); // stock is where it stays; there is nothing to give back later
            done += (done.empty() ? "" : ", ") + rail.label;
        }
        if (!failed.empty()) return {false, changed, recovery, failed + unread + (done.empty() ? "" : "; back to stock: " + done)};
        return {true, changed, recovery, (done.empty() && !changed ? "Already at stock" : "Voltages back to stock") + unread};
    }
    bool owned() const override { return has_owned(); }
};
}
I2cFamily i2c_family_for_board(uint32_t subsystem, uint32_t device, std::optional<uint32_t> architecture) {
    const uint32_t vendor = subsystem & 0xffff;
    if (architecture == 10u) return I2cFamily::mp29816; // the only one known on an RTX 50
    if (vendor == galax) return I2cFamily::galax_hof;
    if (vendor == asus) return I2cFamily::asus_rog;
    if (!architecture) return I2cFamily::unknown;
    const bool fermi_to_maxwell = *architecture >= DC_ARCH_FERMI && *architecture <= DC_ARCH_MAXWELL;
    if (vendor == msi && fermi_to_maxwell) return I2cFamily::chl8318;
    if (vendor == evga) return fermi_to_maxwell ? I2cFamily::evga_classified : device == 0x1e07 ? I2cFamily::evga_kingpin :
        *architecture == 7 ? I2cFamily::icx : I2cFamily::unknown;
    return I2cFamily::unknown;
}
std::vector<I2cRoute> i2c_board_routes(I2cFamily family) {
    switch (family) {
    case I2cFamily::mp29816: return {{1, 0x26}, {2, 0x30}}; // MSI RTX 5090, ASUS Astral RTX 5080
    case I2cFamily::evga_classified: return {{1, 0x46}, {1, 0x08}};
    case I2cFamily::galax_hof: return {{1, 0x46}, {1, 0x08}, {1, 0x21}};
    case I2cFamily::chl8318: return {{1, 0x46}};
    case I2cFamily::vt1165: return {{1, 0x70}, {2, 0x70}};
    case I2cFamily::evga_kingpin: return {{1, 0x20}};
    case I2cFamily::asus_rog: return {{1, 0x2c}, {2, 0x44}, {2, 0x30}, {1, 0x46}, {2, 0x46}, {0, 0x46}, {3, 0x46}};
    default: return {};
    }
}
std::unique_ptr<ControllerDriver> make_board_voltage(ControllerIo& io, I2cRoute route, I2cFamily family) { return std::make_unique<Board>(io, route, family); }
}
