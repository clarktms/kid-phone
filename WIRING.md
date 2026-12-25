# Kid phone wiring: ESP32-S3 ↔ dial PCB, hook switch, ringer amp

Sources, in priority order:
1. **Firmware pins:** `clarktms/kid-phone`, branch `cursor/incoming-calls-d253` (0.9.4). This is the only branch with hook-switch and MAX98357A support: `src/app_config.h` `APP_PRESET_10_*`, `src/config_store.h`, and the README "10-button case" section. The released `main` (0.9.0, Dec 3) and the `cursor/dial-board-181d` branch have **no** hook switch and **no** I2S amp. Their optional ringer is a bare speaker switched by an S8050 transistor (see the flags below).
2. **Dial board v3:** `/workspace/dial/v3/dial-board-outline.dxf`. It is byte-identical to `hardware/dial-board/fit-test/dial-board-outline.dxf` on `cursor/dial-board-181d`. The socket and pin map comes from that branch's `hardware/dial-board/wiring.csv` and `README.md`.
3. **Case:** `/workspace/case/v4/README.md` (XH1–XH6 naming, the amp, speaker and USB jacks), plus the Nov 12 decision COM→GND / NC→GPIO21.

Pins are given as **GPIO numbers**, so they map 1:1 to the Dupont headers or to the breakout's `IO#` screw terminals. Buttons use the internal pull-up and switch to GND. LEDs are active-high. Each dial LED has its 100 Ω series resistor **on the dial PCB**.

## 1. Dial PCB → ESP32 (JST-XH on the back of the dial board)

Case names XH1–XH6 are numbered by dial angle. The dial-board KiCad names are J1–J6.
**Pin 1** is the counter-clockwise end of each row when you look at the **back** of the board with 12 o'clock up. The back silkscreen marks pin 1. From pin 1 to pin 4 the order is **button, LED, LED, button**.

The printed dial face numbers the pockets counter-clockwise: **2** at 12 o'clock, **1** at about 1:12, **0** at about 2:24, then **9** through **3**.

| Case socket | Board ref | Pin | Net | Signal | ESP32 GPIO | Button on dial (printed face) |
|---|---|---|---|---|---|---|
| **XH1** 4-pin @ 15° (3 o'clock tab) | J2 | 1 | BTN9 | button → GND | **GPIO 8** | 9 |
| | | 2 | LED9 | LED + | **GPIO 41** | 9 |
| | | 3 | LED10 | LED + | **GPIO 42** | 10 (silk "0") |
| | | 4 | BTN10 | button → GND | **GPIO 9** | 10 (silk "0") |
| **XH2** 4-pin @ 72° | J1 | 1 | BTN1 | button → GND | **GPIO 4** | 1 |
| | | 2 | LED1 | LED + | **GPIO 10** | 1 |
| | | 3 | LED2 | LED + | **GPIO 11** | 2 |
| | | 4 | BTN2 | button → GND | **GPIO 5** | 2 (12 o'clock) |
| **XH3** 4-pin @ 144° | J5 | 1 | BTN3 | button → GND | **GPIO 6** | 3 |
| | | 2 | LED3 | LED + | **GPIO 12** | 3 |
| | | 3 | LED4 | LED + | **GPIO 13** | 4 |
| | | 4 | BTN4 | button → GND | **GPIO 7** | 4 |
| **XH4** 4-pin @ 216° | J4 | 1 | BTN5 | button → GND | **GPIO 15** | 5 |
| | | 2 | LED5 | LED + | **GPIO 14** | 5 |
| | | 3 | LED6 | LED + | **GPIO 38** | 6 |
| | | 4 | BTN6 | button → GND | **GPIO 16** | 6 |
| **XH5** 4-pin @ 288° | J3 | 1 | BTN7 | button → GND | **GPIO 17** | 7 |
| | | 2 | LED7 | LED + | **GPIO 39** | 7 |
| | | 3 | LED8 | LED + | **GPIO 40** | 8 |
| | | 4 | BTN8 | button → GND | **GPIO 18** | 8 |
| **XH6** 2-pin GND @ 338° (beside XH1) | J6 | 1 | GND | ground | **GND** | all buttons and LED cathodes |
| | | 2 | GND | ground | **GND** | one wire is enough |

- The sockets are on the back of the five tabs. The XHP-4 / XHP-2 plug goes on the dial side, and the ESP32 end of each wire is a Dupont female (or a screw-terminal wire).
- The GND pour joins every switch ground leg and every LED cathode, so there is **no ground pin on XH1–XH5**.

## 2. Hook switch (Omron SS-5GL2, under the roof, plunger)

| Switch tab | Connect to | Notes |
|---|---|---|
| COM | **GND** | Prior decision (Nov 12) |
| **NC** | **GPIO 21** | Prior decision. The plunger pushes the lever with the handset in the cradle |
| NO | not connected | |

Firmware (`APP_PRESET_10_HOOK_GPIO 21`): GPIO 21 is assignable and has an internal pull-up, and no resistor is needed. NO/NC is a **setup-page choice** (`hook_nc`). The default and the "Use the 10-button case wiring" preset both assume **NO wiring** ("the resting handset closes the switch, the pin reads low"). The NC wiring needs the tick box **"the resting handset opens the switch"**. See the flags.

## 3. Ringer amp: MAX98357A I2S (case amp board)

| MAX98357A pin | Connect to |
|---|---|
| VIN | **5 V** (ESP32 5V pin / breakout 5V terminal). See the power flag |
| GND | **GND** |
| BCLK | **GPIO 1** |
| LRC (WS) | **GPIO 2** |
| DIN | **GPIO 47** |
| SD | not connected (chip enables itself) |
| GAIN | not connected (~9 dB) |
| Speaker + / − (screw terminal) | ringer speaker + / − |

- This is the 10-button case preset: BCLK 1, LRC 2, DIN 47. The firmware uses all three pins or none.

## 4. Speaker

| From | To |
|---|---|
| Ringer speaker (DWEII 31 × 28 × 15, in the case) | MAX98357A speaker screw terminal (+ / −) |

- The MAX98357A drives the speaker from its own output. Only the S8050 ringer on 0.9.0 main switches the speaker from a GPIO (see flags).

## 5. Handset audio

| From | To |
|---|---|
| Handset (USB audio class) | ESP32 **native USB** port (GPIO 19/20, USB host), through the panel-mount USB-C extender in the **left side wall** |
| Native-port VBUS | needs the **USB-OTG solder pad bridged** so the handset gets 5 V |

- There are no GPIO wires for handset audio. The handset plugs in over USB.

## 6. Power

| From | To |
|---|---|
| 5 V USB charger → back-panel USB-C extender | ESP32 **COM** USB-C port (UART bridge) |
| ESP32 5V pin (or breakout 5V terminal) | MAX98357A VIN. Which side powers the amp, 5 V or 3.3 V, is still unconfirmed (see flags) |

- The firmware README warns: with the USB-OTG pad bridged, never plug the native port into a computer, and don't feed a second supply into the 5V pin.

## Overall

```mermaid
flowchart LR
  PWR[USB 5V charger] -->|back-panel USB-C extender| COM[ESP32-S3 COM port]
  HS[USB handset] -->|left-wall USB-C extender| NAT[ESP32 native USB GPIO19/20]
  subgraph DIAL[Dial PCB v3]
    X2[XH2 J1 72°: B1 G4, L1 G10, L2 G11, B2 G5]
    X1[XH1 J2 15°: B9 G8, L9 G41, L10 G42, B10 G9]
    X5[XH5 J3 288°: B7 G17, L7 G39, L8 G40, B8 G18]
    X4[XH4 J4 216°: B5 G15, L5 G14, L6 G38, B6 G16]
    X3[XH3 J5 144°: B3 G6, L3 G12, L4 G13, B4 G7]
    X6[XH6 J6 338°: GND, GND]
  end
  X2 --> ESP[ESP32-S3 GPIOs]
  X1 --> ESP
  X5 --> ESP
  X4 --> ESP
  X3 --> ESP
  X6 -->|GND| ESP
  HK[SS-5GL2 hook switch] -->|NC → GPIO21| ESP
  HK -->|COM → GND| ESP
  ESP -->|BCLK GPIO1 / LRC GPIO2 / DIN GPIO47| AMP[MAX98357A]
  ESP -->|5V, GND| AMP
  AMP -->|SPK+ / SPK−| SPK[Ringer speaker]
```

## Flags

1. **Which firmware has the hook switch and I2S ringer.** Hook (GPIO 21) and I2S ringer (1/2/47) exist only on `cursor/incoming-calls-d253` (0.9.4). Released `main` 0.9.0 (Dec 3) says "there is no hook switch yet" and has no I2S output. If Clark runs 0.9.0, the hook switch and the MAX98357A do nothing.
2. **NO vs NC on the hook.** The prior decision (Nov 12) is **NC → GPIO21**. The firmware preset and default are **NO** (`hook_nc` missing = NO wiring). With NC wired, tick "the resting handset opens the switch" on the Hook switch and ringer card. Otherwise on-hook and off-hook will be swapped.
3. **Two different ringer designs.** 0.9.0 `main` describes an **S8050 NPN** ringer: one GPIO (picked on the page), 1k to the base, 10k base to GND, speaker + to 5V, and the **IN-OUT** pad bridged. The 0.9.4 incoming-calls branch describes the **MAX98357A** on GPIO 1/2/47. The case holds a MAX98357A, so the 0.9.4 pins apply. With the S8050 circuit, don't use GPIO 1/2/47 as three I2S pins.
4. **Amp supply.** The 0.9.4 notes say the 5V pin read about 0.4 V on the bench with the USB-OTG pads bridged, so the amp was moved to 3.3 V with "Low-power ringer" on. The fix is real 5 V on VIN (for example from the 5 V after the bridge, or a 470–1000 µF cap). Which 5V source Clark's board really gives the amp is **unconfirmed**.
5. **Dial map vs firmware defaults.** The dial board uses the 10-button preset: buttons 4, 5, 6, 7, 15, 16, 17, 18, 8, 9 and lights 10, 11, 12, 13, 14, 38, 39, 40, 41, 42. Stock firmware defaults to 4 buttons (4–7, lights 15–18). **Press "Use the 10-button case wiring" and save**, or the dial buttons 5–10 and the lights won't match.
6. **Pin-1 direction.** The board README says pin 1 is the CCW end as seen from the **back**, and the same button is the clockwise one from the face. Check the pin-1 mark on the back silk before crimping. Getting it backwards swaps the two buttons and the two LEDs within a plug.
7. **Unsafe or special S3 GPIOs:**
   - None of the 24 signals used (20 dial + hook 21 + I2S 1/2/47) is a strapping pin (0/3/45/46), USB (19/20), flash (26–32) or octal PSRAM (33–37).
   - GPIO 39–42 (LED7–LED10) are the pad-JTAG pins. They are fine while USB-JTAG stays the default.
   - GPIO 1 and 2 (I2S) are ADC pins, which is fine for I2S.
   - On the breakout, **don't use RST**, which is the reset line, not a GPIO.
8. **Not confirmed:**
   - Which firmware Clark will flash (0.9.0 main vs 0.9.4 branch).
   - The screw-terminal breakout's exact terminal order (assumed to mirror the DevKitC GPIO labels).
   - The real hook NO/NC sense once the plunger and lever are assembled.

## Reversed dial LEDs (common on 3.3 V)

The diagram above is the original wiring: XH6 (dial common) goes to ESP GND, each LED anode goes to its GPIO through 100 Ω, and each button closes to that ground pour.

On this board the ten white LEDs were soldered backwards. The cathode now goes through the 100 Ω resistor to the GPIO, and the anode goes to the shared ground pour. The workaround is to move the XH6 wire from ESP GND to ESP 3.3 V, then on the setup page tick **Dial common wired to 3.3 V (LEDs reversed)** and press Save. The box is off unless ticked. The choice is stored on the phone (NVS key `dial_3v3`) and takes effect without a restart.

With the box ticked, firmware 0.9.6 does three things and leaves everything else alone:

- The ten light pins (GPIO 10, 11, 12, 13, 14, 38, 39, 40, 41, 42) turn the LED on by going low, and sit high while the LED is off. That includes normal use and the `/hwtest` page (one light, All on, All off, Chase). They are driven high as soon as the saved choice is known at boot, so they do not flash on.
- The ten button pins (GPIO 4, 5, 6, 7, 15, 16, 17, 18, 8, 9) use the internal pull-down and count as pressed when the pin is high. The `/hwtest` press counters follow that.
- The hook stays on GPIO 21, to GND, active-low. It is not part of the dial pour.

**Caveat:** with XH6 on 3.3 V, the dial board's ground pour is live at 3.3 V. It must not touch ESP GND, the case, the hook common, or any other ground. That shorts 3.3 V to ground. Leave the box unticked, and move XH6 back to GND, when the LEDs are soldered the original way (anode toward the GPIO).
