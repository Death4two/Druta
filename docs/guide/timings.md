# Memory timings

The **Timings** page shows the timings the memory controller uses now, in one table.
Each timing has its stock value and an editable box with the present one. Rest the
mouse on a timing to see what it does.

| Generation | Timings page |
| --- | --- |
| Tesla to Pascal (GeForce 8 to GTX 10) | Read and change |
| Volta, Turing and newer (RTX) | Read only; the memory controller takes no timing writes |

Pascal cards also have a second way, described [below](#pascal-bios-memory-timing),
that needs no extra driver. On GeForce 8 to GTX 200 cards the
[BIOS panel](per-domain-clocks.md#tesla-bios-voltages-and-memory-timings) can change them without it too.

## The timing driver

Windows does not let a program reach these registers by itself. Druta uses
`nvtunedrv.sys`, the kernel driver of [nvtune](https://github.com/sebastianmarrufo/nvtune)
by Sebastian Marrufo (GPL-3.0-or-later). The nvtune program itself is not needed.
Druta does not contain the driver, never downloads it, and never starts it by itself.
Without it the rest of Druta works normally.

The driver is only test-signed, so Windows loads it only if

1. Secure Boot is off,
2. Core isolation > Memory integrity is off,
3. test signing is on and the PC was restarted since.

**Test signing setup...** on the Timings page shows the state of each point and can turn
test signing on. Windows then accepts any test-signed driver, so think twice before
you do this on a PC with personal data. It warns when BitLocker is on, because
changing the boot configuration can make Windows ask for the recovery key.

Put `nvtunedrv.sys` in the folder of `druta-ui.exe` and press **Start timing driver**, or
pick the file with **Choose driver file...**. Druta must run as administrator. The driver
stays until the PC restarts; after a restart press **Start timing driver** again.

nvtune's own driver covers Fermi to Pascal. The GeForce 8 to 300 registers
(`0x100220` to `0x10024B`) must be added to its list in `nvtune_ranges.h`.

## Changing timings

1. Tick **Unlock controls**.
2. Hold the card at P0: tick **Force P0**, turn adaptive clocking off, or use a
   V/F or P-state lock. Until then the table is greyed out, because the driver
   loads other timings with every other memory clock.
3. Type new values. Changed boxes that are not applied yet are amber.
4. Press **Apply timings**. Druta checks the P-state and the memory clock, writes one
   register at a time, reads it back and says which timing the card did not keep.

A timing that differs from stock is blue. **Undo** takes back what you wrote since
the last undo. **Restore stock** writes the stock values. **Refresh** reads again.

Stock means the values Druta first read at P0 since the PC started. Druta
remembers them until you sign out or restart, also when you close it. They are wrong
only if another program had changed the timings before.

A change of the memory clock, a driver restart and a PC restart bring the driver's
own timings back. **Keep applying timings** writes yours again as soon as the
card is back at P0. It works while **Monitoring** is on and stops after three failures.

A copy of the timings from before the first write is kept under `timing-backups` in
the profile library.

A wrong timing can hang the PC or damage what is in the card's memory. Change one
at a time in small steps, and test each step.

### Timing files

**Save...** stores the timings with the changes in the table. **Load...** takes Druta's files
and nvtune's `fields` files; it only fills the table, nothing is written before **Apply timings**.
A file loads only on the same kind of chip. Timings belong to a memory clock, so Druta says
when the file was saved at another one. A raw `nvtune save -o` backup is
refused. A normal profile can hold timings too.

## Pascal BIOS memory timing

This editor changes the timing row in the running firmware image through
temporary driver records. It needs neither the timing driver nor test signing, and it
does not write the BIOS chip.

1. Bring the card to P0 with a steady memory clock, for example with Ctrl+H.
2. **Timings > BIOS memory timing > Read P0 BIOS timings** (Focused: **BIOS > BIOS memory timing**). Druta lists 22 fields
   and offers those whose value in the memory controller agrees with the
   firmware. tCL is read-only.
3. Enter values and press **Review BIOS timing changes**.
4. **Apply timings and refresh selected GPU** restarts the GPU once and checks
   the controller.

If the card idles afterwards, bring it back to P0 and press **Verify P0 timing
override**. **Restore original firmware settings and refresh GPU** undoes it.

On a GTX 1050 Ti, 20 fields were changed and restored one by one this way; tCCDL
and tCCDS were not offered because controller and firmware disagreed.
