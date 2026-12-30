// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
// PCI/BIT parsing follows Druta's vbios_fields.py (ROM layout research adapted
// there from Vix Editor, Copyright (C) 2026 panchovix, GPL-3.0-or-later).
#include "pascal_clock_table.h"
#include "vbios_voltage_graph.h"
#include <drutacore/drutacore.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <tuple>

namespace druta::ui {
namespace {
using Bytes = std::vector<uint8_t>;
constexpr unsigned frequency_mask = 0x3fff;
constexpr int minimum_ratio = 1;
constexpr int maximum_ratio = 200;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Span {
    size_t at, size;
    size_t end() const { return at + size; }
    bool contains(Span other) const { return at <= other.at && other.end() <= end(); }
    bool overlaps(Span other) const { return at < other.end() && other.at < end(); }
};

unsigned le16(const Bytes& b, size_t at) {
    return b[at] | (unsigned(b[at + 1]) << 8);
}
uint32_t le32(const Bytes& b, size_t at) {
    return le16(b, at) | (uint32_t(le16(b, at + 2)) << 16);
}
struct Image { Span extent; int vendor, device, type; bool npds; };
struct Token { unsigned version; Span payload; };

class Directory {
public:
    explicit Directory(const Bytes& b) : bytes(b) {
        require(b.size() >= 26 && b.size() <= vbios_voltage_max_image_bytes, "Invalid VBIOS capture size");
        find_images();
        find_bit();
    }
    const Bytes& bytes;
    Image legacy{};
    std::optional<Image> efi;
    std::map<unsigned, Token> tokens;

    std::optional<size_t> pointer(unsigned tag, unsigned offset, bool allow_version_one = false) const {
        const auto it = tokens.find(tag);
        if (it == tokens.end() || (it->second.version != 2 && !(allow_version_one && it->second.version == 1)) ||
            offset + 4 > it->second.payload.size) return {};
        uint64_t ptr = le32(bytes, it->second.payload.at + offset);
        if (!ptr) return {};
        if (efi && ptr >= legacy.extent.end()) ptr += efi->extent.size;
        require(ptr < bytes.size(), "BIT table pointer exceeds the captured image");
        return static_cast<size_t>(ptr);
    }
    void own(Span table, bool legacy_only = false) const {
        require(table.at <= bytes.size() && table.size <= bytes.size() - table.at,
                "Clock table exceeds the captured image");
        const bool owned = std::any_of(images.begin(), images.end(), [&](const Image& image) {
            return image.vendor == 0x10de && image.extent.end() <= bytes.size()
                && (image.extent.at == 0 || (!legacy_only && image.npds && image.type == 0xe0))
                && image.extent.contains(table);
        });
        require(owned, "Clock table has no understood complete PCI/NPDS owner");
        for (const Span protected_span : metadata)
            require(!table.overlaps(protected_span), "Clock table overlaps the image or BIT directory");
    }
private:
    std::vector<Image> images;
    std::vector<Span> metadata;

    bool magic(size_t at, const char* value, size_t n) const {
        return at <= bytes.size() && n <= bytes.size() - at && !std::memcmp(bytes.data() + at, value, n);
    }
    void find_images() {
        unsigned legacy_count = 0;
        for (size_t start = 0; start + 26 <= bytes.size(); start += 512) {
            const bool npds = magic(start, "VN", 2);
            if (!npds && !magic(start, "\x55\xaa", 2)) continue;
            const size_t header = start + le16(bytes, start + 24);
            if (!magic(header, npds ? "NPDS" : "PCIR", 4)) continue;
            require(header >= start + 26 && header + 24 <= bytes.size(), "Invalid PCI/NPDS header");
            const size_t size = le16(bytes, header + 16) * 512u;
            const size_t hs = le16(bytes, header + 10);
            require(hs >= 24 && header + hs <= start + size && header + hs <= bytes.size(),
                    "Invalid PCI/NPDS image size");
            require(images.empty() || images.back().extent.end() <= start, "Overlapping PCI/NPDS images");
            Image image{{start, size}, int(le16(bytes, header + 4)), int(le16(bytes, header + 6)),
                        bytes[header + 20], npds};
            images.push_back(image);
            metadata.push_back({start, 26});
            metadata.push_back({header, hs});
            if (image.vendor == 0x10de && image.type == 0 && !npds) {
                ++legacy_count;
                legacy = image;
            }
        }
        require(legacy_count == 1 && legacy.extent.at == 0 && legacy.extent.end() <= bytes.size(),
                "Expected one complete NVIDIA legacy image starting at zero");
        for (const Image& img : images) {
            if (img.extent.at == legacy.extent.end() && img.type == 3) {
                require(img.extent.end() <= bytes.size()
                    && ((img.vendor == 0 && img.device == 0) ||
                        (img.vendor == legacy.vendor && (!img.device || img.device == legacy.device))),
                    "Truncated or inconsistent EFI image");
                efi = img;
            }
            if (efi && img.extent.at == efi->extent.end() && img.type == 0xe0)
                require(img.npds, "Object-archive VBIOS does not use the Pascal table layout");
        }
    }
    void find_bit() {
        unsigned found = 0;
        for (size_t at = 0; at + 6 <= legacy.extent.end(); ++at) {
            if (!magic(at, "\xff\xb8" "BIT\0", 6)) continue;
            require(++found == 1 && at + 12 <= legacy.extent.end(), "Ambiguous or incomplete BIT directory");
            const unsigned hs = bytes[at + 8], stride = bytes[at + 9], count = bytes[at + 10];
            const size_t size = hs + stride * count;
            require(hs >= 12 && stride >= 6 && count && at + size <= legacy.extent.end(), "Invalid BIT directory dimensions");
            unsigned sum = 0;
            for (size_t p = at; p < at + hs; ++p) sum += bytes[p];
            require(!(sum & 255), "BIT header checksum mismatch");
            metadata.push_back({at, size});
            for (unsigned i = 0; i < count; ++i) {
                const size_t row = at + hs + stride * i;
                const Span payload{le16(bytes, row + 4), le16(bytes, row + 2)};
                require(payload.end() <= legacy.extent.end() &&
                        tokens.emplace(bytes[row], Token{bytes[row + 1], payload}).second,
                        "Duplicate or out-of-bounds BIT token");
                if (payload.size) metadata.push_back(payload);
            }
        }
        require(found == 1, "No BIT directory in the legacy image");
    }
};

// mask: the bits of a 32-bit word that hold the value, or 0 for the layouts of the clock tables.
// unit: what one count in those bits is worth.
struct LocatedField { PascalClockField field; size_t offset; uint32_t mask = 0; int unit = 1; };
struct Decoded { PascalClockTable table; std::vector<LocatedField> located; };

// GP10x BIOS clock-domain HAL 2 maps indices 0, 1, 3 to GPC2, XBAR2, SYS2.
// The C v0x10 entry gives the master index and program range; a domain name
// alone does not identify the writable ratio byte.
// cap_at: the dependent program's own maximum, which holds in every state.
struct Binding { PascalClockDomain domain; unsigned index, program_cap; std::optional<size_t> ratio; size_t cap_at = 0; };
struct Programs {
    const Bytes& b;
    Span domains, programs;
    unsigned count, stride, base, slots;
    size_t row(unsigned i) const { return domains.at + 7 + 9 * i; }
    size_t program(unsigned i) const { return programs.at + 8 + stride * i; }
    std::optional<unsigned> owned_program(unsigned i, unsigned role, unsigned kind) const {
        const size_t at = row(i);
        const unsigned idx = b[at + 1];
        if ((b[at] & 31u) != role || idx != b[at + 2] || idx >= count || (b[program(idx)] & 0x7fu) != kind)
            return {};
        for (unsigned other = 0; other < 9; ++other) {
            if (other == i) continue;
            const size_t p = row(other);
            if (b[p + 1] <= idx && idx <= b[p + 2]) return {};
        }
        return idx;
    }
    std::vector<Binding> bindings() const {
        const auto master = owned_program(0, 1, 0x20);
        if (!master) return {};
        const size_t at = program(*master);
        std::vector<Binding> out{{PascalClockDomain::gpc, 0, le16(b, at + 1), {}}};
        for (unsigned i : {1u, 3u}) {
            const auto dependent = owned_program(i, 2, 0x22);
            if (!dependent || *dependent == *master || (b[row(i) + 3] & 15) != 0) continue;
            unsigned matches = 0;
            size_t ratio = 0;
            for (unsigned j = 0; j < slots; ++j) {
                const size_t slot = at + base + 3 * j;
                if (b[slot] == i) { ++matches; ratio = slot + 1; }
            }
            const auto domain = i == 1 ? PascalClockDomain::xbar : PascalClockDomain::sys;
            if (matches == 1 && b[ratio] >= minimum_ratio && b[ratio] <= maximum_ratio)
                out.push_back({domain, i, le16(b, program(*dependent) + 1), ratio, program(*dependent) + 1});
        }
        return out;
    }
};

Programs read_programs(const Directory& dir) {
    const Bytes& b = dir.bytes;
    const auto c = dir.pointer('C', 8), p = dir.pointer('C', 12);
    require(c && p, "No Pascal clock domain or clock program table");
    const Span domains{*c, 7 + 9 * 9};
    dir.own(domains, true);
    require(b[*c] == 0x10 && b[*c + 1] == 7 && b[*c + 2] == 9 && b[*c + 3] == 9 && b[*c + 4] == 2,
            "Unrecognized Pascal clock-domain table or HAL");
    dir.own({*p, 8}, true);
    // The first part of a row has 5 or 13 bytes: the GTX 1080 BIOS leaves out eight that are zero elsewhere.
    const unsigned base = b[*p + 2], count = b[*p + 3], slots = b[*p + 5], vf_count = b[*p + 7];
    require(b[*p] == 0x10 && b[*p + 1] == 8 && (base == 5 || base == 13) &&
            b[*p + 4] == 3 && b[*p + 6] == 2 && count && slots && vf_count,
            "Unrecognized Pascal clock program layout");
    const unsigned stride = base + slots * 3 + vf_count * 2;
    const Span programs{*p, 8 + stride * count};
    dir.own(programs, true);
    require(!domains.overlaps(programs), "Clock domain and program tables overlap");
    return {b, domains, programs, count, stride, base, slots};
}

void add_states(Decoded& out, const Directory& dir, const Programs& tables,
                const std::vector<Binding>& bindings, const PascalClockTable* original) {
    const auto perf = dir.pointer('P', 0);
    if (!perf) return;
    const Bytes& b = dir.bytes;
    const Span header{*perf, 10};
    require(!header.overlaps(tables.domains) && !header.overlaps(tables.programs), "Performance and clock tables overlap");
    dir.own(header);
    if (b[*perf] != 0x50 || b[*perf + 1] != 10 || b[*perf + 2] != 3 || b[*perf + 4] != 6 || b[*perf + 5] != 9)
        return;
    const unsigned count = b[*perf + 3], stride = 3 + 9 * 6;
    const Span extent{*perf, 10 + count * stride};
    dir.own(extent);
    require(!extent.overlaps(tables.domains) && !extent.overlaps(tables.programs), "Performance and clock tables overlap");
    std::set<int> states;
    for (unsigned i = 0; i < count; ++i) {
        const size_t at = header.end() + i * stride;
        const unsigned level = b[at];
        if (level == 0xff) continue;
        require(level <= 15 && states.insert(15 - int(level)).second, "Unexpected or duplicate performance level");
        for (const auto& bind : bindings) {
            const size_t tuple = at + 3 + bind.index * 6;
            const unsigned nominal = le16(b, tuple) & frequency_mask;
            const uint32_t packed = le32(b, tuple + 2);
            const unsigned floor = packed & frequency_mask, maximum = (packed >> 14) & frequency_mask;
            if (!floor || floor > nominal || nominal > maximum || !bind.program_cap) continue;
            // An unowned image must retain the original firmware tuple qualification.
            // Only a verified receipt can establish that a higher value is ours.
            if (!original && maximum > bind.program_cap) continue;
            int upper = int(std::min(frequency_mask, bind.program_cap * 2u));
            if (original) {
                const auto prior = std::find_if(original->fields.begin(), original->fields.end(), [&](const auto& old) {
                    return old.domain == bind.domain && old.pstate == 15 - int(level);
                });
                // Do not promote a tuple that was unqualified in the original
                // image, or hide the independently qualified sibling fields.
                if (prior == original->fields.end()) continue;
                upper = prior->maximum;
            }
            // Never expand the authorized range from an observed value. A
            // value outside it remains readable but cannot authorize an edit.
            out.located.push_back({{bind.domain, 15 - int(level), int(maximum), int(nominal),
                                    upper}, tuple + 2});
        }
    }
}

// The maximum of the XBAR and SYS programs. Only raising it is offered: the state maxima already lower a clock.
void add_program_maxima(Decoded& out, const std::vector<Binding>& bindings, const PascalClockTable* original) {
    for (const auto& bind : bindings) {
        const int cap = int(bind.program_cap);
        if (!bind.cap_at || !cap || cap > int(frequency_mask)) continue;
        PascalClockField field{bind.domain, -1, cap, cap, std::min(int(frequency_mask), cap * 2), PascalClockKind::maximum};
        if (original) {
            const auto prior = std::find_if(original->fields.begin(), original->fields.end(), [&](const auto& old) {
                return same_pascal_clock(old, field);
            });
            if (prior == original->fields.end()) continue;
            field.minimum = prior->minimum;
            field.maximum = prior->maximum;
        }
        out.located.push_back({field, bind.cap_at, frequency_mask});
    }
}

void add_table(const Directory& dir, std::vector<Span>& tables, Span table) {
    dir.own(table, true);
    require(std::none_of(tables.begin(), tables.end(), [&](Span other) { return table.overlaps(other); }),
            "Two BIOS tables overlap");
    tables.push_back(table);
}

// The BIOS clock index shared by the Kepler and Maxwell performance and boost tables.
constexpr std::array<PascalClockDomain, 9> legacy_clocks{
    PascalClockDomain::gpc, PascalClockDomain::xbar, PascalClockDomain::l2, PascalClockDomain::memory,
    PascalClockDomain::sys, PascalClockDomain::hub, PascalClockDomain::video, PascalClockDomain::pwr,
    PascalClockDomain::display};

// The columns of a version 0x40 performance table. Byte 7 of its header names one of four lists, and the
// word after it has a bit for each column in use: nvlddmkm.sys 342.01, table at 0x76FC70, read at 0x43EED4.
using ClockColumns = std::vector<std::optional<PascalClockDomain>>;
constexpr unsigned kepler_columns = 3;
ClockColumns clock_columns(unsigned list) {
    using D = PascalClockDomain;
    switch (list) {
        // The last three are the core and shader clocks a second time, for the way between two states.
        case 0: return {D::core, D::shader, D::memory, D::video, D::display, D::host, {}, {}, {}};
        case 1: return {D::sys, D::hub, D::leg, D::gpc, D::l2, D::memory, D::video, D::display, D::host, {}, D::pwr, D::xbar};
        case 2: return {D::core, D::shader, D::gpu_cache, D::video, D::display, D::host, {}};
        case kepler_columns: return {legacy_clocks.begin(), legacy_clocks.end()};
        default: return {};
    }
}

// Boost limits, and the share of the graphics clock that XBAR, L2 and SYS run at while boosting.
// Entry: clock index in bits 0-4 (16 disables it), state in bits 5-9 (16 means every state), minimum,
// maximum. Each dependent clock follows as index, percent, minimum, maximum.
std::vector<LocatedField> legacy_boost(const Directory& dir, std::vector<Span>& tables, const std::set<int>& states) {
    std::vector<LocatedField> out;
    const auto pointer = dir.pointer('P', 0x30, true);
    if (!pointer) return out;
    const auto& b = dir.bytes;
    const size_t at = *pointer;
    dir.own({at, 6}, true);
    const unsigned header = b[at + 1], entry = b[at + 2], sub = b[at + 3], subs = b[at + 4], count = b[at + 5];
    require(b[at] == 0x11 && header >= 6 && entry >= 6 && (!subs || sub >= 6) && count <= 32 && subs <= 32,
            "Unrecognized boost table layout");
    const unsigned stride = entry + sub * subs;
    add_table(dir, tables, {at, header + count * stride});
    const auto add = [&](unsigned clock, int pstate, PascalClockKind kind, int value, size_t offset) {
        LocatedField located{{legacy_clocks[clock], pstate, value, value, value, kind}, offset};
        require(std::none_of(out.begin(), out.end(), [&](const auto& old) {
            return same_pascal_clock(old.field, located.field);
        }), "Duplicate boost table entry");
        out.push_back(located);
    };
    const auto limits = [&](unsigned clock, int pstate, size_t offset) {
        const unsigned low = le16(b, offset), high = le16(b, offset + 2);
        if (!high || low > high || high > frequency_mask) return;
        add(clock, pstate, PascalClockKind::minimum, int(low), offset);
        add(clock, pstate, PascalClockKind::maximum, int(high), offset + 2);
    };
    for (unsigned i = 0; i < count; ++i) {
        const size_t start = at + header + i * stride;
        const unsigned word = le16(b, start), clock = word & 31, level = (word >> 5) & 31;
        if (clock >= legacy_clocks.size() || level > 16) continue;
        const int pstate = level == 16 ? -1 : 15 - int(level);
        if (pstate >= 0 && !states.count(pstate)) continue;
        limits(clock, pstate, start + 2);
        for (unsigned j = 0; j < subs; ++j) {
            const size_t dependent = start + entry + j * sub;
            const unsigned target = b[dependent], percent = b[dependent + 1];
            if (target >= legacy_clocks.size() || target == clock) continue;
            limits(target, pstate, dependent + 2);
            if (percent >= minimum_ratio && percent <= maximum_ratio)
                add(target, pstate, PascalClockKind::ratio, int(percent), dependent + 1);
        }
    }
    return out;
}

// The top of the memory frequency band this BIOS has settings for, or nothing.
// A version 1 BIT P holds the timing table at +4 instead, which also has version 0x10.
std::optional<int> legacy_memory_top(const Directory& dir, int highest) {
    const auto pointer = dir.pointer('P', 4, true);
    if (!pointer) return {};
    const auto& b = dir.bytes;
    const size_t at = *pointer;
    dir.own({at, 6}, true);
    const unsigned header = b[at + 1], entry = b[at + 2], sub = b[at + 3], subs = b[at + 4], count = b[at + 5];
    if ((b[at] != 0x11 && (b[at] != 0x10 || !dir.pointer('P', 4))) || header < 6 || entry < 4 || !count) return {};
    const unsigned stride = entry + sub * subs;
    dir.own({at, header + count * stride}, true);
    std::optional<int> top;
    for (unsigned i = 0; i < count; ++i) {
        const int low = int(le16(b, at + header + i * stride)), high = int(le16(b, at + header + i * stride + 2));
        if (low <= highest && highest <= high && high <= int(frequency_mask)) top = std::max(top.value_or(0), high);
    }
    return top;
}

// The power table: byte 0 is the version, then header size, row size and rows. A row is its class in bits 0-3
// (0 and 7 are unused), the unit in bit 4 (1 is mA), the sensor input, then minimum, rated and maximum.
// nvlddmkm.sys 391.35 reads version 0x20 at 0x68C00C and 0x30 at 0x68C96C.
std::vector<LocatedField> legacy_power(const Directory& dir, std::vector<Span>& tables) {
    constexpr int highest_mw = 1999000, highest_ma = 500000;
    std::vector<LocatedField> out;
    const auto pointer = dir.pointer('P', 0x2c);
    if (!pointer) return out;
    const auto& b = dir.bytes;
    const size_t at = *pointer;
    dir.own({at, 4}, true);
    const unsigned version = b[at], header = b[at + 1], stride = b[at + 2], count = b[at + 3];
    const unsigned total = version == 0x20 ? 9 : 10;
    require((version == 0x20 || version == 0x30) && header >= 4 && stride >= 22 && count <= 32,
            "Unrecognized power table layout");
    add_table(dir, tables, {at, header + count * stride});
    for (unsigned i = 0; i < count; ++i) {
        const size_t row = at + header + i * stride;
        const unsigned type = b[row] & 15;
        const uint32_t low = le32(b, row + 2), rated = le32(b, row + 6), high = le32(b, row + 10);
        if (!type || type == 7 || !high || low > rated || rated > high || high > INT32_MAX) continue;
        const bool current = b[row] & 16;
        PascalClockField field{current ? PascalClockDomain::current_limit : PascalClockDomain::power_limit,
                               int(i), 0, 0, std::max(int(high), current ? highest_ma : highest_mw)};
        field.step = current ? 100 : 1000;
        field.board = header > total && b[at + total] == i;
        const auto add = [&](PascalClockKind kind, uint32_t value, unsigned offset) {
            field.kind = kind;
            field.current = int(value);
            out.push_back({field, row + offset, UINT32_MAX});
        };
        add(PascalClockKind::minimum, low, 2);
        add(PascalClockKind::state, rated, 6);
        add(PascalClockKind::maximum, high, 10);
    }
    return out;
}

// Offer the regulator's range (voltage table, BIT P + 0x0C), widened to the values that the fields already have.
void add_voltage_range(const Directory& dir, std::vector<LocatedField>& fields) {
    constexpr int highest_uv = 2000000;
    int lowest = INT32_MAX, highest = 0;
    for (const auto& located : fields) {
        lowest = std::min(lowest, located.field.current);
        highest = std::max(highest, located.field.current);
    }
    try {
        const auto range = dir.pointer('P', 0x0c);
        if (range) {
            const auto& b = dir.bytes;
            dir.own({*range, 18}, true);
            if (b[*range] == 0x50 && b[*range + 1] >= 18) {
                const uint32_t low = le32(b, *range + 10), high = le32(b, *range + 14);
                if (low && low < high && high <= uint32_t(highest_uv)) {
                    lowest = std::min(lowest, int(low));
                    highest = std::max(highest, int(high));
                }
            }
        }
    } catch (const std::exception&) {}
    for (auto& located : fields) {
        located.field.minimum = lowest;
        located.field.maximum = highest;
    }
}

// The driver keeps a list of the voltages it can request, and a higher request gets the last one. nvlddmkm.sys 391.35
// builds it at 0x6A1E4C from the same table. The low half of byte 4 is the kind: for 2 (a code on a few wires, at
// 0x6A35E4) and 3 (a duty cycle, at 0x6A2C2C) the list ends at the maximum in the header.
int regulator_top(const Directory& dir) {
    const auto at = dir.pointer('P', 0x0c);
    if (!at) return 0;
    const auto& b = dir.bytes;
    dir.own({*at, 26}, true);
    const unsigned kind = b[*at + 4] & 15;
    if (b[*at] != 0x50 || b[*at + 1] < 26 || (kind != 2 && kind != 3)) return 0;
    const uint32_t low = le32(b, *at + 10) & 0x1fffff, high = le32(b, *at + 14) & 0x1fffff;
    return low && low < high ? int(high) : 0;
}

struct VoltageMap { size_t at; unsigned header, stride, count; };
int voltage_value(uint32_t word) { return int((word & 0x3fffff) ^ 0x200000) - 0x200000; }  // signed 22 bits

// The minimum and maximum of one voltage map row, both signed 22-bit microvolts.
void add_voltage_row(std::vector<LocatedField>& out, const Bytes& b, const VoltageMap& map, unsigned index, PascalClockField field) {
    constexpr uint32_t mask = 0x3fffff, sign = 0x200000;
    const size_t row = map.at + map.header + index * map.stride;
    const uint32_t low = le32(b, row + 2) & mask, high = le32(b, row + 6) & mask;
    if (!low || !high || (low | high) & sign || low > high) return;
    field.step = 6250;
    for (const auto& [kind, value, offset] : {std::tuple{PascalClockKind::minimum, low, 2u}, {PascalClockKind::maximum, high, 6u}}) {
        field.kind = kind;
        field.current = int(value);
        out.push_back({field, row + offset, mask});
    }
}

// The voltage of each performance state: byte 2 of its row in the performance table (BIT P + 0) names a row of the
// voltage map. Byte 1 of that row links to another one (255 ends the chain) and the driver adds them up, so the
// slider stops where the sum reaches the top of the regulator. States that share a row are one entry, and a row that
// is listed already is left out.
std::vector<LocatedField> legacy_state_voltage(const Directory& dir, const VoltageMap& map, const std::set<unsigned>& listed) {
    std::vector<LocatedField> out;
    const auto pointer = dir.pointer('P', 0, true);
    if (!pointer) return out;
    const auto& b = dir.bytes;
    const size_t at = *pointer;
    dir.own({at, 6}, true);
    const unsigned header = b[at + 1], row = b[at + 2], stride = row + b[at + 3] * b[at + 4], count = b[at + 5];
    require(b[at] == 0x40 && header >= 6 && row >= 3 && count <= 16, "Unrecognized performance table layout");
    dir.own({at, header + count * stride}, true);
    std::map<unsigned, uint32_t> rows;
    for (unsigned i = 0; i < count; ++i) {
        const size_t state = at + header + i * stride;
        if (b[state] <= 15 && b[state + 2] < map.count && !listed.count(b[state + 2])) rows[b[state + 2]] |= 1u << (15 - b[state]);
    }
    for (const auto& [index, states] : rows) {
        PascalClockField field{PascalClockDomain::volt_state, 0, 0, 0, 0};
        while (!(states & (1u << field.pstate))) ++field.pstate;
        field.states = states;
        const auto link = [&](unsigned from) { return unsigned(b[map.at + map.header + from * map.stride + 1]); };
        unsigned next = link(index), depth = 0;
        for (; next < map.count && depth < map.count; next = link(next), ++depth) {
            const size_t linked = map.at + map.header + next * map.stride;
            field.added_low += voltage_value(le32(b, linked + 2));
            field.added_high += voltage_value(le32(b, linked + 6));
        }
        if (next != 255) continue;  // the sum is not known
        std::vector<LocatedField> pair;
        add_voltage_row(pair, b, map, index, field);
        add_voltage_range(dir, pair);
        for (auto& located : pair) located.field.maximum = std::max(pair.back().field.current, located.field.maximum - std::max(field.added_high, 0));
        out.insert(out.end(), pair.begin(), pair.end());
    }
    std::stable_sort(out.begin(), out.end(), [](const auto& x, const auto& y) { return x.field.pstate < y.field.pstate; });
    return out;
}

// The clock step table (BIT P + 0x34): rows for the states with their first and last step, then the steps. A step is
// a doubled GPC clock, two bytes whose meaning is unknown and the voltage map row in byte 4. Steps that no state
// uses belong to another clock. Several steps can share a row; it is listed once, under the first of them.
std::vector<LocatedField> legacy_step_voltage(const Directory& dir, std::vector<Span>& tables, const VoltageMap& map,
                                              std::set<unsigned>& listed) {
    std::vector<LocatedField> out;
    const auto pointer = dir.pointer('P', 0x34);
    if (!pointer) return out;
    const auto& b = dir.bytes;
    const size_t at = *pointer;
    dir.own({at, 6}, true);
    const unsigned header = b[at + 1], stride = b[at + 2], states = b[at + 3], step_size = b[at + 4], steps = b[at + 5];
    require(b[at] == 0x10 && header >= 6 && stride >= 4 && step_size >= 5, "Unrecognized clock step layout");
    const size_t first = at + header + states * stride;
    add_table(dir, tables, {at, header + states * stride + steps * step_size});
    std::vector<bool> used(steps);
    for (unsigned i = 0; i < states; ++i) {
        const size_t state = at + header + i * stride;
        if (!(le16(b, state) & 0x1e0)) continue;
        for (unsigned step = b[state + 2]; step <= b[state + 3] && step < steps; ++step) used[step] = true;
    }
    std::map<unsigned, PascalClockField> rows;
    for (unsigned i = 0; i < steps; ++i) {
        const size_t step = first + i * step_size;
        const int clock = int(le16(b, step) & frequency_mask);
        const unsigned index = b[step + 4];
        if (!used[i] || !clock || index >= map.count || listed.count(index)) continue;
        PascalClockField field{PascalClockDomain::volt_step, int(i), 0, 0, 0};
        field.clock = field.clock_top = clock;
        auto& row = rows.try_emplace(index, field).first->second;
        row.clock = std::min(row.clock, clock);
        row.clock_top = std::max(row.clock_top, clock);
    }
    for (const auto& [index, field] : rows) {
        add_voltage_row(out, b, map, index, field);
        listed.insert(index);
    }
    std::stable_sort(out.begin(), out.end(), [](const auto& x, const auto& y) { return x.field.pstate < y.field.pstate; });
    add_voltage_range(dir, out);
    return out;
}

// The voltage limits: rows of the voltage map (BIT P + 0x20) that its header names. The driver computes each limit
// from the chip's leakage and temperature, then holds it between the minimum and maximum of the row.
// nvlddmkm.sys 391.35 reads this version at 0x6A4E34. The other rows hold the voltages of the clock steps and states.
std::vector<LocatedField> legacy_voltage(const Directory& dir, std::vector<Span>& tables) {
    using D = PascalClockDomain;
    std::vector<LocatedField> out;
    const auto pointer = dir.pointer('P', 0x20);
    if (!pointer) return out;
    const auto& b = dir.bytes;
    const size_t at = *pointer;
    dir.own({at, 4}, true);
    const VoltageMap map{at, b[at + 1], b[at + 2], b[at + 3]};
    require(b[at] == 0x20 && map.header >= 9 && map.stride >= 34, "Unrecognized voltage map layout");
    add_table(dir, tables, {at, map.header + map.count * map.stride});
    std::set<unsigned> rows;
    for (const auto& [domain, selector] : {std::pair{D::volt_rel, 7u}, {D::volt_alt, 12u}, {D::volt_ov, 8u}, {D::volt_min, 9u}}) {
        if (selector >= map.header) continue;
        const unsigned index = b[at + selector];
        if (index < map.count && rows.insert(index).second) add_voltage_row(out, b, map, index, {domain, 0, 0, 0, 0});
    }
    add_voltage_range(dir, out);
    const auto add = [&](auto read) {  // an unknown table leaves the other voltages editable
        try {
            const auto fields = read();
            out.insert(out.end(), fields.begin(), fields.end());
        } catch (const std::exception&) {}
    };
    add([&] { return legacy_step_voltage(dir, tables, map, rows); });
    add([&] { return legacy_state_voltage(dir, map, rows); });
    return out;
}

// rows, row, subs and sub: the states of the Tesla word layout and the memory settings behind each.
struct StateTable {
    Span extent; std::set<int> states; bool memory_band = true;
    std::map<int, size_t> rows = {}; unsigned row = 0, subs = 0, sub = 0, voltage = 0;
};

void add_state(StateTable& table, int level) {
    require(level <= 15 && table.states.insert(15 - level).second, "Unexpected or duplicate legacy performance level");
}

// Tesla: one row of plain MHz words for each state, then the memory settings for each kind of memory chip,
// so no separate band limits the memory clock. nvlddmkm.sys 342.01 reads 0x30 and 0x35 at 0x442124 and
// 0x440E08, and 0x25 at 0x441F40 and 0x440BD0.
StateTable tesla_states(Decoded& out, const Directory& dir, size_t at) {
    using D = PascalClockDomain;
    struct Word { D domain; unsigned offset; };
    const auto& b = dir.bytes;
    const bool early = b[at] == 0x25;
    const std::vector<Word> words = early ? std::vector<Word>{{D::core, 6}, {D::shader, 10}, {D::memory, 12}} :
        std::vector<Word>{{D::core, 8}, {D::shader, 10}, {D::memory, 12}, {D::vps, 14}, {D::video, 16}, {D::host, 18}, {D::display, 20}};
    const unsigned header = b[at + 1], count = b[at + 2], row = b[at + 3], subs = b[at + 4], sub = b[at + 5];
    require(header >= 11 && count && count <= 16 && row >= (early ? 18u : 29u), "Unrecognized Tesla performance clock layout");
    const unsigned stride = row + subs * sub;
    StateTable table{{at, header + count * stride}, {}, false, {}, row, subs, sub, early ? 5u : 7u};
    dir.own(table.extent, true);
    for (unsigned i = 0; i < count; ++i) {
        const size_t start = at + header + i * stride;
        if (b[start] == 0xff) continue;
        add_state(table, b[start]);
        table.rows.emplace(15 - b[start], start);
        for (const auto& [domain, offset] : words) {
            const int mhz = int(le16(b, start + offset));
            if (mhz && mhz < int(frequency_mask))
                out.located.push_back({{domain, 15 - b[start], mhz, mhz, mhz}, start + offset});
        }
    }
    return table;
}

// The voltage of a Tesla state is a byte in steps of 10 mV. The driver raises it to the next voltage of the
// BIOS voltage table and never asks for more than the highest one, so those are the choices.
// nvlddmkm.sys 342.01 reads versions 0x10 to 0x20 at 0x55CD5C and 0x30 at 0x55D2A4 and 0x55DE5C.
std::vector<LocatedField> tesla_state_voltage(const Directory& dir, std::vector<Span>& tables, const StateTable& perf) {
    constexpr int unit = 10000;
    std::vector<LocatedField> out;
    const auto pointer = dir.pointer('P', 0x10, true);
    if (!pointer) return out;
    const auto& b = dir.bytes;
    const size_t at = *pointer;
    dir.own({at, 5}, true);
    const unsigned version = b[at];
    const bool words = version == 0x30;
    require((version >= 0x10 && version <= 0x12) || version == 0x20 || words, "Unrecognized Tesla voltage table");
    const unsigned header = version < 0x20 ? 5 : b[at + 1], stride = version < 0x20 ? b[at + 1] : words ? b[at + 2] : b[at + 3],
        count = words ? b[at + 3] : b[at + 2];
    require(header >= 5 && stride >= 2 && count, "Unrecognized Tesla voltage table");
    add_table(dir, tables, {at, header + count * stride});
    // Two forms of version 0x30 count in 1 mV or take the voltage from elsewhere.
    require(!words || (!(b[at + 4] & 0x40) && (header < 15 || b[at + 6] == 0xff)), "Unrecognized Tesla voltage table");
    std::set<int> listed;
    for (unsigned i = 0; i < count; ++i) {
        const size_t row = at + header + i * stride;
        const int code = words ? int(le16(b, row) & 0x3ff) : b[row];
        if (code && code <= 0xff) listed.insert(code * unit);
    }
    require(!listed.empty(), "Empty Tesla voltage table");
    for (const auto& [pstate, row] : perf.rows) {
        const int now = b[row + perf.voltage] * unit;
        if (!now) continue;
        auto choices = listed;
        choices.insert(now);
        PascalClockField field{PascalClockDomain::volt_state, pstate, now, *choices.begin(), *choices.rbegin()};
        field.step = unit;
        field.states = 1u << pstate;
        field.choices.assign(choices.begin(), choices.end());
        out.push_back({std::move(field), row + perf.voltage, 0xff, unit});
    }
    return out;
}

// The Tesla memory timings: one row for each kind of memory chip and state. The settings behind each state name
// the row. nvlddmkm.sys 342.01 turns a row into the memory controller's registers at 0xA88E2C; the highest value
// of each timing here is what its register field holds. CL and WR go into the memory chips too, which know only
// some values, so those two take only the ones that this BIOS uses.
std::vector<LocatedField> tesla_timings(const Directory& dir, std::vector<Span>& tables, const StateTable& perf) {
    using D = PascalClockDomain;
    struct Column { D domain; unsigned offset; int top; };
    static constexpr Column columns[]{{D::mem_cl, 2, 0}, {D::mem_rcdrd, 10, 31}, {D::mem_rcdwr, 11, 31}, {D::mem_rp, 9, 63},
        {D::mem_ras, 7, 63}, {D::mem_rc, 3, 127}, {D::mem_rfc, 5, 127}, {D::mem_rrd, 12, 31}, {D::mem_wr, 0, 0}, {D::mem_wtr, 1, 31}};
    std::vector<LocatedField> out;
    const auto pointer = dir.pointer('P', 4, true);
    if (!pointer) return out;
    const auto& b = dir.bytes;
    const size_t at = *pointer;
    dir.own({at, 4}, true);
    const unsigned header = b[at + 1], count = b[at + 2], stride = b[at + 3];
    require(b[at] == 0x10 && header >= 4 && count && stride >= 14 && stride != 17 && stride != 20 && perf.sub >= 2,
            "Unrecognized Tesla timing table");
    add_table(dir, tables, {at, header + count * stride});
    std::map<unsigned, uint32_t> used;  // each row in use, and its states
    for (const auto& [pstate, row] : perf.rows)
        for (unsigned i = 0; i < perf.subs; ++i) {
            const unsigned index = b[row + perf.row + i * perf.sub + 1];
            if (index < count && b[at + header + index * stride + 2]) used[index] |= 1u << pstate;
        }
    for (const auto& column : columns) {
        std::set<int> known;
        for (const auto& [index, states] : used) known.insert(b[at + header + index * stride + column.offset]);
        for (const auto& [index, states] : used) {
            const size_t offset = at + header + index * stride + column.offset;
            const int now = b[offset];
            PascalClockField field{column.domain, int(index), now, std::min(now, 1), std::max(now, column.top)};
            if (!column.top) {
                field.minimum = *known.begin();
                field.maximum = *known.rbegin();
                field.choices.assign(known.begin(), known.end());
            }
            field.states = states;
            out.push_back({std::move(field), offset, 0xff});
        }
    }
    return out;
}

// Nine-clock PERF 4.x layout from Druta's decode_kepler_clocks.py (GK104 and GM107 captures), and the other
// column lists of the same version. Both flag bits above each frequency stay as they are.
StateTable column_states(Decoded& out, const Directory& dir, size_t at, bool kepler) {
    const auto& b = dir.bytes;
    const unsigned header = b[at + 1], row = b[at + 2], entry = b[at + 3], domains = b[at + 4], count = b[at + 5];
    unsigned list = kepler_columns, used = 0xffff;
    if (header >= 11 && (!kepler || b[at + 7] == kepler_columns)) {
        list = b[at + 7];
        used = le16(b, at + 8);
    }
    const auto columns = clock_columns(list);
    require(b[at] == 0x40 && row >= 1 && count && count <= 16 && (kepler ? header >= 6 && entry == 4 && domains == columns.size() :
            header >= 14 && entry >= 2 && entry <= 4 && !columns.empty() && domains <= 16), "Unrecognized legacy performance clock layout");
    const unsigned stride = row + domains * entry;
    StateTable table{{at, header + count * stride}, {}};
    dir.own(table.extent, true);
    for (unsigned i = 0; i < count; ++i) {
        const size_t start = at + header + i * stride;
        if (b[start] == 0xff) continue;
        add_state(table, b[start]);
        for (unsigned column = 0; column < domains && column < columns.size(); ++column) {
            if (!columns[column] || !(used & (1u << column))) continue;
            const size_t offset = start + row + column * entry;
            const int raw = int(le16(b, offset) & frequency_mask);
            if (raw && raw != frequency_mask)
                out.located.push_back({{*columns[column], 15 - b[start], raw, raw, raw}, offset});
        }
    }
    return table;
}

StateTable add_state_targets(Decoded& out, const Directory& dir, uint32_t architecture, bool kepler) {
    const auto perf = dir.pointer('P', 0, true);
    require(perf.has_value(), "Missing performance table pointer");
    const auto& b = dir.bytes;
    const size_t at = *perf;
    dir.own({at, 6}, true);
    dir.own({at, std::max<size_t>(b[at + 1], 6)}, true);
    const bool words = architecture == DC_ARCH_TESLA && (b[at] == 0x25 || b[at] == 0x30 || b[at] == 0x35);
    return words ? tesla_states(out, dir, at) : column_states(out, dir, at, kepler);
}

void add_legacy_targets(Decoded& out, const Directory& dir, uint32_t architecture, const PascalClockTable* original) {
    const bool kepler = architecture == DC_ARCH_KEPLER || architecture == DC_ARCH_MAXWELL;
    StateTable table{};
    std::vector<Span> tables;
    // Each table stands alone: one that is missing or has another layout leaves the others editable.
    std::string clock_error;
    try {
        table = add_state_targets(out, dir, architecture, kepler);
        tables.push_back(table.extent);
    } catch (const std::exception& e) {
        if (!kepler) throw;
        clock_error = e.what();
        out.located.clear();
    }
    const auto add = [&](auto read) {
        try {
            const auto fields = read();
            out.located.insert(out.located.end(), fields.begin(), fields.end());
        } catch (const std::exception&) {}
    };
    // The two pointers have these places only in version 1 of BIT P.
    if (!table.rows.empty() && dir.tokens.at('P').version == 1) {
        add([&] { return tesla_state_voltage(dir, tables, table); });
        add([&] { return tesla_timings(dir, tables, table); });
    }
    if (kepler) {
        if (clock_error.empty()) add([&] { return legacy_boost(dir, tables, table.states); });
        add([&] { return legacy_power(dir, tables); });
        add([&] { return legacy_voltage(dir, tables); });
        try { out.table.regulator_top = regulator_top(dir); } catch (const std::exception&) {}
        if (out.located.empty()) throw std::runtime_error(clock_error.empty() ? "No firmware clock fields" : clock_error);
    }
    out.table.state_targets = true;
    if (original) {
        require(original->ok && original->state_targets && original->device_id == out.table.device_id,
                "Original clock ranges belong to a different layout or device");
        for (auto& located : out.located) {
            auto& f = located.field;
            const auto prior = std::find_if(original->fields.begin(), original->fields.end(), [&](const auto& old) {
                return same_pascal_clock(old, f);
            });
            require(prior != original->fields.end() && prior->minimum <= f.current && f.current <= prior->maximum,
                    "Running clock differs from the original target range");
            f.minimum = prior->minimum;
            f.maximum = prior->maximum;
            f.choices = prior->choices;
        }
        return;
    }
    // Nothing here states an operating limit. As on Pascal, offer up to 200 percent of the highest
    // value this BIOS uses for the clock, from the lowest one. Memory stops where its band ends.
    const auto limit_kind = [](PascalClockKind kind) {
        return kind == PascalClockKind::minimum || kind == PascalClockKind::maximum;
    };
    auto fields = out.located;
    for (auto& located : fields) {
        auto& f = located.field;
        if (firmware_group(f.domain) != FirmwareGroup::clocks) continue;
        if (f.kind == PascalClockKind::ratio) {
            f.minimum = minimum_ratio;
            f.maximum = maximum_ratio;
            continue;
        }
        int highest = f.current;
        for (const auto& other : out.located) {
            const auto& peer = other.field;
            if (peer.domain != f.domain || (peer.kind != f.kind && !(limit_kind(peer.kind) && limit_kind(f.kind)))) continue;
            f.minimum = std::min(f.minimum, peer.current);
            highest = std::max(highest, peer.current);
        }
        f.maximum = std::min(int(frequency_mask), highest * 2);
        if (f.domain == PascalClockDomain::memory && table.memory_band) {
            f.maximum = highest;
            try { f.maximum = legacy_memory_top(dir, highest).value_or(highest); }
            catch (const std::exception&) {}
        }
    }
    out.located = std::move(fields);
}

Decoded decode(const Bytes& b, uint32_t architecture, const PascalClockTable* original) {
    require(clock_override_architecture(architecture), "No firmware clock override layout for this architecture");
    Decoded out;
    const Directory dir(b);
    const auto i = dir.tokens.find('i');
    require(i != dir.tokens.end() && i->second.version == 2 && i->second.payload.size >= 5,
            "Missing VBIOS selector");
    const size_t selector = i->second.payload.at;
    out.table.selector_version = le32(b, selector);
    out.table.selector_oem = b[selector + 4];
    out.table.device_id = static_cast<uint16_t>(dir.legacy.device);
    if (architecture == 4) {
        if (original)
            require(original->ok && !original->state_targets && original->device_id == out.table.device_id,
                    "Original clock ranges belong to a different layout or device");
        const auto tables = read_programs(dir);
        const auto bindings = tables.bindings();
        add_states(out, dir, tables, bindings, original);
        for (const auto& bound : bindings) {
            if (bound.ratio)
                out.located.push_back({{bound.domain, -1, b[*bound.ratio], minimum_ratio, maximum_ratio},
                                       *bound.ratio});
        }
        add_program_maxima(out, bindings, original);
    } else add_legacy_targets(out, dir, architecture, original);
    require(!out.located.empty(), "No qualified firmware clock fields");
    for (const auto& l : out.located) out.table.fields.push_back(l.field);
    out.table.ok = true;
    return out;
}

// BIT P+4 maps each memory frequency band and strap column to a BIT P+8
// tweak row. A controller fingerprint must resolve one row in the P0 band.
Span timing_row(const Directory& dir, uint32_t architecture, const PascalTimingSample& sample) {
    require(architecture == 4, "BIOS memory timing override is supported only on Pascal");
    require(sample.memory_mhz > 0 && sample.memory_mhz <= 0x3fff && (sample.present&0x0a)==0x0a &&
            !(sample.present&0xc0) && (sample.config1 || sample.config3),
            "Missing P0 memory clock or controller fingerprint");
    const auto& b = dir.bytes;
    struct Rows { Span extent; size_t first; unsigned base, sub, columns, count, stride; };
    const auto rows = [&](unsigned pointer, unsigned version, unsigned minimum_base) {
        const auto pos = dir.pointer('P', pointer);
        require(pos.has_value(), "Missing memory table pointer");
        dir.own({*pos, 6});
        const unsigned header=b[*pos+1], base=b[*pos+2], sub=b[*pos+3], columns=b[*pos+4], count=b[*pos+5];
        require(b[*pos] == version && header >= 6 && base >= minimum_base && count && (!columns || sub),
                "Unrecognized memory table geometry");
        const unsigned stride = base + sub * columns;
        const Span extent{*pos, header + stride * count};
        dir.own(extent);
        return Rows{extent, *pos + header, base, sub, columns, count, stride};
    };
    const auto bands = rows(4, 0x11, 4), timings = rows(8, 0x20, 24);
    require(bands.columns && !bands.extent.overlaps(timings.extent), "Invalid memory band and timing table layout");
    // Ignore unrecognized tables elsewhere in the image, but keep the parsed
    // memory tables disjoint from the clock structures patched by this planner.
    const auto programs=read_programs(dir);
    auto distinct=[&](Span other){return !bands.extent.overlaps(other) && !timings.extent.overlaps(other);};
    require(distinct(programs.domains) && distinct(programs.programs),"Memory and clock program tables overlap");
    if(const auto perf=dir.pointer('P',0)) {
        dir.own({*perf,10});
        require(b[*perf]==0x50 && b[*perf+1]==10 && b[*perf+2]==3 && b[*perf+4]==6 && b[*perf+5]==9,
                "Unrecognized Pascal performance-state layout");
        const Span extent{*perf,10+size_t(b[*perf+3])*57};
        dir.own(extent);
        require(distinct(extent),"Memory and performance tables overlap");
    }
    std::optional<unsigned> selected;
    for (unsigned i = 0; i < bands.count; ++i) {
        const size_t at = bands.first + i * bands.stride;
        const unsigned lo = le16(b, at) & 0x3fff, hi = le16(b, at + 2) & 0x3fff;
        require(lo <= hi, "Invalid memory band frequency range");
        if (unsigned(sample.memory_mhz) < lo || unsigned(sample.memory_mhz) > hi) continue;
        require(!selected, "P0 memory clock matches multiple memory bands");
        selected = i;
    }
    require(selected.has_value(), "P0 memory clock does not match a memory band");
    const auto row_index = [&](unsigned band, unsigned col) {
        return b[bands.first + band * bands.stride + bands.base + col * bands.sub];
    };
    std::optional<unsigned> matched;
    for (unsigned col = 0; col < bands.columns; ++col) {
        const unsigned index = row_index(*selected, col);
        if (index == 255) continue;
        require(index < timings.count, "Memory strap selects a timing row outside the table");
        const size_t at = timings.first + index * timings.stride;
        // GP107 runtime may mask CONFIG3's upper byte. Preserve it in the
        // image; physical verification compares the entire observed word.
        const uint32_t comparable=sample.config3>>24 ? UINT32_MAX : 0x00ffffffu;
        if (le32(b, at+4) != sample.config1 || ((le32(b, at+12) ^ sample.config3) & comparable)) continue;
        require(!matched || *matched == index, "P0 controller fingerprint matches multiple timing rows");
        matched = index;
    }
    require(matched.has_value(), "No P0 timing row matches the controller fingerprint");
    for (unsigned i = 0; i < bands.count; ++i) {
        if (i == *selected) continue;
        const size_t at = bands.first + i * bands.stride;
        if (!(le16(b, at) & 0x3fff) && !(le16(b, at+2) & 0x3fff)) continue;
        for (unsigned col = 0; col < bands.columns; ++col)
            require(row_index(i, col) != *matched, "P0 timing row is also referenced by another memory band");
    }
    return {timings.first + *matched * timings.stride, timings.base};
}

int timing_maximum(const PascalTimingField& field) { return int((1u<<field.width)-1); }
uint32_t timing_mask(const PascalTimingField& field) { return uint32_t(timing_maximum(field))<<field.shift; }
bool timing_matches_row(const Bytes& image,Span row,const PascalTimingField& field,const PascalTimingSample& sample) {
    if (!(sample.present & (1u<<field.word))) return false;
    const auto offset=size_t(field.word)*4;
    if(offset+4>row.size)return false;
    const auto stored=le32(image,row.at+offset);
    const auto physical=sample.word(field.word);
    // Some Pascal controllers expose a zero CONFIG3 upper byte with nonzero CCD values on disk.
    if(field.word==3 && field.shift>=24 && (stored>>24)!=(physical>>24))return false;
    return ((stored^physical)&timing_mask(field))==0;
}

const PascalClockField* find_field(const PascalClockTable& table, PascalClockDomain domain, int pstate) {
    const auto found = std::find_if(table.fields.begin(), table.fields.end(), [&](const PascalClockField& field) {
        return field.domain == domain && field.pstate == pstate && field.kind == PascalClockKind::state;
    });
    return found == table.fields.end() ? nullptr : &*found;
}

std::optional<int> preview_value(const PascalClockField* field, const std::vector<PascalClockEdit>& edits) {
    if (!field) return {};
    std::optional<int> staged;
    for (const auto& edit : edits) {
        if (!same_pascal_clock(edit, *field)) continue;
        if (staged || edit.expected != field->current || field->current < field->minimum ||
            field->current > field->maximum || edit.value < field->minimum || edit.value > field->maximum)
            return {};
        staged = edit.value;
    }
    return staged.value_or(field->current);
}

std::optional<double> positive_frequency(double mhz) {
    if (!std::isfinite(mhz) || mhz <= 0) return {};
    return mhz;
}
}

const char* pascal_clock_conflict(const std::vector<PascalClockField>& fields, const std::vector<PascalClockEdit>& edits) {
    const auto value = [&](const PascalClockField& field) {
        const auto edit = std::find_if(edits.begin(), edits.end(), [&](const auto& e) { return same_pascal_clock(e, field); });
        return edit == edits.end() ? field.current : edit->value;
    };
    for (const auto& low : fields) {
        const auto group = firmware_group(low.domain);
        const bool power = group == FirmwareGroup::power;
        if (low.kind != PascalClockKind::minimum && !(power && low.kind == PascalClockKind::state)) continue;
        for (const auto& high : fields) {
            const bool above = high.kind == PascalClockKind::maximum ||
                (power && low.kind == PascalClockKind::minimum && high.kind == PascalClockKind::state);
            if (!above || high.domain != low.domain || high.pstate != low.pstate || value(low) <= value(high)) continue;
            return power ? "A power or current limit is out of order: minimum, rated, maximum." :
                group == FirmwareGroup::voltage ? "A voltage minimum is above its maximum." :
                "A boost minimum is above its maximum.";
        }
    }
    return nullptr;
}

namespace {
constexpr std::pair<PascalClockDomain,const char*> clock_domain_names[]{
    {PascalClockDomain::gpc,"gpc"},{PascalClockDomain::xbar,"xbar"},{PascalClockDomain::sys,"sys"},
    {PascalClockDomain::l2,"l2"},{PascalClockDomain::memory,"memory"},{PascalClockDomain::hub,"hub"},
    {PascalClockDomain::video,"video"},{PascalClockDomain::pwr,"pwr"},{PascalClockDomain::display,"display"},
    {PascalClockDomain::core,"core"},{PascalClockDomain::shader,"shader"},{PascalClockDomain::host,"host"},
    {PascalClockDomain::leg,"leg"},{PascalClockDomain::vps,"vps"},{PascalClockDomain::gpu_cache,"gpu_cache"},
    {PascalClockDomain::power_limit,"power_limit"},{PascalClockDomain::current_limit,"current_limit"},
    {PascalClockDomain::volt_rel,"volt_rel"},{PascalClockDomain::volt_alt,"volt_alt"},
    {PascalClockDomain::volt_ov,"volt_ov"},{PascalClockDomain::volt_min,"volt_min"},
    {PascalClockDomain::volt_step,"volt_step"},{PascalClockDomain::volt_state,"volt_state"},
    {PascalClockDomain::mem_wr,"mem_wr"},{PascalClockDomain::mem_wtr,"mem_wtr"},{PascalClockDomain::mem_cl,"mem_cl"},
    {PascalClockDomain::mem_rc,"mem_rc"},{PascalClockDomain::mem_rfc,"mem_rfc"},{PascalClockDomain::mem_ras,"mem_ras"},
    {PascalClockDomain::mem_rp,"mem_rp"},{PascalClockDomain::mem_rcdrd,"mem_rcdrd"},{PascalClockDomain::mem_rcdwr,"mem_rcdwr"},
    {PascalClockDomain::mem_rrd,"mem_rrd"}};
constexpr std::pair<PascalClockKind,const char*> clock_kind_names[]{
    {PascalClockKind::minimum,"minimum"},{PascalClockKind::maximum,"maximum"},{PascalClockKind::ratio,"ratio"}};
}

const char* pascal_clock_key(PascalClockDomain domain) {
    if (const auto* timing = pascal_timing_field(domain)) return timing->key;
    for (const auto& [value, name] : clock_domain_names) if (value == domain) return name;
    throw std::runtime_error("Unknown Pascal clock domain");
}
const char* pascal_clock_kind_key(PascalClockKind kind) {
    for (const auto& [value, name] : clock_kind_names) if (value == kind) return name;
    return nullptr;
}
std::optional<PascalClockDomain> pascal_clock_domain(const std::string& key) {
    for (const auto& [value, name] : clock_domain_names) if (key == name) return value;
    for (const auto& field : pascal_timing_fields()) if (key == field.key && field.writable) return field.domain;
    return std::nullopt;
}
std::optional<PascalClockKind> pascal_clock_kind(const std::string& key) {
    for (const auto& [value, name] : clock_kind_names) if (key == name) return value;
    return std::nullopt;
}

bool clock_override_architecture(uint32_t architecture) {
    return architecture == DC_ARCH_PASCAL || DC_ARCH_BEFORE_PASCAL(architecture);
}

const std::vector<PascalTimingField>& pascal_timing_fields() {
    // The word and bit ranges are NVIDIA's v0x20 Memory Tweak Table base entry.
    // https://nvidia.github.io/open-gpu-doc/MemoryTweakTable/MemoryTweakTable.html
    using D=PascalClockDomain;
    static const std::vector<PascalTimingField> fields{
        {D::trc,"trc","tRC",0,0,8,true}, {D::trfc,"trfc","tRFC",0,8,9,true},
        {D::tras,"tras","tRAS",0,17,7,true}, {D::trp,"trp","tRP",0,24,7,true},
        {D::tcl,"tcl","tCL",1,0,7,false}, {D::twl,"twl","tWL",1,7,7,true},
        {D::trcd_rd,"trcd_rd","tRCDRD",1,14,6,true}, {D::trcd_wr,"trcd_wr","tRCDWR",1,20,6,true},
        {D::rpre,"rpre","RPRE",2,0,4,true}, {D::wpre,"wpre","WPRE",2,4,4,true},
        {D::cdlr,"cdlr","CDLR",2,8,7,true}, {D::twr,"twr","tWR",2,16,7,true},
        {D::w2r_bus,"w2r_bus","W2R_BUS",2,24,4,true}, {D::r2w_bus,"r2w_bus","R2W_BUS",2,28,4,true},
        {D::pdex,"pdex","PDEX",3,0,5,true}, {D::pden2pdex,"pden2pdex","PDEN2PDEX",3,5,4,true},
        {D::tfaw,"tfaw","tFAW",3,9,8,true}, {D::aond,"aond","AOND",3,17,7,true},
        {D::tccdl,"tccdl","tCCDL",3,24,4,true}, {D::tccds,"tccds","tCCDS",3,28,4,true},
        {D::trefi,"trefi","tREFI",4,3,12,true}, {D::trrd,"trrd","tRRD",4,15,6,true},
        {D::wrcrc,"wrcrc","WRCRC",5,4,7,true}
    };
    return fields;
}
const PascalTimingField* pascal_timing_field(PascalClockDomain domain) {
    for(const auto& field:pascal_timing_fields())if(field.domain==domain)return &field;
    return nullptr;
}
const char* pascal_timing_label(PascalClockDomain domain) {
    const auto* field=pascal_timing_field(domain);
    return field?field->label:"";
}
namespace {
using TimingMember=uint32_t PascalTimingSample::*;
constexpr std::array<TimingMember,6> words{
    &PascalTimingSample::config0,&PascalTimingSample::config1,&PascalTimingSample::config2,&PascalTimingSample::config3,
    &PascalTimingSample::config4,&PascalTimingSample::config5
};
}
uint32_t PascalTimingSample::word(unsigned index) const { return this->*words.at(index); }
void PascalTimingSample::set_word(unsigned index,uint32_t value) {
    this->*words.at(index)=value;
    present|=static_cast<uint8_t>(1u<<index);
}
bool matches_pascal_timing(const PascalTimingSample& sample,const PascalTimingSample& expected) {
    if(sample.memory_mhz!=expected.memory_mhz || (sample.present&expected.present)!=expected.present)return false;
    for(unsigned i=0; i<words.size(); ++i)
        if((expected.present&(1u<<i)) && sample.word(i)!=expected.word(i))return false;
    return true;
}
int pascal_timing_value(const PascalTimingSample& sample,PascalClockDomain domain) {
    const auto* field=pascal_timing_field(domain);
    require(field&&(sample.present&(1u<<field->word)),"Missing controller timing field");
    return int((sample.word(field->word)&timing_mask(*field))>>field->shift);
}
PascalTimingSample with_pascal_timing(PascalTimingSample sample,PascalClockDomain domain,int value) {
    const auto* field=pascal_timing_field(domain);
    require(field&&field->writable&&(sample.present&(1u<<field->word))&&value>=0&&
            value<=timing_maximum(*field),"Invalid or read-only controller timing change");
    const auto updated=(sample.word(field->word)&~timing_mask(*field))|(uint32_t(value)<<field->shift);
    sample.set_word(field->word,updated);
    return sample;
}

PascalClockTable inspect_pascal_clocks(const Bytes& image, uint32_t architecture, const PascalClockTable* original) {
    try { return decode(image, architecture, original).table; }
    catch (const std::exception& e) {
        PascalClockTable out;
        out.message = e.what();
        return out;
    }
}

void inspect_pascal_timings(PascalClockTable& table, const Bytes& image, uint32_t architecture,
                            const PascalTimingSample& sample) {
    table.timing_sample.reset();
    table.timing_fields.clear();
    try {
        require(architecture == 4, "BIOS memory timing override is supported only on Pascal");
        const auto row=timing_row(Directory(image), architecture, sample);
        for(const auto& field:pascal_timing_fields()) {
            if(timing_matches_row(image,row,field,sample))
                table.timing_fields.push_back({field.domain,0,pascal_timing_value(sample,field.domain),
                                               0,timing_maximum(field)});
        }
        table.timing_sample = sample;
        table.timing_message=table.timing_fields.size()==pascal_timing_fields().size()?""
            :"Showing the fields that match both the selected firmware row and the available P0 controller readings.";
    } catch (const std::exception& e) {
        table.timing_message = e.what();
    }
}
void inspect_pascal_tfaw(PascalClockTable& table,const Bytes& image,uint32_t architecture,
                         const PascalTimingSample& sample) {
    inspect_pascal_timings(table,image,architecture,sample);
}

PascalClockPreview pascal_clock_preview(const PascalClockTable& table,
    const std::vector<PascalClockEdit>& edits, PascalClockDomain domain, int pstate,
    std::optional<double> p0_peak_mhz) {
    PascalClockPreview out;
    if (!table.ok || pstate < 0) return out;

    const auto* state = find_field(table, domain, pstate);
    const auto raw = preview_value(state, edits);
    if (table.state_targets) {
        if (raw) out.nominal_mhz = positive_frequency(pascal_clock_doubled(domain) ? *raw / 2.0 : *raw);
        return out;
    }

    if (raw) out.ceiling_mhz = *raw / 2.0;
    if (!p0_peak_mhz || !positive_frequency(*p0_peak_mhz)) return out;
    if (domain == PascalClockDomain::gpc) {
        out.nominal_mhz = p0_peak_mhz;
    } else if (const auto ratio = preview_value(find_field(table, domain, -1), edits)) {
        out.nominal_mhz = positive_frequency(*p0_peak_mhz * (*ratio / 100.0));
    }
    return out;
}

std::optional<PascalClockHold> pascal_clock_hold(const PascalClockTable& table, const std::vector<PascalClockEdit>& edits,
                                                 PascalClockDomain domain, std::optional<double> p0_peak_mhz) {
    if (table.state_targets) return {};
    const auto ratio = pascal_clock_preview(table, edits, domain, 0, p0_peak_mhz);
    if (!ratio.nominal_mhz) return {};
    std::optional<PascalClockHold> out;
    const auto lower = [&](std::optional<double> mhz, bool all_states) {
        if (mhz && *mhz < *ratio.nominal_mhz && (!out || *mhz < out->mhz)) out = PascalClockHold{*mhz, all_states};
    };
    lower(ratio.ceiling_mhz, false);
    for (const auto& field : table.fields)
        if (field.domain == domain && field.pstate == -1 && field.kind == PascalClockKind::maximum)
            if (const auto raw = preview_value(&field, edits)) lower(*raw / 2.0, true);
    return out;
}

PascalClockPlan plan_pascal_clocks(const Bytes& image, const std::vector<PascalClockEdit>& edits,
                                  uint32_t architecture, const PascalClockTable* original) {
    try {
        const auto decoded = decode(image, architecture, original);
        require(!edits.empty(), "Select at least one clock field");
        const char* conflict = pascal_clock_conflict(decoded.table.fields, edits);
        require(!conflict, conflict);
        std::set<size_t> seen;
        std::set<PascalClockDomain> timing_edits;
        std::optional<Span> selected_row;
        std::optional<PascalTimingSample> timing_baseline;
        Bytes patched = image;
        for (const auto& edit : edits) {
            if (const auto* field=pascal_timing_field(edit.domain)) {
                require(field->writable && edit.pstate==0 && edit.timing_sample &&
                        edit.value>=0 && edit.value<=timing_maximum(*field),
                        "Read-only timing or invalid P0 timing request");
                const auto& sample=*edit.timing_sample;
                const auto row=timing_row(Directory(image),architecture,sample);
                require(timing_matches_row(image,row,*field,sample) && pascal_timing_value(sample,edit.domain)==edit.expected,
                        "Timing field differs between the P0 sample and firmware row");
                require(timing_edits.insert(edit.domain).second,"Duplicate timing edit");
                if(!timing_baseline) {timing_baseline=sample;selected_row=row;}
                else {
                    require(selected_row->at==row.at && timing_baseline->memory_mhz==sample.memory_mhz,
                            "Mixed timing rows or P0 clocks in one transaction");
                    for(unsigned i=0;i<words.size();++i)if(sample.present&(1u<<i)) {
                        require(!(timing_baseline->present&(1u<<i))||timing_baseline->word(i)==sample.word(i),
                                "Contradictory P0 controller samples in one transaction");
                        timing_baseline->set_word(i,sample.word(i));
                    }
                }
                const size_t at=row.at+field->word*4;
                const uint32_t patched_word=(le32(patched,at)&~timing_mask(*field))|(uint32_t(edit.value)<<field->shift);
                for (unsigned j = 0; j < 4; ++j) patched[at+j] = static_cast<uint8_t>(patched_word >> (8*j));
                continue;
            }
            require(!edit.timing_sample, "Unexpected timing fingerprint on a clock edit");
            const auto it = std::find_if(decoded.located.begin(), decoded.located.end(), [&](const LocatedField& l) {
                return same_pascal_clock(l.field, edit);
            });
            require(it != decoded.located.end(), "Requested clock field is unavailable on this image");
            require(seen.insert(it->offset).second, "Clock edit selected the same field twice");
            const auto& f = it->field;
            require(edit.expected == f.current, "Captured clock field changed since inspection");
            require(f.current >= f.minimum && f.current <= f.maximum, "Captured clock exceeds the qualified range");
            require(edit.value >= f.minimum && edit.value <= f.maximum, "Clock setting exceeds the qualified range");
            require(f.choices.empty() || std::count(f.choices.begin(), f.choices.end(), edit.value), "This BIOS does not use that value");
            require(edit.value % it->unit == 0, "The value is between two steps");
            if (it->mask) {
                for (unsigned j = 0; j < 4; ++j)
                    if (const auto mask = static_cast<uint8_t>(it->mask >> (8 * j))) {
                        const auto byte = static_cast<uint8_t>(uint32_t(edit.value / it->unit) >> (8 * j));
                        patched[it->offset + j] = static_cast<uint8_t>((image[it->offset + j] & ~mask) | (byte & mask));
                    }
            } else if (pascal_clock_percent(f.pstate, f.kind)) {
                patched[it->offset] = static_cast<uint8_t>(edit.value);
            } else if (decoded.table.state_targets) {
                // A boost limit is a whole word, but none that reaches here uses the two upper bits.
                const unsigned word = (le16(image, it->offset) & ~frequency_mask) | unsigned(edit.value);
                patched[it->offset] = static_cast<uint8_t>(word);
                patched[it->offset + 1] = static_cast<uint8_t>(word >> 8);
            } else {
                // PERF 5.x PARAM1[27:14] is the maximum. Both nibble/byte
                // boundaries are shared with other (including reserved) bits.
                const uint32_t packed = (le32(image, it->offset) & ~(frequency_mask << 14)) |
                                        (uint32_t(edit.value) << 14);
                for (unsigned j = 0; j < 4; ++j)
                    patched[it->offset + j] = static_cast<uint8_t>(packed >> (8 * j));
            }
        }
        if(timing_baseline) {
            for(const auto& edit:edits)if(pascal_timing_field(edit.domain))
                *timing_baseline=with_pascal_timing(*timing_baseline,edit.domain,edit.value);
            require(timing_row(Directory(patched),architecture,*timing_baseline).at==selected_row->at,
                    "Edited P0 fingerprint no longer identifies the same timing row");
        }
        return {true, {}, std::move(patched)};
    } catch (const std::exception& e) {
        return {false, e.what(), {}};
    }
}
}
