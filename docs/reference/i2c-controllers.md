# I2C controllers

Register facts behind the [I2C page](../guide/i2c.md), and how to add a part. The
code is in `native/ui/i2c_*.cpp` (one file per family), `native/ui/i2c_catalog.h`
(names) and `native/src/backend/i2c.cpp` (transport and permitted writes).

## Transport

Druta uses `NvAPI_I2CReadEx` (`0x4D7B0709`) and `NvAPI_I2CWriteEx` (`0x283AC65A`)
with the public
[`NV_I2C_INFO_V3`](https://docs.nvidia.com/nvapi/structNV__I2C__INFO__V3.html)
packet, 64 bytes on x64. Addresses in this document are seven-bit; the packet
carries `address << 1`. The Ex calls take 32-bit packets of unknown layout, so
32-bit builds do not use them.

- Every read uses a sentinel in the output buffer and checks the complete
  returned packet. A status of 0 alone does not prove that the driver filled it.
- Writes to `0x04` and `0x11` to `0x18` (password and nonvolatile commands) are
  refused for every part. Beyond that, each family has a list of permitted
  registers and payloads in `i2c_controller_payload`.
- A write whose outcome is unknown is never sent again. It is judged by reading
  the registers back.
- On Ada (NVAPI architecture `0x190`) the driver refuses ordinary one-byte writes
  to the uP9512R. There Druta sends a two-byte prefix `[register, value]` with
  `regAddrSize = 2` through `I2CReadEx` and reads one byte. Despite its name this
  call writes. The result is checked with ordinary reads.

- The CHL8318 shows most settings only through an index. Druta writes the index to `0xD1`
  and then reads one byte without a register address. Only address `0x46` may do this.

Discovery covers ports 0 to 7 and addresses `0x08` to `0x77` and only reads. There
is no filter on GPU model, board, VBIOS or driver version. An answer at an
address, or an address register, is not a proof of the model; matching a
controller does not tell which rail it feeds. The [board layouts](#board-layouts) are the exception:
they belong to one board maker, so Druta looks only at their fixed port and address, and only on
that maker's cards of the right generation.

## Nuvoton NCT3933U

[Datasheet, June 2013, Rev A2](https://mm.digikey.com/Volume0/opasdata/d220001/medias/docus/7434/NCT3933U.PDF).
Seven-bit addresses `0x10` to `0x15`.

| Register | Meaning | Druta |
| --- | --- | --- |
| `0x5D`, `0x5E` | Identification `0x39`, `0x33` | Read |
| `0x01` to `0x03` | OUT1 to OUT3: bit 7 set is source (positive), clear is sink (negative); bits 6:0 magnitude | Read, write one byte |
| `0x05` | Doubling per output, power saving (bit 6), reserved | Read, never written |
| `0x04` | Reading clears a watchdog flag | Never touched |

One count is 10 µA, or 20 µA for an output that is doubled in `0x05`.

Measured on one TITAN Xp on an ASUS GTX 1080 Ti Poseidon board (CG611P), port 1,
address `0x15`, with a meter:

| Output | Rail | -10 µA | Doubled step |
| --- | --- | ---: | ---: |
| OUT3 | GPU | +10 mV | +20 mV |
| OUT1 | Memory | +10 mV | +20 mV |
| OUT2 | PEX / PLL | +66 mV | +132 mV |

Negative current raises these rails. The values are not a property of the chip.

## onsemi NCP4206

[Datasheet](https://www.onsemi.com/download/data-sheet/pdf/ncp4206-d.pdf), Table
11. Documented address `0x20`.

| Register | Width | Meaning | Druta |
| --- | --- | --- | --- |
| `0x99` | 1 | Manufacturer `0x41` | Read |
| `0x9A` | 2 | Model `0x0208` (datasheet) or `0x3298` (seen on boards) | Read |
| `0x9B` | 1 | Revision; must not change while in use | Read |
| `0x20` | 1 | VOUT mode, must be `0x20` | Read |
| `0x21` | 2 | VID command, `1600 - (code - 2) * 6.25` mV, codes 2 to 198 | Write |
| `0xD2`, `0xD3` | 1 | Bit 3 of both selects the command instead of the GPU's VID | Write bit 3 |
| `0xD7` | 2 | Output voltage, LINEAR11 in volts | Read |

To enable, the command is written first and then both mode bits; to return to the
GPU the order is reversed. Verify runs at a stable P0 with constant clocks.

## uPI uP9512R

uP9512R-DS-F0000, November 2018, Table 8, pages 16 to 23
([product page](https://www.upi-semi.com/upisemi/products/ic/dc-dc-controller/multiple-phase-buck-controller/up9512r/)).
Usual address `0x25`.

| Register | Meaning | Druta |
| --- | --- | --- |
| `0x27`, `0x28` | Vendor `0x00`, device `0x2B` | Read twice |
| `0x0A[7:4]`, `0x0A[3:0]` | Offset for load state 0, 1; 10 mV per count, positive only | Write |
| `0x0B[7:4]`, `0x0B[3:0]` | Load state 2, 3 | Write |
| `0x0C[7:4]` | Load state 4; the low nibble is something else | Write high nibble |
| `0x2A[6]` | Enables the offsets | Write this bit |
| `0x2A[7,1:0]` | Test bits, must be zero | Druta refuses to write otherwise |
| `0x2C` | IMON input, 10 mV per count; not a current | Read |
| `0x2D` | Feedback voltage, 10 mV per count | Read |
| `0x39` | Bus lock; writes work only if it reads `0x94` | Read, never written |

The active load state is unknown, so the voltage guard uses the largest increase
of all five. The guard is 1200 mV, or 2000 mV with XOC. Verify needs a held P0 and
raises the offset in 10 mV steps up to 50 mV until the feedback reading follows
by at least one count and more than its noise; then it restores the four control
bytes. The core and memory clock do not matter for it.

On an RTX 4080 SUPER (port 2, address `0x25`) Verify passed with drivers 617.42 and
581.42, with a feedback rise of 20 and 30 mV for a +40 mV request. Ordinary writes
through `I2CWriteEx` failed on both. There is no known gain between request and
voltage. [Evidence](https://github.com/Thermetery-Technology-Co-Limited/Druta/blob/e0531d7/i2c/UP9512R.md)

## MPS MP2888A

MP2888A datasheet Rev. 1.1, 12/25/2018, pages 17, 30, 34 to 43;
[Linux driver](https://kernel.googlesource.com/pub/scm/linux/kernel/git/axboe/linux/+/fc2ce3ee106f2d53eb344f5c4963c897bbb21634/drivers/hwmon/pmbus/mp2888.c).
Usual address `0x20`.

| Register | Width | Meaning | Druta |
| --- | --- | --- | --- |
| `0xBE` | 1 | Low seven bits hold the part's own address | Read |
| `0x23` | 2 | VID offset in bits 7:0, signed, 6.25 mV; valid -111 to +112 | Write (offset recipe) |
| `0x21` | 2 | Voltage command, 6.25 mV per count | Write (manual recipe) |
| `0xE1` | 2 | Bit 4 selects the command instead of PWMVID | Write (manual recipe) |
| `0x24` | 2 | Maximum voltage in bits 8:0, 6.25 mV | Read |
| `0x8B` | 2 | Output voltage in mV | Read |
| `0x8C` | 2 | Current in the low 12 bits, 0.25 or 0.5 A by bit 3 of `0x44` | Read |
| `0x8D` | 2 | Temperature, 0.1 °C | Read |
| `0x78` | 1 | Status; bit 6 means output off | Read |
| `0x04` | | Password: one wrong use locks the bus until power is removed | Never |

The part has no usable model ID: `0x99`, `0x9A`, `0x9B` and `0x20` return a bus
error. Druta accepts a candidate only if the address, the reserved bits and two
rounds of readings are plausible. Beyond +112 the offset wraps to a negative
voltage. The current is not LINEAR11.

The offset does not act one to one near zero. On the RTX 2080 Ti reference board
the first 31 mV upward and 12 mV downward did nothing, then each step moved about
6.25 mV. That board needs two links fitted by hand to connect the chip.

Without XOC the offset recipe permits -200 to +100 mV and a predicted voltage up to
1200 mV. Its Verify steps are 6.25, 12.5, 25, 50 and 75 mV at a stable P0. The
manual recipe clamps the graphics clock, then sets two commands 25 mV apart and
back.

On an RTX 3070 Ti Strix (port 1, address `0x20`) at 405 MHz, commands of 1100, 1125
and 1100 mV gave 1.071, 1.097 and 1.071 V on a meter, and the controller reported
1067 and 1091 mV.

## MPS MP29816

[Linux MP2869-family driver](https://github.com/torvalds/linux/blob/master/drivers/hwmon/pmbus/mp2869.c)
and the public ElmorLabs EVC2 device profile. Usual address `0x30`.

| Register | Width | Meaning | Druta |
| --- | --- | --- | --- |
| `0xAD` | block | Device ID, bytes `04 16 A8 02 00` (count first) | Read |
| `0x00` | 1 | Selected page: 0 core, 1 memory on the MSI RTX 5090 | Selected for a transfer, then put back |
| `0x29` | 2 | Bits 12:10 select the voltage scale; 1 means 5 mV | Read |
| `0x8B` | 2 | Output voltage in the low 12 bits, in that scale | Read |
| `0x22` | 2 | Offset in bits 7:0, signed, 5 mV with scale 1 | Write low byte |

Other scales give telemetry only. For ports 0 to 2 the request can also name the port with `bIsDDCPort` 1 and a display
mask of `1 << port`. Druta sends the port form first and this one only when the driver refused the first and the
register is unchanged.

MP2988: identity `0x27` = `25`, `0x28` = `98`; voltage code `0x41` (9 bits, 6.25 mV), enabled by bit 0 of `0x43`;
output voltage `0x8B` in 12.5 mV steps.

On an RTX 5080 Astral (port 2, address `0x30`, page 0) the reading matched NVAPI's
within 5 mV under load. Driver 580.97 rejected every write, including writes of
the unchanged value: `NvAPI_I2CWriteEx` returned -1, and the RM commands returned
`NV_ERR_INVALID_STATE` or `NV_ERR_ILLEGAL_ACTION`. Whether the driver, the bus or
the controller refuses is not known.
[Evidence](https://github.com/Thermetery-Technology-Co-Limited/Druta/blob/e0531d7/i2c/MP29816-ASTRAL.md)

## EVGA iCX

Ampere only, port 1, address `0x2D`. All transfers are blocks with the byte count
first. The formats were found by observing EVGA Classified on one RTX 3090 Ti
Kingpin.

| Block | Meaning |
| --- | --- |
| `0xB1` | Identity, begins `05 FC 2D 13` |
| `0xB2` | Write gate; byte 1 `0xFC` is open, `0xFE` closed; opened with `04 C6 EB EA 15` |
| `0x19` | State of both voltage requests; bytes 1 to 3 NVVDD, 7 to 9 FBVDD |
| `0x10`, `0x18` | Set NVVDD, FBVDD: `03`, mode, then `mV / 5` as 16-bit little endian. NVVDD with mode and value 0 is Auto |
| `0x1C` with `0x13`, `0x1F` | Switching frequency state, set NVVDD and FBVDD, 100 kHz per count |
| `0x1B` with `0x12`, `0x1E` | Overcurrent protection state, set NVVDD and FBVDD, 0 or 1 |
| `0x1A` with `0x11` | Loadline state, set NVVDD, 0 to 15 |

FBVDD has no known automatic mode.

## Board layouts

`native/ui/i2c_board_voltage.cpp`. Where the registers come from is in the
[README](../../README.md#where-the-board-voltage-registers-come-from). Few of them have been confirmed on a card. All are on
port 1 unless noted.

| Board | Identity | Rails |
| --- | --- | --- |
| VT1165 (GTX 200), `0x70`, port 1 or 2 | `0x1A` = `0x0A` | Core: `0x15` to `0x18`, the four setpoints of the VID pins, 450 mV + 12.5 mV per code |
| CHL8318, `0x46` | plausible output at `0x8B` (LINEAR11) | Core: write word `0xD2`, first byte flags and VID bit 8, second byte VID bits 7 to 0; (VID + 1) x 6.25 mV; `20 00` is automatic. Read back at index `0x69` and `0x6A`. Flags `0x30` on EVGA and Galax, `0x38` elsewhere |
| EVGA with CHL8318 | index `0x38`: chip revision | Memory: `0x32` or `0x33`, PCIe: `0x31` (and `0x32`), word at `0x01` that counts steps |
| EVGA with IR35xx, `0x08` | `0x75` = `0x8B` or `0x91` | Core: VID in `0x79` bit 7 and `0x7A`; 6.25 mV, or 5 mV when `0x1C` bits 6:5 are 2 on the `0x8B` type. Output: `0x9A`, `0x9B` / 2048 V |
| EVGA with IR35xx, type `0x91` | the same | Memory: `0x0A` registers `0x8D` and `0x6A`; PCIe: `0x31` register `0x01`, eleven levels |
| Galax with IR35xx, `0x08` | plausible output | Core: `0x7A`, 12.5 mV; GTX 750 Ti, 970 and 980 `0x6E`, 5 mV per step from the code the board starts with (a GTX 970 HOF: 0). Memory: `0x30` register `0x01`, 20 mV per step, where that chip answers; else `0x6F`, 5 mV per step from its start code (a GTX 970 HOF: 7), but not on the 980 Ti. Up to the RTX 20: measured core `0x9A`/`0x9B` in 1/2048 V and memory `0x9C` in 1/64 V; load line trim `0x73` bits 7:4, signed, 5 % per step; switching period `0x2B` bits 4:0, (8 + bits 2:0) << bits 4:3 at 24 MHz; `0x7D` bit 2 OVP on, bit 5 OCP on (not in the GTX 750 Ti tool). The other bits of these registers are kept |
| Galax with CHL8318 | as above | Memory: `0x30` register `0x01`, 20 mV per step |
| Galax RTX 30, `0x21` core, `0x27` MSVDD | plausible output at `0x8B` | `0x21` command, `0x24` limit, 6.25 mV; `0x2A` bit 12 and `0xE1` bit 4 switch the override on |
| MSI Lightning | `0x08`: `0x92` = `0x43`, `0x8C` = `0x16` | Memory `0x62`, VDDCI `0x64`: 306.25 mV + 6.25 mV per code, 0 is stock |
| MSI Lightning with uP6262 | `0x30` answers | Memory `0x01`, PCIe `0x02`: 10 mV up to 63, from 64 down in 50 mV steps |
| EVGA K\|NGP\|N 2080 Ti, `0x20` core, `0x22` memory | `0xE1` = `0xC288` without the override bits `0x2010` | `0x21` command, 6.25 mV (memory + 4 codes); `0x24` limit on the core |
| ASUS ROG, `0x2C` | `0x1A` = `0x43`, `0x1B` = `0x10` | Offsets: core `0x3B`, memory `0x3C`, PCIe and PLL `0x3D`, 3.3 V `0x3E`; readings `0x24` to `0x27` |
| ASUS uP6208, `0x46`, ports 0 to 3 | Tesla, and `0xB2` = `0x01` with `0x0F` = `0x11` or board `82F9`/`82E8` | Core offset: `0x04` to `0x07`, the same value in each: sign in bit 7, 6.25 mV. On those two boards memory: `0x30` register `0x02`, coded like the uP6262 |
| ASUS uP9505, `0x44`, port 2 | `0x4A` = `0x29` | Core offset `0x0C`: sign in bit 7, 6.25 mV; works only while `0x27` = `0x9F` |
| ASUS IR35217, `0x30`, port 2 | `0xFB` = `0x5F` | Core offset `0xE1`: signed, 5 mV |

Galax boards carry the maker `1B4C`, except that the retail BIOS files of the 780 Ti and 980 Ti HOF carry NVIDIA's
`10DE:1051` and `10DE:1151`, as reference cards do. Up to Maxwell Druta accepts that ID too; on Kepler only with
the memory controller at `0x30`, because other boards have a CHL8318 as well.

Permitted writes are in `i2c_board_payload`. Two registers that form one value are written in the order
whose mixture stays between the old and the new voltage.

### Observed on cards

What was seen on a real card, observed externally when the user appleid offsets and recorded the offset and path then implemented into druta.

| Card, BIOS | Driver | Date | Seen with | Register and bytes | Before → after | Meter |
| --- | --- | --- | --- | --- | --- | --- |
| Galax GTX 970 HOF, 84.04.84.00.C2 | 391.35 | 2026-12-28 | Druta | Core offset `0x08`, `0x6E`: code 0 → 10 | set voltage 1.20 → 1.25 V | |
| Galax GTX 1080 HOF, 86.04.17.00.47 | | 2026-12-28 | Druta | Core `0x08`, `0x7A` | core reading rose to 1219 mV; Auto released it | |
| ASUS GTX 780 Ti ROG, 80.80.34.00.33 | 391.35 | 2026-12-28 | Druta | PCIe `0x2C`, `0x3D`: `0xFF` (-10 mV) | 1.04 → 1.3 V, so not offered | |
| MSI GTX 680 Lightning | | 2026-12-29 | Druta | Reads only, writes not tried | core reads 992 mV | |

## Adding a controller

Another board with a part listed here normally needs no code. Report what Druta
finds: card, driver, VBIOS, controller marking, port and address, whether the
board is modified, and the Verify log. An empty scan is also useful.

For a new part:

1. **Sources.** Use the public datasheet, manufacturer documents or open-source
   drivers, and cite revision and page. Do not use leaked or proprietary register
   maps. Record each command's width and encoding; one part can mix several.
2. **Identity.** Prefer documented model registers. Do not require values a board
   maker can program, and add no board, driver or GPU allowlist.
3. **Code.** Add a value to `I2cFamily` (`i2c_driver.h`), its name to
   `i2c_family_names` (`i2c_catalog.h`), a class that implements
   `ControllerDriver` in its own `i2c_<part>.cpp`, its factory function, and its
   dispatch in `i2c_session.cpp`. A part that only reports telemetry is welcome:
   leave its fields read-only.
4. **Writes.** Add exactly the registers and payloads it may write to
   `i2c_controller_payload`. Change only the understood bits, read back the whole
   register, and keep what is needed to restore the entry state after a partial
   failure. No password, page or nonvolatile writes.
5. **Verify.** Small steps at a held operating point, a response larger than the
   noise, and an exact restoration. A failed Verify must leave Apply locked. Do
   not enlarge the steps to get a pass.
6. **Tests.** Add `native/ui/tests/i2c_<part>_test.cpp` with a simulated bus:
   wrong identity, several candidates, failed read, wrong readback, failed
   restoration. Tests never touch a real GPU. Say in the pull request what was
   run on hardware and what was only simulated.

The [pull request template](../../.github/PULL_REQUEST_TEMPLATE/i2c_profile.md)
lists the evidence to include.
