/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "timing_driver.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <algorithm>
#include <cstdio>
#include <regex>
#include <sstream>
namespace druta::ui {
namespace {
constexpr wchar_t service_name[] = L"nvtunedrv";
constexpr wchar_t device_path[] = L"\\\\.\\nvtunedrv";
constexpr uint32_t abi_version = 1;
constexpr uint32_t request(uint32_t function, uint32_t access) {
    return CTL_CODE(FILE_DEVICE_UNKNOWN, function, METHOD_BUFFERED, access);
}
constexpr uint32_t get_version = request(0x800, FILE_READ_ACCESS), map_bar0 = request(0x801, FILE_READ_ACCESS),
    read32 = request(0x803, FILE_READ_ACCESS), write32 = request(0x804, FILE_WRITE_ACCESS);
#pragma pack(push, 4)
struct Version { uint32_t abi, driver, max_devices, reserved; };
struct MapIn { uint32_t bus, device, function, length_hint; };
struct MapOut { uint32_t handle, length; uint64_t physical; uint32_t vendor, device, subsystem_vendor, subsystem, class_code, revision; };
struct ReadIn { uint32_t handle, offset; };
struct ReadOut { uint32_t value, reserved; };
struct WriteIn { uint32_t handle, offset, value, reserved; };
#pragma pack(pop)
static_assert(sizeof(MapOut) == 40);

std::string system_text(uint32_t error) {
    wchar_t text[256]{};
    auto size = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, text, static_cast<DWORD>(std::size(text)), nullptr);
    while (size && (text[size - 1] == L'\n' || text[size - 1] == L'\r' || text[size - 1] == L' ')) --size;
    // The window and the logs take UTF-8; Windows may answer in any language.
    char shown[256 * 3];
    const int bytes = size ? WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(size), shown, static_cast<int>(sizeof(shown)), nullptr, nullptr) : 0;
    return "Windows error " + std::to_string(error) + (bytes > 0 ? ": " + std::string(shown, static_cast<size_t>(bytes)) : std::string());
}
TimingDriverInfo open_error(uint32_t error) {
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
        return {TimingDriverStatus::stopped, "The timing driver (nvtunedrv) is not running"};
    if (error == ERROR_ACCESS_DENIED)
        return {TimingDriverStatus::denied, "The timing driver needs administrator rights. Restart Druta as administrator"};
    return {TimingDriverStatus::stopped, "The timing driver could not be opened: " + system_text(error)};
}
// A register that is absent, gated or refused reads as one of these.
bool answered(uint32_t word) { return word != 0xFFFFFFFFu && (word & 0xFFF00000u) != 0xBAD00000u; }

class DriverDevice final : public TimingDevice {
public:
    DriverDevice(TimingTarget target, TimingDriverOpen open) : target_(target), open_(std::move(open)) {}
    TimingRead read() override {
        TimingRead out;
        Link link;
        if (!connect(link, out.error)) return out;
        out.chip = link.chip;
        const auto& layout = timing_layout(link.chip.layout);
        if (layout.kind == TimingLayoutKind::none) { out.error = "No timing register layout is known for this chip"; return out; }
        uint32_t last = 0;
        for (const auto& reg : layout.registers) {
            uint32_t word = 0;
            const auto error = get(link, layout.base + reg.offset, word);
            if (error) last = error;
            else if (answered(word)) out.words.emplace_back(reg.name, word);
        }
        if (out.words.empty())
            out.error = last == ERROR_ACCESS_DENIED ? "This timing driver does not offer the timing registers of this card generation"
                : last ? "The timing registers could not be read: " + system_text(last) : "The timing registers did not answer";
        else if (std::all_of(out.words.begin(), out.words.end(), [](const auto& w) { return w.second == 0; }))
            out.error = "The timing registers read as zero; the memory controller may be asleep";
        out.ok = out.error.empty();
        return out;
    }
    bool write(const std::string& reg, uint32_t value, std::string& error, bool& sent) override {
        sent = false;
        Link link;
        if (!connect(link, error)) return false;
        const auto& layout = timing_layout(link.chip.layout);
        const auto found = std::find_if(layout.registers.begin(), layout.registers.end(), [&](const auto& r) { return reg == r.name; });
        if (!link.chip.writable || found == layout.registers.end()) { error = "This register takes no timing writes"; return false; }
        const WriteIn in{link.handle, layout.base + found->offset, value, 0};
        sent = true;
        const auto status = link.control(write32, &in, sizeof(in), nullptr, 0);
        if (status == ERROR_ACCESS_DENIED) { sent = false; error = "The timing driver refused this register"; }
        else if (status) error = system_text(status);
        return status == 0;
    }
private:
    struct Link { TimingDriverControl control; uint32_t handle = 0; TimingChip chip; };
    TimingTarget target_;
    TimingDriverOpen open_;
    static uint32_t get(const Link& link, uint32_t offset, uint32_t& value) {
        const ReadIn in{link.handle, offset};
        ReadOut out{};
        const auto error = link.control(read32, &in, sizeof(in), &out, sizeof(out));
        value = out.value;
        return error;
    }
    // Opened anew for each operation, so the driver can be stopped or replaced
    // at any time. The mapping belongs to the driver and is shared with other
    // programs: it is looked up again here and never released.
    bool connect(Link& link, std::string& error) {
        uint32_t status = 0;
        link.control = open_ ? open_(status) : TimingDriverControl{};
        if (!link.control) { error = open_error(status).message; return false; }
        Version version{};
        if ((status = link.control(get_version, nullptr, 0, &version, sizeof(version))) != 0 || version.abi != abi_version) {
            error = status ? "The timing driver did not answer: " + system_text(status) : "This version of the timing driver is not compatible";
            return false;
        }
        const MapIn in{target_.bus, target_.device, target_.function, 0};
        MapOut out{};
        if ((status = link.control(map_bar0, &in, sizeof(in), &out, sizeof(out))) != 0) {
            error = "The timing driver could not reach this card: " + system_text(status);
            return false;
        }
        if (out.vendor != 0x10DE || (target_.pci_device_id && out.device != target_.pci_device_id)) {
            error = "The timing driver answered for a different card";
            return false;
        }
        link.handle = out.handle;
        uint32_t boot0 = 0;
        if ((status = get(link, 0, boot0)) != 0 || !answered(boot0) || !boot0) {
            error = status ? "The chip could not be identified: " + system_text(status) : "The chip could not be identified";
            return false;
        }
        link.chip = timing_chip(boot0);
        return true;
    }
};

struct ServiceHandle {
    SC_HANDLE value = nullptr;
    ServiceHandle(SC_HANDLE handle) : value(handle) {}
    ~ServiceHandle() { if (value) CloseServiceHandle(value); }
    ServiceHandle(const ServiceHandle&) = delete;
    ServiceHandle& operator=(const ServiceHandle&) = delete;
    explicit operator bool() const { return value != nullptr; }
};
std::wstring bundled_driver() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    path = path.substr(0, slash + 1) + L"nvtunedrv.sys";
    return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES ? std::wstring() : path;
}
}

TimingDriverOpen system_timing_driver() {
    return [](uint32_t& error) -> TimingDriverControl {
        error = 0;
        const HANDLE raw = CreateFileW(device_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (raw == INVALID_HANDLE_VALUE) { error = GetLastError(); return {}; }
        const std::shared_ptr<void> handle(raw, [](HANDLE h) { CloseHandle(h); });
        return [handle](uint32_t code, const void* in, uint32_t in_size, void* out, uint32_t out_size) -> uint32_t {
            DWORD got = 0;
            if (!DeviceIoControl(handle.get(), code, const_cast<void*>(in), in_size, out, out_size, &got, nullptr)) return GetLastError();
            return got == out_size ? 0u : static_cast<uint32_t>(ERROR_INVALID_DATA);
        };
    };
}
bool timing_target(const std::string& slot, uint32_t pci_device_id, TimingTarget& out) {
    static const std::regex form("^([0-9A-Fa-f]{4}|[0-9A-Fa-f]{8}):([0-9A-Fa-f]{2}):([0-9A-Fa-f]{2})\\.([0-7])$");
    std::smatch m;
    // The driver looks a card up by bus number alone, which is only unique in the first PCI segment.
    if (!std::regex_match(slot, m, form) || std::stoul(m[1], nullptr, 16) != 0) return false;
    out = {static_cast<uint32_t>(std::stoul(m[2], nullptr, 16)), static_cast<uint32_t>(std::stoul(m[3], nullptr, 16)),
        static_cast<uint32_t>(std::stoul(m[4], nullptr, 16)), pci_device_id};
    return true;
}
std::unique_ptr<TimingDevice> make_timing_device(TimingTarget target, TimingDriverOpen open) {
    return std::make_unique<DriverDevice>(target, std::move(open));
}
TimingDriverInfo timing_driver_info(const TimingDriverOpen& open) {
    uint32_t error = 0;
    const auto control = open ? open(error) : TimingDriverControl{};
    if (!control) return open_error(error);
    Version version{};
    if ((error = control(get_version, nullptr, 0, &version, sizeof(version))) != 0)
        return {TimingDriverStatus::incompatible, "The timing driver did not answer: " + system_text(error)};
    if (version.abi != abi_version) return {TimingDriverStatus::incompatible, "This version of the timing driver is not compatible"};
    return {TimingDriverStatus::ready, {}};
}
std::string timing_driver_start_error(uint32_t error) {
    switch (error) {
    case ERROR_INVALID_IMAGE_HASH:
        return "Windows refused the driver's signature. Turn on test signing, restart the PC and try again. "
            "Windows 7 also needs update KB4474419 to read this kind of signature.";
    case ERROR_DRIVER_BLOCKED:
        return "Windows blocked the driver. Turn off Memory integrity (Windows Security, Core isolation), restart the PC and try again.";
    case ERROR_ACCESS_DENIED:
        return "Starting the timing driver needs administrator rights. Restart Druta as administrator.";
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND:
        return "The driver file is missing. Choose nvtunedrv.sys.";
    case ERROR_SERVICE_DISABLED:
        return "The nvtunedrv service is disabled in Windows.";
    case ERROR_SERVICE_MARKED_FOR_DELETE:
        return "Windows is still removing an older nvtunedrv service. Restart the PC and try again.";
    default:
        return "The timing driver did not start: " + system_text(error);
    }
}
std::string timing_stock_text(const TimingStock& stock) {
    std::string out = stock.codename;
    for (const auto& [name, word] : stock.words) {
        char text[24]{};
        std::snprintf(text, sizeof(text), "=%08X", word);
        out += ";" + name + text;
    }
    return out;
}
bool parse_timing_stock(const std::string& text, TimingStock& out) {
    static const std::regex entry("([A-Z0-9_]{1,32})=([0-9A-F]{8})");
    TimingStock read;
    std::stringstream parts(text);
    std::string part;
    if (!std::getline(parts, read.codename, ';') || read.codename.empty()) return false;
    while (std::getline(parts, part, ';')) {
        std::smatch match;
        if (!std::regex_match(part, match, entry)) return false;
        read.words.emplace_back(match[1], static_cast<uint32_t>(std::stoul(match[2], nullptr, 16)));
    }
    if (read.words.empty()) return false;
    out = std::move(read);
    return true;
}
TimingStockStore system_timing_stock(const std::string& card) {
    // A volatile key: Windows drops it with the session, never writing it to disk.
    static constexpr char key[] = "Software\\DrutaTimingStock";
    TimingStockStore store;
    store.load = [card](TimingStock& out) {
        char text[4097]{};
        DWORD size = sizeof(text) - 1;
        return RegGetValueA(HKEY_CURRENT_USER, key, card.c_str(), RRF_RT_REG_SZ, nullptr, text, &size) == ERROR_SUCCESS && parse_timing_stock(text, out);
    };
    store.save = [card](const TimingStock& stock) {
        HKEY handle = nullptr;
        if (RegCreateKeyExA(HKEY_CURRENT_USER, key, 0, nullptr, REG_OPTION_VOLATILE, KEY_SET_VALUE, nullptr, &handle, nullptr) != ERROR_SUCCESS) return;
        const auto text = timing_stock_text(stock);
        RegSetValueExA(handle, card.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(text.c_str()), static_cast<DWORD>(text.size() + 1));
        RegCloseKey(handle);
    };
    return store;
}
TimingDriverStart start_timing_driver(const std::wstring& file) {
    const auto failed = [](uint32_t error) { return TimingDriverStart{false, timing_driver_start_error(error)}; };
    const auto open = system_timing_driver();
    const auto ready = [&] { return timing_driver_info(open).status == TimingDriverStatus::ready; };
    if (ready()) return {true, "The timing driver is running."};
    const ServiceHandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE));
    if (!manager) return failed(GetLastError());
    const DWORD access = SERVICE_START | SERVICE_QUERY_STATUS | SERVICE_CHANGE_CONFIG;
    ServiceHandle service(OpenServiceW(manager.value, service_name, access));
    if (!service && GetLastError() != ERROR_SERVICE_DOES_NOT_EXIST) return failed(GetLastError());
    const auto source = file.empty() ? bundled_driver() : file;
    // An installed service is started as it is; its file changes only when the user picked another one.
    if (!service || !file.empty()) {
        if (source.empty()) return failed(ERROR_FILE_NOT_FOUND);
        // Windows loads drivers only from a local disk, and only administrators may change this folder.
        wchar_t system[MAX_PATH]{};
        const auto size = GetSystemDirectoryW(system, MAX_PATH);
        if (!size || size >= MAX_PATH) return failed(ERROR_PATH_NOT_FOUND);
        const auto target = std::wstring(system) + L"\\drivers\\nvtunedrv.sys";
        if (_wcsicmp(source.c_str(), target.c_str()) != 0 && !CopyFileW(source.c_str(), target.c_str(), FALSE)) return failed(GetLastError());
        if (service) {
            if (!ChangeServiceConfigW(service.value, SERVICE_NO_CHANGE, SERVICE_DEMAND_START, SERVICE_NO_CHANGE, target.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr, nullptr))
                return failed(GetLastError());
        } else {
            service.value = CreateServiceW(manager.value, service_name, service_name, access, SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START,
                SERVICE_ERROR_NORMAL, target.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
            if (!service) return failed(GetLastError());
        }
    }
    if (!StartServiceW(service.value, 0, nullptr)) {
        const auto error = GetLastError();
        if (error != ERROR_SERVICE_ALREADY_RUNNING) return failed(error);
    }
    const auto info = timing_driver_info(open);
    return {info.status == TimingDriverStatus::ready, info.status == TimingDriverStatus::ready ? "The timing driver is running." : info.message + "."};
}
}
