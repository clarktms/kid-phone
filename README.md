# Kid Phone

![Finished pink 10-button Kid Phone on a desk, with glowing illuminated buttons and a matching pink handset](docs/assets/hero.jpg)

**[3D Print Files (MakerWorld)](https://makerworld.com/en/models/3915366-kidphone#profileId-4548610)** · **[Live guide](https://kidphone.clarktms.com)** · **[Browser installer](https://kidphone.clarktms.com/install.html)** · **[Download kid_phone_app.bin](https://kidphone.clarktms.com/firmware/kid_phone_app.bin)**

A Wi-Fi landline for kids: an ESP32-S3, a USB telephone handset, and illuminated buttons. Pick up the handset, press a lit button, and the phone calls that person through **your own Twilio account**. There is no cell plan, no screen, and no app for the child. Parents set who can call, when the phone is awake, and how long a call can last.

This repository is a fork of [AllanBinder/kid-phone](https://github.com/AllanBinder/kid-phone). The original project is a toddler phone that calls family over Twilio, with a browser installer and a parent setup page. Allan’s build guide is still a useful starting point: [muonsortes.com/toddler-phone](https://muonsortes.com/toddler-phone).

Firmware on this branch is **0.9.24**. License: [Apache 2.0](LICENSE).

## What’s new in this fork

- **Inbound and outbound calls** through Twilio, including several kid phones on one Twilio account. One kid phone can call another by that phone’s name (`kidphone-` plus six hex digits) with no phone-network hop.
- **Calling modes** on the setup page:
  - **Kid mode** (the default): the people on the buttons. Bedtime and each person’s calling hours stay in force. Two optional checkboxes, both off until a parent turns them on, let Kid mode also use **Calls allowed**:
    - **Allow inbound calls on approved list**: a number on Calls allowed can ring this phone. Buttons still ring. Anyone else is still declined.
    - **Allow outbound calls on approved list**: a number on Calls allowed can be dialled. Buttons still call their own numbers. Bedtime still applies.
    Those extras are how a parent can allow more than the ten case buttons without leaving Kid mode. Calls allowed holds up to eight extra numbers.
  - **Advanced: approved numbers are set on this page**: buttons plus the **Calls allowed** list.
  - **Advanced: approved numbers are set on this page, and the phone can add a number**: an unlisted outgoing call asks first. The handset says the number is not on the approved list; press 1 to add it, or 2 to call once.
  - **Full phone**: any incoming and outgoing call.
- **Opt-in 911.** Off until a parent turns **Allow 911 calls** on. When it is on, 911 works in every mode, including bedtime. Twilio may need an emergency address on the account.
- **US 10-digit dialing.** A 10-digit US number such as `5555550100` or `(555) 555-0100` is stored and matched as `+1` plus those digits. That applies to button contacts, **Calls allowed**, portal dialing, and VoIP adapter dialing. A leading `1` is not required. Dashes, spaces, dots, and parentheses are ignored.
- **Tabbed web portal** at `http://kidphone.local/` (or the phone’s IP address): Status, Calls, Sound, Hardware, and Setup. From there a parent sets contacts, schedules, bedtime, secret messages, pin mapping, Wi-Fi, over-the-air firmware updates, and crash or watchdog diagnostics.
- **Custom GPIO pins** for buttons, lights, the hook switch, and the ringer, with safe defaults that stay off the octal-PSRAM pins (GPIO 33–37).
- **Optional VoIP adapter** build (`voip-adapter`) for hiding inside a vintage rotary or touch-tone analog phone: Seeed XIAO ESP32S3, ES8311 codec, and a Silvertel AG1171 SLIC.

## 3D-printed enclosure

**Print files:** [MakerWorld listing](https://makerworld.com/en/models/3915366-kidphone#profileId-4548610)

**PLA filament:** [Amazon](https://link.amazon/B0gTLHvIe)

**Translucent PLA filament (for illuminated button caps/light pipes):** [Amazon](https://link.amazon/B0c67GP6j)

The printed 10-button case is optional. Stock firmware still starts with four buttons until a parent presses **Use the 10-button case wiring** on the Hardware tab.

Hardware notes that can still change:

- The dial PCB in [`hardware/dial-board/`](hardware/dial-board/) has five unplated **2.7 mm** holes. They take **M2.5** screws; **M2** also fits. The printed part does not have to use those holes: the switches can retain the board.
- The [MakerWorld listing](https://makerworld.com/en/models/3915366-kidphone#profileId-4548610) specifies the case fasteners, heat-set inserts, and printed bolts. Follow those files for insert size and hardware.
- Print the dial-board [1:1 PDF](docs/downloads/dial-board-1to1.pdf) at 100% and check it against the printed dial before ordering boards. Gerbers: [docs/downloads/dial-board-gerbers.zip](docs/downloads/dial-board-gerbers.zip).

Wiring for the dial PCB, hook, and ringer is in [`WIRING.md`](WIRING.md). That file still describes an NC hook on GPIO 21. Firmware’s 10-button preset assumes **COM and NO** (the pin reads low while the handset is down). If the case uses NC, tick **The resting handset opens the switch** on the setup page.

## Parts list

### 10-button Kid Phone

| Part | Notes | Buy |
|---|---|---|
| ESP32-S3 development board (N16R8) | DevKitC-1 or the same pinout, N16R8 (16 MB flash, 8 MB octal PSRAM). Two USB-C ports: **COM** for flashing and power, **USB/OTG** for the handset. | [Amazon](https://link.amazon/B0394jxL6) |
| USB telephone handset | USB Audio Class, typically a LIXADA retro handset (“AB17X USB Audio”). Plug it into the native **USB** port. | [Amazon](https://link.amazon/B04zRIiVh) |
| MAX98357A I2S amplifier | Optional ringer and speakerphone. VIN wants a real 5 V supply. | [Amazon](https://link.amazon/B067JHFCE) |
| 8 Ω speaker | Ringer and speakerphone. | [Amazon](https://link.amazon/B01UBq1yB) |
| 10 illuminated push buttons (with LED light) | The dial PCB is drawn for SZBUHNA 12×12 mm switches with white LEDs. Hand-soldered. | [Amazon](https://link.amazon/B0bBQQ5qh) |
| Hook limit switch | Optional lever-arm microswitch (Omron SS-5GL or the same shape, COM / NO / NC). | [Amazon](https://link.amazon/B0a8yXJSr) |
| Dial PCB (optional) | 2-layer, 1.6 mm FR-4 ring board. Download [`docs/downloads/dial-board-gerbers.zip`](docs/downloads/dial-board-gerbers.zip) and the [1:1 PDF](docs/downloads/dial-board-1to1.pdf). Series resistors are 100 Ω on the board. | Upload the ZIP to PCBWay, JLCPCB, or OSH Park, or skip the PCB and wire buttons by hand |
| USB-C panel extender | Panel-mount USB-C if the case uses extenders. | [Amazon](https://link.amazon/B02cOikKm) |
| M2 screw kit | Case and board fasteners. Dial PCB holes also take M2.5. | [Amazon](https://link.amazon/B0fo6tgY9) |
| Metric screw kit | Assorted metric machine screws for the case and board. | [Amazon](https://link.amazon/B0btDpgG5) |
| Heat-set insert kit | Case inserts. Match the insert size in the MakerWorld print files. | [Amazon](https://link.amazon/B0bMQIluI) |
| PLA filament | For the optional printed 10-button case. | [Amazon](https://link.amazon/B0gTLHvIe) |
| Translucent PLA filament (for illuminated button caps/light pipes) | Lets the button LEDs show through printed caps or light pipes. | [Amazon](https://link.amazon/B0c67GP6j) |
| JST-XH 4-pin connectors (button wires) | Button wiring. | [Amazon](https://link.amazon/B05sJdv42) |
| JST-XH 2-pin connectors (ground wires) | Ground wiring. | [Amazon](https://link.amazon/B0a8hJBfH) |
| Dupont connector kit (speaker) | Speaker wiring. | [Amazon](https://link.amazon/B02gZJq9Z) |
| Extra wire (switch connector) | Hook and switch leads. | [Amazon](https://link.amazon/B01cST1dP) |
| Heat shrink tubing | Insulate soldered joints. | [Amazon](https://link.amazon/B07Avkqbl) |
| USB-C power cable | A **data** USB-C cable for the first flash. Charge-only cables cannot flash. | [Amazon](https://link.amazon/B04a6W9JA) |
| USB-C wall charger | Powers the phone after setup. Use the COM USB-C port. | [Amazon](https://link.amazon/B0bCGiRd6) |
| Non-slip pads for bottom of phone (Gorilla pads) | Keeps the printed case from sliding on a desk. | [Amazon](https://link.amazon/B09QKVktg) |

A first build can start with four buttons and no hook or speaker. Lights are optional: a button with no light still calls.

### Tools & Soldering Supplies

| Part | Notes | Buy |
|---|---|---|
| Soldering iron | For buttons, connectors, and the USB-OTG pad. | [Amazon](https://link.amazon/B07ayofap) |
| Solder wire | Electronics solder for the board and connectors. | [Amazon](https://link.amazon/B0cUDTydE) |
| Flux | Helps solder flow on pads and leads. | [Amazon](https://link.amazon/B0gacixH0) |
| Solder wick | Cleanup for bridges and extra solder. | [Amazon](https://link.amazon/B0dN3O5gT) |
| Tip tinner | Keeps the iron tip tinned. | [Amazon](https://link.amazon/B0236cPW9) |
| Heat-set insert tips | Iron tips for installing heat-set inserts. | [Amazon](https://link.amazon/B0dVYL8dG) |

### Vintage phone VoIP adapter (`voip-adapter`)

<details>
<summary>Optional parts for a rotary or touch-tone analog phone</summary>

| Part | Notes | Buy |
|---|---|---|
| Seeed XIAO ESP32S3 | 8 MB flash. This image logs over USB CDC because GPIO 43 and 44 are codec I2S. | [Amazon — TODO: add affiliate link](#) |
| ES8311 + NS4150B audio board | Codec and speaker amp for the analog line. Firmware comments note that NS4150B gain and line level still need a bench check. | [Amazon — TODO: add affiliate link](#) |
| Silvertel AG1171 SLIC | Talk battery, ring, and hook detect for a plain analog phone. | [Amazon — TODO: add affiliate link](#) |
| Perfboard, headers, USB-C | Enough to hide the adapter inside the phone shell. | [Amazon — TODO: add affiliate link](#) |

</details>

Some links above are Amazon affiliate links. If you buy through them, this project may earn a small commission at no extra cost to you.

## Wiring and pinout

Buttons need no resistor: one leg to the GPIO, the other to GND. The firmware uses the internal pull-up and ignores bounces shorter than 30 ms. Lights are active high: GPIO, then a 330 Ω resistor, then the LED’s long leg, short leg to GND. The dial PCB already has 100 Ω resistors on the board.

Pins a parent may assign: **1, 2, 4–18, 21, 38–42, 47**. The setup page refuses anything else, including a pin used twice. GPIO **33–37** are left out because they belong to octal PSRAM on N16R8 boards. Also reserved: strapping pins 0, 3, 45, 46; USB 19 and 20 (the handset); flash 26–32; UART 43 and 44; status LED 48.

### Factory defaults (four buttons)

A factory reset returns here. There is no hook and no ringer until you save them.

| Person | Button (other lead to GND) | Light |
|---|---|---|
| 1 | GPIO 4 | GPIO 15 |
| 2 | GPIO 5 | GPIO 16 |
| 3 | GPIO 6 | GPIO 17 |
| 4 | GPIO 7 | GPIO 18 |

### 10-button case preset

On the Hardware tab, press **Use the 10-button case wiring**. That sets ten buttons, ten lights, the hook, and the ringer.

| Function | GPIOs, button 0 through 9 |
|---|---|
| Buttons | 4, 5, 6, 7, 15, 16, 17, 18, 8, 9 |
| Lights | 10, 11, 12, 13, 14, 38, 39, 40, 41, 42 |
| Hook | 21 |
| Ringer BCLK, LRC, DIN | 1, 2, 47 |

With the USB jacks at the bottom of a DevKitC-1, pins 4–18 sit on the left header. Pins 1, 2, 21, 38–42, and 47 sit on the right.

**Handset.** Native USB port (GPIO 19/20). Bridge the board’s **USB-OTG** solder pad so that port powers the handset. After that pad is bridged, never plug the native USB port into a computer.

**Hook.** COM and one contact between the hook GPIO and GND. Default and case preset: **NO**, pin low while the handset is down.

**Ringer.** MAX98357A: BCLK, LRC, DIN to the three pins. Leave SD and GAIN open. Speaker on the amp output. All three pins or none. **Low-power ringer** starts on, for an amp running from 3.3 V. The louder fix is 5 V on VIN, or a 470–1000 µF capacitor across VIN and GND.

Dial-board socket maps and the reversed-LED 3.3 V option are in [`WIRING.md`](WIRING.md) and [`hardware/dial-board/README.md`](hardware/dial-board/README.md).

## Quick start: build, flash, and setup

You need a 2.4 GHz Wi-Fi network, a Twilio account with one voice number, and Chrome or Edge on a computer for the first flash. Safari, Firefox, phones, and tablets cannot flash the board.

### 1. Build and flash with PlatformIO

```sh
# Kid Phone (ESP32-S3 DevKit, 16 MB)
pio run -e esp32s3
pio run -e esp32s3 -t upload --upload-port /dev/cu.usbserial-XXXX
pio device monitor -p /dev/cu.usbserial-XXXX -b 115200

# Vintage-phone adapter (Seeed XIAO ESP32S3, 8 MB)
pio run -e voip-adapter
pio run -e voip-adapter -t upload --upload-port /dev/cu.usbmodemXXXX
```

On Windows, `install-new-phone.bat` builds the browser installer image for a new board. `build-update.bat` builds `firmware.bin` for **Update firmware** on a phone that is already set up.

If the upload cannot connect, hold **BOOT**, tap **RST**, release BOOT, and try again. Plug the cable into **COM**, not the handset USB port.

The published browser installer is at [https://kidphone.clarktms.com/install.html](https://kidphone.clarktms.com/install.html). For a manual portal upload, download [kid_phone_app.bin](https://kidphone.clarktms.com/firmware/kid_phone_app.bin). A local browser install from this repo (`scripts/build_web_bin.sh`, then Chrome or Edge on `http://localhost:8000`) also works. That path **wipes saved settings**. Use it for a first install, not for an everyday update. Allan’s installer at [allanbinder.github.io/kid-phone](https://allanbinder.github.io/kid-phone/) flashes the upstream project, not this fork.

### 2. Join Wi-Fi and open the portal

This firmware does not start a setup Wi-Fi access point. Wi-Fi is sent over the USB cable with Improv Serial.

After a browser install, the installer asks for the Wi-Fi name and password. After a PlatformIO flash of a blank board, use that same browser installer page, or another Improv Serial client, to join Wi-Fi. A developer `src/secrets.h` can seed a bench board; do not commit that file.

When the board is online, open `http://kidphone.local/` from a device on the same network. If that name does not resolve, use the phone’s IP address. The portal has five tabs: **Status**, **Calls**, **Sound**, **Hardware**, and **Setup**. Later networks can be added on the Setup tab, up to five.

### 3. Connect Twilio

In the Twilio Console, buy one number that can make and receive calls. A trial account can only call numbers you have verified. If someone lives in another country, turn that country on under Voice → Settings → Geo permissions.

On the setup page:

1. Fill in who each button calls. A US number can be `5555550100`, `(555) 555-0100`, or `+15555550100`. Another kid phone is its name, such as `kidphone-a1b2c3`, copied from that phone’s **This phone** line.
2. Paste the **Account SID** and **Auth Token**.
3. Leave **This Twilio account is only for these phones** off unless the account is only for these phones. Leave **Allow calls that have no caller-ID attestation** on so landlines can still ring.
4. Press **Connect**. Setup takes about a minute. It creates the SIP login, the call program, and registration.

The Auth Token is used for that run and then forgotten. Later **Save** of names and numbers uses a limited key on the phone. If the page says the Twilio call program is old, press **Run setup again** after every kid phone on the account is on this firmware.

Twilio’s published US rates change. As a rough guide from the project notes: about $1.15 a month for the number, plus a few cents a minute for calls. Kid-phone to kid-phone calls skip the phone-network charge.

### 4. Contacts, hours, bedtime, and pins

- **Calls:** names, numbers, per-person calling hours, calling mode, the Kid-mode approved-list checkboxes, Calls allowed, 911, call length, and the optional “keep pressing to call anyway” emergency count.
- **Sound:** ringtone, volume, uploaded WAV or MP3 (only audio you have the right to use), and secret-message email.
- **Hardware:** button and light pins, hook, ringer, mic boost, Wi-Fi power, and the 10-button preset.
- **Setup:** Twilio, firmware update, settings backup, Wi-Fi networks (up to five), and factory reset.

Kid mode is the right default for a young child. Leave the two approved-list checkboxes off unless you want Calls allowed numbers in Kid mode. Bedtime is off until you turn it on (the page offers 19:30 to 07:00 as a starting window). Until the clock syncs, bedtime is not applied. In Kid mode, bedtime still applies when an approved-list number is dialled.

### 5. Update firmware over the air

On a phone already running 0.9.24, open the setup page, tap **Check for Update**, then **Install Update**. The phone downloads the current app image from [kidphone.clarktms.com](https://kidphone.clarktms.com/firmware/manifest-update.json) and restarts. Settings and uploaded sounds stay. If the new image never comes up on Wi-Fi, the phone boots the previous slot.

A phone still on 0.9.23 or older needs one last **Update firmware** upload of [kid_phone_app.bin](https://kidphone.clarktms.com/firmware/kid_phone_app.bin) (the same app image as a PlatformIO `.pio/build/esp32s3/firmware.bin`, or `voip-adapter`’s `firmware.bin` for the adapter), or a USB flash. After that, the one-tap buttons are enough. The page still accepts that firmware.bin as a fallback, and it rejects the browser-installer image. The browser installer itself is at [https://kidphone.clarktms.com/install.html](https://kidphone.clarktms.com/install.html).

A USB `pio run -t upload` also keeps settings. Holding **BOOT** for 10 seconds, or **Factory reset** on the page, erases them.

## How kids use it

1. Pick up the handset. With a hook switch saved, buttons do nothing while the handset is down.
2. Press a lit button to call that person. A dark light means bedtime, or that person is outside their calling hours.
3. Hang up, or put the handset down, to end the call.
4. When the phone rings, lift the handset to answer. If the handset is already up, press a button. With no hook saved, any button answers.

During a call, holding a contact button for about two seconds switches the far end to the ringer speaker. A short press still hangs up.

## Troubleshooting

- **Status tab.** Check Wi-Fi, phone service, handset, clock, incoming-call registration, firmware version, and **Last reboot**. **Before the last reboot** keeps a short log, including the watchdog task name after a stuck-task restart.
- **Log and hardware test.** `http://kidphone.local/log` and `http://kidphone.local/hwtest` (also linked from Status).
- **Serial monitor.** 115200 baud on the COM port. The adapter image uses USB CDC.
- **Twilio.** If incoming calls stop after mixed firmware versions, update every phone, then **Run setup again** on a current phone. Trial accounts only complete calls with verified numbers.
- **Wi-Fi.** 2.4 GHz only. The phone retries on its own. A new phone uses Low Wi-Fi power, which can help keep radio bursts out of the handset mic. If `kidphone.local` fails, use the IP address.
- **Handset not detected.** Confirm it is in the native USB port and that the USB-OTG pad is bridged.
- **10-button case silent on buttons 5–10.** Press **Use the 10-button case wiring** and save. Factory firmware is still four buttons.

## Privacy and safety

The phone talks to your Twilio account, to NTP for the clock, and, only if secret messages are set up, to your own mail server. When a parent taps **Check for Update** or **Install Update**, it also fetches the public firmware list and app image from kidphone.clarktms.com. Secret recordings stay in RAM until they are emailed. The setup page is on the home LAN only. Anyone on that LAN can change settings, so treat the home network as the lock.

**911 is off by default.** Turn on **Allow 911 calls** only if you want it. Twilio may require an emergency address on the account before 911 completes. This phone is not a replacement for a real emergency line until that is set up and tested.

The onboard **BOOT** button is for a parent: a short press cycles test tones, and a 10-second hold factory-resets the phone.

## License and credits

This project is licensed under the [Apache License 2.0](LICENSE), the same license as the upstream repository.

- Original Kid Phone: [AllanBinder/kid-phone](https://github.com/AllanBinder/kid-phone)
- Original build guide: [muonsortes.com/toddler-phone](https://muonsortes.com/toddler-phone)
- This fork: inbound calling, calling modes, the tabbed portal, pin mapping, the 10-button dial PCB, and the VoIP adapter build

Spoken prompts are US English. Built-in ringtones other than the classic double ring were written for this phone.
