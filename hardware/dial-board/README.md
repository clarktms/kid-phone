# Dial board (work in progress)

This is an incomplete snapshot of the 10-button rotary-dial PCB. It is not ready to order.

KiCad 8.0.9 is installed and `pcbnew` loads. The generator is `tools/gen_dial_board.py`. It builds the board outline, the metered SZBUHNA switch footprint, the right-angle 2×13 header, the four M2.5 mounting holes, and the silkscreen (button numbers, anode `+` on both sides, `TOP` at 12 o'clock). White LEDs use a 100 Ω series resistor (`RES_OHM`), with 220 Ω noted as the red/green alternate. The GPIO map avoids the strapping, USB, and octal-PSRAM pins.

## What is not done

Signal routing is not finished, so this snapshot does not yet include a DRC-clean board, Gerbers, a BOM, a position file, the fit-test STL, the 1:1 PDF, or renders.

The six lane buttons (1, 6, 7, 8, 9, 10) have an explicit inner-lane route in `build_routes()`. Buttons 2, 3, 4, and 5 do not. On the front copper, the shortest LED paths for buttons 2, 3, and 4 all cross each other, and forcing one of them to avoid the other two leaves no path. The same kind of jam shows up on the back copper for the button nets. `route()` still calls the older grid router, which is not wired to `build_routes()` and is not the path to use.

`PASSIVE_LOCAL` moves button 3's capacitor to local `(-6.5, -11.0)` and button 4's resistor to `(1.4, 13.6)`. Both stay on their own side of the switch. Their pads leave the header-neck rows (`|y| < 2.6`) and they stay out of the inner-lane, mid-lane, and rim bands, so those three corridors are still open. That does not yet yield a disjoint route: once buttons 3 and 4 take a corridor, buttons 2 and 5 lose every path to the header on both copper layers. Button 2's own switch tie has to be treated as the same net as `BTN2`; stamping it as a foreign wall makes `BTN2` look unreachable when it is not.

`images/route-fail.svg` is a debug dump from an earlier failed route, not a fab preview.
