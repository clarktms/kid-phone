# Dial board

A 2-layer, 1.6 mm ring PCB for the 10-button rotary dial. It sits in the printed dial, one SZBUHNA illuminated switch per pocket, and brings every button and LED out on JST-XH plugs. The ESP32 end of each wire is still a Dupont female.

KiCad 8 project. Regenerate everything with `python3 hardware/dial-board/tools/gen_dial_board.py` (needs KiCad 8 `pcbnew` and `kicad-cli` on `PYTHONPATH`). The only electrical knob is `RES_OHM` at the top of that script. The one-button pictures are `python3 hardware/dial-board/tools/plot_button_docs.py`.

## What you are looking at

| | |
|---|---|
| Outline | 76.4 mm outer diameter, 1.6 mm thick. The main centre hole is 40.6 mm, with five tabs sticking 7.0 mm into it. The tab at 3 o'clock is wider than the other four so the ground socket can sit beside J2. |
| Why those diameters | The DXF wall is R38.5 and there is a second circle at R38. The board outer radius is 38.2 mm: 0.3 mm inside the wall, 0.2 mm outside R38. The hole is 0.3 mm larger than the DXF R20. Confirm the paper template against the printed part before ordering. |
| Switches | SZBUHNA 12×12 mm, 6-pin, white LED (Amazon B0F2P86CCR). Hand soldered. |
| LEDs | White. Series resistor is **100 Ω** 0805. Change `RES_OHM` and regenerate; 220 Ω is the alternate if the LEDs are swapped for red or green. |
| Connector | Five JST-XH B4B-XH-A vertical 4-pin sockets, one pair of buttons each, plus one B2B-XH-A 2-pin socket for the shared ground. All six are through-hole, on the **bottom** of the board (inside the phone), soldered by hand. |
| Ground | Solid GND pour on the front and the back, stitched with vias. Switch ground legs and LED cathodes drop into the pour, and the pour returns to both pins of J6. |

The single 2×13 from the first draft is gone. Twenty signals would not fit through one neck. Splitting the connector is what made the board routable.

## Button order

The `TOP` silk and the arrow are 12 o'clock, which is +Y in the dial DXF. The 3D-printed dial face numbers the pockets **counter-clockwise**: `2` at 12:00, `1` at about 1:12, `0` at about 2:24, then `9` through `3`. The table below walks those same pockets clockwise from the top, which is how `BUTTONS` is written.

| Silk | Angle | Button GPIO | LED GPIO |
|---|---|---|---|
| 2 | 90° (12 o'clock) | GPIO5 | GPIO11 |
| 1 | 54° | GPIO4 | GPIO10 |
| 10, also silk `0` | 18° | GPIO9 | GPIO42 |
| 9 | −18° | GPIO8 | GPIO41 |
| 8 | −54° | GPIO18 | GPIO40 |
| 7 | −90° | GPIO17 | GPIO39 |
| 6 | −126° | GPIO16 | GPIO38 |
| 5 | −162° | GPIO15 | GPIO14 |
| 4 | 162° | GPIO7 | GPIO13 |
| 3 | 126° | GPIO6 | GPIO12 |

This is the map Clark types on the firmware setup page. Stock firmware still defaults to 4 buttons (GPIO 4–7, lights 15–18) until that page is saved. This repo does not change the firmware.

To renumber, edit both `BUTTONS` and `PAIRS` in `tools/gen_dial_board.py` and regenerate. `PAIRS` is the adjacent sockets: `J1 (2, 1)`, `J2 (10, 9)`, `J3 (8, 7)`, `J4 (6, 5)`, `J5 (4, 3)`.

## Jumper wiring

The sockets stand on the back of the tabs, inside the phone. Hold the board with 12 o'clock up and look at that side. Pin 1 is the counter-clockwise end of each row, marked on the back silkscreen. From pin 1 toward pin 4 the order is button, LED, LED, button. The first of those is the button that is counter-clockwise on this back view. That same button is the clockwise one when you look at the face. There is no ground pin on these five sockets. Silk on the back of the tab reads the two button numbers (`2 1` on J1, and the same pattern around the ring) and `GND` on the ground socket.

J6 is the ground plug. It is the 2-pin socket on the 3 o'clock tab, clockwise of J2 when you look at the face, silkscreened `GND` on the back. Both of its pins are GND. One ground wire from J6 is enough for the whole dial; the pour already joins every switch and every LED cathode to those pins.

Crimp an XHP-4 for each pair and an XHP-2 for ground, with SXH-001T-P0.6 contacts. The other end of each wire is a Dupont female for the ESP32.

| Socket | Pin | Net | ESP32 |
|---|---|---|---|
| J1 | 1 | BTN1 | GPIO4 |
| J1 | 2 | LED1 | GPIO10 |
| J1 | 3 | LED2 | GPIO11 |
| J1 | 4 | BTN2 | GPIO5 |
| J2 | 1 | BTN9 | GPIO8 |
| J2 | 2 | LED9 | GPIO41 |
| J2 | 3 | LED10 | GPIO42 |
| J2 | 4 | BTN10 | GPIO9 |
| J3 | 1 | BTN7 | GPIO17 |
| J3 | 2 | LED7 | GPIO39 |
| J3 | 3 | LED8 | GPIO40 |
| J3 | 4 | BTN8 | GPIO18 |
| J4 | 1 | BTN5 | GPIO15 |
| J4 | 2 | LED5 | GPIO14 |
| J4 | 3 | LED6 | GPIO38 |
| J4 | 4 | BTN6 | GPIO16 |
| J5 | 1 | BTN3 | GPIO6 |
| J5 | 2 | LED3 | GPIO12 |
| J5 | 3 | LED4 | GPIO13 |
| J5 | 4 | BTN4 | GPIO7 |
| J6 | 1 | GND | GND |
| J6 | 2 | GND | GND |

The same table is `wiring.csv`.

### How the sockets sit

These are vertical top-entry housings (B4B-XH-A and B2B-XH-A), not the side-entry S4B, placed on the bottom copper. A side-entry shroud is about 9 mm long and would hang past the tab into the centre hole. The vertical body is about 6 mm deep the other way, so it stays on the tab. The latch faces the centre hole. The housing is about **10 mm** tall off the bottom, into the phone. The tabs still end at radius 13.3 mm, which is 7.0 mm into the 20.3 mm hole, same as before. Only the 3 o'clock tab is wider (half-width 11.55 mm in the hole, back to 7.2 mm where it meets the ring) so J2 and J6 fit side by side.

## Switch pinout

Metered on the SZBUHNA part, and confirmed from the underside. Each leg is always shorted to the leg straight across the body (the 12.5 mm pair). Pressing connects that pair to the other 12.5 mm pair, which is 5 mm away. Both legs of a 12.5 mm pair share a pad number, so turning the switch 180° still works: one pair is the button net, the other pair is GND.

![Underside of the switch. The red line joins one always-connected pair, the blue line the other.](docs/switch-pin-pairs.png)

In that photo the red line joins the upper-left leg to the upper-right leg, and the blue line joins the lower-left leg to the lower-right leg. Those are the two always-connected pairs. Pressing connects red to blue. The two black nubs, and the LED legs with the white plastic standoffs, sit on the axis at right angles to those pairs.

On the board, with button 2 at 12 o'clock viewed from the front: the button pair is the lower horizontal pair, and the ground pair is the upper horizontal pair. A press joins each button leg to the ground leg 5 mm above it, on the same side. The LED `+` hole is the top one, toward the rim. The LED `−` hole is the bottom one, toward the centre.

The body is symmetric, so the LED can end up either way round. The outer hole is marked `+` on **both** sides of the board. Before soldering, test each LED with a meter on the diode setting and drop the positive leg into the `+` hole.

## One button, up close

Button 2, at 12 o'clock, is the example. The other nine are the same circuit, with their own GPIO pins.

- `docs/annotated-button.png` — button 2 and socket J1, drawn from this board. Front copper is red, back copper is blue. Numbered arrows pick out each switch pin, the LED pins, R2, both traces, the ground pour, the vias, the peg holes, and the nearest mounting hole. The key under the picture is sized for a phone.
- `docs/button-circuit.png` — the same button as a schematic. GPIO5 goes through the switch to ground. GPIO11 goes through 100 Ω and the white LED to ground.

## Mounting holes

Five unplated 2.7 mm holes for M2.5 (M2 also fits). Each has a 5 mm diameter keepout and a silk ring. The buttons are every 36°, so a hole in every gap would sit on a switch. These five take every other gap, 72° apart, including the 3 o'clock gap between buttons 10 and 9. The JST sockets are on the inner tabs and do not reach these holes. Angles below are from 12 o'clock, clockwise, looking at the face. Coordinates are millimetres. Board origin is the dial centre. DXF origin is the sketch origin, which is board (0, 0) plus (7.5, 20). All five are at radius 35.60 mm.

| Hole | Face angle | Board x, y | DXF x, y |
|---|---|---|---|
| MH1 | 18° | 11.00, 33.86 | 18.50, 53.86 |
| MH5 | 90° | 35.60, 0.00 | 43.10, 20.00 |
| MH4 | 162° | 11.00, −33.86 | 18.50, −13.86 |
| MH3 | 234° | −28.80, −20.93 | −21.30, −0.93 |
| MH2 | 306° | −28.80, 20.93 | −21.30, 40.93 |

The printed part does not have screw posts in the DXF. The switches retain the board; these holes are there if the case grows posts. They are in the fit-test STL.

## Pegs

The two holes in each pocket are the switch's plastic alignment pegs. They are on the LED axis, the same line as the two LED holes, 2.15 mm inboard of each LED leg and 8.2 mm apart. That matches the DXF: the two R1 holes at radii 24.9 mm and 33.1 mm sit on the radial centreline of the pocket. The photo above shows the same thing, nubs beside the white-standoff LED legs.

The real pegs are about 1.5 mm across. The DXF draws the holes at 2.0 mm because the print swells. The PCB and the STL keep the holes at **exactly 2.0 mm** so a swollen peg still fits. Every other drill in the STL is 0.2 mm larger than the board, for a paper or filament check.

| Hole | Pad copper | Drill |
|---|---|---|
| Switch leg (four) | 1.90 mm | 1.10 mm |
| LED leg (two) | 1.80 mm | 1.10 mm |
| Alignment peg (two) | none | 2.00 mm |
| J1–J5 socket pin | 1.70 × 1.95 mm | 0.95 mm |
| J6 socket pin | 1.70 × 2.00 mm | 1.00 mm |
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
| Assembly | Economic PCBA, **top side only** |

Five boards are on the order of $2 before shipping. The zip is `fab/dial-board-gerbers.zip` (Gerbers, Excellon drill, separate plated and non-plated).

Assembly is the ten 100 Ω resistors and nothing else. Upload:

- `fab/dial-board-bom.csv` — one line, columns `Comment`, `Designator`, `Footprint`, `LCSC Part #`. The part is **C17408**, UNI-ROYAL 0805W8F1000T5E, 100 Ω 1% 0805, 125 mW. It is in JLCPCB's basic library (checked November 2026), so economic assembly applies.
- `fab/dial-board-cpl.csv` — columns `Designator`, `Mid X`, `Mid Y`, `Layer`, `Rotation`. All ten are `Top`. The angle is the KiCad footprint angle: 0° means the long axis of the 0805 lies along +X, pad 1 toward −X, which is how JLCPCB draws that package. 180° is the same part.

The switches, the six JST sockets, and the DNP capacitors are not in either file. Solder those by hand. The sockets are through-hole on the bottom; the resistors and the empty capacitor pads are the only SMD parts, and they stay on the top. There is no bottom-side SMD. The shopping list, including the XHP-4 / XHP-2 housings and the SXH-001T-P0.6 contacts, is `fab/dial-board-parts.csv`. Do not upload that file to the assembly form.

## Assembly

1. Print the 1:1 PDF at 100% and check the 50 mm bar. Offer it up to the dial and to one switch.
2. Meter each LED. Fit it so the positive leg goes in the `+` hole. The switch works either way round.
3. The ten 100 Ω resistors are placed by JLCPCB. Leave C1–C10 empty unless a contact chatters; the firmware already uses internal pull-ups.
4. Solder the five 4-pin sockets and the 2-pin ground socket on the **back** of the tabs, the side that faces into the phone. With 12 o'clock up, pin 1 is the counter-clockwise end. The latch faces the centre hole.
5. Solder the switches from the front.
6. Crimp the five XHP-4 plugs and the XHP-2 ground plug, and jumper them to the ESP32 using the table above. Save the 10-button map on the setup page. Until you do, the firmware still expects 4 buttons.

## Checks already run

KiCad 8.0.9 DRC, errors and warnings: **0 violations, 0 unconnected**. ERC: **0**. Report is `fab/drc-report.txt`.

Geometry audit, separate from DRC: closest copper to the board edge is 0.82 mm (the floor is 0.5 mm). Closest copper to a mounting-hole centre is 3.73 mm (the keepout is 2.5 mm). Pads, traces, and silk stay out of the peg holes and the mounting holes.

Front and back plots: `renders/dial-board-top.png`, `renders/dial-board-bottom.png`. The back plot is the one with the socket outlines, pin-1 marks, button numbers, and `GND`. The 3D view from the bottom, with the housings standing off the back, is `renders/dial-board-3d.png`. The 1:1 print is `fit-test/dial-board-1to1.pdf` and has the face and the back, both at actual size.

## How to inspect and test in KiCad

This is on Windows. KiCad 8 is free.

1. Install KiCad 8 from [kicad.org](https://www.kicad.org). Use the 8.0 installer. This board was drawn in 8.0.9.
2. Download this branch, `cursor/dial-board-181d`, or clone the repo and check that branch out.
3. Open `hardware/dial-board/dial-board.kicad_pro`.
4. Open the PCB editor.
5. Inspect → Design Rules Checker → Run DRC. A clean board reports 0 violations. The saved report is `fab/drc-report.txt`.
6. View → 3D Viewer to turn the board over.
7. Click a pad to select it. The backtick key (`, the key left of 1) highlights that pad's whole net, and a second press clears the highlight. Select a BTN2 pad and press backtick: the back-layer trace and J1 pin 4 light up with it. Pin 1 of that socket is BTN1.
8. Open the schematic editor. Inspect → Electrical Rules Checker → Run ERC. That is clean too.
9. Check the files the factory receives. From the KiCad project window, open Gerber Viewer and load `fab/dial-board-gerbers.zip`. The same zip uploads to JLCPCB's online Gerber viewer.

## What to confirm

- [ ] Paper template at 100% matches the printed dial. The five tabs still reach 7.0 mm into the hole. The 3 o'clock tab is the wide one.
- [ ] A real switch drops into a pocket: legs in the pads, 1.5 mm pegs in the 2.0 mm holes, LED `+` leg in the `+` hole.
- [ ] 100 Ω is bright enough on the white LEDs. If you change LED colour, set `RES_OHM` to 220 for red or green and regenerate.
- [ ] The JST housings (about 10 mm tall on the back of each tab, inside the phone) clear whatever sits in the case behind the dial. The latch faces the centre hole. The faceplate side has the buttons and no sockets.
- [ ] The setup page is saved with the 10-button map. Factory firmware is still 4 buttons until then.
- [ ] GPIO39–GPIO42 staying as LED7–LED10 is acceptable (it is, while USB-JTAG stays the default).
- [ ] Overlay `fit-test/dial-board-outline.dxf` on the dial DXF and accept R38.2 versus the R38 / R38.5 circles.
