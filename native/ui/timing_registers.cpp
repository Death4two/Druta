/* Druta - Copyright (C) 2026 Thermetery Technology Co Limited
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Registers, fields and descriptions are adapted from nvtune,
 * Copyright (C) 2026 Sebastian Marrufo (GPL-3.0-or-later). */
#include "timing_registers.h"
#include <drutacore/drutacore.h>
#include <algorithm>
#include <iterator>
namespace druta::ui {
namespace {
struct ChipName { uint32_t id; const char* name; };
constexpr ChipName chip_names[] = {
    {0x050,"G80"},{0x084,"G84"},{0x086,"G86"},{0x092,"G92"},{0x094,"G94"},{0x096,"G96"},{0x098,"G98"},
    {0x0A0,"GT200"},{0x0A3,"GT215"},{0x0A5,"GT216"},{0x0A8,"GT218"},
    {0x0C0,"GF100"},{0x0C1,"GF108"},{0x0C3,"GF106"},{0x0C4,"GF104"},{0x0C8,"GF110"},{0x0CE,"GF114"},{0x0CF,"GF116"},
    {0x0D7,"GF117"},{0x0D9,"GF119"},
    {0x0E4,"GK104"},{0x0E6,"GK106"},{0x0E7,"GK107"},{0x0F0,"GK110"},{0x0F1,"GK110B"},{0x106,"GK208B"},{0x108,"GK208"},
    {0x117,"GM107"},{0x118,"GM108"},{0x120,"GM200"},{0x124,"GM204"},{0x126,"GM206"},
    {0x130,"GP100"},{0x132,"GP102"},{0x134,"GP104"},{0x136,"GP106"},{0x137,"GP107"},{0x138,"GP108"},
    {0x140,"GV100"},{0x162,"TU102"},{0x164,"TU104"},{0x166,"TU106"},{0x167,"TU117"},{0x168,"TU116"},
    {0x170,"GA100"},{0x172,"GA102"},{0x173,"GA103"},{0x174,"GA104"},{0x176,"GA106"},{0x177,"GA107"},
    {0x192,"AD102"},{0x193,"AD103"},{0x194,"AD104"},{0x196,"AD106"},{0x197,"AD107"},
    {0x1B2,"GB202"},{0x1B3,"GB203"},{0x1B5,"GB205"},{0x1B6,"GB206"},{0x1B7,"GB207"},
};
const char* family_of(uint32_t id) {
    if (id < 0x0C0) return "Tesla";
    if (id < 0x0E0) return "Fermi";
    if (id < 0x110) return "Kepler";
    if (id < 0x130) return "Maxwell";
    if (id < 0x140) return "Pascal";
    if (id < 0x160) return "Volta";
    if (id < 0x170) return "Turing";
    if (id < 0x180) return "Ampere";
    if (id < 0x1B0) return "Ada";
    return "Blackwell";
}
const std::vector<TimingRegisterInfo> fbpa_registers = {
    {"CONFIG0",0x290},{"CONFIG1",0x294},{"CONFIG2",0x298},{"CONFIG3",0x29C},{"CONFIG4",0x2A0},{"CONFIG5",0x2A4},
    {"CONFIG6",0x2A8},{"CONFIG7",0x2AC},{"CONFIG8",0x2CC},{"TIMING22",0x2E8},{"TIMING_R2P",0x224},
    {"CONFIG10",0x248},{"TIMING11",0x24C},{"TIMING12",0x250},
};
const std::vector<TimingFieldInfo> fbpa_fields = {
    {"RC","CONFIG0",0,8,"Row cycle time: ACT to ACT, same bank"},
    {"RFC","CONFIG0",8,9,"Refresh cycle time"},
    {"RAS","CONFIG0",17,7,"Row active time: ACT to PRE"},
    {"RP","CONFIG0",24,7,"Row precharge time: PRE to ACT"},
    {"CL","CONFIG1",0,7,"CAS read latency"},
    {"WL","CONFIG1",7,7,"CAS write latency"},
    {"RD_RCD","CONFIG1",14,6,"ACT to READ delay"},
    {"WR_RCD","CONFIG1",20,6,"ACT to WRITE delay"},
    {"RPRE","CONFIG2",0,4,"Read preamble length"},
    {"WPRE","CONFIG2",4,4,"Write preamble length"},
    {"CDLR","CONFIG2",8,7,"CAS to CAS delay, last read (read data turnaround)"},
    {"WR","CONFIG2",16,7,"Write recovery time: last write data to PRE"},
    {"W2R_BUS","CONFIG2",24,4,"Write to read bus turnaround"},
    {"R2W_BUS","CONFIG2",28,4,"Read to write bus turnaround"},
    {"PDEX","CONFIG3",0,5,"Power-down exit latency"},
    {"PDEN2PDEX","CONFIG3",5,4,"Power-down entry to power-down exit"},
    {"FAW","CONFIG3",9,8,"Four-activate window"},
    {"AOND","CONFIG3",17,7,"ACT to ACT, other bank / ODT delay"},
    {"CCDL","CONFIG3",24,4,"CAS to CAS delay, long (same bank group)"},
    {"CCDS","CONFIG3",28,4,"CAS to CAS delay, short (different bank group)"},
    {"REFRESH_LO","CONFIG4",0,3,"Refresh interval, low bits",true},
    {"REFRESH","CONFIG4",3,12,"Refresh interval (tREFI)"},
    {"RRD","CONFIG4",15,6,"Row to row activate delay"},
    {"DELAY0","CONFIG4",21,6,"Internal delay",true},
    {"ADR_MIN","CONFIG5",0,3,"Address timing minimum",true},
    {"WRCRC","CONFIG5",4,7,"Write CRC latency adder"},
    {"OFFSET0","CONFIG5",12,6,"Internal offset 0",true},
    {"DELAY0_MSB","CONFIG5",18,2,"Internal delay, high bits",true},
    {"OFFSET1","CONFIG5",20,4,"Internal offset 1",true},
    {"OFFSET2","CONFIG5",24,4,"Internal offset 2",true},
    {"DELAY0_HI","CONFIG5",28,4,"Internal delay, top bits",true},
    {"CFG6_LO","CONFIG6",0,4,"Extended timing 6, low nibble (scales with the memory clock)"},
    {"CFG6_DDR","CONFIG6",15,1,"Extended timing 6, memory type bit",true},
    {"CFG6_BAND","CONFIG6",24,2,"Extended timing 6, clock band selector"},
    {"CFG6_QDR","CONFIG6",30,2,"Extended timing 6, data rate bits",true},
    {"XSR","CONFIG7",8,16,"Self-refresh / DLL exit cycle count"},
    {"CFG8_B1","CONFIG8",8,8,"Extended timing 8, sub-timing byte 1"},
    {"CFG8_B2","CONFIG8",16,8,"Extended timing 8, sub-timing byte 2"},
    {"CFG8_B3","CONFIG8",24,8,"Extended timing 8, sub-timing byte 3"},
    {"RFCSBA","TIMING22",0,10,"Same-bank refresh cycle, all banks (tRFCsb)"},
    {"RFCSBR","TIMING22",10,8,"Same-bank refresh cycle, per bank"},
    {"R2P","TIMING_R2P",16,5,"Read to precharge delay (tRTP), same bank"},
    {"CFG10_N0","CONFIG10",0,4,"Extended timing 10, nibble 0"},
    {"CFG10_N1","CONFIG10",4,4,"Extended timing 10, nibble 1"},
    {"CFG10_N2","CONFIG10",8,4,"Extended timing 10, nibble 2"},
    {"CFG10_N3","CONFIG10",12,4,"Extended timing 10, nibble 3"},
    {"CFG10_B2","CONFIG10",16,8,"Extended timing 10, sub-timing byte 2"},
    {"CFG10_HI","CONFIG10",24,6,"Extended timing 10, high floor (feeds T11_HI)"},
    {"T11_HI","TIMING11",24,7,"Auxiliary delay"},
    {"T12_LO","TIMING12",4,6,"Auxiliary turnaround delay"},
};
const std::vector<TimingRegisterInfo> tesla_registers = {
    {"TIMING0",0x220},{"TIMING1",0x224},{"TIMING2",0x228},{"TIMING3",0x22C},{"TIMING4",0x230},{"TIMING5",0x234},
    {"TIMING6",0x238},{"TIMING7",0x23C},{"TIMING8",0x240},{"TIMING_REF",0x244},
};
const std::vector<TimingFieldInfo> tesla_fields = {
    {"RC","TIMING0",0,8,"Row cycle time: ACT to ACT, same bank"},
    {"RFC","TIMING0",8,8,"Refresh cycle time"},
    {"RAS","TIMING0",16,8,"Row active time: ACT to PRE"},
    {"RP","TIMING0",24,8,"Row precharge time: PRE to ACT"},
    {"R2W_BUS","TIMING1",0,8,"Read to write bus turnaround"},
    {"W2R_BUS","TIMING1",8,8,"Write to read bus turnaround"},
    {"T1_B2","TIMING1",16,8,"Timing 1, byte 2"},
    {"WR","TIMING1",24,8,"Write recovery time: last write data to PRE"},
    {"RD_RCD","TIMING2",0,8,"ACT to READ delay"},
    {"WR_RCD","TIMING2",8,8,"ACT to WRITE delay"},
    {"RRD","TIMING2",16,8,"Row to row activate delay"},
    {"WL","TIMING2",24,8,"CAS write latency, stored as the latency minus 1"},
    {"CL","TIMING3",0,8,"CAS read latency, stored as the latency minus 1"},
    {"CL_HI","TIMING3",8,8,"CAS read latency, second byte"},
    {"T3_B2","TIMING3",16,8,"Timing 3, byte 2",true},
    {"T3_B3","TIMING3",24,8,"Timing 3, byte 3",true},
    {"T4_B0","TIMING4",0,8,"Timing 4, byte 0"},
    {"T4_B1","TIMING4",8,8,"Timing 4, byte 1"},
    {"T4_B2","TIMING4",16,8,"Timing 4, byte 2"},
    {"T4_B3","TIMING4",24,8,"Timing 4, byte 3"},
    {"RP_ALT","TIMING5",0,8,"Row precharge time, second copy"},
    {"CL_ALT","TIMING5",8,8,"CAS read latency, second copy"},
    {"RCD_MAX","TIMING5",16,8,"Larger of the two ACT to CAS delays"},
    {"RFC_ALT","TIMING5",24,8,"Refresh cycle time, second copy"},
    {"T6_B0","TIMING6",0,8,"Timing 6, byte 0"},
    {"T6_B1","TIMING6",8,8,"Timing 6, byte 1"},
    {"T6_B2","TIMING6",16,8,"Timing 6, byte 2"},
    {"T7_B2","TIMING7",16,8,"Timing 7, byte 2"},
    {"T8_B0","TIMING8",0,8,"Timing 8, byte 0"},
    {"REFRESH_LO","TIMING_REF",0,5,"Refresh interval, low bits",true},
    {"REFRESH","TIMING_REF",5,11,"Refresh interval (tREFI)"},
};
}
TimingChip timing_chip(uint32_t boot0) {
    TimingChip chip;
    chip.id = (boot0 & 0x1FF00000u) >> 20;
    // 0x0AA to 0x0AF are chipset graphics without their own memory controller.
    if (chip.id < 0x050 || (chip.id > 0x0A8 && chip.id < 0x0C0)) return chip;
    chip.family = family_of(chip.id);
    chip.layout = chip.id < 0x0C0 ? TimingLayoutKind::tesla : chip.id < 0x130 ? TimingLayoutKind::legacy : TimingLayoutKind::modern;
    chip.writable = chip.id < 0x140;
    const auto known = std::find_if(std::begin(chip_names), std::end(chip_names), [&](const auto& c) { return c.id == chip.id; });
    if (known != std::end(chip_names)) chip.codename = known->name;
    return chip;
}
const TimingLayout& timing_layout(TimingLayoutKind kind) {
    static const TimingLayout none{};
    static const TimingLayout tesla{TimingLayoutKind::tesla, 0x100000, tesla_registers, tesla_fields};
    static const TimingLayout legacy{TimingLayoutKind::legacy, 0x10F000, fbpa_registers, fbpa_fields};
    static const TimingLayout modern{TimingLayoutKind::modern, 0x9A0000, fbpa_registers, fbpa_fields};
    switch (kind) {
    case TimingLayoutKind::tesla: return tesla;
    case TimingLayoutKind::legacy: return legacy;
    case TimingLayoutKind::modern: return modern;
    default: return none;
    }
}
bool timing_architecture_writable(uint32_t architecture) {
    return DC_ARCH_BEFORE_PASCAL(architecture) || architecture == DC_ARCH_PASCAL;
}
}
