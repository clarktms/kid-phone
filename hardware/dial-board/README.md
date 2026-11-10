# Dial board

A 2-layer, 1.6 mm ring PCB for the 10-button rotary dial. It sits in the printed dial, one SZBUHNA illuminated switch per pocket, and brings every button and LED out to Dupont jumpers.

KiCad 8 project. Regenerate everything with `python3 hardware/dial-board/tools/gen_dial_board.py` (needs KiCad 8 `pcbnew` and `kicad-cli` on `PYTHONPATH`). The only electrical knob is `RES_OHM` at the top of that script. The one-button pictures are `python3 hardware/dial-board/tools/plot_button_docs.py`.

## What you are looking at

| | |
|---|---|
| Outline | 76.4 mm outer diameter, 1.6 mm thick. The main centre hole is 40.6 mm, with five tabs sticking into it for the headers. |
| Why those diameters | The DXF wall is R38.5 and there is a second circle at R38. The board outer radius is 38.2 mm: 0.3 mm inside the wall, 0.2 mm outside R38. The hole is 0.3 mm larger than the DXF R20. Confirm the paper template against the printed part before ordering. |
| Switches | SZBUHNA 12×12 mm, 6-pin, white LED (Amazon B0F2P86CCR). Hand soldered. |
| LEDs | White. Series resistor is **100 Ω** 0805. Change `RES_OHM` and regenerate; 220 Ω is the alternate if the LEDs are swapped for red or green. |
| Connector | Five right-angle 1×5 male headers, 2.54 mm, on the **back**. Any 2.54 mm male pins work. Each header serves one pair of buttons and has its own GND pin. |
| Ground | Solid GND pour on the front and the back, stitched with vias. Switch ground legs and LED cathodes drop into the pour. Each button has two signal wires: the button, and the LED. |

The single 2×13 from the first draft is gone. Twenty signals would not fit through one neck. Splitting the connector is what made the board routable.

## Button order

Clockwise from the top. The `TOP` silk and the arrow are 12 o'clock, which is +Y in the dial DXF.

| Silk | Angle | Button GPIO | LED GPIO |
|---|---|---|---|
| 1 | 90° (12 o'clock) | GPIO4 | GPIO10 |
| 2 | 54° | GPIO5 | GPIO11 |
| 3 | 18° | GPIO6 | GPIO12 |
| 4 | −18° | GPIO7 | GPIO13 |
| 5 | −54° | GPIO15 | GPIO14 |
| 6 | −90° | GPIO16 | GPIO38 |
| 7 | −126° | GPIO17 | GPIO39 |
| 8 | −162° | GPIO18 | GPIO40 |
| 9 | 162° | GPIO8 | GPIO41 |
| 10, also silk `0` | 126° | GPIO9 | GPIO42 |

This is the map Clark types on the firmware setup page. Stock firmware still defaults to 4 buttons (GPIO 4–7, lights 15–18) until that page is saved. This repo does not change the firmware.

To renumber, edit `BUTTONS` in `tools/gen_dial_board.py` and regenerate. The header a button lands on follows from that list.

## Jumper wiring

Headers are on the back. Pin 1 is the counter-clockwise end of each row. From pin 1 toward pin 5 the order is: button of the CCW switch, its LED, GND, LED of the CW switch, button of the CW switch. Silk on both sides reads `B1` `L1` `GND` `L2` `B2`, and the same pattern on the other headers. `Bn` is the button (shorts to GND when pressed). `Ln` is the LED anode (GPIO drives it high).

Use all five GND wires, one per header.

| Header | Pin | Silk | Net | ESP32 |
|---|---|---|---|---|
| J1 | 1 | B1 | BTN1 | GPIO4 |
| J1 | 2 | L1 | LED1 | GPIO10 |
| J1 | 3 | GND | GND | GND |
| J1 | 4 | L2 | LED2 | GPIO11 |
| J1 | 5 | B2 | BTN2 | GPIO5 |
| J2 | 1 | B3 | BTN3 | GPIO6 |
| J2 | 2 | L3 | LED3 | GPIO12 |
| J2 | 3 | GND | GND | GND |
| J2 | 4 | L4 | LED4 | GPIO13 |
| J2 | 5 | B4 | BTN4 | GPIO7 |
| J3 | 1 | B5 | BTN5 | GPIO15 |
| J3 | 2 | L5 | LED5 | GPIO14 |
| J3 | 3 | GND | GND | GND |
| J3 | 4 | L6 | LED6 | GPIO38 |
| J3 | 5 | B6 | BTN6 | GPIO16 |
| J4 | 1 | B7 | BTN7 | GPIO17 |
| J4 | 2 | L7 | LED7 | GPIO39 |
| J4 | 3 | GND | GND | GND |
| J4 | 4 | L8 | LED8 | GPIO40 |
| J4 | 5 | B8 | BTN8 | GPIO18 |
| J5 | 1 | B9 | BTN9 | GPIO8 |
| J5 | 2 | L9 | LED9 | GPIO41 |
| J5 | 3 | GND | GND | GND |
| J5 | 4 | L10 | LED10 | GPIO42 |
| J5 | 5 | B10 | BTN10 | GPIO9 |

The same table is `wiring.csv`.

### How tall the connector is

Right-angle headers are the ones on the board. The plastic body is on the back and the pins run sideways into the centre hole, so a Dupont plug sits in the hole instead of standing off the dial. Allow about **6 mm** behind the board (1.6 mm board + about 2.5 mm of header body, plus solder).

A straight 1×5 fits the same holes if you would rather plug in from behind. That stack is about **14–16 mm**. Do not fit both.

## Switch pinout

Metered on the SZBUHNA part, and confirmed from the underside. Each leg is always shorted to the leg straight across the body (the 12.5 mm pair). Pressing connects that pair to the other 12.5 mm pair, which is 5 mm away. Both legs of a 12.5 mm pair share a pad number, so turning the switch 180° still works: one pair is the button net, the other pair is GND.

![Underside of the switch. The red line joins one always-connected pair, the blue line the other.](docs/switch-pin-pairs.png)

In that photo the red line joins the upper-left leg to the upper-right leg, and the blue line joins the lower-left leg to the lower-right leg. Those are the two always-connected pairs. Pressing connects red to blue. The two black nubs, and the LED legs with the white plastic standoffs, sit on the axis at right angles to those pairs.

On the board, with button 1 at 12 o'clock viewed from the front: the button pair is the lower horizontal pair, and the ground pair is the upper horizontal pair. A press joins each button leg to the ground leg 5 mm above it, on the same side. The LED `+` hole is the top one, toward the rim. The LED `−` hole is the bottom one, toward the centre.

The body is symmetric, so the LED can end up either way round. The outer hole is marked `+` on **both** sides of the board. Before soldering, test each LED with a meter on the diode setting and drop the positive leg into the `+` hole.

## One button, up close

Button 1, at 12 o'clock, is the example. The other nine are the same circuit, with their own GPIO pins.

- `docs/annotated-button.png` — button 1 and header J1, drawn from this board. Front copper is red, back copper is blue. Numbered arrows pick out each switch pin, the LED pins, R1, both traces, the ground pour, the vias, the peg holes, and the nearest mounting hole. The key under the picture is sized for a phone.
- `docs/button-circuit.png` — the same button as a schematic. GPIO4 goes through the switch to ground. GPIO10 goes through 100 Ω and the white LED to ground.

## Mounting holes

Four unplated 2.7 mm holes for M2.5 (M2 also fits). Each has a 5 mm diameter keepout and a silk ring. Exact 90° and exact 120° spacing both land on a button, because the buttons are every 36°. These four sit in the gaps, 72° apart, and leave the wider gap at 3 o'clock empty. Coordinates are millimetres. Board origin is the dial centre. DXF origin is the sketch origin, which is board (0, 0) plus (7.5, 20).

| Hole | Board x, y | DXF x, y |
|---|---|---|
| MH1 (72°) | 11.00, 33.86 | 18.50, 53.86 |
| MH2 (144°) | −28.80, 20.93 | −21.30, 40.93 |
| MH3 (216°) | −28.80, −20.93 | −21.30, −0.93 |
| MH4 (288°) | 11.00, −33.86 | 18.50, −13.86 |

The printed part does not have screw posts in the DXF. The switches retain the board; these holes are there if the case grows posts. They are in the fit-test STL.

## Pegs

The two holes in each pocket are the switch's plastic alignment pegs. They are on the LED axis, the same line as the two LED holes, 2.15 mm inboard of each LED leg and 8.2 mm apart. That matches the DXF: the two R1 holes at radii 24.9 mm and 33.1 mm sit on the radial centreline of the pocket. The photo above shows the same thing, nubs beside the white-standoff LED legs.

The real pegs are about 1.5 mm across. The DXF draws the holes at 2.0 mm because the print swells. The PCB and the STL keep the holes at **exactly 2.0 mm** so a swollen peg still fits. Every other drill in the STL is 0.2 mm larger than the board, for a paper or filament check.

| Hole | Pad copper | Drill |
|---|---|---|
| Switch leg (four) | 1.90 mm | 1.10 mm |
| LED leg (two) | 1.80 mm | 1.10 mm |
| Alignment peg (two) | none | 2.00 mm |
| Header pin | 1.70 mm | 1.00 mm |
| Mounting hole | none | 2.70 mm |

The LED pad is 1.80 mm rather than 1.90 mm so the copper stays 0.25 mm clear of the peg hole. The annular ring is still 0.35 mm.

## GPIO check

None of the twenty signals is on a pin the ESP32-S3 needs for itself:

- Not strapping GPIO0, GPIO3, GPIO45, GPIO46.
- Not USB GPIO19 or GPIO20.
- Not GPIO35, GPIO36, GPIO37 (octal PSRAM data on the N16R8).

GPIO33 and GPIO34 are the other octal-PSRAM data lines. This board does not use them. GPIO39–GPIO42 are the JTAG pins, used here as LED7–LED10. They are free when the chip is left on the default USB-JTAG eFuse setting, which is how this firmware runs. If you later enable the pad JTAG, those four LEDs have to move.

## Fit check before you order

- `fit-test/dial-board-1to1.pdf` — Letter paper, actual size, 50 mm scale bar. Print at 100%. Do not use fit-to-page. Measure the bar, then hold the sheet up to the printed dial and to a switch.
- `fit-test/dial-board-outline.dxf` — same outline and every hole, in the original DXF frame (centre at 7.5, 20). Overlay it on `dial.dxf`.
- `fit-test/dial-board-fit-test.stl` — 1.6 mm, the real outline including the five tabs, every hole through. Peg holes stay 2.0 mm. Other holes are +0.2 mm.

## JLCPCB

| Setting | Value |
|---|---|
| Layers | 2 |
| Thickness | 1.6 mm |
| Copper | 1 oz |
| Surface | HASL (lead-free is fine) |
| Color | whatever you like; the silk is on both sides |
| Size | 76.4 mm round, fits the 100×100 mm prototype price |

Five boards are on the order of $2 before shipping. The zip is `fab/dial-board-gerbers.zip` (Gerbers, Excellon drill, separate plated and non-plated). The position file for the ten resistors only is `fab/dial-board-cpl.csv`. Do not send the switches, headers, or the DNP capacitors to assembly. BOM is `fab/dial-board-bom.csv`. Example LCSC for the fitted resistor is C17561 (100 Ω 1% 0805); C17513 is 220 Ω if you change `RES_OHM`. Confirm the basic-part number at order time.

## Assembly

1. Print the 1:1 PDF at 100% and check the 50 mm bar. Offer it up to the dial and to one switch.
2. Meter each LED. Fit it so the positive leg goes in the `+` hole. The switch works either way round.
3. Solder the ten 100 Ω resistors. Leave C1–C10 empty unless a contact chatters; the firmware already uses internal pull-ups.
4. Solder the five headers on the **back**, bodies toward the centre hole.
5. Solder the switches from the front.
6. Jumper every pin, including all five GND pins, to the ESP32 using the table above. Save the 10-button map on the setup page. Until you do, the firmware still expects 4 buttons.

## Checks already run

KiCad 8.0.9 DRC, errors and warnings: **0 violations, 0 unconnected**. ERC: **0**. Report is `fab/drc-report.txt`.

Geometry audit, separate from DRC: closest copper to the board edge is 0.82 mm (the floor is 0.5 mm). Closest copper to a mounting-hole centre is 3.73 mm (the keepout is 2.5 mm). Pads, traces, and silk stay out of the peg holes and the mounting holes.

Front and back plots: `renders/dial-board-top.png`, `renders/dial-board-bottom.png`.

## How to inspect and test in KiCad

This is on Windows. KiCad 8 is free.

1. Install KiCad 8 from [kicad.org](https://www.kicad.org). Use the 8.0 installer. This board was drawn in 8.0.9.
2. Download this branch, `cursor/dial-board-181d`, or clone the repo and check that branch out.
3. Open `hardware/dial-board/dial-board.kicad_pro`.
4. Open the PCB editor.
5. Inspect → Design Rules Checker → Run DRC. A clean board reports 0 violations. The saved report is `fab/drc-report.txt`.
6. View → 3D Viewer to turn the board over.
7. Click a pad to select it. The backtick key (`, the key left of 1) highlights that pad's whole net, and a second press clears the highlight. Select a BTN1 pad and press backtick: the back-layer trace and J1 pin 1 light up with it.
8. Open the schematic editor. Inspect → Electrical Rules Checker → Run ERC. That is clean too.
9. Check the files the factory receives. From the KiCad project window, open Gerber Viewer and load `fab/dial-board-gerbers.zip`. The same zip uploads to JLCPCB's online Gerber viewer.

## What to confirm

- [ ] Paper template at 100% matches the printed dial, including the five header tabs in the centre hole.
- [ ] A real switch drops into a pocket: legs in the pads, 1.5 mm pegs in the 2.0 mm holes, LED `+` leg in the `+` hole.
- [ ] 100 Ω is bright enough on the white LEDs. If you change LED colour, set `RES_OHM` to 220 for red or green and regenerate.
- [ ] Right-angle headers clear the case (about 6 mm behind the board). Use straight headers only if you have 14–16 mm.
- [ ] The setup page is saved with the 10-button map. Factory firmware is still 4 buttons until then.
- [ ] GPIO39–GPIO42 staying as LED7–LED10 is acceptable (it is, while USB-JTAG stays the default).
- [ ] Overlay `fit-test/dial-board-outline.dxf` on the dial DXF and accept R38.2 versus the R38 / R38.5 circles.
