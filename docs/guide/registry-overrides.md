# Registry and BIOS overrides

Some limits are fixed when the GPU starts: the values in its BIOS image and the
inputs of the driver's voltage model. NVIDIA's driver can take replacements for
them from the Windows registry. This editor writes those replacements. The BIOS
chip on the card is never changed.

These are the only settings in Druta that stay after a restart. They stay until
you restore them.

Find it under **Advanced > Registry / BIOS overrides** (Focused: **BIOS > BIOS fields
and driver settings**).

RTX 50 cards also have a short table with only the common values: **BIOS limits** on the Control page
(Focused: on **Daily tuning**). It has power and current limits, the voltage limits of NVVDD and MSVDD, clock offset
ranges and fans, each with its original, present and new value. It works on the same edit as the full
list, with the same preview and undo.

## Change something

1. **Read current fields** lists what Druta understands in this card's BIOS, with
   the stored value of each field. Use the filter to find one by name.
2. Enter the new value. A field that cannot be edited says why.
3. **Preview changes** shows exactly what will be written and what is expected
   afterwards. Some changes cannot share one Apply; the message says so. Do them
   one after another.
4. **Apply and restart GPU** closes Druta, writes the values, restarts the GPU
   (not Windows) and reopens Druta. The screen can go black for some seconds.

After the restart Druta compares the loaded image and the driver's own readings
with the preview. If they do not match, it undoes the change by itself.

Applying needs administrator rights and **Unlock controls**. The GPU restart clears your ordinary
tuning, so Druta reads it first and sets it again afterwards, once: clock and memory offsets, the V/F
curve, the XBAR/SYS ratio, the voltage boost, offsets and limits, the power limits and a manual fan speed. What the
changed BIOS no longer accepts is left out, and the operation log names it. A new power limit from the
change replaces the separate limits of the power policies. If the result of the restart is uncertain, or the
changes are undone with **Reset controls**, nothing is set again. Clocks that need their own test in every session are
left out too.

## Undo

**Restore previous registry settings** reverts the last change and restarts the
GPU. It returns every value to exactly what it was, including values that did not
exist. If another program changed one of them since, Druta reports the conflict
and leaves it alone.

After **Reset controls** Druta asks whether to undo these changes too. **Undo all and restart GPU** reverts
every one that is still active, newest first, with one GPU restart for each. **Keep them** leaves them as they are.

Saved states are kept under `%LOCALAPPDATA%\Druta\registry-overrides`.

## Recovery

If Druta or the GPU does not start after a change, open an administrator command
prompt in the Druta folder and run the command with your card's PCI slot:

```bat
druta-ui.exe --registry-recover 0000:01:00.0
```

It needs no working NVIDIA driver, so it also works from Windows Safe Mode. Use
the same Windows account. The preview dialog shows the slot; note it before you
apply. "Recovery required" in a message means that an undo could not be
confirmed; restore again before changing anything else.

## What can be changed

Which groups appear depends on the BIOS of your card. A group Druta does not
understand is missing or read-only.

| Group | What it is |
| --- | --- |
| Power / current | Minimum, rated and maximum value of each power or current limit |
| Relationship weights | How strongly one limit counts in another; 1 is neutral |
| Linked base current | The base value one policy passes to another |
| Clock offsets | Range of the offset sliders |
| Core clock curve | Boost Lock+ for RTX 50 and Temp Boost for RTX 20 and RTX 50, if the BIOS has a layout Druta knows |
| Factory clocks | The factory core and memory offset, base and boost clock |
| Base / Boost clock override | A separate stored replacement of the rated clocks |
| Clock controllers | Parameters of the clock controllers |
| Thermal | Maximum operating temperature; can be lowered |
| Fans, fan curves | Duty and RPM limits, PWM frequency, curve points, zero-RPM thresholds, number of fan channels in use |
| Voltage | VMIN and OV constants, ALT addend, REL upper clamp and fixed bounds |
| Voltage regulator | RTX 50: the base voltage of the regulator's PWM signal, for NVVDD and MSVDD |
| Startup REL adjustment | Whether the driver lowers the reliability limit by 50 mV at start |
| Idle power management | Turn off power-saving entries per engine and state |
| Silicon model inputs | Speedo and IDDQ, the leakage and speed values behind the voltage model |
| Driver behavior | Cached limit calculations, performance-limit updates, editable offsets in all P-states, V/F curve checks |

### Boost Lock+

RTX 50 cards lower the core, crossbar and SYS clocks at the same voltage as the GPU gets warmer. **Boost Lock+** in
**BIOS limits** stops that: the formulas of these clocks are always given -5 °C, or the lowest temperature the BIOS
allows if that is higher, and no difference between the temperature sensors. On one RTX 5090 with
**Keep clock steady** this gave about 30 MHz more measured core clock than the 30 °C of earlier versions: 3172 instead
of 3142 MHz at idle, and 3108 instead of 3081 MHz in 3DMark 11 at 475 W. Power, current and voltage limits still lower
the clocks.
The memory clock has no such formula. What the memory needs from the voltage still follows the real temperature.

It also holds the core at the highest point of its V/F curve that the voltage limit allows. The limit is not raised.
The held clock moves with the core offset. The hold keeps the card out of its idle states, so the memory and the other
clocks stay up too, and the card uses more power when idle: about 94 W instead of 52 W on one RTX 5090.

The crossbar, SYS and video clocks follow a second voltage, MSVDD, and not the core voltage. The hold does not
fix that voltage, so these clocks can still move a little under load.

For a change of the V/F curve, the voltage boost or a voltage limit, and for a profile, Druta releases the hold
and takes it again afterwards. It follows the voltage boost. Otherwise it never goes above the voltage limit it was
first taken with: after raising a limit in another way, release the hold and press **Lock maximum clock**.

**Keep clock steady** below the button stops the set core clock from dropping under load. The core voltage dips a little
when the GPU works, and the clock follows it down the V/F curve. With this option Druta makes the top of the curve
flat, at the clock of the point 15 mV below the held one, and sets a lower limit for the core voltage at the held point.
Points down to 32 mV below the held one are raised to that clock, which is a small overclock there. If the card becomes
unstable, lower the core offset. The clock is usually a few steps lower than without the option. It is much lower if the curve drops steeply
just below the held point, as undervolt curves often do; the message after it is turned on shows the difference. The curve editor and saved profiles keep showing your own curve. A new core
offset raises the steady clock too; Druta releases the hold for a moment to apply it. The option is off at first.
When it is turned on, and at each start with it, Druta also sets the voltage boost to 100 %, but only if the card has
that control and gets a higher clock from it. A boost that you set afterwards stays until then. Turning the option off
leaves the boost as it is.
Druta takes the flat curve and the voltage limit off together with the hold. After a crash it does that at its next start.

The hold ends when you close Druta, and Druta takes it again at its next start. It does not when another lock is active,
or when the last Druta session did not end normally. When Druta starts hidden at sign-in, it waits until you open the window. Releasing the hold or **Reset controls** ends it; **Lock maximum
clock** beside the button takes it again.

The fixed temperature stays without Druta until the graphics driver starts again. Druta takes the change out of the
registry as soon as the GPU has loaded it, so after a crash or a restart of Windows the card runs its own BIOS again:
press the button once more to have it back.

The order does not matter. Other BIOS changes can be applied before it, together with it or while it is on. The same
GPU restart then loads both. After a restart of Windows only the other changes are still there.

**Temp Boost** beside it makes only the temperature change. It holds no clock and no voltage, and the card still goes
into its idle states. It ends in the same ways. To change from one to the other, turn it off first.

**RTX 20** cards have Temp Boost alone. Their BIOS also lowers the core, crossbar and SYS clocks as the GPU gets warmer,
and holds them back a little when it is very cold. Druta rewrites the clock formulas so that they always give the
value of the temperature at which neither happens; it reads that temperature from the card's BIOS. In the BIOS of an
MSI RTX 2080 Ti it is 35 °C, and at 1050 mV the change is worth about 33 MHz at 50 °C, 65 MHz at 65 °C and 98 MHz at
80 °C. These numbers are calculated from that BIOS; nobody has run it on a card yet. Below that temperature, and at
very low voltages, the clock can be a little lower than before. The voltages keep their own formulas, and
temperature readings are not touched.

- It messes with temperature readings and makes them inaccurate.
- A hot GPU gets a higher clock than NVIDIA planned for it. If it becomes unstable, lower the core offset.
- **Turn off Boost Lock+** in the same place undoes it, and so does **Reset controls** when you answer
  **Undo all and restart GPU**.

If an earlier version of Druta turned it on, it still comes back after a restart. Turn it off once, then on again; that
also brings the lower temperature, and the crossbar and SYS clocks if they were missing.

After the restart Druta checks that the driver loaded the change. It does not check that the clocks then
hold under load. On one RTX 5090 in 3DMark 11, at about 30 % load and 30 °C, the set core clock went from 3120 to
3097 MHz with the hold alone. With the flat curve and the voltage limit it stayed at 3082 MHz, but the measured average
still went from 3090 to 3077 MHz, lower than the 3101 MHz of the hold alone. So the option makes the clock steadier, not the
card faster. The crossbar, SYS and video clocks still dropped by 7 to 22 MHz. A hot GPU has not been
tested.
In Fire Strike on the same card (about 440 W, 42 °C) the set clock stood at 3157 instead of 3165 MHz through almost all of the
run. With the points below the flat part raised it stayed at 3165 MHz, except for less than 2 seconds. The measured
average under load (3133 MHz, 3172 MHz at idle) and the score did not change.

### Base voltage of the regulator

The regulator delivers the base voltage plus a part that the PWM signal sets. The driver does not know
that the base changed, so a base that is 10 mV lower gives 10 mV more at every P-state and clock. The
voltages that Druta and other programs show stay the same. Check the result with the measured
voltage or a meter, and start with one or two steps: this voltage is on top of every limit of the driver. The
edit also renews the hashes and checksums over the changed bytes. NVIDIA's signature over them cannot be
renewed. No card has been tested with it.

### A complete BIOS file

On RTX 50 cards, **BIOS file (experimental)** loads a complete saved BIOS (`.rom`) in place of the one on the
card. The card is not flashed: the driver takes the file from the registry at every start, until you restore.

- Without **Allow a different BIOS**, only a file of the BIOS that runs now is accepted.
- The file must be for the same GPU. Druta checks its structure and checksums.
- Restore other BIOS changes first. Later changes of single fields go into the loaded file.
- A BIOS of another board can set wrong voltages, limits or fan outputs. Note the recovery command first.

No card has been tested with it.

On Fermi cards (GTX 400 and 500) the editor has one setting, **Always use the high memory
voltage**. The driver then never lowers the memory voltage at lower memory clocks. No Fermi card has
been tested with it. Other cards before the GTX 10 series have no settings here. On Kepler and
Maxwell, change the BIOS power, current and voltage limits
[together with the clocks](per-domain-clocks.md#bios-power-current-and-voltage-limits).

Beside the editor are the older panels **Power relationship weights** and
**Board maximum**; Maxwell cards have **Experimental Maxwell power table**
instead of both. **Tuning support** is a
read-only report of what the running image contains.

## Limits of this method

- **Loaded is not the same as effective.** The driver confirms that it uses a
  value. Whether the hardware behaves differently was measured for few fields. A
  higher power maximum does not make the card draw more, and another limit can
  still be lower.
- A new maximum does not change your present request. Set the slider afterwards.
- Voltages are rounded to the card's step. A value the card rounds differently is
  undone.
- Speedo and IDDQ replace the numbers in the driver's calculation, not the fuses.
  IDDQ is a raw number without a known unit.
- Factory and rated clocks are stored data. A higher boost clock there does not
  promise that the card reaches it.
- Newer RTX 50 BIOSes hold the board power and input current limits a second time, for
  each state of the power connector. Druta changes the copy the card is using as well, and
  leaves those of the other states alone.
- Entries for power saving can only be turned off. Druta cannot turn on what the
  BIOS leaves off.
- A new NVIDIA driver can ignore a replacement. Read the fields again after an
  update.
