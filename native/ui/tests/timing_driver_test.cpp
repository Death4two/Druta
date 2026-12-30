// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "timing_driver.h"
#include <drutacore/drutacore.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <windows.h>
using namespace druta::ui;
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"%d: %s\n",__LINE__,#x);std::abort();}}while(false)
namespace {
// nvtunedrv as its public header describes it: CTL_CODE(0x22, function, buffered, access).
constexpr uint32_t version_code = 0x226000, map_code = 0x226004, read_code = 0x22600C, write_code = 0x22A010;
struct Driver {
    uint32_t open_error = 0, abi = 1, vendor = 0x10DE, device = 0x100A, refuse_offset = 0, write_error = 0;
    std::map<uint32_t, uint32_t> words;
    std::vector<std::pair<uint32_t, uint32_t>> writes;
    std::set<uint32_t> codes;
    uint32_t bus = 99, slot = 99, function = 99;
    int opened = 0;
    TimingDriverOpen open() {
        return [this](uint32_t& error) -> TimingDriverControl {
            error = open_error;
            if (open_error) return {};
            ++opened;
            return [this](uint32_t code, const void* in, uint32_t in_size, void* out, uint32_t out_size) -> uint32_t {
                codes.insert(code);
                const auto* args = static_cast<const uint32_t*>(in);
                auto* result = static_cast<uint32_t*>(out);
                if (code == version_code) { CHECK(!in_size && out_size == 16); result[0] = abi; return 0; }
                if (code == map_code) {
                    CHECK(in_size == 16 && out_size == 40); bus = args[0]; slot = args[1]; function = args[2];
                    result[0] = 7; result[1] = 0x1000000; result[4] = vendor; result[5] = device; return 0;
                }
                CHECK(args[0] == 7);
                if (args[1] == refuse_offset && refuse_offset) return 5;
                if (code == read_code) {
                    CHECK(in_size == 8 && out_size == 8);
                    const auto found = words.find(args[1]); result[0] = found == words.end() ? 0xBADF1000u : found->second; return 0;
                }
                CHECK(code == write_code && in_size == 16 && !out && !out_size);
                writes.emplace_back(args[1], args[2]);
                if (!write_error) words[args[1]] = args[2];
                return write_error;
            };
        };
    }
};
uint32_t word_of(const TimingRead& read, const char* name) {
    const auto found = std::find_if(read.words.begin(), read.words.end(), [&](const auto& w) { return w.first == name; });
    return found == read.words.end() ? 0 : found->second;
}
void registers_test() {
    // Every generation the page can name, by its BOOT_0 word.
    const struct { uint32_t boot0; const char* name; TimingLayoutKind layout; bool writable; } chips[] = {
        {0x0F1000A1, "GK110B", TimingLayoutKind::legacy, true}, {0x124000A1, "GM204", TimingLayoutKind::legacy, true},
        {0x0C0000A3, "GF100", TimingLayoutKind::legacy, true}, {0x092000A2, "G92", TimingLayoutKind::tesla, true},
        {0x134000A1, "GP104", TimingLayoutKind::modern, true}, {0x162000A1, "TU102", TimingLayoutKind::modern, false},
        {0x1B2000A1, "GB202", TimingLayoutKind::modern, false}};
    for (const auto& expected : chips) {
        const auto chip = timing_chip(expected.boot0);
        CHECK(chip.codename == expected.name && chip.layout == expected.layout && chip.writable == expected.writable);
    }
    // A chip the table does not name still has its generation's layout.
    const auto unnamed = timing_chip(0x135000A1);
    CHECK(unnamed.codename.empty() && unnamed.family == "Pascal" && unnamed.layout == TimingLayoutKind::modern && unnamed.writable);
    CHECK(timing_architecture_writable(DC_ARCH_TESLA) && timing_architecture_writable(DC_ARCH_FERMI) && timing_architecture_writable(DC_ARCH_PASCAL));
    CHECK(!timing_architecture_writable(5) && !timing_architecture_writable(6) && !timing_architecture_writable(10));
    for (const auto kind : {TimingLayoutKind::tesla, TimingLayoutKind::legacy, TimingLayoutKind::modern}) {
        const auto& layout = timing_layout(kind);
        CHECK(layout.kind == kind && layout.base && !layout.registers.empty() && !layout.fields.empty());
        std::map<std::string, uint32_t> used;
        std::set<std::string> names;
        for (const auto& field : layout.fields) {
            CHECK(field.width >= 1 && field.lo + field.width <= 32 && *field.description && names.insert(field.name).second);
            CHECK(std::any_of(layout.registers.begin(), layout.registers.end(), [&](const auto& r) { return std::string(r.name) == field.reg; }));
            const uint32_t mask = (field.width == 32 ? ~0u : (1u << field.width) - 1u) << field.lo;
            CHECK(!(used[field.reg] & mask)); used[field.reg] |= mask;
        }
    }
    CHECK(timing_layout(TimingLayoutKind::legacy).base == 0x10F000 && timing_layout(TimingLayoutKind::modern).base == 0x9A0000);
}
void stock_text() {
    const TimingStock stock{"GK110B", {{"CONFIG0", 0x18647247}, {"CONFIG10", 0}}};
    TimingStock back;
    CHECK(timing_stock_text(stock) == "GK110B;CONFIG0=18647247;CONFIG10=00000000" && parse_timing_stock(timing_stock_text(stock), back) && back == stock);
    // Anything else is no record, and leaves the earlier one alone.
    for (const char* bad : {"", "GK110B", ";CONFIG0=18647247", "GK110B;CONFIG0", "GK110B;CONFIG0=1864724", "GK110B;CONFIG0=1864724G", "GK110B;CONFIG0=18647247;;", "GK110B;=18647247"})
        CHECK(!parse_timing_stock(bad, back) && back == stock);
    CHECK(!parse_timing_stock(std::string(5000, 'A'), back) && !parse_timing_stock("GK110B;" + std::string(5000, 'A') + "=18647247", back));
}
}
int main() {
    registers_test(); stock_text();
    TimingTarget target;
    CHECK(timing_target("0000:02:00.0", 0x100A, target) && target.bus == 2 && !target.device && !target.function && target.pci_device_id == 0x100A);
    CHECK(timing_target("00000000:0B:1F.7", 0, target) && target.bus == 11 && target.device == 31 && target.function == 7);
    CHECK(!timing_target("0001:02:00.0", 0, target) && !timing_target("02:00.0", 0, target) && !timing_target("", 0, target));
    CHECK(timing_target("0000:02:00.0", 0x100A, target));

    Driver driver;
    driver.words = {{0, 0x0F1000A1}, {0x10F290, 0x18647247}, {0x10F294, 0x01264290}, {0x10F2A0, 0xBAD0011F}, {0x10F2A4, 0xFFFFFFFF}};
    auto device = make_timing_device(target, driver.open());
    CHECK(driver.opened == 0); // nothing happens before it is asked for
    auto read = device->read();
    CHECK(read.ok && read.chip.codename == "GK110B" && read.words.size() == 2);
    CHECK(word_of(read, "CONFIG0") == 0x18647247 && word_of(read, "CONFIG1") == 0x01264290);
    CHECK(driver.bus == 2 && driver.slot == 0 && driver.function == 0 && driver.writes.empty());

    std::string error; bool sent = false;
    CHECK(device->write("CONFIG0", 0x18647248, error, sent) && sent && driver.writes.size() == 1 && driver.writes[0] == std::make_pair(0x10F290u, 0x18647248u));
    CHECK(!device->write("PCI_ROM", 1, error, sent) && !sent && driver.writes.size() == 1);
    driver.refuse_offset = 0x10F290;
    CHECK(!device->write("CONFIG0", 1, error, sent) && !sent && !error.empty() && driver.writes.size() == 1);
    driver.refuse_offset = 0; driver.write_error = 31;
    CHECK(!device->write("CONFIG0", 1, error, sent) && sent); // an unclear end counts as sent
    driver.write_error = 0;
    CHECK(driver.codes.count(0x226008) == 0); // the mapping is shared and is never released

    // Another card at this address, or no answer from the chip.
    driver.device = 0x1B80; read = device->read(); CHECK(!read.ok && read.error == "The timing driver answered for a different card");
    CHECK(!device->write("CONFIG0", 1, error, sent) && !sent);
    driver.device = 0x100A; driver.vendor = 0x1002; CHECK(!device->read().ok); driver.vendor = 0x10DE;
    driver.words[0] = 0xFFFFFFFF; CHECK(!device->read().ok); driver.words[0] = 0x0F1000A1;
    CHECK(device->read().ok);
    driver.words = {{0, 0x0F1000A1}, {0x10F290, 0}, {0x10F294, 0}}; read = device->read();
    CHECK(!read.ok && read.error.find("zero") != std::string::npos);
    // A driver without this generation's registers says so.
    driver.words = {{0, 0x0F1000A1}}; CHECK(!device->read().ok);

    // Turing answers and takes no write.
    driver.words = {{0, 0x162000A1}, {0x9A0290, 0x18647247}};
    read = device->read(); CHECK(read.ok && !read.chip.writable && word_of(read, "CONFIG0") == 0x18647247);
    const auto writes = driver.writes.size();
    CHECK(!device->write("CONFIG0", 1, error, sent) && !sent && driver.writes.size() == writes);

    CHECK(timing_driver_info(driver.open()).status == TimingDriverStatus::ready);
    driver.abi = 2; CHECK(timing_driver_info(driver.open()).status == TimingDriverStatus::incompatible && !device->read().ok); driver.abi = 1;
    driver.open_error = 2; CHECK(timing_driver_info(driver.open()).status == TimingDriverStatus::stopped);
    CHECK(device->read().error == "The timing driver (nvtunedrv) is not running");
    driver.open_error = 5; CHECK(timing_driver_info(driver.open()).status == TimingDriverStatus::denied);
    driver.open_error = 0; CHECK(device->read().ok); // started again: the same device object works
    CHECK(timing_driver_info(driver.open()).status == TimingDriverStatus::ready);
    CHECK(timing_driver_start_error(577).find("test signing") != std::string::npos && timing_driver_start_error(1275).find("Memory integrity") != std::string::npos);
    // Windows words this message in the language of the PC; the window takes UTF-8.
    const auto worded = timing_driver_start_error(1450);
    CHECK(worded.find("Windows error 1450: ") != std::string::npos);
    CHECK(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, worded.data(), static_cast<int>(worded.size()), nullptr, 0) > 0);
    std::puts("Timing driver passed");
}
