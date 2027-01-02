/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "inpout.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstring>
#include <utility>

namespace druta::ui {
namespace {
// The driver's own interface, as its DLL uses it: the view of a mapping starts at the asked address.
constexpr DWORD map_memory = 0x9C40201C, unmap_memory = 0x9C402020;
struct Mapping { uint64_t section, size, physical, view; };
static_assert(sizeof(Mapping) == 32);
constexpr wchar_t device_path[] = L"\\\\.\\inpoutx64";
// Names of Druta's own, so that a copy which another program installed stays as it is.
constexpr wchar_t service_name[] = L"DrutaInpOut", driver_file[] = L"\\drivers\\druta-inpoutx64.sys";

struct Service {
    SC_HANDLE value = nullptr;
    explicit Service(SC_HANDLE handle = nullptr) : value(handle) {}
    ~Service() { if (value) CloseServiceHandle(value); }
    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;
};
std::wstring driver_path() {
    wchar_t system[MAX_PATH]{};
    const auto size = GetSystemDirectoryW(system, MAX_PATH);
    return size && size < MAX_PATH ? std::wstring(system, size) + driver_file : std::wstring();
}
HANDLE open_device() {
    return CreateFileW(device_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}
// Only administrators can write to this folder, so nobody else can exchange the file before Windows loads it.
DWORD write_driver(const std::wstring& path) {
    const HRSRC found = FindResourceW(nullptr, L"INPOUT", RT_RCDATA);
    const HGLOBAL loaded = found ? LoadResource(nullptr, found) : nullptr;
    const void* data = loaded ? LockResource(loaded) : nullptr;
    const DWORD size = found ? SizeofResource(nullptr, found) : 0;
    if (!data || !size) return ERROR_RESOURCE_NAME_NOT_FOUND;
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD written = 0;
    const DWORD error = !WriteFile(file, data, size, &written, nullptr) ? GetLastError() : written != size ? ERROR_WRITE_FAULT : 0;
    CloseHandle(file);
    return error;
}
// A driver that Druta installed. One that a crash left behind is found again by its name.
bool installed_by_druta() {
    const Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    return manager.value && Service(OpenServiceW(manager.value, service_name, SERVICE_QUERY_STATUS)).value;
}
void remove_driver() {
    const Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!manager.value) return;
    {
        const Service service(OpenServiceW(manager.value, service_name, SERVICE_STOP | DELETE));
        if (!service.value) return;
        SERVICE_STATUS status{};
        ControlService(service.value, SERVICE_CONTROL_STOP, &status);
        DeleteService(service.value);
    }
    if (const auto path = driver_path(); !path.empty()) DeleteFileW(path.c_str());
}
DWORD install_driver() {
    const auto path = driver_path();
    if (path.empty()) return ERROR_PATH_NOT_FOUND;
    const Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE));
    if (!manager.value) return GetLastError();
    Service service(OpenServiceW(manager.value, service_name, SERVICE_START));
    if (!service.value && GetLastError() != ERROR_SERVICE_DOES_NOT_EXIST) return GetLastError();
    if (const DWORD error = write_driver(path)) return error;
    // On demand: Windows does not load it at its next start.
    if (!service.value) service.value = CreateServiceW(manager.value, service_name, L"Druta register access (InpOut)", SERVICE_START,
        SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, path.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
    if (!service.value) return GetLastError();
    return StartServiceW(service.value, 0, nullptr) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING ? 0 : GetLastError();
}

class InpOutPort final : public RegisterPort {
public:
    InpOutPort(HANDLE device, bool ours) : device_(device), ours_(ours) {}
    ~InpOutPort() override {
        unmap(page_); unmap(memory_page_);
        CloseHandle(device_);
        if (ours_) remove_driver();
    }
    bool map(const RegisterBlock& block, const RegisterBlock& memory) {
        memory_ = memory;
        first_ = smu_mailbox[0] & ~(page - 1);
        for (const uint32_t reg : smu_mailbox) if (reg < first_ || reg + 4 > first_ + page) return false;
        if (block.size < uint64_t{first_} + page) return false;
        return map(page_, block.base + first_);
    }
    bool read(uint32_t offset, uint32_t& value) override {
        if (!mailbox(offset)) return false;
        value = *at(offset); return true;
    }
    bool write(uint32_t offset, uint32_t value) override {
        if (!mailbox(offset)) return false;
        *at(offset) = value; return true;
    }
    bool read_memory(uint64_t offset, void* out, size_t size) override {
        const auto* from = memory(offset, size);
        if (!from) return false;
        for (size_t i = 0; i < size / 4; ++i) { const uint32_t value = from[i]; std::memcpy(static_cast<char*>(out) + 4 * i, &value, 4); }
        return true;
    }
    bool write_memory(uint64_t offset, const void* in, size_t size) override {
        auto* to = memory(offset, size);
        if (!to) return false;
        for (size_t i = 0; i < size / 4; ++i) { uint32_t value = 0; std::memcpy(&value, static_cast<const char*>(in) + 4 * i, 4); to[i] = value; }
        return true;
    }
private:
    static constexpr uint32_t page = 0x1000;
    HANDLE device_;
    bool ours_;
    uint32_t first_ = 0;
    Mapping page_{}, memory_page_{};
    RegisterBlock memory_{};
    uint64_t memory_first_ = 0;
    bool map(Mapping& target, uint64_t physical) {
        Mapping wanted{0, page, physical, 0};
        DWORD got = 0;
        if (!DeviceIoControl(device_, map_memory, &wanted, sizeof(wanted), &wanted, sizeof(wanted), &got, nullptr) || got != sizeof(wanted) || !wanted.view) return false;
        target = wanted;
        return true;
    }
    void unmap(Mapping& target) {
        DWORD got = 0;
        if (target.view) DeviceIoControl(device_, unmap_memory, &target, sizeof(target), nullptr, 0, &got, nullptr);
        target = {};
    }
    // Inside one page of the card's memory, or nothing.
    volatile uint32_t* memory(uint64_t offset, size_t size) {
        const uint64_t first = offset & ~uint64_t{page - 1};
        if (offset % 4 || size % 4 || !size || offset - first + size > page || first >= memory_.size || memory_.size - first < page) return nullptr;
        if (memory_page_.view && memory_first_ != first) unmap(memory_page_);
        if (!memory_page_.view && !map(memory_page_, memory_.base + first)) return nullptr;
        memory_first_ = first;
        return reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(memory_page_.view + (offset - first)));
    }
    // Only the three registers of the mailbox.
    bool mailbox(uint32_t offset) const {
        for (const uint32_t reg : smu_mailbox) if (offset == reg) return page_.view != 0;
        return false;
    }
    volatile uint32_t* at(uint32_t offset) const { return reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(page_.view + (offset - first_))); }
};
}
std::string inpout_start_error(uint32_t code) {
    switch (code) {
    case ERROR_ACCESS_DENIED: return "Direct access needs administrator rights. Restart Druta as administrator";
    case ERROR_DRIVER_BLOCKED: case ERROR_INVALID_IMAGE_HASH:
        return "Windows blocked the register driver. Turn off Memory integrity (Windows Security, Core isolation), restart the PC and try again";
    case ERROR_SERVICE_MARKED_FOR_DELETE: return "Windows is still removing the register driver. Close other Druta windows, or restart the PC";
    default: return "The register driver did not start (Windows error " + std::to_string(code) + ")";
    }
}
std::unique_ptr<RegisterPort> open_inpout(RegisterBlock block, RegisterBlock memory, std::string& error) {
    if constexpr (sizeof(void*) != 8) { error = "This needs the 64-bit Druta"; return {}; }
    HANDLE device = open_device();
    if (device == INVALID_HANDLE_VALUE) {
        const DWORD failed = install_driver();
        if (!failed) device = open_device();
        if (device == INVALID_HANDLE_VALUE) {
            error = inpout_start_error(failed ? failed : GetLastError());
            remove_driver();
            return {};
        }
    }
    auto port = std::make_unique<InpOutPort>(device, installed_by_druta());
    if (!port->map(block, memory)) { error = "The registers of this card could not be reached"; return {}; }
    return port;
}
}
