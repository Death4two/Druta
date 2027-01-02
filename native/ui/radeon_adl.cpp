/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "radeon_adl.h"
#include <drutacore/drutacore.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <setupapi.h>
#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <tuple>

namespace druta::ui {
namespace {
constexpr int path_size = 256, sensor_count = 256, max_settings = 128, attempts = 3;
constexpr int adl_ok = 0, adl_ok_warning = 1, adl_not_supported = -8;

// Structures of the ADL SDK (adl_structures.h).
struct AdapterInfo {
    int size, index;
    char udid[path_size];
    int bus, device, function, vendor;
    char name[path_size], display[path_size];
    int present, exist;
    char driver_path[path_size], driver_path_ext[path_size], pnp[path_size];
    int os_display;
};
static_assert(sizeof(AdapterInfo) == 1572);
struct GcnInfo { int compute_units, texture_units, render_units, family, revision; int spare[16]; };
struct InitSetting { int feature, low, high, stock; };
static_assert(sizeof(InitSetting) == 16);
struct SetItem { int value, requested, reset; };
struct SetSettings { int count; SetItem items[max_settings]; };
static_assert(sizeof(SetItem) == 12 && offsetof(SetSettings, items) == 4);
struct CurrentSettings { int count; int values[max_settings]; };
struct PmLog { int size; struct { int supported, value; } sensors[sensor_count]; };
static_assert(sizeof(PmLog) == 2052);
struct BiosInfo { char part[path_size], version[path_size], date[path_size]; };
struct VersionInfo { char driver[path_size], catalyst[path_size], adrenalin[path_size], link[path_size]; };

void* __stdcall allocate(int size) { return size > 0 ? std::malloc(static_cast<size_t>(size)) : nullptr; }

template<size_t N> std::string text(const char (&field)[N]) {
    const auto* end = static_cast<const char*>(std::memchr(field, 0, N));
    return std::string(field, end ? end : field + N);
}
std::string failure(const char* what, int code) { return std::string(what) + " (ADL " + std::to_string(code) + ")"; }
// ADL gives names in the code page of Windows.
std::wstring wide(const std::string& value) {
    const int size = MultiByteToWideChar(CP_ACP, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(std::max(size, 0)), L'\0');
    if (size > 0) MultiByteToWideChar(CP_ACP, 0, value.data(), static_cast<int>(value.size()), out.data(), size);
    return out;
}
// "PCI_VEN_1002&DEV_744C&SUBSYS_...&REV_C8_6&38A90136&0&00000009&02A": the last part numbers the output, not the card.
std::string card_identity(const std::string& udid, const std::string& pnp) {
    // It has to fit into dc_gpu_identity::uuid. The end is what tells two equal cards apart.
    constexpr size_t room = sizeof(dc_gpu_identity::uuid) - 1 - 4;
    const auto& name = pnp.empty() ? udid : pnp;
    return "AMD-" + (name.size() > room ? name.substr(name.size() - room) : name);
}
uint32_t pci_device(const std::string& pnp) {
    const auto at = pnp.find("DEV_");
    return at == std::string::npos ? 0 : static_cast<uint32_t>(std::strtoul(pnp.substr(at + 4, 4).c_str(), nullptr, 16));
}
}

// ADL2_Display_WriteAndReadSMUI2C reaches the second I2C bus of the power controller only. The voltage regulators are on
// the first one, so Druta sends the same request with the other number, as read from AMD's library and driver.
struct I2cRequest {
    int size, code, zero[2];
    int body, flags, bus, address, offset, speed, action, count;
    uint8_t data[256];
    int read, reserved[8];
};
struct I2cAnswer { int size; uint8_t data[256]; int count, status, reserved[13]; };
static_assert(sizeof(I2cRequest) == 340 && offsetof(I2cRequest, data) == 48 && offsetof(I2cRequest, read) == 304);
static_assert(sizeof(I2cAnswer) == 320 && offsetof(I2cAnswer, status) == 264);
struct DriverPacket { int adapter, input_size; void* input; int output_size; void* output; int result, flags; }; // nonzero flags are refused
static_assert(sizeof(void*) != 8 || (sizeof(DriverPacket) == 40 && offsetof(DriverPacket, flags) == 36));
constexpr int smu_i2c_code = 0xC000AD;

struct RadeonAdl::Api {
    using Allocate = void*(__stdcall*)(int);
    int (*create)(Allocate, int, void**) = nullptr;
    int (*destroy)(void*) = nullptr;
    int (*count)(void*, int*) = nullptr;
    int (*info)(void*, AdapterInfo*, int) = nullptr;
    int (*active)(void*, int, int*) = nullptr;
    int (*gcn)(void*, int, GcnInfo*) = nullptr;
    int (*bios)(void*, int, BiosInfo*) = nullptr;
    int (*versions)(void*, VersionInfo*) = nullptr;
    int (*caps)(void*, int, int*, int*, int*) = nullptr;
    int (*init)(void*, int, int*, int*, InitSetting**) = nullptr;
    int (*current)(void*, int, int*, int**) = nullptr;
    int (*set)(void*, int, SetSettings*, CurrentSettings*) = nullptr;
    int (*pmlog)(void*, int, PmLog*) = nullptr;
    int (*packet)(void*, DriverPacket*) = nullptr;
};

// The folders with the user-mode driver of each AMD card that is present, as Windows has them for the driver now in use.
static std::vector<std::wstring> driver_folders() {
    std::vector<std::wstring> out;
    const HMODULE setup = LoadLibraryW(L"setupapi.dll");
    if (!setup) return out;
    const auto find = [&](auto& target, const char* name) {
        target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(reinterpret_cast<void*>(GetProcAddress(setup, name)));
        return target != nullptr;
    };
    decltype(&SetupDiGetClassDevsW) devices = nullptr;
    decltype(&SetupDiEnumDeviceInfo) next = nullptr;
    decltype(&SetupDiGetDeviceInstanceIdW) name_of = nullptr;
    decltype(&SetupDiOpenDevRegKey) open = nullptr;
    decltype(&SetupDiDestroyDeviceInfoList) close = nullptr;
    const GUID display{0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
    if (find(devices, "SetupDiGetClassDevsW") && find(next, "SetupDiEnumDeviceInfo") && find(name_of, "SetupDiGetDeviceInstanceIdW") &&
        find(open, "SetupDiOpenDevRegKey") && find(close, "SetupDiDestroyDeviceInfoList")) {
        const HDEVINFO list = devices(&display, nullptr, nullptr, DIGCF_PRESENT);
        SP_DEVINFO_DATA device{};
        device.cbSize = sizeof(device);
        for (DWORD i = 0; list != INVALID_HANDLE_VALUE && next(list, i, &device); ++i) {
            wchar_t name[512]{};
            if (!name_of(list, &device, name, 512, nullptr) || !wcsstr(name, L"VEN_1002")) continue;
            const HKEY key = open(list, &device, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_QUERY_VALUE);
            if (key == INVALID_HANDLE_VALUE) continue;
            // Several full paths, each with its zero; two more behind them in case the value lacks its own.
            wchar_t paths[4096 + 2]{};
            DWORD type = 0, size = 4096 * sizeof(wchar_t);
            if (RegQueryValueExW(key, L"UserModeDriverName", nullptr, &type, reinterpret_cast<BYTE*>(paths), &size) == ERROR_SUCCESS &&
                (type == REG_MULTI_SZ || type == REG_SZ)) {
                const std::wstring path = paths;
                const auto end = path.find_last_of(L'\\');
                if (path.size() > 3 && path[1] == L':' && end != std::wstring::npos) out.push_back(path.substr(0, end));
            }
            RegCloseKey(key);
        }
        if (list != INVALID_HANDLE_VALUE) close(list);
    }
    FreeLibrary(setup);
    return out;
}
AdlResolve system_adl() {
    // The library that came with the driver in use. An older driver installed over a newer one leaves the newer library
    // in the Windows folder, where it lists the cards but refuses every request about them.
    static const HMODULE library = [] {
        auto folders = driver_folders();
        wchar_t path[MAX_PATH]{};
        const auto size = GetSystemDirectoryW(path, MAX_PATH);
        if (size && size < MAX_PATH) folders.push_back(path);
        for (const auto& folder : folders)
            if (const auto loaded = LoadLibraryExW((folder + (sizeof(void*) == 8 ? L"\\atiadlxx.dll" : L"\\atiadlxy.dll")).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH))
                return loaded;
        return HMODULE{};
    }();
    return [](const char* name) -> void* {
        if (!library || !*name) return reinterpret_cast<void*>(library);
        return reinterpret_cast<void*>(GetProcAddress(library, name));
    };
}

RadeonAdl::RadeonAdl(AdlResolve resolve) : api_(std::make_unique<Api>()), resolve_(std::move(resolve)) {}
RadeonAdl::~RadeonAdl() { disconnect(); }
void RadeonAdl::disconnect() {
    if (context_ && api_->destroy) api_->destroy(context_);
    context_ = nullptr;
}
bool RadeonAdl::present() { return resolve_ && resolve_("") != nullptr; }
bool RadeonAdl::connect(std::string& error) {
    if (context_) return true;
    if (!present()) { error = "AMD's driver library (ADL) is not installed"; return false; }
    if (!loaded_) {
        const auto find = [&](auto& target, const char* name) {
            target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(resolve_(name));
        };
        find(api_->create, "ADL2_Main_Control_Create"); find(api_->destroy, "ADL2_Main_Control_Destroy");
        find(api_->count, "ADL2_Adapter_NumberOfAdapters_Get"); find(api_->info, "ADL2_Adapter_AdapterInfo_Get");
        find(api_->active, "ADL2_Adapter_Active_Get"); find(api_->gcn, "ADL2_GcnAsicInfo_Get");
        find(api_->bios, "ADL2_Adapter_VideoBiosInfo_Get"); find(api_->versions, "ADL2_Graphics_VersionsX2_Get");
        find(api_->caps, "ADL2_Overdrive_Caps"); find(api_->init, "ADL2_Overdrive8_Init_SettingX2_Get");
        find(api_->current, "ADL2_Overdrive8_Current_SettingX2_Get"); find(api_->set, "ADL2_Overdrive8_Setting_Set");
        find(api_->pmlog, "ADL2_New_QueryPMLogData_Get"); find(api_->packet, "ADL2_Send");
        loaded_ = true;
    }
    if (!api_->create || !api_->destroy || !api_->count || !api_->info) { error = "AMD's driver library (ADL) has no adapter list"; return false; }
    const int code = api_->create(allocate, 1, &context_);
    if (code != adl_ok && code != adl_ok_warning) { context_ = nullptr; error = failure("AMD's driver library (ADL) did not start", code); return false; }
    return context_ != nullptr;
}

bool RadeonAdl::adapters(std::vector<RadeonAdapter>& out, std::string& error) {
    out.clear();
    for (int attempt = 0; attempt < attempts; ++attempt) {
        // A new context: it holds the cards that were there when it was made.
        disconnect();
        if (!connect(error)) { if (!present()) return false; continue; }
        int count = 0;
        int code = api_->count(context_, &count);
        if (code == adl_ok && count == 0) { error.clear(); return true; }
        if (code != adl_ok || count < 0 || count > 1024) { error = failure("AMD's adapter list could not be read", code); continue; }
        std::vector<AdapterInfo> rows(static_cast<size_t>(count));
        for (auto& row : rows) row.size = sizeof(row);
        code = api_->info(context_, rows.data(), static_cast<int>(rows.size() * sizeof(AdapterInfo)));
        if (code != adl_ok && code != adl_ok_warning) { error = failure("AMD's adapter list could not be read", code); continue; }
        std::vector<bool> is_active;
        for (const auto& row : rows) {
            // The number is 1002 or -1002, depending on the driver; the PnP name has the PCI vendor itself.
            const auto pnp = text(row.pnp);
            const bool amd = pnp.empty() ? std::abs(row.vendor) == 1002 || row.vendor == 0x1002 : pnp.find("VEN_1002") != std::string::npos;
            if (!row.present || !amd) continue;
            if (row.bus < 0 || row.bus > 255 || row.device < 0 || row.device > 31 || row.function < 0 || row.function > 7) continue;
            int active = 0;
            if (!api_->active || api_->active(context_, row.index, &active) != adl_ok) active = 0;
            RadeonAdapter card;
            card.index = row.index;
            card.bus = static_cast<uint32_t>(row.bus); card.device = static_cast<uint32_t>(row.device); card.function = static_cast<uint32_t>(row.function);
            const auto same = std::find_if(out.begin(), out.end(), [&](const auto& c) {
                return c.bus == card.bus && c.device == card.device && c.function == card.function; });
            if (same != out.end()) {
                const auto at = static_cast<size_t>(same - out.begin());
                if (active && !is_active[at]) { same->index = row.index; is_active[at] = true; }
                continue;
            }
            char slot[24]{};
            if (dc_format_slot(0, card.bus, card.device, card.function, slot, sizeof(slot), nullptr) != DC_OK) continue;
            card.slot = slot; card.name = text(row.name);
            card.uuid = card_identity(text(row.udid), pnp);
            card.instance = wide(pnp); card.pci_device = pci_device(pnp);
            out.push_back(std::move(card));
            is_active.push_back(active != 0);
        }
        for (auto& card : out) {
            GcnInfo gcn{};
            if (api_->gcn && api_->gcn(context_, card.index, &gcn) == adl_ok && gcn.family > 0) card.family = gcn.family;
        }
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
            return std::tie(a.bus, a.device, a.function) < std::tie(b.bus, b.device, b.function); });
        error.clear();
        return true;
    }
    return false;
}
std::string RadeonAdl::driver_version() {
    std::string error;
    VersionInfo info{};
    if (!connect(error) || !api_->versions) return {};
    const int code = api_->versions(context_, &info);
    if (code != adl_ok && code != adl_ok_warning) return {};
    const auto adrenalin = text(info.adrenalin), driver = text(info.driver);
    return adrenalin.empty() ? driver : adrenalin + (driver.empty() ? "" : " (" + driver + ")");
}
std::string RadeonAdl::bios_version(int adapter) {
    std::string error;
    BiosInfo info{};
    return connect(error) && api_->bios && api_->bios(context_, adapter, &info) == adl_ok ? text(info.version) : std::string();
}

int RadeonAdl::read_settings(int adapter, RadeonSettings& out, int& count) {
    out.clear();
    int capabilities = 0, rows = max_settings;
    InitSetting* list = nullptr;
    int code = api_->init(context_, adapter, &capabilities, &rows, &list);
    const std::unique_ptr<InitSetting, decltype(&std::free)> init(list, &std::free);
    if (code != adl_ok) return code;
    int values = max_settings;
    int* current_list = nullptr;
    code = api_->current(context_, adapter, &values, &current_list);
    const std::unique_ptr<int, decltype(&std::free)> current(current_list, &std::free);
    if (code != adl_ok) return code;
    // Both counts are the driver's own; the shorter list has every field that can be written.
    count = std::min(rows, values);
    if (!init || !current || count <= 0 || count > max_settings) return -1;
    for (int field = 0; field < count; ++field) {
        const auto& row = list[field];
        // feature: the capability bits that this field belongs to.
        if (!(row.feature & capabilities) || row.low >= row.high) continue;
        out[field] = {row.low, row.high, row.stock, current_list[field]};
    }
    return adl_ok;
}
bool RadeonAdl::settings(int adapter, RadeonSettings& out, bool& unsupported, std::string& error) {
    int count = 0;
    return settings(adapter, out, count, unsupported, error);
}
bool RadeonAdl::settings(int adapter, RadeonSettings& out, int& count, bool& unsupported, std::string& error) {
    unsupported = false;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (attempt) disconnect();
        if (!connect(error)) { if (!present()) return false; continue; }
        if (!api_->caps || !api_->init || !api_->current) { unsupported = true; error = "This driver has no Overdrive 8 interface"; return false; }
        int supported = 0, enabled = 0, version = 0;
        int code = api_->caps(context_, adapter, &supported, &enabled, &version);
        if (code == adl_ok && (!supported || version != 8)) {
            unsupported = true;
            error = supported ? "This card has Overdrive " + std::to_string(version) + ", not Overdrive 8" : "The driver offers no tuning for this card";
            return false;
        }
        if (code == adl_ok) code = read_settings(adapter, out, count);
        if (code == adl_ok) { error.clear(); return true; }
        error = failure("The settings of this card could not be read", code);
    }
    out.clear();
    return false;
}
bool RadeonAdl::sensors(int adapter, RadeonSensors& out, std::string& error) {
    out.clear();
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (attempt) disconnect();
        if (!connect(error)) { if (!present()) return false; continue; }
        if (!api_->pmlog) { error = "This driver has no PMLog readings"; return false; }
        const auto log = std::make_unique<PmLog>();
        log->size = sizeof(PmLog);
        const int code = api_->pmlog(context_, adapter, log.get());
        if (code == adl_ok) {
            for (int i = 0; i < sensor_count; ++i) if (log->sensors[i].supported) out[i] = log->sensors[i].value;
            error.clear();
            return true;
        }
        error = failure("The readings of this card could not be read", code);
        if (code == adl_not_supported) return false;
    }
    return false;
}

bool RadeonAdl::regulator_i2c_write(int adapter, uint8_t chip, const std::vector<uint8_t>& bytes, std::string& error) {
    constexpr size_t most = 24; // bytes in one request of the power controller
    if (bytes.empty() || bytes.size() > most) { error = "An I2C write has 1 to 24 bytes"; return false; }
    if (!connect(error)) return false;
    if (!api_->packet) { error = "This driver has no I2C request"; return false; }
    I2cRequest request{};
    request.size = sizeof(request); request.code = smu_i2c_code; request.body = sizeof(request) - 4 * static_cast<int>(sizeof(int));
    request.address = chip << 1; request.speed = 400; request.action = 1; request.count = static_cast<int>(bytes.size());
    std::copy(bytes.begin(), bytes.end(), request.data);
    I2cAnswer answer{};
    answer.size = sizeof(answer);
    DriverPacket packet{adapter, sizeof(request), &request, sizeof(answer), &answer, 0, 0};
    const int code = api_->packet(context_, &packet);
    if (code != adl_ok) { error = failure("AMD's driver refused the I2C request", code); return false; }
    if (answer.status) { error = "No voltage regulator answered"; return false; }
    return true;
}

RadeonWrite RadeonAdl::apply(int adapter, const std::vector<RadeonChange>& changes, RadeonSettings& after) {
    RadeonWrite result;
    after.clear();
    if (changes.empty()) { result.error = "There is nothing to change"; return result; }
    bool unsupported = false;
    int count = 0;
    RadeonSettings before;
    if (!settings(adapter, before, count, unsupported, result.error)) return result;
    if (!api_->set) { result.error = "This driver has no Overdrive 8 write"; return result; }
    after = before;
    RadeonSettings wanted = before;
    std::map<int, bool> resets; // by changed field
    for (const auto& change : changes) {
        const auto row = wanted.find(change.field);
        if (row == wanted.end()) { result.error = std::string(radeon_field_name(change.field)) + " is not available on this card"; return result; }
        const int value = change.value.value_or(row->second.stock);
        if (change.value && (value < row->second.low || value > row->second.high)) {
            result.error = std::string(radeon_field_name(change.field)) + ": " + std::to_string(value) + " is outside " +
                std::to_string(row->second.low) + " to " + std::to_string(row->second.high);
            return result;
        }
        row->second.current = value;
        resets[change.field] = !change.value;
    }
    const auto low = wanted.find(od8::core_min), high = wanted.find(od8::core_max);
    if (low != wanted.end() && high != wanted.end() && (resets.count(od8::core_min) || resets.count(od8::core_max)) &&
        low->second.current > high->second.current) {
        result.error = "The minimum core clock is above the maximum"; return result;
    }
    // The card takes its fan curve as a whole.
    const bool curve = std::any_of(resets.begin(), resets.end(), [](const auto& r) { return od8::is_fan_curve(r.first); });
    if (curve) {
        if (auto wrong = radeon_fan_curve_error(wanted); !wrong.empty()) { result.error = std::move(wrong); return result; }
        for (const auto& row : wanted) if (od8::is_fan_curve(row.first)) resets.emplace(row.first, false);
    }
    SetSettings request{};
    CurrentSettings answer{};
    request.count = answer.count = count;
    for (const auto& [field, row] : wanted) request.items[field].value = row.current;
    for (const auto& [field, reset] : resets) { request.items[field].requested = 1; request.items[field].reset = reset ? 1 : 0; }
    result.sent = true;
    const int code = api_->set(context_, adapter, &request, &answer);
    // The answer's own copy of the values is not used: a new read says what the card has.
    std::string read_error;
    RadeonSettings fresh;
    const bool read = settings(adapter, fresh, unsupported, read_error);
    if (read) after = fresh;
    if (code != adl_ok && code != adl_ok_warning) { result.error = failure("The driver refused the change", code); return result; }
    if (!read) { result.error = "The change was sent, but could not be read back: " + read_error; return result; }
    for (const auto& change : resets) {
        const auto found = fresh.find(change.first);
        const int asked = wanted[change.first].current;
        if (found != fresh.end() && found->second.current == asked) continue;
        if (!result.error.empty()) result.error += "; ";
        result.error += std::string(radeon_field_name(change.first)) + ": asked for " + std::to_string(asked) + ", the card has " +
            (found == fresh.end() ? std::string("no value") : std::to_string(found->second.current));
    }
    result.ok = result.error.empty();
    return result;
}

std::string radeon_fan_curve_error(const RadeonSettings& settings) {
    std::optional<int> last_temperature, last_speed;
    for (int point = 0; point < od8::fan_points; ++point) {
        const auto t = settings.find(od8::fan_curve + 2 * point), s = settings.find(od8::fan_curve + 2 * point + 1);
        if (t == settings.end() || s == settings.end()) return "This card does not offer a whole fan curve";
        const int temperature = t->second.current, speed = s->second.current;
        if (last_temperature && temperature <= *last_temperature) return "Each fan point needs a higher temperature than the one before it";
        if (last_speed && speed < *last_speed) return "A fan point cannot be slower than the one before it";
        last_temperature = temperature; last_speed = speed;
    }
    return {};
}
const char* radeon_field_name(int field) {
    switch (field) {
    case od8::core_max: return "Maximum core clock";
    case od8::core_min: return "Minimum core clock";
    case od8::memory_max: return "Maximum memory clock";
    case od8::power_percent: return "Power limit";
    case od8::memory_timing: return "Memory timing";
    case od8::zero_rpm: return "Zero RPM";
    case od8::zero_rpm_stop: return "Zero RPM stop temperature";
    case od8::core_voltage: return "Core voltage";
    case od8::tdc_percent: return "Current limit (TDC)";
    }
    return od8::is_fan_curve(field) ? "Fan curve" : "This setting";
}
}
