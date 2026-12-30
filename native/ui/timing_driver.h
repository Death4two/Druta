/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Access to the memory timing registers through nvtune's kernel driver
 * (nvtunedrv, Copyright (C) 2026 Sebastian Marrufo, GPL-3.0-or-later). The
 * driver takes a PCI address and register offsets, never a physical address,
 * and refuses everything outside its own list. */
#pragma once
#include "timing_registers.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>
namespace druta::ui {
struct TimingRead {
    bool ok = false;
    std::string error;
    TimingChip chip;
    // Register name and word for every register that answered.
    std::vector<std::pair<std::string, uint32_t>> words;
};
class TimingDevice {
public:
    virtual ~TimingDevice() = default;
    virtual TimingRead read() = 0;
    // One register of the layout, all memory partitions at once. sent tells
    // whether the request reached the driver, also when this returns false.
    virtual bool write(const std::string& reg, uint32_t value, std::string& error, bool& sent) = 0;
};
enum class TimingDriverStatus { unknown, stopped, denied, incompatible, ready };
struct TimingDriverInfo {
    TimingDriverStatus status = TimingDriverStatus::unknown;
    std::string message;
};
// One request to an open driver; returns a Windows error code, 0 on success.
using TimingDriverControl = std::function<uint32_t(uint32_t code, const void* in, uint32_t in_size, void* out, uint32_t out_size)>;
// Opens the driver for one operation. Empty when it cannot be opened, with the
// Windows error in the argument.
using TimingDriverOpen = std::function<TimingDriverControl(uint32_t& error)>;
TimingDriverOpen system_timing_driver();
struct TimingTarget { uint32_t bus = 0, device = 0, function = 0; uint32_t pci_device_id = 0; }; // id 0: unknown
bool timing_target(const std::string& slot, uint32_t pci_device_id, TimingTarget& out);
std::unique_ptr<TimingDevice> make_timing_device(TimingTarget target, TimingDriverOpen open);
TimingDriverInfo timing_driver_info(const TimingDriverOpen& open);
// Installs the given nvtunedrv.sys when the service does not exist yet, and
// starts it. An empty path starts an installed service, or the file beside the
// application. Only ever called for an explicit click.
struct TimingDriverStart { bool ok = false; std::string message; };
TimingDriverStart start_timing_driver(const std::wstring& file);
std::string timing_driver_start_error(uint32_t error);
// The words a card had when Druta first saw it at P0. Kept by Windows until the
// PC restarts, so another start of Druta does not take changed timings for stock.
struct TimingStock {
    std::string codename;
    std::vector<std::pair<std::string, uint32_t>> words;
    bool operator==(const TimingStock& other) const { return codename == other.codename && words == other.words; }
};
std::string timing_stock_text(const TimingStock& stock);
bool parse_timing_stock(const std::string& text, TimingStock& out);
struct TimingStockStore {
    std::function<bool(TimingStock&)> load;
    std::function<void(const TimingStock&)> save;
};
TimingStockStore system_timing_stock(const std::string& card);
}
