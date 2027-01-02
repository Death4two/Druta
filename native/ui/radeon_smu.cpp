/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "radeon_smu.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cfgmgr32.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <utility>
#include <vector>

namespace druta::ui {
namespace {
// MP1 C2PMSG_66, _82 and _90: dwords 0x282, 0x292 and 0x29A of the block at dword 0x16000.
constexpr uint32_t message_register = smu_mailbox[0], parameter_register = smu_mailbox[1], response_register = smu_mailbox[2];
static_assert(message_register == (0x16000 + 0x282) * 4 && parameter_register == (0x16000 + 0x292) * 4 && response_register == (0x16000 + 0x29A) * 4);
constexpr uint32_t get_version = 0x02, set_soft_min = 0x19, set_soft_max = 0x1A, get_min_frequency = 0x1D, get_max_frequency = 0x1E;
constexpr uint32_t reply_ok = 0x01, reply_busy = 0xFC, reply_prerequisite = 0xFD, reply_unknown = 0xFE, reply_failed = 0xFF;
constexpr uint32_t gone = 0xFFFFFFFF, automatic_high = 0xFFFF;
constexpr int looks = 2000, attempts = 3;

std::string hex(uint32_t value) { char text[16]{}; std::snprintf(text, sizeof(text), "0x%X", value); return text; }
const char* refusal(uint32_t reply) {
    switch (reply) {
    case reply_busy: return "the power controller is busy";
    case reply_prerequisite: return "the power controller cannot do this in its present state";
    case reply_unknown: return "the power controller does not know this request";
    case reply_failed: return "the power controller refused the request";
    }
    return nullptr;
}
}
const char* smu_clock_name(SmuClock clock) {
    switch (clock) {
    case SmuClock::core: return "GFXCLK";
    case SmuClock::soc: return "SOCCLK";
    case SmuClock::memory: return "UCLK";
    case SmuClock::fabric: return "FCLK";
    }
    return "clock";
}
RadeonSmu::RadeonSmu(std::shared_ptr<RegisterPort> port, std::function<void()> wait) : port_(std::move(port)), wait_(std::move(wait)) {}

// AMD's driver sends its own messages here at any time. It waits for a reply before it sends, as this does, so
// a request without a reply keeps the other side waiting. What is left is the moment between the look and the
// write; the registers are therefore read again after the reply, and a request that was overtaken is repeated.
SmuReply RadeonSmu::send_once(uint32_t message, uint32_t parameter, bool& retry) {
    SmuReply out;
    retry = false;
    const auto read = [&](uint32_t reg, uint32_t& value) {
        if (port_->read(reg, value)) return true;
        out.error = "The registers of this card could not be read"; return false;
    };
    const auto settled = [&](uint32_t& reply) {
        for (int look = 0; look < looks; ++look) {
            if (!read(response_register, reply)) return false;
            if (reply == gone) { out.error = "The power controller of this card does not answer. The card may be asleep"; return false; }
            if (reply) return true;
            wait_();
        }
        return true;
    };
    uint32_t reply = 0;
    if (!settled(reply)) return out;
    if (!reply) { out.error = "The power controller is still busy with an earlier request"; return out; }
    if (!port_->write(response_register, 0) || !port_->write(parameter_register, parameter)) {
        (void)port_->write(response_register, reply); // nothing was asked: the driver must not wait for an answer
        out.error = "The registers of this card could not be written"; return out;
    }
    out.sent = true;
    if (!port_->write(message_register, message)) { out.error = "The registers of this card could not be written"; return out; }
    if (!settled(reply)) return out;
    if (!reply) { out.error = "The power controller did not answer request " + hex(message); return out; }
    uint32_t value = 0, sent = 0, last = 0;
    if (!read(parameter_register, value) || !read(message_register, sent) || !read(response_register, last)) return out;
    if (sent != message || last != reply) { retry = true; out.error = "AMD's driver used the power controller at the same time"; return out; }
    if (reply != reply_ok) {
        const char* reason = refusal(reply);
        out.error = reason ? "Request " + hex(message) + ": " + reason : "Request " + hex(message) + ": unexpected answer " + hex(reply);
        retry = reply == reply_busy;
        return out;
    }
    out.ok = true; out.value = value;
    return out;
}
SmuReply RadeonSmu::send(uint32_t message, uint32_t parameter) {
    SmuReply out;
    bool sent = false;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        bool retry = false;
        out = send_once(message, parameter, retry);
        sent = sent || out.sent;
        if (out.ok || !retry) break;
        wait_();
    }
    out.sent = sent;
    return out;
}
bool RadeonSmu::query(uint32_t message, uint32_t parameter, uint32_t& value, std::string& error) {
    const auto reply = send(message, parameter);
    value = reply.value; error = reply.error;
    return reply.ok;
}
bool RadeonSmu::probe(std::string& error) {
    uint32_t first = 0, second = 0;
    if (!query(get_version, 0, first, error) || !query(get_version, 0, second, error)) return false;
    if (!first || first == gone || first != second) { error = "The power controller gave no valid firmware version"; return false; }
    char text[32]{};
    std::snprintf(text, sizeof(text), "%u.%u.%u.%u", first >> 24, (first >> 16) & 0xFF, (first >> 8) & 0xFF, first & 0xFF);
    version_ = text;
    return true;
}
bool RadeonSmu::range(SmuClock clock, SmuRange& out, std::string& error) {
    const uint32_t which = static_cast<uint32_t>(clock) << 16;
    SmuRange read;
    if (!query(get_min_frequency, which, read.low, error) || !query(get_max_frequency, which, read.high, error)) return false;
    if (!read.high || read.high >= automatic_high || read.low > read.high) {
        error = std::string(smu_clock_name(clock)) + ": the power controller gave the range " + std::to_string(read.low) + " to " + std::to_string(read.high);
        return false;
    }
    out = read;
    return true;
}
SmuReply RadeonSmu::set(SmuClock clock, const SmuLimits& limits) {
    SmuReply out;
    SmuRange allowed;
    const std::string name = smu_clock_name(clock);
    if (limits.low || limits.high) {
        if (!range(clock, allowed, out.error)) return out;
        // Above the range the firmware decides; its answer says what it took.
        for (const auto& limit : {limits.low, limits.high}) if (limit && (*limit < allowed.low || *limit + 1 >= automatic_high)) {
            out.error = name + ": " + std::to_string(*limit) + " MHz is not a clock of this card (" + std::to_string(allowed.low) + " to " + std::to_string(allowed.high) + " MHz)";
            return out;
        }
        if (limits.low && limits.high && *limits.low > *limits.high) { out.error = name + ": the minimum is above the maximum"; return out; }
    }
    const uint32_t which = static_cast<uint32_t>(clock) << 16;
    // The firmware rounds a maximum down to its own steps; AMD's Linux driver adds 1 MHz against that.
    const uint32_t high = limits.high ? *limits.high + 1 : automatic_high, low = limits.low.value_or(0);
    // The old minimum may be above the new maximum: lift it first, then set both.
    const std::pair<uint32_t, uint32_t> steps[]{{set_soft_min, which}, {set_soft_max, which | high}, {set_soft_min, which | low}};
    bool sent = false;
    SmuRange took;
    for (size_t step = 0; step < 3; ++step) {
        if (step == 2 && !low) break;
        out = send(steps[step].first, steps[step].second);
        sent = sent || out.sent;
        if (!out.ok) { out.error = name + ": " + out.error; break; }
        (step == 1 ? took.high : took.low) = out.value & 0xFFFF;
    }
    out.sent = sent; out.took = took;
    return out;
}

namespace {
// Resolved at run time, as the import rules of the Windows 7 build ask for.
struct ConfigManager {
    HMODULE library = LoadLibraryW(L"cfgmgr32.dll");
    template<typename T> T get(const char* name) const { return library ? reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(library, name))) : nullptr; }
    decltype(&CM_Locate_DevNodeW) locate = get<decltype(&CM_Locate_DevNodeW)>("CM_Locate_DevNodeW");
    decltype(&CM_Get_DevNode_Registry_PropertyW) property = get<decltype(&CM_Get_DevNode_Registry_PropertyW)>("CM_Get_DevNode_Registry_PropertyW");
    decltype(&CM_Get_First_Log_Conf) first = get<decltype(&CM_Get_First_Log_Conf)>("CM_Get_First_Log_Conf");
    decltype(&CM_Get_Next_Res_Des) next = get<decltype(&CM_Get_Next_Res_Des)>("CM_Get_Next_Res_Des");
    decltype(&CM_Free_Res_Des_Handle) free_resource = get<decltype(&CM_Free_Res_Des_Handle)>("CM_Free_Res_Des_Handle");
    decltype(&CM_Get_Res_Des_Data_Size) data_size = get<decltype(&CM_Get_Res_Des_Data_Size)>("CM_Get_Res_Des_Data_Size");
    decltype(&CM_Get_Res_Des_Data) data = get<decltype(&CM_Get_Res_Des_Data)>("CM_Get_Res_Des_Data");
    decltype(&CM_Free_Log_Conf_Handle) free_list = get<decltype(&CM_Free_Log_Conf_Handle)>("CM_Free_Log_Conf_Handle");
    bool ready() const { return locate && property && first && next && free_resource && data_size && data && free_list; }
    ConfigManager() = default;
    ~ConfigManager() { if (library) FreeLibrary(library); }
    ConfigManager(const ConfigManager&) = delete;
    ConfigManager& operator=(const ConfigManager&) = delete;
};
}
bool radeon_register_block(const std::wstring& instance, uint32_t bus, uint32_t device, uint32_t function, RegisterBlock& out, RegisterBlock& memory, std::string& error) {
    const ConfigManager cm;
    if (!cm.ready()) { error = "Windows' device functions are not available"; return false; }
    DEVINST node = 0;
    if (instance.empty() || cm.locate(&node, const_cast<wchar_t*>(instance.c_str()), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) {
        error = "Windows does not list this card"; return false;
    }
    const auto number = [&](ULONG property, DWORD& value) {
        ULONG size = sizeof(value);
        return cm.property(node, property, nullptr, &value, &size, 0) == CR_SUCCESS && size == sizeof(value);
    };
    DWORD on_bus = 0, address = 0;
    if (!number(CM_DRP_BUSNUMBER, on_bus) || !number(CM_DRP_ADDRESS, address) || on_bus != bus || address != (device << 16 | function)) {
        error = "Windows and AMD's driver disagree on the PCI address of this card"; return false;
    }
    LOG_CONF configuration = 0;
    if (cm.first(&configuration, node, ALLOC_LOG_CONF) != CR_SUCCESS) { error = "Windows gave no resources for this card"; return false; }
    // The card has one block of registers. Its memory and the doorbells are prefetchable, the registers are not.
    std::vector<RegisterBlock> blocks;
    memory = {};
    // The card's memory is the largest prefetchable range. Windows lists a range of 4 GB or more as another type.
    const auto each = [&](RESOURCEID type, const auto& found) {
        RES_DES at = configuration, next = 0;
        while (cm.next(&next, at, type, nullptr, 0) == CR_SUCCESS) {
            if (at != configuration) cm.free_resource(at);
            at = next;
            ULONG size = 0;
            if (cm.data_size(&size, at, 0) != CR_SUCCESS) continue;
            std::vector<unsigned char> data(size);
            if (cm.data(at, data.data(), size, 0) == CR_SUCCESS) found(data);
        }
        if (at != configuration) cm.free_resource(at);
    };
    const auto larger = [&](const RegisterBlock& block) { if (block.size > memory.size) memory = block; };
    each(ResType_Mem, [&](const std::vector<unsigned char>& data) {
        if (data.size() < sizeof(MEM_DES)) return;
        const auto& range = reinterpret_cast<const MEM_RESOURCE*>(data.data())->MEM_Header;
        if (range.MD_Alloc_End <= range.MD_Alloc_Base) return;
        const RegisterBlock block{range.MD_Alloc_Base, range.MD_Alloc_End - range.MD_Alloc_Base + 1};
        if ((range.MD_Flags & mMD_Prefetchable) == fMD_Prefetchable) larger(block);
        // A card that shows the PC's first picture has the small VGA range too, which cannot hold the mailbox.
        else if (block.size >= uint64_t{response_register} + sizeof(uint32_t)) blocks.push_back(block);
    });
    each(ResType_MemLarge, [&](const std::vector<unsigned char>& data) {
        if (data.size() < sizeof(MEM_LARGE_DES)) return;
        const auto& range = reinterpret_cast<const MEM_LARGE_RESOURCE*>(data.data())->MEM_LARGE_Header;
        if (range.MLD_Alloc_End > range.MLD_Alloc_Base) larger({range.MLD_Alloc_Base, range.MLD_Alloc_End - range.MLD_Alloc_Base + 1});
    });
    cm.free_list(configuration);
    if (blocks.size() != 1) { error = "The register block of this card was not found"; return false; }
    out = blocks[0];
    return true;
}

SmuClocks SmuMetrics::read(const std::function<void()>& query, const std::function<std::array<std::optional<int>, 3>()>& temperatures) {
    std::atomic<bool> watching{false}, finished{false};
    std::optional<uint64_t> seen;
    std::thread watcher([&] {
        std::optional<uint32_t> high, low;
        watching = true;
        while (!finished) {
            uint32_t message = 0, parameter = 0, response = 0;
            if (!port_->read(smu_mailbox[0], message) || !port_->read(smu_mailbox[1], parameter) || !port_->read(smu_mailbox[2], response)) return;
            if (response == 1 && message == set_address_high) high = parameter;
            if (response == 1 && message == set_address_low) low = parameter;
            if (message == read_table && parameter == metrics_table && high && low) seen = (uint64_t{*high} << 32 | *low) & memory_mask;
        }
    });
    while (!watching) std::this_thread::yield();
    try { query(); } catch (...) { finished = true; watcher.join(); throw; }
    finished = true;
    watcher.join();
    // The driver keeps the place of its table, so a reading that was not seen in time does no harm.
    if (seen) table_ = seen;
    SmuClocks out;
    // SmuMetrics_t of smu13_driver_if_v13_0_0.h and _v13_0_7.h: 13 clocks in MHz, and the temperatures from byte 120 on.
    std::array<uint32_t, 33> table{};
    if (!table_ || !port_->read_memory(*table_, table.data(), sizeof(table))) return out;
    const auto half = [&](size_t byte) { return static_cast<int>(table[byte / 4] >> (byte % 4 * 8) & 0xFFFF); };
    constexpr size_t places[]{120, 122, 128}; // edge, hotspot, memory
    const auto reported = temperatures();
    int same = 0;
    for (size_t i = 0; i < reported.size(); ++i) if (reported[i]) { if (std::abs(half(places[i]) - *reported[i]) > 1) return out; ++same; }
    if (same < 2) return out;
    const auto clock = [&](SmuClock which) { const auto mhz = table[static_cast<size_t>(which)]; return mhz < 10000 ? static_cast<int>(mhz) : 0; };
    out.soc = clock(SmuClock::soc); out.fabric = clock(SmuClock::fabric);
    return out;
}
void smu_pause() { Sleep(1); }
}
