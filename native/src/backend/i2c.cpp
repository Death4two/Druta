// Druta - Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include "backend/i2c.h"
#include <array>
#include <cstring>
namespace druta::backend {
// https://docs.nvidia.com/nvapi/structNV__I2C__INFO__V3.html
// https://docs.nvidia.com/nvapi/group__i2capi.html
// The public NVIDIA NV_I2C_INFO_V3 definition uses MAKE_NVAPI_VERSION(type,3)
// and ordinary native packing. Public definition is evidence for layout, not
// evidence that the private Ex transport accepts 32-bit packets. Production
// Ex calls therefore refuse x86 until that separate protocol is established.
static_assert(offsetof(I2cInfoV3, reg) == (sizeof(void*) == 8 ? 16u : 12u), "NVAPI I2C reg pointer offset");
static_assert(offsetof(I2cInfoV3, data) == (sizeof(void*) == 8 ? 32u : 20u), "NVAPI I2C data pointer offset");
static_assert(offsetof(I2cInfoV3, port_set) == (sizeof(void*) == 8 ? 56u : 40u), "NVAPI I2C port flag offset");
static_assert(sizeof(I2cInfoV3) == (sizeof(void*) == 8 ? 64u : 44u), "NVAPI I2C V3 size");
bool i2c_forbidden_write(std::uint32_t reg) { return reg == 0x04 || (reg >= 0x11 && reg <= 0x18); }
I2cResult i2c_exchange(I2cExFn fn, void* handle, std::uint32_t port, std::uint32_t address,
                       std::uint32_t reg, std::uint32_t width, std::uint32_t value, bool write) {
    I2cResult out{};
    if (!fn || !handle || port > 255 || address > 127 || reg > 255 || width < 1 || width > 4 ||
        (write && (i2c_forbidden_write(reg) || (width < 4 && (value >> (width * 8)) != 0)))) return out;
    std::uint8_t command = static_cast<std::uint8_t>(reg);
    std::array<std::uint8_t, 4> bytes{};
    for (std::uint32_t i = 0; i < width; ++i) bytes[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xffu);
    const auto original = bytes;
    I2cInfoV3 packet{}; packet.version = static_cast<std::uint32_t>(sizeof(packet)) | (3u << 16);
    packet.address = static_cast<std::uint8_t>(address << 1); packet.reg = &command; packet.reg_size = 1;
    packet.data = bytes.data(); packet.data_size = width; packet.speed = 0xffffu;
    packet.port = static_cast<std::uint8_t>(port); packet.port_set = 1;
    const I2cInfoV3 expected = packet;
    std::uint32_t extra[2]{};
    out.status = fn(handle, &packet, extra);
    out.geometry_ok = packet.version == expected.version && packet.display_mask == expected.display_mask &&
        packet.is_ddc_port == expected.is_ddc_port && packet.address == expected.address && packet.reg == expected.reg &&
        packet.reg_size == expected.reg_size && packet.data == expected.data && packet.data_size == expected.data_size &&
        packet.speed == expected.speed && packet.speed_khz == expected.speed_khz && packet.port == expected.port &&
        packet.port_set == expected.port_set && command == reg && (!write || bytes == original);
    if (!write) for (std::uint32_t i = width; i < 4; ++i) if (bytes[i] != 0) out.geometry_ok = false;
    if (out.status == 0 && out.geometry_ok) for (std::uint32_t i = 0; i < width; ++i) out.value |= std::uint32_t(bytes[i]) << (8 * i);
    return out;
}
bool i2c_controller_payload(std::uint32_t family, std::uint32_t reg, const std::uint8_t* d, std::uint32_t n) {
    if (!d) return false;
    switch (family) {
    case 1: return reg >= 1 && reg <= 3 && n == 1;
    case 2: return (reg == 0x21 && n == 2) || ((reg == 0xd2 || reg == 0xd3) && n == 1);
    case 3: return (reg == 0x0a || reg == 0x0b || reg == 0x0c || reg == 0x2a) && n == 1;
    case 4:
        if (reg == 0xb2) return n == 5 && d[0] == 4 && d[1] == 0xc6 && d[2] == 0xeb && d[3] == 0xea && d[4] == 0x15;
        if (reg == 0x11) return n == 2 && d[0] == 1 && d[1] <= 15;
        if (reg == 0x12 || reg == 0x1e) return n == 2 && d[0] == 1 && d[1] <= 1;
        if (reg == 0x13 || reg == 0x1f) return n == 2 && d[0] == 1 && d[1] >= 3 && d[1] <= 10;
        if ((reg == 0x10 || reg == 0x18) && n == 4 && d[0] == 3) {
            if (reg == 0x10 && d[1] == 0 && !d[2] && !d[3]) return true;
            const unsigned mv = (unsigned(d[2]) | (unsigned(d[3]) << 8)) * 5;
            return d[1] == 1 && (reg == 0x10 ? mv >= 750 && mv <= 1600 : mv >= 1250 && mv <= 1450);
        }
        return false;
    case 5: return (reg == 0x23 || reg == 0x21 || reg == 0xe1) && n == 2;
    default: return false;
    }
}
bool i2c_board_payload(std::uint32_t family, std::uint32_t address, std::uint32_t reg, const std::uint8_t* d, std::uint32_t n) {
    if (!d) return false;
    // CHL8318 override: 0x20 0x00 hands the rail back to the GPU, otherwise nine VID bits under the enable flags.
    const auto chl8318 = [&](std::uint8_t flags) {
        return address == 0x46 && reg == 0xd2 && n == 2 && ((d[0] == 0x20 && d[1] == 0) || (d[0] & 0xfe) == flags);
    };
    const auto mps = [&](bool limit) { return n == 2 && (reg == 0x21 || reg == 0xe1 || (limit && (reg == 0x24 || reg == 0x2a))); };
    switch (family) {
    case 6: // MP29816 boards: the MP2988 beside it. The MP29816 itself is written through its pages.
        return address == 0x22 && ((reg == 0x41 && n == 2) || (reg == 0x43 && n == 1));
    case 7: // EVGA Classified and K|NGP|N, Fermi to Maxwell
        if (address == 0x08) return (reg == 0x79 || reg == 0x7a) && n == 1;
        if (address == 0x0a) return (reg == 0x8d || reg == 0x6a) && n == 1;
        if (address >= 0x31 && address <= 0x33) return reg == 0x01 && (n == 2 || (address == 0x31 && n == 1));
        return chl8318(0x30);
    case 8: // Galax and KFA2 HOF, Kepler to Ampere
        if (address == 0x08) return (reg == 0x2b || reg == 0x6e || reg == 0x6f || reg == 0x73 || reg == 0x7a || reg == 0x7d) && n == 1;
        if (address == 0x30) return reg == 0x01 && n == 1;
        if (address == 0x21 || address == 0x27) return mps(true);
        return chl8318(0x30);
    case 9: // CHL8318 with the MSI Lightning memory and auxiliary chips
        if (address == 0x08) return (reg == 0x62 || reg == 0x64) && n == 1;
        if (address == 0x30) return (reg == 0x01 || reg == 0x02) && n == 1;
        return chl8318(0x38);
    case 10: // Volterra VT1165: these are its four setpoints, not the PMBus nonvolatile commands
        return address == 0x70 && reg >= 0x15 && reg <= 0x18 && n == 1 && d[0] <= 0x7f;
    case 11: // EVGA K|NGP|N RTX 2080 Ti
        return (address == 0x20 && mps(true)) || (address == 0x22 && mps(false));
    case 12: // ASUS ROG monitor chip, uP9505, IR35217; uP6208 and the memory's offset chip of the MATRIX GTX 285
        return n == 1 && ((address == 0x2c && reg >= 0x3b && reg <= 0x3e) || (address == 0x44 && reg == 0x0c) ||
            (address == 0x46 && reg >= 0x04 && reg <= 0x07) || (address == 0x30 && (reg == 0xe1 || reg == 0x02)));
    default: return false;
    }
}
I2cResult i2c_exchange_index(I2cExFn write, I2cExFn read, void* handle, std::uint32_t port, std::uint32_t address,
    std::uint32_t index, std::uint8_t& value) {
    I2cResult out{};
    if (!write || !read || !handle || port > 255 || address > 127 || index > 255) return out;
    // The untouched buffer is challenged as in i2c_exchange_bytes. Selecting an index changes no setting,
    // so it is sent again with the second challenge.
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        std::uint8_t select[2]{static_cast<std::uint8_t>(index), 0};
        out = i2c_exchange_bytes(write, handle, port, address, 0xd1, select, 2, true);
        if (!out.geometry_ok || out.status != 0) return out;
        const std::uint8_t seed = attempt ? 0x5a : 0xa5; std::uint8_t byte = seed;
        I2cInfoV3 packet{}; packet.version = static_cast<std::uint32_t>(sizeof(packet)) | (3u << 16);
        packet.address = static_cast<std::uint8_t>(address << 1); packet.data = &byte; packet.data_size = 1;
        packet.speed = 0xffffu; packet.port = static_cast<std::uint8_t>(port); packet.port_set = 1;
        const auto expected = packet; std::uint32_t extra[2]{};
        out.status = read(handle, &packet, extra);
        out.geometry_ok = packet.version == expected.version && packet.display_mask == expected.display_mask && packet.is_ddc_port == expected.is_ddc_port &&
            packet.address == expected.address && !packet.reg && !packet.reg_size && packet.data == expected.data && packet.data_size == 1 &&
            packet.speed == expected.speed && packet.speed_khz == expected.speed_khz && packet.port == expected.port && packet.port_set == expected.port_set;
        if (!out.geometry_ok || out.status != 0) return out;
        if (byte != seed) { value = byte; return out; }
    }
    out.status = -1;
    return out;
}
I2cResult i2c_exchange_bytes(I2cExFn fn, void* handle, std::uint32_t port, std::uint32_t address,
    std::uint32_t reg, std::uint8_t* data, std::uint32_t count, bool write, bool indexed, bool check_extra, bool ddc) {
    I2cResult out{};
    if (!fn || !handle || !data || port > 255 || address > 127 || reg > 255 || count < 1 || count > 32 || (indexed && (!write || count != 1)) || (ddc && port > 2)) return out;
    // A successful status is not proof that the driver filled the read buffer.
    // Challenge an untouched A5 response once with 5A; a genuine A5 payload
    // then differs from the second seed. Never repeat any write-direction or
    // indexed-prefix operation, even when its dispatch status is uncertain.
    for (unsigned attempt = 0; attempt < (write ? 1u : 2u); ++attempt) {
        std::array<std::uint8_t, 2> prefix{{static_cast<std::uint8_t>(reg), indexed ? data[0] : std::uint8_t(0)}};
        const auto expected_prefix = prefix;
        std::array<std::uint8_t, 32> bytes{};
        if (write) std::memcpy(bytes.data(), data, count);
        else std::memset(bytes.data(), attempt ? 0x5a : 0xa5, count);
        if (indexed) bytes[0] = data[0] ^ 0xff;
        const auto original = bytes;
        I2cInfoV3 packet{}; packet.version = static_cast<std::uint32_t>(sizeof(packet)) | (3u << 16);
        packet.address = static_cast<std::uint8_t>(address << 1); packet.reg = prefix.data(); packet.reg_size = indexed ? 2 : 1;
        packet.data = bytes.data(); packet.data_size = count; packet.speed = 0xffffu;
        if (ddc) { packet.is_ddc_port = 1; packet.display_mask = 1u << port; }
        else { packet.port = static_cast<std::uint8_t>(port); packet.port_set = 1; }
        const auto expected = packet; std::uint32_t extra[2]{};
        out.status = fn(handle, &packet, extra);
        out.geometry_ok = packet.version == expected.version && packet.display_mask == expected.display_mask && packet.is_ddc_port == expected.is_ddc_port &&
            packet.address == expected.address && packet.reg == expected.reg && packet.reg_size == expected.reg_size && packet.data == expected.data &&
            packet.data_size == expected.data_size && packet.speed == expected.speed && packet.speed_khz == expected.speed_khz &&
            packet.port == expected.port && packet.port_set == expected.port_set && prefix == expected_prefix &&
            (!(indexed || check_extra) || (extra[0] == 0 && extra[1] == 0));
        if (write && !indexed && bytes != original) out.geometry_ok = false;
        if (indexed && bytes[0] != data[0]) out.geometry_ok = false;
        for (std::uint32_t i = count; i < bytes.size(); ++i) if (bytes[i] != original[i]) out.geometry_ok = false;
        if (!write && out.status == 0 && out.geometry_ok) {
            if (std::memcmp(bytes.data(), original.data(), count) == 0) {
                if (!attempt) continue;
                // Valid geometry but no returned data is a retryable read
                // failure, not an unsupported controller or packet layout.
                out.status = -1;
            } else std::memcpy(data, bytes.data(), count);
        }
        return out;
    }
    return out;
}
I2cWriteResult i2c_write_checked(I2cExFn write, I2cExFn read, void* handle, std::uint32_t port, std::uint32_t address,
    std::uint32_t reg, const std::uint8_t* data, std::uint32_t count) {
    I2cWriteResult out{};
    std::array<std::uint8_t, 32> before{}, now{};
    if (!write || !read || !data || count < 1 || count > 32 || i2c_forbidden_write(reg)) return out;
    const auto holds = [&](std::array<std::uint8_t, 32>& bytes) {
        for (int i = 0; i < 3; ++i) {
            const auto r = i2c_exchange_bytes(read, handle, port, address, reg, bytes.data(), count, false);
            if (r.geometry_ok && r.status == 0) return true;
        }
        return false;
    };
    if (!holds(before)) return out;
    if (std::memcmp(before.data(), data, count) == 0) { out.status = 0; return out; }
    // The second form names the port as a display port. It is only sent after the driver refused the first one and the
    // register still shows its old value.
    for (const bool ddc : {false, true}) {
        if (ddc && port > 2) break;
        auto bytes = now; std::memcpy(bytes.data(), data, count);
        const auto sent = i2c_exchange_bytes(write, handle, port, address, reg, bytes.data(), count, true, false, false, ddc);
        if (!sent.geometry_ok) { out.geometry_ok = out.unchanged = false; return out; }
        if (!holds(now)) { out.status = sent.status ? sent.status : -1; out.unchanged = false; return out; }
        if (std::memcmp(now.data(), data, count) == 0) { out.status = 0; out.unchanged = false; return out; }
        out.status = sent.status ? sent.status : 1;
        if (std::memcmp(now.data(), before.data(), count) != 0) { out.unchanged = false; return out; }
        if (!sent.status) return out;
    }
    return out;
}
}
