// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
// Simulated boards; no GPU, DLL or bus access.
#include "../i2c_driver.h"
#include "../../src/backend/i2c.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <map>
using namespace druta::ui;
struct Bus final : ControllerIo {
    std::map<std::pair<int, int>, std::vector<uint8_t>> regs;
    std::map<int, uint8_t> index; // CHL8318
    uint32_t arch = 2, sub = 0, dev = 0; int writes = 0, reads = 0, fail_at = 0, fail_for = 3, deaf_after_write = 0; bool lose = false; std::map<std::pair<int, int>, int> missed;
    std::optional<double> limit, core; unsigned clock = 10000, taken = 0, drop_ms = 0, top = 0;
    std::vector<std::pair<int, std::vector<uint8_t>>> log;
    std::function<void()> after;
    // An MP29816: registers of each page, and what the driver says when it refuses a write.
    std::map<std::pair<int, int>, unsigned> pages; bool on = true; std::string failure;
    unsigned at(int page, int reg) { return pages[{page, reg}]; }
    bool read_paged(I2cRoute, uint8_t page, uint8_t reg, size_t n, std::vector<uint8_t>& out) override {
        ++reads; const auto f = pages.find({page, reg}); if (f == pages.end() || (page && !on)) return false;
        out = {uint8_t(f->second), uint8_t(f->second >> 8)}; return n == 2;
    }
    bool write_paged(I2cRoute, uint8_t page, uint8_t reg, const std::vector<uint8_t>& b) override {
        assert(on && reg == 0x22 && b.size() == 2); ++writes; if (!failure.empty()) return false;
        const auto old = int8_t(pages[{page, reg}] & 0xff); pages[{page, reg}] = b[0] | unsigned(b[1]) << 8;
        pages[{page, 0x8b}] = unsigned(int(pages[{page, 0x8b}]) + int8_t(b[0]) - old); if (after) after(); return true;
    }
    bool may_select() const override { return on; }
    std::string write_failure() const override { return failure; }
    bool controller_bound() const override { return true; }
    bool read_bytes(I2cRoute r, uint8_t reg, size_t n, std::vector<uint8_t>& out) override {
        ++reads; if (missed[{r.addr7, reg}] > 0) { --missed[{r.addr7, reg}]; return false; }
        const auto f = regs.find({r.addr7, reg}); if (f == regs.end() || f->second.size() < n) return false;
        out.assign(f->second.begin(), f->second.begin() + n); return true;
    }
    bool write_bytes(I2cFamily family, I2cRoute r, uint8_t reg, const std::vector<uint8_t>& b) override {
        assert(druta::backend::i2c_board_payload(uint32_t(family), r.addr7, reg, b.data(), uint32_t(b.size()))); // the core would refuse it
        ++writes; log.push_back({r.addr7 << 8 | reg, b});
        if (drop_ms && clock < taken + drop_ms) return true; // acknowledged and ignored
        if (top && b[0] > top) return true;
        taken = clock; if (deaf_after_write) missed[{r.addr7, reg}] = deaf_after_write; if (fail_at && writes >= fail_at && writes < fail_at + fail_for) return false;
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
    void sleep_ms(unsigned ms) override { clock += ms; }
    void word(int a, int r, unsigned v) { regs[{a, r}] = {uint8_t(v), uint8_t(v >> 8)}; }
    unsigned word(int a, int r) { auto& b = regs[{a, r}]; return b[0] | b[1] << 8; }
    unsigned byte(int a, int r) { return regs[{a, r}][0]; }
};
const ControllerContext normal{true, false}, xoc{true, true};
#include "../i2c_catalog.h"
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
    { // EVGA Classified, CHL8318: takeover, small steps, memory, PCIe, restore.
        Bus b; b.sub = 0x37881 << 16 | 0x3842; chl8318(b, 1000); b.word(0x32, 1, 0); b.word(0x31, 1, 2);
        auto d = make_board_voltage(b, {1, 0x46}, I2cFamily::evga_classified); assert(d->probe() && b.writes == 0);
        auto v = d->read(false); assert(v.readable && v.fields.size() == 3 && !field(v, "core").value && field(v, "core").detail == "Auto");
        assert(near(*field(v, "core").minimum, 800) && near(*field(v, "core").start, 1212.5) && near(*field(v, "core").maximum, 1300) && near(*field(v, "memory").value, 1600) && near(*field(v, "pex").value, 1178));
        assert(!d->apply({"core", 1250}, {false, false}).ok && !d->apply({"core", 790}, normal).ok && !d->apply({"core", 1400}, normal).ok && b.writes == 0);
        assert(d->apply({"core", 1275}, normal).ok); // 1212.5, 1237.5, 1262.5, 1275
        assert(b.writes == 4 && near(*field(d->read(false), "core").value, 1275) && d->owned());
        assert(!field(d->read(false), "core").start && d->apply({"core", 1100}, normal).ok && b.writes == 5);
        assert(d->apply({"memory", 1650}, normal).ok && b.word(0x32, 1) == 5 && d->apply({"pex", 1050}, normal).ok && b.word(0x31, 1) == 0);
        assert(d->apply({"core", 0, true}, normal).ok && b.index[0x6a] == 0 && !field(d->read(false), "core").value);
        assert(d->restore().ok && !d->owned() && b.word(0x32, 1) == 0 && b.word(0x31, 1) == 2);
        // A core reading that jumps around the request: the order is decided once, with every change in one of the plans.
        for (int n = 0; n < 40; ++n) {
            unsigned seen = unsigned(n) * 2654435761u; b.after = {};
            struct Jumping final : ControllerIo { // the same board, with a moving output
                Bus& b; unsigned& seen; Jumping(Bus& bus, unsigned& s) : b(bus), seen(s) {}
                bool controller_bound() const override { return true; }
                bool read_bytes(I2cRoute r, uint8_t reg, size_t n, std::vector<uint8_t>& out) override { if (r.addr7 == 0x46 && reg == 0x8b) b.word(0x46, 0x8b, linear11((seen = seen * 1103515245u + 12345u) >> 16 & 1 ? 1010 : 990)); return b.read_bytes(r, reg, n, out); }
                bool write_bytes(I2cFamily f, I2cRoute r, uint8_t reg, const std::vector<uint8_t>& d) override { return b.write_bytes(f, r, reg, d); }
                bool read_indexed(I2cRoute r, uint8_t i, uint8_t& v) override { return b.read_indexed(r, i, v); }
                std::optional<uint32_t> architecture() const override { return b.arch; }
                std::optional<double> reference_mv() const override { return {}; }
                std::optional<double> core_clock_mhz() const override { return {}; }
                uint32_t device() const override { return b.dev; }
                uint32_t subsystem() const override { return b.sub; }
                std::optional<double> rail_limit_mv(unsigned) const override { return {}; }
                void sleep_ms(unsigned) override {}
            } moving(b, seen);
            auto m = make_board_voltage(moving, {1, 0x46}, I2cFamily::evga_classified); BoardVoltagePlan first, last; assert(m->probe());
            assert(m->preview_board({{"core", 1000.0}, {"memory", 1650.0}, {"pex", 1050.0}}, normal, first, last).ok && first.state && last.state);
        }
        b.after = [&b] { b.word(0x46, 0x8b, linear11(b.index[0x6a] & 0x40 ? ((b.index[0x6a] >> 7 | b.index[0x69] << 1) + 1) * 6.25 - 20 : 1000)); }; b.after();
        // The driver's own limit replaces the generation's value, and a voltage above it is respected.
        b.limit = 1187.5; assert(near(*field(d->read(false), "core").start, 1187.5)); b.core = 1200; assert(near(*field(d->read(false), "core").start, 1200));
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
        auto v = d->read(false); assert(v.fields.size() == 3 && near(*field(v, "core").start, 1281.25) && !field(v, "memory").value && near(*field(v, "pex").value, 1341));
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
        auto v = d->read(false); assert(has(v, "msvdd") && near(*field(v, "core").start, 1100) && near(*field(v, "msvdd").start, 1100));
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
    { // GTX 980 Ti HOF: the retail BIOS names NVIDIA as the maker, and the memory controller is a chip of its own.
        const auto setup = [](Bus& b) {
            b.arch = 3; b.dev = 0x17c8; b.sub = 0x1151u << 16 | 0x10de; b.limit = 1212.5;
            b.regs = {{{8, 0x7a}, {0}}, {{8, 0x6f}, {8}}, {{8, 0x9a}, {8}}, {{8, 0x9b}, {0}}, {{0x30, 1}, {0}}};
        };
        Bus b; setup(b); b.missed[{0x30, 1}] = 2; auto d = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof);
        assert(d->probe() && has(d->read(false), "core") && field(d->read(false), "memory").step == 20 && b.writes == 0);
        assert(d->apply({"memory", 60}, normal).ok && b.byte(0x30, 1) == 3 && b.byte(8, 0x6f) == 8 && d->restore().ok && b.byte(0x30, 1) == 0);
        Bus n; setup(n); n.regs.erase({0x30, 1}); auto alone = make_board_voltage(n, {1, 8}, I2cFamily::galax_hof);
        assert(alone->probe() && has(alone->read(false), "core") && !has(alone->read(false), "memory"));
        Bus r; setup(r); r.regs.clear(); assert(!make_board_voltage(r, {1, 8}, I2cFamily::galax_hof)->probe()); // a reference card
        Bus o; setup(o); o.sub = 0x1151u << 16 | 0x1043; assert(!make_board_voltage(o, {1, 8}, I2cFamily::galax_hof)->probe());
        // 780 Ti HOF: the same, but a CHL8318 without the memory controller is some other board.
        Bus k; k.arch = 2; k.sub = 0x1051u << 16 | 0x10de; chl8318(k, 1000);
        assert(!make_board_voltage(k, {1, 0x46}, I2cFamily::galax_hof)->probe());
        k.regs[{0x30, 1}] = {0}; assert(make_board_voltage(k, {1, 0x46}, I2cFamily::galax_hof)->probe());
    }
    { // GTX 1080 HOF: the GPU may ask for more than the normal top, and the memory has a regulator of its own.
        Bus b; b.arch = 4; b.dev = 0x1b80; b.sub = 0x1b4c; b.limit = 1212.5;
        b.regs = {{{8, 0x7a}, {0}}, {{8, 0x6f}, {0}}, {{8, 0x9a}, {6}}, {{8, 0x9b}, {0xc0}}, {{8, 0x9c}, {0}}, {{0x30, 1}, {0}}};
        auto d = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(d->probe());
        const auto closed = d->read(false), open = d->read(true);
        assert(near(*field(closed, "core").minimum, 800) && near(*field(closed, "core").start, 1212.5) && near(*field(closed, "core").maximum, 1312.5));
        assert(near(*field(open, "core").start, 1212.5) && *field(open, "core").maximum > 1300);
        assert(field(closed, "memory").step == 20);
        // The memory tile stays and says what the register holds when that is not a voltage.
        assert(closed.live.size() == 2 && !closed.live[1].mv && closed.live[1].note.find("0x9C holds 0x00") != std::string::npos);
        b.regs[{8, 0x9c}] = {87}; const auto memory = d->live()[1]; assert(near(*memory.mv, 1359.375) && memory.note.empty());
        // The core can be raised without XOC, keeps that range once taken over, and returns to automatic.
        assert(d->apply({"core", 1250}, normal).ok && b.byte(8, 0x7a) == 100 && !d->apply({"core", 1325}, normal).ok);
        const auto held = d->read(false); assert(near(*field(held, "core").value, 1250) && near(*field(held, "core").maximum, 1312.5));
        assert(d->apply({"core", 0, true}, normal).ok && b.byte(8, 0x7a) == 0 && !d->owned());
        // A value below the GPU's own limit can be chosen straight from Auto, in one write.
        const int n = b.writes; assert(d->apply({"core", 900}, normal).ok && b.byte(8, 0x7a) == 72 && b.writes == n + 1);
        assert(!field(d->read(false), "core").start && d->restore().ok && b.byte(8, 0x7a) == 0 && !d->owned());
        // An ordinary limit keeps the usual top.
        b.limit = 1093.75; assert(near(*field(d->read(false), "core").maximum, 1200));
    }
    { // Galax HOF with IR35xx: absolute register and offset register models.
        Bus b; b.arch = 6; b.sub = 0xa016u << 16 | 0x1b4c; b.limit = 1068.75; b.regs = {{{8, 0x7a}, {0}}, {{8, 0x6e}, {10}}, {{8, 0x6f}, {8}}, {{8, 0x9a}, {8}}, {{8, 0x9b}, {0}}};
        auto d = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(d->probe() && near(*field(d->read(false), "core").start, 1075));
        assert(d->apply({"memory", 52}, normal).ok && b.byte(8, 0x6f) == 18 && d->apply({"memory", 0, true}, normal).ok && b.byte(8, 0x6f) == 8);
        assert(near(*field(d->read(true), "core").maximum, 2000) && !d->apply({"core", 2200}, xoc).ok);
        assert(d->apply({"core", 1100}, normal).ok && b.byte(8, 0x7a) == 88 && d->restore().ok && b.byte(8, 0x7a) == 0);
        b.arch = 3; b.dev = 0x13c0; auto o = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(o->probe());
        assert(o->apply({"core", -25}, normal).ok && b.byte(8, 0x6e) == 5 && o->restore().ok && b.byte(8, 0x6e) == 10);
        // The retail GTX 970 HOF: the GTX 980's board layout, and NVIDIA named as the maker.
        b.dev = 0x13c2; b.sub = 0x1116u << 16 | 0x10de; auto s = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(s->probe());
        assert(s->apply({"core", 25}, normal).ok && b.byte(8, 0x6e) == 15 && b.byte(8, 0x7a) == 0 && s->restore().ok && b.byte(8, 0x6e) == 10);
        // The measured output is shown, and an offset that would pass 2 V is refused.
        const auto shown = s->read(false).live; assert(shown.size() == 2 && shown[0].key == "core" && near(*shown[0].mv, 1000) && shown[1].stale); // no memory reading here
        b.regs[{8, 0x9a}] = {14}; const int writes = b.writes;
        assert(!s->apply({"core", 300}, xoc).ok && b.writes == writes && s->apply({"core", 200}, xoc).ok && b.byte(8, 0x6e) == 50 && s->restore().ok);
        // That card starts at code 0 and memory code 7: both are its own zero, and Zero must return there.
        b.regs[{8, 0x9a}] = {9}; b.regs[{8, 0x6e}] = {0}; b.regs[{8, 0x6f}] = {7}; b.missed[{8, 0x6e}] = 1;
        auto z = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(z->probe());
        const auto start = z->read(true); assert(near(*field(start, "core").value, 0) && near(*field(start, "core").minimum, 0) && near(*field(start, "core").maximum, 800));
        assert(near(*field(start, "memory").value, 0) && near(*field(start, "memory").minimum, -35));
        assert(!z->apply({"core", -5}, normal).ok && z->apply({"core", 25}, normal).ok && b.byte(8, 0x6e) == 5 && near(*field(z->read(false), "core").value, 25));
        assert(z->apply({"core", 0, true}, normal).ok && b.byte(8, 0x6e) == 0 && !z->owned());
        assert(z->apply({"memory", 50}, normal).ok && b.byte(8, 0x6f) == 17 && z->apply({"memory", 0, true}, normal).ok && b.byte(8, 0x6f) == 7);
        // A start code beyond the usual top stays reachable and is never lowered by a request for more.
        b.regs[{8, 0x6e}] = {230}; auto t = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(t->probe());
        assert(!t->apply({"core", 5}, xoc).ok && b.byte(8, 0x6e) == 230 && t->apply({"core", -25}, normal).ok && t->restore().ok && b.byte(8, 0x6e) == 230);
    }
    { // GTX 970 HOF: live voltages, load line, switching frequency, OVP and OCP.
        Bus b; b.arch = 3; b.dev = 0x13c2; b.sub = 0x1116u << 16 | 0x1b4c;
        b.regs = {{{8, 0x6e}, {0}}, {{8, 0x6f}, {7}}, {{8, 0x9a}, {0x09}}, {{8, 0x9b}, {0xaa}}, {{8, 0x9c}, {100}}, {{8, 0x73}, {0x03}}, {{8, 0x2b}, {0x57}}, {{8, 0x7d}, {0xb7}}};
        auto d = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(d->probe());
        const auto live = d->live(); // 0x9aa / 2048 V = 1.2080 V, as in the user's photo; 100 / 64 V = 1.5625 V
        assert(live.size() == 2 && live[0].key == "core" && std::abs(*live[0].mv - 1208.0) < 0.01 && live[1].key == "memory" && near(*live[1].mv, 1562.5));
        auto v = d->read(false);
        assert(near(*field(v, "loadline").value, 0) && near(*field(v, "frequency").value, 400) && near(*field(v, "ovp").value, 1) && near(*field(v, "ocp").value, 1));
        assert(field(v, "loadline").choices.size() == 16 && field(d->read(true), "frequency").choices.size() == 21 && b.writes == 0);
        // Only the field's own bits change, and only one write is sent.
        assert(d->apply({"loadline", -5}, normal).ok && b.byte(8, 0x73) == 0xf3 && d->apply({"loadline", -40}, normal).ok && b.byte(8, 0x73) == 0x83);
        assert(d->apply({"loadline", 35}, normal).ok && b.byte(8, 0x73) == 0x73 && b.writes == 3 && !d->apply({"loadline", 7}, normal).ok);
        // Every code and label in Galax's own list.
        const std::pair<int, double> galax_list[]{{31, 200.0}, {30, 214.3}, {29, 230.8}, {28, 250.0}, {27, 272.8}, {26, 300.0}, {25, 333.4}, {24, 375.1}, {23, 400.1}, {22, 428.6}, {21, 461.6},
            {20, 500.1}, {19, 545.5}, {18, 600.1}, {17, 666.8}, {15, 800.1}, {12, 1000.2}, {10, 1200.2}, {8, 1500.2}, {7, 1600.3}, {4, 2000.3}};
        const auto listed = field(d->read(true), "frequency").choices;
        for (size_t i = 0; i < listed.size(); ++i) {
            assert(std::abs(listed[i].second - galax_list[i].second) < 0.35);
            assert(d->apply({"frequency", listed[i].second}, xoc).ok && b.byte(8, 0x2b) == unsigned(0x40 | galax_list[i].first));
        }
        assert(!d->apply({"frequency", 200}, normal).ok && d->apply({"frequency", 0, true}, normal).ok && b.byte(8, 0x2b) == 0x57);
        // The value in use is listed even outside the normal range or Galax's list, and can be asked for again.
        const auto lists = [&](double khz) { const auto now = d->read(false); const auto& f = field(now, "frequency"); return std::count_if(f.choices.begin(), f.choices.end(), [&](const auto& c) { return c.second == *f.value && near(c.second, khz); }) == 1 &&
            std::is_sorted(f.choices.begin(), f.choices.end(), [](const auto& a, const auto& c) { return a.second < c.second; }); };
        for (const auto& [code, khz] : {std::pair{12, 1000.0}, {8, 1500.0}, {16, 750.0}, {31, 200.0}}) {
            b.regs[{8, 0x2b}] = {uint8_t(code)}; const int sent = b.writes; assert(lists(khz) && d->apply({"frequency", khz}, normal).ok && b.writes == sent);
        }
        b.regs[{8, 0x2b}] = {0x57}; assert(!d->apply({"frequency", 1200}, normal).ok && d->apply({"frequency", 1000}, normal).ok && d->restore().ok && b.byte(8, 0x2b) == 0x57);
        // OVP and OCP share a register: each has its own bit, off needs XOC, on does not.
        assert(!d->apply({"ovp", 0}, normal).ok && b.byte(8, 0x7d) == 0xb7);
        assert(d->apply({"ovp", 0}, xoc).ok && b.byte(8, 0x7d) == 0xb3 && d->apply({"ocp", 0}, xoc).ok && b.byte(8, 0x7d) == 0x93);
        assert(d->apply({"ovp", 1}, normal).ok && b.byte(8, 0x7d) == 0x97);
        assert(d->restore().ok && b.byte(8, 0x7d) == 0xb7 && b.byte(8, 0x73) == 0x03 && !d->owned());
        // A write that does not arrive is reported and leaves nothing behind.
        b.lose = true; assert(!d->apply({"ocp", 0}, xoc).ok && b.byte(8, 0x7d) == 0xb7); b.lose = false;
        // A memory offset that would pass 2 V is refused, a missing reading keeps the core one.
        b.regs[{8, 0x9c}] = {126}; assert(!d->apply({"memory", 100}, normal).ok && d->apply({"memory", 30}, normal).ok && d->restore().ok);
        b.regs.erase({8, 0x9c}); const auto partial = d->live(); assert(partial.size() == 2 && partial[0].mv && !partial[1].mv && partial[1].stale);
        b.dev = 0x1380; auto old = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(old->probe() && has(old->read(false), "loadline") && !has(old->read(false), "ovp"));
    }
    { // Profiles: voltages up before the clocks, down after them, also from one profile to the next.
        Bus b; b.arch = 4; b.sub = 0x119eu << 16 | 0x1b4c; b.regs = {{{8, 0x7a}, {0}}, {{8, 0x6f}, {8}}, {{8, 0x73}, {0x03}}, {{8, 0x2b}, {0x57}}, {{8, 0x7d}, {0xb7}}, {{8, 0x9c}, {87}}};
        b.after = [&] { const int code = b.byte(8, 0x7a); const unsigned raw = unsigned((code ? code * 12.5 : 1050) * 2.048); b.regs[{8, 0x9a}] = {uint8_t(raw >> 8)}; b.regs[{8, 0x9b}] = {uint8_t(raw)}; };
        b.after(); auto d = make_board_voltage(b, {1, 8}, I2cFamily::galax_hof); assert(d->probe());
        BoardVoltageValues stock, held; bool needs_xoc = true; BoardVoltagePlan first, last; std::vector<BoardVoltageReceipt> receipts;
        const auto journal = [&](const BoardVoltageReceipt& r) { receipts.push_back(r); };
        assert(d->capture_board(stock, needs_xoc).ok && !needs_xoc && stock.size() == 6 && std::none_of(stock.begin(), stock.end(), [](const auto& v) { return v.second.has_value(); }));
        // A stock profile on a stock card is no work at all.
        assert(d->preview_board(stock, normal, first, last).ok && !last.state && d->apply_board(first, normal, journal).ok && b.writes == 0 && receipts.empty());
        const BoardVoltageValues high{{"loadline", 5.0}, {"core", 1200.0}, {"memory", 30.0}, {"frequency", {}}, {"ovp", {}}, {"ocp", {}}}, low{{"core", 1100.0}, {"memory", 10.0}, {"loadline", {}}};
        assert(!d->preview_board(high, {false, false}, first, last).ok && !d->preview_board({{"nothing", 1.0}}, normal, first, last).ok && d->preview_board({{"nothing", {}}}, normal, first, last).ok);
        assert(d->preview_board(high, normal, first, last).ok && !last.state && b.writes == 0 && d->apply_board(first, normal, journal).ok && receipts.size() == 1);
        assert(b.byte(8, 0x7a) == 96 && b.byte(8, 0x6f) > 8 && b.byte(8, 0x73) == 0x13 && b.log[0].first == 0x873 && d->verify_board(first).ok); // the load line first
        const auto high_regs = b.regs; assert(d->capture_board(held, needs_xoc).ok && !needs_xoc && near(*held[0].second, 1200));
        // The next profile asks for less: nothing before the clocks, and not a guess where a rail goes back.
        assert(d->preview_board(low, normal, first, last).ok && last.state && d->apply_board(first, normal, journal).ok && b.regs == high_regs && receipts.size() == 1);
        assert(d->apply_board(last, normal, journal).ok && b.byte(8, 0x7a) == 88 && b.byte(8, 0x73) == 0x03 && receipts.size() == 2 && d->verify_board(first).ok);
        // Undo goes back profile by profile.
        assert(d->restore_board(receipts[1], normal).ok && b.regs == high_regs && d->verify_board(receipts[0], false).ok);
        assert(!d->restore_board(receipts[0], {false, false}).ok && b.regs == high_regs);
        assert(d->restore_board(receipts[0], normal).ok && b.byte(8, 0x7a) == 0 && b.byte(8, 0x6f) == 8 && b.byte(8, 0x73) == 0x03 && !d->owned() && d->verify_board(receipts[0], true).ok);
        // Memory up and core down in one profile come apart.
        assert(d->apply({"core", 1200}, normal).ok && d->preview_board({{"core", 1100.0}, {"memory", 30.0}}, normal, first, last).ok && last.state);
        assert(d->apply_board(first, normal, {}).ok && b.byte(8, 0x7a) == 96 && b.byte(8, 0x6f) > 8 && d->apply_board(last, normal, {}).ok && b.byte(8, 0x7a) == 88);
        // The stock profile gives the rails back.
        assert(d->preview_board(stock, normal, first, last).ok && d->apply_board(first, normal, {}).ok && (!last.state || d->apply_board(last, normal, {}).ok) && b.byte(8, 0x7a) == 0 && b.byte(8, 0x6f) == 8 && !d->owned());
        // Values outside the normal range say what they need, and are saved with that note.
        const auto refused = d->preview_board({{"core", 1300.0}}, normal, first, last); assert(!refused.ok && refused.message.find("needs XOC") != std::string::npos);
        assert(d->preview_board({{"core", 1300.0}}, xoc, first, last).ok && d->apply_board(first, xoc, {}).ok && d->capture_board(held, needs_xoc).ok && needs_xoc && d->restore().ok);
        // Protections are switched off before the voltage rises, and on after everything else.
        b.log.clear(); assert(d->preview_board({{"core", 1200.0}, {"ovp", 0.0}}, xoc, first, last).ok && !last.state && d->apply_board(first, xoc, {}).ok && b.log[0].first == 0x87d);
        b.log.clear(); assert(d->preview_board(stock, normal, first, last).ok && last.state && d->apply_board(first, normal, {}).ok && d->apply_board(last, normal, {}).ok && b.log.back().first == 0x87d && b.byte(8, 0x7d) == 0xb7 && !d->owned());
        // A change by another program after the check stops the load, a failed write leaves a usable receipt.
        assert(d->preview_board(high, normal, first, last).ok); b.regs[{8, 0x7a}] = {90}; const int sent = b.writes; const auto raced = d->apply_board(first, normal, {}); assert(!raced.ok && b.byte(8, 0x7a) == 90 && b.writes <= sent + 1);
        b.regs[{8, 0x7a}] = {0}; assert(d->restore().ok && d->preview_board(high, normal, first, last).ok); receipts.clear(); b.fail_at = b.writes + 3;
        assert(!d->apply_board(first, normal, journal).ok && receipts.size() == 1); b.fail_at = 0;
        if (d->read(true).recovery) assert(d->restore().ok); else assert(d->restore_board(receipts[0], normal).ok);
        assert(b.byte(8, 0x7a) == 0 && b.byte(8, 0x6f) == 8 && b.byte(8, 0x73) == 0x03 && !d->owned());
    }
    { // The board maker's family comes first in a scan; other makers and unknown generations keep the full scan.
        const auto first = i2c_family_for_board;
        assert(first(0x11161b4c, 0x13c2, {}) == I2cFamily::galax_hof && first(0x00001043, 0x1b06, 4) == I2cFamily::asus_rog);
        assert(first(0x00001462, 0x100a, 2) == I2cFamily::chl8318 && first(0x00001462, 0x1b06, 4) == I2cFamily::unknown && first(0x00001462, 0x100a, {}) == I2cFamily::unknown);
        assert(first(0x00003842, 0x13c0, 3) == I2cFamily::evga_classified && first(0x00003842, 0x1e07, 6) == I2cFamily::evga_kingpin && first(0x00003842, 0x2204, 7) == I2cFamily::icx);
        assert(first(0x115110de, 0x17c8, 3) == I2cFamily::unknown);
    }
    { // MSI Lightning: both memory chips, and a plain CHL8318 board of another maker.
        Bus b; b.sub = 0x2836u << 16 | 0x1462; chl8318(b, 1000); b.regs[{0x30, 1}] = {0}; b.regs[{0x30, 2}] = {129};
        auto d = make_board_voltage(b, {1, 0x46}, I2cFamily::chl8318); assert(d->probe()); auto v = d->read(false);
        assert(near(*field(v, "pex").value, 200) && d->apply({"memory", 60}, normal).ok && b.byte(0x30, 1) == 6 && d->apply({"memory", -60}, normal).ok && b.byte(0x30, 1) == 66);
        assert(*field(v, "memory").step == 10 && *field(v, "memory").step_below == 50); // uP6262: 10 mV up, 50 mV down
        b.log.clear(); assert(d->apply({"pex", 30}, normal).ok && b.log[0].second[0] == 0 && b.byte(0x30, 2) == 3); // through zero
        assert(d->restore().ok && b.byte(0x30, 1) == 0 && b.byte(0x30, 2) == 129);
        b.regs[{8, 0x92}] = {0x43}; b.regs[{8, 0x8c}] = {0x16}; b.regs[{8, 0x62}] = {0}; b.regs[{8, 0x64}] = {0}; b.regs[{8, 0x44}] = {0xac}; b.regs[{8, 0x4b}] = {0x77};
        auto e = make_board_voltage(b, {1, 0x46}, I2cFamily::chl8318); assert(e->probe());
        assert(e->apply({"vddci", 1100}, normal).ok && b.byte(8, 0x64) == 127 && e->apply({"memory", 1600}, normal).ok && b.byte(8, 0x62) == 207 && e->restore().ok && b.byte(8, 0x62) == 0);
        b.sub = 0x1569; auto plain = make_board_voltage(b, {1, 0x46}, I2cFamily::chl8318); assert(plain->probe() && plain->read(false).fields.size() == 1);
    }
    { // GTX 200 VT1165: four setpoints, the start is the highest of them, each restored to its own value.
        Bus b; b.arch = 80; b.regs = {{{0x70, 0x1a}, {0x0a}}, {{0x70, 0x15}, {49}}, {{0x70, 0x16}, {52}}, {{0x70, 0x17}, {56}}, {{0x70, 0x18}, {58}}};
        auto d = make_board_voltage(b, {2, 0x70}, I2cFamily::vt1165); assert(d->probe() && near(*field(d->read(false), "core").start, 1175));
        assert(d->apply({"core", 1100}, normal).ok && b.byte(0x70, 0x18) == 52 && d->restore().ok && b.byte(0x70, 0x18) == 58 && d->apply({"core", 1200}, normal).ok);
        for (int r = 0x15; r <= 0x18; ++r) assert(b.byte(0x70, r) == 60);
        assert(d->restore().ok && b.byte(0x70, 0x15) == 49 && b.byte(0x70, 0x18) == 58);
    }
    { // MATRIX GTX 285: one core offset in four registers, and a memory offset that only goes down.
        Bus b; b.arch = 80; b.sub = 0x82f9u << 16 | 0x1043; b.regs = {{{0x46, 4}, {0}}, {{0x46, 5}, {0}}, {{0x46, 6}, {0}}, {{0x46, 7}, {0}}, {{0x30, 2}, {0}}};
        auto d = make_board_voltage(b, {1, 0x46}, I2cFamily::asus_rog); assert(d->probe()); const auto v = d->read(false);
        assert(v.fields.size() == 2 && near(*field(v, "core").value, 0) && near(*field(v, "core").minimum, -250) && near(*field(v, "core").maximum, 150));
        assert(d->apply({"core", 50}, normal).ok); for (int r = 4; r <= 7; ++r) assert(b.byte(0x46, r) == 0x88);
        assert(d->apply({"core", -100}, normal).ok); for (int r = 4; r <= 7; ++r) assert(b.byte(0x46, r) == 0x10);
        assert(!d->apply({"core", 200}, normal).ok && d->apply({"core", 200}, xoc).ok && b.byte(0x46, 7) == 0xa0 && !d->apply({"core", 650}, xoc).ok);
        assert(d->apply({"memory", -50}, normal).ok && b.byte(0x30, 2) == 65 && !d->apply({"memory", 10}, normal).ok);
        assert(d->apply({"memory", 100}, xoc).ok && b.byte(0x30, 2) == 10 && !d->apply({"memory", 110}, xoc).ok);
        assert(d->restore().ok && b.byte(0x30, 2) == 0); for (int r = 4; r <= 7; ++r) assert(b.byte(0x46, r) == 0);
        // One register that does not take its value brings all four back.
        b.fail_at = b.writes + 3; assert(!d->apply({"core", 25}, normal).ok); for (int r = 4; r <= 7; ++r) assert(b.byte(0x46, r) == 0); b.fail_at = 0;
        // Four different values from another program: the highest one counts, and each comes back.
        b.regs[{0x46, 6}] = {0x84}; d = make_board_voltage(b, {1, 0x46}, I2cFamily::asus_rog);
        assert(d->probe() && near(*field(d->read(false), "core").value, 25) && d->apply({"core", 50}, normal).ok && d->restore().ok && b.byte(0x46, 6) == 0x84 && b.byte(0x46, 4) == 0);
        // Another ASUS card needs the chip's own numbers, and gets no memory rail; a silent bus or another generation is no match.
        b.sub = 0x8300u << 16 | 0x1043; assert(!make_board_voltage(b, {1, 0x46}, I2cFamily::asus_rog)->probe());
        b.regs[{0x46, 0xb2}] = {1}; b.regs[{0x46, 0x0f}] = {0x11}; d = make_board_voltage(b, {1, 0x46}, I2cFamily::asus_rog);
        assert(d->probe() && d->read(false).fields.size() == 1);
        b.arch = 2; assert(!make_board_voltage(b, {1, 0x46}, I2cFamily::asus_rog)->probe());
        b.arch = 80; b.sub = 0x82e8u << 16 | 0x1043; for (int r = 4; r <= 7; ++r) b.regs[{0x46, r}] = {0xff};
        b.regs.erase({0x30, 2}); assert(!make_board_voltage(b, {1, 0x46}, I2cFamily::asus_rog)->probe());
    }
    { // EVGA K|NGP|N RTX 2080 Ti: takeover at 1200 mV, FBVDD, and no confusion with an MP2888A.
        Bus b; b.arch = 6; b.dev = 0x1e07; b.sub = 0x3842; b.limit = 1068.75;
        for (int a : {0x20, 0x22}) { b.word(a, 0x21, 0); b.word(a, 0x24, 208); b.word(a, 0x2a, 0x55); b.word(a, 0xe1, 0xc288); }
        double lowest = 9999; b.after = [&] { const bool on = (b.word(0x20, 0xe1) & 0x2010) == 0x2010; const double mv = on ? (b.word(0x20, 0x21) & 0x1ff) * 6.25 : 1000; if (on) lowest = std::min(lowest, mv); b.word(0x20, 0x8b, unsigned(mv));
            b.word(0x22, 0x8b, (b.word(0x22, 0xe1) & 0x2010) == 0x2010 ? unsigned((b.word(0x22, 0x21) + 4) * 6.25) : 1350); };
        b.after(); auto d = make_board_voltage(b, {1, 0x20}, I2cFamily::evga_kingpin); assert(d->probe());
        assert(near(*field(d->read(false), "core").start, 1068.75) && d->apply({"core", 1068.75}, normal).ok && b.word(0x20, 0x21) == 171 && b.word(0x20, 0x24) == 280 && b.word(0x20, 0x2a) == 1 && b.word(0x20, 0xe1) == 0xe298);
        assert(b.log[0].first == 0x202a && b.log[1].second[0] == 192 && lowest >= 1068);
        assert(d->apply({"memory", 1400}, xoc).ok && b.word(0x22, 0x21) == 220 && d->restore().ok);
        for (int a : {0x20, 0x22}) assert(b.word(a, 0x21) == 0 && b.word(a, 0x24) == 208 && b.word(a, 0x2a) == 0x55 && b.word(a, 0xe1) == 0xc288);
        b.word(0x20, 0xe1, 0x0001); assert(!make_board_voltage(b, {1, 0x20}, I2cFamily::evga_kingpin)->probe());
    }
    { // ASUS ROG monitor chip and the two offset controllers.
        Bus b; b.arch = 3; b.sub = 0x8536u << 16 | 0x1043; b.regs = {{{0x2c, 0x1a}, {0x43}}, {{0x2c, 0x1b}, {0x10}}, {{0x2c, 0x3b}, {0}}, {{0x2c, 0x3c}, {0}}, {{0x2c, 0x3d}, {0xfe}}, {{0x2c, 0x25}, {124}}, {{0x2c, 0x26}, {82}}, {{0x2c, 0x27}, {128}}};
        auto d = make_board_voltage(b, {1, 0x2c}, I2cFamily::asus_rog); assert(d->probe()); auto v = d->read(false);
        assert(v.fields.size() == 4 && near(*field(v, "pex").value, -20) && field(v, "v33").stale && !field(v, "v33").writable && v.live.size() == 4 && !v.live[0].mv && near(*v.live[1].mv, 1598.4375) && near(*v.live[2].mv, 1057.03125) && near(*v.live[3].mv, 3300) && v.readings.empty()); // the unreadable rail is retried, not removed
        b.regs[{0x2c, 0x3e}] = {0}; assert(field(d->read(false), "v33").writable && d->apply({"v33", 50}, normal).ok && b.byte(0x2c, 0x3e) == 5);
        assert(field(v, "pex").detail.find("Press Zero") != std::string::npos);
        assert(d->apply({"pex", 40}, normal).ok && b.byte(0x2c, 0x3d) == 4 && d->apply({"core", 50}, normal).ok && b.byte(0x2c, 0x3b) == 8);
        // Nothing below zero, also with XOC: a GTX 780 Ti answered PEX -10 mV with 1.3 V.
        const int kept_writes = b.writes;
        for (const char* key : {"core", "memory", "pex", "v33"}) assert(*field(d->read(true), key).minimum == 0 && !d->apply({key, -10}, normal).ok && !d->apply({key, -10}, xoc).ok);
        assert(b.writes == kept_writes);
        assert(!d->apply({"memory", 600}, xoc).ok && d->apply({"memory", 300}, xoc).ok && b.byte(0x2c, 0x3c) == 30 && d->apply({"memory", 400}, xoc).ok && b.byte(0x2c, 0x3c) == 40); // 1598 mV measured: not above 2 V
        assert(d->restore().ok && b.byte(0x2c, 0x3b) == 0 && b.byte(0x2c, 0x3c) == 0 && b.byte(0x2c, 0x3d) == 0); // never back to a code below zero
        // An output that rises by more than was asked gets its previous setting back.
        b.after = [&b] { b.regs[{0x2c, 0x26}] = {uint8_t(b.byte(0x2c, 0x3d) ? 101 : 82)}; };
        const auto rose = d->apply({"pex", 10}, normal); assert(!rose.ok && !rose.recovery_pending && rose.message.find("more than was asked") != std::string::npos && b.byte(0x2c, 0x3d) == 0 && !d->owned());
        b.after = [&b] { b.regs[{0x2c, 0x26}] = {uint8_t(82 + b.byte(0x2c, 0x3d) * 1024 / 1320)}; }; assert(d->apply({"pex", 50}, normal).ok && d->apply({"pex", 0}, normal).ok);
        b.after = {}; b.regs.erase({0x2c, 0x26}); assert(d->apply({"pex", 20}, normal).ok && d->restore().ok); // no reading, no refusal
        // One failed reading does not lift the 2 V limit: 1598 mV were measured before.
        d = make_board_voltage(b, {1, 0x2c}, I2cFamily::asus_rog); assert(d->probe()); b.regs.erase({0x2c, 0x25}); const int quiet = b.writes;
        assert(!d->apply({"memory", 600}, xoc).ok && b.writes == quiet && d->apply({"memory", 300}, xoc).ok && d->restore().ok);
        b.regs = {{{0x44, 0x4a}, {0x29}}, {{0x44, 0x0c}, {0}}, {{0x44, 0x27}, {0x1f}}}; auto u = make_board_voltage(b, {2, 0x44}, I2cFamily::asus_rog);
        assert(u->probe() && !field(u->read(false), "core").writable && !u->apply({"core", 25}, normal).ok);
        // What the switched-off rail already has is no change, so a saved profile still loads; a change is refused.
        BoardVoltagePlan first, last; for (const uint8_t zero : {uint8_t(0x80), uint8_t(0)}) {
            b.regs[{0x44, 0x0c}] = {zero}; const int quiet_writes = b.writes;
            assert(u->preview_board({{"core", std::nullopt}}, normal, first, last).ok && u->preview_board({{"core", 0.0}}, normal, first, last).ok);
            assert(u->reset_board(normal, false).ok && b.writes == quiet_writes);
        }
        assert(!u->preview_board({{"core", 25.0}}, normal, first, last).ok && !u->apply({"core", 25}, normal).ok);
        b.regs[{0x44, 0x27}] = {0x9f}; assert(u->apply({"core", 25}, normal).ok && b.byte(0x44, 0x0c) == 0x84 && u->restore().ok && b.byte(0x44, 0x0c) == 0);
    }
    { // Reset to stock: also offsets that were there before Druta connected, and nothing to give back afterwards.
        Bus b; b.arch = 2; b.sub = 0x84aau << 16 | 0x1043; b.regs = {{{0x2c, 0x1a}, {0x43}}, {{0x2c, 0x1b}, {0x10}}, {{0x2c, 0x3b}, {8}}, {{0x2c, 0x3c}, {5}}, {{0x2c, 0x3d}, {0xfe}}, {{0x2c, 0x3e}, {0}}};
        auto d = make_board_voltage(b, {1, 0x2c}, I2cFamily::asus_rog); assert(d->probe());
        assert(!d->reset_board({false, false}, false).ok && b.writes == 0); // I2C rail off
        assert(d->apply({"memory", 100}, normal).ok && b.byte(0x2c, 0x3c) == 10); const int n = b.writes;
        assert(d->reset_board(normal, true).ok && b.writes == n + 1 && b.byte(0x2c, 0x3d) == 0 && b.byte(0x2c, 0x3b) == 8 && b.byte(0x2c, 0x3c) == 10); // only what rises
        assert(d->reset_board(normal, false).ok && !d->owned() && b.byte(0x2c, 0x3b) == 0 && b.byte(0x2c, 0x3c) == 0 && b.writes == n + 3);
        assert(d->restore().ok && d->reset_board(normal, false).ok && b.writes == n + 3 && b.byte(0x2c, 0x3c) == 0);
        // A changed rail that no longer answers is a failure and stays owned; the others are still reset.
        assert(d->apply({"memory", 50}, normal).ok && d->apply({"core", 50}, normal).ok); const auto kept = b.regs[{0x2c, 0x3c}]; b.regs.erase({0x2c, 0x3c});
        assert(!d->reset_board(normal, false).ok && d->owned() && b.byte(0x2c, 0x3b) == 0);
        b.regs[{0x2c, 0x3c}] = kept; assert(d->reset_board(normal, false).ok && !d->owned() && b.byte(0x2c, 0x3c) == 0);
        b.regs.erase({0x2c, 0x3e}); assert(d->reset_board(normal, false).ok); // never touched and silent: no reason to fail
    }
    { // Reset where stock is not zero: the PCIe voltage a board starts with stays, a leftover fixed core voltage goes.
        Bus b; b.sub = 0x37881 << 16 | 0x3842; chl8318(b, 1000); b.word(0x32, 1, 0); b.word(0x31, 1, 2); b.index[0x69] = 100; b.index[0x6a] = 0x40; b.after();
        auto d = make_board_voltage(b, {1, 0x46}, I2cFamily::evga_classified); assert(d->probe() && field(d->read(false), "core").value);
        assert(d->apply({"pex", 1050}, normal).ok && d->reset_board(normal, false).ok && !d->owned() && b.word(0x31, 1) == 2 && !field(d->read(false), "core").value);
    }
    { // A chip that is slow after a write, as on the user's GTX 780 Ti, and one that stays silent for longer.
        Bus b; b.arch = 2; b.sub = 0x84aau << 16 | 0x1043; b.regs = {{{0x2c, 0x1a}, {0x43}}, {{0x2c, 0x1b}, {0x10}}, {{0x2c, 0x3b}, {0}}, {{0x2c, 0x3c}, {0}}, {{0x2c, 0x3d}, {0}}, {{0x2c, 0x3e}, {0}}};
        auto d = make_board_voltage(b, {1, 0x2c}, I2cFamily::asus_rog); assert(d->probe());
        b.deaf_after_write = 7; assert(d->apply({"memory", 30}, normal).ok && b.byte(0x2c, 0x3c) == 3 && b.writes == 2);
        b.deaf_after_write = 900; const auto lost = d->apply({"memory", 40}, normal); assert(!lost.ok && lost.recovery_pending);
        b.deaf_after_write = 0; b.missed[{0x2c, 0x3c}] = 100; assert(d->read(false).recovery && !d->apply({"core", 25}, normal).ok);
        b.missed.clear(); const auto back = d->read(false); assert(!back.recovery && back.owned && near(*field(back, "memory").value, 40)); // it answers again: nothing is uncertain
        assert(d->apply({"core", 25}, normal).ok && d->restore().ok && b.byte(0x2c, 0x3c) == 0 && b.byte(0x2c, 0x3b) == 0);
        // A refused write is repeated, an unknown value keeps the lock.
        b.fail_at = b.writes + 1; b.fail_for = 2; const int n = b.writes; assert(d->apply({"memory", 20}, normal).ok && b.writes == n + 3 && b.byte(0x2c, 0x3c) == 2); b.fail_at = 0;
        b.deaf_after_write = 900; assert(!d->apply({"memory", 30}, normal).ok); b.deaf_after_write = 0; b.missed.clear(); b.regs[{0x2c, 0x3c}] = {9};
        assert(d->read(false).recovery && !d->apply({"core", 25}, normal).ok); b.regs[{0x2c, 0x3c}] = {3}; assert(!d->read(false).recovery && d->restore().ok);
    }
    for (const unsigned quiet : {300u, 900u}) { // The same chip acknowledges and ignores writes that follow one it took: +100 mV stopped at 20 or 40 mV.
        Bus b; b.arch = 2; b.sub = 0x84aau << 16 | 0x1043; b.regs = {{{0x2c, 0x1a}, {0x43}}, {{0x2c, 0x1b}, {0x10}}, {{0x2c, 0x3b}, {0}}, {{0x2c, 0x3c}, {0}}, {{0x2c, 0x3d}, {0}}, {{0x2c, 0x3e}, {0}}};
        auto d = make_board_voltage(b, {1, 0x2c}, I2cFamily::asus_rog); assert(d->probe()); b.drop_ms = quiet;
        for (const double from : {0.0, 20.0, 40.0}) {
            assert(d->apply({"memory", from}, normal).ok && d->apply({"memory", 100}, normal).ok && b.byte(0x2c, 0x3c) == 10 && near(*field(d->read(false), "memory").value, 100));
            assert(d->apply({"memory", 0, true}, normal).ok && b.byte(0x2c, 0x3c) == 0 && !d->owned());
        }
        assert(d->apply({"core", 100}, normal).ok && b.byte(0x2c, 0x3b) == 16 && d->restore().ok && b.byte(0x2c, 0x3b) == 0);
        // A value it never takes: the message says so, and the previous setting is back, not one from halfway.
        b.top = 5; assert(d->apply({"memory", 10}, normal).ok); const auto capped = d->apply({"memory", 100}, normal);
        assert(!capped.ok && !capped.recovery_pending && capped.message.find("stayed at") != std::string::npos && capped.message.find("previous setting is back") != std::string::npos && b.byte(0x2c, 0x3c) == 1);
        b.top = 0; assert(d->restore().ok && b.byte(0x2c, 0x3c) == 0);
    }
    { // A rail that starts below zero: neither a failed change nor Undo writes that code back, and a profile does not save it.
        const auto setup = [](Bus& b) { b.arch = 2; b.sub = 0x84aau << 16 | 0x1043; b.regs = {{{0x2c, 0x1a}, {0x43}}, {{0x2c, 0x1b}, {0x10}}, {{0x2c, 0x3b}, {0xff}}, {{0x2c, 0x3c}, {0}}, {{0x2c, 0x3d}, {0xff}}, {{0x2c, 0x3e}, {0}}, {{0x2c, 0x26}, {101}}}; };
        Bus b; setup(b); auto d = make_board_voltage(b, {1, 0x2c}, I2cFamily::asus_rog); assert(d->probe());
        b.after = [&b] { b.regs[{0x2c, 0x26}] = {uint8_t(b.byte(0x2c, 0x3d) ? 140 : 82)}; }; // every step up reads far too high
        const auto rose = d->apply({"pex", 20}, normal); assert(!rose.ok && !rose.recovery_pending && b.byte(0x2c, 0x3d) == 0 && !d->owned());
        assert(rose.message.find("at zero") != std::string::npos);
        BoardVoltageValues values; bool needs_xoc = true; assert(d->capture_board(values, needs_xoc).ok && !needs_xoc && values[0].first == "core" && !values[0].second);
        Bus u; setup(u); auto e = make_board_voltage(u, {1, 0x2c}, I2cFamily::asus_rog); assert(e->probe());
        BoardVoltagePlan first, last; BoardVoltageReceipt receipt; const auto keep = [&](const BoardVoltageReceipt& r) { receipt = r; };
        assert(e->preview_board({{"core", 25.0}}, normal, first, last).ok && e->apply_board(first, normal, keep).ok && u.byte(0x2c, 0x3b) == 4);
        assert(e->restore_board(receipt, normal).ok && u.byte(0x2c, 0x3b) == 0 && e->verify_board(receipt, true).ok);
        // Going up from a code below zero passes through zero, never through another one below it; Zero is not undone by Release.
        Bus g; setup(g); g.regs[{0x2c, 0x3b}] = {0xf0}; g.regs[{0x2c, 0x3d}] = {0xfb}; auto h = make_board_voltage(g, {1, 0x2c}, I2cFamily::asus_rog); assert(h->probe());
        assert(h->apply({"core", 50}, normal).ok && g.byte(0x2c, 0x3b) == 8 && h->apply({"pex", 20}, normal).ok && g.byte(0x2c, 0x3d) == 2);
        for (const auto& w : g.log) assert(w.second[0] < 0x80);
        assert(h->restore().ok); g.regs[{0x2c, 0x3c}] = {10}; assert(h->apply({"memory", 0, true}, normal).ok && !h->owned() && h->restore().ok && g.byte(0x2c, 0x3c) == 0);
        // A write that never took leaves the untouched rail free, whatever it started at.
        Bus r; setup(r); auto f = make_board_voltage(r, {1, 0x2c}, I2cFamily::asus_rog); assert(f->probe());
        r.missed[{0x2c, 0x1a}] = 0; r.reads = 0; r.lose = true; assert(!f->apply({"core", 25}, normal).ok && r.byte(0x2c, 0x3b) == 0xff);
    }
    { // One missed identity answer does not empty the page.
        Bus b; b.arch = 2; b.sub = 0x84aau << 16 | 0x1043; b.regs = {{{0x2c, 0x1a}, {0x43}}, {{0x2c, 0x1b}, {0x10}}, {{0x2c, 0x3b}, {0}}, {{0x2c, 0x3c}, {0}}, {{0x2c, 0x3d}, {0}}, {{0x2c, 0x3e}, {0}}, {{0x2c, 0x25}, {124}}};
        auto d = make_board_voltage(b, {1, 0x2c}, I2cFamily::asus_rog); assert(d->probe()); b.missed[{0x2c, 0x1a}] = 3;
        const auto v = d->read(false); assert(v.readable && v.fields.size() == 4 && !v.live.empty());
        // The message about a refused value needs the register to answer.
        b.drop_ms = 0; b.deaf_after_write = 900; const auto silent = d->apply({"memory", 10}, normal);
        assert(!silent.ok && silent.message.find("stayed at") == std::string::npos);
    }
    { // A fixed rail on Auto starts at its present voltage, not at the lowest one allowed.
        Bus b; b.arch = 2; b.sub = 0x1462; b.regs = {{{0x08, 0x92}, {0x43}}, {{0x08, 0x8c}, {0x16}}, {{0x08, 0x62}, {0}}, {{0x08, 0x64}, {0}}, {{0x08, 0x44}, {207}}, {{0x08, 0x4b}, {111}}};
        chl8318(b, 1000); auto d = make_board_voltage(b, {1, 0x46}, I2cFamily::chl8318); assert(d->probe()); const auto v = d->read(false);
        assert(!field(v, "memory").value && near(*field(v, "memory").start, 1600) && near(*field(v, "vddci").start, 1000) && b.writes == 0);
        b.regs[{0x08, 0x44}] = {200}; assert(near(*field(d->read(false), "memory").start, 1600)); // the slider does not follow the output
    }
    { // MP29816: core on page 0, memory on page 1, MSVDD on the MP2988 beside it.
        const auto setup = [](Bus& b) { b.arch = 10; b.sub = 0x53031462; b.regs = {{{0x26, 0xad}, {4, 0x16, 0xa8, 2, 0}}, {{0x22, 0x27}, {0x25}}, {{0x22, 0x28}, {0x98}}, {{0x22, 0x41}, {0, 0}}, {{0x22, 0x43}, {0x10}}, {{0x22, 0x8b}, {72}}};
            b.pages = {{{0, 0x29}, 0x0420}, {{0, 0x22}, 0xa500}, {{0, 0x8b}, 0xa000 | 161}, {{1, 0x29}, 0x0400}, {{1, 0x22}, 0xb600}, {{1, 0x8b}, 240}}; };
        Bus b; setup(b); auto d = make_board_voltage(b, {1, 0x26}, I2cFamily::mp29816); assert(d->probe() && b.writes == 0); auto v = d->read(false);
        assert(v.fields.size() == 3 && v.live.size() == 3 && !v.needs_verification && near(*v.live[0].mv, 805) && near(*v.live[1].mv, 1200) && near(*v.live[2].mv, 900) && v.live[0].key == "core");
        assert(near(*field(v, "core").value, 0) && *field(v, "core").maximum == 100 && !field(v, "msvdd").value);
        assert(d->apply({"core", 60}, normal).ok && b.at(0, 0x22) == 0xa50c && b.writes == 3 && near(*d->live()[0].mv, 865)); // 25 mV at a time, the high byte stays
        assert(d->apply({"memory", -20}, normal).ok && b.at(1, 0x22) == 0xb6fc && near(*field(d->read(false), "memory").value, -20));
        assert(!d->apply({"core", 105}, normal).ok && d->apply({"core", 105}, xoc).ok);
        assert(d->restore().ok && b.at(0, 0x22) == 0xa500 && b.at(1, 0x22) == 0xb600 && !d->owned());
        // Never above 2 V, whatever the offset register can hold.
        b.pages[{0, 0x8b}] = 300; const int n = b.writes; assert(!d->apply({"core", 505}, xoc).ok && b.writes == n); b.pages[{0, 0x8b}] = 161;
        // MSVDD: the voltage is written before the override starts, and the override ends first.
        b.limit = 1050; b.after = [&b] { b.regs[{0x22, 0x8b}] = {uint8_t(b.byte(0x22, 0x43) & 1 ? b.word(0x22, 0x41) / 2 : 72)}; }; b.log.clear();
        assert(d->apply({"msvdd", 1000}, normal).ok && b.word(0x22, 0x41) == 160 && b.byte(0x22, 0x43) == 0x11);
        assert(b.log[0].first == 0x2241 && near(*field(d->read(false), "msvdd").value, 1000));
        b.log.clear(); assert(d->apply({"msvdd", 0, true}, normal).ok && b.log[0].first == 0x2243 && b.byte(0x22, 0x43) == 0x10 && !d->owned());
        // A refused write tells why, and nothing is held.
        b.failure = "The NVIDIA driver refused the I2C write (status -1)"; const auto no = d->apply({"core", 5}, normal);
        assert(!no.ok && !no.recovery_pending && !d->owned() && no.message.find("driver refused") != std::string::npos && b.at(0, 0x22) == 0xa500);
    }
    { // With I2C off the other page is not selected: its row waits, the core still shows. A scale without a known step only shows voltages.
        Bus b; b.arch = 10; b.on = false; b.regs = {{{0x30, 0xad}, {4, 0x16, 0xa8, 2, 0}}};
        b.pages = {{{0, 0x29}, 0x0420}, {{0, 0x22}, 0}, {{0, 0x8b}, 208}, {{1, 0x29}, 0x0400}, {{1, 0x22}, 0}, {{1, 0x8b}, 240}};
        auto d = make_board_voltage(b, {2, 0x30}, I2cFamily::mp29816); assert(d->probe()); auto v = d->read(false);
        assert(v.fields.size() == 2 && field(v, "memory").stale && !field(v, "core").stale && near(*v.live[0].mv, 1040) && !v.live[1].mv && v.live[1].note.find("XOC + Rail + I2C") != std::string::npos);
        b.on = true; v = d->read(false); assert(!field(v, "memory").stale && near(*v.live[1].mv, 1200) && b.writes == 0);
        b.pages[{0, 0x29}] = 4 << 10; b.pages[{0, 0x8b}] = 1040; v = d->read(false);
        assert(!field(v, "core").writable && near(*v.live[0].mv, 1040) && !d->apply({"core", 5}, normal).ok && b.writes == 0);
        b.regs[{0x30, 0xad}][3] = 3; auto other = make_board_voltage(b, {2, 0x30}, I2cFamily::mp29816); assert(!other->probe());
        assert(i2c_family_for_board(0x53031462, 0x2b85, 10u) == I2cFamily::mp29816 && i2c_family_for_board(0x84aa1043, 0x100a, 2u) == I2cFamily::asus_rog);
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
