# Per-domain clocks

Besides core and memory, a GPU has clocks for the crossbar (XBAR), system (SYS),
video and the host interface (HOST), which takes in the work the CPU sends. Druta offers
four ways to change them. Which one you see depends on the card.

| Method | Cards | Restart | Lasts |
| --- | --- | --- | --- |
| [Live offsets](#live-offsets) | Where the driver has a per-domain control table | No | Until the driver restarts |
| [XBAR/SYS ratio](#xbarsys-ratio) | RTX 50, where the driver lists the ratio | No | Until the driver restarts |
| [Setting a clock directly](#set-a-clock-directly) | Maxwell and older, where the driver has the call | No | Until the driver changes that clock |
| [Firmware clock controls](#firmware-clock-controls) | Pascal; Maxwell and older with a supported performance table | GPU only | Until the driver restarts |
| [BIOS power, current and voltage limits](#bios-power-current-and-voltage-limits) | Kepler and Maxwell | GPU only | Until the driver restarts |

## Live offsets

Each row adds an offset in MHz to one clock. The driver does not say which clock
a row moves, and drivers and generations differ, so Druta checks:

- **Known pattern**: the row and the card's counters match a behaviour that was
  measured before. The slider is ready to use.
- **Named by the driver** (RTX 50): the card's own driver table says which control is XBAR,
  SYS or VIDEO and gives it a range. The slider is ready to use. On an RTX 5090, lowering XBAR
  left XBAR as it was and raised SYS and VIDEO, as the tooltip of its row says.
- **Verify at P0**: the row is unknown. The check lowers it by 45 MHz for a
  moment, watches every clock and restores it. If a clock follows, the slider
  appears and is marked **Observed**. **Rising when this is lowered** means the clocks named
  there went up while the request was lowered.

A check needs **Unlock controls** and a steady P0. If the card is not in P0,
Druta takes a temporary hold at 950 mV or less. The additional memory offset has its slider
without a check, but needs **XOC**. In the **Clocks** menu:

- **Verify all clock offsets at P0** checks one row after another,
- **Stop after current clock offset** ends that run cleanly,
- **Recheck a known offset at P0** tests a row Druta already knows.

If a check could not clean up after itself, **Restore test** does it. Results are
kept until you change the GPU or refresh capabilities. A driver can also store an
offset without moving any clock; such a row stays unverified.

The **additional memory offset** is a second way to the memory clock, next to the normal
memory offset. The driver checks the normal one against the range in the card's BIOS. It does
not check this one, so Druta asks for **XOC**. What it does depends on the card:

| Card tested | Result |
| --- | --- |
| RTX 5080 | Same effect as the normal offset, and it stops at the same maximum (+3000 MHz) |
| RTX 5090 | +100 MHz has the same effect as +100 on the normal offset. Both at +100 give +200. Not tested past the normal maximum |
| TITAN RTX | Moves the memory clock, but not by the number you type |
| TITAN Xp | Goes past the maximum of the normal offset |

On RTX 50 it only adds to the normal offset, so Druta shows it there only while a value is stored in it.

On Turing, offset row 0 moves the core and everything that follows it, so an
XBAR offset is a shift against the core clock. Pascal has no live XBAR or SYS
offset; use the [firmware clock controls](#firmware-clock-controls) there.

## XBAR/SYS ratio

On RTX 50 the driver ties XBAR to the core clock, at about 0.9 of it. **XBAR/SYS
ratio** changes that link: 0.9000 gives about 2700 MHz at 3000 MHz core, and SYS, video and L2 follow XBAR. It is not an exact formula: voltage and other limits can
hold XBAR lower. In [another owner's test](https://github.com/ilya-zlobintsev/LACT/issues/1147)
on an RTX 5090 with the core locked at 2500 MHz, a ratio of 1.2 raised XBAR from 2237 to 2411 MHz,
not to 3000, and SYS rose with it. The control needs **Unlock controls** and **XOC**, and has its
own group, **Clock ratios**. **Initial** returns the value the driver listed when Druta first read
the card; it and **Undo** work without XOC.

Change it in small steps. SYS, video and other clocks can move with XBAR, and a ratio the
chip cannot hold can crash the driver or blank the screen. Restarting the PC should clear
it. Profiles leave it out, so it is never applied at startup. The slider's 0.8 to 1.2 is an
editing range, not a limit the card reported. Druta checks that the driver stored the
request; whether XBAR follows is for you to see on the XBAR tile.

## L2 on RTX 20

There is no L2 row. The BIOS of an RTX 2080 Ti lists ten clocks: core, XBAR, memory, SYS, HUB, video, PWR, DISP, PCIe
and HOST. None of them is L2, so the XBAR offset is most likely the control for the cache as well. This has not been
measured on a card.

## L2, HOST, HUB and PWR on RTX 50

- **L2 cache** has no control of its own. The driver's firmware uses the XBAR clock for it,
  so the XBAR offset and ratio are the L2 controls too. On an RTX 5090 the two clocks matched
  within 2 MHz under load.
- **HOST** has no control: the driver does not list one.
- **HUB** and **PWR** have no slider when the driver of your card allows an offset of 0 to 0 MHz
  for them. On an RTX 5090 a request was stored and the clock did not move. Their speed is still
  shown on the Monitor page. If another program left a request there, the row appears so that
  you can reset it.

## Set a clock directly

On Kepler and Maxwell, the rows **HOST, HUB, PWR, DISP, L2, XBAR, SYS and VIDEO clock (set MHz)**
ask the driver for a frequency at once, without a restart. A row appears when the card reports
that clock. They need **XOC**. Older cards have other clocks:

| Generation | Rows |
| --- | --- |
| Fermi (GTX 400 and 500) | GPC, MEM, HOST, HUB, LEG, PWR, DISP, L2, XBAR, SYS, VIDEO |
| Tesla (GeForce 8 to 300) | CORE, SHADER, MEM, HOST, VIDEO, DISP, and by chip VPS or GPU CACHE |

On Fermi the shader clock is always twice the GPC clock, so the GPC row sets both. On Tesla,
core and shader are separate. VPS is the second half of the video processor; what LEG feeds is not
known.

XBAR, SYS, and on Fermi and Tesla also core, shader and memory, are listed first. The others are
in the closed section **Experimental clocks**. On a GT 710, the only card tested so far, XBAR and
SYS had an effect. The other clocks had none, even where the MHz shown changed, and HOST did not
move at all. **Fermi, Tesla and Maxwell cards have not been tested.** The request ends when
the driver sets the clock itself, for example when the performance state or the boost clock
changes, so XBAR, SYS and L2 may go back at once. A core or memory offset makes the driver set all
clocks again. After such a change of its own, Druta sends your requests once more if XOC is on and
the performance state is the same; the result message says so. **Initial** and **Reset controls** give the clock back
what it had. Profiles do not save it. The sliders for core, shader, GPC, XBAR and SYS go up to
2000 MHz, or three times the first reading if that is more; the others go up to twice the first
reading. That is Druta's range, not a safe limit: go up in small steps. A bad value can blank the screen; restart the PC to clear it.

## Firmware clock controls

These change the clock tables of the running firmware image through a driver
option. The BIOS chip on the card is not written.

Open them under **Control > Clock offsets** or **Advanced** (Classic), or on the **BIOS** page
(Focused). On Pascal the short list is on **Daily tuning** too. For Maxwell and older Classic has them in
a section that starts closed, **Clock targets**.

**Pascal** has, for each performance state, ceilings for GPC, XBAR and SYS /
Video, up to 200 % of the original. Two further sliders set XBAR and SYS as 1 to
200 % of the core clock in all states. **Est. target** shows what a ratio gives at
the highest curve point under the present voltage limit.

XBAR and SYS have one more maximum, for all states. The lowest of ratio, P0 maximum and this one
should count, so to go higher raise all three; the panel names the one that still holds a clock.
Below that limit a higher ratio raises the clock at every voltage, so it can crash at light load
although the reading at full clock has not moved. Raising the maximum for all states is new and
has not been tested on a card.

**Kepler and Maxwell** have, for each performance state:

- a **nominal target** for each clock in the BIOS: GPC, XBAR, L2, SYS, HUB, VIDEO, PWR, DISP
  and memory;
- a **boost limit**, minimum and maximum, for GPC, XBAR, L2 and SYS;
- a **boost ratio** for XBAR, L2 and SYS, as a share of the core clock.

On GTX 900 cards the display clock also has limits that count in all states. A clock that your
BIOS does not list has no slider: the GTX 750 Ti, for example, has no L2 limit or ratio.

The range goes from the lowest value your BIOS uses for that clock to 200 % of the highest, and
for memory to the end of the frequency band that the BIOS has settings for. While the card boosts,
the limits and ratios should decide the clocks; the nominal targets should matter when it does not.
Nobody has measured this on these cards with Druta yet.

A clock that the table marks as unused has no slider either, such as VIDEO on the GTX 980.

**Fermi and Tesla** have the nominal targets only, because these cards have no boost: the target of
a state is the clock the card runs at in it. Fermi lists GPC (half the shader clock), XBAR, L2, SYS,
HUB, LEG, VIDEO, PWR, DISP and memory. Tesla lists core, shader and memory, and the video, HOST and
display clocks that your BIOS sets. On most Tesla cards nothing in the BIOS limits the memory
clock, so its slider also goes to 200 %. This has been checked on the BIOS files of a GTX 280, a
GTX 480 and a GTX 580, not on a card. GeForce 8 cards with an early BIOS table have no sliders here.

HOST and UTILS are not in the Kepler and Maxwell tables. HOST can be [set directly](#set-a-clock-directly).
UTILS can only be read.

### BIOS power, current and voltage limits

On **Kepler and Maxwell** the same edit can also change the limits in the BIOS. In Classic they have
their own section, **Advanced > Registry / BIOS overrides > BIOS power and voltage limits**. In Focused
they are on the **BIOS** page.

- **Power:** minimum, rated and maximum of each limit in the power table. **Board power** is the
  limit for the whole card. The BIOS does not say what the others cover, so they have a number
  and their rated value. A higher board maximum may not help while one of them is lower.
- **Current:** the same three values, for limits that the BIOS marks as current. The GTX 980 Ti
  has three. None of the Kepler BIOS files checked has one.
- **Voltage:** minimum and maximum of **REL**, **ALT**, **OV** and **VMIN**. The driver works out
  each limit from the chip's leakage and temperature, then keeps it between these two values. The
  sliders cover the range that the BIOS gives for the voltage regulator. A limit that is zero in
  the BIOS is not shown.
- **Clock step:** the minimum and maximum voltage of one core clock, chosen from a list. These are the
  CLK rows of BIOS editors. The driver picks a value between the two and can add a small correction, so raising the maximum alone may
  change nothing; raise the minimum to ask for more. A step should still not pass REL or ALT. Choose the
  step by its clock: the one the card runs at without a core offset. With an offset the card may stay on
  that step. The voltage does not identify the step, because the ranges overlap.
- **Performance state:** the minimum and maximum voltage of P0, P8 and so on. The BIOS can add a small
  correction, so the panel also shows the total, and the sliders stop where the total reaches the top of the
  regulator's range. Raise both values to ask for more. The driver should use the higher of this voltage and the
  one of the clock step. Not tested on a card yet. A state that shares its voltage with a clock step is not
  listed again.

**The highest voltage** the driver can ask for is fixed by the BIOS. The driver has a list of voltages for the
regulator, and anything above the last one gets the last one. Druta shows that value above these limits and under the
core voltage offsets. It is 1212.5 mV in the BIOS files checked of the GTX 780 Ti, and of the GTX 980 and 980 Ti HOF; it is
1275 mV in the one of NVIDIA's own GTX 980 Ti. Clock steps can name a higher voltage, but the card does not get it from the
driver. For more, use the [I2C regulator](i2c.md) section, if Druta knows the chip on your board.

The clock and voltage values were compared with Maxwell II BIOS Tweaker 1.36 on a GTX 980 Ti file and agree. The
tweaker shows GPC, XBAR, L2, SYS and HUB as twice the frequency.

Higher limits add heat and can damage the card. After raising a maximum, set the power slider too.
Checked on BIOS files of the GTX 750 Ti, 780 Ti, 980 and 980 Ti, **not on a card**. The panel
**Experimental Maxwell power table** is separate: it raises the board maximum and stays until you
remove it.

### Tesla BIOS voltages and memory timings

On **GeForce 8 to GTX 200** cards the same edit can change the voltage of each performance state and the memory
timings. In Focused both are on the **BIOS** page. In Classic the voltages are under **Advanced > Registry /
BIOS overrides > BIOS voltage limits** and the timings under **Timings > BIOS memory timing**.

- **Voltage:** one value for each state, chosen from the voltages in the BIOS table. The driver raises any other value
  to the next one in that table and never asks for more than the highest, so the BIOS alone cannot go above it. For
  example, the BIOS of an ASUS MATRIX GTX 285 lists 1.05 and 1.15 V. For more, use the [I2C regulator](i2c.md) section if
  Druta knows the chip on your board.
- **Memory timings:** CL, tRCDRD, tRCDWR, tRP, tRAS, tRC, tRFC, tRRD, tWR and tWTR, in memory clocks. A state can have
  several rows, one for each kind of memory chip. The card uses the one that matches the live values on the
  **Timings** page. CL and tWR also go into the memory chips, which know only some values, so only values that this
  BIOS already uses are offered. The other fields go up to what the memory controller can hold.

Not in the panel: drive strength and termination, the codes for the voltage regulator, boot clocks, fan and temperature
limits. The last Tesla chips (GT215 to GT218) have clocks only. Checked on the BIOS files of a GTX 280 and a GTX 285,
**not on a card**.

### Apply a change

1. Move the sliders. Several states and ratios can be changed together.
2. Press **Review clock changes** (**Review BIOS changes** if a limit is among them) and read the list.
3. Press **Apply and refresh selected GPU**. Druta closes, restarts the GPU,
   checks the loaded image, removes its temporary registry records and reopens.
   Other tuning is cleared. XOC, the rail limits and I2C are turned on again if
   they were on before.

**Restore original clocks and refresh GPU** returns to the state before the first
Apply. Any other restart of the driver does the same.

The slider range says nothing about stability. On a GTX 1050 Ti a ratio of 105 %
ran, and 117 % XBAR with 115 % SYS left the screen black.

If the sliders are grey, an earlier change is not settled yet: the panel says so above them. Press
**Verify clock override**. It restarts Druta, not the GPU, and frees the sliders when the original
clocks are running. If that fails, use **Restore original clocks and refresh GPU**.

### If the screen stays black

Wait: while Windows still runs, a helper removes the staged records. If the
computer freezes or does not start normally:

1. Start Windows in Safe Mode and sign in with the account that applied the edit.
2. Open an administrator command prompt in the Druta folder.
3. Run `druta-ui.exe --recover-clock-overrides` to list the saved slots, then
   repeat it with the slot, for example
   `druta-ui.exe --recover-clock-overrides 0000:01:00.0`.
4. When it confirms the cleanup, restart Windows normally.

This works without the NVIDIA driver and only touches values Druta wrote.

For Pascal ratio changes you can prepare this in advance on Windows Vista and
later: tick **Use recovery boot for this Apply**, then run
`Druta-Recovery-Boot.cmd` as administrator while the warning is open. **View
recovery script** shows it first. It selects Safe Mode for the next start only
and leaves the default boot entry alone. Keep your password and, with BitLocker,
your recovery key at hand.

If the GPU restarted by itself, **Verify clock override** closes the saved
session. After an interrupted Apply use **Inspect saved override** and then
Verify or Restore.
