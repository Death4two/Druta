// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
// Radeon cards against a stand-in for AMD's library and for the registers. With --live it lists the cards of
// this PC, read-only; with --live-write it changes the power limit of the first one by 1 % and takes that back;
// with --live-offset it moves the core voltage by 5 mV and takes that back.
#include "inpout.h"
#include "radeon_view.h"
#include "policy_workspace.h"
#include "profile_catalog.h"
#include "profile_startup.h"
#include "radeon_profile.h"
#include "session.h"
#include <imgui_internal.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>
#include <windows.h>

using namespace druta::ui;
static int checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (false)
namespace {
// ---- AMD's library ----
struct AdapterInfo {
    int size, index; char udid[256]; int bus, device, function, vendor; char name[256], display[256];
    int present, exist; char path[256], path_ext[256], pnp[256]; int os_display;
};
struct Field { int feature = 0, low = 0, high = 0, stock = 0, value = 0; };
struct Output { int index, bus; bool active; const char* pnp; const char* udid; int vendor = -1002; };
struct Driver {
    bool installed = true;
    std::vector<Output> outputs;
    int family = 145, caps_version = 8, capabilities = 0;
    std::vector<Field> fields;
    std::vector<std::string> missing;  // exports that this driver does not have
    int info_failures = 0, settings_failures = 0, sensor_failures = 0, create_failures = 0;
    int set_result = 0, sets = 0, contexts = 0;
    bool ignore_writes = false;
    std::vector<int> sent;             // the packet of the last write, as numbers
    std::map<int, int> sensors;
} fake;
std::string order; // what reached the card: d for the driver, v for a regulator
bool lucky(int& failures) { if (failures <= 0) return true; --failures; return false; }
int a_create(void* (__stdcall*)(int), int, void** out) { if (!lucky(fake.create_failures)) return -1; ++fake.contexts; *out = &fake; return 0; }
int a_destroy(void*) { --fake.contexts; return 0; }
int a_count(void*, int* n) { *n = static_cast<int>(fake.outputs.size()); return 0; }
int a_info(void*, AdapterInfo* rows, int bytes) {
    CHECK(bytes == static_cast<int>(fake.outputs.size() * sizeof(AdapterInfo)));
    if (!lucky(fake.info_failures)) return -1;
    for (size_t i = 0; i < fake.outputs.size(); ++i) {
        const auto& o = fake.outputs[i];
        rows[i] = {}; rows[i].index = o.index; rows[i].bus = o.bus; rows[i].vendor = o.vendor; rows[i].present = 1;
        strcpy_s(rows[i].name, "Radeon test card"); strcpy_s(rows[i].pnp, o.pnp); strcpy_s(rows[i].udid, o.udid);
    }
    return 0;
}
int a_active(void*, int index, int* out) {
    *out = 0;
    for (const auto& o : fake.outputs) if (o.index == index) *out = o.active;
    return 0;
}
int a_gcn(void*, int, int* out) { if (!fake.family) return -8; out[3] = fake.family; return 0; }
int a_caps(void*, int, int* supported, int* enabled, int* version) { *supported = fake.caps_version != 0; *enabled = 1; *version = fake.caps_version; return 0; }
int a_init(void*, int, int* capabilities, int* count, int** list) {
    if (!lucky(fake.settings_failures)) return -1;
    *capabilities = fake.capabilities; *count = static_cast<int>(fake.fields.size());
    *list = static_cast<int*>(std::malloc(fake.fields.size() * 16));
    for (size_t i = 0; i < fake.fields.size(); ++i) {
        const auto& f = fake.fields[i];
        const int row[4] = {f.feature, f.low, f.high, f.stock};
        std::memcpy(*list + 4 * i, row, 16);
    }
    return 0;
}
int a_current(void*, int, int* count, int** list) {
    *count = static_cast<int>(fake.fields.size()) + 1; // AMD's two lists are not equally long
    *list = static_cast<int*>(std::calloc(static_cast<size_t>(*count), sizeof(int)));
    for (size_t i = 0; i < fake.fields.size(); ++i) (*list)[i] = fake.fields[i].value;
    return 0;
}
int a_set(void*, int, int* packet, int* answer) {
    ++fake.sets; order += 'd';
    CHECK(packet[0] == static_cast<int>(fake.fields.size()) && answer[0] == packet[0]);
    fake.sent.assign(packet, packet + 1 + 3 * packet[0]);
    if (fake.set_result) return fake.set_result;
    for (int i = 0; i < packet[0] && !fake.ignore_writes; ++i) if (packet[2 + 3 * i]) {
        auto& f = fake.fields[static_cast<size_t>(i)];
        f.value = packet[3 + 3 * i] ? f.stock : packet[1 + 3 * i];
    }
    return 0;
}
void driver_reads_metrics();
int a_pmlog(void*, int, int* out) {
    if (!lucky(fake.sensor_failures)) return -1;
    driver_reads_metrics();
    for (const auto& [sensor, value] : fake.sensors) { out[1 + 2 * sensor] = 1; out[2 + 2 * sensor] = value; }
    return 0;
}
int a_send(void*, int* packet);
AdlResolve library() {
    return [](const char* name) -> void* {
        if (!fake.installed) return nullptr;
        if (!*name) return &fake;
        if (std::find(fake.missing.begin(), fake.missing.end(), name) != fake.missing.end()) return nullptr;
        const std::map<std::string, void*> all{
            {"ADL2_Main_Control_Create", reinterpret_cast<void*>(a_create)}, {"ADL2_Main_Control_Destroy", reinterpret_cast<void*>(a_destroy)},
            {"ADL2_Adapter_NumberOfAdapters_Get", reinterpret_cast<void*>(a_count)}, {"ADL2_Adapter_AdapterInfo_Get", reinterpret_cast<void*>(a_info)},
            {"ADL2_Adapter_Active_Get", reinterpret_cast<void*>(a_active)}, {"ADL2_GcnAsicInfo_Get", reinterpret_cast<void*>(a_gcn)},
            {"ADL2_Overdrive_Caps", reinterpret_cast<void*>(a_caps)}, {"ADL2_Overdrive8_Init_SettingX2_Get", reinterpret_cast<void*>(a_init)},
            {"ADL2_Overdrive8_Current_SettingX2_Get", reinterpret_cast<void*>(a_current)}, {"ADL2_Overdrive8_Setting_Set", reinterpret_cast<void*>(a_set)},
            {"ADL2_New_QueryPMLogData_Get", reinterpret_cast<void*>(a_pmlog)}, {"ADL2_Send", reinterpret_cast<void*>(a_send)}};
        const auto found = all.find(name);
        return found == all.end() ? nullptr : found->second;
    };
}
constexpr const char* first_pnp = "PCI\\VEN_1002&DEV_744C&SUBSYS_00000000&REV_C8\\6&1&0&00000009";
constexpr const char* second_pnp = "PCI\\VEN_1002&DEV_7480&SUBSYS_11112222&REV_CF\\4&2&0&0008";
void new_driver(size_t count = 48) {
    fake = {};
    fake.outputs = {{0, 9, false, second_pnp, "PCI_B&00A", 1002}, {4, 3, false, first_pnp, "PCI_A&02A"}, {5, 3, true, first_pnp, "PCI_A&03A"}, {6, 3, false, first_pnp, "PCI_A&04A"}};
    fake.capabilities = 0xFF;
    fake.fields.assign(count, {});
    const auto set = [&](int field, int low, int high, int stock, int value) { fake.fields[static_cast<size_t>(field)] = {1, low, high, stock, value}; };
    set(od8::core_max, 500, 5000, 2940, 2940); set(od8::core_min, 500, 5000, 500, 500); set(od8::memory_max, 2500, 3000, 2500, 2500);
    set(od8::power_percent, -10, 15, 0, 0); set(od8::memory_timing, 0, 1, 0, 0); set(od8::zero_rpm, 0, 1, 1, 1); set(od8::core_voltage, 700, 1150, 1150, 1150);
    const int curve[] = {50, 30, 60, 40, 70, 55, 80, 70, 90, 100};
    for (int i = 0; i < 10; ++i) set(od8::fan_curve + i, i % 2 ? 15 : 25, 100, curve[i], curve[i]);
    fake.fields[16] = {0x1000, 0, 1, 0, 1}; // a field whose capability bit this card does not have
    fake.sensors = {{pmlog::core_clock, 2500}, {pmlog::memory_clock, 1250}, {pmlog::temp_edge, 50}, {pmlog::temp_hotspot, 66}, {pmlog::board_power, 300}, {pmlog::fan_rpm, 900}};
}
int value_of(int field) { return fake.fields[static_cast<size_t>(field)].value; }

// ---- The registers ----
struct Mailbox {
    std::map<uint32_t, uint32_t> limits; // by message << 16 | clock
    uint32_t message = 0, parameter = 0, response = 1;
    uint32_t low = 400, high = 1800;
    std::map<uint32_t, uint32_t> refuse; // the answer to a message
    std::vector<uint32_t> messages;
    int busy_looks = 0, overtake = 0, pauses = 0;
    bool asleep = false, silent = false, failing = false;
} box;
// ---- The voltage regulators, behind the power controller's I2C bus ----
struct Regulators {
    std::map<uint8_t, std::map<int, uint16_t>> chips;  // by address, then page << 8 | register
    std::map<uint8_t, uint8_t> page;
    std::vector<uint8_t> memory = std::vector<uint8_t>(0x4000);
    uint64_t at = 0x2040, high = 0x80;  // where the driver keeps its request; high: the upper half of the address
    bool foreign = false;               // the request buffer holds something else
    int lost = 0;                       // writes that the chip acknowledges and ignores
    uint16_t stuck = 0xFFFF;            // a register that never takes a value
    std::vector<std::pair<int, uint16_t>> written; // chip << 16 | page << 8 | register
    bool no_memory = false;
} vr;
std::recursive_mutex hardware;
// One request in the layout of the firmware. A register number is forgotten at a stop, as the real chips do.
bool run_i2c(uint8_t* r) {
    CHECK(r[0] == 0 && r[3] >= 1 && r[3] <= 24);
    const auto chip = static_cast<uint8_t>(r[2] >> 1);
    const auto found = vr.chips.find(chip);
    if (found == vr.chips.end()) return false;
    int reg = -1, done = 0; uint16_t value = 0; bool fresh = true;
    for (int i = 0; i < r[3]; ++i) {
        uint8_t& byte = r[4 + 2 * i]; const uint8_t flags = r[5 + 2 * i];
        if (flags & 4) { if (fresh) { reg = byte; fresh = false; done = 0; } else value = static_cast<uint16_t>(value | byte << (8 * done++)); }
        else {
            if (reg < 0 || (!done && !(flags & 2))) { byte = 0xFF; continue; }
            const uint16_t now = reg ? found->second.count(vr.page[chip] << 8 | reg) ? found->second[vr.page[chip] << 8 | reg] : uint16_t{0xFFFF} : vr.page[chip];
            byte = static_cast<uint8_t>(now >> 8 * done++);
        }
    }
    CHECK(r[5 + 2 * (r[3] - 1)] & 1);
    if (r[5] & 4 && !(r[5 + 2 * (r[3] - 1)] & 4)) return true; // it was a read
    if (done == 1 && reg == 0) vr.page[chip] = static_cast<uint8_t>(value);
    else if (done) {
        CHECK(done == 2 && vr.page[chip] <= 2 && (reg == 0x23 || reg == 0x08 || reg == 0x18)); // never another register, never the chip's storage
        order += 'v';
        vr.written.push_back({chip << 16 | vr.page[chip] << 8 | reg, value});
        if (vr.lost > 0) --vr.lost; else if (reg != vr.stuck) found->second[vr.page[chip] << 8 | reg] = value;
    }
    return true;
}
class FakePort final : public RegisterPort {
public:
    bool read_memory(uint64_t offset, void* out, size_t size) override {
        const std::lock_guard lock(hardware);
        if (vr.no_memory || offset + size > vr.memory.size()) return false;
        std::memcpy(out, vr.memory.data() + offset, size); return true;
    }
    bool write_memory(uint64_t offset, const void* in, size_t size) override {
        const std::lock_guard lock(hardware);
        CHECK(!vr.no_memory && offset == vr.at && size == 52 && !vr.foreign);
        std::memcpy(vr.memory.data() + offset, in, size); return true;
    }
    bool read(uint32_t reg, uint32_t& value) override {
        const std::lock_guard lock(hardware);
        if (box.failing) return false;
        if (box.asleep) { value = 0xFFFFFFFF; return true; }
        if (reg == 0x58A08) value = box.message;
        else if (reg == 0x58A48) value = box.parameter;
        else { CHECK(reg == 0x58A68); value = box.busy_looks > 0 ? (--box.busy_looks, 0) : box.response; }
        return true;
    }
    bool write(uint32_t reg, uint32_t value) override {
        const std::lock_guard lock(hardware);
        if (box.failing) return false;
        if (reg == 0x58A48) box.parameter = value;
        else if (reg == 0x58A68) box.response = value;
        else {
            CHECK(reg == 0x58A08 && box.response == 0); // the old answer is cleared before a request
            box.message = value; box.messages.push_back(value);
            if (box.silent) return true;
            if (box.overtake > 0) { --box.overtake; box.message = 0x42; box.response = 1; return true; }
            const auto refused = box.refuse.find(value);
            box.response = refused == box.refuse.end() ? 1 : refused->second;
            if (box.response != 1) return true;
            if (value == 0x13) { CHECK(box.parameter == 9); box.response = run_i2c(vr.memory.data() + vr.at) ? 1 : 0xFF; }
            else if (value == 0x02) box.parameter = 0x004E7A00;
            else if (value == 0x1D) box.parameter = box.low;
            else if (value == 0x1E) box.parameter = box.high;
            else { CHECK(value == 0x19 || value == 0x1A); box.limits[value << 16 | box.parameter >> 16] = box.parameter & 0xFFFF;
                box.parameter = std::clamp(box.parameter & 0xFFFF, box.low, box.high); } // the answer is the clock that it took
        }
        return true;
    }
};
// AMD's driver: three messages for each request, then a pause of 3 ms before it does anything else.
int a_send(void*, int* packet) {
    if (packet[9]) return -1; // the flags: AMD's library refuses what it finds there unless it is 0
    CHECK(packet[1] == 340 && packet[4] == 320);
    int* in = nullptr; int* out = nullptr;
    std::memcpy(&in, packet + 2, sizeof(in)); std::memcpy(&out, packet + 6, sizeof(out));
    CHECK(in[0] == 340 && in[1] == 0xC000AD && in[4] == 324 && in[6] == 0 && in[10] == 1 && in[11] >= 1 && in[11] <= 24 && out[0] == 320);
    const auto pause = [](int us) { const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(us); while (std::chrono::steady_clock::now() < end) std::this_thread::yield(); };
    const auto tell = [&](uint32_t message, uint32_t parameter, uint32_t answer) {
        { const std::lock_guard lock(hardware); box.response = 0; box.parameter = parameter; box.message = message; }
        pause(60);
        { const std::lock_guard lock(hardware); box.response = answer; }
        pause(60);
    };
    bool ran = false;
    {
        const std::lock_guard lock(hardware);
        uint8_t* r = vr.memory.data() + vr.at;
        std::memset(r, 0, 52);
        r[1] = 2; r[2] = static_cast<uint8_t>(in[7]); r[3] = static_cast<uint8_t>(in[11]);
        for (int i = 0; i < in[11]; ++i) { r[4 + 2 * i] = reinterpret_cast<uint8_t*>(in + 12)[i]; r[5 + 2 * i] = static_cast<uint8_t>(i == in[11] - 1 ? 5 : 4); }
        ran = run_i2c(r);
        if (vr.foreign) r[3] = 9;
    }
    tell(0x0E, static_cast<uint32_t>(vr.high), 1); tell(0x0F, static_cast<uint32_t>(vr.at), 1); tell(0x13, 9, ran ? 1 : 0xFF);
    pause(3000);
    out[66] = ran ? 0 : 1;
    return 0;
}
// AMD's driver has the firmware write its metrics before it answers with the sensors.
struct Metrics { bool on = false; uint32_t at = 0x2000, soc = 1285, fabric = 2000; int edge = 50, hotspot = 66; } metrics;
void driver_reads_metrics() {
    if (!metrics.on) return;
    const auto pause = [] { const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(60); while (std::chrono::steady_clock::now() < end) std::this_thread::yield(); };
    const auto tell = [&](uint32_t message, uint32_t parameter) {
        { const std::lock_guard lock(hardware); box.response = 0; box.parameter = parameter; box.message = message; }
        pause();
        { const std::lock_guard lock(hardware); box.response = 1; }
        pause();
    };
    tell(0x0E, 0x80); tell(0x0F, metrics.at); tell(0x12, 5);
    const std::lock_guard lock(hardware);
    uint32_t table[33]{600, metrics.soc, 456, metrics.fabric};
    table[30] = static_cast<uint32_t>(metrics.edge | metrics.hotspot << 16); table[32] = 56;
    std::memcpy(vr.memory.data() + metrics.at, table, sizeof(table));
}
void new_regulators() {
    vr = {};
    vr.chips[0x22] = {{0x9A, 0x5702}, {0x23, 0}, {0x208, 0x22AB}};
    vr.chips[0x24] = {{0x9A, 0x5602}, {0x23, 0}, {0x123, 0}, {0x208, 0x4201}, {0x218, 0x629C}};
    vr.chips[0x26] = {{0x9A, 0x5602}, {0x23, 0}, {0x123, 0}, {0x208, 0x629C}, {0x218, 0x629C}};
    for (auto& chip : vr.chips) for (const int reg : {0x08, 0x18}) if (const auto now = chip.second.find(0x200 | reg); now != chip.second.end())
        chip.second[0x2A00 | reg] = chip.second[0x2A20 | reg] = now->second; // stored, original
}
std::unique_ptr<IBackend> backend(bool helper_works = true) {
    RadeonHost host;
    host.adl = library();
    host.wait = [] { ++box.pauses; };
    host.administrator = [] { return true; };
    host.registers = [helper_works](const RadeonAdapter& card, std::string& error) -> std::unique_ptr<RegisterPort> {
        CHECK(!card.instance.empty());
        if (!helper_works) { error = "blocked"; return {}; }
        return std::make_unique<FakePort>();
    };
    return create_radeon_backend(std::move(host));
}
Command request(Command::Operation operation, RadeonRequest body = {}) {
    Command command; command.operation = operation; command.radeon = std::make_shared<RadeonRequest>(std::move(body)); return command;
}
Command changes(std::vector<RadeonChange> list) { RadeonRequest body; body.changes = std::move(list); return request(Command::Operation::radeon_apply, std::move(body)); }
Command limits(SmuClock clock, SmuLimits values) { RadeonRequest body; body.clock = clock; body.limits = values; return request(Command::Operation::radeon_clock_limits, std::move(body)); }
Command plain(Command::Operation operation) { Command command; command.operation = operation; return command; }
constexpr uint32_t soft_min(uint32_t clock) { return 0x19u << 16 | clock; }
constexpr uint32_t soft_max(uint32_t clock) { return 0x1Au << 16 | clock; }

void listing() {
    new_driver();
    RadeonAdl adl(library());
    std::vector<RadeonAdapter> cards; std::string error;
    fake.info_failures = 2; // two failed reads are not a PC without cards
    CHECK(adl.adapters(cards, error) && cards.size() == 2);
    CHECK(cards[0].slot == "0000:03:00.0" && cards[0].index == 5 && cards[0].pci_device == 0x744C && cards[0].family == 145);
    CHECK(cards[1].slot == "0000:09:00.0" && cards[1].pci_device == 0x7480 && cards[0].uuid != cards[1].uuid);
    const auto uuid = cards[0].uuid;
    fake.outputs[2].active = false; fake.outputs[3].active = true; // another monitor output: still the same card
    CHECK(adl.adapters(cards, error) && cards[0].uuid == uuid && cards[0].index == 6);
    fake.outputs.push_back({9, 1, true, "PCI\\VEN_8086", "x", 1002});
    CHECK(adl.adapters(cards, error) && cards.size() == 2);
    const std::string branch = "PCI\\VEN_1002&DEV_744C&SUBSYS_00000000&REV_C8\\" + std::string(60, '7'), left = branch + "&08", right = branch + "&10";
    fake.outputs = {{0, 1, true, left.c_str(), "x"}, {1, 2, true, right.c_str(), "x"}};
    CHECK(adl.adapters(cards, error) && cards.size() == 2 && cards[0].uuid.size() < sizeof(dc_gpu_identity::uuid) && cards[0].uuid != cards[1].uuid);
    fake.info_failures = 3;
    CHECK(!adl.adapters(cards, error) && !error.empty());
    fake.installed = false;
    RadeonAdl none(library());
    CHECK(!none.present() && !none.adapters(cards, error) && cards.empty());
}
void writing() {
    for (const size_t count : {size_t{48}, size_t{76}, size_t{77}}) { // the field count is the driver's, whatever it is
        new_driver(count);
        auto card = backend(); std::string error;
        CHECK(card->open("0000:03:00.0", error));
        auto live = card->read(true);
        CHECK(live.connected && live.radeon && live.radeon->tuning && !live.radeon->settings.count(16) && !live.undo_available);
        CHECK((live.telemetry.present & DC_T_CORE) && live.telemetry.core == 2500 && live.telemetry.temp_delta == 16 && !(live.telemetry.present & DC_T_VCORE_MV));
        auto result = card->execute(changes({{od8::memory_timing, 1}, {od8::core_max, 3000}}));
        CHECK(result.ok && result.may_have_changed && fake.sets == 1 && value_of(od8::memory_timing) == 1 && value_of(od8::core_max) == 3000);
        for (size_t field = 0; field < count; ++field) { // only these two are asked for
            const bool asked = field == od8::memory_timing || field == od8::core_max;
            CHECK((fake.sent[2 + 3 * field] != 0) == asked && fake.sent[3 + 3 * field] == 0);
        }
        live = card->read(false);
        CHECK(live.undo_available && live.radeon->settings.at(od8::core_max).current == 3000);
        CHECK(card->execute(plain(Command::Operation::undo)).ok && value_of(od8::core_max) == 2940 && value_of(od8::memory_timing) == 0);
        CHECK(!card->read(false).undo_available && !card->execute(plain(Command::Operation::undo)).ok);
    }
    new_driver();
    auto card = backend(); std::string error;
    CHECK(card->open("0000:03:00.0", error)); card->read(true);
    // Refused before anything is sent.
    CHECK(!card->execute(changes({{od8::core_max, 5001}})).may_have_changed);
    CHECK(!card->execute(changes({{od8::core_min, 3000}})).ok);
    CHECK(!card->execute(changes({{od8::tdc_percent, -5}})).ok);  // not offered by this card
    CHECK(!card->execute(changes({{16, 1}})).ok);                 // never written by Druta
    CHECK(!card->execute(changes({{od8::fan_curve + 2, 45}})).ok); // second temperature below the first
    CHECK(!card->execute(changes({{od8::fan_curve + 3, 20}})).ok); // slower than the point before
    CHECK(!card->execute(changes({})).ok && !card->execute(plain(Command::Operation::max_it)).ok && fake.sets == 0);
    // The fan curve goes as a whole.
    CHECK(card->execute(changes({{od8::fan_curve + 3, 45}})).ok && value_of(od8::fan_curve + 3) == 45);
    for (int field = od8::fan_curve; field < od8::fan_curve + 10; ++field) CHECK(fake.sent[static_cast<size_t>(2 + 3 * field)] == 1);
    // Adrenalin changed the card in between: undo goes back to that, not to an older poll.
    fake.fields[od8::power_percent].value = 7;
    CHECK(card->execute(changes({{od8::power_percent, 15}})).ok && card->execute(plain(Command::Operation::undo)).ok && value_of(od8::power_percent) == 7);
    // A driver that says yes and does nothing is no success.
    fake.ignore_writes = true;
    auto result = card->execute(changes({{od8::power_percent, 10}}));
    CHECK(!result.ok && result.may_have_changed && result.message.find("10") != std::string::npos && result.message.find("7") != std::string::npos);
    fake.ignore_writes = false; fake.set_result = -1;
    result = card->execute(changes({{od8::power_percent, 10}}));
    CHECK(!result.ok && result.may_have_changed);
    fake.set_result = 0;
    CHECK(card->execute(plain(Command::Operation::reset_controls)).ok && value_of(od8::power_percent) == 0 && value_of(od8::fan_curve + 3) == 40);
    CHECK(value_of(16) == 1 && fake.sent[2 + 3 * 16] == 0 && fake.sent[3 + 3 * od8::power_percent] == 1);
}
void reading() {
    new_driver();
    auto card = backend(); std::string error;
    CHECK(card->open("0000:03:00.0", error) && card->read(true).radeon->tuning);
    // A read that fails for a while keeps the controls.
    fake.settings_failures = 2;
    auto live = card->read(true);
    CHECK(live.radeon->tuning && !live.radeon->stale);
    fake.settings_failures = 3;
    live = card->read(true);
    CHECK(live.radeon->tuning && live.radeon->stale && live.radeon->settings.size() > 10 && !live.radeon->note.empty());
    live = card->read(false); // and is repeated without waiting for the next slow poll
    CHECK(!live.radeon->stale && live.radeon->note.empty());
    fake.sensor_failures = 3;
    live = card->read(true);
    CHECK(!live.telemetry_valid && !live.telemetry_error.empty() && live.connected && live.radeon->tuning);
    // Another generation, and one that the driver does not name: readings, no writes.
    for (const int family : {143, 150, 0}) {
        new_driver(); fake.family = family;
        auto other = backend();
        CHECK(other->open("0000:03:00.0", error));
        live = other->read(true);
        CHECK(live.connected && !live.radeon->tuning && !live.radeon->clocks_offered && !live.radeon->note.empty() && !live.reset_controls_available);
        CHECK(!other->execute(changes({{od8::core_max, 3000}})).ok && !other->execute(plain(Command::Operation::reset_controls)).ok && fake.sets == 0);
        CHECK(!other->execute(request(Command::Operation::radeon_clock_start)).ok);
    }
    // RDNA 3 with fewer fields, other ids and no write export.
    new_driver(); fake.fields[od8::core_voltage] = {}; fake.fields[od8::memory_timing] = {};
    auto second = backend();
    CHECK(second->open("0000:09:00.0", error));
    live = second->read(true);
    CHECK(live.radeon->tuning && !live.radeon->settings.count(od8::core_voltage) && second->execute(changes({{od8::core_max, 2800}})).ok);
    new_driver(); fake.missing = {"ADL2_Overdrive8_Setting_Set"};
    auto old = backend();
    CHECK(old->open("0000:03:00.0", error) && old->read(true).connected && !old->execute(changes({{od8::core_max, 2800}})).may_have_changed);
    new_driver(); fake.caps_version = 7;
    auto seven = backend();
    CHECK(seven->open("0000:03:00.0", error));
    live = seven->read(true);
    CHECK(live.connected && !live.radeon->tuning && !live.radeon->stale);
    card.reset(); second.reset(); old.reset(); seven.reset();
}
void mailbox() {
    box = {};
    const auto fresh = [] { return RadeonSmu(std::make_unique<FakePort>(), [] { ++box.pauses; }); };
    auto smu = fresh(); std::string error; SmuRange range;
    CHECK(smu.probe(error) && smu.version() == "0.78.122.0");
    box.busy_looks = 5; // the driver is waiting for an answer: nothing is written until it has one
    CHECK(smu.range(SmuClock::fabric, range, error) && range.low == 400 && range.high == 1800 && box.pauses >= 5);
    CHECK(smu.set(SmuClock::fabric, {1200u, 1800u}).ok && box.limits[soft_min(3)] == 1200 && box.limits[soft_max(3)] == 1801);
    CHECK(smu.set(SmuClock::soc, {{}, 1000u}).ok && box.limits[soft_min(1)] == 0 && box.limits[soft_max(1)] == 1001);
    CHECK(smu.set(SmuClock::fabric, {}).ok && box.limits[soft_min(3)] == 0 && box.limits[soft_max(3)] == 0xFFFF);
    box.messages.clear();
    for (const SmuLimits bad : {SmuLimits{399u, {}}, SmuLimits{{}, 0xFFFEu}, SmuLimits{1500u, 1400u}}) CHECK(!smu.set(SmuClock::fabric, bad).ok);
    CHECK(std::none_of(box.messages.begin(), box.messages.end(), [](uint32_t m) { return m == 0x19 || m == 0x1A; }));
    auto took = smu.set(SmuClock::fabric, {1200u, 2400u}); // above the range: asked for, and the answer tells the truth
    CHECK(took.ok && box.limits[soft_max(3)] == 2401 && took.took.low == 1200 && took.took.high == 1800);
    took = smu.set(SmuClock::fabric, {}); CHECK(took.ok && took.took.low == 400 && took.took.high == 1800);
    box.overtake = 1; // the driver's message came between: ask again
    CHECK(smu.set(SmuClock::fabric, {600u, {}}).ok && box.limits[soft_min(3)] == 600);
    box.overtake = 100; CHECK(!smu.set(SmuClock::fabric, {700u, {}}).ok); box.overtake = 0;
    box.refuse[0x1A] = 0xFF; auto reply = smu.set(SmuClock::fabric, {{}, 1500u}); CHECK(!reply.ok && reply.sent); box.refuse.clear();
    box.messages.clear(); box.response = 0; box.busy_looks = 1 << 30; // never idle
    reply = smu.set(SmuClock::fabric, {}); CHECK(!reply.ok && !reply.sent && box.messages.empty());
    box = {}; box.silent = true; reply = smu.set(SmuClock::fabric, {}); CHECK(!reply.ok && reply.sent);
    box = {}; box.asleep = true; CHECK(!fresh().probe(error) && box.messages.empty());
    box = {}; box.failing = true; CHECK(!fresh().probe(error) && box.messages.empty());
    box = {}; box.high = 0xFFFF; CHECK(!fresh().range(SmuClock::soc, range, error));
}
void clocks() {
    new_driver(); box = {};
    std::string error;
    auto blocked = backend(false);
    CHECK(blocked->open("0000:03:00.0", error));
    CHECK(!blocked->execute(request(Command::Operation::radeon_clock_start)).ok);
    auto live = blocked->read(true);
    CHECK(live.radeon->tuning && !live.radeon->clocks_ready && live.radeon->clocks_note == "blocked");
    auto card = backend();
    CHECK(card->open("0000:03:00.0", error)); card->read(true);
    CHECK(!card->execute(limits(SmuClock::fabric, {1000u, {}})).ok && box.messages.empty()); // no helper, no access
    CHECK(card->execute(request(Command::Operation::radeon_clock_start)).ok);
    live = card->read(true);
    CHECK(live.radeon->clocks_ready && live.radeon->clocks[1].range->high == 1800 && !live.radeon->clocks[1].requested);
    CHECK(!card->execute(limits(SmuClock::memory, {1000u, {}})).ok);
    CHECK(card->execute(limits(SmuClock::fabric, {1000u, {}})).ok && card->execute(limits(SmuClock::fabric, {1200u, 1700u})).ok);
    auto above = card->execute(limits(SmuClock::fabric, {{}, 2400u}));
    CHECK(above.ok && above.message.find("does not go above 1800") != std::string::npos && card->read(false).radeon->clocks[1].took->high == 1800);
    CHECK(card->execute(plain(Command::Operation::undo)).ok);
    above = card->execute(limits(SmuClock::fabric, {1200u, 1700u}));
    CHECK(above.ok && above.message.find("does not go above") == std::string::npos && card->execute(plain(Command::Operation::undo)).ok);
    box.refuse[0x1A] = 0xFF; box.messages.clear();
    CHECK(!card->execute(limits(SmuClock::fabric, {{}, 900u})).ok && !card->read(false).radeon->clocks[1].requested); // going back failed too: unknown
    box.refuse.clear();
    CHECK(card->execute(plain(Command::Operation::undo)).ok && box.limits[soft_min(3)] == 1000 && box.limits[soft_max(3)] == 0xFFFF);
    CHECK(card->execute(plain(Command::Operation::undo)).ok && box.limits[soft_min(3)] == 0);
    CHECK(card->execute(limits(SmuClock::soc, {800u, {}})).ok);
    const auto reset = card->execute(plain(Command::Operation::reset_controls));
    CHECK(reset.ok && reset.steps.size() == 3 && box.limits[soft_min(1)] == 0 && box.limits[soft_max(1)] == 0xFFFF);
}
Command regulator(std::vector<std::pair<Rail, int>> offsets, std::optional<int> scale = {}) {
    RadeonRequest body; body.offsets = std::move(offsets); body.current_scale = scale; return request(Command::Operation::radeon_regulator, std::move(body));
}
const RadeonRail& rail_of(const LiveData& live, Rail rail) { return live.radeon->rails[static_cast<size_t>(rail)]; }
void encodings() {
    CHECK(regulator_offset(0) == 0 && regulator_offset(0x50) == 400 && regulator_offset(0x1F0) == -80 && regulator_offset(0x1EC) == -100);
    for (const Rail rail : radeon_rails) for (int mv = rail_offset_range(rail).low; mv <= rail_offset_range(rail).high; mv += 5)
        CHECK(regulator_offset(regulator_offset(0xA400, mv)) == mv && (regulator_offset(0xA400, mv) & 0xFE00) == 0xA400); // foreign bits stay
    CHECK(regulator_gain(0x2155, 100) == 0x2155 && regulator_gain(0x2155, 150) == 0x20E3 && regulator_gain(0x4001, 400) == 0x4001); // never zero
    for (const uint16_t first : {uint16_t{0x2155}, uint16_t{0x4100}, uint16_t{0x614E}}) CHECK(std::abs(regulator_scale(first, regulator_gain(first, 175)) - 175) <= 1);
}
void regulators() {
    new_driver(); new_regulators(); box = {}; std::string error;
    auto card = backend(); CHECK(card->open("0000:03:00.0", error)); card->read(true);
    CHECK(!card->execute(regulator({{Rail::core, 5}})).ok && vr.written.empty()); // not turned on
    auto start = card->execute(request(Command::Operation::radeon_clock_start));
    CHECK(start.ok && start.message.find("MP2857 (0x22), MP2856 (0x24), MP2856 (0x26)") != std::string::npos && vr.written.empty());
    auto live = card->read(false);
    CHECK(live.radeon->regulators_ready && live.radeon->regulators_note.empty() && live.radeon->current_scale() == 100);
    for (const Rail rail : radeon_rails) CHECK(rail_of(live, rail).offset == 0 && rail_of(live, rail).gain == rail_of(live, rail).original_gain);
    CHECK(vr.page[0x22] == 0 && vr.page[0x24] == 0 && vr.page[0x26] == 0);
    // Refused before anything is sent.
    for (const auto& bad : {regulator({{Rail::core, 405}}), regulator({{Rail::memory, -155}}), regulator({{Rail::soc, 7}}), regulator({}, 99), regulator({}, 401), regulator({})})
        CHECK(!card->execute(bad).ok);
    CHECK(vr.written.empty());
    // An offset goes to its own rail only.
    auto set = card->execute(regulator({{Rail::usr, -50}}));
    CHECK(set.ok && vr.written.size() == 1 && vr.chips[0x24][0x123] == 0x1F6 && vr.chips[0x24][0x23] == 0 && rail_of(card->read(false), Rail::usr).offset == -50);
    set = card->execute(regulator({{Rail::core, 50}}, 150));
    CHECK(set.ok && vr.chips[0x22][0x23] == 10 && vr.chips[0x22][0x208] == 0x21C7 && vr.chips[0x24][0x208] == 0x4156 && vr.chips[0x26][0x218] == 0x61BD);
    live = card->read(false);
    CHECK(live.radeon->current_scale() == 150 && live.undo_available);
    // Another run of Druta still knows where the card came from, and does not scale twice.
    card.reset(); box = {}; card = backend();
    CHECK(card->open("0000:03:00.0", error) && card->execute(request(Command::Operation::radeon_clock_start)).ok);
    live = card->read(true);
    CHECK(live.radeon->current_scale() == 150 && rail_of(live, Rail::core).offset == 50 && live.radeon->stored_scale() == 100);
    CHECK(card->execute(regulator({}, 200)).ok && vr.chips[0x22][0x208] == 0x2155 && vr.chips[0x24][0x208] == 0x4100 && vr.chips[0x26][0x208] == 0x614E);
    CHECK(card->execute(plain(Command::Operation::undo)).ok && vr.chips[0x22][0x208] == 0x21C7);
    const auto reset = card->execute(plain(Command::Operation::reset_controls));
    CHECK(reset.ok && reset.steps.size() == 4 && vr.chips[0x22][0x208] == 0x22AB && vr.chips[0x22][0x23] == 0 && vr.chips[0x24][0x123] == 0 && vr.chips[0x26][0x208] == 0x629C);
    // Off and on again: the card keeps its values, and the earlier ones can still be undone afterwards.
    CHECK(card->execute(regulator({{Rail::core, 15}})).ok); vr.written.clear();
    CHECK(card->execute(request(Command::Operation::radeon_clock_stop)).ok && vr.written.empty() && vr.chips[0x22][0x23] == 3);
    live = card->read(true);
    CHECK(!live.radeon->clocks_ready && !live.radeon->regulators_ready && live.radeon->clocks_note.empty() && live.radeon->regulators_note.empty() && !rail_of(live, Rail::core).offset);
    CHECK(!card->execute(regulator({{Rail::core, 5}})).ok && !card->execute(plain(Command::Operation::undo)).ok && vr.written.empty());
    CHECK(card->execute(request(Command::Operation::radeon_clock_start)).ok && rail_of(card->read(false), Rail::core).offset == 15);
    CHECK(card->execute(plain(Command::Operation::undo)).ok && vr.chips[0x22][0x23] == 0);
    // A chip that ignores a write: no success, and what was written before it goes back.
    vr.stuck = 0x18;
    set = card->execute(regulator({{Rail::core, 20}}, 150));
    CHECK(!set.ok && set.may_have_changed && set.message.find("VDDUSR") != std::string::npos);
    CHECK(vr.chips[0x22][0x23] == 0 && vr.chips[0x22][0x208] == 0x22AB && vr.chips[0x24][0x208] == 0x4201 && card->read(false).radeon->current_scale() == 100);
    vr.stuck = 0xFFFF;
    // Somebody exchanged the chip's identity: nothing is written.
    vr.chips[0x22][0x9A] = 0x6802; vr.written.clear();
    CHECK(!card->execute(regulator({{Rail::core, 20}})).ok && vr.written.empty());
    vr.chips[0x22][0x9A] = 0x5702;
    // The bus is busy for a while: the values stay on the page, and the next write works.
    vr.foreign = true;
    set = card->execute(regulator({{Rail::core, 20}}));
    CHECK(!set.ok && !set.may_have_changed && vr.written.empty());
    live = card->read(false); CHECK(live.radeon->regulators_ready && rail_of(live, Rail::core).offset == 0 && !live.radeon->regulators_note.empty());
    vr.foreign = false;
    CHECK(card->read(true).radeon->regulators_note.empty() && card->execute(regulator({{Rail::core, 20}})).ok && vr.chips[0x22][0x23] == 4);
}
// SOCCLK and FCLK come from the firmware's table, and only from that one.
void running_clocks() {
    new_driver(); new_regulators(); box = {}; metrics = {}; metrics.on = true; std::string error;
    auto card = backend(); CHECK(card->open("0000:03:00.0", error));
    const auto sensor = [&](int which) { const auto live = card->read(false); CHECK(live.telemetry_valid); const auto at = live.radeon->sensors.find(which); return at == live.radeon->sensors.end() ? -1 : at->second; };
    CHECK(sensor(pmlog::soc_clock) == -1); // direct access is off
    CHECK(card->execute(request(Command::Operation::radeon_clock_start)).ok);
    CHECK(sensor(pmlog::soc_clock) == 1285 && sensor(pmlog::fabric_clock) == 2000);
    metrics.soc = 500; metrics.at = 0x3000; CHECK(sensor(pmlog::soc_clock) == 500); // the driver moved its table
    metrics.edge = 90; CHECK(sensor(pmlog::soc_clock) == -1 && sensor(pmlog::fabric_clock) == -1); // not the table of these sensors
    metrics.edge = 51; CHECK(sensor(pmlog::fabric_clock) == 2000); // read a moment apart
    metrics.fabric = 0xFFFFFFFF; CHECK(sensor(pmlog::fabric_clock) == -1 && sensor(pmlog::soc_clock) == 500);
    fake.sensors[pmlog::soc_clock] = 700; CHECK(sensor(pmlog::soc_clock) == 700); // what the driver reports itself comes first
    fake.sensors.erase(pmlog::soc_clock); metrics.fabric = 2000; fake.sensor_failures = 3; CHECK(!card->read(false).telemetry_valid); fake.sensor_failures = 0; CHECK(sensor(pmlog::fabric_clock) == 2000);
    CHECK(card->execute(request(Command::Operation::radeon_clock_stop)).ok && sensor(pmlog::soc_clock) == -1);
    metrics = {};
}
void partial_regulators() {
    std::string error;
    const auto started = [&](auto change) {
        new_driver(); new_regulators(); box = {}; change();
        auto card = backend(); CHECK(card->open("0000:09:00.0", error)); card->read(true);
        CHECK(card->execute(request(Command::Operation::radeon_clock_start)).ok); // the clocks work in any case
        return card;
    };
    // One chip is another one, and one register of a second chip is missing: the other rails stay.
    auto card = started([] { vr.chips[0x26][0x9A] = 0x1234; vr.chips[0x24].erase(0x123); vr.at = 0x3FC0; vr.high = 0x100; });
    auto live = card->read(false);
    CHECK(live.radeon->regulators_ready && rail_of(live, Rail::core).offset && rail_of(live, Rail::soc).offset && !rail_of(live, Rail::usr).offset && !rail_of(live, Rail::memory).offset);
    CHECK(!live.radeon->regulators_note.empty() && card->execute(regulator({{Rail::soc, 10}}, 120)).ok && vr.chips[0x26][0x208] == 0x629C);
    CHECK(!card->execute(regulator({{Rail::memory, 10}})).ok);
    // Nothing that Druta knows, no driver request, and a buffer out of reach: SOCCLK and FCLK still work.
    for (const int kind : {0, 1, 2, 3}) {
        card = started([&] {
            if (kind == 0) for (auto& chip : vr.chips) chip.second[0x9A] = 0x6802;
            if (kind == 1) fake.missing = {"ADL2_Send"};
            if (kind == 2) vr.no_memory = true;
            if (kind == 3) vr.chips.clear();
        });
        live = card->read(true);
        CHECK(live.radeon->clocks_ready && live.radeon->clocks[0].range && !live.radeon->regulators_ready && !live.radeon->regulators_note.empty());
        CHECK(!card->execute(regulator({{Rail::core, 5}})).ok && vr.written.empty());
    }
    new_regulators(); // it was only out of reach for the moment
    CHECK(card->execute(request(Command::Operation::radeon_clock_start)).ok && card->read(true).radeon->regulators_ready);
    // Another program has saved a scale of 200 % in the chips: it shows as that, and 100 % is still the original.
    card = started([] { for (auto& chip : vr.chips) for (const int reg : {0x08, 0x18}) if (chip.second.count(0x200 | reg)) {
        auto& now = chip.second[0x200 | reg]; chip.second[0x2A00 | reg] = now = regulator_gain(now, 200); } });
    live = card->read(true);
    CHECK(live.radeon->current_scale() == 200 && live.radeon->stored_scale() == 200 && vr.chips[0x22][0x208] == 0x2155);
    CHECK(card->execute(regulator({}, 100)).ok && vr.chips[0x22][0x208] == 0x22AB && vr.chips[0x22][0x2A08] == 0x2155 && card->read(false).radeon->stored_scale() == 200);
    // No copy of the original gains, or something else in its place: offsets work, a scale would be a guess.
    for (const uint16_t other : {uint16_t{0xFFFF}, uint16_t{0}, uint16_t{0x1234}, uint16_t{0x2100}}) {
        card = started([&] { vr.chips[0x24].clear(); vr.chips[0x26].clear(); vr.chips[0x22][0x2A28] = other; });
        live = card->read(true);
        CHECK(rail_of(live, Rail::core).gain && !live.radeon->current_scale() && !live.radeon->regulators_note.empty());
        CHECK(!card->execute(regulator({}, 150)).ok && vr.written.empty() && card->execute(regulator({{Rail::core, 10}})).ok);
    }
}
Command catalog(const ProfileJson& document, bool unattended = false, Command::Operation operation = Command::Operation::apply_catalog_profile) {
    Command command = plain(operation); command.catalog_profile = std::make_shared<const ProfileJson>(document); command.unattended = unattended; return command;
}
ProfileJson captured(IBackend& card, std::string* message = nullptr) {
    auto command = plain(Command::Operation::save_full_profile); command.return_captured_profile = true;
    const auto result = card.execute(command); CHECK(result.ok && result.captured_profile && !result.may_have_changed);
    if (message) *message = result.message;
    return *result.captured_profile;
}
void tuned() {
    CHECK(value_of(od8::core_max) == 3000 && value_of(od8::power_percent) == 15 && value_of(od8::memory_timing) == 1 && value_of(od8::fan_curve + 1) == 45);
    CHECK(box.limits[soft_min(3)] == 1200 && box.limits[soft_max(3)] == 1701 && box.limits[soft_min(1)] == 0 && box.limits[soft_max(1)] == 0xFFFF);
    CHECK(vr.chips[0x22][0x23] == 10 && regulator_offset(vr.chips[0x24][0x23]) == -20 && vr.chips[0x22][0x208] == 0x2155 && vr.chips[0x26][0x208] == 0x614E);
}
void untuned() {
    for (const auto& f : fake.fields) CHECK(!(f.feature & 0xFFF) || f.value == f.stock);
    CHECK(box.limits[soft_min(3)] == 0 && box.limits[soft_max(3)] == 0xFFFF);
    CHECK(vr.chips[0x22][0x23] == 0 && vr.chips[0x24][0x23] == 0 && vr.chips[0x22][0x208] == 0x22AB && vr.chips[0x26][0x208] == 0x629C);
}
void profiles() {
    new_driver(); new_regulators(); box = {}; metrics = {}; std::string error, message;
    auto card = backend(); CHECK(card->open("0000:03:00.0", error));
    // Without direct access only the driver's part is known. The file says so, and default means the card's default.
    const auto driver_only = captured(*card, &message);
    CHECK(message.find("Direct access") != std::string::npos && !driver_only.contains("clocks") && !driver_only.contains("regulators"));
    CHECK(driver_only["settings"]["core_max_mhz"].is_null() && driver_only["settings"]["fan_speed_5"].is_null() && inspect_profile(driver_only).valid);
    CHECK(card->execute(request(Command::Operation::radeon_clock_start)).ok);
    const auto untouched = captured(*card, &message); // what the limits are is unknown until Druta sets one
    CHECK(!untouched.contains("clocks") && untouched["regulators"]["offsets_mv"].size() == 5 && untouched["regulators"]["current_scale_percent"] == 100 && message.find("SOCCLK and FCLK") != std::string::npos);
    CHECK(card->execute(plain(Command::Operation::reset_controls)).ok);
    const auto stock = captured(*card, &message);
    CHECK(stock["clocks"]["fclk"]["maximum_mhz"].is_null() && message.find("Without") == std::string::npos);
    CHECK(card->execute(changes({{od8::core_max, 3000}, {od8::power_percent, 15}, {od8::memory_timing, 1}, {od8::fan_curve + 1, 45}, {od8::fan_curve + 3, 50}})).ok);
    CHECK(card->execute(limits(SmuClock::fabric, {1200u, 1700u})).ok && card->execute(regulator({{Rail::core, 50}, {Rail::soc, -20}}, 200)).ok);
    const auto tune = captured(*card);
    tuned();
    const auto description = inspect_profile(tune);
    const auto uuid = parse_radeon_profile(tune).uuid;
    CHECK(description.valid && description.scope == ProfileScope::radeon_tune && description.incomplete.empty() && radeon_profile_document(parse_radeon_profile(tune)) == tune);
    CHECK(startup_profile_reason(description, uuid, "0000:03:00.0").empty() && startup_profile_reason(description, uuid, "0000:0a:00.0").empty() && !startup_profile_reason(description, "other", "0000:03:00.0").empty());
    // One load and one undo, voltage up before the clocks and down after them.
    CHECK(card->execute(plain(Command::Operation::reset_controls)).ok); untuned();
    const auto check = card->execute(catalog(tune, false, Command::Operation::preflight_catalog_profile));
    CHECK(check.ok && !check.may_have_changed); untuned();
    order.clear();
    CHECK(card->execute(catalog(tune)).ok); tuned();
    CHECK(order.substr(0, 2) == "vd" && order.back() == 'v' && card->read(false).undo_label == "profile");
    CHECK(card->execute(plain(Command::Operation::undo)).ok); untuned();
    CHECK(card->execute(catalog(tune)).ok); order.clear();
    CHECK(card->execute(catalog(tune)).ok && order.empty()); tuned(); // the card has it already
    CHECK(card->execute(catalog(stock)).ok && order.substr(0, 2) == "vd"); untuned(); // VDDSOC goes up, VDDGFX down afterwards
    CHECK(vr.written.size() > 1);
    // A file that the user picks.
    const auto path = (std::filesystem::temp_directory_path() / ("druta-radeon-profile-" + std::to_string(GetCurrentProcessId()) + ".json")).wstring();
    auto file = plain(Command::Operation::save_profile); file.profile_path = path;
    CHECK(card->execute(file).ok && read_profile(path) == stock);
    write_profile(path, tune); file.operation = Command::Operation::load_profile;
    CHECK(card->execute(file).ok); tuned(); std::filesystem::remove(path);
    CHECK(!card->execute(file).ok);
    CHECK(card->execute(plain(Command::Operation::reset_controls)).ok);
    // A step that fails takes everything back.
    vr.stuck = 0x18; auto failed = card->execute(catalog(tune));
    CHECK(!failed.ok && failed.may_have_changed && failed.message.find("set again") != std::string::npos); untuned(); vr.stuck = 0xFFFF;
    fake.ignore_writes = true; CHECK(!card->execute(catalog(tune)).ok); fake.ignore_writes = false; untuned();
    box.refuse[0x1A] = 0xFF; CHECK(!card->execute(catalog(tune)).ok); box.refuse.clear();
    for (const auto& f : fake.fields) CHECK(!(f.feature & 0xFFF) || f.value == f.stock);
    CHECK(vr.chips[0x22][0x23] == 0);
    CHECK(card->execute(plain(Command::Operation::reset_controls)).ok);
    // Passing trouble: a short one is waited out, a longer one changes nothing, and the profile works afterwards.
    order.clear();
    vr.foreign = true; failed = card->execute(catalog(tune)); CHECK(!failed.ok && !failed.may_have_changed && order.empty());
    const auto partly = captured(*card);
    CHECK(!inspect_profile(partly).incomplete.empty() && !startup_profile_reason(inspect_profile(partly), uuid, "0000:03:00.0").empty());
    vr.foreign = false; fake.settings_failures = 2;
    CHECK(card->execute(catalog(tune)).ok); tuned();
    CHECK(card->execute(plain(Command::Operation::reset_controls)).ok); order.clear();
    // Values outside what this card takes are refused; a control that is gone is named and left out.
    auto changed = tune; changed["settings"]["core_max_mhz"] = 9000;
    failed = card->execute(catalog(changed)); CHECK(!failed.ok && failed.message.find("9000") != std::string::npos);
    changed = tune; changed["regulators"]["offsets_mv"]["vddgfx"] = 405; CHECK(!card->execute(catalog(changed)).ok);
    changed = tune; changed["regulators"]["current_scale_percent"] = 401; CHECK(!card->execute(catalog(changed)).ok);
    CHECK(order.empty());
    fake.fields[od8::memory_timing].feature = 0;
    auto loaded = card->execute(catalog(tune)); CHECK(loaded.ok && loaded.message.find(radeon_field_name(od8::memory_timing)) != std::string::npos && value_of(od8::core_max) == 3000);
    loaded = card->execute(catalog(stock)); CHECK(loaded.ok && loaded.message.find("left out") == std::string::npos);
    fake.fields[od8::memory_timing].feature = 1;
    CHECK(card->execute(plain(Command::Operation::reset_controls)).ok); untuned();
    // Direct access is the user's switch: by hand it has to be on. At sign-in it opens for the load only.
    CHECK(card->execute(request(Command::Operation::radeon_clock_stop)).ok); order.clear();
    failed = card->execute(catalog(tune)); CHECK(!failed.ok && failed.message.find("Direct access") != std::string::npos && order.empty());
    CHECK(card->execute(catalog(driver_only)).ok); // needs none
    CHECK(card->execute(catalog(tune, true)).ok); tuned(); CHECK(!card->read(true).radeon->clocks_ready && card->read(false).undo_available);
    CHECK(card->open("0000:09:00.0", error)); order.clear(); CHECK(!card->execute(catalog(tune)).ok && !card->execute(catalog(tune, true)).ok && order.empty());
    auto blocked = backend(false); CHECK(blocked->open("0000:03:00.0", error) && !blocked->execute(catalog(stock, true)).ok && order.empty());
    // Damaged files and those of others.
    for (const auto& damage : std::vector<std::function<void(ProfileJson&)>>{[](auto& d) { d["version"] = 2; }, [](auto& d) { d.erase("target"); }, [](auto& d) { d["extra"] = 1; },
            [](auto& d) { d["settings"]["unknown"] = 1; }, [](auto& d) { d["settings"]["core_max_mhz"] = 2.5; }, [](auto& d) { d["settings"]["core_max_mhz"] = "3000"; }, [](auto& d) { d["clocks"]["fclk"].erase("minimum_mhz"); },
            [](auto& d) { d["clocks"]["fclk"]["minimum_mhz"] = -1; }, [](auto& d) { d["clocks"]["uclk"] = d["clocks"]["fclk"]; }, [](auto& d) { d["regulators"]["offsets_mv"]["vddx"] = 5; },
            [](auto& d) { d["regulators"] = 5; }, [](auto& d) { d["settings"] = ProfileJson::array(); }, [](auto& d) { d["target"]["uuid"] = ""; }, [](auto& d) { d.erase("settings"); d.erase("clocks"); d.erase("regulators"); }}) {
        auto bad = tune; damage(bad); CHECK(!inspect_profile(bad).valid && !card->execute(catalog(bad)).ok);
    }
    CHECK(order.empty());
    // A chip without its original gains has no scale to save, and its offsets still come back.
    new_driver(); new_regulators(); box = {}; vr.chips[0x24].clear(); vr.chips[0x26].clear(); vr.chips[0x22][0x2A28] = 0xFFFF;
    card = backend(); CHECK(card->open("0000:03:00.0", error) && card->execute(request(Command::Operation::radeon_clock_start)).ok && card->execute(regulator({{Rail::core, 30}})).ok);
    const auto small = captured(*card);
    CHECK(inspect_profile(small).incomplete.empty() && small["regulators"]["offsets_mv"].size() == 1 && !small["regulators"].contains("current_scale_percent"));
    CHECK(card->execute(regulator({{Rail::core, 0}})).ok && card->execute(catalog(small)).ok && vr.chips[0x22][0x23] == 6);

    // The whole way at sign-in, in a hidden window, with a driver that is not ready at once.
    new_driver(); new_regulators(); box = {}; fake.create_failures = 2;
    Session session(backend(), [] {});
    session.start("0000:03:00.0", uuid);
    StartupProfileLaunch launch; PolicyAnnotations notes; std::optional<StartupResult> result;
    StartupProfile sign_in{"native/tune.json", "Tune", uuid, "0000:03:00.0", tune};
    validate_startup_profile(sign_in);
    CHECK(startup_task_xml(sign_in, L"C:\\Druta\\druta-ui.exe", L"S-1-5-21-1").find(L"druta-radeon-tune") != std::wstring::npos && !startup_xoc(tune, *session.snapshot()));
    launch.start(session, sign_in, true);
    for (int i = 0; i < 1500 && !result; ++i) { result = launch.tick(session, true, notes, 0, true); Sleep(10); }
    CHECK(result && result->ok && session.snapshot()->paused && !session.snapshot()->data.radeon->clocks_ready); tuned();
}
struct Other final : IBackend {
    std::string opened; bool broken = false; int reads = 0;
    std::vector<Device> enumerate() override { if (broken) throw std::runtime_error("no driver"); return {{"0000:01:00.0", "GeForce", "GPU-1"}}; }
    bool open(const std::string& slot, std::string&) override { opened = slot; return slot == "0000:01:00.0"; }
    void close() override {}
    LiveData read(bool) override { ++reads; return {}; }
    ActionResult execute(const Command&) override { ActionResult r; r.ok = true; return r; }
};
void routing() {
    new_driver(); std::string error;
    auto owned = std::make_unique<Other>(); auto& nvidia = *owned;
    auto both = create_gpu_backend(std::move(owned), backend());
    const auto devices = both->enumerate();
    CHECK(devices.size() == 3 && devices[0].slot == "0000:01:00.0" && devices[1].slot == "0000:03:00.0");
    CHECK(both->open("0000:01:00.0", error) && !both->read(true).radeon && nvidia.reads == 1);
    CHECK(both->open("0000:03:00.0", error) && both->read(true).radeon && nvidia.reads == 1 && nvidia.opened == "0000:01:00.0");
    nvidia.broken = true;
    CHECK(both->enumerate().size() == 2);
    fake.installed = false; nvidia.broken = false;
    auto green = create_gpu_backend(std::make_unique<Other>(), backend());
    CHECK(green->enumerate().size() == 1 && green->open("0000:01:00.0", error));
}
void drafts() {
    RadeonData data; data.tuning = true;
    data.settings = {{od8::core_max, {500, 5000, 2940, 2940}}, {od8::core_min, {500, 5000, 500, 500}}, {od8::zero_rpm, {0, 1, 1, 1}}};
    data.clocks[1].range = SmuRange{400, 1800};
    RadeonViewState state; std::string wrong;
    sync_radeon_view(state, data, 1);
    CHECK(!state.dirty() && state.clocks[1].low == 400 && state.clocks[1].high == 1800);
    edit_radeon(state, data, od8::core_max, 9000); CHECK(state.edits.at(od8::core_max) == 5000);
    edit_radeon(state, data, od8::core_max, 2940); CHECK(state.edits.empty());
    edit_radeon(state, data, od8::core_min, 3000); edit_radeon(state, data, od8::zero_rpm, 0);
    CHECK(radeon_edits(state, data, RadeonPart::clocks, wrong).size() == 1 && !wrong.empty());
    CHECK(radeon_edits(state, data, RadeonPart::fan, wrong).size() == 1 && wrong.empty());
    data.settings[od8::zero_rpm].current = 0; sync_radeon_view(state, data, 1);
    CHECK(state.edits.size() == 1 && state.edits.count(od8::core_min)); // the one that the card has now is done
    data.stale = true; sync_radeon_view(state, data, 1); CHECK(state.edits.size() == 1);
    state.clocks[1] = {400, 1500, true}; sync_radeon_view(state, data, 1);
    CHECK(state.clocks[1].high == 1500 && (radeon_clock_edit(state.clocks[1], *data.clocks[1].range) == SmuLimits{{}, 1500u}));
    data.clocks[1].requested = SmuLimits{{}, 1500u}; sync_radeon_view(state, data, 1); CHECK(!state.clocks[1].edited);
    sync_radeon_view(state, data, 2); CHECK(!state.dirty());
    edit_rail_offset(state, data, Rail::core, 50); edit_current_scale(state, data, 150); CHECK(!state.dirty()); // this card has none
    for (auto& rail : data.rails) { rail.offset = 0; rail.gain = rail.original_gain = uint16_t{0x2155}; }
    edit_rail_offset(state, data, Rail::core, 999); edit_rail_offset(state, data, Rail::soc, -13); edit_rail_offset(state, data, Rail::usr, 2); edit_current_scale(state, data, 900);
    CHECK(state.offsets.size() == 2 && state.offsets.at(Rail::core) == 400 && state.offsets.at(Rail::soc) == -15 && state.current_scale == 400);
    data.rails[0].offset = 400; sync_radeon_view(state, data, 2); CHECK(state.offsets.size() == 1 && state.dirty());
    state.revert(); CHECK(!state.dirty());
}
RadeonViewOutput frame(RadeonViewState& state, const RadeonData& data, RadeonPart part, bool unlocked = true, const char* press = nullptr, int field = -1) {
    RadeonViewOutput out;
    for (int pass = 0; pass < (press ? 2 : 1); ++pass) {
        ImGui::GetIO().DisplaySize = {1000, 900};
        ImGui::NewFrame(); ImGui::SetNextWindowSize({900, 800}); ImGui::Begin("Radeon");
        if (press && !pass) {
            const int scope = static_cast<int>(part);
            auto id = ImHashData(&scope, sizeof(scope), ImHashStr("radeon", 0, ImGui::GetCurrentWindow()->ID));
            if (field >= 0) id = ImHashData(&field, sizeof(field), id);
            ImGui::ActivateItemByID(ImHashStr(press, 0, id));
        }
        sync_radeon_view(state, data, 1);
        RadeonViewOutput now;
        draw_radeon_part(state, {data, false, unlocked, true}, part, now);
        ImGui::End(); ImGui::Render();
        out.commands.insert(out.commands.end(), now.commands.begin(), now.commands.end());
    }
    return out;
}
// The same with a mouse: pressed in one frame and let go in a later one, as a hand does it.
std::vector<Command> click(RadeonViewState& state, const RadeonData& data, RadeonPart part, ImVec2 at, std::function<bool()> found) {
    auto& io = ImGui::GetIO(); std::vector<Command> commands;
    const auto step = [&] { const auto now = frame(state, data, part).commands; commands.insert(commands.end(), now.begin(), now.end()); };
    for (; at.y < 800; at.y += 5) {
        io.AddMousePosEvent(at.x, at.y); step(); step();
        if (!found()) continue;
        io.AddMouseButtonEvent(0, true); step(); step(); step();
        io.AddMouseButtonEvent(0, false); step(); step();
        return commands;
    }
    CHECK(!"the control is on the page");
    return commands;
}
std::vector<Command> click(RadeonViewState& state, const RadeonData& data, RadeonPart part, const char* label, int field = -1, float x = 30) {
    frame(state, data, part);
    const auto* window = ImGui::FindWindowByName("Radeon");
    const int scope = static_cast<int>(part);
    auto id = ImHashData(&scope, sizeof(scope), ImHashStr("radeon", 0, window->ID));
    if (field >= 0) id = ImHashData(&field, sizeof(field), id);
    id = ImHashStr(label, 0, id);
    return click(state, data, part, {window->Pos.x + x, window->Pos.y + 25}, [id] { return ImGui::GetHoveredID() == id; });
}
void mouse(const RadeonData& ready) {
    auto data = ready; RadeonViewState state; frame(state, data, RadeonPart::regulators);
    // Types a limit and presses Apply without leaving the field first.
    const auto* window = ImGui::FindWindowByName("Radeon");
    for (auto& rail : data.rails) rail.original_gain = uint16_t{0x22AB}, rail.gain = uint16_t{0x22AB};
    float x = window->Pos.x + window->Size.x;
    bool text = false;
    while (!text && (x -= 20) > window->Pos.x + 300) {
        ImGui::GetIO().AddMousePosEvent(x, window->Pos.y + 60); frame(state, data, RadeonPart::regulators); frame(state, data, RadeonPart::regulators);
        text = ImGui::GetMouseCursor() == ImGuiMouseCursor_TextInput;
    }
    CHECK(text);
    click(state, data, RadeonPart::regulators, {x, window->Pos.y + 25}, [] { return ImGui::GetMouseCursor() == ImGuiMouseCursor_TextInput; });
    auto& io = ImGui::GetIO();
    for (const bool down : {true, false}) { io.AddKeyEvent(ImGuiMod_Ctrl, down); io.AddKeyEvent(ImGuiKey_A, down); frame(state, data, RadeonPart::regulators); }
    io.AddInputCharactersUTF8("200"); for (int i = 0; i < 4; ++i) frame(state, data, RadeonPart::regulators);
    const auto sent = click(state, data, RadeonPart::regulators, "Apply changes");
    CHECK(sent.size() == 1 && sent[0].operation == Command::Operation::radeon_regulator && sent[0].radeon->current_scale == 200);
    state.revert(); edit_rail_offset(state, data, Rail::core, 10);
    const auto offset = click(state, data, RadeonPart::regulators, "Apply changes");
    CHECK(offset.size() == 1 && !offset[0].radeon->current_scale && offset[0].radeon->offsets.size() == 1 && offset[0].radeon->offsets[0].second == 10);
    click(state, data, RadeonPart::regulators, "Discard changes", -1, 150); CHECK(!state.dirty());
    edit_radeon(state, data, od8::power_percent, 5);
    CHECK(click(state, data, RadeonPart::clocks, "Apply changes").size() == 1);
    state.revert(); frame(state, data, RadeonPart::fabric); state.clocks[1].low = 1200; state.clocks[1].edited = true;
    CHECK(click(state, data, RadeonPart::fabric, "Apply limits", 1).size() == 1);
}
void page() {
    ImGui::CreateContext(); auto& io = ImGui::GetIO(); io.IniFilename = nullptr; io.Fonts->AddFontDefault(); io.Fonts->Build();
    new_driver(); std::string error;
    auto card = backend(); CHECK(card->open("0000:03:00.0", error));
    auto data = *card->read(true).radeon;
    RadeonViewState state;
    for (const auto part : {RadeonPart::clocks, RadeonPart::fan, RadeonPart::fabric, RadeonPart::timings, RadeonPart::regulators}) { frame(state, data, part); CHECK(frame(state, data, part).commands.empty() && !state.dirty()); }
    CHECK(frame(state, data, RadeonPart::clocks, true, "Apply changes").commands.empty()); // nothing to apply
    edit_radeon(state, data, od8::memory_timing, 1); edit_radeon(state, data, od8::zero_rpm, 0);
    CHECK(frame(state, data, RadeonPart::timings, false, "Apply changes").commands.empty()); // locked
    CHECK(frame(state, data, RadeonPart::clocks, true, "Apply changes").commands.empty());    // another part's edit
    const auto out = frame(state, data, RadeonPart::timings, true, "Apply changes");
    CHECK(out.commands.size() == 1 && out.commands[0].operation == Command::Operation::radeon_apply);
    CHECK(out.commands[0].radeon->changes.size() == 1 && out.commands[0].radeon->changes[0].field == od8::memory_timing); // only this part
    CHECK(card->execute(out.commands[0]).ok && value_of(od8::memory_timing) == 1 && value_of(od8::zero_rpm) == 1);
    data = *card->read(false).radeon; frame(state, data, RadeonPart::clocks); CHECK(state.edits.size() == 1);
    CHECK(frame(state, data, RadeonPart::regulators, true, "Try again").commands.empty()); // nothing has failed yet
    data.clocks_note = "The register driver did not start";
    CHECK(frame(state, data, RadeonPart::regulators, true, "Try again").commands.size() == 1);
    const auto start = frame(state, data, RadeonPart::fabric, true, "Try again");
    CHECK(start.commands.size() == 1 && start.commands[0].operation == Command::Operation::radeon_clock_start && frame(state, data, RadeonPart::fabric).commands.empty());
    CHECK(frame(state, data, RadeonPart::fabric, false, "Try again").commands.empty()); // locked
    data.clocks_note.clear(); data.clocks_ready = true; data.clocks[1].range = SmuRange{400, 1800};
    frame(state, data, RadeonPart::fabric); state.clocks[1].low = 1200; state.clocks[1].edited = true;
    const auto set = frame(state, data, RadeonPart::fabric, true, "Apply limits", 1);
    CHECK(set.commands.size() == 1 && set.commands[0].radeon->clock == SmuClock::fabric && (set.commands[0].radeon->limits == SmuLimits{1200u, {}}));
    state.clocks[1].low = 1900;
    CHECK(frame(state, data, RadeonPart::fabric, true, "Apply limits", 1).commands.empty());
    data.regulators_ready = true;
    for (auto& rail : data.rails) { rail.offset = 0; rail.gain = rail.original_gain = uint16_t{0x2155}; }
    frame(state, data, RadeonPart::regulators); CHECK(frame(state, data, RadeonPart::regulators, true, "Apply changes").commands.empty());
    edit_rail_offset(state, data, Rail::memory, 25); edit_current_scale(state, data, 130);
    CHECK(frame(state, data, RadeonPart::regulators, false, "Apply changes").commands.empty());
    const auto volt = frame(state, data, RadeonPart::regulators, true, "Apply changes");
    CHECK(volt.commands.size() == 1 && volt.commands[0].operation == Command::Operation::radeon_regulator && volt.commands[0].radeon->current_scale == 130);
    CHECK(volt.commands[0].radeon->offsets.size() == 1 && volt.commands[0].radeon->offsets[0].first == Rail::memory && volt.commands[0].radeon->offsets[0].second == 25);
    mouse(data);
    ImGui::DestroyContext();
}
// One per cent on the power limit, confirmed and taken back. Run it on purpose: it writes to the card.
int live_write() {
    auto card = create_radeon_backend(system_radeon_host()); std::string error;
    const auto devices = card->enumerate();
    if (devices.empty() || !card->open(devices[0].slot, error)) { std::printf("no card %s\n", error.c_str()); return 1; }
    const auto live = card->read(true);
    const auto row = live.radeon->settings.find(od8::power_percent);
    if (!live.radeon->tuning || row == live.radeon->settings.end()) { std::printf("no power limit here\n"); return 1; }
    const int before = row->second.current, other = before < row->second.high ? before + 1 : before - 1;
    const auto set = card->execute(changes({{od8::power_percent, other}}));
    std::printf("%d to %d: %d, %s\n", before, other, set.ok, set.message.c_str());
    if (!set.may_have_changed) return 1;
    const auto back = card->execute(plain(Command::Operation::undo));
    const auto after = card->read(true).radeon->settings;
    bool same = after.size() == live.radeon->settings.size();
    for (const auto& [field, value] : live.radeon->settings) same = same && after.count(field) && after.at(field) == value;
    std::printf("back: %d, %s; every setting as before: %d\n", back.ok, back.message.c_str(), same);
    return set.ok && back.ok && same ? 0 : 1;
}
// VDDGFX 5 mV down and up, with the output voltage that the regulator measures, and then back to what it was.
// Run it on purpose, without another Druta: it writes to the card.
int live_offset() {
    auto host = system_radeon_host(); auto card = create_radeon_backend(system_radeon_host()); std::string error;
    RadeonAdl adl(system_adl()); std::vector<RadeonAdapter> cards;
    if (!adl.adapters(cards, error) || cards.empty() || !card->open(cards[0].slot, error)) { std::printf("no card %s\n", error.c_str()); return 1; }
    const auto start = card->execute(plain(Command::Operation::radeon_clock_start));
    std::printf("%s\n", start.message.c_str());
    const auto offset = [&] { return rail_of(card->read(true), Rail::core).offset; };
    const auto before = offset();
    std::shared_ptr<RegisterPort> port = host.registers(cards[0], error);
    if (!before || !port) { std::printf("no offset here %s\n", error.c_str()); return 1; }
    const auto bus = create_regulator_bus(port, [&](uint8_t chip, const std::vector<uint8_t>& bytes, std::string& why) { return adl.regulator_i2c_write(cards[0].index, chip, bytes, why); }, smu_pause);
    bool good = true;
    std::map<int, std::vector<double>> volts;
    for (int round = 0; good && round < 4; ++round)
        for (const int step : {0, -5, 0, 5}) {
            const auto set = card->execute(regulator({{Rail::core, *before + step}}, {}));
            const auto now = offset();
            good = set.ok && now == *before + step;
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            double sum = 0, asked = 0; int count = 0;
            for (int i = 0; i < 60; ++i) {
                uint16_t out = 0, command = 0;
                if (!bus->read(0x22, 0, 0x8B, out, error) || !bus->read(0x22, 0, 0x21, command, error)) continue;
                sum += out * 1000.0 / 256; asked += command; ++count; // VOUT_MODE 0x18: steps of 1/256 V
            }
            bus->release(0x22);
            std::printf("%+d mV: register %+d mV, output %.1f mV, command %.1f, %d samples; %s\n", step, now.value_or(-999), count ? sum / count : 0, count ? asked / count : 0, count, set.message.c_str());
            if (count) volts[step].push_back(sum / count);
            if (!good) break;
        }
    const auto back = card->execute(regulator({{Rail::core, *before}}, {}));
    const bool restored = offset() == before;
    for (const auto& [step, rows] : volts) { double sum = 0; for (const double v : rows) sum += v; std::printf("mean at %+d mV: %.1f mV\n", step, sum / rows.size()); }
    std::printf("back to %d mV: %d %s\n", *before, restored, back.message.c_str());
    return good && restored ? 0 : 1;
}
int live() {
    auto card = create_radeon_backend(system_radeon_host());
    std::vector<RadeonAdapter> cards; std::string error;
    RadeonAdl adl(system_adl());
    const bool listed = adl.adapters(cards, error);
    std::printf("library %d, list %d, %zu cards %s\n", adl.present(), listed, cards.size(), error.c_str());
    for (const auto& c : cards) {
        if (!card->open(c.slot, error)) { std::printf("%s: %s\n", c.slot.c_str(), error.c_str()); continue; }
        const auto live = card->read(true);
        std::printf("%s (adapter %d) %s family %d, %s, bios %s, tuning %d %s\n", c.slot.c_str(), c.index, c.name.c_str(), c.family.value_or(-1), live.identity.driver,
            live.identity.vbios, live.radeon->tuning, live.radeon->note.c_str());
        for (const auto& [field, row] : live.radeon->settings) std::printf("  %2d %-24s %d to %d, stock %d, now %d\n", field, radeon_field_name(field), row.low, row.high, row.stock, row.current);
        RegisterBlock block, memory;
        const bool found = radeon_register_block(c.instance, c.bus, c.device, c.function, block, memory, error);
        std::printf("  registers %d: 0x%llX, 0x%llX bytes %s\n", found, block.base, block.size, found ? "" : error.c_str());
        std::printf("  memory: 0x%llX, 0x%llX bytes\n", memory.base, memory.size);
        std::shared_ptr<RegisterPort> port = found ? open_inpout(block, memory, error) : nullptr;
        if (!port) { std::printf("  register driver: %s\n", error.c_str()); continue; }
        RadeonSmu smu(port, smu_pause);
        if (!smu.probe(error)) { std::printf("  power controller: %s\n", error.c_str()); continue; }
        std::printf("  power controller %s\n", smu.version().c_str());
        for (const auto clock : {SmuClock::soc, SmuClock::fabric}) {
            SmuRange range;
            if (smu.range(clock, range, error)) std::printf("  %s %u to %u MHz\n", smu_clock_name(clock), range.low, range.high);
            else std::printf("  %s: %s\n", smu_clock_name(clock), error.c_str());
        }
        SmuMetrics metrics_now(port);
        for (int i = 0; i < 3; ++i) {
            RadeonSensors sensors;
            const auto clocks = metrics_now.read([&] { adl.sensors(c.index, sensors, error); }, [&] { return std::array<std::optional<int>, 3>{sensors[pmlog::temp_edge], sensors[pmlog::temp_hotspot], std::nullopt}; });
            std::printf("  now SOCCLK %d, FCLK %d MHz\n", clocks.soc, clocks.fabric);
        }
        // Selects pages of the regulators and reads; no value of theirs is written.
        RadeonRegulators chips(create_regulator_bus(port, [&](uint8_t chip, const std::vector<uint8_t>& bytes, std::string& why) { return adl.regulator_i2c_write(c.index, chip, bytes, why); }, smu_pause));
        const bool there = chips.probe(error);
        std::printf("  voltage regulators %d: %s %s\n", there, chips.chips().c_str(), error.c_str());
        for (int round = 0; there && round < 5; ++round) {
            const auto started = std::chrono::steady_clock::now();
            const auto now = chips.read(error);
            for (const Rail rail : radeon_rails) std::printf("  %s offset %d mV (0x%X) gain 0x%X of 0x%X, stored 0x%X;\n", rail_name(rail), regulator_offset(now[static_cast<size_t>(rail)].offset.value_or(0)),
                now[static_cast<size_t>(rail)].offset.value_or(0xFFFF), now[static_cast<size_t>(rail)].gain.value_or(0xFFFF),
                now[static_cast<size_t>(rail)].original_gain.value_or(0xFFFF), now[static_cast<size_t>(rail)].stored_gain.value_or(0xFFFF));
            std::printf(" %s %lld ms\n", error.c_str(), static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count()));
        }
    }
    return 0;
}
}
int main(int argc, char** argv) {
    if (argc > 1 && !std::strcmp(argv[1], "--live")) return live();
    if (argc > 1 && !std::strcmp(argv[1], "--live-write")) return live_write();
    if (argc > 1 && !std::strcmp(argv[1], "--live-offset")) return live_offset();
    listing(); writing(); reading(); mailbox(); clocks(); encodings(); regulators(); running_clocks(); partial_regulators(); profiles(); routing(); drafts(); page();
    std::printf("%d Radeon checks passed\n", checks);
    return 0;
}
