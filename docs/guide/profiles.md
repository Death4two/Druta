# Profiles

Profiles are readable JSON files in `%LOCALAPPDATA%\Druta\profiles`. Druta also
lists profiles in a `profiles` folder beside the program and those of older
versions in `%LOCALAPPDATA%\Thermetery\Druta\profiles`.

Saving reads what is applied to the card, not your staged edits. Loading checks
every item against the card before the first write, keeps one common undo for the
whole profile and reports each result. A profile that you load by hand never turns on **XOC + Rail + I2C**
for you. If a load fails, the reason stands below the profile bar.

A full profile also holds settings that a card reports but cannot change, such as power
policies on a BIOS without a power limit. They are left alone while they still match, and
the result names them. If one differs, nothing is applied.

A core offset between two clock steps is applied as the step below. The points of the V/F curve that would round up
beside it go down with it, so the card does not run one step above what the slider shows.

A core or memory offset above the card's present limit is lowered to that limit, and the result says so. That happens
when the limit was raised in the BIOS limits while the profile was saved: on GTX 16, RTX 20 and newer cards a profile does
not hold that change. Raise the limit first, then load the profile.

Voltages that go up, from the driver or over I2C, are set before the clocks, and
voltages that go down after them, so the faster clocks never run on the lower voltage.
Undo works the other way round.

### BIOS clocks and limits

On Tesla to Pascal cards a full profile also holds the values you changed in the BIOS
sections, such as the XBAR and SYS ratios and maximums. If they differ from the running
ones, Druta lists the changes and asks before it restarts the graphics driver. The screen
goes black for a few seconds, Druta opens again and loads the rest of the profile.
**Load without these** skips them.

A profile saved with the original BIOS values takes such changes back. A profile from an
older Druta version says nothing about them; save it again to include them. **Undo** does
not change BIOS values back, and **Apply on startup** skips them.

## Quick slots

Both layouts have the same profile bar with the slots 1 to 5. Each card has its own
five: with another card in the PC you see that card's slots. A click on a slot
selects its profile and **Apply** loads it. Empty slots are grey.

To save, click **Save...** and then the slot. A slot that is already in use is replaced
and keeps its name. Everything Druta can read together is saved.

The selector shows all profiles of this card and changes what a slot holds.
**Profile actions > Save profile...** and **Load profile...** use a file you choose, for
the daily settings only: power, memory, core, boost, fan, clock and voltage offsets. Load
other profile files with **Profile catalog... > Choose profile files...**.

Radeon cards have the same bar and slots. What their profiles hold is under
[Radeon cards](radeon.md#profiles).

## Apply on startup

Select a profile and tick **Apply on startup** while Druta runs as administrator.
Druta stores a copy of the profile in a Windows scheduled task that runs 30
seconds after you sign in, applies it once and stays in the notification area.
Click its icon to open the window.

- The task starts Druta with administrator rights from the folder it is in. On a PC
  that others use too, keep Druta in a folder that only administrators can change.
- The copy does not follow later changes. Clear and tick the box again to update
  it, and also after you move the Druta folder.
- To have it follow you instead, turn on **Profile actions > Start with the last loaded slot**. From then on the slot
  that you last loaded with **Apply**, or saved with **Save...**, is what loads at the next sign-in. Profiles outside
  the slots, and settings that you change but do not save, do not count. Clearing **Apply on startup** ends this too.
- After a crash, a power loss or an unclean shutdown the profile is skipped for
  that start of Windows, so a bad overclock cannot lock you out. You can still
  load it by hand.
- It is applied only to the card it was saved for, also after that card moved to
  another slot. There is one startup profile per Windows user.
- XOC and rail limits are turned on first when the profile needs them. Settings of a
  separate voltage controller, and combined, fan and rail profiles, are only applied
  by hand. A clock offset that this card
  accepts only after a test in the same session cannot be loaded at startup.
- It is skipped when Druta cannot save a complete Undo point first, for example on
  a full disk.
- If the driver does not answer yet, Druta tries again for a minute.
- **Profile actions > Disable startup profile** removes the task even if the file
  or the card is gone.

## Profile catalog

**Profile catalog...** combines several files. Add profiles, tick the controls you
want from each, press **Preflight staged profile** and then **Apply staged
profile**. Two profiles that change the same thing are refused.

It accepts everything Druta saves, including fans, rail limits, power policies,
voltage tables, power-saving requests, timings and controller settings, and also
the JSON profiles of the older Python version of Druta. Items it does not
understand are named and refused, never dropped silently. Profiles from Python
Druta 1.0 to 1.2 do not say which card they belong to and are not accepted.

A saved controller setting needs that controller connected and usually verified
in the current session. iCX, timings and a second controller cannot all be combined.

**Rail / power profiles...** saves a selection of power policies and rail limits.
Many Advanced panels have their own **Save** and **Load** buttons for just that
panel.

## Expert profiles

The gold **Expert profiles** button opens a catalogue of overclocks shared by
other users. Druta downloads it from this repository and sends nothing about your
card.

Compare model, memory, cooling and requested settings, choose **Load for review**,
**Preflight**, then **Apply expert profile**. A profile for another PCI device ID
is blocked unless you override it. Two cards of the same model are not equally
good: start lower than the profile and test.

[How to share a tune](../../expert-profiles/README.md)
