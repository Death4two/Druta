# Voltage controllers over I2C

On some boards the voltage controller is connected to the GPU's I2C bus. Druta
can then read it and, for known parts, change its output directly.

This bypasses the limits of the GPU and its driver. A wrong value can destroy the
card. Druta restores what it changed when you close it normally. After a crash, a
driver restart or a forced exit the settings stay in the controller, even across a
reboot, until you restore them or cut the power. Close other programs that use the
same controller first.

## Supported controllers

| Controller | Control | Range (with XOC) | Step |
| --- | --- | --- | --- |
| Nuvoton NCT3933U | Three current outputs that shift rails | Whole range of the part | 10 or 20 µA |
| onsemi NCP4206 | Absolute voltage target | 600 to 1281 mV (1600) | 6.25 mV |
| uPI uP9512R | One offset for five load states | 0 to +50 mV (+150) | 10 mV |
| MPS MP2888A | Offset, or manual voltage command | -200 to +100 mV offset (whole range of the part) | 6.25 mV |
| MPS MP29816 | Core and memory offset; MSVDD voltage where an MP2988 sits beside it | see [below](#mp29816) | 5 and 6.25 mV |
| EVGA iCX (Ampere) | Core and memory voltage, frequency, protection, loadline | see [below](#evga-icx) | |
| Overclocking boards from GTX 200 to RTX 30 | Core, memory, PCIe/PLL, MSVDD and others | see [below](#overclocking-boards) | |

Finding a controller does not prove which rail it feeds. That takes board
knowledge or a meter. Many boards do not connect the controller at all, so an
empty scan is a normal result.

## Connect

1. Turn on **XOC + Rail + I2C**. This alone does not touch the bus.
2. **IC to scan** is preselected from the board maker in the card's BIOS (Galax, ASUS, EVGA, MSI).
   Such a scan starts with that controller and goes on to the others if it is not there. A controller
   you choose yourself is the only one searched.
3. Press **Connect / Scan**. Druta first tries the route it remembers for this
   card. **Full scan** ignores it and searches everything. Scanning only reads;
   **Cancel discovery** stops it.
4. If several candidates answer, select one.

**Auto connect** does this by itself each time a card opens: it tries the remembered route, then the
controllers known for the board maker, and searches no further. It only reads, so **XOC + Rail + I2C** still has
to be on before a voltage can be changed. Druta remembers the choice.

**Advanced routing** (Focused: on the **Voltage** page) probes a port and address you type in.

## Verify, Apply, Restore

Most controllers must be verified once per session. **Verify response** makes
small real writes at a held operating point, checks that the controller's own
voltage reading follows, and restores the entry value. If the reading is too
noisy, does not follow, or cannot be restored, Apply stays locked. Changing the
GPU, the controller or the route, or scanning again, clears the result.

Then move the slider and press **Apply** on that row. The readback shows the
stored request. The voltage shown beside it comes from the controller and is not
a calibrated measurement.

**Release / restore captured state** puts back what Druta found when it
connected. Turning off **XOC + Rail + I2C** and closing Druta do the same. If the restore
fails, Druta stays open and offers it again. When it fails twice in a row, Druta
asks whether to close anyway.

A verified response at one operating point says nothing about stability.

## NCT3933U

This chip pushes or pulls a small current into a voltage divider, like a manual
feedback mod. ASUS uses it on several cards.

**Raw outputs (µA)** shows OUT1 to OUT3 as signed currents: positive is source,
negative is sink. What a current does depends on the board. On one ASUS Strix /
Poseidon board OUT3 fed the GPU, OUT1 the memory and OUT2 the PEX/PLL rail;
-10 µA raised them by 10, 10 and 66 mV.

**GPU / memory / PEX-PLL (mV)** shows the same outputs in millivolts for this
wiring. Choose it only after you confirmed your board with a meter.

The chip cannot measure voltage, so there is no Verify. Use **Read settings**, and
**Zero** or **Zero all outputs** to clear it.

## MP2888A

Two recipes control the same chip:

- **MP2888A (ASUS Turing)** adds an offset to the voltage the GPU asks for.
- **MP2888A (ASUS Ampere)** sets a manual voltage. Druta first clamps the graphics
  clock to its minimum and tests two commands. **Restore** gives control back to
  the GPU and then removes the clamp. Manual voltage is never stored in a
  profile. When Druta finds the chip already in manual mode, for example after a
  crash, it chooses this recipe, and **Auto** ends that mode.

The names say where a recipe was measured; they do not limit it to those boards.
Each needs its own Verify. On the RTX 2080 Ti reference board the bus links to
this chip are not fitted and had to be added by hand.

## NCP4206

**Voltage target** sets an absolute voltage. **Auto** returns control to the GPU.

## uP9512R

One value sets the offset of all five load states and enables them. **Reset**
clears all five and disables them; it can only lower the voltage and therefore
needs no Verify. If the controller's bus lock is closed, Druta can only read.

## MP29816

On some RTX 50 cards (seen on an RTX 5080 ASUS Astral and an MSI RTX 5090). It feeds two rails, one
per page of its registers, and needs no Verify.

| Row | Range (with XOC) | Step |
| --- | --- | --- |
| Core offset (page 0) | -50 to +100 mV (-600 to +600) | 5 mV |
| Memory offset (page 1) | -50 to +100 mV (-100 to +400) | 5 mV |
| MSVDD voltage (MP2988 at `0x22`, if present) | 800 to 1200 mV (1600), or Auto | 6.25 mV |

- Another board can use the pages for other rails: start with +10 mV and watch the live values.
- Reading page 1 means switching the page, which is a write. So the memory row fills in after you tick
  **I2C rail**.
- **No write has been confirmed on a card yet.** On the RTX 5080 Astral the driver refused every one. Druta
  now also tries a second form of the request. If the driver refuses both, the message says so and nothing
  has changed.

## EVGA iCX

**Check iCX identity** takes the place of Verify. Every control has its own
**Apply**:

| Control | Range |
| --- | --- |
| NVVDD voltage request | 750 to 1150 mV, 1600 mV with XOC, 5 mV steps, or Auto |
| FBVDD voltage request | 1250 to 1450 mV, 5 mV steps |
| NVVDD and FBVDD switching frequency | 300 to 1000 kHz, 100 kHz steps |
| NVVDD and FBVDD overcurrent protection | Enable or Disable |
| NVVDD loadline | Level0 to Level15 |

**Auto** releases only the NVVDD request; FBVDD has no Auto. Each write first
holds the graphics clock at its minimum. That hold ends when the captured state is
restored.

**Save current iCX preset** stores the controller's present state. **Load iCX
preset** and **Restore captured iCX settings** only stage values; **Apply iCX
preset** writes those that differ and stops at the first failure. Presets are
never applied automatically.

The ranges are input limits, not tested safe values. Close EVGA Precision or
Classified before you apply anything.

## Overclocking boards

These boards have voltage controls of their own. Each row is one rail with its own
**Apply**. The ranges in brackets need XOC.

| Choose | Cards | Rails |
| --- | --- | --- |
| Volterra VT1165 | GTX 200 (Tesla) with this chip | Core 900 to 1250 mV (1700) |
| CHL8318 / MSI Lightning | GTX 400 to 900 with this chip | Core 800 to 1300 mV (2000). MSI, GTX 600 and 700: also memory, and PCIe or memory controller (VDDCI) |
| EVGA Classified | EVGA Classified and K\|NGP\|N, GTX 500 to 900 | Core 800 to 1300 mV (1650 or 1850), memory, PCIe |
| ASUS ROG | GTX 600 to 900 | Offsets for core (+600), memory (+600), PCIe and PLL (+300), 3.3 V (+200). Nothing below zero: on a GTX 780 Ti a negative PCIe offset raised the voltage |
| ASUS ROG | MATRIX GTX 285, and other ASUS cards of that generation with a uP6208 | Core offset -250 to +150 mV (+600). MATRIX GTX 285 also memory offset -100 to 0 mV (+100); its memory already runs at about 2.05 V, so raising it goes to about 2.15 V |
| ASUS ROG | Other ASUS cards up to RTX 30 with a uP9505 or IR35217 | Core offset -100 to +100 mV (+600) |
| Galax HOF | GTX 600 and 700 | Core 800 to 1300 mV (1650), memory offset 0 to +100 mV (+400) |
| Galax HOF | GTX 750 Ti, 970 and 980 | Offsets for core (up to -50 to +100, +800) and memory (0 or up to -40 to +100, +400) |
| Galax HOF | Other GTX 900 to RTX 20 | Core from 800 mV (2000), memory offset 0 or -40 to +100 mV (+400) |
| Galax HOF | RTX 30 | Core 950 to 1200 mV (1600, or 2000 with the part's higher range), MSVDD 950 to 1200 mV (1600) |
| EVGA K\|NGP\|N RTX 2080 Ti | This card | Core 800 to 1200 mV (1600), memory 1200 to 1350 mV (1750) |

**Few of these have run on a card.** Users have tried the GTX 780 Ti ASUS ROG, the GTX 970 HOF
and the GTX 1080 HOF. Start with a small step and check it with a meter. Where the registers come from is in the
[README](../../README.md#where-the-board-voltage-registers-come-from).

- The retail BIOS of the 780 Ti, 970, 980 and 980 Ti HOF names NVIDIA as the maker. Druta then goes by the chips
  it finds.
- When a scan finds nothing, the message lists the card's ID, the addresses that answer on each port
  and, if none does, the driver's error. Include it in a report.
- An IR35xx offset counts from the setting Druta found when it connected, because boards start at different
  register values. If the board already starts at the lowest value, the offset cannot go below zero.
  After a crash with an offset applied, cut the power first, or that offset counts as zero.
- Where the board measures a rail itself, **Live voltages** shows it once a second with its lowest and highest
  value, as long as **I2C rail** is on. It is the controller's own reading, not a calibrated one. On the Galax
  boards with IR35xx the core reads in steps of 0.5 mV and the memory in steps of 15.6 mV. Where the
  register holds no valid memory voltage, the tile shows its raw content instead.
- Galax HOF boards with IR35xx, up to the RTX 20, also have:
  - **Load line trim**, -40 to +35 %: how far the core voltage drops under load.
  - **Switching frequency**, 250 to 1000 kHz (200 to 2000 with XOC). A higher one heats the power stages more.
  - **OVP** and **OCP**, not on the GTX 750 Ti. Turning one off needs XOC. The controller then no longer shuts
    down to protect the card, so a wrong voltage or a short can destroy it.
- There is no Verify. Druta checks the board maker, the generation and the chip, and
  reads every register back.
- No core or memory voltage above 2 V is accepted, except the memory of the MATRIX GTX 285, whose stock is above it. An offset row checks this where the
  board measures that rail.
- On **Auto** the core slider starts at the highest voltage the GPU can ask for. You can go lower, but the voltage
  is then fixed, and one that is too low for the clock crashes the GPU under load. If the driver's
  limit is above the normal range, as with an XOC BIOS, the row goes up to 100 mV above that limit without **XOC**.
- Voltage rises in steps of at most 25 mV. Where the board measures its output, Druta
  checks each step and goes back when the output reads higher than requested.
  It cannot check a core offset this way, because the GPU moves that voltage itself.
- **Auto**, **Stock** and **Zero** give one rail back; **Release / restore captured state** all.
  A value that was there before Druta changed anything, for example after a crash, does not come back once
  one of these buttons removed it.
- A profile that saves everything, such as a quick slot, also saves these settings. To load a voltage from it, tick
  **I2C rail** first; Druta then connects to the controller by itself. Values outside the normal range also need **XOC**.
  Profiles from older versions contain no board voltages: save them again.
- Switching **XOC** changes the ranges at once. It does not change a voltage that is already applied.

XBAR has no rail of its own on any generation. It runs from the core rail or from MSVDD.
PLL and PCIe voltage can only be changed on the boards above; the driver has no control
for them.

## Adding a controller

Register facts and the way to add a part are in
[I2C controllers](../reference/i2c-controllers.md).
