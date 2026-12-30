// Druta - Copyright (C) 2026 Thermetery Technology Co Limited
// SPDX-License-Identifier: GPL-3.0-or-later
#include <drutacore/drutacore.h>
#include "backend/i2c.h"
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <initializer_list>
using druta::backend::I2cInfoV3;
namespace {
int checks = 0, failures = 0, calls = 0, mode = 0; unsigned bus = 2, device = 3, subsystem = 0x12345678, expected_reg = 0x21, expected_width = 2, expected_value = 0x1234; bool reading = true;
void* gpu_handle = reinterpret_cast<void*>(0x1234);
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)
int DC_CALL init() { return 0; }
int DC_CALL enumerate(void** out, unsigned* count) { out[0] = gpu_handle; *count = 1; return 0; }
int DC_CALL pci(void*, unsigned* id, unsigned* sub, unsigned* rev, unsigned* ext) { *id = 0x567810de; *sub = subsystem; *rev = *ext = 0; return 0; }
int DC_CALL get_bus(void*, unsigned* out) { *out = bus; return 0; }
int DC_CALL get_device(void*, unsigned* out) { *out = device; return 0; }
int DC_CALL transfer(void* selected, I2cInfoV3* p, std::uint32_t* extra) {
    ++calls; CHECK(selected == gpu_handle && p->version == 0x30040 && p->display_mask == 0 && !p->is_ddc_port);
    CHECK(p->address == 0x40 && p->reg && *p->reg == expected_reg && p->reg_size == 1 && p->data && p->data_size == expected_width);
    CHECK(p->speed == 0xffff && !p->speed_khz && p->port == 3 && p->port_set == 1 && extra[0] == 0 && extra[1] == 0);
    if (!reading) for (unsigned i = 0; i < expected_width; ++i) CHECK(p->data[i] == ((expected_value >> (8 * i)) & 255));
    if (mode == 1) p->data_size = expected_width - 1;
    else if (mode == 2) ++*p->reg;
    else if (mode == 3) p->data[0] ^= 1;
    else if (mode == 4) ++bus;
    else if (mode == 5) return -5;
    else if (reading) { const uint8_t source[4] = {0x34, 0x12, 0x56, 0x78}; for (unsigned i = 0; i < expected_width; ++i) p->data[i] = source[i % 4]; }
    return 0;
}
int indexed_transfer(void* selected, I2cInfoV3* p, std::uint32_t* extra) {
    CHECK(selected == gpu_handle && p->reg_size == 2 && p->reg[0] == 0x0a && p->reg[1] == 0x5a);
    CHECK(p->data_size == 1 && p->data[0] == 0xa5 && extra[0] == 0 && extra[1] == 0);
    if (mode == 1) p->reg[1] ^= 1;
    if (mode == 2) extra[0] = 1;
    p->data[0]=0x5a; return 0;
}
int challenge_mode=0, challenge_calls=0;
int index_sent = -1, index_value = 0, index_calls = 0;
int DC_CALL index_write(void*, I2cInfoV3* p, std::uint32_t*) {
    index_sent = *p->reg == 0xd1 && p->reg_size == 1 && p->data_size == 2 && p->data[1] == 0 && p->address == 0x8c ? p->data[0] : -1; return 0;
}
int DC_CALL index_read(void*, I2cInfoV3* p, std::uint32_t*) {
    ++index_calls; CHECK(!p->reg && !p->reg_size && p->data_size == 1 && p->address == 0x8c && p->port == 1);
    if (index_value >= 0) *p->data = static_cast<std::uint8_t>(index_value); return 0;
}
int DC_CALL challenge_transfer(void* selected, I2cInfoV3* p, std::uint32_t* extra) {
    ++challenge_calls;
    CHECK(selected==gpu_handle && p->reg_size==1 && p->data_size==2);
    const uint8_t seed=challenge_calls==1?0xa5:0x5a;
    CHECK(p->data[0]==seed && p->data[1]==seed);
    if(challenge_mode==1) { p->data[0]=p->data[1]=0xa5; }
    else if(challenge_mode==2) { p->data[0]=p->data[1]=0x5a; }
    else if(challenge_mode==3) { p->data[0]=p->data[1]=0; extra[0]=0x1234; extra[1]=0x5678; }
    else if(challenge_mode==4) return -5;
    else if(challenge_mode==5) --p->data_size;
    return 0;
}
// An MP29816 with two pages, and a driver that may refuse one or both packet forms.
struct Paged {
    uint8_t page = 0, id = 2; uint16_t offset[2]{0xa500, 0xb600}, vout[2]{200, 270};
    bool refuse_port = false, refuse_display = false, keep = false; int writes = 0, refused = 0, display_form = 0;
} paged;
bool paged_mode = false;
int DC_CALL paged_transfer(I2cInfoV3* p, bool write) {
    const unsigned port = p->port_set ? p->port : p->display_mask == 2 && p->is_ddc_port ? 1 : 99;
    if (port != 1 || p->address != 0x4c || p->reg_size != 1) return -1;
    if (write) {
        ++paged.writes; paged.display_form += !p->port_set;
        if (p->port_set ? paged.refuse_port : paged.refuse_display) { ++paged.refused; return -1; }
        if (*p->reg == 0 && p->data_size == 1) paged.page = p->data[0];
        else if (*p->reg == 0x22 && p->data_size == 2) { if (!paged.keep) paged.offset[paged.page] = uint16_t(p->data[0] | p->data[1] << 8); }
        else CHECK(false);
        return 0;
    }
    const auto word = [&](uint16_t v) { p->data[0] = uint8_t(v); if (p->data_size > 1) p->data[1] = uint8_t(v >> 8); return 0; };
    switch (*p->reg) {
    case 0xad: { const uint8_t bytes[]{4, 0x16, 0xa8, paged.id, 0}; std::memcpy(p->data, bytes, p->data_size); return 0; }
    case 0x00: p->data[0] = paged.page; return 0;
    case 0x22: return word(paged.offset[paged.page]);
    case 0x8b: return word(paged.vout[paged.page]);
    default: return -1;
    }
}
int DC_CALL paged_read(void*, I2cInfoV3* p, std::uint32_t*) { return paged_transfer(p, false); }
int DC_CALL paged_write(void*, I2cInfoV3* p, std::uint32_t*) { return paged_transfer(p, true); }
void* DC_CALL query(unsigned id) {
    switch (id) {
    case 0x0150E828u: return reinterpret_cast<void*>(init);
    case 0xE5AC921Fu: return reinterpret_cast<void*>(enumerate);
    case 0x2DDFB66Eu: return reinterpret_cast<void*>(pci);
    case 0x1BE0B8E5u: return reinterpret_cast<void*>(get_bus);
    case 0x2A0A350Fu: return reinterpret_cast<void*>(get_device);
    case 0x4D7B0709u: if (paged_mode) return reinterpret_cast<void*>(paged_read); return mode == 6 ? nullptr : reinterpret_cast<void*>(transfer);
    case 0x283AC65Au: if (paged_mode) return reinterpret_cast<void*>(paged_write); return mode == 6 ? nullptr : reinterpret_cast<void*>(transfer);
    default: return nullptr;
    }
}
void* DC_CALL resolve(void*, const char* library, const char* name) {
    if (std::strcmp(library, "nvapi") != 0) return nullptr;
    if (!*name) return reinterpret_cast<void*>(1);
    return std::strcmp(name, "nvapi_QueryInterface") == 0 ? reinterpret_cast<void*>(query) : nullptr;
}
}
int main() {
    dc_set_export_resolver(resolve, nullptr); dc_gpu* gpu = nullptr;
    CHECK(dc_gpu_open("0000:02:03.0", &gpu) == DC_OK && gpu);
    dc_error error{}; error.size = sizeof(error); uint32_t value = 0xdeadbeef;
    if constexpr (sizeof(void*) == 8) {
        CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 2, &value, &error) == DC_OK && value == 0x1234 && calls == 1);
        reading = false; CHECK(dc_i2c_write(gpu, 3, 0x20, 0x21, 2, 0x1234, &error) == DC_OK && calls == 2);
        expected_reg = 0xe1; CHECK(dc_i2c_write(gpu, 3, 0x20, 0xe1, 2, 0x1234, &error) == DC_OK); expected_reg = 0x21;
        reading = true; expected_width = 1; CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 1, &value, &error) == DC_OK && value == 0x34);
        expected_width = 3; CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 3, &value, &error) == DC_OK && value == 0x561234);
        expected_width = 4; CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 4, &value, &error) == DC_OK && value == 0x78561234); expected_width = 2;
        uint8_t block[32]{}; expected_width=32;
        CHECK(dc_i2c_read_bytes(gpu,3,0x20,0x21,block,32,&error)==DC_OK && block[0]==0x34 && block[31]==0x78);
        mode=1; block[0]=0xa5; CHECK(dc_i2c_read_bytes(gpu,3,0x20,0x21,block,32,&error)==DC_E_FAILED && block[0]==0xa5);
        mode=0; expected_width=2; reading=false;
        const uint8_t pair[]{0x34,0x12}; expected_reg=0x23;
        CHECK(dc_i2c_controller_write(gpu,5,3,0x20,0x23,pair,2,&error)==DC_OK);
        const int typed_before=calls;
        CHECK(dc_i2c_controller_write(gpu,6,3,0x20,0x22,pair,2,&error)==DC_E_ARGUMENT && calls==typed_before);
        CHECK(dc_i2c_controller_write(gpu,6,3,0x20,0x22,pair,1,&error)==DC_E_ARGUMENT && calls==typed_before);
        CHECK(dc_i2c_read_bytes(gpu,3,0x20,0x21,block,33,&error)==DC_E_ARGUMENT && calls==typed_before);
        expected_reg=0x21; reading=true;
        const int before = calls;
        for (uint32_t reg : {4u, 0x11u, 0x12u, 0x13u, 0x14u, 0x15u, 0x16u, 0x17u, 0x18u}) CHECK(dc_i2c_write(gpu, 3, 0x20, reg, 2, 0, &error) != DC_OK && calls == before);
        CHECK(dc_i2c_write(gpu, 3, 0x20, 0x21, 1, 256, &error) == DC_E_ARGUMENT && calls == before);
        CHECK(dc_i2c_read(gpu, 256, 0x20, 0x21, 2, &value, &error) == DC_E_ARGUMENT && calls == before);
        CHECK(dc_i2c_read(gpu, 3, 128, 0x21, 2, &value, &error) == DC_E_ARGUMENT && calls == before);
        CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 0, &value, &error) == DC_E_ARGUMENT && calls == before);
        value = 0xdeadbeef; mode = 1; CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 2, &value, &error) == DC_E_FAILED && value == 0xdeadbeef && error.kind == DC_ERR_MALFORMED);
        mode = 2; CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 2, &value, &error) == DC_E_FAILED && error.kind == DC_ERR_MALFORMED);
        reading = false; mode = 3; CHECK(dc_i2c_write(gpu, 3, 0x20, 0x21, 2, 0x1234, &error) == DC_E_FAILED && error.kind == DC_ERR_MALFORMED);
        mode = 4; CHECK(dc_i2c_write(gpu, 3, 0x20, 0x21, 2, 0x1234, &error) == DC_E_FAILED && error.kind == DC_ERR_IDENTITY); bus = 2;
        reading = true; mode = 5; CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 2, &value, &error) == DC_E_FAILED && error.kind == DC_ERR_TRANSIENT);
        mode = 6; const int absent = calls; CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 2, &value, &error) == DC_E_UNAVAILABLE && calls == absent);
        mode = 0; device = 4; CHECK(dc_i2c_write(gpu, 3, 0x20, 0x21, 2, 0x1234, &error) == DC_E_UNAVAILABLE && calls == absent); device = 3;
        subsystem++; CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 2, &value, &error) == DC_E_UNAVAILABLE && calls == absent); subsystem--;
    } else CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 2, &value, &error) == DC_E_UNAVAILABLE && calls == 0);
    // Read-only output challenges distinguish an untouched successful call
    // from a genuine all-A5 response without retrying writes or malformed I/O.
    uint8_t challenge[2]{0xcc,0xdd};
    challenge_mode=0; challenge_calls=0;
    auto challenged=druta::backend::i2c_exchange_bytes(challenge_transfer,gpu_handle,3,0x20,0x21,challenge,2,false);
    CHECK(challenged.geometry_ok && challenged.status!=0 && challenge_calls==2 && challenge[0]==0xcc && challenge[1]==0xdd);
    challenge_mode=0; challenge_calls=0; challenge[0]=challenge[1]=0xa5;
    challenged=druta::backend::i2c_exchange_bytes(challenge_transfer,gpu_handle,3,0x20,0x21,challenge,2,true);
    CHECK(challenged.geometry_ok && challenged.status==0 && challenge_calls==1 && challenge[0]==0xa5 && challenge[1]==0xa5);
    challenge_mode=1; challenge_calls=0;
    challenged=druta::backend::i2c_exchange_bytes(challenge_transfer,gpu_handle,3,0x20,0x21,challenge,2,false);
    CHECK(challenged.geometry_ok && challenged.status==0 && challenge_calls==2 && challenge[0]==0xa5 && challenge[1]==0xa5);
    challenge_mode=2; challenge_calls=0;
    challenged=druta::backend::i2c_exchange_bytes(challenge_transfer,gpu_handle,3,0x20,0x21,challenge,2,false);
    CHECK(challenged.geometry_ok && challenged.status==0 && challenge_calls==1 && challenge[0]==0x5a && challenge[1]==0x5a);
    challenge_mode=3; challenge_calls=0;
    challenged=druta::backend::i2c_exchange_bytes(challenge_transfer,gpu_handle,3,0x20,0x21,challenge,2,false);
    CHECK(challenged.geometry_ok && challenged.status==0 && challenge_calls==1 && challenge[0]==0 && challenge[1]==0);
    challenge_mode=4; challenge_calls=0; challenge[0]=0xcc; challenge[1]=0xdd;
    challenged=druta::backend::i2c_exchange_bytes(challenge_transfer,gpu_handle,3,0x20,0x21,challenge,2,false);
    CHECK(challenged.geometry_ok && challenged.status==-5 && challenge_calls==1 && challenge[0]==0xcc && challenge[1]==0xdd);
    challenge_mode=5; challenge_calls=0;
    challenged=druta::backend::i2c_exchange_bytes(challenge_transfer,gpu_handle,3,0x20,0x21,challenge,2,false);
    CHECK(!challenged.geometry_ok && challenge_calls==1 && challenge[0]==0xcc && challenge[1]==0xdd);
    uint8_t indexed_byte=0x5a;
    mode=0; CHECK(druta::backend::i2c_exchange_bytes(indexed_transfer,gpu_handle,3,0x20,0x0a,&indexed_byte,1,true,true).geometry_ok);
    mode=1; CHECK(!druta::backend::i2c_exchange_bytes(indexed_transfer,gpu_handle,3,0x20,0x0a,&indexed_byte,1,true,true).geometry_ok);
    mode=2; CHECK(!druta::backend::i2c_exchange_bytes(indexed_transfer,gpu_handle,3,0x20,0x0a,&indexed_byte,1,true,true).geometry_ok);
    mode=0;
    const uint8_t gate[]{4,0xc6,0xeb,0xea,0x15}, badgate[]{4,0xc6,0xeb,0xea,0};
    CHECK(druta::backend::i2c_controller_payload(4,0xb2,gate,5));
    CHECK(!druta::backend::i2c_controller_payload(4,0xb2,badgate,5));
    const uint8_t setting[]{1,1};
    CHECK(druta::backend::i2c_controller_payload(4,0x12,setting,2));
    CHECK(!druta::backend::i2c_controller_payload(4,0x14,setting,2));
    for (unsigned family=1;family<=5;++family) CHECK(!druta::backend::i2c_controller_payload(family,4,setting,2));
    // Board layouts: permitted writes depend on the chip address as well.
    using druta::backend::i2c_board_payload;
    const uint8_t on[]{0x31,0x20}, off[]{0x20,0}, bad[]{0x28,0x20}, one[]{0x10}, high[]{0x80};
    CHECK(i2c_board_payload(7,0x46,0xd2,on,2) && i2c_board_payload(7,0x46,0xd2,off,2) && !i2c_board_payload(7,0x46,0xd2,bad,2));
    CHECK(!i2c_board_payload(7,0x47,0xd2,on,2) && !i2c_board_payload(7,0x46,0xd1,on,2) && !i2c_board_payload(9,0x46,0xd2,on,2));
    CHECK(i2c_board_payload(10,0x70,0x15,one,1) && !i2c_board_payload(10,0x70,0x15,high,1) && !i2c_board_payload(10,0x20,0x15,one,1) && !i2c_board_payload(10,0x70,0x19,one,1));
    CHECK(i2c_board_payload(11,0x20,0x24,on,2) && !i2c_board_payload(11,0x22,0x24,on,2) && !i2c_board_payload(12,0x2c,0x49,one,1) && !i2c_board_payload(12,0x2c,0x3f,one,1));
    CHECK(i2c_board_payload(12,0x46,0x04,one,1) && i2c_board_payload(12,0x46,0x07,one,1) && i2c_board_payload(12,0x30,0x02,one,1) &&
          !i2c_board_payload(12,0x46,0x03,one,1) && !i2c_board_payload(12,0x46,0x08,one,1) && !i2c_board_payload(12,0x46,0x04,on,2) && !i2c_board_payload(12,0x30,0x01,one,1));
    CHECK(i2c_board_payload(6,0x22,0x41,on,2) && i2c_board_payload(6,0x22,0x43,one,1) && !i2c_board_payload(6,0x26,0x41,on,2) && !i2c_board_payload(6,0x22,0x5c,on,2) && !i2c_board_payload(6,0x22,0x00,one,1));
    for (unsigned family=6;family<=12;++family) for (unsigned address=0;address<128;++address) {
        CHECK(!i2c_board_payload(family,address,0x04,on,2) && !i2c_board_payload(family,address,0x11,one,1) && !i2c_board_payload(family,address,0x18,on,2));
        CHECK(!druta::backend::i2c_controller_payload(family,0x21,on,2));
    }
    // CHL8318 register read: the index is selected first, then a byte is read without a register address.
    index_sent = -1; index_value = 0x6f; index_calls = 0; uint8_t indexed = 0;
    auto by_index = druta::backend::i2c_exchange_index(index_write, index_read, gpu_handle, 1, 0x46, 0x38, indexed);
    CHECK(by_index.geometry_ok && by_index.status == 0 && indexed == 0x6f && index_sent == 0x38 && index_calls == 1);
    index_value = 0xa5; index_calls = 0; by_index = druta::backend::i2c_exchange_index(index_write, index_read, gpu_handle, 1, 0x46, 0x69, indexed);
    CHECK(by_index.geometry_ok && by_index.status == 0 && indexed == 0xa5 && index_calls == 2);
    index_value = -1; index_calls = 0; by_index = druta::backend::i2c_exchange_index(index_write, index_read, gpu_handle, 1, 0x46, 0x69, indexed);
    CHECK(by_index.status != 0 && indexed == 0xa5 && index_calls == 2);
    CHECK(dc_i2c_indexed_read(gpu, 1, 0x20, 0x38, &indexed, &error) == DC_E_ARGUMENT);
    if constexpr (sizeof(void*) == 8) { // Pages of an MP29816.
        const auto close_and_open = [&] { dc_gpu_close(gpu); gpu = nullptr; CHECK(dc_gpu_open("0000:02:03.0", &gpu) == DC_OK && gpu); };
        paged_mode = true; mode = 0; close_and_open();
        const auto fetch = [&](uint32_t page, uint32_t reg, bool select) { uint8_t b[2]{0xee, 0xee}; const auto r = dc_i2c_paged_read(gpu, 1, 0x26, page, reg, b, 2, select, &error); return r == DC_OK ? b[0] | b[1] << 8 : -1; };
        const auto store = [&](uint32_t page, uint16_t v) { const uint8_t b[]{uint8_t(v), uint8_t(v >> 8)}; return dc_i2c_paged_write(gpu, 1, 0x26, page, 0x22, b, 2, &error); };
        CHECK(fetch(0, 0x8b, false) == 200 && paged.writes == 0);
        CHECK(fetch(1, 0x8b, false) < 0 && paged.writes == 0); // the other page takes a write, which needs permission
        CHECK(fetch(1, 0x8b, true) == 270 && paged.page == 0 && paged.writes == 2);
        paged.page = 1; CHECK(fetch(0, 0x22, true) == 0xa500 && paged.page == 1); paged.page = 0;
        CHECK(store(1, 0xb602) == DC_OK && paged.offset[1] == 0xb602 && paged.offset[0] == 0xa500 && paged.page == 0 && paged.display_form == 0);
        paged.writes = 0; CHECK(store(0, 0xa500) == DC_OK && paged.writes == 0); // nothing to do
        // The driver refuses the usual packet: the display-port form does the same work.
        paged.refuse_port = true; CHECK(store(0, 0xa503) == DC_OK && paged.offset[0] == 0xa503 && paged.display_form == 1);
        CHECK(store(1, 0xb603) == DC_OK && paged.offset[1] == 0xb603 && paged.page == 0);
        // Both refused: the message says so and nothing moved.
        paged.refuse_display = true; paged.writes = 0; CHECK(store(0, 0xa504) == DC_E_FAILED && paged.offset[0] == 0xa503 && paged.writes == 2 && std::strstr(error.message, "refused"));
        CHECK(store(1, 0xb604) == DC_E_FAILED && paged.offset[1] == 0xb603 && paged.page == 0);
        // Taken but not kept: not sent in another form.
        paged.refuse_port = paged.refuse_display = false; paged.keep = true; paged.writes = 0;
        CHECK(store(0, 0xa504) == DC_E_FAILED && paged.writes == 1 && std::strstr(error.message, "kept its old value")); paged.keep = false;
        // Another chip, another register and another page get nothing.
        paged.id = 3; paged.writes = 0; CHECK(store(0, 0xa504) == DC_E_UNAVAILABLE && fetch(1, 0x8b, true) < 0 && paged.writes == 0); paged.id = 2;
        const uint8_t two[]{0, 0}; CHECK(dc_i2c_paged_write(gpu, 1, 0x26, 0, 0x21, two, 2, &error) == DC_E_ARGUMENT && dc_i2c_paged_write(gpu, 1, 0x26, 2, 0x22, two, 2, &error) == DC_E_ARGUMENT && paged.writes == 0);
        paged_mode = false;
    }
    dc_gpu_close(gpu);
    if constexpr (sizeof(void*) == 8) { bus = 11; device = 7; subsystem = 0xaabbccddu; gpu_handle = reinterpret_cast<void*>(0x9876); gpu = nullptr; mode = 0; reading = true; CHECK(dc_gpu_open("0000:0b:07.0", &gpu) == DC_OK && gpu); value = 0; CHECK(dc_i2c_read(gpu, 3, 0x20, 0x21, 2, &value, &error) == DC_OK && value == 0x1234); dc_gpu_close(gpu); }
    dc_set_export_resolver(nullptr, nullptr);
    std::printf("i2c_test: %d checks, %d failures\n", checks, failures); return failures ? 1 : 0;
}
