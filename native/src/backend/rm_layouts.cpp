// Druta - a monitor and tuner for NVIDIA GPUs.
// Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend/rm_layouts.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace druta::backend {

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kHeaderBytes = 68;  // 17 words, then the parameters
constexpr std::uint32_t kMaskAt = 4;        // of every group below: which rows the reply holds
enum Word : std::uint32_t { kPacketSize = 2, kCommand = 14, kParamSize = 15, kStatus = 16 };

struct Span {
    std::uint32_t older, current, bytes;
};
// Fills a zeroed current row from an older one.
using RowReader = void (*)(const std::uint8_t* older, std::uint8_t* current);
// Puts the fields of a current row that may be edited into an older one.
using RowWriter = void (*)(const std::uint8_t* current, std::uint8_t* older);

struct Layout {
    std::uint32_t command, older_size, current_size;
    std::uint32_t older_first, older_stride, first, stride;  // of the rows
    std::uint32_t rows, current_rows;
    Span header[3];
    RowReader read;
    std::uint32_t mask_copy = 0;  // where the older request wants the row mask a second time
    std::uint32_t paired_get = 0;  // of a SET
    RowWriter write = nullptr;
    std::uint32_t follows = 0;  // same size in both layouts: this command tells which one it is
};

template <std::uint32_t N>
void prefix(const std::uint8_t* older, std::uint8_t* current) {
    std::memcpy(current, older, N);
}
template <std::uint32_t N>
void write_prefix(const std::uint8_t* current, std::uint8_t* older) {
    std::memcpy(older, current, N);
}

// ---- voltage equations -------------------------------------------------------------------------------

// The current rows repeat the type at the end. A type whose fields are not known gets another value
// there, so nothing takes the row for one it understands.
std::uint8_t repeated(std::uint8_t type, bool known) { return known ? type : static_cast<std::uint8_t>(~type); }

void equation_info(const std::uint8_t* older, std::uint8_t* current) {
    const std::uint8_t type = older[0];
    current[0] = type;
    std::memcpy(current + 2, older + 4, 2);                               // next equation
    if (type == 1 || type == 2) std::memcpy(current + 6, older + 10, 4);  // the two compared equations
    if (type == 4) std::memcpy(current + 6, older + 10, 2);
    current[0x6C] = repeated(type, type == 1 || type == 2 || type == 3 || type == 4 || type == 6);
    current[0x6D] = older[2];  // variable
    current[0x6E] = older[6];  // output type
}
void equation_control(const std::uint8_t* older, std::uint8_t* current) {
    const std::uint8_t type = older[0];
    current[0] = type;
    std::memcpy(current + 4, older + 4, 8);  // output range
    switch (type) {
    case 1:  // compare
        std::memcpy(current + 0x10, older + 0x10, 4);
        current[0x14] = older[0x0D];
        current[0x15] = older[0x0E];
        break;
    case 2:
        current[0x0D] = older[0x0D];
        break;
    case 3:  // quadratic or constant
        std::memcpy(current + 0x10, older + 0x10, 12);
        break;
    case 6:  // polynomial: three variables, ten coefficients and their counts
        std::memcpy(current + 0x10, older + 0x10, 24);
        std::memcpy(current + 0x28, older + 0x2C, 80);
        current[0x78] = older[0x28];
        current[0x79] = older[0x7C];
        break;
    default:
        break;
    }
    current[0x7C] = repeated(type, type == 1 || type == 2 || type == 3 || type == 6);
}
void write_equation(const std::uint8_t* current, std::uint8_t* older) {
    if (current[0] != older[0]) return;
    std::memcpy(older + 4, current + 4, 8);
    if (current[0] == 3) std::memcpy(older + 0x10, current + 0x10, 12);
}

// ---- fans --------------------------------------------------------------------------------------------

std::uint8_t cooler_type(std::uint8_t older) {
    return older == 1 || older == 2 ? static_cast<std::uint8_t>(older + 1) : older == 254 ? older : std::uint8_t{255};
}
void cooler_info(const std::uint8_t* older, std::uint8_t* current) {
    current[0] = cooler_type(older[0]);
    std::memcpy(current + 8, older + 4, 8);
    std::memcpy(current + 0x14, older + 0x10, 0x0E);
}
void cooler_control(const std::uint8_t* older, std::uint8_t* current) {
    current[0] = cooler_type(older[0]);
    std::memcpy(current + 8, older + 4, 0x34);
}
void fan_policy_info(const std::uint8_t* older, std::uint8_t* current) {
    current[0] = older[0];
    if (older[0] != 1 && older[0] != 2) return;
    std::memcpy(current, older, 20);
    current[4] = 0;
    current[5] = older[4];
    if (older[0] == 2) current[6] = older[5];
}
void fan_policy_control(const std::uint8_t* older, std::uint8_t* current) {
    current[0] = older[0];
    std::memcpy(current + 8, older + 4, 0x58);
}

// ---- the table --------------------------------------------------------------------------------------

constexpr std::uint32_t kEquationGet = 0x2080A0B6, kClockVfGet = 0x2080901B, kFanPolicyControl = 0x20808534;

// Sizes from the request tables of the driver, fields from how its own user-mode library reads them,
// each compared with the current layout. Where only some fields of a row are known, only those are kept.
constexpr Layout kLayouts[] = {
    // Voltage equations, INFO, CONTROL and SET: 2048 rows then, 8192 now.
    {0x2080A0B5, 0x7108, 0xE0408, 0x106, 14, 0x408, 0x70, 2048, 8192, {{0, 0, 0x104}}, equation_info},
    {kEquationGet, 0x40108, 0x100408, 0x108, 0x80, 0x408, 0x80, 2048, 8192, {{0, 0, 0x104}}, equation_control},
    {0x2080E0B7, 0x40108, 0x100408, 0x108, 0x80, 0x408, 0x80, 2048, 8192, {{0, 0, 0x104}}, equation_control, 0,
     kEquationGet, write_equation},
    // Voltage variables INFO: only which ones exist, and their types.
    {0x2080A0B1, 0xC760, 0xC364, 0x28, 200, 0x28, 196, 255, 255, {{0, 0, 0x28}}, prefix<1>},
    // Performance limits INFO and CONTROL.
    {0x2080A022, 0x3D10, 0x7A8C, 0x148, 0x3C, 0x288, 0x3C, 255, 512, {{0, 0, 0x24}}, prefix<0x3C>},
    {0x2080A024, 0xB37C, 0x16850, 0x30, 0xB4, 0x50, 0xB4, 255, 512, {{0, 0, 0x24}, {0x24, 0x44, 0x0C}}, prefix<0xB4>},
    // Feedback controllers INFO and CONTROL, and their policies' INFO.
    {0x2080A0C8, 0x598C, 0x6A0C, 0x0C, 0x2CC, 0x0C, 0x350, 32, 32, {{0, 0, 0x0C}}, prefix<1>},
    {0x2080E0CA, 0x488C, 0x588C, 0x0C, 0x244, 0x0C, 0x2C4, 32, 32, {{0, 0, 0x0C}}, prefix<1>},
    {0x2080A0CC, 0x224, 0x230, 0x24, 0x10, 0x30, 0x10, 32, 32, {{0, 0, 0x24}}, prefix<0x10>},
    // Clock domains: V/F policy CONTROL and SET, and INFO.
    {kClockVfGet, 0x7BC, 0x83C, 0x3C, 0x3C, 0x3C, 0x40, 32, 32, {{0, 0, 0x3C}}, prefix<0x3C>},
    {0x2080D01C, 0x7BC, 0x83C, 0x3C, 0x3C, 0x3C, 0x40, 32, 32, {{0, 0, 0x3C}}, prefix<0x3C>, 0, kClockVfGet,
     write_prefix<0x3C>},
    {0x20809019, 0x2A30, 0x3030, 0x30, 0x150, 0x30, 0x180, 32, 32, {{0, 0, 0x30}}, prefix<0x2A>},
    // Performance states INFO.
    {0x2080A0A7, 0x3A8C, 0x450C, 0x0C, 468, 0x0C, 552, 32, 32, {{0, 0, 0x0C}}, prefix<0x10>},
    // Voltage rails INFO.
    {0x2080B201, 0x88C, 0x98C, 0x0C, 68, 0x0C, 76, 32, 32, {{0, 0, 0x0C}}, prefix<68>},
    // Coolers INFO and CONTROL, fan policies INFO and CONTROL, and the routes between them.
    // The coolers' INFO has a layout between the two as well.
    {0x2080852E, 0x210, 0x598, 0x10, 0x20, 0x18, 0x58, 16, 16, {{0, 0, 8}, {8, 0x0C, 8}}, cooler_info},
    {0x2080852E, 0x254, 0x598, 0x14, 0x24, 0x18, 0x58, 16, 16, {{0, 0, 0x14}}, prefix<0x22>},
    {0x20808530, 0x390, 0x3D4, 0x10, 0x38, 0x14, 0x3C, 16, 16, {{0, 0, 8}, {8, 0x0C, 8}}, cooler_control, 8},
    {0x20808532, 0x150, 0x150, 0x10, 20, 0x10, 20, 16, 16, {{0, 0, 0x10}}, fan_policy_info, 0, 0, nullptr,
     kFanPolicyControl},
    {kFanPolicyControl, 0x5D0, 0x614, 0x10, 0x5C, 0x14, 0x60, 16, 16, {{0, 0, 8}, {8, 0x0C, 8}}, fan_policy_control, 8},
    {0x20808547, 0x108, 0x14C, 8, 16, 0x0C, 20, 16, 16, {{0, 0, 8}}, prefix<16>},
};

// The first one; only a GET without a partner has several.
const Layout* layout_of(std::uint32_t command) {
    for (const Layout& layout : kLayouts)
        if (layout.command == command) return &layout;
    return nullptr;
}

// ---- packets ----------------------------------------------------------------------------------------

std::uint32_t word(const std::uint8_t* packet, std::uint32_t index) {
    std::uint32_t value;
    std::memcpy(&value, packet + std::size_t{index} * 4, 4);
    return value;
}
void set_word(std::uint8_t* packet, std::uint32_t index, std::uint32_t value) {
    std::memcpy(packet + std::size_t{index} * 4, &value, 4);
}
bool has(const std::uint8_t* params, std::uint32_t row) { return params[kMaskAt + row / 8] >> (row % 8) & 1; }
std::uint32_t mask_bytes(std::uint32_t rows) { return (rows + 31) / 32 * 4; }

void set_header(std::uint8_t* packet, const std::uint8_t* source, std::uint32_t command, std::uint32_t params) {
    std::memcpy(packet, source, kHeaderBytes);
    set_word(packet, kPacketSize, kHeaderBytes + params);
    set_word(packet, kCommand, command);
    set_word(packet, kParamSize, params);
}
// The request in the older layout, or {} when it names rows that one does not have.
Bytes older_request(const Layout& layout, std::uint32_t command, const std::uint8_t* packet, bool mask_is_input) {
    Bytes out(kHeaderBytes + layout.older_size);
    set_header(out.data(), packet, command, layout.older_size);
    const std::uint8_t* params = packet + kHeaderBytes;
    if (mask_is_input)
        for (std::uint32_t row = layout.rows; row < layout.current_rows; ++row)
            if (has(params, row)) return {};
    for (const Span& span : layout.header)
        std::memcpy(out.data() + kHeaderBytes + span.older, params + span.current, span.bytes);
    if (layout.mask_copy)
        std::memcpy(out.data() + kHeaderBytes + layout.mask_copy, params + kMaskAt, mask_bytes(layout.rows));
    return out;
}
// The parameters of an older reply in the current layout. Rows that were neither asked for nor changed
// since `sent` stay as the caller has them.
void read_reply(const Layout& layout, const std::uint8_t* sent, const std::uint8_t* reply, std::uint8_t* current) {
    std::memset(current, 0, layout.first);
    for (const Span& span : layout.header) std::memcpy(current + span.current, reply + span.older, span.bytes);
    // The policies' INFO lists a policy per role; a role it did not have yet names none.
    if (layout.command == 0x2080A0CC) std::memset(current + 0x24, 0xFF, 0x0A);
    for (std::uint32_t row = 0; row < layout.rows; ++row) {
        const std::uint32_t at = layout.older_first + row * layout.older_stride;
        if (!has(reply, row) && std::memcmp(sent + at, reply + at, layout.older_stride) == 0) continue;
        std::uint8_t* out = current + layout.first + std::size_t{row} * layout.stride;
        std::memset(out, 0, layout.stride);
        layout.read(reply + at, out);
    }
}

// ---- requests ---------------------------------------------------------------------------------------

bool answered(const EscapeResult& result) { return result.outcome == EscapeOutcome::issued && result.ntstatus == 0; }
bool size_refused(const EscapeResult& result, const std::uint8_t* packet) {
    return answered(result) && (word(packet, kStatus) == 0x1F || word(packet, kStatus) == 0x3A);
}
bool accepted(const EscapeResult& result, const std::uint8_t* packet) {
    return answered(result) && word(packet, kStatus) == 0;
}
// The driver took the size, whatever it made of the request. A command it does not have (0x56) says nothing.
bool size_taken(const EscapeResult& result, const std::uint8_t* packet) {
    return answered(result) && !size_refused(result, packet) && word(packet, kStatus) != 0x56;
}
EscapeResult not_issued(const char* message, RmErrorKind kind) {
    EscapeResult out;
    out.why.kind = kind;
    out.why.message = message;
    return out;
}

// Gives the caller an older reply under its own packet's geometry; a changed geometry stays changed.
void return_reply(const Layout& layout, const Bytes& sent, const Bytes& reply, std::uint8_t* packet) {
    std::memcpy(packet, reply.data(), kHeaderBytes);
    set_word(packet, kPacketSize, word(reply.data(), kPacketSize) - layout.older_size + layout.current_size);
    set_word(packet, kParamSize, word(reply.data(), kParamSize) - layout.older_size + layout.current_size);
    if (word(reply.data(), kStatus) == 0)
        read_reply(layout, sent.data() + kHeaderBytes, reply.data() + kHeaderBytes, packet + kHeaderBytes);
}

struct Sender {
    Gpu& gpu;
    const EscapeFields& fields;
    const std::optional<LinkedAdapter>& linked;
    EscapeResult operator()(std::uint8_t* packet, std::uint32_t size) const {
        return escape_raw(gpu, packet, size, fields, linked);
    }
    EscapeResult operator()(Bytes& packet) const {
        return (*this)(packet.data(), static_cast<std::uint32_t>(packet.size()));
    }
};

// The older layout the driver last took for a command, 0 for the current one or none yet.
std::uint32_t taken_size(const Gpu& gpu, std::uint32_t command) {
    const auto known = gpu.rm_older_layouts.find(command);
    return known == gpu.rm_older_layouts.end() ? 0 : known->second;
}

EscapeResult get(Gpu& gpu, const Sender& send, std::uint32_t command, std::uint8_t* packet, std::uint32_t size) {
    const Bytes request(packet, packet + size);
    // An INFO's mask is a result, so what the caller left there names no rows.
    const bool mask_is_input = word(packet + kHeaderBytes, kMaskAt / 4) != 0xA5A5A5A5;
    // The size taken last time first, then the current one, then the others.
    std::vector<const Layout*> order{nullptr};
    for (const Layout& layout : kLayouts)
        if (layout.command == command)
            order.insert(layout.older_size == taken_size(gpu, command) ? order.begin() : order.end(), &layout);

    EscapeResult own;  // the answer to the caller's own size, which stands when every size is refused
    for (const Layout* layout : order) {
        if (!layout) {
            std::copy(request.begin(), request.end(), packet);
            own = send(packet, size);
            if (size_refused(own, packet)) continue;
            if (size_taken(own, packet)) gpu.rm_older_layouts[command] = 0;
            return own;
        }
        const Bytes older = older_request(*layout, command, request.data(), mask_is_input);
        if (older.empty()) continue;
        Bytes reply = older;
        const EscapeResult result = send(reply);
        if (size_refused(result, reply.data())) continue;
        if (!answered(result)) return result;
        if (size_taken(result, reply.data())) gpu.rm_older_layouts[command] = layout->older_size;
        return_reply(*layout, older, reply, packet);
        return result;
    }
    return own;
}

EscapeResult set(Gpu& gpu, const Sender& send, const Layout& layout, std::uint8_t* packet, std::uint32_t size) {
    if (!taken_size(gpu, layout.paired_get)) return send(packet, size);

    const Bytes request = older_request(layout, layout.paired_get, packet, true);
    if (request.empty())
        return not_issued("The driver's older request layout has no place for this change", RmErrorKind::unsupported);
    Bytes fresh = request;
    const EscapeResult read = send(fresh);
    if (!accepted(read, fresh.data()))
        return not_issued("The current settings could not be read before the change", RmErrorKind::transient);

    // The fresh settings with the caller's changes.
    const std::uint8_t* wanted = packet + kHeaderBytes;
    Bytes changed(kHeaderBytes + layout.older_size);
    set_header(changed.data(), packet, layout.command, layout.older_size);
    std::uint8_t* params = changed.data() + kHeaderBytes;
    std::memcpy(params, fresh.data() + kHeaderBytes, layout.older_size);
    for (const Span& span : layout.header) std::memcpy(params + span.older, wanted + span.current, span.bytes);
    for (std::uint32_t row = 0; row < layout.rows; ++row)
        if (has(wanted, row))
            layout.write(wanted + layout.first + std::size_t{row} * layout.stride,
                         params + layout.older_first + row * layout.older_stride);

    // Read back, it must be the caller's request and nothing less.
    Bytes check(wanted, wanted + layout.current_size);
    read_reply(layout, params, params, check.data());
    if (!std::equal(check.begin(), check.end(), wanted))
        return not_issued("The driver's older request layout cannot hold this change", RmErrorKind::unsupported);

    const Bytes sent = changed;
    const EscapeResult result = send(changed);
    if (!answered(result)) return result;
    return_reply(layout, sent, changed, packet);
    return result;
}

// Whether the driver has the older layout of a command whose size does not tell. `packet` and `reply` are
// that command's: the teller is asked for the rows the reply lists, every time, as it costs little.
bool older_by(Gpu& gpu, const Sender& send, const Layout& teller, const Bytes& packet, const std::uint8_t* reply) {
    Bytes probe(kHeaderBytes + teller.current_size);
    set_header(probe.data(), packet.data(), teller.command, teller.current_size);
    std::memcpy(probe.data() + kHeaderBytes + kMaskAt, reply + kHeaderBytes + kMaskAt, mask_bytes(teller.rows));
    get(gpu, send, teller.command, probe.data(), static_cast<std::uint32_t>(probe.size()));
    return taken_size(gpu, teller.command) != 0;
}

}  // namespace

std::optional<RmLayoutSizes> rm_older_layout(std::uint32_t command) {
    const Layout* layout = layout_of(command);
    if (!layout) return std::nullopt;
    return RmLayoutSizes{layout->older_size, layout->current_size};
}

EscapeResult escape_request(Gpu& gpu, void* data, std::uint32_t size, const EscapeFields& fields,
                            const std::optional<LinkedAdapter>& linked) {
    auto* packet = static_cast<std::uint8_t*>(data);
    const Sender send{gpu, fields, linked};
    const Layout* layout = size > kHeaderBytes ? layout_of(word(packet, kCommand)) : nullptr;
    if (!layout || size != kHeaderBytes + layout->current_size || word(packet, kParamSize) != layout->current_size)
        return send(packet, size);
    if (layout->paired_get) return set(gpu, send, *layout, packet, size);
    if (!layout->follows) return get(gpu, send, layout->command, packet, size);

    const Bytes sent(packet, packet + size);
    const EscapeResult result = send(packet, size);
    if (accepted(result, packet) && older_by(gpu, send, *layout_of(layout->follows), sent, packet)) {
        const Bytes reply(packet, packet + size);
        return_reply(*layout, sent, reply, packet);
    }
    return result;
}

}  // namespace druta::backend
