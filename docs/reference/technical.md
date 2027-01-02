# Technical reference

Interface facts behind Druta: identifiers, packet layouts, units and measured
behaviour. The code in `native/src` is authoritative; this document explains why
it looks the way it does.

Most of what follows is private to NVIDIA's driver and was found by reading the
installed driver, by comparison with NVIDIA's open sources, and by measuring.
Three rules follow from that:

- **A number is a measurement on a named card.** It is not a property of the
  architecture and never a condition in the code. Table sizes, clock steps, masks
  and ranges are read from the selected card.
- **Support is decided by probing.** Druta checks that an interface answers with a
  layout it understands. It never decides by driver version, device ID or VBIOS
  version.
- **Three things are kept apart:** the request that was sent, the value the driver
  returns, and the effect on the hardware. A status of success proves none of the
  other two.

The full notebooks, raw captures and validation records are in the repository
history at commit
[`e0531d7`](https://github.com/Thermetery-Technology-Co-Limited/Druta/tree/e0531d7).

## Identifying the card

NVAPI and NVML enumerate cards in different orders; on a rig with two cards they
were exactly reversed. Druta therefore pairs both by PCI slot, written as
`0000:02:00.0`, and checks device and subsystem ID on both sides. On a mismatch
the NVAPI half is dropped. The UUID identifies a card across restarts and slots.

The timing driver is opened by PCI address. Druta compares the device ID it reports
and refuses an answer from another card.

## Quantities read from the card

| Quantity | How | TU102 | GP102 |
| --- | --- | --- | --- |
| V/F table size | Probe the point mask and check the returned rows | 128 GPU points | 80 GPU + 4 memory points |
| Unit of GPU frequency | Compare the top of the table with the highest graphics clock | MHz | `GPC2CLK`, twice the clock |
| Clock step | Range divided by gaps in the table of lockable clocks | 15 MHz | 12.657 MHz |
| Clock domain names | Compare counters with known clocks | GPC is domain 0 | GPC2CLK is domain 15 |

A success status is not enough: a GP107 with driver 375.63 answered a request for
128 points with placeholders in every row; it has 80 GPU and three memory points.

## Clock counters

`NvAPI_GPU_GetAllClocks` (`0x1BD69F49`) returns 1156 bytes: a version word and 288
dwords with two arrays over the same 32 domains.

| Array | Dwords | Per domain | Content |
| --- | --- | --- | --- |
| A | 0 to 63 | 2, at `2*d` | `{kHz, flags}` |
| B | 64 to 287 | 7, at `64 + 7*d` | `{kHz, source ID, 0, 0, 0, 0, 0}` |

On TU102, A is the programmed target: always on the clock step, identical from
sample to sample. B is a measured counter that jitters. Loaded and settled they
agree within a few MHz:

| TU102, GPC, about 99 % load | A | B |
| --- | --- | --- |
| Boosting at 1950 | 1950.0 | 1949.90 |
| Locked at 1920 | 1920.0 | 1917.03 to 1921.37 |
| Locked at 1350 | 1350.0 | 1364.91 to 1364.94 |

On GK104 and GM107, A and B are identical, so B is no independent measurement
there. A wide difference means nothing for one to two seconds after a clock change
or on an idle card, where the clock is gated.

Druta calls B measured only when it shows its own movement on the present card: it
must reverse direction twice while A stands still, landing on values A never had.
The colour of the core tile then needs at least 90 % load (released below 85 %),
two refreshes since the last change of A, and five readings; it uses the median of
up to 15.

A domain is named by comparison, never by its number alone: equal to the core
clock is GPC, twice the core clock is GPC2CLK, equal to the memory clock is MEM,
zero on a running card is unpopulated.

| Domain | TU102 | GP102 |
| --- | --- | --- |
| 0 | GPC | zero |
| 1 | XBAR | zero |
| 2 | SYS | |
| 3 | HUB (likely), fixed at 405 MHz | |
| 4 | MEM | MEM |
| 5 | HOST | |
| 6 | DISP (likely), fixed at 1080 MHz | |
| 15 | | GPC2CLK |
| 16 | | XBAR2CLK (likely) |
| 17 | | SYS2CLK (likely) |
| 20 | PWR (likely), fixed at 540 MHz | |
| 21 | VIDEO | zero |
| 22 | UTILS (likely), fixed at 108 MHz | |
| 31 | PCIe link generation | PCIe link generation |

The other names on Pascal (5, 6, 8, 9, 18, 20, 21, 22 and 25) come from the same table as Kepler's and Maxwell's below
and appear only where the card reports a clock.

Kepler and Maxwell use 4 MEM, 5 HOST, 6 DISP, 8 and 9 pixel clocks, 15 GPC2CLK, 16 XBAR2CLK,
17 SYS2CLK, 18 HUB2CLK, 20 PWR, 21 MSD (video), 22 UTILS and 25 L2C2CLK. The numbers come from the
translation table in `nvapi64.dll` 391.35 and apart from GPC2CLK and MEM are shown as likely.
Names with a 2 count twice the frequency. A chip without one of these clocks reports zero there.

Fermi uses the same numbers and adds 19 LEG; GF117 has no L2 clock. Tesla uses 0 core, 4 MEM, 5 HOST,
6 DISP, 7 shader, 8 and 9 pixel clocks, and by chip 12 and 13 (the two video processor clocks) or 14
(GPU cache). NVIDIA's own names for the slots are in `nvml.dll` 342.01. Which chip has which clock comes
from the setup function of each chip in `nvlddmkm.sys` 342.01. Slots that read zero are not listed.

NVML has no number for Tesla. Druta takes the generation from `NvAPI_GPU_GetArchInfo` (`0x50`, `0x80`,
`0x90` and `0xA0` are Tesla, `0xC0` and `0xD0` Fermi) and uses 80 for it internally.

The core voltage on drivers without the rail reader `0x465F9BCF`, and on cards that answer it with
Not Supported, comes from `NvAPI_GPU_GetVoltageDomainsStatus` (`0xC16C7E2C`).

## Clock offsets

Core and memory offsets go through NVML (`nvmlDeviceSetClockOffsets`) or, where
that export is missing or returns `NVML_ERROR_NOT_SUPPORTED`, through NVAPI
Pstates20. The fallback picks the one editable P0 entry, checks range and unit,
sends a single clock delta without voltage rows and reads it back. Any other NVML
error is a failure. NVML's memory numbers are twice the NVAPI values: on a TITAN RTX
-1000 to +3000 MHz in NVAPI is -2000 to +6000 in NVML and -250 to +750 MHz true
clock on GDDR6.

The core offset lands in the same per-point table as the V/F curve, in whole MHz
rather than clock steps. Druta keeps a copy of the curve and puts its shape back.
On an RTX 5080 the driver keeps only whole MHz of a memory offset, so half values
are rounded toward zero.

### Per-domain control block

`0xF58938F5` reads and `0xD14B69CF` writes a block of 24996 bytes, version
`0x000261A4`. It wraps the RM `CLK_DOMAINS` control.

```text
header dword 2    domain mask; one refused bit fails the whole call,
                  so bits are probed one at a time
entry(d)          0x124 + d * 0x304
  +0x000          mode / type
  +0x10C          frequency delta, signed kHz        (Turing, Ampere, Ada)
  +0x110          NVVDD delta, signed uV
  +0x114          MSVDD delta, signed uV
```

On Blackwell the frequency delta is at `+0x114` and MSVDD at `+0x11C`. Writes send
back the block that was read with only the selected dword changed, and only if a
second read shows no other difference. Most of the 772 bytes of an entry are
unknown and are preserved.

Older drivers refuse that version with NVAPI status -9 (incompatible structure version)
and use a compact block instead: version `0x00010964`, 2404 bytes, a header of `0x64`
bytes and 32 entries of `0x48`. The frequency is at `+0x2C`. On Pascal and Volta the NVVDD delta is
at `+0x30`; the position of MSVDD is not known. Druta tries this block only after the
version refusal, and checks the mode of every entry it uses on Turing.

The control index is not the counter's domain number. Found by writing an offset
with the clock pinned:

| Control | TITAN RTX | RTX 3070 Ti | RTX 4080 SUPER | RTX 5080 |
| --- | --- | --- | --- | --- |
| 0 | GPC and everything that follows it | | | |
| 1 | XBAR | XBAR | XBAR | XBAR |
| 2 | MEM, separate from the ordinary offset | MEM | MEM | MEM |
| 3 | SYS | SYS | SYS | SYS |
| 4 | no effect | | no effect | VIDEO |
| 5 | VIDEO | VIDEO | VIDEO | |
| 6, 7 | no effect | | no effect | |
| 8 | no effect | | no effect | HUB, no effect |
| 9 | HOST, coarser step | HOST | HOST | |

Control 9 used to be called LTC here. NVIDIA's open
[nvgpu driver](https://github.com/OE4T/linux-nvgpu) names it: its TU104 clock table
(`vbiosclktbl1xhalentry_gv` in `common/pmu/clk/clk_domain.c`) lists GPC, XBAR, MCLK, SYS,
HUB, NVD, PWR, DISP, PCIEGEN and HOST as 0 to 9, which agrees with every control measured
above. That driver has no separate L2 cache clock. Its API domain bits put HUB at 3 and
HOST at 5, the private domains shown as HUBCLK and HOSTCLK.

**All clocks of RTX 20.** In `gsp_tu10x.bin` of the 617.42 package, the routine that lists the
clocks of TU102 to TU117 checks for GPC, XBAR, SYS, HUB, MCLK, HOST, DISP, VIDEO, PWR, PCIEGEN
and UTILS. It never adds L2. Of the ten controls, 1, 2, 3, 5 and 9 each moved their clock on a
TITAN RTX. Controls 4 (HUB), 6 (PWR), 7 (DISP) and 8 (PCIEGEN) stored a request of +45 MHz and moved
nothing. Druta offers HUB with a check at P0 and leaves out 6 to 8.

On Blackwell the driver answers directly: `CLK_DOMAINS` INFO (`0x20809019`) holds the API
domain bit of every control. An RTX 5090 with 617.42 lists 0 to 8 as GPC, XBAR, MCLK, SYS,
NVD, PWR, PCIEGEN, DISP and HUB. It has no HOST control and reports no clock in private
domain 5.

HUB (control 4 on Turing, 8 on Blackwell) runs at a fixed frequency in the TU104 table, and
the RTX 5090 lists an offset range of 0 for it. PWR (control 5 on Blackwell) has the same
range of 0, but it does have a voltage-frequency curve. In
[LACT issue 1159](https://github.com/ilya-zlobintsev/LACT/issues/1159) a +15 MHz PWR request
was stored and the effective curve did not change. Druta reads this table from the card in use
and hides a Blackwell row whose range is 0 to 0, unless a request is stored there. If the table
cannot be read or carries no range at all, the row stays, locked until the check at P0 sees a
clock follow it. Where the same table gives controls 1, 3 and 4 the API domain bits of XBAR (1),
SYS (2) and VIDEO (20, NVDCLK) and a range, Druta offers their sliders without the check.

On the same RTX 5090, held at 2880 MHz core in P0, a request of -45 MHz gave these
programmed clocks. All returned when the request was restored:

| Control | Result |
| --- | --- |
| 1 XBAR | XBAR unchanged at 2587 MHz; SYS +52, VIDEO +53, PWR (private domain 20) +22 |
| 3 SYS | SYS -45, twice |
| 4 VIDEO | VIDEO -45 |
| 8 HUB | no change |

The clocks belong together in the driver, not in Druta's offsets. `nvapi64_impl.dll` 617.42
copies each control entry on its own, with the frequency at `+0x114` and the voltages from
`+0x118`, the fields Druta writes. The same card's propagation table (NVAPI `0xE826E4F0`,
version `0x15798`, relations at `+0x8E8` with stride `0x150`) lists:

| Relation | Type |
| --- | --- |
| GPC to XBAR | ratio 0.8999, so 2880 MHz core gives about 2590 MHz |
| XBAR to SYS, VIDEO, PWR, DISP and HUB | type 2, argument 1 |
| MCLK to XBAR, SYS, VIDEO and PCIEGEN | type 2, argument 1 |

XBAR therefore follows the core and the others follow XBAR. The INFO table puts all of them
on voltage rail 1 (MSVDD) and only GPC on rail 0, so argument 1 is probably that rail: a
lower XBAR request makes the same XBAR clock need more voltage, and the others may then run
faster. This voltage step was not measured.

The **XBAR/SYS ratio** row writes that first relation. `0xCBFF71D0` reads and `0xEF3D20EA`
writes a block of 67420 bytes, version `0x1075C`: the relation mask is at `+0x04`, the
records at `+0x64` with stride `0x108`, and a type 0 record has its ratio at `+0x04` as
unsigned 16.16. Druta selects one relation, changes one dword and compares the readback. It
takes the first type 0 relation from GPC to XBAR and accepts the table only if the listed
ratio and inverse multiply to 1. The RTX 5090 lists four more such relations (0.80, 1.2, 1.5
and 2.0); its measured clocks match the first. Druta's own write has not been measured yet.
[LACT issue 1147](https://github.com/ilya-zlobintsev/LACT/issues/1147) reports the same change
on another RTX 5090: ratio 1.2 with the core locked at 2500 MHz moved XBAR from 2237 to
2411 MHz and SYS from 2221 to 2395 MHz. The ratio therefore constrains XBAR and does not
set it exactly.

**L2 on RTX 20 to 50.** `gsp_ga10x.bin` from the 617.42 package has a routine that collects
the DRAM, LTC (L2), XBAR, HUB and SYS clocks. For LTC it takes `LTC2CLK` if the chip supports
that domain, and `XBARCLK` if not. No routine in that file that builds the list of supported
domains for RTX 20 to 50 adds `LTC2CLK`. On an RTX 5090 with its clocks unlocked, Nsight
Compute's L2 frequency and Druta's measured XBAR clock (private domain 1), taken during the
same runs, agree within 2 MHz (medians):

| Load | Core | L2 (Nsight) | XBAR (Druta) | SYS |
| --- | --- | --- | --- | --- |
| L2 reads | 2991 MHz | 2660.6 MHz | 2661.2 MHz | 2496 MHz |
| Compute | 2944 MHz | 2640.8 MHz | 2642.4 MHz | 2486 MHz |

On the RTX 4080 SUPER only the programmed clocks showed the change. On the RTX 3070 Ti
control 1 moved private domains 1, 2, 5 and 21 together. This is
why the application checks a row on the card before it offers a slider: at P0 it
lowers the row by 45 MHz, watches the counters, and restores it. Earlier results are
kept as patterns in `native/src/backend/clkdom_names.cpp` and
`native/ui/clock_effect_verify.cpp`.
[Measurements](https://github.com/Thermetery-Technology-Co-Limited/Druta/blob/e0531d7/experiments/p0-clock-offset-effects-56094-20261125.json)

The driver stores the request but runs whole clock steps: +100 runs as +90, -50 as
-60 on a 15 MHz step.

The voltage deltas in the entry belong to rails: 0 is NVVDD, where +50 mV moved the
core voltage by exactly +50 mV at a pinned 1500 MHz. A voltage response must be
measured with a frequency lock. A V/F point lock pins the voltage and hides it. On
the TITAN RTX the MSVDD delta had no effect.

**Other routes to HOST, L2, HUB, PWR, DISP and UTILS on RTX 50.** Read from
`gsp_ga10x.bin` and `nvapi64.dll` of the installed driver, except where a trial is named.

| Route | Result |
| --- | --- |
| Offset `0x2080D01C` | Rows exist only for the nine controls above; HOST, L2 and UTILS have none. Requests of -45 MHz on PWR and on HUB, one at a time at P0 on an RTX 5090, were stored and moved no clock (PWR 2197 MHz, HUB 540 MHz throughout) |
| Direct frequency `0x2080D041` | The chip function is a stub that returns "not supported" on GB20x. It exists on AD10x |
| Commands `0x2080D055`, `0x2080D069` | Their feature flags are not set for any chip in this firmware |
| V/F, program, loop and ADC tables | They describe the nine listed controls; no HOST, L2 or UTILS row was seen. LACT issue 1159 reports that PWR curve writes are stored without effect |
| Clock sliders `0x2080D088` | A front end of the propagation topology, no further clock |
| MHz lock `0x39442CFB`, mode 2 | NvAPI maps only the public clocks 0, 4, 7 and 8. A PWR request on an RTX 5090 returned -5 and changed nothing |
| Limit table `0x8159B63F` | Names a clock by control row, so HUB, PWR and DISP can be expressed. Not tried |
| P-state target `0x6592AE66` | The firmware stores the target MHz for any listed clock without a range check; minimum and maximum are not writable. Not tried |
| `RMProgrammableClkMask`, `RMEnableClk` | The first only removes clocks. The second marks one as available, but the function that would program it is the stub above |
| BIOS image records | The clock rows for HUB, PWR and DISP could be replaced. Not tried |

### Why Pascal has no live XBAR offset

TU102's XBAR has its own target that follows the core:

```text
XBAR = max(540, snap15(0.95 * GPC + 15))      at 1800 MHz: 1725 MHz
```

The constant shows that a delta has a place to act. On GP102 XBAR is a pure ratio,
0.966808 of GPC over 16 points from 700 to 1050 mV (R² 0.99993), and SYS 0.8466. The
driver stores an offset for controls 1 and 3, array A shows it, and B does not move.

The clock table names the split: `clocks_hal` is 2 on GP102 and 3 on TU102. In
NVIDIA's published interface the operation that applies a client's delta to a domain
(`NV_PMU_RPC_ID_CLK_CLK_DOMAIN_35_PROG_CLIENT_FREQ_DELTA_ADJ`) exists only for clock
version 3.5. The block's type field reads `3X_FIXED` 2, `3X_MASTER` 4 and `3X_SLAVE`
5 on GP102. TU102 has frequency loops for GPC0 to 5, XBAR, SYS, VIDEO and HOST; GP102
only for GPC0 to 5, SYS and XBAR, so controls 5 and 9 are refused there.

## Firmware clock tables

The [firmware clock controls](../guide/per-domain-clocks.md#firmware-clock-controls)
change a copy of the BIOS image that the driver loads instead of the one on the
card. The chip is not written. (A modified image written to a GTX 1080 Ti with a
hardware programmer gave no display output: the GPU validates it at boot.)

**Pascal (HAL 2).** The GPC program in the clock table holds the XBAR and SYS ratio
as one byte each, in percent. The performance table version `0x50` can hold a
maximum per domain and state. Frequencies are stored doubled, in 14 bits. The ratio
is one of several limits: the stock GP102 slope matched the pair of maxima 3695 /
3822 rather than the ratio byte of 97 %. That pair is the maximum in the XBAR and the GPC program;
Druta can raise the one of XBAR and SYS.

**Kepler and Maxwell.** Performance table version 4.x with nine four-byte clock
records per state, in the order GPC2, XBAR2, LTC2 (L2), DRAM, SYS2, HUB2, NVD (video), PWR, DISP.
The low 14 bits are MHz, doubled for the names that end in 2; the two bits above are left alone.
The driver has the same order in its own table (391.35, `nvlddmkm.sys`), without HOST or UTILS.

The boost table is at BIT P + `0x30`, version `0x11`, six header bytes: version, header size,
entry size, sub-entry size, sub-entries per entry, entries. An entry is a word, a minimum and a
maximum. Bits 0 to 4 of the word are the clock (16 disables the entry), bits 5 to 9 the state
(15 is P0, 16 all states). A sub-entry is a clock (16 is unused), a percentage, a minimum and a
maximum. Of 14 BIOS files of the GTX 750 Ti, 780 Ti, 980 and 980 Ti, all have entries for GPC with
XBAR and SYS below it; the 780 Ti, 980 and 980 Ti also have L2, and the 980 and 980 Ti one for DISP.

The memory target stops at the end of its band in the table at BIT P + 4.

The power table is at BIT P + `0x2C`: version (`0x20` on Kepler and the GTX 750 Ti, `0x30` on later
Maxwell), header size, row size, rows. Header byte 9 (`0x20`) or 10 (`0x30`) is the row of the board
total. In a row, bits 0 to 3 of the first byte are the class (0 and 7 are unused), bit 4 is the unit
(set for mA, else mW) and the next byte is the sensor input. Minimum, rated and maximum are 32-bit
values at 2, 6 and 10. 391.35 reads the versions at `0x68C00C` and `0x68C96C`.

The voltage map is at BIT P + `0x20`, version `0x20`. Header bytes 7, 12, 8 and 9 name the rows of
REL, ALT, OV and VMIN. The names follow the order in the driver and the values, not a label in the
file. A row has its minimum at 2 and maximum at 6, both signed 22-bit microvolts; Druta keeps the ten
bits above them. 391.35 reads it at `0x6A4E34`. The voltage table at BIT P + `0x0C`, version `0x50`,
has the range of the regulator at 10 and 14.

The clock step table is at BIT P + `0x34`, version `0x10`: version, header size, state row size, state
rows, step size, steps. A state row has the state in bits 5 to 8 of its first word (0: the row belongs to
another clock) and its first and last step in bytes 2 and 3. A step has the doubled GPC clock in its
first word and a row of the voltage map in byte 4. Bytes 2 and 3 are unknown. Nouveau reads the same
layout. Steps that share a row are one entry, and a row that is also REL, ALT, OV or VMIN is not listed
again. 391.35 reads the table at `0x64C7D0`. For a GPC clock, `0x57302C` takes the first step of the
state that is not below it (within 0.25 MHz) and uses the voltage of that step's row. Byte 1 of a row
links to another row (255 ends the chain). `0x58001C` holds each row between its own minimum and maximum
and adds them up. In the five BIOS files checked for this the linked rows add 0 to 62.5 mV, so the voltage can be
above the step's maximum.

Every edit of the power and voltage fields was undone exactly on the same BIOS files. A GT 710 loaded an
image with an edited clock step, but the owner saw no change in voltage. The cause is not known.

The voltage of a performance state is the voltage map row in byte 2 of its row in the performance table;
Nouveau reads the same byte. On the BIOS of that GT 710, P0 is row 7 (856.25 mV) with row 8 (0 to 62.5 mV)
linked to it, which fits the 887.5 mV that the driver lists. Kepler BIOS Tweaker 1.27 shows 0 mV for that row.
Druta ends the range of a state where the row and its links reach the top of the regulator. States that share
a row are one entry. A state whose row is also a clock step or a limit, or whose links have no end, is left out.

Byte 7 of the header names the column list and the word after it has a bit for each column in use. The
order above is list 3. On the GTX 980 and 980 Ti that word leaves out the video column.

**Fermi.** The same table version with list 1: SYS2, HUB2, LEG, GPC2, LTC2, DRAM, NVD (video), DISP, HOST,
XCLK, PWR, XBAR2. A GTX 480 and a GTX 580 leave HOST and XCLK unused. The lists are in `nvlddmkm.sys`
342.01 at `0x76FC70`.

**Tesla.** Version `0x35` or `0x30`: header bytes are version, header size, states, row size, sub-entries
and sub-entry size. A row starts with the state and has words in plain MHz from byte 8: core, shader,
memory, VPS, VPV (video), HOST, display. The sub-entries hold the memory settings for each kind of
memory chip, so no separate band limits the memory clock. Version `0x25` has core at byte 6, shader at
10 and memory at 12. The last Tesla chips use version `0x40` with list 0 (core, shader, DRAM, video, DISP,
HOST and three repeats) or list 2 (core, shader, GPU cache, video, DISP, HOST and one repeat).

The state voltage is byte 7 of the row (byte 5 in version `0x25`), in 10 mV. With version 1 of BIT P, `+0x10` points to the
voltage table: versions `0x10` to `0x12` have a 5-byte header with row size and count, `0x20` has header size, count and
row size, and each row starts with the voltage in 10 mV and its VID. Version `0x30` has header size, row size and count, and
the voltage in the low ten bits of a word. The driver takes the first row at or above the request, or the highest row.
`+0x04` points to the timing table, version `0x10` with header size, count and row size. Byte 1 of each sub-entry names a row
(`0xFF` is none). A row holds tWR, tWTR, CL, tRC, tRFC and tRAS (bytes 0 to 3, 5 and 7), then tRP, tRCDRD, tRCDWR and tRRD
(bytes 9 to 12); CL 0 marks an empty row. `nvlddmkm.sys` 342.01 builds `0x100220` to `0x100240` from it at `0xA88E2C`.

Neither generation has the boost table. Driver 342.01 returns the BIOS image only through the older form of
`0xFC13EE11` (version word `0x10008`, up to 64 KiB in the same packet), which Druta tries when the newer
form is refused as an unknown version. It reads the same `romOverride` registry values.

The clock effect has not been measured on any generation before Pascal.

**Direct clock setting on Maxwell and older.** `NvAPI_GPU_SetClocks` (`0x6F151055`) takes the
structure of the private clock getter. It sends each of the first 32 {kHz, flags} pairs whose
flags have bit 2 (value 4), through RM control `0x20801003`. A second argument of 0 means now. The
driver programs DRAM, HOST, GPC2, XBAR2, SYS2, HUB2, LEG, PWR, NVD, LTC2 and DISP on every chip of
Kepler and Maxwell, and refuses UTILS. Read from 391.35. An owner tested a GT 710: XBAR and SYS had an effect, the others
had none, and HOST kept its frequency. 342.01 has the
same call. On Fermi it takes the same clocks, and on Tesla all that a chip has, except HOST on MCP89.

Measured on a GTX 1050 Ti (GP107, driver 581.80) at P0:

| Change | Before | Edited | Restored |
| --- | ---: | ---: | ---: |
| GPC maximum 1911.5 to 1600 MHz | 1843.7 | 1671.0 | 1835.5 |
| XBAR maximum 1860 to 1500 MHz | 1681.4 | 1594.7 | 1681.7 |
| SYS maximum 1708.5 to 1350 MHz | 1543.9 | 1430.2 | 1543.9 |
| H.264 decode with that SYS change, fps | 736.5 | 687.0 | 736.5 |

| Ratio, GPC held at 1518.5 MHz | Measured share of GPC |
| --- | ---: |
| XBAR 101 % | 100.84 % |
| XBAR 105 % | 104.35 % |
| SYS 101 % | 100.84 % |
| SYS 105 % | 104.39 % |

A later trial with XBAR at 117 % and SYS at 115 % left the display off after the
driver restart.

## Clock locks

`0xE440B867` reads and `0x39442CFB` writes one structure of 780 bytes. The field
`lockMode` separates two mechanisms:

- **Mode 2** is NVML's clock range lock. Its `volt_uV` field holds a frequency in
  kHz: domain 0 the upper, domain 1 the lower bound.
- **Mode 3** is the V/F point lock.

Code must match the mode, not just "not zero"; a mode 2 entry read as a voltage is
nonsense, and clearing it would release the wrong lock. Domain 6 is used for a new
mode 3 lock; an existing one is changed where it is.

The structure returns the request, not the result. Mode 3 holds the highest V/F point
at or below the requested voltage, and of a flat run the lowest voltage. On TU102 a
request for 900 mV held 1740 MHz at 893.75 mV.

`nvmlDeviceGetSupportedGraphicsClocks` lists the lockable clocks for each memory
clock. Its top row is not the maximum: a TITAN RTX ran 2175 MHz with a table ending at
2160. The driver accepts values between two rows and then runs the next higher one, so
Druta rounds down into the table first. Locked clocks are not available on Pascal.

## The V/F curve

The points carry a voltage, a frequency and a signed delta in kHz (`0x23F1B133` reads
the deltas). The table returns whatever delta was written, but the driver does not run
every curve.

**Flats.** For each frequency the card uses only the lowest voltage that has it. The
stock curve of a TITAN RTX had 21 points between 1050 and 1175 mV and only four usable
ones. When the card throttles it steps down through these gaps, so it gives up more
power than necessary. De-flattening the band from 1000 mV raised it from 5 to 16
usable points. It fills the band from the top down, one step per point, and drops
points at the bottom if there is no room.

**Slope.** On a TITAN RTX the evaluated curve always satisfied

```text
0 <= f[i] - f[i-1] <= 45 MHz
```

and the driver repaired a violation by raising the lower of the two points, also
outside the edited range. Druta's preview applies this rule. 45 MHz was measured on
TU102 only; the program uses three clock steps on other cards, which is an assumption.
That a curve cannot fall was also seen on GP102.

**Rounding.** A point is `floor((base + delta) / step) * step`, and `base` cannot be
read. Only changes in whole steps are reliable. Two points move together only if their
deltas have the same remainder; re-phase makes the remainders equal, rounding down.

**Hard de-flatten** sets every point at or above the floor to one frequency. Because
of the slope rule this also raises points below the floor; on TU102 16 points from 700
to 793.75 mV. The preview names them. This mode is calculated only and has not been
run on hardware.

## Voltage margin above a held point

A point held exactly on the voltage limit runs below its programmed clock. On a TITAN
RTX the loss was 15 to 28 MHz, on an RTX 3070 Ti one 15 MHz step; a limit 25 mV higher
removed it. With the raise the rail itself went up by as much as 18.75 mV and 25 mV.
The normal bounds of 1200 mV, or 1500 mV with XOC, apply to the held voltage; the
margin is added on top.

## Memory timings

**A register holds cycles, not time.** The same TU102 registers at three memory
clocks (true clock is the NVML value divided by four):

| NVML MHz | True MHz | tRC | tRFC | tRAS | tRP | tCL | tRCDRD |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 405 | 101 | 6 | 13 | 4 | 2 | 9 | 2 |
| 810 | 203 | 11 | 25 | 7 | 4 | 9 | 4 |
| 7428 | 1857 | 78 | 210 | 52 | 26 | 24 | 26 |

At P0 these are 42.0 ns, 28.0 ns and 14.0 ns for tRC, tRAS and tRP: plausible GDDR6
values. A capture therefore reads the memory clock before and after the registers, and
nothing is written if it moved. The Timings page shows cycles only.

**Timings belong to a memory clock band, not to a P-state.** `CONFIG0` to `CONFIG5`
were identical at P2 and P0 on TU102 (7228 and 7428 MHz), and all 49 registers on GP102
(5508 and 5702 MHz). An idle capture shows a different band.

`nvmlDeviceSetMemoryLockedClocks` returns `NVML_ERROR_NOT_SUPPORTED` on these cards, so
the band is reached by forcing P0, by turning adaptive clocking off or by a V/F lock.
Compute loads run in P2; that counts as the full band only at the highest listed memory
clock.

**Registers.** Druta talks to nvtune's kernel driver `nvtunedrv` (interface version 1)
directly. The layout follows the chip number in `BOOT_0`:

| Chips | Broadcast base | Registers |
| --- | --- | --- |
| Tesla (0x050 to 0x0A8) | `0x100000` | `TIMING0` to `TIMING8`, `TIMING_REF` at +0x220 to +0x244 |
| Fermi to Maxwell (0x0C0 to 0x12F) | `0x10F000` | `CONFIG0` to `CONFIG10` and the extra timing words, between +0x224 and +0x2E8 |
| Pascal and newer (from 0x130) | `0x9A0000` | the same offsets |

Every write is one whole register with only the chosen fields changed, followed by an
exact readback. The chip number must be below 0x140 for a write.

**Which chips accept writes.** GP102 accepted them (tFAW 24 to 25 and back). TU102 rejected
all 25 fields in hardware: the old value was still there on the next instruction.

### Pascal BIOS memory timing

The editor changes the row of the memory tweak table that belongs to the present P0
memory clock. `CONFIG1` and `CONFIG3` must identify exactly one row in two readings
bracketed by P0 at one clock. A field is offered only if its stored bits also match the
controller.

| Controller word | Editable fields |
| --- | --- |
| CONFIG0 | tRC, tRFC, tRAS, tRP |
| CONFIG1 | tWL, tRCDRD, tRCDWR (tCL is shown only) |
| CONFIG2 | RPRE, WPRE, CDLR, tWR, W2R_BUS, R2W_BUS |
| CONFIG3 | PDEX, PDEN2PDEX, tFAW, AOND, tCCDL, tCCDS |
| CONFIG4 | tREFI, tRRD |
| CONFIG5 | WRCRC |

RFCSBA, RFCSBR, R2P and RDCRC have public ROM definitions, but their place in the
Pascal controller is not verified, so they stay untouched, like the training, voltage
and reserved bits. Sources:
[NVIDIA memory tweak table](https://nvidia.github.io/open-gpu-doc/MemoryTweakTable/MemoryTweakTable.html),
[nvtune register notes](https://github.com/sebastianmarrufo/nvtune/blob/df5df6cfd0b99a5bd0440c768014f452c66cea1d/tool/src/regs.cpp#L88-L98).

On a GTX 1050 Ti (GP107, 581.80, 3504 MHz) all 20 fields offered there, tFAW included,
reached the controller and were restored one by one. tCCDL and tCCDS were withheld,
because the high byte of `CONFIG3` was `0x22` in the table and `0x00` in the controller.
[Trials](https://github.com/Thermetery-Technology-Co-Limited/Druta/blob/e0531d7/experiments/gp107-p0-individual-bios-timings-20261120.json)

On Ampere the same method does not work. An RTX 3070 Ti (GA104, 581.80) loaded the
edited image, but the controller kept 20 cycles for tFAW when 21 or 24 was requested,
also after leaving and re-entering P0 and in the three partitions that could be read.
Ampere firmware programs memory timing during device initialisation, before the Windows
driver starts; which copy it uses is unknown.
[Trials](https://github.com/Thermetery-Technology-Co-Limited/Druta/blob/e0531d7/experiments/ga104-p0-tfaw-partition-trials-20261120.json)

Controller reads use the RM envelope of the selected adapter. On a GTX 1050 Ti with
drivers 431.36 and 512.15 the envelope came from the power command `0x20802612`,
because the modern PERF diagnostics command does not exist there.

## RM escape transport

Many controls exist only as resource manager (RM) commands behind the private NVAPI
wrappers. Druta sends them through `D3DKMTEscape` of `gdi32.dll`, in the envelope the
driver itself uses.

### Packet

Every packet is a header of 17 dwords (68 bytes) followed by the parameters.

| Word | Content |
| --- | --- |
| 0 | `0x4E564441` ("NVDA") |
| 1 | `0x10002` |
| 2 | Total bytes: 68 + parameters |
| 3 | `0x4E562A2A` |
| 4 | `0x0500002B` |
| 5 | Context flag, output |
| 6 to 10 | Opaque |
| 11 | Completion, output |
| 12, 13 | Client and object handle |
| 14 | RM command |
| 15 | Parameter bytes |
| 16 | RM status, 0 is success |

The handles and the escape fields (`hDevice`, `Type`, `Flags`, `hContext`) belong to one
driver session. They are never constants: Druta records them from a request that NVAPI
makes itself and reuses them.

### Capture

1. Take the lock of the GPU, then the process-wide hook lock.
2. Save the first bytes of `D3DKMTEscape` and overwrite them with a jump: 14 bytes on
   x64 (`FF 25 00 00 00 00` and the address), 5 bytes on x86 (`E9 rel32`).
3. Call one unmodified NVAPI getter on the same thread. The hook restores the original
   bytes, looks at the packet if it comes from the calling thread, and forwards it.
4. Restore the bytes and the page protection.

| Capture | Getter | Accepted packet |
| --- | --- | --- |
| Power | PowerPolInfo `0x34206D86`, 184 bytes | `0x2080A612` or `0x20802612` with packet = parameters + 68; exactly one |
| Rails | VoltRailsCtlGet `0xA3070DB0`, 0xAC8 bytes | `0x2080B213` or `0x20803213` in a known size |

A thread that is executing the first bytes of the function while they are being
rewritten can crash; the window is therefore one getter call. Tests never patch code:
with a test resolver installed the core uses a patcher that writes nothing.

The rail writer goes one step further. After the driver's own read it checks status
and layout, turns the same buffer into the matching SET with only the chosen words
changed, and forwards it once.

### Finding the adapter

For every escape the adapter is looked up again and closed afterwards; handles are not
cached. `D3DKMTEnumAdapters2` lists the adapters and `KMTQAITYPE_ADAPTERADDRESS` (6)
gives bus, device and function. Exactly one must match the slot. On Windows versions
without that export (before Windows 8) the core opens display names from
`EnumDisplayDevicesW` with `D3DKMTOpenAdapterFromGdiDisplayName`, then device interfaces
with `D3DKMTOpenAdapterFromDeviceName`. If no export for a step exists, the message names
it.

Outputs with the same nonzero LUID count as one adapter. In SLI, where the member's PCI
address may have no direct match, power, current and legacy clock queries may use the one
`D3DKMTEnumAdapters2` entry that matches the full LUID of the NVAPI logical GPU and the PCI
address of a member. They do so only if captured getter packets tell the selected GPU's RM
object apart from every other member. A request with an ambiguous target is not sent.

### Errors

An error is one of three kinds, and the application treats them differently:

| Kind | Meaning | Effect |
| --- | --- | --- |
| Transient | The driver was asked and the read failed | May be tried again; known controls stay |
| Invalid | The request was refused before the driver was asked | Message only |
| Unsupported | A fixed property of this card and driver | Control is not offered |

RM statuses `0x1F` and `0x3A` both mean that the parameter size is wrong; which one is
used differs between drivers. Both make Druta try the next known size on a read. No
other status does, and a write is never repeated with another size.

### Older request layouts

Older drivers use smaller parameters for many of the commands below. When a driver
refuses the size of a read, `native/src/backend/rm_layouts.cpp` sends the older layout
and returns the reply in the current one; what the older layout does not have reads as
zero. A write goes out once, in the layout its read was answered in. For the older
layout the changed fields are put into a fresh reading of the driver's own data, and
nothing is sent when the request does not fit there. Which layout is used depends only
on the size the driver accepts, never on its version.

### Commands

NVIDIA's names are given where a public header has them; the rest are descriptions.

| Command | Purpose |
| --- | --- |
| `0x20800122` | `GPU_EXEC_REG_OPS`, reads only |
| `0x20801701` | Architecture information of the chip |
| `0x20801706` | Raw idle threshold pair |
| `0x20801805`, `0x20801823` | PCIe link speed request, PCIe information |
| `0x20802077` | Performance limit records of older drivers, read only |
| `0x20802801` | DIFR control: 1 disable, 2 enable, 3 support |
| `0x2080852E`, `0x20808530` | Fan coolers: information, control |
| `0x20808532`, `0x20808534`, `0x20808547` | Fan policies: information, control, routes |
| `0x20809019`, `0x2080901B`, `0x2080D01C` | Clock domains: information, control, set |
| `0x2080A022`, `0x2080A024` | Performance limits: information, control |
| `0x2080A026`, `0x2080A0A4`, `0x2080A0A6` | Rated clocks: query, information, control |
| `0x2080A030`, `0x2080A031` | Voltage-request gate: get, set |
| `0x2080A0A7` | P-state information with the idle power index |
| `0x2080A0B1` | Voltage model variables: information |
| `0x2080A0B5`, `0x2080A0B6`, `0x2080E0B7` | Voltage equations: information, control, set |
| `0x2080A0C8`, `0x2080E0CA`, `0x2080A0CC`, `0x2080A0CE` | Feedback controllers and policies |
| `0x2080A612`, `0x2080A618` to `0x2080A61C`, `0x2080E61B` | Power policies, see below |
| `0x2080A630`, `0x2080A632`, `0x2080E633` | Client power request |
| `0x2080A801`, `0x2080E802` | Idle power attributes: get, set |
| `0x2080B201`, `0x2080B213`, `0x2080F214` | Voltage rails: information, control, set |
| `0x2080B205`, `0x2080B207`, `0x2080F208` | Voltage devices: information, control, set |
| `0xB0CC0301`, `0xB0CC0302` | Profiler power control: request, release |

## Power and current limits

### Three numbers

Power policies have a request (CONTROL), an effective limit (STATUS) and bounds with a
default (INFO). They are different numbers. NVML's enforced limit is a fourth, and none
of them is measured power.

Power requests through `nvmlDeviceSetPowerManagementLimit` are the normal path. Requests
beyond the reported maximum, and cards where the NVML setter is missing, use the client
power request.

### Policy records

The four words in front of a CONTROL request's policy mask are a setting of the whole driver, usually 0, 0, 0 and 255.
Another program can change it. Druta does not judge a reading by them and writes back what it read.

The parameter size of the captured power GET, together with the command, identifies the
layout. The numbers are bytes; each pair is base / stride of the records.

| Command | GET packet / parameters | INFO, STATUS, CONTROL size | INFO records | STATUS records | CONTROL records |
| --- | --- | --- | --- | --- | --- |
| `20802612` | 2524 / 2456 | 5008, 14148, 2108 | 52 / 116 | 12 / 372 | 4 / 52 |
| `20802612` | 3548 / 3480 | 5520, 69148, 2124 | 60 / 132 | 100 / 2088 | 20 / 52 |
| `20802612` | 3548 / 3480 | 5392, 70684, 2124 | 60 / 128 | 100 / 2136 | 20 / 52 |
| `2080A612` | 3548 / 3480 | 5392, 70684, 2124 | 60 / 128 | 100 / 2136 | 20 / 52 |
| `2080A612` | 3676 / 3608 | 8236, 171048, 4432 | 88 / 216 | 104 / 5172 | 20 / 124 |
| `2080A612` | 3676 / 3608 | 7724, 149928, 4172 | 88 / 200 | 104 / 4520 | 20 / 116 |
| `2080A612` | 11740 / 11672 | 8620, 171048, 4432 | 88 / 228 | 104 / 5172 | 20 / 124 |
| `2080A612` | 11748 / 11680 | 8620, 172080, 4432 | 88 / 228 | 112 / 5204 | 20 / 124 |
| `2080A612` | 54420 / 54352 | 20000, 396024, 13840 | 204 / 252 | 156 / 5920 | 20 / 196 |
| `2080A612` | 54420 / 54352 | 8632, 190272, 6356 | 88 / 228 | 128 / 5772 | 20 / 184 |
| `2080A612` | 54420 / 54352 | 20512, 397048, 13876 | 204 / 260 | 156 / 5936 | 20 / 196 |

Where one GET has several layouts, reading INFO in each size decides. The source of truth
is `native/src/backend/power_layout_catalog.h`. The command family belongs to the key
because the same size means different records under `20802612` and `2080A612`. A STATUS
record at the wrong stride would falsify the effective limit that a write is checked
against, so bases and strides were solved from live data: types must agree with INFO, and
every effective value must lie inside its bounds.

INFO holds the type, unit, channel and minimum / default / maximum. The mask of occupied
policies is one dword; the size of a buffer says nothing about how many exist.

### Current limits

| Generation | Core policy | Type | Second policy |
| --- | --- | --- | --- |
| Pascal, Turing | 13 | `0x0B` | |
| Ampere | 13 | `0x0F` | |
| Blackwell | 13 | `0x12` | 14 |

Unit must be milliamperes. The normal maximum in Druta is the smaller of the driver's
maximum and 500 A for the core or 200 A for the other rail; XOC uses the driver's
maximum. A default above the cap stays reachable. Values measured on driver 580.97:

| Card | Default | Driver's maximum | One step above |
| --- | ---: | ---: | --- |
| TITAN Xp | 204.700 A | 218 A | 218.001 A refused, RM `0x1F` |
| TITAN RTX | 350.780 A | 390 A | 390.001 A refused |
| RTX 5080, core / other | 300 / 120 A | 5001 A | 5001.001 A refused |
| RTX 3070 Ti | 243 A | 270 A | |

5001 A is an API bound, not a rating of the chip.

GTX 770 and GTX 745 on 472.12 answer the modern current query with RM `0x56`, not
supported. The GTX 770 lists eight older policies in milliwatts; policy 7 is the board
limit (120 / 228 / 243 W) and policies 4 to 6 look like the input channels. Druta shows no
current sliders there.

### Client power request

The board limit that a user sets is the request of client role 1. Its record is bound to
exactly one native policy by comparing the role definition (`0x2080A61C`, which returns
one INFO record) with all INFO records. Bytes per operation:

| Client INFO | Client CONTROL / SET | Role | Native INFO | Native CONTROL | Native STATUS |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 2340 | 808 | 264 | 20512 | 13876 | 397048 |
| 2340 | 808 | 256 | 20000 | 13840 | 396024 |
| 1160 | 392 | 232 | 8632 | 6356 | 190272 |
| 1160 | 392 | 232 | 8620 | 4432 | 172080 |
| 1160 | 392 | 220 | 8236 | 4432 | 171048 |
| 1160 | 392 | 204 | 7724 | 4172 | 149928 |
| 900 | 388 | 136 | 5520 | 2124 | 69148 |
| 900 | 388 | 132 | 5392 | 2124 | 70684 |
| 644 | 388 | 120 | 5008 | 2108 | 14148 |

The last three belong to the compact record family; the `20802612` drivers use the
commands `2080261x` and `2080263x`. The role GET is one selector plus one INFO record, so
its accepted size gives the record stride.

After a SET Druta reads the client and the native record again. With a version `0x30`
firmware table the driver recalculates other policies from the board request; those words
are checked and pinned values are written again. With version `0x40` every other byte
must stay the same.

What was seen with requests above the reported maximum, all idle:

| Card, driver | Request | Effective board limit | Effective core current |
| --- | ---: | ---: | ---: |
| RTX 2080 SUPER, 431.60 | 400 W of 350 W | 360.938 W | 324 A |
| RTX 2080 SUPER, 472.12 | 400 W | 360.938 W | 360 A |
| RTX 2080 SUPER, 621.01 | 400 W | 412.5 W | 378 A |
| GTX 1060 6GB, 576.80 | 250 W of 200 W | 250 W read back | |
| RTX 5080, 621.01 | 999 W | 450 W in the policies below | |

So an accepted request is not a higher limit everywhere. On an RTX 3070 Ti the native
effective value followed `round(request_mW * 33 / 32) modulo 2^20`: it wraps at high
requests while NVML shows the full number.

Above the reported maximum the driver also raises coupled current policies beyond their own
maximum. On a TITAN Xp this could throttle the card
([details](driver-compatibility.md#power-and-current)). After a board request Druta therefore
returns every current policy that has no name in the table above to its maximum, except on
Turing and Ampere, where the higher derived current is useful headroom.

A policy SET that the driver refuses can hold the core clock down until it accepts another
one, although the requests read back unchanged. Seen on a TITAN Xp: 1404 instead of about
1900 MHz. After a refusal Druta sends the unchanged request of one other current policy.
[Measurements](https://github.com/Thermetery-Technology-Co-Limited/Druta/blob/e0531d7/experiments/titan-xp-refused-set-20261203/README.md)

### Policy arbitration and weights

STATUS also lists, for each policy, the votes of numbered clients and the result. Druta
shows the client numbers because their names are unknown. The layout is understood for
firmware table versions `0x30` and `0x40`. The board request appears as votes of client 8
in other policies, linked by the relationship table of the BIOS. For integral policies
the effective limit is `floor((request * upper + 2048) / 4096)`. Reads right after a write
can combine a new request with old votes; three equal reads confirm the result.

### Shunt modifications

The driver knows no per-rail power, only the total in watts and shares in per mille. The
shunt factor in Druta multiplies the displayed values by `R_original / R_effective`. It
does not change what the firmware sees.

## Voltage in the P-state table

`NvAPI_GPU_GetPstates20` (`0x6FF81213`) lists voltage entries for each P-state and, from version 2, one
overvoltage list for the whole card. Each has an editable flag, a delta in microvolts and the range of that
delta. `NvAPI_GPU_SetPstates20` (`0x0F4DAE6B`) takes a request with only that entry in it; the overvoltage
request has no P-states. Druta offers the entries of domain 0, the core. It leaves out entries that are not
editable. On a GT 710 the listed voltage went from 887.5 to 925 mV with a delta of 37.5 mV, so it includes the
delta. GPU-Z showed 1.1 V in P0 and the owner saw no change; what sets that voltage is not known.

The drivers have no call for memory, PLL or PCIe voltage. 342.01 and 391.35 only know the registry
value `RmHighFbvddqAlways`, read when the driver starts. Without it, the driver keeps the memory at its
higher voltage only for GDDR5 of memory vendor code 1; 0 never does, any other value always does. Only the memory
clock change of Fermi uses it, so the override editor offers it there and nowhere else. The driver
does not report the result.

## Voltage rails

### Rail limits

| | Getter, setter | Version, size |
| --- | --- | --- |
| Offsets | `0xA3070DB0`, `0x87C55C8A` | V2 `0x20AC8`, V1 `0x10AC8` on older drivers |
| Reported limits | `0x5D0634EE` | V1 `0x10AC8` |

Rails are selected by a mask: 1 is NVVDD, 2 MSVDD. They are read one at a time, because a
mask with an absent rail fails as a whole. Each rail has signed offsets in microvolts:

| Word | Name | Effect |
| --- | --- | --- |
| 0 | REL, reliability | Upper limit in normal operation |
| 1 | ALT, alternative reliability | Second upper limit |
| 2 | OV, overvoltage | Absolute upper limit |
| 3 | VMIN | Lower limit |
| 4, 5 | VCRIT low, high | Stored and read back; no effect found |

The voltage boost percentage adds its share to REL. The offsets are exact; the reported
limits are rounded to the voltage step of the card and may differ by a step or two, which
is not an error. The limit a user sees is the reported limit at the first read of the
session plus the change of the offset, never a table by generation. Measured zero-offset
values, in mV:

| | TITAN RTX | TITAN Xp, 580.97 / 472.12 | RTX 5080 |
| --- | ---: | ---: | ---: |
| REL without boost | 1068.75 | 1062.5 / 1068.75 | 1040 |
| ALT | 1093.75 | 1093.75 | 1060 |
| OV | 1125 | 1200 | 1200 |
| VMIN | 650 | 650 | 800 |
| Boost at 100 % | 25 | 31.25 / 25 | 20 |

RM layouts of the rail packet:

| Packet / parameters | GET, SET | Record |
| --- | --- | --- |
| 1104 / 1036 | `0x2080B213`, `0x2080F214` | Type 5, six offsets, one validity word |
| 976 / 908 | `0x2080B213`, `0x2080F214` | Type 2, six offsets |
| 716 / 648 | `0x20803213`, `0x20803214` | Type 1, four offsets |

Behaviour on the cards tried:

- Both TITANs reported 1112.5 mV when REL and ALT were raised to 1125 mV **and** a V/F
  point above the old limit was in use. A raised limit alone changes nothing. The value
  comes from the driver, not from a multimeter.
- TITAN Xp on 472.12 applies a new VMIN to the idle voltage only with the second write;
  Druta sends the same value again.
- On an RTX 5080 all six words worked with 617.14 and 617.42. With 621.01 the driver
  returned success and ignored them. Druta notices this in the read-back and says so. The
  equation controls below still work there.
- Some old drivers send a packet of none of these sizes. If nothing was written, Druta can
  use the NVAPI setter V1 directly for the NVVDD record of a Pascal or Volta card.
- Volta has not been tested on a card. `nvapi64.dll` 391.35, which also runs TITAN V, handles rail
  limits, reported limits and clock control with one code path for every generation, and takes only V1.
- The value `FixBlackScreenIssue` in the adapter's registry key decides whether the
  driver lowers REL of the MSVDD rail by 50 mV at start: 1 forces it, 2 suppresses it,
  absent leaves it to the BIOS.

### Voltage equations

The limits come from equations in the BIOS that the driver loads. INFO (`0x2080A0B5`,
0xE0408 bytes) and CONTROL (`0x2080A0B6`, 0x100408 bytes) share a header of 0x408 bytes with
a mask of 8192 bits; the rows are 0x70 and 0x80 bytes. SET is `0x2080E0B7`.

| Role | Equation | What Druta changes |
| --- | --- | --- |
| OV, VMIN | Constant (native type 3) | Both clamps and the constant, float32 microvolts at +4, +8, +16 |
| ALT | Constant that points to the REL chain | The same three; the value is an addend to REL |
| REL | Polynomial (native type 6) | Upper clamp at +8, or both clamps to fix it |

The live panels change the loaded equation until the driver restarts; the registry editor
changes the stored one. An equation that other equations or clocks also use is refused.
A REL clamp may have no effect if the polynomial lies below it; the reported limits show
the result. On an RTX 5080 the reported limits moved in 5 mV steps: 1199 mV requested for
OV gave 1195, and VMIN 801 gave 805. The evaluated V/F curve shifted for a few seconds
after a write and came back by itself.

**Independent offsets.** A separate constant is placed before the REL, ALT, OV or VMIN
equation, so that one limit moves without the others. This needs free slots in the table
and one GPU restart. A driver restart sets the offsets to zero.

**Voltage device.** `0x2080B207` holds a switch delay in microseconds for each PWM device
(type 3) at row +4; 128 to 129 and back was accepted for all four devices of an RTX 5080.
Whether modern firmware uses it is unknown.

**Voltage-request gate.** `0x2080A030` reads and `0x2080A031` sets one Boolean that admits
voltage requests of the host. It sets no voltage.

**V/F policy.** Bytes in the header of the clock domain control turn the monotonicity and
smoothing checks of the curve on and off (`0x2080901B` read, `0x2080D01C` write, 0x83C
bytes). The driver can refuse this with RM `0x56`, depending on how it started; the
registry value `RMClkVfOverride` changes the start.

### Silicon model

Speedo and IDDQ describe the speed and leakage of the chip and enter the voltage
equations. They are fused values; a registry value substitutes them at driver start:
`RMHwSpeedoOverride`, `RMHwSpeedo1Override`, `RMHwSpeedo2Override`,
`RmPmgrIddqNvvddOverride`, `RmPmgrIddqMsvddOverride`. NVAPI reports them in INFO `0xB9DA41D6` and CONTROL `0x5D387298`
as rows of type 13. The number is used as it is, without
the scale the driver reports. Doubling NVVDD IDDQ on an RTX 5080 lowered REL and ALT of
both rails by 120 mV.

## Power saving

These requests last until Druta releases them or the driver restarts. What is verified is
the driver's bookkeeping, not that a part of the chip was really gated and not a saving.

Attributes are read with `0x2080A801` and set with `0x2080E802`. Both use 0x404 bytes: a
count, then rows of 16 bytes with type, index, attribute and value.

| Control | Interface | Verified by |
| --- | --- | --- |
| Graphics power gating (ELPG) | Profiler object `0xB2CC`, request mask `0x40`, release `0xC0` | Type 3 attributes `0x48`, `0x49`: reason bits |
| Engine clock gating (ELCG) | Profiler, disable 1, enable 2, release 3 | Type 10 attributes 1 and `0x801`: engine masks |
| Block clock gating (BLCG) | Profiler | Registers of the chip family |
| Second-level clock gating (SLCG) | Profiler, `0x10`, `0x20`, release `0x30` | Registers of the chip family |
| Individual inhibits | Type 3 attribute `0x37`, a shared count | Reason bit 0 in attribute `0x48` |
| Idle threshold | Type 3 attribute `0x3A`, microseconds | Raw pair from `0x20801706` and attribute `0x4C` |
| Adaptive policy | Type 4 attribute 10 | The same attribute; other reasons can hide a change |
| DIFR | `0x20802801` | Reason bits of controller 9 |

Controllers for the inhibits and thresholds: 0 GR, 4 MS, 10 DIFR SW-ASR, 11 DIFR CG,
12 NVDEC, 13 NVENC, 14 OFA, 15 NVJPG.

- ELPG and the individual inhibits are counts that other programs share. Druta releases
  only what it requested, so a feature can stay off after release.
- A profiler status of success also occurs for features that do nothing. A hold counts
  only when an independent value changes.
- Enable is offered for ELCG and SLCG only, where a second object's opposite request is
  refused (`0x63`) and proves the hold. The enable paths of BLCG and ELPG can release
  another program's request.
- Setting a threshold can also change the adaptive policy, and the reverse.

Register witnesses for BLCG and SLCG are tables of the chip family, selected by the
architecture and implementation number of the chip:

| Family | Architecture | BLCG registers | SLCG registers |
| --- | --- | --- | --- |
| Turing | `0x160` | 5 | 1 usable (15 others read as `0xFFFFFFFF`) |
| Ampere | `0x170` | 5 | 3 |
| Ada | `0x190` | 5 | 3 |
| Blackwell | `0x1B0` | 4 | 13; four of them answered `0xBADF1002` |

The Blackwell row was exercised on an RTX 5080 with 617.42. The other three come from the
driver's tables and have not been run on hardware.

**PCIe link speed.** `0x20801805` requests a generation; `0x20801823` (selectors 3, 4, 7, 8)
returns the capability and the present state of the card and of the root port. Druta
accepts a change when target, both link speeds and both widths read back as expected.

**No working control exists** for PCIe LTR (`0x20801818` returns success and changes
nothing), ASPM (the public command would force L0s and L1), SM idle slowdown and the VAT
bits of the profiler (accepted without an action).

## Registry and BIOS overrides

The driver reads values from the software key of the adapter when it starts. Two kinds
matter here: named switches, and records that replace bytes of the BIOS image after it was
read from the card.

### Image records

The values are named `romOverrideXX`, numbered in hexadecimal. A record holds 10 bytes of
header and up to 246 bytes of data; the driver reads at most 256.

| Bytes | Content |
| --- | --- |
| 4 | VBIOS version of the target, big endian |
| 1 | OEM version |
| 4 | Offset in the full image, little endian |
| 1 | Length |
| up to 246 | Replacement bytes |

Records are applied in order without a gap in the numbers. `EnableGpuFirmware` stays as it
is. Before anything new is added, the existing records must reproduce the running image.

A write goes through a mutex per adapter and a receipt that is saved first. Undo puts back
only what Druta changed; if a third party changed the same value, that is reported as a
conflict. After the restart a new process reads the image and the driver's tables and
compares both with the plan. An equal image proves that the change was loaded. Fields
without a second read-out are marked experimental.

### Named switches

| Value | Effect | Read back |
| --- | --- | --- |
| `RmPerfLimitsOverride` | Bits 1:0 skip limit updates, bits 3:2 reuse cached limit calculations; 0 inherit, 1 off, 2 on | PERF control bytes 0x4C, 0x4D |
| `RMClkVfOverride` | Monotonicity and smoothing of the V/F curve | `0x2080901B` header |
| `RMEnableOverclockingAllPstates` | Core and memory offset fields become editable in P1 to P8 | Pstates20. A +1 MHz request at P1 was accepted and had no effect |
| `FixBlackScreenIssue` | See [Rail limits](#rail-limits) | Rail offsets |
| `RMHwSpeedo*`, `RmPmgrIddq*` | See [Silicon model](#silicon-model) | Active and override value |

Tried and not offered: `EnableCoreVoltage=0` did not change the flag it names;
`RmFan2XOverride=1` made all fan controls unavailable until it was removed.

### BIOS tables

| Table | Pointer in BIT P | Facts |
| --- | --- | --- |
| Power policies | +0x2C | Version `0x40` classes 1 to 16 are the driver's classes 0, 3, 4, 27, 28, 17, 18, 19, 20, 31, 30, 33, 32, 34, 36, 35. For driver classes 17 and 18 the effective maximum follows the rated value |
| Fan coolers, policies | +0x58, +0x5C | Duty as percent, loaded as Q16; PWM frequency in Hz, 24 bits; temperatures in 1/32 °C, loaded as Q8. Policy INFO byte 13: 1 duty mode, 0 RPM mode |
| Thermal | +0x50 | Maximum operating temperature in whole °C, checked through NVML |
| Voltage rails, equations | +0x68, +0x20 | See [Voltage equations](#voltage-equations) |
| Clocks, clock programming | BIT C +8, +0xC | Turing: version `0x35`, see [Temp Boost on RTX 20](#temp-boost-on-rtx-20) |
| Factory clocks | +0x98 | Array A holds the factory offsets of core and memory, array B the rated base and boost clock. A core offset also moves XBAR where the driver links them |
| Clock controllers, policies | +0xA8, +0xAC | |
| Idle power index | +0x74 | Which entry each P-state uses |
| GR and MS power gating | +0x80, +0x84 | The MS table declares its own row length: 16 bytes on one ROM, 15 on another |
| DIFR | +0xE8 | Entry enable and three sub-features |

Idle power rows can be disabled, never enabled, because the driver's use of the disabled
rows is not understood. Disabling the last row of a kind can also turn off a dependent
feature; the preview lists every possible result and the check after the restart requires
one of them completely.

The rows and fields are read by `native/ui/overrides/bios_fields*.cpp`. The layouts of
the power, fan and clock tables are adapted from
[NVIDIA VBIOS Vix Editor](../../THIRD-PARTY-NOTICES.md).

Right after a restart some driver tables differ for a few seconds and then settle. A check
therefore reads several times; it never writes twice.

### Temp Boost on RTX 20

Turing has no object directory as Blackwell has, so `bios_fields_core_curve_v35.cpp` follows the tables themselves:
the clock table (BIT C +8) names a row of the clock programming table (BIT C +0xC) for each clock, that row names a V/F
equation, and the equation table (BIT P +0x20) holds the formula. The layouts agree with the headers of NVIDIA's nvgpu
driver and with the BIOS of an MSI RTX 2080 Ti.

The formula of the core clock is a sum of terms of which some take the GPU temperature, and some the product of the
temperature and another value. For one fixed temperature a term of the first kind is a constant, and one of the second
kind is the other value with a scaled factor. Druta writes exactly that and leaves the temperature variable alone,
because the voltage limits use it too. The fixed temperature is the lowest at which the formula no longer holds the
clock back for a cold chip: 35 °C in that BIOS. Druta makes the change only if no other clock and no rail limit uses an
equation that it would change, and if it knows every term of the formula.

An independent calculation of the changed BIOS gave the factory curve at 35 °C to within 0.00002 MHz for all voltages,
temperatures and speedo values tried. The change was never run on a card.

## What Druta does not do

- It does not flash a VBIOS.
- It does not use `nvidia-smi -dm`; switching these cards to TCC removes the display.
- It does not write GPU registers. Direct register access is read only and goes through
  the driver, except for [memory timings](../guide/timings.md), which are written through
  nvtune's separate kernel driver after you started it.
- It does not decide by driver version. The driver numbers in this document say where
  something was measured.

## Radeon cards

`radeon_backend.cpp` is a second backend beside the NVIDIA one; a router opens the one whose list
has the chosen slot.

**Settings and readings** use ADL (`atiadlxx.dll`): Overdrive 8 for the settings, PMLog for the
readings. Druta loads the copy in the folder of the driver in use and only then the one in
System32. Installing an older driver over a newer one leaves the newer library in System32, which
lists the card but refuses every request about it. Writes need the RDNA 3 chip family (145) from
`ADL2_GcnAsicInfo_Get`. The number of fields comes from the driver at each read (77 and 76 in the
two lists of Adrenalin 25.10.2).

**SOCCLK and FCLK** use the mailbox of the SMU, C2PMSG 66, 82 and 90, at offsets 0x58A08 (message),
0x58A48 (argument) and 0x58A68 (answer) of the register block. Messages 0x19 and 0x1A set the soft
minimum and maximum, 0x1D and 0x1E read the range; SOCCLK is clock 1, FCLK is clock 3. The registers,
the two set messages and the clock numbers were read from `amdkmdag.sys` of Adrenalin 25.10.2, whose
own interface for programs reaches neither clock. They agree with AMD's headers for Linux
(`smu_v13_0_0_ppsmc.h`, `smu_v13_0_7_ppsmc.h`), which the two range messages come from. The driver uses
the mailbox too, without a lock that another program could take. Druta waits for an answered mailbox
before it sends, reads the message back after the answer, and repeats a request that was overtaken.

The argument register then holds the clock that the firmware took. On an RX 7900 XTX (firmware
0.78.129.0) requests for 2327, 2352 and 2402 MHz on FCLK were answered with 2301, and 1526, 1551 and
1601 MHz on SOCCLK with 1500; those are the ends that 0x1E reports. The hard maximum (0x1C) gave 2301
for FCLK and refused SOCCLK. The ends come from the power table. The driver gets that one from the
firmware ("not applicable since scpm mode is allowed! Must query pptable from PMFW instead"), so a
changed table from a program or the registry is not used.

**Running SOCCLK and FCLK.** Where PMLog lacks sensors 3 and 44, as on the RX 7900 XTX with 25.10.2, Druta takes them
from the firmware's metrics (`SmuMetrics_t`, table 5), which the driver has written to card memory for each of its own sensor
readings. Druta sends nothing: it watches messages 0x0E, 0x0F and 0x12 for the place and reads the table there. The edge, hotspot
and memory temperatures in it have to match the driver's, or the clocks are not shown.

**Clock generators, read only.** On that card the clock blocks can be read. FCLK has its own PLL in CLK4 (dword 0x1B037: 80.04 times
50 MHz, divided by 2, is 2001 MHz, and its counter at 0x1B0C9 says the same). The 1285 MHz of SOCCLK fit 4500 MHz in CLK0 divided by 3.5
(0x16C6C). Whether these registers take writes from the PC was not tried. The firmware changes them together with the voltage, and
a wrong clock can stop the whole PC, so Druta does not write them.

**Core voltage** ends at Overdrive 8's own range, 700 to 1150 mV on that card: ADL answered 1155 and
1200 mV with success, and the setting stayed at the value before.

**Voltage regulators** (`radeon_regulator.cpp`) are an MP2857 at I2C address 0x22 (VDDGFX) and MP2856 chips
at 0x24 (VDDSOC on page 0, VDDUSR on page 1) and 0x26 (VMEM, VDDCI), on bus 0 of the SMU. The places of the
values, the offset ranges and the meaning of the gain are from fpsflow's `rdna3e.sh` and `rdna3p.sh` for Linux:

| Page | Register | Content |
| --- | --- | --- |
| any | 0x00 | Page; Druta leaves 0 |
| 0 | 0x9A | Identity: 0x5702 is MP2857, 0x5602 is MP2856 |
| 0, 1 | 0x23 | Offset in bits 0 to 8, two's complement, 5 mV per step |
| 2 | 0x08, 0x18 | Current gain in bits 0 to 10 for the two rails; a lower gain reports less current |
| 0x2A | 0x08, 0x18 | The stored gain, which the chip starts with |
| 0x2A | 0x28, 0x38 | The original gain, which 100 % is |

Other bits are kept. Druta never sends the command that stores values.

- *Write.* `ADL2_Send` with escape 0xC000AD hands an I2C write to the driver, which gives it to the SMU as
  table 9 (`SwI2cRequest_t`). `ADL2_Display_WriteAndReadSMUI2C` always takes bus 1, where these chips are not.
  The word at offset 36 of `ADL2_Send`'s packet must be 0, or the library refuses the call.
- *Read.* The driver has no request for a write, a repeated start and a read, which these chips need.
  After each transfer it waits 3 ms while it holds its lock for the SMU. Druta uses that pause of a harmless
  page selection: it finds the request of the driver in card memory through the addresses in messages 0x0E
  and 0x0F, checks that it is byte for byte the one just made, puts its own read there and sends message
  0x13 again. Two reads with different fillings must agree. If the pause is missed, Druta tries again.
- *Check.* Before a write Druta reads the identity and the page again; afterwards it reads the value
  back. If one rail fails, the ones already written return to their values from before.

The message and table numbers are the same in AMD's headers for SMU 13.0.0 and 13.0.7. The engine registers of
the I2C bus (CKSVII2C0) can be read, but writes from the PC have no effect.

**Register access** uses InpOut's driver `inpoutx64.sys` without its DLL: device `\\.\inpoutx64`, request
0x9C40201C maps physical memory and 0x9C402020 unmaps it, both with 32 bytes (section handle, size,
physical address, address of the view). Druta maps the one page with the mailbox. It installs the file as
service `DrutaInpOut`, started on demand, and removes both when the port closes. A copy of the driver
that runs already is used and left alone. Only that second way was tested; the installation was not.

**The ends of SOCCLK and FCLK** come from the power table, which AMD signs. AMD's overclocking table for RDNA 3 has no
field for either clock. The driver can load another table, but checks for a signed one; the two signed tables inside
Adrenalin 25.10.2 are for Navi 33 and end at 1500 and 2300 MHz as well.

**Profiles** (`radeon_profile.cpp`, format `druta-radeon-tune`) hold the Overdrive 8 fields by name, the last requested
SOCCLK and FCLK limits, and the regulator offsets and current scale. A load goes: checks without a write, offsets that rise,
driver settings, clock limits, offsets that fall and the current scale. After a failed step the earlier ones are
taken back in reverse order.

**Tested** on one RX 7900 XTX with Adrenalin 25.10.2: all readings and settings, writes of the power
limit and the core voltage, the mailbox with limits for both clocks, and all reads of the voltage
regulators (they agree with a separate program). A gain of 100 % on all rails was
written and confirmed. `druta-ui-radeon-test --live-offset` moved VDDGFX by 5 mV at idle, four rounds of about 60
samples each: the output that the MP2857 measures (register 0x8B, steps of 3.9 mV) was 684.5 mV at -5 mV,
691.6 mV at 0 and 694.2 mV at +5 mV, with the same voltage command. Larger offsets, the offsets of the other
rails, and cards whose memory is wholly visible to the PC (Resizable BAR) were tested against a stand-in only. What a limit does to
performance was not measured. The other writes are tested against stand-ins only.
