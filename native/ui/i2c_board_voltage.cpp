/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Voltage rails of boards whose register layout belongs to the board, not to one chip: EVGA Classified and
 * K|NGP|N, Galax HOF, MSI Lightning, ASUS ROG and GT200 cards. Every rail is a small table entry; one engine
 * does all writes. See docs/reference/i2c-controllers.md for the registers. */
#include "i2c_driver.h"
#include <drutacore/drutacore.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace druta::ui {
namespace {
using Mv = std::optional<double>;
using State = std::vector<uint32_t>; // the raw register values that decide one rail
struct Step { uint8_t addr, reg; std::vector<uint8_t> bytes; State after; };
struct Rail {
    std::string key, label;
    double step = 1, low = 0, high = 0, xoc_low = 0, xoc_high = 0;
    bool offset = false;      // the value is added to the board's own voltage
    int gpu_rail = -1;        // the GPU steers this rail as long as decode() has no value
    std::function<bool(State&)> capture;
    std::function<Mv(const State&)> decode;                              // no value: GPU or board default
    std::function<std::optional<State>(double, const State&)> encode;    // rounds down
    std::function<State(const State&)> release;                          // automatic or zero; may be absent
    std::function<std::vector<Step>(const State&, const State&)> steps;
    std::function<Mv()> present;                                         // the voltage without a request
    bool measured = false;                                               // present() is a real output reading
    std::function<double(const State&)> floor;                           // replaces the GPU limit as the minimum
    std::function<std::string()> blocked;                                // why writes are impossible, or empty
    std::vector<std::pair<std::string, double>> choices;
};
constexpr double highest_mv = 2000, step_up_mv = 25, vout_margin_mv = 12.5;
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

class Board final : public ControllerDriver {
    ControllerIo& io; I2cRoute route; I2cFamily family;
    std::string name;
    uint32_t arch = 0;
    std::function<bool()> identity;
    std::vector<Rail> rails;
    struct Slot { std::optional<State> initial; std::vector<State> permitted; Mv shown; };
    std::vector<Slot> slots;
    bool recovery = false, checked = false;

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
    Rail step_offset(uint8_t addr, uint8_t reg, int zero, int top) {
        auto r = byte_rail(addr, reg, [=](uint32_t v) { return Mv(5.0 * (int(v) - zero)); },
            [=](double mv) { return uint32_t(std::clamp(down(mv, 5) + zero, 0, top)); }, uint32_t(zero));
        r.offset = true; return r;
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
    bool build_galax() {
        if (vendor() != galax || arch < DC_ARCH_KEPLER || arch > 7) return false;
        if (route.addr7 == 0x46) {
            if (arch != DC_ARCH_KEPLER || !chl_core(0x30, 0x40, 1650)) return false;
            name = "Galax HOF (CHL8318)"; identity = [this] { return chl_vout().has_value(); };
            uint32_t v;
            if (byte(0x30, 0x01, v)) {
                auto m = byte_rail(0x30, 0x01, [](uint32_t c) { return Mv(20.0 * c); }, [](double mv) { return uint32_t(std::clamp(down(mv, 20), 0, 20)); }, 0);
                m.offset = true; ranges(m, "memory", "Memory offset (FBVDD)", 20, 0, 100, 0, 400); rails.push_back(std::move(m));
            }
            return true;
        }
        if (route.addr7 == 0x21) {
            if (arch != 7 || !galax_mps(0x21, 0, "core", "Core voltage (NVVDD)")) return false;
            name = "Galax HOF (MPS)"; identity = [this] { return mps_vout(0x21).has_value(); };
            galax_mps(0x27, 1, "msvdd", "MSVDD voltage"); return true;
        }
        if (route.addr7 != 0x08 || arch < DC_ARCH_MAXWELL || !ir_vout()) return false;
        name = "Galax HOF (IR35xx)"; identity = [this] { return ir_vout().has_value(); };
        const auto device = io.device();
        if (device == 0x1380 || device == 0x13c0) { // GTX 750 Ti and GTX 980 use an offset register
            const int top = device == 0x13c0 ? 210 : 170;
            auto r = step_offset(0x08, 0x6e, 10, top); r.gpu_rail = 0;
            ranges(r, "core", "Core offset (NVVDD)", 5, -50, 100, -50, std::min(800.0, 5.0 * (top - 10))); rails.push_back(std::move(r));
        } else {
            auto r = byte_rail(0x08, 0x7a, [](uint32_t v) { return v ? Mv(12.5 * v) : Mv{}; },
                [](double mv) { return uint32_t(std::clamp(down(mv, 12.5), 64, 184)); }, 0);
            r.gpu_rail = 0; r.measured = true; r.present = [this] { return ir_vout(); };
            ranges(r, "core", "Core voltage (NVVDD)", 12.5, 800, core_maximum(arch), 800, 2300); rails.push_back(std::move(r));
        }
        auto m = step_offset(0x08, 0x6f, 8, 108); ranges(m, "memory", "Memory offset (FBVDD)", 5, -40, 100, -40, 400);
        rails.push_back(std::move(m)); return true;
    }
    void msi_offset(uint8_t reg, const char* key, const char* label, double high, double xoc_high) {
        auto r = byte_rail(0x30, reg, [](uint32_t c) -> Mv {
            if (c <= 63) return 10.0 * c;
            if (c <= 80) return -50.0 * (c - 64);
            if (c < 128 || c > 208) return Mv{};
            return c < 192 ? 200.0 * (c - 128) : -400.0 * (c - 192);
        }, [](double mv) { return mv >= 0 ? uint32_t(std::min(down(mv, 10), 63)) : uint32_t(64 + std::min(-down(mv, 50), 16)); }, 0);
        r.offset = true; ranges(r, key, label, 10, -100, high, -100, xoc_high);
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
            const auto fine = [this](uint8_t reg) {
                auto r = byte_rail(0x2c, reg, [](uint32_t v) { return Mv(v & 0x80 ? 100.0 * (v & 0x7f) : v & 0x40 ? -25.0 * (v & 0x3f) : 5.0 * v); },
                    [](double mv) { return mv < 0 ? uint32_t(0x40 + std::min(-down(mv, 25), 16)) : mv >= 400 ? uint32_t(0x80 + std::min(down(mv, 100), 31)) : uint32_t(std::min(down(mv, 5), 63)); }, 0);
                r.offset = true; return r;
            };
            const auto adc = [this](uint8_t reg) { return [=]() -> Mv { uint32_t v; return byte(0x2c, reg, v) && v ? Mv(v * 13200.0 / 1024) : Mv{}; }; };
            auto core = twos(0x2c, 0x3b, 6.25); core.gpu_rail = 0; core.present = adc(0x24);
            ranges(core, "core", "Core offset (NVVDD)", 6.25, -100, 100, -100, 600); rails.push_back(std::move(core));
            auto memory = fine(0x3c); memory.present = adc(0x25);
            ranges(memory, "memory", "Memory offset (FBVDD)", 5, -100, 100, -400, 600); rails.push_back(std::move(memory));
            auto pex = twos(0x2c, 0x3d, 6.25); pex.present = adc(0x26);
            ranges(pex, "pex", "PCIe and PLL offset (PEXVDD)", 6.25, -100, 50, -100, 300); rails.push_back(std::move(pex));
            auto v33 = fine(0x3e); v33.present = adc(0x27);
            ranges(v33, "v33", "3.3 V offset", 5, -100, 100, -100, 200); rails.push_back(std::move(v33));
            return true;
        }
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
    bool build() {
        rails.clear(); identity = {}; name.clear();
        if (!io.controller_bound() || route.port > 7) return false;
        const auto generation = io.architecture(); if (!generation) return false;
        arch = *generation;
        switch (family) {
        case I2cFamily::evga_classified: return build_evga();
        case I2cFamily::galax_hof: return build_galax();
        case I2cFamily::chl8318: return build_chl8318();
        case I2cFamily::vt1165: return build_vt1165();
        case I2cFamily::evga_kingpin: return build_kingpin_turing();
        case I2cFamily::asus_rog: return build_asus();
        default: return false;
        }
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
    }
    // Lowest value a request may have now. Taking a rail away from the GPU below what the GPU can ask for
    // starves it under load, so the first request starts at that limit; afterwards lower values are possible.
    double minimum(const Rail& rail, const State& now, double low) {
        if (rail.offset || rail.gpu_rail < 0 || rail.decode(now)) return low;
        double need = 0;
        if (rail.floor) need = rail.floor(now);
        else {
            const auto limit = io.rail_limit_mv(unsigned(rail.gpu_rail));
            need = limit && *limit > 300 && *limit < 2000 ? *limit : generation_ceiling(arch);
            if (rail.present) need = std::max(need, rail.present().value_or(0));
            if (rail.gpu_rail == 0) need = std::max(need, io.reference_mv().value_or(0));
        }
        return std::max(low, std::ceil(need / rail.step - 1e-9) * rail.step);
    }
    bool dispatch(size_t i, State now, const State& target, bool& changed) {
        auto& slot = slots[i];
        if (now == target) return true;
        for (const auto& step : rails[i].steps(now, target)) {
            State check; if (!present_board() || !rails[i].capture(check) || check != now) return false;
            slot.permitted = {now, step.after}; changed = true;
            const bool ok = io.write_bytes(family, {route.port, step.addr}, step.reg, step.bytes);
            io.sleep_ms(2);
            if (!rails[i].capture(check) || check != step.after || !ok) return false;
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
    I2cResult move(size_t i, const State& before, const std::function<bool(State&, bool&, std::string&)>& work, const std::string& done) {
        auto& slot = slots[i]; bool changed = false; std::string why; State now = before;
        if (!slot.initial) slot.initial = before;
        slot.permitted = {before};
        if (work(now, changed, why)) { if (now == *slot.initial) drop(slot); return {true, changed, recovery, done}; }
        if (why.empty()) why = "The write did not read back";
        if (!changed) { if (before == *slot.initial) drop(slot); return {false, false, recovery, why + "; nothing was changed"}; }
        State found;
        if (rails[i].capture(found) && known(slot, found) && dispatch(i, found, before, changed)) {
            if (before == *slot.initial) drop(slot);
            return {false, true, recovery, why + "; the previous setting is back"};
        }
        recovery = true; return {false, true, true, why + "; use Release to restore, or cut the power"};
    }

public:
    Board(ControllerIo& bus, I2cRoute at, I2cFamily kind) : io(bus), route(at), family(kind) {}
    bool probe() override {
        if (has_owned()) return present_board();
        if (!build() || rails.empty()) return false;
        slots.assign(rails.size(), {});
        // One rail that does not answer does not hide the others.
        return std::any_of(rails.begin(), rails.end(), [this](const Rail& r) { State s; return stable(r, s); });
    }
    ControllerView read(bool xoc) override {
        ControllerView view; view.name = name; view.owned = has_owned(); view.recovery = recovery; view.needs_verification = false; view.verified = checked;
        if (rails.empty() || !present_board()) { view.stale = true; view.message = "Controller state unavailable"; return view; }
        for (size_t i = 0; i < rails.size(); ++i) {
            const auto& rail = rails[i]; State s;
            I2cField f; f.key = rail.key; f.label = rail.label; f.unit = "mV"; f.step = rail.step; f.choices = rail.choices;
            f.minimum = xoc ? rail.xoc_low : rail.low; f.maximum = xoc ? rail.xoc_high : rail.high;
            f.reset_label = rail.offset ? "Zero" : rail.gpu_rail >= 0 ? "Auto" : "Stock"; f.resettable = true;
            if (!stable(rail, s)) { f.stale = true; f.value = slots[i].shown; f.resettable = false; view.fields.push_back(f); continue; }
            view.readable = true;
            f.value = slots[i].shown = rail.decode(s);
            f.minimum = minimum(rail, s, *f.minimum); f.maximum = std::max(*f.maximum, *f.minimum);
            f.detail = f.value ? rail.offset ? "Offset on top of the board's own voltage" : "Stored request, not a measurement" : "Auto";
            const auto blocked = rail.blocked ? rail.blocked() : std::string();
            f.writable = blocked.empty(); f.resettable = f.writable; if (!f.writable) f.detail = blocked;
            view.fields.push_back(f);
            if (rail.present) if (const auto mv = rail.present())
                view.readings.emplace_back(rail.label + (rail.measured || rail.offset ? ", measured by the board" : ", board default"), text(*mv));
        }
        view.capable = std::any_of(view.fields.begin(), view.fields.end(), [](const I2cField& f) { return f.writable; });
        view.stale = !view.readable;
        view.message = view.readable ? "Settings read; not tested by Druta on this board" : "Controller state unavailable";
        return view;
    }
    I2cResult verify(const ControllerContext&) override {
        checked = !rails.empty() && present_board() && std::all_of(rails.begin(), rails.end(), [this](const Rail& r) { State s; return stable(r, s); });
        return {checked, false, recovery, checked ? "Controller and all its settings read successfully" : "Controller or one of its settings unavailable"};
    }
    I2cResult apply(const ControllerRequest& request, const ControllerContext& context) override {
        if (!context.gate) return {false, false, recovery, "Unlock controls and enable I2C opt-in"};
        if (rails.empty() || !present_board()) return {false, false, recovery, "Controller state unavailable"};
        settle(); if (recovery) return {false, false, true, "Restore uncertain state first"};
        const auto found = std::find_if(rails.begin(), rails.end(), [&](const Rail& r) { return r.key == request.key; });
        if (found == rails.end()) return {false, false, false, "Unknown rail"};
        const size_t i = size_t(found - rails.begin()); const auto& rail = *found; auto& slot = slots[i];
        State before; if (!stable(rail, before)) return {false, false, false, "This rail could not be read; try again"};
        if (slot.initial && !known(slot, before)) return {false, false, false, "This rail was changed by another program"};
        if (rail.blocked) if (const auto why = rail.blocked(); !why.empty()) return {false, false, false, why};
        if (request.reset) {
            State target = slot.initial && !rail.offset && !rail.decode(*slot.initial) ? *slot.initial :
                rail.release ? rail.release(before) : slot.initial.value_or(before);
            if (target == before) return {true, false, false, "Already at its automatic setting"};
            return move(i, before, [&](State& now, bool& changed, std::string&) { if (!dispatch(i, now, target, changed)) return false; now = target; return true; },
                rail.label + (rail.offset ? " set to zero" : " returned to its automatic setting"));
        }
        const double low = minimum(rail, before, context.xoc ? rail.xoc_low : rail.low), high = std::max(low, context.xoc ? rail.xoc_high : rail.high);
        if (!std::isfinite(request.value) || request.value < low - 1e-6 || request.value > high + 1e-6)
            return {false, false, false, "Choose " + text(low) + " to " + text(high)};
        const auto target = rail.encode(request.value, before); const auto shown = target ? rail.decode(*target) : Mv{};
        if (!shown || *shown > request.value + 1e-6) return {false, false, false, "This voltage has no code on this controller"};
        if (*target == before) return {true, false, false, rail.label + " already is " + text(*shown)};
        const auto old = rail.decode(before); const auto present = rail.present ? rail.present() : Mv{};
        if (rail.offset && present && rail.key != "v33" && *present + request.value - old.value_or(0) > highest_mv && request.value > old.value_or(0))
            return {false, false, false, "This would raise the rail above " + text(highest_mv)};
        // The GPU's rail is taken over at the minimum above; any other rail starts from its present voltage.
        const bool takeover = !old && rail.gpu_rail >= 0;
        if (!old && !takeover && !present) return {false, false, false, "The present voltage could not be read; try again"};
        const double start = old ? *old : takeover ? low - step_up_mv : std::min(*present, request.value);
        return move(i, before, [&](State& now, bool& changed, std::string& why) {
            for (double at = start; now != *target;) {
                double next = std::min(at + step_up_mv, request.value);
                auto state = rail.encode(next, now); // one step up, or straight down
                while (state && *state == now && next < request.value) { next = std::min(next + rail.step, request.value); state = rail.encode(next, now); }
                // A coarse table may have no code yet for a value this close to its start.
                if (!state || rail.decode(*state).value_or(0) > next + 1e-6) { if (next >= request.value) return false; at = next; continue; }
                if (!dispatch(i, now, *state, changed)) return false;
                now = *state;
                if (!rail.offset && rail.measured && !output_plausible(rail, *rail.decode(now), why)) return false;
                if (next >= request.value) return true;
                at = next;
            }
            return true;
        }, rail.label + " set to " + text(*shown));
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
    bool owned() const override { return has_owned(); }
};
}
std::vector<I2cRoute> i2c_board_routes(I2cFamily family) {
    switch (family) {
    case I2cFamily::evga_classified: return {{1, 0x46}, {1, 0x08}};
    case I2cFamily::galax_hof: return {{1, 0x46}, {1, 0x08}, {1, 0x21}};
    case I2cFamily::chl8318: return {{1, 0x46}};
    case I2cFamily::vt1165: return {{1, 0x70}, {2, 0x70}};
    case I2cFamily::evga_kingpin: return {{1, 0x20}};
    case I2cFamily::asus_rog: return {{1, 0x2c}, {2, 0x44}, {2, 0x30}};
    default: return {};
    }
}
std::unique_ptr<ControllerDriver> make_board_voltage(ControllerIo& io, I2cRoute route, I2cFamily family) { return std::make_unique<Board>(io, route, family); }
}
