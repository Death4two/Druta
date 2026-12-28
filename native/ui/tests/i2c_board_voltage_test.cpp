// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
// Simulated boards; no GPU, DLL or bus access.
#include "../i2c_driver.h"
#include "../../src/backend/i2c.h"
#include <cassert>
#include <cmath>
#include <map>
using namespace druta::ui;
struct Bus final : ControllerIo {
    std::map<std::pair<int, int>, std::vector<uint8_t>> regs;
    std::map<int, uint8_t> index; // CHL8318
    uint32_t arch = 2, sub = 0, dev = 0; int writes = 0, reads = 0, fail_at = 0; bool lose = false; std::map<std::pair<int, int>, int> missed;
    std::optional<double> limit, core;
    std::vector<std::pair<int, std::vector<uint8_t>>> log;
    std::function<void()> after;
    bool controller_bound() const override { return true; }
    bool read_bytes(I2cRoute r, uint8_t reg, size_t n, std::vector<uint8_t>& out) override {
        ++reads; if (missed[{r.addr7, reg}] > 0) { --missed[{r.addr7, reg}]; return false; }
        const auto f = regs.find({r.addr7, reg}); if (f == regs.end() || f->second.size() < n) return false;
        out.assign(f->second.begin(), f->second.begin() + n); return true;
    }
    bool write_bytes(I2cFamily family, I2cRoute r, uint8_t reg, const std::vector<uint8_t>& b) override {
        assert(druta::backend::i2c_board_payload(uint32_t(family), r.addr7, reg, b.data(), uint32_t(b.size()))); // the core would refuse it
        ++writes; log.push_back({r.addr7 << 8 | reg, b}); if (writes == fail_at) return false;
        if (lose) return true; // acknowledged, but nothing happens
        if (r.addr7 == 0x46 && reg == 0xd2) {
            if (b[0] & 0x10) { index[0x69] = uint8_t((b[0] & 1) << 7 | b[1] >> 1); index[0x6a] = uint8_t(b[1] << 7 | 0x60); }
            else { index[0x69] = 0; index[0x6a] = 0; }
        } else regs[{r.addr7, reg}] = b;
        if (after) after(); return true;
    }
    bool read_indexed(I2cRoute r, uint8_t i, uint8_t& v) override { ++reads; if (r.addr7 != 0x46 || !index.count(i)) return false; v = index[i]; return true; }
    std::optional<uint32_t> architecture() const override { return arch; }
    std::optional<double> reference_mv() const override { return core; }
    std::optional<double> core_clock_mhz() const override { return {}; }
    uint32_t device() const override { return dev; }
    uint32_t subsystem() const override { return sub; }
    std::optional<double> rail_limit_mv(unsigned) const override { return limit; }
    void sleep_ms(unsigned) override {}
    void word(int a, int r, unsigned v) { regs[{a, r}] = {uint8_t(v), uint8_t(v >> 8)}; }
    unsigned word(int a, int r) { auto& b = regs[{a, r}]; return b[0] | b[1] << 8; }
    unsigned byte(int a, int r) { return regs[{a, r}][0]; }
};
const ControllerContext normal{true, false}, xoc{true, true};
const I2cField& field(const ControllerView& v, const char* key) { for (const auto& f : v.fields) if (f.key == key) return f; assert(false); return v.fields[0]; }
bool has(const ControllerView& v, const char* key) { for (const auto& f : v.fields) if (f.key == key) return true; return false; }
bool near(double a, double b) { return std::abs(a - b) < 1e-6; }

// LINEAR11 with 2^-9 V steps, as CHL8318 reports its output.
unsigned linear11(double mv) { return 0x17u << 11 | unsigned(mv * 0.512); }
void chl8318(Bus& b, double auto_mv) {
    b.index = {{0x69, 0}, {0x6a, 0}, {0x38, 0x6f}, {0x40, 80}};
    b.after = [&b, auto_mv] { b.word(0x46, 0x8b, linear11(b.index[0x6a] & 0x40 ? ((b.index[0x6a] >> 7 | b.index[0x69] << 1) + 1) * 6.25 - 20 : auto_mv)); };
    b.after();
}
int main() {
    { // EVGA Classified, CHL8318: takeover floor, small steps, memory, PCIe, restore.
        Bus b; b.sub = 0x37881 << 16 | 0x3842; chl8318(b, 1000); b.word(0x32, 1, 0); b.word(0x31, 1, 2);
        auto d = make_board_voltage(b, {1, 0x46}, I2cFamily::evga_classified); assert(d->probe() && b.writes == 0);
        auto v = d->read(false); assert(v.readable && v.fields.size() == 3 && !field(v, "core").value && field(v, "core").detail == "Auto");
        assert(near(*field(v, "core").minimum, 1212.5) && near(*field(v, "core").maximum, 1300) && near(*field(v, "memory").value, 1600) && near(*field(v, "pex").value, 1178));
        assert(!d->apply({"core", 1250}, {false, false}).ok && !d->apply({"core", 1200}, normal).ok && !d->apply({"core", 1400}, normal).ok && b.writes == 0);
        assert(d->apply({"core", 1275}, normal).ok); // 1212.5, 1237.5, 1262.5, 1275
        assert(b.writes == 4 && near(*field(d->read(false), "core").value, 1275) && d->owned());
        assert(near(*field(d->read(false), "core").minimum, 800) && d->apply({"core", 1100}, normal).ok && b.writes == 5);
        assert(d->apply({"memory", 1650}, normal).ok && b.word(0x32, 1) == 5 && d->apply({"pex", 1050}, normal).ok && b.word(0x31, 1) == 0);
        assert(d->apply({"core", 0, true}, normal).ok && b.index[0x6a] == 0 && !field(d->read(false), "core").value);
        assert(d->restore().ok && !d->owned() && b.word(0x32, 1) == 0 && b.word(0x31, 1) == 2);
        // The driver's own limit replaces the generation's value, and a voltage above it is respected.
        b.limit = 1187.5; assert(near(*field(d->read(false), "core").minimum, 1187.5)); b.core = 1200; assert(near(*field(d->read(false), "core").minimum, 1200));
        // More than 64 steps use both halves of the word.
        assert(d->apply({"memory", 1800}, xoc).ok && b.word(0x32, 1) == 20 && d->restore().ok);
        // An unknown chip revision keeps the core rail only.
        b.index[0x38] = 0x11; auto other = make_board_voltage(b, {1, 0x46}, I2cFamily::evga_classified); assert(other->probe() && other->read(false).fields.size() == 1);
        // A wrong scale shows up as an output above the request; the GPU gets its rail back.
        b.after = [&b] { b.word(0x46, 0x8b, linear11(b.index[0x6a] & 0x40 ? 1500 : 1000)); };
        assert(!d->apply({"core", 1250}, normal).ok && b.index[0x6a] == 0 && !d->owned());
    }
    { // Other makers, other generations and an implausible output are left alone before any index is selected.
        Bus b; b.sub = 0x3842; chl8318(b, 1000); b.arch = 10;
        for (int f = 7; f <= 12; ++f) for (const auto route : i2c_board_routes(I2cFamily(f))) assert(!make_board_voltage(b, route, I2cFamily(f))->probe());
        assert(b.reads == 0 && b.writes == 0);
        b.arch = 2; b.sub = 0x1b4c; assert(!make_board_voltage(b, {1, 0x46}, I2cFamily::evga_classified)->probe());
        b.sub = 0x3842; b.word(0x46, 0x8b, 0); const auto kept = b.index; b.index.clear(); assert(!make_board_voltage(b, {1, 0x46}, I2cFamily::evga_classified)->probe());
        b.index = kept;
    }
    { // EVGA K|NGP|N with IR35xx: the two VID registers never pass through a low mixture.
        Bus b; b.arch = 3; b.sub = 0x5998u << 16 | 0x3842; b.regs = {{{8, 0x75}, {0x91}}, {{8, 0x1c}, {0x40}}, {{8, 0x79}, {0}}, {{8, 0x7a}, {0}},
            {{10, 0x8d}, {0}}, {{10, 0x6a}, {0}}, {{10, 0x9a}, {193}}, {{0x31, 1}, {0x80}}};
        double lowest = 9999;
        b.after = [&] { const int vid = b.byte(8, 0x79) >> 7 | b.byte(8, 0x7a) << 1; const double mv = vid ? (vid + 1) * 6.25 : 1100; lowest = std::min(lowest, mv);
            const unsigned raw = unsigned(mv * 2.048); b.regs[{8, 0x9a}] = {uint8_t(raw >> 8)}; b.regs[{8, 0x9b}] = {uint8_t(raw)}; };
        b.after(); auto d = make_board_voltage(b, {1, 8}, I2cFamily::evga_classified); assert(d->probe());
        auto v = d->read(false); assert(v.fields.size() == 3 && near(*field(v, "core").minimum, 1281.25) && !field(v, "memory").value && near(*field(v, "pex").value, 1341));
        assert(d->apply({"core", 1300}, normal).ok && d->apply({"core", 1600}, xoc).ok && near(*field(d->read(true), "core").value, 1600) && lowest >= 1100);
        // Memory codes above 255 spill into the second register.
        assert(d->apply({"memory", 1800}, xoc).ok && b.byte(10, 0x6a) == 255 && b.byte(10, 0x8d) > 0 && b.byte(10, 0x8d) < 0x80);
        const double memory = *field(d->read(true), "memory").value; assert(memory <= 1800 && memory >= 1790);
        assert(d->apply({"pex", 1078}, normal).ok && b.byte(0x31, 1) == 1);
        assert(d->restore().ok && !d->owned() && b.byte(8, 0x79) == 0 && b.byte(8, 0x7a) == 0 && b.byte(10, 0x8d) == 0 && b.byte(10, 0x6a) == 0 && b.byte(0x31, 1) == 0x80);
        assert(lowest >= 1100);
        // The 5 mV mode exists only on the other revision; the flag alone does not change this one's scale.
        b.regs[{8, 0x75}] = {0x8b}; b.word(0x32, 1, 0); b.word(0x31, 1, 0);
        b.after = [&] { const int vid = b.byte(8, 0x79) >> 7 | b.byte(8, 0x7a) << 1; const unsigned raw = unsigned((vid ? (vid + 1) * 5 : 1100) * 2.048); b.regs[{8, 0x9a}] = {uint8_t(raw >> 8)}; b.regs[{8, 0x9b}] = {uint8_t(raw)}; };
        b.after(); auto five = make_board_voltage(b, {1, 8}, I2cFamily::evga_classified); assert(five->probe() && near(*field(five->read(false), "core").step, 5));
        assert(five->apply({"core", 1295}, normal).ok && (b.byte(8, 0x7a) << 1 | b.byte(8, 0x79) >> 7) == 258 && five->restore().ok);
        // The memory controller's address picks the layout, also when its first answers are missed.
        b.word(0x33, 1, 0); b.missed[{0x33, 1}] = 2; auto second = make_board_voltage(b, {1, 8}, I2cFamily::evga_classified);
        assert(second->probe() && second->apply({"memory", 1650}, normal).ok && b.word(0x33, 1) != 0 && b.word(0x32, 1) == 0 && second->restore().ok && b.word(0x33, 1) == 0);
    }
    { // Galax HOF RTX 30: NVVDD and MSVDD, limit raised first, exact restore, and every single write failing once.
        const auto setup = [](Bus& b) {
            b.arch = 7; b.sub = 0xa05bu << 16 | 0x1b4c; b.limit = 1100;
            for (int a : {0x21, 0x27}) { b.word(a, 0x21, 160); b.word(a, 0x24, 184); b.word(a, 0x2a, 0x20); b.word(a, 0xe1, 0x8001); }
            b.after = [&b] { for (int a : {0x21, 0x27}) b.word(a, 0x8b, b.word(a, 0xe1) & 0x10 && b.word(a, 0x2a) & 0x1000 ? unsigned((b.word(a, 0x21) & 0x1ff) * 6.25) - 10 : 900); };
            b.after();
        };
        Bus b; setup(b); auto d = make_board_voltage(b, {1, 0x21}, I2cFamily::galax_hof); assert(d->probe());
        auto v = d->read(false); assert(has(v, "msvdd") && near(*field(v, "core").minimum, 1100) && near(*field(v, "msvdd").minimum, 1100));
        assert(d->apply({"msvdd", 1200}, normal).ok && b.word(0x27, 0x21) == 192 && b.word(0x27, 0x24) == 192 && b.word(0x27, 0x2a) == 0x1020 && b.word(0x27, 0xe1) == 0x8011 && b.word(0x21, 0x21) == 160);
        assert(d->apply({"msvdd", 1000}, normal).ok && b.word(0x27, 0x24) == 192); // the limit is not lowered under a live rail
        assert(d->restore().ok && b.word(0x27, 0x21) == 160 && b.word(0x27, 0x24) == 184 && b.word(0x27, 0x2a) == 0x20 && b.word(0x27, 0xe1) == 0x8001);
        for (int n = 1; n <= 12; ++n) {
            Bus f; setup(f); auto x = make_board_voltage(f, {1, 0x21}, I2cFamily::galax_hof); assert(x->probe()); f.fail_at = n;
            const auto r = x->apply({"core", 1200}, normal);
            if (r.ok) { assert(f.writes < n); continue; }
            assert(!r.recovery_pending && !x->owned() && f.word(0x21, 0x21) == 160 && f.word(0x21, 0x24) == 184 && f.word(0x21, 0x2a) == 0x20 && f.word(0x21, 0xe1) == 0x8001);
        }
        // A limit that does not fit the scale means the scale is not understood.
        Bus w; setup(w); w.word(0x21, 0x24, 100); assert(!make_board_voltage(w, {1, 0x21}, I2cFamily::galax_hof)->probe());
        // One unreadable rail does not remove the other.
        Bus m; setup(m); m.after = {}; m.regs.erase({0x27, 0x8b}); auto one = make_board_voltage(m, {1, 0x21}, I2cFamily::galax_hof); assert(one->probe() && !has(one->read(false), "msvdd"));
    }
    { // Galax HOF with IR35xx: absolute register and offset register models.
        Bus b; b.arch = 6; b.sub = 0xa016u << 16 | 0x1b4c; b.limit = 1068.75; b.regs = {{{8, 0x7a}, {0}}, {{8, 0x6e}, {10}}, {{8, 0x6f}, {8}}, {{8, 0x9a}, {8}}, {{8, 0x9b}, {0}}};
        auto d = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(d->probe() && near(*field(d->read(false), "core").minimum, 1075));
        assert(d->apply({"memory", 52}, normal).ok && b.byte(8, 0x6f) == 18 && d->apply({"memory", 0, true}, normal).ok && b.byte(8, 0x6f) == 8);
        assert(near(*field(d->read(true), "core").maximum, 2000) && !d->apply({"core", 2200}, xoc).ok);
        assert(d->apply({"core", 1100}, normal).ok && b.byte(8, 0x7a) == 88 && d->restore().ok && b.byte(8, 0x7a) == 0);
        b.arch = 3; b.dev = 0x13c0; auto o = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(o->probe());
        assert(o->apply({"core", -25}, normal).ok && b.byte(8, 0x6e) == 5 && o->restore().ok && b.byte(8, 0x6e) == 10);
    }
    { // MSI Lightning: both memory chips, and a plain CHL8318 board of another maker.
        Bus b; b.sub = 0x2836u << 16 | 0x1462; chl8318(b, 1000); b.regs[{0x30, 1}] = {0}; b.regs[{0x30, 2}] = {129};
        auto d = make_board_voltage(b, {1, 0x46}, I2cFamily::chl8318); assert(d->probe()); auto v = d->read(false);
        assert(near(*field(v, "pex").value, 200) && d->apply({"memory", 60}, normal).ok && b.byte(0x30, 1) == 6 && d->apply({"memory", -60}, normal).ok && b.byte(0x30, 1) == 66);
        b.log.clear(); assert(d->apply({"pex", 30}, normal).ok && b.log[0].second[0] == 0 && b.byte(0x30, 2) == 3); // through zero
        assert(d->restore().ok && b.byte(0x30, 1) == 0 && b.byte(0x30, 2) == 129);
        b.regs[{8, 0x92}] = {0x43}; b.regs[{8, 0x8c}] = {0x16}; b.regs[{8, 0x62}] = {0}; b.regs[{8, 0x64}] = {0}; b.regs[{8, 0x44}] = {0xac}; b.regs[{8, 0x4b}] = {0x77};
        auto e = make_board_voltage(b, {1, 0x46}, I2cFamily::chl8318); assert(e->probe());
        assert(e->apply({"vddci", 1100}, normal).ok && b.byte(8, 0x64) == 127 && e->apply({"memory", 1600}, normal).ok && b.byte(8, 0x62) == 207 && e->restore().ok && b.byte(8, 0x62) == 0);
        b.sub = 0x1569; auto plain = make_board_voltage(b, {1, 0x46}, I2cFamily::chl8318); assert(plain->probe() && plain->read(false).fields.size() == 1);
    }
    { // GTX 200 VT1165: four setpoints, minimum is the highest of them, each restored to its own value.
        Bus b; b.arch = 80; b.regs = {{{0x70, 0x1a}, {0x0a}}, {{0x70, 0x15}, {49}}, {{0x70, 0x16}, {52}}, {{0x70, 0x17}, {56}}, {{0x70, 0x18}, {58}}};
        auto d = make_board_voltage(b, {2, 0x70}, I2cFamily::vt1165); assert(d->probe() && near(*field(d->read(false), "core").minimum, 1175));
        assert(!d->apply({"core", 1100}, normal).ok && d->apply({"core", 1200}, normal).ok);
        for (int r = 0x15; r <= 0x18; ++r) assert(b.byte(0x70, r) == 60);
        assert(d->restore().ok && b.byte(0x70, 0x15) == 49 && b.byte(0x70, 0x18) == 58);
    }
    { // EVGA K|NGP|N RTX 2080 Ti: takeover at 1200 mV, FBVDD, and no confusion with an MP2888A.
        Bus b; b.arch = 6; b.dev = 0x1e07; b.sub = 0x3842; b.limit = 1068.75;
        for (int a : {0x20, 0x22}) { b.word(a, 0x21, 0); b.word(a, 0x24, 208); b.word(a, 0x2a, 0x55); b.word(a, 0xe1, 0xc288); }
        double lowest = 9999; b.after = [&] { const bool on = (b.word(0x20, 0xe1) & 0x2010) == 0x2010; const double mv = on ? (b.word(0x20, 0x21) & 0x1ff) * 6.25 : 1000; if (on) lowest = std::min(lowest, mv); b.word(0x20, 0x8b, unsigned(mv));
            b.word(0x22, 0x8b, (b.word(0x22, 0xe1) & 0x2010) == 0x2010 ? unsigned((b.word(0x22, 0x21) + 4) * 6.25) : 1350); };
        b.after(); auto d = make_board_voltage(b, {1, 0x20}, I2cFamily::evga_kingpin); assert(d->probe());
        assert(near(*field(d->read(false), "core").minimum, 1068.75) && d->apply({"core", 1068.75}, normal).ok && b.word(0x20, 0x21) == 171 && b.word(0x20, 0x24) == 280 && b.word(0x20, 0x2a) == 1 && b.word(0x20, 0xe1) == 0xe298);
        assert(b.log[0].first == 0x202a && b.log[1].second[0] == 192 && lowest >= 1068);
        assert(d->apply({"memory", 1400}, xoc).ok && b.word(0x22, 0x21) == 220 && d->restore().ok);
        for (int a : {0x20, 0x22}) assert(b.word(a, 0x21) == 0 && b.word(a, 0x24) == 208 && b.word(a, 0x2a) == 0x55 && b.word(a, 0xe1) == 0xc288);
        b.word(0x20, 0xe1, 0x0001); assert(!make_board_voltage(b, {1, 0x20}, I2cFamily::evga_kingpin)->probe());
    }
    { // ASUS ROG monitor chip and the two offset controllers.
        Bus b; b.arch = 3; b.sub = 0x8536u << 16 | 0x1043; b.regs = {{{0x2c, 0x1a}, {0x43}}, {{0x2c, 0x1b}, {0x10}}, {{0x2c, 0x3b}, {0}}, {{0x2c, 0x3c}, {0}}, {{0x2c, 0x3d}, {0xfe}}, {{0x2c, 0x25}, {124}}};
        auto d = make_board_voltage(b, {1, 0x2c}, I2cFamily::asus_rog); assert(d->probe()); auto v = d->read(false);
        assert(v.fields.size() == 4 && near(*field(v, "pex").value, -12.5) && field(v, "v33").stale && !field(v, "v33").writable && !v.readings.empty()); // the unreadable rail is retried, not removed
        b.regs[{0x2c, 0x3e}] = {0}; assert(field(d->read(false), "v33").writable && d->apply({"v33", 50}, normal).ok && b.byte(0x2c, 0x3e) == 10);
        assert(d->apply({"core", 50}, normal).ok && b.byte(0x2c, 0x3b) == 8 && d->apply({"core", -50}, normal).ok && b.byte(0x2c, 0x3b) == 0xf8);
        assert(d->apply({"memory", -30}, normal).ok && b.byte(0x2c, 0x3c) == 0x42 && !d->apply({"memory", 600}, xoc).ok && d->apply({"memory", 300}, xoc).ok && d->apply({"memory", 400}, xoc).ok && b.byte(0x2c, 0x3c) == 0x84); // 1598 mV measured: not above 2 V
        assert(d->restore().ok && b.byte(0x2c, 0x3b) == 0 && b.byte(0x2c, 0x3c) == 0 && b.byte(0x2c, 0x3d) == 0xfe);
        b.regs = {{{0x44, 0x4a}, {0x29}}, {{0x44, 0x0c}, {0}}, {{0x44, 0x27}, {0x1f}}}; auto u = make_board_voltage(b, {2, 0x44}, I2cFamily::asus_rog);
        assert(u->probe() && !field(u->read(false), "core").writable && !u->apply({"core", 25}, normal).ok);
        b.regs[{0x44, 0x27}] = {0x9f}; assert(u->apply({"core", 25}, normal).ok && b.byte(0x44, 0x0c) == 0x84 && u->restore().ok && b.byte(0x44, 0x0c) == 0);
    }
    { // Lost writes, foreign changes, power loss and failed restoration.
        Bus b; b.arch = 6; b.sub = 0x1b4c; b.regs = {{{8, 0x7a}, {0}}, {{8, 0x6f}, {8}}, {{8, 0x9a}, {8}}, {{8, 0x9b}, {0}}};
        auto d = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(d->probe());
        b.lose = true; assert(!d->apply({"memory", 20}, normal).ok && !d->owned()); b.lose = false;
        assert(d->apply({"memory", 20}, normal).ok); b.regs[{8, 0x6f}] = {30}; const int n = b.writes;
        assert(!d->apply({"memory", 40}, normal).ok && !d->restore().ok && b.writes == n && d->owned()); // someone else's value stays
        b.regs[{8, 0x6f}] = {8}; assert(d->restore().ok && !d->owned() && b.writes == n); // the original came back by itself
        assert(d->apply({"memory", 20}, normal).ok); b.fail_at = b.writes + 1; assert(!d->restore().ok && d->owned()); assert(d->restore().ok && b.byte(8, 0x6f) == 8);
    }
}
