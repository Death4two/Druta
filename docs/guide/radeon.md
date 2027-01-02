# Radeon cards

Druta tunes AMD's discrete RDNA 3 cards: the RX 7600 to the RX 7900 XTX, and the
Radeon PRO cards with the same chips. Pick the card in the selector like any other. Other
Radeon generations are listed too, but Druta only shows their readings.

Everything is on **Daily tuning** (Classic: **Control**), with the profile bar above it. The pages for the V/F curve, rails,
I2C and BIOS belong to NVIDIA cards and are hidden; the voltage regulators of a Radeon card
have their own section here.

## Clocks, limits and fan

These go through AMD's driver, like the sliders in AMD's own software. The ranges and
defaults are those that the driver reports for your card, and a control that your card or
driver does not have is left out.

| Control | What it does |
| --- | --- |
| Core clock maximum, minimum | The range of core clocks that the card may ask for |
| Memory clock maximum | The real memory clock: 2500 MHz are 20 Gbps with GDDR6 |
| Core voltage | The voltage at the top of the curve; lower is an undervolt |
| Power limit, current limit (TDC) | Per cent from the card's own limit; [Voltage regulator](#voltage-regulator) goes further |
| Memory timings | **Default** or **Fast timing**, the sets in AMD's driver |
| Fan curve, zero RPM | Five points of temperature and speed, and whether the fans may stop |

Change what you want, then press **Apply changes**: all of it goes to the driver in one
request. Druta reads the card again and reports any value that the driver did not take.
**Default** returns one control, **Undo hardware write** takes back the last request, and
**Reset controls** returns everything on the page.

AMD's software writes the same settings. If its automatic tuning is on, or it loads a
profile, it can replace what Druta set.

## Memory timings

**Memory timings** has the sets in AMD's driver: **Default** and **Fast timing**. Choose one and press
**Apply changes**. Single timings, as on the Timings page of older NVIDIA cards, are not available:
AMD's driver has no interface for them.

## SOCCLK and FCLK

AMD's driver has no setting for the SoC clock and the fabric clock. Its requests carry only the
core, memory and video clocks. The card's power controller does take limits for both, and Druta
can ask it directly. Windows lets only a kernel driver reach the controller. Druta brings a small
signed one, from [InpOut](https://www.highrez.co.uk/downloads/inpout32/).

> **Know what it does first.** While this driver is loaded, every program on the PC can reach
> physical memory through it. Druta loads it only while **Direct access** is on, and removes it when
> you turn that off, close Druta or open another card. Anti-cheat software may object to it. Windows refuses it
> while Core isolation > Memory integrity is on.

1. Run Druta as administrator.
2. Turn on **Direct access** at the top of the window. It serves this section and **Voltage regulator**.
   Druta keeps the choice and turns it on by itself at the next start, until you turn it off.
3. Set a minimum, a maximum or both, and press **Apply limits**. **Automatic** gives the clock back to
   the card.

Turning **Direct access** off changes nothing on the card: limits and offsets that are set stay.

While it is on, the top line, **Monitor** and its history also show the SOCCLK and FCLK that run now. AMD's
driver does not report them for every card; they come from the card's power controller then.

A higher minimum is what keeps the clock up. The controller answers each limit with the clock that it
took, and Druta shows it under **The card took**. It can only run certain steps, so the two can differ.

### Above the range

You can type a clock above the range that the card reports, and Druta asks for it. The power controller
decides, and **The card took** shows what came of it. On the one RX 7900 XTX that was tried it kept its
own end: 1500 MHz for SOCCLK and 2301 MHz for FCLK, whatever was asked. The highest clocks are in a
table that AMD signs, and the controller takes no other one.

- AMD's driver uses the same controller and can replace a limit at any time.
- The limits stay when Druta closes. **Automatic**, **Reset controls** or a restart of the graphics
  driver ends them.

Druta writes only to the three registers of the controller's mailbox, and only on the card that is
open.

## Voltage regulator

The power limit and the core voltage of AMD's driver end at the card's signed table. The voltage
regulator chips do not know that table: Druta can set them directly, over the card's own I2C bus. This
needs the same **Direct access** switch as above, and the MP2857 and MP2856 chips of RDNA 3 cards. A
card with other chips keeps the rest of the page.

| Control | Range | What it does |
| --- | --- | --- |
| Power and current limit | 100 to 400 % | The regulators report less current than there is, so every power and current limit of the card comes later |
| VDDGFX offset | -80 to +400 mV | Added to the core voltage |
| VDDSOC, VDDUSR, VDDCI offset | -100 to +100 mV | Added to the SoC, USR and memory interface voltages |
| VMEM offset | -150 to +145 mV | Added to the voltage of the memory chips |

Offsets move in steps of 5 mV. Change what you want and press **Apply changes**.

> **This can destroy the card.** The card no longer sees its true power, so its own limits protect it
> later or not at all. Cooler, power cables and power supply must carry what it really draws. Go up in
> small steps. 150 % is a common start.

- **Readings are too low above 100 %.** At 200 % a reading of 300 W means roughly 600 W. Every
  program shows the low value, not only Druta. An offset is not in the voltage that the card asks for.
- **How long it lasts.** The settings stay after Druta closes and after a restart of Windows. When the PC
  was off and without power, the chips start with their stored values again.
- **Default** and **Reset controls** go to 0 mV and 100 %. Druta takes 100 % from the original values that the
  chips keep.
- **Stored values.** Druta does not change what the chips have in permanent storage. If another program
  saved a limit there, Druta shows it on the page, and it returns after the next loss of power.

The regulators set voltage and report power. They have no part in the clocks, so they do not move the ends
of SOCCLK and FCLK.

## Profiles

The bar at the top has five slots for each card, as described under [Profiles](profiles.md#quick-slots).
**Save...** keeps what the card has now:

- the clocks, core voltage, power and current limits, memory timings, fan curve and zero RPM;
- the SOCCLK and FCLK limits, if Druta set them since it started. The card does not tell which limits are in force, so
  set them, or press **Automatic**, before you save;
- the voltage regulator offsets and its power and current limit, while **Direct access** is on.

The line under the bar says what was left out. A profile leaves alone what it does not hold. A control that is on
the card's default is saved as "default", so it follows the default.

**Apply** checks the whole profile against the card first and refuses it if a value is outside the card's range. Voltage
offsets go up before the clocks change and down after them. If a step fails, the card gets back what it had.
**Undo hardware write** takes back the whole profile.

A profile with SOCCLK, FCLK or regulator settings needs **Direct access**. By hand, turn that on first. With
[Apply on startup](profiles.md#apply-on-startup), Druta turns it on for the load and off again, unless the switch is
set to stay on.

> A saved power and current limit above 100 % is set again at every sign-in with **Apply on startup**. After a crash or an
> unclean shutdown Druta skips it once.

## If the card is listed without controls

The note on the page says why. After a driver change, restart the PC: until then Windows may
still run the old one.
