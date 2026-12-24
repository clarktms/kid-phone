# kid_phone: a toddler phone that calls family over Twilio

- Build guide: https://muonsortes.com/toddler-phone
- Browser installer: https://allanbinder.github.io/kid-phone/
- License: Apache 2.0 (see LICENSE)

Toddler phone. An ESP32-S3 is USB host to a LIXADA retro telephone handset
(USB Audio Class, "AB17X USB Audio", VID:PID 001f:0b23) and a minimal SIP
client over WiFi to a Twilio SIP Domain in the parent's own Twilio account.
Pick up the handset, press a button, and the phone calls
that family member (G.711 mu-law, 8 kHz, RTP over UDP). Four buttons out of
the box (up to 24, on pins picked from the setup page; a 10-button case
preset is on the setup page), one per person, each
with an optional light that shows whether that person can be called right
now (optional availability schedule in their own time zone).

The same button list is who may call the phone. It registers with Twilio,
so a number on a button can ring it, and one kid phone can call another on
the same Twilio account by that phone's name (`kidphone-` and six hex
digits) with no PSTN hop. A hook switch (optional) answers and hangs up;
an optional MAX98357A speaker rings while the handset is down. With no hook
saved, buttons work as before and any button answers a ring.

A button can also record a **secret message**: the child talks into the
handset and the phone emails the recording (a WAV file) to that button's
person, straight from the parent's own email account over SMTP. Either a
long press on a normal button, or a button that only records secrets.

A non-technical parent sets it up with no toolchain: flash from a browser,
type the WiFi name and password in the browser, then paste their Twilio
Account SID and Auth Token into a page served by the phone. The phone creates
everything it needs in their Twilio account by itself.

## Setup (for parents)

Firmware 0.9.22. A computer with Chrome or Edge, a Twilio account, and the
parts below. One person to call is enough.

### Hardware

- An ESP32-S3 board (DevKitC-1 or the same pinout) and a USB-C cable that
  carries data, not charge-only. The cable goes in the port labelled
  **COM**.
- The LIXADA retro handset (USB audio, "AB17X"), plugged into the port
  labelled **USB**. The board's USB-OTG pad has to be bridged so that port
  powers the handset (see Hardware). Never plug that USB port into a
  computer once the pad is bridged.
- Buttons and lights. Out of the box the phone expects four of each, wired
  as in the table below. The printed 10-button case is optional and is
  turned on from the setup page; a factory reset goes back to the four.
- A hook switch, optional: a lever-arm microswitch (Omron SS-5GL or the
  same shape, with COM, NO and NC) pressed by the handset when it is down.
- A ringer, optional: a MAX98357A I2S amplifier and an 8 ohm speaker, so
  the phone rings out loud while the handset is down.
- Your WiFi name and password (2.4 GHz), and the phone numbers the child
  may call, written with a country code (`+1 555 123 4567`).

### Wiring

Buttons need no resistor: one leg to the GPIO, the other to GND (the board
pulls the pin up, and ignores bounces shorter than 30 ms). Lights are
active high: GPIO, then a 330 ohm resistor, then the LED's long leg, short
leg to GND. A module that already has a resistor uses signal and GND only.

Default, and what a factory reset returns to:

| Person | Button (other lead to GND) | Light |
|---|---|---|
| 1 | GPIO 4 | GPIO 15 |
| 2 | GPIO 5 | GPIO 16 |
| 3 | GPIO 6 | GPIO 17 |
| 4 | GPIO 7 | GPIO 18 |

Wire as many as you have people. An unwired button never fires.

**10-button case.** On the setup page, **Hook switch and ringer**, press
**Use the 10-button case wiring**. That one step sets ten buttons, ten
lights, the hook and the ringer, and it uses every pin the board lets you
assign. Button 0 is the first GPIO in the row.

| | GPIOs, button 0 through 9 |
|---|---|
| Buttons | 4, 5, 6, 7, 15, 16, 17, 18, 8, 9 |
| Lights | 10, 11, 12, 13, 14, 38, 39, 40, 41, 42 |
| Hook | 21 |
| Ringer BCLK, LRC, DIN | 1, 2, 47 |

With the USB jacks at the bottom of a DevKitC-1, pins 4-18 are on the left
header. Pins 1, 2, 21, 38-42 and 47 are on the right.

**Hook.** COM and one contact between GPIO 21 (or whichever pin you pick
on the page) and GND. No resistor. **NO**, the usual wiring and the case
preset: the resting handset closes the switch, and the pin reads low.
**NC**: tick "the resting handset opens the switch" on the page; the pin
reads high while the handset is down. Lifting the handset answers a ring.
A handset that is already up when the call arrives does not answer by
itself: the earpiece rings, and a button answers. Putting the handset down
ends a call and declines a ring that has not been answered. With no hook
saved, any button answers, the same as older firmware. The setup page's
own **Call** button still places a test call with the handset down.

**Ringer.** MAX98357A: BCLK, LRC and DIN to the three pins (1, 2 and 47 on
the case preset). Leave SD and GAIN unconnected (the chip turns itself on,
gain about 9 dB). VIN to 5 V, GND to GND, speaker on the amp's output. All
three pins or none. It rings only for an incoming call. With no ringer, a
ring is the blinking light and, if the handset is up or there is no hook,
the earpiece.

**Ringtone.** On the setup page, the **Ringtone** card picks the sound the
speaker plays, and how loud. **Classic double ring** is the one this phone
has always used (440 Hz and 480 Hz, 2 seconds on, 4 seconds off) and it
stays the default. The other built-in sounds are original tones made for
this phone: a UK-style double ring, short beeps, a marimba phrase, and
three short jingles (Bouncy, Sunny, Zigzag). They are not songs, TV themes,
or sounds from other phones. **Preview** plays the chosen sound on the
speaker for about 15 seconds, or until **Stop**. It uses the volume slider
as it stands, without waiting for **Save**. It does not play during a call.
**Test ringer**, on the Hook switch and ringer card, plays a 1 kHz tone for
2 seconds and does not use a saved ringtone.

Every button has its own **Ringtone when they call**. **Default** plays the
phone ringtone. Any other choice is what you hear when that person calls.
An inbound call uses the button that person matches. Save the people (the
**Save** under Who the phone calls) to keep those choices. Save the phone
ringtone and the volume on the Ringtone card. They are separate. The volume
slider takes effect as you move it. **Low-power ringer (amp powered from 3V3)**
is on unless you untick it. It is for an amplifier running from the board's
3.3 V pin: peaks stay about 10 dB under full scale, the start fades in, and
the bass is eased off. 24 is as loud as that mode goes. The real fix is 5 V
on the amplifier VIN pin, or a 470 to 1000 µF capacitor across VIN and GND.

**Your own sounds.** Four slots. Upload a WAV or an MP3 of up to 1 MB.
Only upload audio you have the right to use: something you recorded, or a
tone you made. Do not upload a song, a show theme, or a ringtone from
another phone. An MP3 is stored as the file you uploaded and played back
from that file, so 1 MB is about a minute at the size of a 30-second,
470 KB recording, and a longer quiet encoding can run past a minute. A
WAV is converted to 16 kHz mono and the same 1 MB holds about 32 seconds;
anything longer is cut, and the page says so. The sound loops until the
call is answered or the caller hangs up. **Preview** on a slot plays about
15 seconds, or until **Stop**. A name is optional. **Remove** deletes that
slot. An empty slot falls back to the phone ringtone, and if that is empty
too, to the classic ring. These files live in their own area of the flash.
A USB software update and an update from the setup page leave them in place.
The one USB flash that moves a phone onto 0.9.0 copies them on the first boot.
Holding BOOT for 10 seconds, or Factory reset, deletes them. See Updating your phone.

The board's **BOOT** button is for you, not the child. A short press cycles
test tones. A test tone returns to silence after three minutes. The phone
boots silent; a test tone starts only from that short press. Holding BOOT
for 10 seconds erases every setting (see Updating your phone). Holding it
while you tap RST starts the ROM downloader, which is how a stuck flash
is recovered.

Pins you can assign, and the ones that are reserved, are listed under
Hardware.

### Flash the board

1. Plug **COM** into the computer. Open the installer page in Chrome or
   Edge (phones, Safari and Firefox cannot flash). Press **Install Kid
   Phone**, pick the port (it may be called USB Single Serial or CH343),
   then Connect and Install.
2. On a first install, leaving **Erase device** ticked is right. Copying
   takes a minute or two. If it sits on Connecting, hold **BOOT**, tap
   **RST**, release BOOT, and try again.
3. When asked, type the WiFi name and password. The phone joins that
   network. More networks can be added later from the setup page.
4. Press **Visit device**, or open `http://kidphone.local/` from anything
   on the same WiFi. If that name does not open, use the number address
   the installer showed (some Windows and Android devices do not resolve
   `.local`).

Installing from that page clears the phone's saved settings, including on
a phone that was already set up. WiFi is typed again on the next screen,
and Twilio is connected again on the setup page. To update a phone that
is already set up, use **Update firmware** on its setup page, or a USB
flash. See Updating your phone.

### On Windows, from this folder

Double-click `install-new-phone.bat` (it runs `install-new-phone.ps1`).
The window stays open if something fails. It looks for the `py` launcher,
then `python`. If Python is missing, it points at
https://www.python.org/downloads/windows/ — tick "Add python.exe to PATH"
in that installer. PlatformIO is `py -m platformio` and esptool is
`py -m esptool`. The script installs either one with pip when it is
missing (`py -m pip install esptool`, and the same for `platformio`).

It then deletes `sdkconfig.esp32s3`, builds, and merges
`web\firmware\kid_phone.bin` the same way as `scripts/build_web_bin.sh`:
bootloader at 0x0, partition table at 0x8000, `ota_data_initial.bin` at
0x10000, the app offset read from `partitions.csv`, flash mode dio,
80m, 16MB (or whatever `sdkconfig.esp32s3` says after the build). The
version in `web\manifest.json` is set from `APP_VERSION` in
`src/app_config.h`. A page starts at http://localhost:8000 and the
default browser opens. Use Chrome or Edge. Leave the server window open.
Plug in **COM**, close any serial monitor, press **Install Kid Phone**,
choose the port, and type the Wi-Fi name and password.

The same window can flash over USB instead. It lists ports with
`py -m platformio device list`, then runs
`py -m platformio run -t upload --upload-port COMx`. That write leaves
NVS in place. The browser image clears saved settings. For a phone that
is already set up, double-click `build-update.bat` and use **Update
firmware** on the phone (see Updating your phone).

If `src\secrets.h` is present, the script stops until you type YES. That
file is compiled in, so the image would contain its Wi-Fi and Twilio
details.

### Twilio

Buy one number that can make and receive calls: Twilio Console, Phone
Numbers, Buy a number. A trial account can only call, and be called by,
numbers you have verified in the console. If someone lives in another
country, turn that country on under Voice, Settings, Geo permissions. The
phone does not change that setting.

On `http://kidphone.local/`:

1. Fill in who each button calls. A phone number starts with `+` and the
   country code. Another kid phone is its name, `kidphone-` and six hex
   digits, copied from that phone's **This phone** line. One person is
   enough.
2. Paste the **Account SID** and **Auth Token** from the Console home
   page (click Show on the token).
3. Two checkboxes sit under the token. Both apply when you press
   **Connect** or **Run setup**.
   - **This Twilio account is only for these phones.** Leave it off if
     the account also runs other voice apps. Off, setup only takes numbers
     whose voice address is empty, Twilio's own demo, or already this
     phone. On, setup points every voice number at the phones and clears a
     voice app on those numbers. Text messaging is left alone either way.
     The phone remembers the choice.
   - **Allow calls that have no caller-ID attestation.** Leave it on.
     Landlines often have no STIR/SHAKEN A or B mark, and with this on
     they can still ring. Calls Twilio marks as failed attestation are
     always refused. Untick it to allow only Passed A and Passed B.
4. Press **Connect**. Setup takes about a minute. It creates the SIP
   login, the call program, and registration, and it remembers the caller-ID
   number. A later **Run setup** keeps that same number when it is still
   on the account.
5. The Status card should say the phone service is ready and incoming
   calls are signed in. Plug in the handset, lift it, and press a button.
   With a hook saved, lift first, then press.

The Auth Token is used for that run and then forgotten. The phone keeps a
limited key that can update who may be called, so later **Save** of names,
times and numbers does not need the token. If that key stops working, the
page asks for the token once and makes a new one.

Update every kid phone to this version before any of them runs setup. A
phone still on 0.7.x that runs setup puts the old call program back, and
incoming calls stop until a phone on this version runs setup again.

### Run setup again

The setup page shows **Run setup again** when the Twilio call program is
older than this firmware (a phone set up before 0.8.1, or any time the
firmware's call program has changed). Press it and paste the Auth Token.
That uploads the current call program, turns registration on if it was
not, writes this phone's allowlist, and rebuilds the list of phones the
Twilio number rings (at most 10; this phone is kept in that list).

Do that only after every kid phone on the account is on this firmware.
**Save** is the everyday path: it updates who this phone may call, and it
adds this phone to the ring list when fewer than 10 phones are listed. It
does not remove another phone, and it does not upload a new call program.

If a number cannot be pointed at the phones, the progress log names which
ones changed and which did not, and setup does not say it succeeded.

### A second household

Both households share this one Twilio account. Twilio will not dial a SIP
phone on a different account. Flash the other phone, join its own WiFi,
open `http://kidphone.local/`, paste the same Account SID and Auth Token,
and press **Connect**. Leave the dedicated-account box as you left it on
the first phone. Then put each phone's **This phone** name on a button of
the other and press **Save**. Save updates that phone's own list and does
not remove the other phone. At most 10 phones ring from the Twilio number.

### Calling another kid phone

On each phone, type the other phone's name (`kidphone-a1b2c3`) in a
button's number box, where a phone number would go. Save. Both directions
are required: a phone only accepts a call from someone on its own buttons.
There is no extra Twilio number for this. The Status card shows **This
phone** and whether incoming calls are signed in. Anyone who is not on a
button is rejected before the call is answered. During bedtime the phone
declines an incoming call quietly (480) and does not ring.

### What it costs

Twilio's published US voice rates as of the August and October 2026
pricing pages. Other countries differ. Nothing here adds a second company.

| | About |
|---|---|
| The Twilio number | about $1.15 a month |
| SIP registration (the phone staying signed in) | $0 |
| The phone calling a real number | US local about $0.0140/min, plus the SIP leg $0.004/min |
| Someone calling the Twilio number, once a child answers | US local inbound about $0.0085/min, plus one SIP leg $0.004/min, about $0.0125/min. A caller who is not on a button is rejected and not answered |
| One kid phone calling another | two SIP legs, about $0.008/min, no phone-network charge |

A trial account still only completes calls to and from verified numbers.

Later changes: names, which button calls whom, available times and phone
numbers are saved with **Save**. Bedtime, call length, language, emergency
presses, the hook and the ringer are saved on their own cards and do not
need the token.

**Only when they're available** (per person, optional): pick their time zone
and the times they are happy to take calls (presets "Weekday evenings",
"Weekend mornings", "Every day, daytime", or custom days and times, up to
four; a time like 22:00 to 01:00 runs past midnight). Outside those times
that person's light is off and their button says "They can't talk right
now" (then a short busy tone) instead of calling. Until the phone's clock has synced from the internet, everyone
counts as available (a clock problem never blocks a call).

**Secret messages** (optional, off until you set them up): the child tells
a secret into the handset and the phone emails the recording to someone, as
a sound file, from your own email account (nothing goes through Twilio or
any other server). Two parts on the setup page:

1. The **Secret messages** card: your email account. For Gmail:
   - turn on **2-Step Verification** at `myaccount.google.com/security`
     (Google only offers app passwords with it on);
   - open `myaccount.google.com/apppasswords`, type a name like "Kid Phone"
     and press **Create**;
   - on the card pick **Gmail**, type your Gmail address and paste the 16
     letter app password (spaces don't matter), then press **Save** and
     **Send test email**. The test goes to your own address; the card says
     "Test email sent" or why it failed (a refused login is almost always
     the app password).

   iCloud Mail and Yahoo Mail work the same way with their own app
   passwords (the card fills in their servers); for anything else pick
   **Other** and type the SMTP server, port and security (SSL/TLS on 465 or
   STARTTLS on 587). Some providers (possibly Outlook.com and Hotmail) may
   not allow app passwords for sending. The login must be a full email
   address; it is also the sender. The app password is never shown again:
   leave the box empty to keep it. The phone only uses the app password to
   send, but it is a mail password (it could also read mail), so treat it
   like one. It can't sign in to your account, and it can be removed on the same Google page at any time, which switches the
   phone's secrets off.

   Also on the card: your child's name (the subject reads "🤫 A secret from
   Mia, 7:42 pm", in the home time zone from the Bedtime card), the sender
   name, the longest secret (10 to 120 seconds, 60 by default), how many
   secrets an hour at most (5 by default; past it the button only plays the
   busy tone), and whether secrets are allowed at bedtime (off by default:
   then a secret press says "It's sleep time").

2. In **Who the phone calls**, each button has a **Secret messages**
   setting and the email address its secrets go to:
   - **Long press records a secret (a short press still calls)**: a normal
     contact button. A short press calls as before, but on the release
     instead of the press; holding it for 1.5 s starts a secret for that
     person instead.
   - **Secret button only**: the button never calls and needs no phone
     number (the phone does not even need Twilio for it). A press starts a
     secret. Its light is on whenever a press would record one.
   - **Off** (the default): the button works exactly as before.

What the child hears: "Tell your secret after the beep!", a beep, then the
phone records (the button's light blinks). A press of the same button ends
it; at the length limit a second beep ends it. Then "Shh! Your secret is on
its way." and the phone sends it in the background. Anything under 2
seconds is thrown away without a word (an accidental hold). One secret waits
to be sent at a time: until it has gone, another secret press plays the busy
tone. If the WiFi or the mail server is down the phone tries again (after
15 s, then doubling up to 16 minutes, 8 tries), never during a call; a
refused login gives up at once. A secret that has not gone yet is lost if
the phone loses power. The Status card shows the last secret ("Last secret:
sent 7:42 pm", or what went wrong).

**Call length**: calls end by themselves after 30 minutes (change it on the
setup page, 1 to 120 minutes). The phone hangs up and says "Time's up!";
pressing the button again calls back. After any call ends, presses are
ignored for 3 seconds, and while the phone is talking, so a child mashing
the buttons cannot place a burst of calls.

**Emergency calls** (optional, off by default): on the setup page's
**Emergency calls** card, type a number of presses (15 to 20 works well;
5 to 50 allowed, empty = off) and press **Save**. Then pressing the same
button that many times in a row, each press less than 1.5 seconds after the
last, calls that person even at bedtime or outside their available times.
Just before the call the phone plays a short rising tune (four notes going
up, twice, about 1.4 s) that it plays for nothing else, so you can tell your
child: "If you really need me, keep pressing my button until you hear the
music." A longer pause, or a press of another button, starts the count
over. What the child hears on the way: the first press says why it cannot
call ("It's sleep time", "They can't talk right now") with the short busy
tone as usual; the presses after it are counted quietly, without the
sentence again. A person who is available is called on the first press, as
always. While emergency calls are on, a call a button has just made is not
hung up by more quick presses (the child was told to keep pressing): to hang
up, wait a moment, then press. It still needs WiFi and a phone that is set
up (otherwise the usual "isn't connected" or "isn't ready" sentence plays),
and a secret-only button never makes emergency calls. The card shows when it
was last used ("Last used: button 2 (Mom), 5 min ago", until the phone
restarts). The phone does not email anyone about it.

## Updating your phone

There are three ways to put software on the phone. They do not treat saved
settings the same way.

| Way | When | Settings | Uploaded sounds |
|---|---|---|---|
| Setup page, **Update firmware** | The phone is already on 0.9.0 and on Wi-Fi | Kept | Kept |
| USB, `pio run -t upload` | Any update, the one-time move onto 0.9.0, and 0.9.1 through 0.9.22 | Kept, if **Erase device** is not used | Kept. 0.9.0 copies them on first boot. Later versions leave them where they are |
| Browser installer | First install, or a deliberate wipe | Wiped | Kept only if **Erase device** is not ticked, and the choices are wiped with the other settings |

### From the setup page (ordinary update)

On a phone already running 0.9.0, open `http://kidphone.local/` and use
**Update firmware**. Choose the `firmware.bin` PlatformIO built
(`.pio/build/esp32s3/firmware.bin`). That is the application only. The
browser installer image is a different file, and the page rejects it.

The page is the same setup page as the rest of the settings (it answers
only for `kidphone.local` or the phone's own address). It refuses the
upload during a call, checks that the file is firmware for this phone,
writes it into the inactive slot, and restarts. The new software is
confirmed after it has booted and joined Wi-Fi. If it crashes or never
comes up on Wi-Fi, the phone boots the previous version on its own. The
status card shows the running version, which slot (`app0` or `app1`), and
why the phone last restarted.

This write does not touch Wi-Fi, Twilio, the people on the buttons,
bedtime, or the uploaded sounds.

On Windows, double-click `build-update.bat` (it runs `build-update.ps1`
and leaves the window open if the build fails). It finds `py` or
`python`, installs PlatformIO with pip when `py -m platformio` is
missing, deletes `sdkconfig.esp32s3`, and builds. It copies
`.pio\build\esp32s3\firmware.bin` to
`out\kid-phone-update-<version>.bin` (this firmware:
`out\kid-phone-update-0.9.22.bin`) and opens that folder in Explorer.
`out\` is gitignored. On the phone, open `http://kidphone.local/` or
the phone's IP address, choose **Update firmware**, and pick that file.
The script never flashes the chip and never erases NVS. Saved settings
and uploaded sounds stay.

`install-new-phone.bat` is the other double-click. It builds the browser
image for a new board (see On Windows, from this folder). That path
clears saved settings. The USB choice inside it is
`py -m platformio run -t upload --upload-port COMx` after
`py -m platformio device list`, and that USB write also leaves NVS in
place.

### From the browser installer (wipes settings)

Open the installer page again in Chrome or Edge, plug in **COM**, and
press **Install Kid Phone**. The page says that this wipes settings. The
image starts at the beginning of the flash and runs through the end of
the application. The gap where settings are stored (`nvs` and `phy_init`,
0x9000 through 0x10000) is filled with empty bytes when that image is
built (`scripts/build_web_bin.sh`, or `install-new-phone.bat` on Windows;
both call `esptool merge_bin`). So a browser
install clears the saved settings whether or not **Erase device** is
ticked. Ticking erase is right for a first install. Unticking it does not
keep WiFi, Twilio, buttons, bedtime, the hook, the ringer, or which
ringtone was chosen.

Uploaded sounds sit past the end of that image. Leaving **Erase device**
unticked leaves those files on the chip, but the choices are gone with
the other settings, so you pick them again. Ticking **Erase device**
wipes the files too.

After it finishes, the page asks for WiFi again. Then open
`http://kidphone.local/` and press **Connect** with the Account SID and
Auth Token, the same as a first setup. The people on the buttons, the
pins, bedtime and the rest are entered again. Update every kid phone to
this version before any of them runs that setup. To update a phone and
keep it set up, use the setup page or USB instead of this installer.

### From USB, keeping settings

On a machine with the project and PlatformIO:

```sh
~/.platformio/penv/bin/pio run -t upload --upload-port /dev/cu.usbserial-XXXX
```

On Windows the same flash is option 2 in `install-new-phone.bat`:
`py -m platformio run -t upload --upload-port COMx`, after the script
lists ports. It does not erase NVS. For an everyday update that never
opens a flasher, use `build-update.bat` and the setup page.

Either USB command writes the bootloader, the partition table and the application at
their own offsets. It does not write the `nvs` partition. `nvs` and
`phy_init` have stayed at 0x9000 and 0xf000 since before 0.7.0, so this
flash keeps every setting, including from a 0.6.x phone. If the upload
cannot connect, hold BOOT, tap RST, release BOOT, and retry.

What is still there after that flash, because it lives in NVS namespace
`kidphone` and the flash did not touch it:

- WiFi networks and passwords (up to five).
- The Twilio SIP domain, username and password, the Account SID, the
  caller-ID number, and the limited numbers key.
- Whether this account is only for these phones, and whether calls with
  no caller-ID attestation may ring.
- Who each button calls, their schedules, secret-message settings and
  email addresses.
- Button and light pins, the hook pin and NO/NC choice, and the ringer
  pins.
- The phone ringtone, the volume, and each button's ringtone (including
  Default).
- Bedtime, home time zone, call length, spoken language, and the emergency
  press count.
- The mail account used for secret messages.
- The "already set up" flag, and which call program was last installed in
  Twilio.

Uploaded sounds are not in that list. They are not in NVS. From 0.9.0 they
sit in a `ringtones` partition at `0xB60000` (through the end of the 16 MB
flash), four files of up to 1 MB. `pio run -t upload` and a setup-page
update write an application slot only, so the files stay. The choice of
which sound plays is the NVS above. Both have to remain: the files without
the choice, or the choice without the files, is not a finished setup.

The Auth Token is not in that list because the phone never stores it.

What a reboot throws away, USB flash or not, because it was only in
memory: a call that was in progress, a secret recording that had not been
sent yet, the "last used" line on the emergency card, the WiFi connection
history, and a test mode. The phone boots back into its normal idle state.

The new software does not by itself replace the call program in the Twilio
account. If this firmware's call program is newer than the one last
installed (NVS `tw_prog` lower than the firmware's
`APP_TW_PROGRAM_VERSION`; 6 for 0.9.5), the setup page says the call
program is from older software. Press **Run setup again** and paste the
Auth Token once. WiFi, the people on the buttons, the pins, the hook, the
ringer and bedtime stay. That run uploads the new program and keeps the
caller-ID number already saved, when that number is still on the account.
Do it only after every kid phone on the account is on this firmware. A
phone still on 0.7.x that runs setup afterwards uploads the old program
and incoming calls stop until a current phone runs setup again.

A USB update from 0.8.0 to 0.8.1 is this case: the phone keeps working for
outbound calls with the login it already has, and the page asks for
**Run setup again** so the new call program (digest username, per-phone
allowlist, caller attestation) is what Twilio runs. 0.8.2 adds ringtones
and does not change that call program. 0.8.3 makes the ringtone area
larger (1 MB to 5 MB) at the same address and does not change the call
program either.

0.9.0 does not change the call program either (`APP_TW_PROGRAM_VERSION`
stays 5). A phone already set up on 0.8.1 or later does not need
**Run setup again** for 0.9.0. It does need **one USB flash**, because
0.8.x has a single application slot and cannot install the second slot
over Wi-Fi. Use `pio run -t upload` and do not erase the chip. Do not use
the browser installer for this step if the settings should stay. That
flash writes the new bootloader (so a bad update can roll back), the new
partition table, and app0. app0 ends before the old ringtone bytes at
8 MB, and NVS is still at 0x9000, so Wi-Fi, Twilio, the button ringtone
choices and the uploaded files stay on the chip. On first boot the phone
copies those files into the ringtone partition at the end of the flash.
Leave the phone powered for that boot. After this, later updates are
**Update firmware** on the setup page, or USB again.

0.9.1 does not change the call program or the partition table. A phone
already on 0.9.0 updates over USB with `pio run -t upload` (or
`py -m platformio run -t upload`) and keeps Wi-Fi, Twilio, the buttons
and the uploaded sounds. Delete `sdkconfig.esp32s3` before that build if
the tree already has one from 0.9.0, so the new PSRAM and Wi-Fi buffer
settings are picked up. 0.9.1 boots idle. The BOOT button's test tones
still start on a short press and return to idle after three minutes.
Wi-Fi modem sleep stays off. The setup page and `kidphone.local` answer
while the handset is streaming, including during a call.

0.9.2 does not change the call program or the partition table. A phone
already on 0.9.0 or 0.9.1 updates over USB the same way and keeps its
settings and sounds. The loudspeaker opens when the phone boots and clocks
Philips I2S with each 16-bit sample in a 32-bit slot, which is the frame
the MAX98357A plays. **Test ringer** on the hook card plays a 1 kHz tone
for 2 seconds. **Preview** plays the chosen sound. The handset microphone
starts at 20% of its own volume range (on the bench handset, 80% was
+25.6 dB and the idle level sat near -1.8 dBFS). The serial log names the
pins (or `ringer off`) and the I2S result.

0.9.3 does not change the call program or the partition table. A phone
already on 0.9.0 or later updates from the setup page with `firmware.bin`
and keeps its settings and sounds. **Also play through the handset
earpiece** on the ringtone card and the hook card sends Preview, Test
ringer, and (only while ticked) a real ring to the handset as well. It
starts unticked and is forgotten on restart. The serial log prints a line
every second during Preview with the samples, the bytes I2S accepted, and
the peak, and a stop line with the total bytes and the duration. After
I2S starts it also prints the pin matrix for GPIO 1, 2 and 47.

0.9.4 does not change the call program or the partition table. A phone
already on 0.9.0 or later updates from the setup page with `firmware.bin`
and keeps its settings and sounds. The volume slider scales Preview and a
real ring immediately, and the serial log prints the gain (`volume N, gain
N/24`). **Test ringer** still ignores the slider. **Low-power ringer (amp
powered from 3V3)** on the ringtone card is saved and starts on. While it
is on, the slider cannot turn the speaker up past the old volume of 24, a
soft limiter holds peaks near -10 dB, playback fades in for about a quarter
of a second, and a gentle high-pass eases off the bass. That is a workaround
for a MAX98357A powered from the board's 3.3 V pin (on this bench the 5 V
pin reads about 0.4 V with the USB-OTG pads bridged, so the amplifier was
moved to 3.3 V and loud clips tripped the brownout detector). The real fix
is 5 V on the amplifier VIN pin, or a 470 to 1000 µF capacitor across VIN
and GND. Untick the box once the amplifier has that supply. The log says
`low-power` and prints the peak of the first block before I2S writes it.
The brownout detector is left at its usual threshold.

0.9.22 stops a settings save from restarting the phone. Saving contacts, schedules, or pins bumps the config generation, and the button task then closed the speaker I2S channel itself. That close waits for the ringer task, and the button task is on the 30 second task watchdog, so a close that did not finish restarted the phone. The status card named the stuck task `button`. The crash line also printed a huge exception cause, because a watchdog abort snapshots whichever task was running and that snapshot is not an exception frame. The ringer task now closes the channel, the button task only asks and waits a bounded time, and a save that does not change a pin leaves the speaker alone. A watchdog restart no longer prints that garbage cause. `voice.js` is unchanged.

0.9.21 reports the real firmware version on the setup page. The page had been showing the ESP-IDF image stamp from `CMakeLists.txt`, which was left at 0.9.16 while `APP_VERSION` moved on. That stamp is now taken from `APP_VERSION`. The Status Handset row no longer flips to "Not detected" while the handset is still plugged in. That check used to wait 20 ms for the audio lock and treat a timeout as an unplug. The audio task holds the lock while it writes the earpiece, including the silence it writes while the handset is hung up, so the Status poll could lose that race. An idle mic that delivers no samples is still a plugged-in handset. Each Calls button is a collapsed row with the button number and the saved name and number, or "Not used". Who can call radios line up with their labels. Full phone allows any incoming and outgoing call. 911 is an opt-in that works in every phone mode, including bedtime, and is off until you turn it on. Calls allowed lists the button numbers and keeps them, and any extra numbers, when the mode changes. Links and buttons that open a card on another setup-page tab, including **Run setup again** and **WiFi settings**, switch to that tab first. `voice.js` is program 8, so **Run setup again** once after this update.

0.9.19 keeps a longer log from before a reboot (6144 bytes in RTC memory) and, after a task-watchdog restart, names the task that stopped checking in. The crash line also shows the saved exception cause when there is one. Hardware-test button and light actions are logged, and the last one is kept across the reboot. The setup page is split into Status, Calls, Sound, Hardware, and Setup. Who can call has three choices: Kid mode; Advanced: approved numbers are set on this page; and Advanced: approved numbers are set on this page, and the phone can add a number. The third choice plays "This number isn't on your approved list. Press 1 to add it, or 2 to just call." before an unlisted outgoing call. 1 adds the number and updates Twilio, then calls. 2, or about 5 seconds after the sentence, calls without adding it. Hanging up during the sentence does neither. A phone already saved as Kid mode, or as Grownup with a list or with any outgoing number, keeps that choice. `voice.js` is unchanged.

0.9.18 lets every button, every light, the hook switch, and the speaker (MAX98357A BCLK, LRC, and DIN) be any allowed GPIO, saved on the phone and applied as soon as you press Save. The setup page lists every allowed pin in each menu, and Save on either the button card or the hook card stores the whole layout, so a pin can move from a button onto the speaker in one step. A pin that does not exist, a strapping pin, the USB handset, flash, PSRAM, the serial console, the status light, or a pin used twice is refused with a reason. The handset earpiece and microphone stay on USB (GPIO 19 and 20) and cannot move. With nothing saved, or after a factory reset, the phone is still four buttons on GPIO 4–7 and lights on 15–18, with no hook and no speaker. The 10-button case button is unchanged (hook 21, speaker 1, 2, and 47). The 3.3 V dial option still flips the original case button and light GPIOs, even if a function has moved off those pins. The button test page shows the saved pins, including the speaker. The VoIP adapter's codec and line pins are unchanged. `voice.js` is unchanged, so a phone already on program 7 does not need **Run setup again**.

0.9.17, on the VoIP adapter only, speed-dials a button when the first DTMF digit after the handset is lifted is held for about a second (the tone still sounding). 0 is button 10. A short press still waits for # or about 5 seconds, and rotary dialing is unchanged. The kid-phone image is the same apart from this version number. `voice.js` is unchanged, so a phone already on program 7 does not need **Run setup again**.

0.9.16 adds a Grownup mode on the setup page, and a second build for a plain phone on a VoIP line. The kid-phone image still starts in Kid mode: only the people on the buttons, plus bedtime and each person's hours. Grownup mode drops those limits. Incoming and outgoing are chosen separately: any number, or only listed numbers. A listed number is a button or a number added under Also allowed. A call the filter rejects is answered with SIP 403 Forbidden before any 180 Ringing, so the phone does not ring. There is no voicemail. The number, how many times it called, and the last time are kept (up to 16 numbers) and shown under Blocked incoming calls. Approve adds it to the allowed list. Remove forgets the row. `voice.js` is program 7 (`M_<6 hex>` is `k`, or `gaa` / `gal` / `gla` / `gll`). **Run setup again** once so Twilio gets that program. After that, saving the mode or the extra list uses the limited key already on the phone. Until that setup, a grownup phone still follows the old Twilio list. The VoIP adapter is `pio run -e voip-adapter` (Seeed XIAO ESP32S3, 8 MB flash, USB CDC log, ES8311, AG1171). It is not the image in `out\kid-phone-update-0.9.16.bin`.

0.9.15 lets a later change of who the buttons call update Twilio without the Auth Token. **Run setup again** once (the Auth Token, one last time) stores a restricted Twilio API key in NVS. After that, **Save** pushes this phone's own `A_<6 hex>` list and folds it into the shared `ALLOWED` list, then deploys a copy of the call program that is already live. Another phone's list is left in place: a number this phone drops stays in `ALLOWED` while any other phone still publishes it. The status row **Twilio contacts** says Synced, Syncing, or Failed with the reason. A revoked key (HTTP 401, 403, or 404) asks for **Run setup again**. A Twilio timeout, 429, or 5xx is tried once more. The key can only read the serverless environment, read and create builds, list and update variables, and create a deployment. It cannot upload `voice.js`. The key sid and secret are never logged and never written into a settings backup. `voice.js` is unchanged (`APP_TW_PROGRAM_VERSION` stays 6), so a phone that already has this key does not need **Run setup again** for this build. A phone whose **Twilio contacts** row says the key is missing does.

0.9.14 adds a loudspeaker for a connected call. Holding any contact button for 2 seconds switches the far end from the handset earpiece to the MAX98357A ringer (the saved BCLK, LRC and DIN pins). A shorter press still hangs up, on the release, and does not also toggle. Two quick blinks of the contact lights mean the speaker is on, one means the handset. Each call starts on the handset, and hanging up returns there. The mic is always the USB handset mic. The 8 kHz far-end audio is resampled to 16 kHz on the existing ringer I2S. The speaker uses the 3.3 V ringer cap: unity gain, the 250 Hz high-pass, and peaks held near 10000. The earpiece is silent while the speaker is on. While the speaker is on, far-end audio at about −28 dBFS or louder ducks the mic by 20 dB, then holds and releases over 180 ms. There is no setup-page control and no change to the mic high-pass, presence shelf, boost, or limiter. This build does not change the Twilio program, so a phone already on program 6 does not need **Run setup again**.

0.9.13 lifts the muffled top of the mic and stops the +9 dB boost from slamming into full scale. After the 300 Hz high-pass, and before Mic boost, a high-shelf at 2 kHz adds about +6 dB. From 2.5 to 3.4 kHz that is +5.0 to +6.0 dB, and 700 Hz stays at about 0 dB. A peaking filter at 2.7 kHz would still be only about +2 dB at 3.4 kHz, so the shelf is the flatter choice. Just before mu-law, a soft limiter (1 ms attack, 100 ms release, threshold −3 dBFS, 4 dB knee, then a tanh ceiling at −1.5 dBFS) eases peaks. Levels at or below −6 dBFS are not touched, so ordinary speech does not pump. Mic boost stays +9 dB unless a saved value says otherwise. **Wi-Fi power** defaults to Low (20 quarter-dBm, about 5 dBm) when nothing is saved. A choice already stored (`wifi_pwr`), including Full, is left as it is. The test tone still skips the filters, the boost, and the limiter. This build does not change the Twilio program, so a phone already on program 6 does not need **Run setup again**.

0.9.12 adds **Wi-Fi power** on the hook card, next to Mic boost. Full is the radio's own maximum and is the default: the firmware does not call `esp_wifi_set_max_tx_power`. Medium is about 11 dBm and Low is about 5 dBm, in the driver's quarter-dBm units (44 and 20), clamped to the range the driver accepts (8 to 84). The choice is saved on the phone (`wifi_pwr`). It is applied when Wi-Fi starts and again as soon as it is saved, with no restart. Choosing Full again puts back the level read at startup. The log records the requested setting and the value read back with `esp_wifi_get_max_tx_power`. The microphone path is unchanged. This build does not change the Twilio program, so a phone already on program 6 does not need **Run setup again**.

0.9.11 cuts the low rumble that made the mic sound quiet on a cell. A 5 second in-call capture on 0.9.10 had 99.3% of its energy at 50–300 Hz (steady 100 and 133 Hz tones near −21 dBFS) while the 300–3400 Hz speech band was about −42 dBFS. The outgoing 8 kHz path now runs a 4th-order Butterworth high-pass at 300 Hz (two biquads) after the decimator and before Mic boost. RTP and `mic_8k.wav` include it. `mic_raw.wav` stays the raw USB mic. There is no click filter, noise gate, or AGC. The test tone skips the high-pass and the boost, so it stays a 1 kHz tone at about −12 dBFS. **Mic boost** is still 0, +3, +6, +9, or +12 dB. A new phone, or one that has never saved the setting, uses +9 dB. A value already stored (`mic_db`), including +3, is left as it is. A REGISTER refresh while the phone is already signed in, including the follow-up that publishes the public Contact, keeps the contact lights on the signed-in pattern. A final 4xx/5xx, a timeout, or a failed refresh still shows not signed in. This build does not change the Twilio program, so a phone already on program 6 does not need **Run setup again**.

0.9.10 keeps the 0.9.9 microphone path and adds a fixed boost. On the hook card, **Mic boost** is 0, +3, +6, +9, or +12 dB, saved on the phone, default +6 dB. It is applied after the filter and before mu-law, and it does not change on its own. A sample that would pass full scale is cut, and the one-second line counts those as `limited N` and prints `gain 6.0 dB`. The USB mic volume stays at 35%. The test tone is not boosted. The same build records why the phone rebooted: the status card's first line, and **Before the last reboot** on the setup page and on `/log`. A boot counts up, the previous boot's last-alive time is kept, and a crash stores the task and a short backtrace. Heap and stack free space are logged about every 5 minutes. Brownout detection and stack canaries stay on. The only restart the phone chooses by itself is after 30 minutes with Wi-Fi saved, no call up, and no connection. This build does not change the Twilio program, so a phone already on program 6 does not need **Run setup again**.

0.9.9 sends the mic at unity gain. The 0.9.8 digital gain chased every spike to full scale (the log showed the gain jumping between about 2 and 16, and the output sitting on the soft knee), which is what the cell heard as garble. The one-second line now says `gain 1.0`. On the hook card, **Send test tone instead of mic** (off unless ticked) replaces the microphone with a 1 kHz tone at about −12 dBFS on the same encoder and RTP path. **Record 5 s of the mic** (and the first 5 seconds of a call) can be downloaded as `mic_raw.wav` and `mic_8k.wav`. The USB mic volume stays at 35% of this handset's range. A log-only mute read that can stall the USB control pipe on some handsets is removed. This build does not change the Twilio program, so a phone already on program 6 does not need **Run setup again**.

0.9.8 answers an inbound call with a session id in the SDP `o=` line. 0.9.7 left that field empty, so the line read `o=-  1 IN IP4 …` and Twilio treated the session version as the word `IN`. Twilio ACK'd that 200 and sent BYE a couple of milliseconds later. The answer now uses the payload types from the INVITE (PCMU, and telephone-event only when the offer listed it). The 200, the INVITE SDP, and an inbound BYE (including `Reason` and `X-Twilio` headers) are written to the log in full. An inbound BYE no longer speaks the "could not reach this number" prompt. The mic path is a 126-tap polyphase low-pass (the 441-tap filter in 0.9.7 rang), the USB mic volume is 35% of the handset range, and a digital gain brings speech peaks up near -10 dBFS. The one-second line logs raw peak, raw RMS, and the gain. This build does not change the Twilio program, so a phone already on program 6 does not need **Run setup again**.

0.9.7 listens for SIP on UDP port 5062 (not 5060) so a home-router SIP ALG that only rewrites port 5060 leaves Via alone. Responses copy every Via and every Record-Route from the INVITE, and the Contact on an answer is the same address REGISTER published. Lifting the handset leaves each contact light as it was (on only when that person can be called). The mic path low-passes at 3.4 kHz before the 48 kHz to 8 kHz step, drops any mic audio queued before the call, and retries a failed RTP send. This build does not change the Twilio program, so a phone already on program 6 does not need **Run setup again**.

0.9.6 adds one opt-in checkbox on the hook card: **Dial common wired to 3.3 V (LEDs reversed)**. It is off unless ticked, and stored on the phone (`dial_3v3` in NVS). Tick it only after the XH6 dial-common wire is moved from GND to 3.3 V because the ten LEDs were soldered backwards. Those ten lights (GPIO 10, 11, 12, 13, 14, 38, 39, 40, 41, 42) then turn on when the pin is low, including on the test page, and those ten buttons (GPIO 4, 5, 6, 7, 15, 16, 17, 18, 8, 9) use a pull-down and read pressed when the pin is high. The hook on GPIO 21 is unchanged. With the box ticked, the dial board's ground pour is live at 3.3 V and must not touch ground. This build does not change the Twilio program, so a phone already on program 6 does not need **Run setup again**.

0.9.5 changes the call program (`APP_TW_PROGRAM_VERSION` 6). Outgoing calls
were refused because Twilio does not send `SipUsername`; the Function now
uses the From user (`kidphone-` plus 6 hex digits) when that parameter is
absent, and still checks that phone's own allowlist. After flashing, press
**Run setup again** once so the new `voice.js` is what Twilio runs. The
setup page links to a log at `http://kidphone.local/log` (the last 24 KB of
the serial lines, with Copy all and Clear) and a button and light test at
`http://kidphone.local/hwtest`. The log drops a line if it cannot store it
immediately, so capturing logs cannot stall Wi-Fi. The first 0.9.5 image
formatted each line with interrupts off; Wi-Fi never connected, the image
never marked itself valid, and the next boot rolled back to 0.9.4. Flash
this build the same way (Update firmware, erase left off). The test page does not place calls while it
is open. Closing it, or leaving it for a few seconds, puts the lights back.
The partition table is unchanged.

An incoming call is answered behind a normal home NAT. The phone learns its
public SIP address from a STUN binding request on the SIP socket (and from
Via `received` / `rport` when that address is actually public). Contact uses
that address, so Twilio's ACK has somewhere to go. The RTP socket does its
own STUN probe and the SDP `c=` / `m=` lines use that mapping. RTP starts
when the 200 OK is sent, which opens the media pinhole, and arriving RTP
counts as the dialog being confirmed if the ACK is late. A CRLF keepalive
still goes to Twilio every 20 seconds on the registration socket.

The handset mic is an isochronous IN stream. This build clears stray bits in
`wMaxPacketSize`, forces a full-speed `bInterval` of 1, and sends the
sampling-frequency request even when the descriptor does not advertise it.
If a call's first second still has no mic frames, the IN stream is restarted
(a few tries). During a call the audio line is logged once a second and
includes the mic frame count and peak. The 20% mic volume is unchanged
(+6.4 dB on this handset); that is a level, not a mute.

The ten contact lights are active-high outputs on GPIO 10, 11, 12, 13, 14,
38, 39, 40, 41 and 42, the same pins and the same drive as 0.9.4. GPIO 38-42
are not the octal PSRAM pins (those are 33-37). The dial board wires each
LED anode to those GPIOs through the 100 ohm resistor on the board, and the
cathodes to J6 ground. With `/hwtest` set to all on, GPIO 10 should measure
about 3.3 V. These are white LEDs. A 3.3 V GPIO often cannot light them
through 100 ohms when their forward voltage is near 3.3 V, even though they
lit on the bench from a higher test voltage.

### Save and restore settings

The setup page can download every saved setting as a JSON file, and put
that file back. Wi-Fi names, the Twilio login name, who each button calls,
each button's ringtone choice, bedtime, volume, pins, the hook and the
ringer are in the file. Uploaded ringtone audio is not. Passwords (Wi-Fi,
the SIP password, the mail password) are left out
unless **Include passwords** is ticked, and the page says the file then
contains passwords. The Twilio Auth Token is never stored, so it is never
in the file. The limited Twilio key (its sid, its secret, and the service
and environment it updates) is never in the file either, and a restore
leaves the key already on the phone alone. A restore during a call is refused.

### If the phone loses the network

Wi-Fi already reconnects on its own: it scans, tries the saved networks
strongest first, and waits 10 seconds, doubling up to 60 seconds, and
never gives up. A working connection is kept (no roaming while it is up).
When Wi-Fi returns, or the phone's address changes, it registers with
Twilio again immediately. A registration that fails or expires is retried
with a backoff, and a healthy registration is refreshed at half its
lifetime.

The button loop and the SIP task feed a 30 second watchdog. If either one
stops running, the phone restarts, including during a call: a stuck loop
is not a healthy call. A call that is proceeding does not trip it. If a
phone that has Wi-Fi saved stays disconnected for 30 minutes and no call
is up, it restarts. A phone with no saved network (first setup) does not.
The status card shows why the phone last restarted.

While the phone is not in a call and not recording a secret, the contact
lights show the connection:

| Connection | Handset | Contact lights |
|---|---|---|
| No Wi-Fi | either | All blink together, quickly |
| Wi-Fi, not signed in to Twilio | either | All blink together, slowly |
| Signed in | On the hook, or no hook switch | Who can be called (off at bedtime, off when that person is outside their hours) |
| Signed in | Off the hook, before a button is pressed | All steady on |

During a call the button being called blinks, as before. The onboard
colour LED is unchanged (blue setup, green ready, red blink for no Wi-Fi,
white while a call is up).

### Factory reset

This wipes the phone's settings on purpose.

- Hold the board's **BOOT** button for 10 seconds. The status light blinks
  amber from 1.5 seconds as a warning; letting go before 10 seconds does
  not erase anything. A short press only cycles the test tones, and only
  while the phone is idle.
- Or, on the setup page, open **Advanced**, type `RESET`, and press
  **Factory reset**.

Either one stops a call if one is up, erases the whole `kidphone` NVS
namespace, erases the ringtone partition (uploaded sounds), and clears the
WiFi driver's own copy of the network. The phone reboots with no WiFi, no
Twilio login, no people on the buttons, the four-button pins (GPIO 4-7 and
lights 15-18), no hook, no ringer, the classic ringtone at the old volume,
no uploaded sounds, bedtime off, and secrets off. Nothing in the Twilio
account is deleted: the number,
the SIP domain and the call program stay until you delete them in the
console, or until the next setup on that account reuses them. The limited
API key remains in the Twilio account until the next setup on that account
deletes it, or you delete it under Account, API keys.

The setup page then stops working, because the phone is on no WiFi. Plug
**COM** into a computer, open the installer, and start from WiFi again.

To avoid a wipe: do not hold BOOT for 10 seconds, and do not use
**Factory reset**. To move to newer firmware and keep settings, use
**Update firmware** on the setup page, or the USB flash above. The
browser installer wipes settings.

A developer build that contains `src/secrets.h` seeds WiFi and SIP from
that file when NVS is empty, including after a factory reset. The
published installer is built without that file, so a wiped phone stays
blank until you type WiFi and Twilio in.

**Bedtime** (optional, off by default): on the setup page's **Bedtime**
card, turn on "Put the phone to sleep at night" and set when the lights go
off and come back on (say 19:30 to 07:00; a window that ends earlier than
it starts runs into the next morning). Pick the **home time zone**, where
the phone is (it starts on your computer's own zone). During bedtime every
contact light is off, even for people who are available, and pressing a
button says "It's sleep time. You can call in the morning." (then a short
busy tone) instead of calling. At the end time the lights come back on by
themselves, each following that person's own times as usual. A call that
is already going when bedtime starts is not cut off (the call length limit
still ends it), and the **Call** buttons on the setup page keep working, so
you can still test. Until the phone's clock has synced, bedtime is not
applied. The card shows what is happening now, for example "Asleep now,
lights back on at 07:00" or "Lights go off at 19:30". Changing bedtime
never needs the Auth Token.

If a person is in another country, turn that country on in the Twilio
Console under Voice > Settings > Geo permissions. The phone does not change
that setting.

**More than one WiFi network**: the phone remembers up to 5 WiFi networks
(for example home, grandma's house, a phone hotspot). On the setup page,
the **WiFi networks** card lists them and shows which one the phone is on
and how strong its signal is. **Scan for networks** lists what the phone can
see nearby (name, signal bars, secured or open; the phone uses 2.4 GHz WiFi
only); tap one, or type a name for a hidden network, enter the password
(8 to 63 characters, empty for an open network) and press **Add**. Adding a
network does not move the phone off the one it is on: the new one is used
the next time the phone connects. Adding a name that is already saved
changes its password. **Remove** forgets a network; removing the one the
phone is on right now asks you to confirm (the phone then switches to the
strongest other saved network), and the last saved network cannot be
removed (the phone could never get back on WiFi; use a factory reset to
start over). Passwords are never shown again, not even on the setup page.

At power-on and whenever the WiFi drops, the phone looks at all the
networks around it and joins the strongest saved one it can see (with mesh
WiFi or extenders, the strongest access point of that network). If that
fails (wrong password, say) it tries the next one. If none works it tries
again after 10 seconds, then 20, 40 and every 60 seconds, forever. Once it
is on a network that works it stays there, even if another saved network
is stronger: it only switches after a disconnect.

**Why is it on that network?** The phone keeps a short connection history
in memory (cleared when it restarts), so no computer cable is needed. Under
each saved network the WiFi card shows one line: the last try if it failed
("Last try: wrong password (5 min ago)") or how strong the last scan saw it
("Last seen -66 dBm"). A wrong password is shown in orange with what to do:
press **Remove**, then add the network again with the right password
(passwords are case sensitive). **Recent connection attempts** (collapsed,
under the list) shows the last 8 attempts, newest first: network, result
(connected, wrong password, network not found, no answer from the router,
joined but no IP address from the router, connection dropped, or the
driver's reason in words), the signal the phone saw just before, and how
long ago. The **WiFi settings** link next to the WiFi line at the top of
the page jumps to this card.

**Taking the phone to another house**: add that house's WiFi on the setup
page **before** you leave, while the phone is still on your WiFi (you need
its name and password). At the other house the phone joins it by itself.
If you forgot: plug the phone's COM port into a computer there, open the
installer page, press **Connect**, and use the WiFi setup (Improv) to add the
network. That step keeps the networks already saved. Do not press
**Install**: copying the software from that page clears every saved setting
(see Updating your phone). As a last resort, hold BOOT for 10 s (factory
reset) and set the phone up from step 1.

**Starting over (factory reset)**: the same wipe as in Updating your phone.
On the setup page open **Advanced**, type `RESET` and press **Factory
reset**. Or hold the **BOOT** button for 10 seconds (the light blinks amber
from 1.5 s on; let go before 10 s and nothing is erased). The phone forgets
WiFi, the Twilio login, the people and their times, the pins, the hook and
the ringer, each button's ringtone, uploaded sounds, bedtime, call length,
language, emergency presses and the secret-message mail account, then
restarts ready for step 1. Nothing in the
Twilio account is deleted. The contact buttons cannot reset the phone:
holding them does nothing.

With **no hook switch** saved, the earpiece is **silent while the phone is
idle**, whatever its state: a handset lying on the table would otherwise
play a tone all day. The lights are the "on" indicator. The phone only makes
a sound in answer to a press: the call itself, a spoken sentence explaining
why it cannot call, and a short busy tone after a failed call or a refused
press. Then it is silent again. (`APP_IDLE_DIAL_TONE 1` in
`src/app_config.h` brings back the old idle tones: dial tone when ready, a
slow beep with no WiFi, fast busy when not set up.)

With a **hook switch** saved, the handset down is silence. Lifting it plays
a dial tone when the phone can call (and the no-WiFi beep or the reorder
tone when it cannot), whatever `APP_IDLE_DIAL_TONE` is. Putting it down
ends a call and goes quiet. An incoming ring flashes the light of the
button that matches the caller, and plays in the earpiece only while the
handset is already up (or, with no hook and no speaker, in the earpiece).
The optional speaker plays that button's ringtone while the handset is
down. Default is the classic US ring (2 s on, 4 s off).

What the lights and the earpiece tell you:

| Contact lights | Board light | Earpiece | Meaning |
|---|---|---|---|
| all off | red blinking | silent | no WiFi (a press says "The phone isn't connected") |
| all off | blue | silent | WiFi OK, Twilio not set up yet (a press says "This phone isn't ready yet") |
| on for whoever can be called | green | silent | ready, press a lit button to call |
| a secret button's light on | | silent | a press records a secret (email set up, WiFi, nothing waiting to be sent, under the hourly limit) |
| that button's light blinks | | prompt, beep, then silence | recording a secret |
| off for one person | green | silent | that slot is empty, or the person is outside their available hours |
| all off | green | silent | bedtime (a press says "It's sleep time") |
| | blue pulsing | silent | Twilio setup running |
| that person's light blinks | white pulsing | ringback, then the call | in a call, or calling them |
| the caller's light blinks (or none, if they match no button) | white pulsing | speaker rings, or the earpiece if it is already off the hook | someone is calling this phone; lift the handset, or press a button if there is no hook |
| | | spoken sentence, then busy (480 + 620 Hz, 500 ms on/off) for 5 s | the last call failed |
| | | spoken sentence, then busy for 2.5 s | bedtime, the button pressed has nobody set up, or the person is outside their available hours |
| | | four rising notes, twice, then ringback | emergency calls: the button was pressed enough times in a row, the phone is calling past bedtime or their hours |
| | amber fast blink | | BOOT button held: keep holding for 10 s to erase everything, let go to cancel |

No lights at all means the phone is not working (no WiFi, not set up, no
power) or nobody can be called right now; pressing a button then explains
which with a spoken sentence.

What the phone says (it speaks instead of only beeping, then goes silent
again):

| What the phone says | What it means | What to do |
|---|---|---|
| "Time's up! Press the button again to call again." | The call reached the call length limit and the phone hung up. | Nothing. Raise the limit on the setup page if calls should last longer. |
| "They can't talk right now. Try again later." | That person is outside the available times set for them. | Nothing, or change their times on the setup page. |
| "They didn't answer the phone." | The person did not pick up within 30 s, or declined the call (Twilio says it, then about 4 s of quiet, then hangs up). The phone says the same words itself if Twilio rejects the call as busy, declined or not answered (SIP 480, 486, 600, 603), or it rang for 90 s with no answer. | Nothing. |
| "The phone isn't connected. Ask a grown-up for help." | No WiFi, or WiFi without internet (the phone could not look up or reach Twilio), or the WiFi dropped during a call. | Check the router and internet. A red blinking board light means no WiFi at all: none of the saved networks is in range or accepts the saved password (a new house, a new router, a changed password). Add the network from the setup page, or from the installer page (see "Taking the phone to another house"). |
| "It's sleep time. You can call in the morning." | Bedtime is on and it is inside the bedtime hours (home time). | Nothing, or change bedtime on the setup page. |
| "This phone isn't ready yet. Ask a grown-up for help." | Twilio setup has not been done, or the button pressed has nobody set up, or (a secret press) the email account for secret messages is not set up. | Open `http://kidphone.local/`, finish setup or fill in that button, or the Secret messages card. |
| "Tell your secret after the beep!" | A secret message is starting (a long press or a secret button). | Nothing. Talk after the beep; press the same button to finish. |
| "Shh! Your secret is on its way." | The secret is recorded and queued; the phone emails it in the background. | Nothing. The Status card shows when it has gone, or why it has not. |
| "Oops, that call didn't work. Let's get a grown-up to help." | Twilio refused the call: login rejected (401/403/407, run setup again), SIP domain gone (404), the call was cut off by Twilio within 5 s (usually Geo permissions for that country, or a trial account calling an unverified number), or any other error (credit, account suspended). | Open the setup page: **Try it** shows the detailed reason of the last call. Then fix it in the Twilio Console or press **Run setup again**. |

Note on calls that ring out: Twilio answers the phone's call at once and
plays the ringing itself (see Twilio side below), so the phone cannot tell
an unanswered call from a normal one. The Twilio Function therefore says
"They didn't answer the phone." on the call itself, in the same voice as
the phone, before it hangs up. Its quiet tail keeps that call longer than
5 s, so the phone does not take it for a Twilio block. "Sorry, this phone
can't call that number." (Twilio's own voice) only plays if the number is
not on Twilio's list for this phone, which means the phone and Twilio are
out of step: press **Save** on the setup page, or **Run setup again**.

After a firmware update the Status box may say the Twilio account still
has the call program from older phone software. Press **Run setup again**
once (it needs the Auth Token); changing numbers alone does not update it.

**Voice language** (since 0.7.0): the setup page's **Voice language** card
picks English (the default), Catalan (Català) or Spanish (Español) for every
sentence in the table above. **Save** applies it at once, no token needed;
**Play a sample** says "They didn't answer the phone." on the handset in the
saved language (handset plugged in, phone idle). The phone tells Twilio its
language on every call, so Twilio's own no-answer sentence follows a change
right away too, once the account has the 0.7.0 call program (**Run setup
again** once after updating from 0.6.x or older; until then Twilio keeps
saying it in English).

Contact lights: on = can be called now, off = not set up, outside their
hours, bedtime (all off), or the phone itself cannot call (no WiFi or Twilio
not set up; then all are off), blinking = being called or recording a
secret. A secret button's light is on when a press would record a secret.

## Hardware

- Board: ESP32-S3-DevKitC-1 clone, module N16R8 (16 MB flash, 8 MB octal
  PSRAM; GPIO 33-37 belong to the PSRAM and are not used).
- **COM port** (USB-UART bridge, UART0 on GPIO 43/44): flashing, console,
  logs. Connect this one to the Mac.
- **Native USB port** (GPIO 19/20, labelled USB or OTG): USB host. Plug the
  handset in here.
- **USB-OTG solder pad bridged**: required, so the board's 5 V comes out of
  the native port and powers the handset. On this clone (YD-ESP32-S3 layout)
  there are two pads near the USB-C jacks: **USB-OTG** joins the native jack's
  VBUS to the 5 V rail (this is the one that matters), **IN-OUT** bypasses the
  diode on the 5V header pin (harmless, does nothing for the handset). With
  USB-OTG bridged, never plug the native port into a computer (it would
  back-feed 5 V), and do not feed a second supply into the 5V header pin.
- Symptom of a missing bridge: `HPRT ... conn=0 ... D+=0 D-=0` and no USB
  activity at all, even though the handset works on a computer.
- **Buttons and lights**: picked on the setup page (**Buttons and lights**
  card), saved in NVS (`pins`), applied as soon as you press Save (no
  restart). Each button is a contact slot: button i calls the person in slot
  i, and its light (optional) shows whether they can be called right now. A
  button with no light calls normally; it just has no availability or
  bedtime light. With nothing saved (every phone set up before 0.5.0, and
  after a factory reset) the phone uses the original wiring:

  | Person | Button (other lead to GND) | Light (GPIO -> 330 ohm -> LED -> GND) |
  |---|---|---|
  | 1 | GPIO 4 | GPIO 15 |
  | 2 | GPIO 5 | GPIO 16 |
  | 3 | GPIO 6 | GPIO 17 |
  | 4 | GPIO 7 | GPIO 18 |

  Wire as many as you have people; one is fine, unwired buttons never fire
  (internal pull-up) and unwired lights do nothing. These eight pins sit in
  one run on the DevKitC's left header.

  Pins the page offers (`APP_ASSIGNABLE_GPIOS` in `src/app_config.h`, 24 in
  all, every one broken out on this board): **1, 2, 4-18, 21, 38-42, 47**.
  Left out: strapping pins (0, 3, 45, 46; 0 is the BOOT button), native USB
  (19/20, the handset), UART0 (43/44, console and Improv), flash (26-32),
  octal PSRAM (33-37) and the RGB LED (48). 39-42 are the pad JTAG pins, but
  JTAG on this build goes over USB (eFuse default) and nothing uses them, so
  they are plain GPIOs. 15/16 are the optional 32 kHz crystal pins, unused on
  this board.

  Every pin is used once, so a button and a light each take one. With 12
  buttons or fewer every button can have a light; past that the page warns
  how many buttons will have to go without (24 buttons = no lights at all).
  Each new button the page adds comes with a light while there are pins to
  spare. Each menu lists every allowed pin, including ones already in use, so
  a full layout can be rearranged. Save on the button card or the hook card
  stores buttons, lights, the hook, and the speaker together. The phone
  refuses a pin used twice, a pin that does not exist, and an unsafe pin
  (strapping, USB, flash, PSRAM, the serial console, or the status light),
  and says which one. A button can only be
  removed (the last one in the list) once its person's number is cleared and
  saved, so Twilio's list never holds a number no button can call.

  Buttons need no resistor (internal pull-up, 30 ms software debounce).
  Lights are active high: GPIO to a 330 ohm resistor to the LED's long leg
  (anode), short leg to GND. For a solderless build use LED modules with a
  built-in resistor (signal to the GPIO, minus to GND).

  **10-button case** (opt-in, **Use the 10-button case wiring** on the setup
  page; a factory reset stays on the four-button wiring above). It uses
  every assignable GPIO once:

  | | GPIOs, in button order 0..9 |
  |---|---|
  | Buttons | 4, 5, 6, 7, 15, 16, 17, 18, 8, 9 |
  | Lights | 10, 11, 12, 13, 14, 38, 39, 40, 41, 42 |
  | Hook | 21 |
  | Ringer BCLK, LRC, DIN | 1, 2, 47 |

  On a DevKitC-1 held with the USB jacks down, the button and light pins
  4-18 sit on the left header and 1, 2, 38-42, 47 and 21 sit on the right.

- **Hook switch** (optional): a lever-arm microswitch (Omron SS-5GL or
  similar, COM / NO / NC) pressed by the resting handset. COM and the
  chosen contact go between a GPIO and GND. No resistor: internal pull-up,
  the same 30 ms debounce as the buttons. **NO** (the default on the page):
  the resting handset closes COM-NO, so the pin reads low on-hook. **NC**:
  tick "the resting handset opens the switch"; the pin reads high on-hook.
  GPIO 0, or nothing saved, means no hook, and buttons keep the old
  behaviour. A lift (the off-hook edge) answers a ring. A handset that is
  already up when the INVITE arrives does not answer by itself: the
  earpiece rings, and a button answers. Hanging up ends any call the child
  started, and declines a ring. The setup page's own **Call** button still
  places a test call with the handset down; that exemption lasts until the
  attempt finishes, including a slow DNS lookup.
- **Ringer** (optional): MAX98357A I2S amp and an 8 ohm speaker. BCLK, LRC
  (word select) and DIN to three free GPIOs; SD left open (the chip enables
  itself); GAIN left open (9 dB); VIN to 5 V; GND to GND. The speaker rings
  only while an inbound call is ringing, using that contact's ringtone
  (Default is the phone ringtone; the phone ringtone starts as the classic
  US ring, 440 Hz + 480 Hz, 2 s on / 4 s off). All three pins or none. With
  no ringer, a ring is the blinking
  light and, if the handset is up or there is no hook, the earpiece.
- **BOOT button** (on the board, GPIO 0, active low, on-board pull-up): the
  parent-only button for test modes and factory reset (see Buttons). GPIO 0
  is a strapping pin, so the firmware only reads it after boot and never
  drives it. Holding it while the board resets still starts the ROM
  downloader, as for flashing.

## Build, flash, monitor

Pure ESP-IDF 5.5 via PlatformIO (`espressif32@6.13.0`, `framework = espidf`).
The UAC class driver `espressif/usb_host_uac` (1.5.x) is pulled from the ESP
component registry through `src/idf_component.yml` on the first build.

Use the PlatformIO in `~/.platformio/penv` (Python 3.13). The Homebrew `pio`
on this Mac runs on a broken Python 3.14 (its `pyexpat` cannot load), which
makes the ESP-IDF venv setup fail.

```sh
cd ~/Documents/kid_phone

# build only
~/.platformio/penv/bin/pio run

# find the COM port (the USB-UART bridge shows up as cu.usbserial-* or cu.wchusbserial*)
ls /dev/cu.*

# flash over the COM port, then open the monitor (115200 baud)
~/.platformio/penv/bin/pio run -t upload --upload-port /dev/cu.usbserial-XXXX && \
~/.platformio/penv/bin/pio device monitor -p /dev/cu.usbserial-XXXX -b 115200
```

If the upload cannot connect, hold BOOT, tap RST, release BOOT, and retry.
Ctrl-C quits the monitor. After editing `sdkconfig.defaults`, delete
`sdkconfig.esp32s3` so the change is picked up.

Partitions (`partitions.csv`): `nvs` 0x9000 (24 KB) and `phy_init` 0xf000
have not moved since before 0.7.0, so `pio run -t upload` from 0.6.x
keeps every NVS setting. 0.9.0 adds `otadata` at 0x10000 (8 KB), `app0`
at 0x20000 and `app1` at 0x5C0000, each 0x5A0000 (5.625 MB; the image is
about 4.8 MB with three prompt languages). `ringtones` (subtype 0x40)
is at 0xB60000 and fills the rest of the 16 MB flash, still four 1 MB
slots. app0 ends at 0x5C0000, before the 0.8.x ringtone bytes at
0x800000, so the one USB flash that installs this table does not erase
them. First boot copies them to 0xB60000. app1 covers 0x800000, so that
copy has to finish before an OTA. `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`
is on: an OTA image is confirmed after Wi-Fi comes up, and a failed boot
returns to the other slot. The task watchdog is 30 seconds and panics
(`CONFIG_ESP_TASK_WDT_TIMEOUT_S`, `CONFIG_ESP_TASK_WDT_PANIC`).

`sdkconfig.defaults` adds, among others, `CONFIG_LWIP_MAX_SOCKETS=16`,
`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y` and `CONFIG_LWIP_SNTP_MAX_SERVERS=2`
(two NTP servers). 0.9.1 also sets `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP`,
lowers `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` to 8192 so the USB audio RX
ring and other large allocations use PSRAM, puts mDNS buffers in PSRAM,
and keeps Wi-Fi's internal DMA pools small (static RX 10, static TX 8)
with the dynamic RX buffers and the TX cache in PSRAM. After editing
`sdkconfig.defaults`, delete `sdkconfig.esp32s3` before building.

### Browser flasher

`scripts/build_web_bin.sh` merges bootloader, partition table and app into
`web/firmware/kid_phone.bin` (offset 0); see "Web installer" at the end.
ESP Web Tools detects the firmware's Improv Serial and asks for WiFi right
after flashing. A published image must be built without `src/secrets.h`.

## Configuration (developer notes)

All runtime config lives in NVS, namespace `kidphone` (`src/config_store.c`):

| Key | Type | Written by |
|---|---|---|
| `w0_ssid`/`w0_pass` .. `w4_ssid`/`w4_pass` | str | up to 5 saved WiFi networks, oldest first, packed from slot 0 (empty password = open network). Improv Serial (only after the connection works) and `POST /api/wifi/add` / `remove` |
| `wifi_ssid`, `wifi_pass` | str | legacy (older firmware kept its one network here). At boot it is moved into the list once (into the first free slot; with a full list the oldest is dropped), committed, and only then the old keys are erased, so a power cut never loses it |
| `sip_domain`, `sip_user`, `sip_pass` | str | Twilio provisioning |
| `caller_id` | str | provisioning (the Twilio number, E.164). A later setup keeps this number when it is still on the account |
| `tw_ded` | u8 | provisioning; 1 = this account is only for these phones (every voice number is pointed here and VoiceApplicationSid cleared). Missing = off |
| `stir_c` | u8 | provisioning; 1 = inbound calls with STIR attestation C, or none, may ring. Missing = on (landlines). 0 = only Passed A and Passed B. Failed attestation is always refused |
| `tw_sid` | str | provisioning (Account SID, not a secret; prefills the page and enables the numbers-only update) |
| `c0_name`/`c0_num` .. `c23_name`/`c23_num` | str | provisioning or `POST /api/contacts`; slot i = button i, empty number = unused. Slots 0-3 are the keys older firmware wrote, so they load unchanged. Since 0.5.0 an empty value is erased instead of written (missing = empty, also for older firmware), so unused slots take no NVS space |
| `c0_sch` .. `c23_sch` | blob, 111 bytes | same; availability schedule, missing = always available (erased when off with no times) |
| `pins` | blob, 66 bytes | `POST /api/pins`; which GPIO is each button and light. Missing, unreadable or invalid = the original wiring (buttons 4-7, lights 15-18), so phones from before 0.5.0 behave as before |
| `provisioned` | u8 | provisioning (1 = done; trusted only if the SIP account and at least one number exist) |
| `tw_key_sid`, `tw_key_sec` | str | provisioning; restricted Twilio API key (`SK...`) and its secret, used only for number updates. A sid without a secret = a key Twilio rejected, deleted on the next token run. Never exported in a settings backup |
| `tw_svc`, `tw_env` | str | provisioning; Serverless service and environment SIDs the key updates |
| `max_call_min` | u16 | `POST /api/settings`; longest call in minutes, 1..120, missing or out of range = 30 |
| `bed_on` | u8 | `POST /api/bedtime`; 1 = bedtime on, missing = off (configs from before 0.4.0 load unchanged) |
| `bed_start`, `bed_end` | u16 | same; bedtime window in minutes of the day, home time, missing or out of range = 1170 (19:30) / 420 (07:00) |
| `home_tz`, `home_tz_name` | str | same; home time zone (POSIX TZ rule) and the IANA name the page picked it from (display only), missing = not set yet |
| `c0_sec` .. `c23_sec` | u8 | provisioning or `POST /api/contacts`; secret message mode of slot i: 1 = long press, 2 = secret button only. Missing (also every phone before 0.6.0) = off; erased when off |
| `c0_mail` .. `c23_mail` | str | same; where slot i's secrets are emailed. Only kept while `c<i>_sec` is set (erased with it), so 24 unused slots cost nothing |
| `smtp_host`, `smtp_port`, `smtp_sec` | str, u16, u8 | `POST /api/secret`; the parent's mail server for secrets, `smtp_sec` 0 = SSL/TLS from the first byte (465), 1 = STARTTLS (587). Missing host = secrets off |
| `smtp_user`, `smtp_pass` | str | same; login (a full email address, also the sender) and app password. The password is never returned by any endpoint and never logged |
| `smtp_from`, `kid_name` | str | same; sender name on the email (missing = "Kid Phone") and the child's name for the subject (missing = none); erased when empty |
| `sec_max_s`, `sec_cap_hr`, `sec_bed` | u16, u8, u8 | same; longest secret 10..120 s (missing = 60), secrets per hour 1..20 (missing = 5), 1 = allowed at bedtime (missing = no; erased when off) |
| `lang` | u8 | `POST /api/settings`; language of the spoken prompts (`prompt_lang_t`): 1 = Catalan, 2 = Spanish. Missing (also every phone before 0.7.0) = English; erased when set back to English |
| `emerg_taps` | u8 | `POST /api/settings`; emergency override, quick presses of one button that call past bedtime and the schedule, 5..50. Missing (also every phone before 0.7.3) or out of range = off; erased when turned off |
| `hook_gpio`, `hook_nc` | u8 | `POST /api/hardware`; hook-switch GPIO (internal pull-up, other side to GND). Missing or 0 = no hook. `hook_nc` 1 = COM/NC (on-hook reads high); missing = COM/NO (on-hook reads low). Erased when the hook is turned off |
| `ring_bclk`, `ring_ws`, `ring_dout` | u8 | same; MAX98357A I2S pins. All three set, or all erased (no ringer). GPIO 0 is never a real pin (it is BOOT) |
| `ring_tone` | u8 | `POST /api/ringer`; phone ringtone id (`ringtone.h`). Missing (also every phone before 0.8.2) = classic double ring, erased when set back to classic |
| `ring_vol` | u8 | same, or `POST /api/ringer/volume`; speaker volume 0..100. Missing = 24, the loudness from before 0.8.2. 0 is stored, so silent is not the same as missing. The slider writes this as it moves and the ringer uses it on the next block |
| `ring_lp` | u8 | `POST /api/ringer/low-power`; 0 = low-power ringer off. Missing = on, the 3.3 V amplifier workaround (peaks near -10 dB, a quarter-second fade-in, a gentle bass cut). Erased when turned back on |
| `c0_rt` .. `c23_rt` | u8 | `POST /api/contacts`; that button's ringtone. Missing = Default, which plays `ring_tone`. Classic stored as 0 is a real choice, so it is not erased |

Schedule blob (`sched_blob_t` in `config_store.c`, packed, little endian):
`version` u8 (1), `enabled` u8, `nwin` u8, `tz` char[48] (POSIX TZ rule),
`tz_name` char[40] (IANA name, display only), then 4 windows of `days` u8
(bit 0 = Sunday .. bit 6 = Saturday), `start_min` u16, `end_min` u16. A
window starts on each set day at `start_min`; `end_min <= start_min` runs
into the next day, equal means 24 hours. A blob with another version or size
is ignored (contact always available).

Pins blob (`pins_blob_t` in `config_store.c`, packed): `version` u8 (1),
`count` u8 (1..24 buttons), `button` int8[32], `lamp` int8[32]. Slot i < count
has a button GPIO and a light GPIO or -1 (no light); slots from count on are
-1. Room for 32 slots so a later firmware can add more without a new
version. The NVS partition is only 24 KB (6 pages, about 630 usable 32-byte
entries): a phone with all 24 contacts filled in and scheduled, each with
secret messages and a 63 character email, and the email account set up, uses
about 400 of them (a string takes one entry plus one per 32 bytes; the
schedule blob six). That is why empty values are erased instead of written.

The Twilio Auth Token is never stored: it lives in the provisioning task's
RAM and is zeroed when the task ends. It is never logged, and no endpoint ever
returns a password. Phone numbers are logged masked to the last 4 digits.

What the phone does keep is a restricted Twilio API key ("numbers" key,
friendly name `kidphone-<suffix> numbers`, the same suffix as the SIP login),
created through `iam.twilio.com` with exactly this policy:

```json
{"allow":["/twilio/serverless/environments/read","/twilio/serverless/builds/read","/twilio/serverless/builds/create","/twilio/serverless/variables/list","/twilio/serverless/variables/create","/twilio/serverless/variables/update","/twilio/serverless/deployments/create"]}
```

It can read the environment, read and create builds, set the variables and
deploy, which is what a number change needs, and nothing else (checked by
hand 2026-10-18 for the policy without builds: calls, account, services and
functions all answer 401). `builds/read` and `builds/create` came in 0.7.2:
Twilio refuses to deploy the build that is already live (409, error 20409),
so a number change deploys a copy of it. A key made before 0.7.2 lacks them;
its first number change fails at the build, the page asks for the Auth Token,
and that run replaces the key with one that has the current policy. Worst
case for a leaked key: someone can change `ALLOWED` / `CALLER_ID` of the call
program, or build and deploy function and asset versions already in the
service (it cannot upload code). The secret is
never logged and never returned by any endpoint; `/api/status` only says
whether a key exists. A factory reset erases it (the key itself stays in the
Twilio account until the next setup on that account deletes it, or the
parent deletes it under Console > Account > API keys).

`src/secrets.h` is an **optional developer override** (gitignored, template
`src/secrets.h.example`). If present and NVS is empty, it seeds NVS at boot
(`WIFI_SSID`, `WIFI_PASS`, `SIP_DOMAIN`, `SIP_USER`, `SIP_PASSWORD`,
`TEST_DEST_NUMBER` as contact 0, optional `CALLER_ID`), and
`WIFI_STATIC_IP` / `WIFI_STATIC_GW` still skip DHCP. Placeholder values from
the example are ignored. Because seeding runs on every boot with empty NVS,
a board built with secrets.h comes back configured after a factory reset:
build without it to test the real setup flow. The build works with or
without the file.

### Improv Serial

`src/improv.c` speaks Improv Serial (improv-wifi.com/serial) on UART0, the
COM port, at 115200, the same port as the logs. The UART driver is installed
and stdout is routed through it, so a log line can never split a packet;
outgoing packets are framed as `\n<packet>\n` because the browser only parses
packets at the start of a line. Nothing else reads UART0 RX. Handled RPCs:
WiFi settings (state Provisioning; the phone leaves whatever network it is on
and tries this one for up to 20 s; on success it is **added** to the saved
networks, or its password updated if that SSID is already saved; the others
stay. With 5 already saved the oldest one makes room. Reply Provisioned with
`http://kidphone.local/` and `http://<ip>/`. On failure: error "unable to
connect", nothing is saved, and the phone goes back to its saved networks),
current state, device info (`kid_phone`, app version, `ESP32-S3`, `Kid
Phone`), WiFi scan (an empty list during a call). Others get "unknown RPC
command".

### WiFi connection policy

`src/wifi.c` runs one manager task that owns every connect, disconnect and
scan, so driver events and requests never race:

- At boot and after every disconnect: an all-channel active scan, then the
  saved networks that were seen are tried strongest RSSI first. Each attempt
  keeps `WIFI_ALL_CHANNEL_SCAN` + `WIFI_CONNECT_AP_BY_SIGNAL`, so it joins
  the strongest access point of that SSID. If the scan saw a hidden network,
  failed, or came back empty, saved networks it did not see are tried after
  those (one may be the hidden one).
- An attempt fails on a disconnect event (wrong password, not found) or
  after `APP_WIFI_ATTEMPT_MS` (20 s, covers association, handshake and
  DHCP); the next candidate follows. When none works: wait
  `APP_WIFI_BACKOFF_MIN_MS` (10 s), doubling to `APP_WIFI_BACKOFF_MAX_MS`
  (60 s), then rescan. Never gives up; the pause resets to 10 s after a
  successful connect, and saving a network while offline starts a new round
  at once.
- Connection history (RAM only, reset at boot): every attempt end, and every
  drop of an established connection, goes into a ring of 8
  (`wifi_attempts()`), with the RSSI that network had in the scan before it.
  Every finished scan (the round's or the setup page's) also updates each
  saved network's last RSSI, and every attempt its last result
  (`wifi_net_info()`); re-saving a network from the page clears its last
  result. Disconnect reasons map to results: 15, 202, 204 = wrong password;
  201, 210 to 212 = not found; the attempt timer = timed out, or no IP when
  the access point had associated (DHCP never answered).
- A disconnect event whose SSID is not the network being tried (or on) is a
  late event from an earlier attempt and is ignored, so it cannot cut short
  the next attempt.
- No roaming: a working connection is kept until it drops. The one
  exception is removing the connected network on the setup page: the phone
  leaves it about 1.5 s after replying and runs a new round.
- The driver's own NVS copy of the config is off (`WIFI_STORAGE_RAM`), so
  switching networks writes no flash.
- Everything that depends on WiFi reads `wifi_is_connected()`, which is
  only true with an IP: status LED, contact LEDs, the "isn't connected"
  prompt, SNTP (started once, keeps running across networks), mDNS (the
  component re-announces `kidphone.local` on every new IP). SIP reads the
  local IP at the start of each call and both sockets are bound to
  `INADDR_ANY`, so the next call after a switch uses the new address and
  learns the new NAT mapping. A call in progress when the WiFi is gone for
  `APP_SIP_NET_LOSS_MS` (10 s), or when the phone shows up with a different
  local IP, is ended locally (result kind `network`, the phone says "The
  phone isn't connected"), since nothing can reach its old addresses.

### Setup web page

`esp_http_server` on port 80 plus mDNS `kidphone.local` (`src/setup_server.c`,
page in `src/setup_page.html`, embedded in flash, no external assets). The
phone only has the station interface, so it is only reachable on the home LAN.
`GET /log` shows the recent firmware log (a 24 KB ring of the serial lines).
`GET /hwtest` is the button and light test. Both are linked from the setup page.

| Endpoint | What |
|---|---|
| `GET /` | setup page |
| `GET /api/status` | `secret` {`configured` (host, login and password saved), `smtp_host`, `smtp_port`, `smtp_security` ("tls" or "starttls"), `smtp_user`, `has_password` (never the password), `from_name`, `kid_name`, `max_seconds`, `hourly_cap`, `bedtime_ok` and the bounds, `last` {`seq`, `state` (none, recording, queued, sending, retrying, sent, failed, discarded), `message`, `slot`, `seconds`, `ago_s`, `utc` when recorded}, `test` {`seq`, `state`, `message`}, `last_hour`, `waiting`, `recording`}, each contact's `secret` ("off", "hold", "dedicated") and `email`, `settings` {`max_call_minutes` and its bounds, `lang` ("en", "ca", "es"), `emergency_taps` (0 = off) and its bounds, `emergency_gap_ms`, `emergency_last` {`slot`, `ago_s`} once an override was used since boot}, `bedtime` {`enabled`, `start`, `end` ("HH:MM", home time), `tz`, `tz_name`, `scheduled` = on with a valid home time zone, `active` = asleep now}, WiFi, Twilio (provisioned, caller ID, account SID, SIP user, `login_current`, `numbers_key` = a restricted key is stored), one contact slot per wired button with schedule, `available`, `next` {day, time} in their time zone, `time_synced`, handset, call state and contact, last call result (`code`, `kind`, `message`), setup progress (`state`, `run`, `steps`, on failure `error`, `hint`, `needs_token`) |
| `POST /api/contacts` | `{contacts:[{name, number, schedule:{enabled, tz, tz_name, windows:[{days, start, end}]}, secret, email} x up to 24]}` (a number or a secret mode on a slot with no button pin: 400; `secret` "hold" needs a number, "dedicated" must have none, either needs a plain `email`). A phone not set up with Twilio can save secret buttons only (no numbers at all) here; saves names, button order and schedules without a token. If the set of numbers differs from what Twilio allows and a numbers key is stored: 202 `{updating: true, run}`, the key run starts (progress in `/api/status`; if Twilio rejects the key it fails with `needs_token`). No key: 409 `{needs_token: true}` |
| `POST /api/provision` | `{account_sid, auth_token, contacts, full}` (202 `{ok, message, run}`). Already set up with its own login, same account, `full` not true: numbers-only update. Otherwise the full setup. `account_sid` may be omitted once stored. Old `contact_name`/`contact_number` still accepted |
| `POST /api/settings` | `{max_call_minutes, lang, emergency_taps}`, any may be left out (400 if all are): a whole number 1..120, "en", "ca" or "es", and 0 or null (off) or a whole number 5..50 (400 otherwise; nothing is saved if any is bad). A new `lang` applies to the next prompt and the next call's INVITE, a new `emergency_taps` to the next press. No token |
| `POST /api/prompt/sample` | `{}`: play "They didn't answer the phone." on the handset in the saved language. 409 without a handset, during a call or while a secret is going |
| `POST /api/secret` | `{smtp_host, smtp_port, smtp_security, smtp_user, smtp_pass, from_name, kid_name, max_seconds, hourly_cap, bedtime_ok}`: secret message email account and limits. `smtp_pass` missing or empty keeps the saved one (spaces are removed, as app passwords are shown in groups), `clear_password: true` erases it. 400 on a bad host, port, login (must be an email address) or out-of-range limit. Device only, no token |
| `POST /api/secret/test` | `{}`: a text-only test email to the login's own address with the saved settings; 202, the outcome in `/api/status` `secret.test` (409 if not set up, no WiFi, or an email is already being sent) |
| `POST /api/bedtime` | `{enabled, start, end, tz, tz_name}`: times as "HH:MM" or minutes of the day (home time), `tz` a POSIX TZ rule. 400 if a time is missing or out of range, if on with equal times, or if `tz` does not parse (required when on). Device only, no token |
| `POST /api/pins` | `{buttons:[{button, lamp} x 1..24], hook?:{gpio, nc}, ringer?:{bclk, ws, dout}}`: GPIO of each button and its light (`lamp` -1 or null = no light), in button order. Optional hook and speaker are saved in the same step. 400 names a pin that does not exist, is unsafe (strapping, USB, flash, PSRAM, console, status light), or is used twice, and a speaker that is not all three pins or none. 409 while setup runs, or if a button that would go away still has a number or a secret mode (clear and save it first). Applied live within about 100 ms. `GET /api/status` has `pins` {`max`, `assignable`, `buttons`}. Device only, no token |
| `POST /api/hardware` | `{preset:"case10"}` applies the 10-button case (buttons, lights, hook GPIO 21 NO, ringer 1/2/47). Or `{hook:{gpio, nc}, ringer:{bclk, ws, dout}, buttons?:[...]}` with `0` meaning off (the speaker is all three or none). Optional `buttons` is the same list as `/api/pins` and is saved in the same step. 400 names a pin that does not exist, is unsafe, or is used twice. 409 if a button that would go away still has a number or a secret. `GET /api/status` has `hardware` {`hook`, `ringer`, `preset10`} and `twilio.registered` (`off`, `trying`, `ok`, `failed`) |
| `POST /api/ringer/volume` | `{volume}` 0..100. Saved, and Preview and a real ring use it on the next block. Does not restart the speaker. With low-power on, values above 24 do not get louder |
| `POST /api/ringer/low-power` | `{on: true\|false}`: saved. On holds speaker peaks near -10 dB, fades in for about 250 ms, and eases off the bass. Default on. Test ringer ignores the volume slider; with this on it is limited too |
| `POST /api/ringer/test` | `{}`: play a 1 kHz tone for 2 seconds on the MAX98357A. Does not read a ringtone or the volume slider. 400 if the ringer pins are off or I2S did not start, unless the earpiece monitor is on; 409 during a call |
| `POST /api/ringer/earpiece` | `{on: true|false}`: also play Preview, Test ringer, and a real ring in the handset. Kept in RAM only, off after a restart. A real ring does not use the handset while this is off |
| `POST /api/call` | `{contact: i}` test call, same rules as button i (409 if outside their hours, or while a secret is being recorded) except bedtime, which does not apply to it (the parent testing) |
| `POST /api/hangup` | hang up |
| `GET /api/wifi` | `{connected, state` ("connected", "connecting", "scanning", "waiting", "no networks")`, ssid, rssi, ip, max, uptime_s, saved: [{ssid, secured, connected, in_last_scan, last_rssi, last_seen_ago_s, last_result, last_text, last_reason, last_try_ago_s}], attempts: [{ssid, rssi, result, text, reason, at_s, ago_s, improv}]}`. `attempts` = the last 8, newest first (RAM only, since boot). `result`/`last_result` is one of `connected`, `wrong_password`, `not_found`, `timeout`, `no_ip`, `dropped`, `other`; `text` is the plain-English version shown on the page; `reason` is the driver's disconnect reason (0 = none). History fields are left out when unknown: `in_last_scan` before the first scan, `last_rssi`/`last_seen_ago_s` if no scan saw it, `last_*` result fields if it was never tried, `rssi` if the scan before that attempt did not see it, `improv` unless true. The same object is `wifi` in `/api/status`. Never a password |
| `POST /api/wifi/scan` | `{}`. Blocks a few seconds; `{networks: [{ssid, rssi, bars (1-4), secured, saved, connected}]}`, one entry per SSID (strongest access point), strongest first, hidden networks left out. The connection stays up. 409 during a call (the scan would pause the audio), 503 if the radio is busy |
| `POST /api/wifi/add` | `{ssid, password}`: SSID 1..32 bytes (not trimmed), password empty (open) or 8..63 characters (400 otherwise). Same SSID = new password (`updated: true`). 409 when 5 are saved and this one is new. The current connection is kept |
| `POST /api/wifi/remove` | `{ssid, confirm}`: 404 if not saved; 409 if it is the only saved network; 409 `{needs_confirm: true}` if the phone is on it and `confirm` is not true. With confirm the phone leaves it after the reply and joins the best other saved network |
| `POST /api/factory_reset` | `{confirm: "RESET"}` (exactly, checked on the phone; 400 otherwise, 409 while setup runs). Replies 202, then about 0.5 s later stops any call, erases the `kidphone` NVS namespace and the WiFi driver's copy, and reboots into setup |

POST bodies must be `application/json` (a cross-site page cannot send that
without a CORS preflight, which is never answered), and the Host header must
be `kidphone.local` or an IP literal (DNS rebinding). No other auth in v1:
anyone on the LAN can rerun setup, place a test call or factory reset the
phone.

### Twilio provisioning

`src/twilio_provision.c`, its own task (16 KB stack, TLS buffers in PSRAM),
HTTPS with the ESP-IDF certificate bundle, Basic auth SID:token (key runs:
key sid:secret). Only `api.twilio.com`, `serverless.twilio.com`,
`serverless-upload.twilio.com` and `iam.twilio.com` are contacted. Every step reuses what an earlier run created, so it is safe to
rerun ("Run setup again" on the page reruns it).

Retries: a request that fails in transport ("could not reach Twilio") or
gets 429 or 5xx is tried up to 4 times in all, 1 s, 2 s and 4 s apart
(`APP_PROV_HTTP_TRIES`, `APP_PROV_RETRY_MS`). GETs, DELETEs (a 404 on a
repeat counts as done), updates and creates whose duplicate is harmless
(function or asset version, build, deployment) retry freely. Creates that must exist
once (credential list, credential, SIP domain, credential mapping, service,
environment, function, asset, variable, numbers key) are retried on their own only
when the request provably never reached Twilio (the connection failed before
the whole request went out) or got 429. When a create may have reached
Twilio without an answer, the phone looks it up by name before trying again
and uses it if it is there; for the numbers key, whose secret only comes in
the create answer, it deletes any key with the phone's key name instead.
The SIP login is saved the moment Twilio accepts the new password, and the
contacts the moment the deployment with the new `ALLOWED` is live, so a run
that stops later cannot leave the phone out of step with Twilio.

1. `GET Accounts/{SID}.json`: verify credentials, account active (trial noted).
2. `GET IncomingPhoneNumbers.json`: caller ID is the number already saved on
   the phone when that number is still on the account, otherwise the first
   number with voice. If neither exists: "Buy a phone number in Twilio first".
3. Credential list `kid-phone`, credential `kidphone-<last 3 bytes of the
   WiFi STA MAC in hex>` (e.g. `kidphone-a1b2c3`, unique per phone) with a
   fresh random 32-char password (existing passwords cannot be read back, so
   it is updated each run). Credentials whose username starts with
   `handset1` (older firmware) are deleted from that list; other
   `kidphone-*` credentials are other phones on the same account and kept.
4. SIP domain with friendly name `kid-phone`, else
   `kidphone-<6 hex>.sip.twilio.com` (`SipRegistration` on for a domain this
   run creates); credential list mapped under
   `Auth/Calls/CredentialListMappings`. If another list
   mapped on the domain (either mapping API) holds the same username, the
   progress log shows a warning: Twilio may then check the wrong password and
   answer 403 after a correct-looking login (what happened on 2026-10-10).
5. Serverless service `kid-phone`, environment `prod`, function `voice`,
   assets `no-answer`, `no-answer-ca`, `no-answer-es` (each looked up by
   name before it is created); upload `twilio/voice.js` (embedded at build
   time, one source of truth) as `/voice`, protected, and
   `twilio/no_answer.wav`, `no_answer_ca.wav`, `no_answer_es.wav` as
   `/no-answer.wav`, `/no-answer-ca.wav`, `/no-answer-es.wav`, public (the
   spoken "They didn't answer the phone." in each prompt language for the
   Function's `<Play>`; only that sentence, nothing about the family),
   uploaded one at a time (each about 17 KB, one buffer of the clip plus
   1 KB); one build with the function version, all three asset versions and
   `APP_PROV_FN_DEPS`; poll until completed (2 min
   timeout); set `CALLER_ID`, this phone's `A_<6 hex>` allowlist (its own
   contacts, replaced outright), the merged `ALLOWED` list (the shared
   union, with numbers this phone used to publish and no longer does taken
   out, unless another phone's own `A_<hex>` still lists them), `PHONES`
   (every `kidphone-*` credential, this phone first, at most 10) and
   `SIP_DOMAIN`, and `STIR_ALLOW_C` (`1` or `0`); deploy; save
   `APP_TW_PROGRAM_VERSION` (NVS `tw_prog`). A phone whose saved value is
   lower than the firmware's (0 = set up by firmware before this marker)
   shows "Run setup again" in the Status box. Bump the constant whenever
   `twilio/voice.js` or an asset changes (6 since 0.9.5: the From user
   authorizes a SIP call when Twilio omits `SipUsername`). A merged `ALLOWED`
   that does not fit Twilio's 450 character limit is left unchanged and the
   log says so. A rerun uploads a new function and asset versions (the old ones
   stay unused, like before). All three clips are always installed, so a
   language change on the phone needs no Twilio run.
6. SIP domain `VoiceUrl = https://<env domain>/voice` (POST).
7. `SipRegistration=true` on that domain, and the same credential list
   mapped under `Auth/Registrations/CredentialListMappings` (skipped if the
   list SID is already in the mapping).
8. Voice numbers. By default only a number whose Voice URL is empty, on
   `demo.twilio.com`, or already `https://<env domain>/voice` is pointed at
   the phones. The setup page's **This Twilio account is only for these
   phones** (off unless ticked, remembered in NVS `tw_ded`) points every
   voice number here and sends an empty `VoiceApplicationSid` to clear a
   voice app. `SmsUrl` is never changed. If a change fails, the log names
   which numbers moved and which did not, and setup does not report success.
9. Save account SID, SIP domain/user/password, caller ID, contacts with
   schedules, `provisioned=1`.
10. Numbers key: `DELETE iam.twilio.com/v1/Keys/{old sid}` if one is stored
   (failure ignored), then `POST iam.twilio.com/v1/Keys` (`KeyType=restricted`,
   the policy above); save key sid, secret, service and environment SIDs. A
   failure is a "Warning:" step, not a failed setup, and leaves no key, so
   number changes ask for the Auth Token as before.

Numbers-only update with the token (numbers changed on a phone already set
up with its own login, no usable key): 1, find the `kid-phone` service and
`prod` environment, copy the live build (below), set this phone's `A_<hex>`
and the merged `ALLOWED` (the full `PHONES` list is not rebuilt, because
listing credentials needs the token; this phone is appended when the list
has room and nobody already listed is removed), deploy the
copy, save the contacts, then replace the numbers key (phones set up by older
firmware get one here, and a key from before 0.7.2 gets the current policy). If anything is
missing it falls back to the full run. **Run setup again** on the page
always does the full run (fresh password, fresh key).

Numbers-only update with the key (the usual case, started by **Save**): no
account check (the key cannot read the account), `GET` the stored
environment for its `build_sid`, copy the live build, set `A_<hex>` and the merged `ALLOWED`, deploy,
save the contacts. On 401 / 403 / 404 (key deleted, service or environment
gone, a key from before 0.7.2 that may not build) the run fails
with `needs_token`, the stored secret is dropped, and the page asks for the
Auth Token and reruns the update the token way.

Every failed step adds a `Failed: <step> (HTTP <status>)` line to the
progress log (and a `key run failed at "<step>": HTTP ...` line on the
serial log). The page keeps the edits until the run is confirmed: it says
"Saved. Button 2 (Name) now calls ...1234." only after `/api/status` shows
the run done and the new numbers stored; any other outcome shows the error
under **Save** with **Try again** and **Use the Auth Token instead**. The
status card's **Changing numbers** row shows whether a numbers key is stored.

Both numbers-only updates copy the build that is live: `GET
Builds/{build_sid}`, then `POST Builds` with the same `FunctionVersions`,
`AssetVersions`, `Dependencies` and `Runtime`, poll until completed, set
`ALLOWED`, deploy the new build. Variables only take effect with a
deployment, and Twilio answers 409 (error 20409, "Environment already has
requested deployment") to deploying the live build itself, which is why 0.7.1
and earlier could not change numbers after the first setup. A Twilio build
holds its function and asset versions, so the no-answer clip stays deployed
and the key needs no function or asset permissions. It also means they never install a
newer `voice.js`: only the full run does (hence the "Run setup again" note).

### Availability schedules and the clock

`src/schedule.c`. SNTP (`esp_netif_sntp`, servers `pool.ntp.org` and
`time.google.com`) starts once WiFi is up. A task re-evaluates every contact
each second and right after any config change; the contact lights and the
buttons use the result. Not synced yet: every contact is available, logged
once, and the page shows "Clock not synced".

Time zones: each schedule stores a POSIX TZ rule (`EST5EDT,M3.2.0,M11.1.0`),
picked on the page from a built-in table of about 80 IANA zones (defaults to
the browser's own zone). newlib has one process-wide TZ, and its `setenv()`
leaks the old string whenever the new value is longer, so swapping TZ per
contact is not used. `src/tz_posix.c` evaluates the rule itself from UTC
with integer math (names, offsets, `Mm.w.d`, `Jn`, `n`, transition times up
to 167 h, southern hemisphere rules). It was checked on the host against
macOS tzdata 2026c for every zone in the table, every 30 minutes over three
years from 2026-10-10, with no mismatch. Note tzdata 2026c: British Columbia
and Alberta stay on summer time from November 2026, so the table lists them
as `MST7` and `CST6`.

A window is evaluated on a circular week of 10080 minutes, so 22:00 to 01:00
and Saturday into Sunday wrap naturally. "Next available" is the nearest
window start, shown in the contact's own time.

### Bedtime

`schedule_bedtime_eval()` in `src/schedule.c`: one window every day, in the
home time zone (`home_tz`, the same POSIX TZ evaluation as the schedules),
on a circular day of 1440 minutes, so 19:30 to 07:00 wraps past midnight.
The schedule task caches it each second (`schedule_bedtime_active()`) and
logs each change. While it is active the contact lights are all off
(`contact_leds.c`; a call already going keeps blinking and is never hung up
by bedtime) and an idle press plays `sleep_time` and the short busy tone
(`on_press_idle()` in `main.c`, checked before the WiFi, setup and schedule
checks). Not synced yet, off, or no valid home time zone: never active, so a
clock problem never blocks a call. `POST /api/call` skips it on purpose.

### Emergency override

`main.c`, button task only (`run_press()`, `emergency_fire()`,
`emergency_poll()`). Every contact press edge outside a secret is first
counted in a **run**: a press of the same button within
`APP_EMERGENCY_GAP_MS` (1500 ms) of the previous press continues it,
anything else (a longer gap, another button, a 1.5 s hold on a long-press
button, a secret starting) starts a new one. Presses count whether or not
they do anything: during a prompt, the busy tone and the 3 s cooldown alike.
On a long-press secret button the press edge counts and the call decision
still comes on the release, so quick taps there work the same.

- A run hears its refusal prompt once (`refuse()` marks it told); its later
  presses log `press N of a run` and play nothing. This also applies with
  the override off, so a child pressing on never stacks up prompts.
- With `emerg_taps` = N > 0, the press that brings the run to N (and any
  later one in the run) on a contact that is blocked by bedtime or by their
  schedule fires the override: the busy tone is cleared, `app_mode_get()`
  reports `MODE_EMERGENCY` for `APP_EMERGENCY_TONE_MS` (1350 ms: C5 E5 G5 C6
  at 150 ms each, a 150 ms rest, the four again, each note with 5 ms ramps,
  0.10 of full scale like the secret beep) ahead of `MODE_PROMPT`, so a
  prompt still playing is dropped, and when the tone ends the button task
  calls `sip_call_contact()`. The cooldown and a playing prompt do not
  delay it. Bedtime and the schedule are the only rules it skips: an empty
  slot or a secret-only button is not overridden, and no WiFi or no Twilio
  setup play their usual prompt (once; the run is then spent and stays
  quiet). A contact who is available when the run reaches N is not an
  override: the press goes the usual way (a call, or ignored in the
  cooldown). There is no call cap to skip: the only limit on calls is the
  call length, which still ends an emergency call. `POST /api/call` is
  unchanged.
- With N > 0, a call a run started (override or a normal first-press call)
  is protected from the rest of the run: presses on any contact button that
  keep coming within the gap are ignored while it lasts (and for 1 s after
  the request, while the SIP task leaves IDLE), instead of hanging up. The
  first press after a longer pause hangs up as before. With the override off
  a quick second press still hangs up, as in every release before 0.7.3.
- Debounce is unchanged (30 ms stable, 5 ms poll): a tap needs about 30 ms
  down and 30 ms up, so up to about 15 taps a second are counted.
- The log line `BUTTON n: EMERGENCY override after N quick presses
  (bedtime | outside their hours)` and `/api/status` `settings.emergency_last`
  (RAM only) record it. No email: the SMTP path only exists when secret
  messages are set up and has no plain notification flow. An idea for later:
  a text email to the parent through the secret send task.

### Secret messages

`src/secret.c` (steps, recorder hand-off, queue, send task), `src/smtp.c`
(the SMTP client), `src/mime.c` (the message), `src/wav.c` (header and level
boost). The handset streams run whenever it is plugged in (`usb_audio.c`
opens and starts both at enumeration), so a secret needs no SIP call: the
button task plays the start prompt, then `app_mode_get()` reports
`MODE_BEEP` (one 880 Hz beep, `APP_SECRET_BEEP_MS`) and then `MODE_SECRET`,
in which the audio task hands every mic block to the recorder and keeps the
earpiece silent. The recorder low-passes and decimates the mono mic
(48 kHz, 3x, the same Blackman windowed-sinc FIR as the telephone path,
97 taps, corner 6.8 kHz: -0.3 dB at 6 kHz, -24 dB at 7.5 kHz, -56 dB at
8 kHz, below one LSB from 9 kHz on) into 16 kHz mono 16-bit PCM in a PSRAM
buffer taken when the secret starts, sized for the longest allowed secret
(32 KB per second: 1.9 MB at 60 s, 3.75 MB at 120 s) and freed once it has
been sent or given up. Recording starts 150 ms after the beep so the beep
is not in it. The buffer is owned by the button task or the audio task by a
small atomic hand-off (`REC_ON` / `REC_STOP` / `REC_DONE`), so neither side
ever copies it. A handset unplugged mid-secret throws the recording away.

Before sending, the level is raised so the loudest sample sits at about
-3 dBFS, by at most 4x (12 dB): whispered secrets come out audible, loud
ones are left alone. The email is one multipart/mixed message: a short text
part and the WAV, both base64, the subject and any non-ASCII name as RFC 2047
encoded words. The attachment is base64 encoded from the PSRAM buffer about
5 KB at a time straight into the TLS connection, so there is never a second
copy (a 60 s secret is a 2.6 MB email). SMTP: TLS from the first byte (465)
or STARTTLS (587, refused if the server does not offer it, so the password
never goes out in the clear), server certificate checked against the ESP-IDF
certificate bundle, AUTH PLAIN or LOGIN, `APP_SECRET_SMTP_TIMEOUT_MS` on
every step, dot-stuffing on the data. The send task (`APP_SECRET_STACK`,
12 KB of internal RAM for the TLS handshake; the mbedtls buffers are in
PSRAM) waits for WiFi and for any call to end, logs how long each send took
and how much of its stack is left, and retries as described in Setup.
Permanent failures (unknown server name, certificate, login refused,
recipient refused) give up at once; settings saved on the page make a
waiting secret try again right away. A host-side test of the resampler
response, the base64 / MIME writer (parsed back with Python's `email`
package, attachment byte-identical) and the WAV header was run during
development; the SMTP client itself is tested only on the phone.

### Privacy

The phone talks to the parent's own Twilio account (`api.twilio.com`,
`serverless.twilio.com`, `serverless-upload.twilio.com`, `iam.twilio.com`, the SIP domain and
Twilio media servers), to NTP (`pool.ntp.org`, `time.google.com`) for the
clock, and, only if secret messages are set up, to the parent's own mail
server (`smtp.gmail.com` or whatever the card says) with the parent's own
login. Nothing else. A secret's recording lives only in RAM until it has been
sent.

Progress shows as plain-language steps on the page; failures show Twilio's
message plus a hint.

## Buttons

| State | Action | Result |
|---|---|---|
| on hook (a hook switch is saved) | any contact button | ignored, including emergency presses and secrets |
| off hook, or no hook saved | short press button i | call contact i (needs WiFi and Twilio setup). With a hook, lift first |
| ringing (someone calling this phone), no hook | press any button | answer. It does not hang up |
| ringing, hook saved, handset was down | lift the handset | answer. A handset that was already up does not answer by itself: the earpiece rings, and a button answers. Putting it down declines the ring |
| in a call, hook saved | hang up (the on-hook edge) | end the call |
| idle | short press, bedtime, slot empty or contact outside their hours | spoken prompt, then busy tone for 2.5 s, no call |
| idle | short press while a prompt plays, or within 3 s (`APP_PRESS_COOLDOWN_MS`) after a call ended or failed | ignored (button mashing) |
| idle | more presses of a button within 1.5 s of each other after it said why it cannot call | ignored, no prompt again (counted for emergency calls) |
| idle | emergency calls on: the same button pressed the set number of times, each within 1.5 s of the last, person asleep or outside their hours | four rising notes twice, then the call (any prompt or busy tone stops) |
| calling / ringing / in call, emergency calls on | more presses within 1.5 s of each other, right after the button started this call | ignored (pause, then press, to hang up) |
| calling / outbound ringing / in call | press any button | hang up (CANCEL before answer, BYE after); the 3 s cooldown then starts |
| in call | call reaches the call length limit (setup page, default 30 min) | BYE, then "Time's up!", then silence |
| idle | "long press" button: press and release within 1.5 s (`APP_SECRET_HOLD_MS`) | call, on the release |
| idle | "long press" button: hold 1.5 s | start a secret for that contact (the release then does nothing) |
| idle | "secret button only": press | start a secret |
| idle | secret press: bedtime (unless allowed), no WiFi, email not set up, over the hourly limit, a secret still waiting to be sent, no handset | "It's sleep time", "The phone isn't connected" or "This phone isn't ready yet" with the busy tone; the others only the busy tone |
| recording a secret | press the same button | stop; under 2 s it is thrown away, otherwise "Shh! Your secret is on its way." and the 3 s cooldown |
| recording a secret | press another button | ignored |

A contact button acts once, on the press edge (it does not wait for the
release). Holding it does nothing more and never repeats: the next action
needs a release and a new press. The one exception is a button set to "long
press" secrets: it calls on the release, since only then is it known that it
was not a hold. Contact buttons cannot change test modes or
reset the phone; those are on the board's BOOT button, out of a child's
reach:

| State | BOOT button (GPIO 0) | Result |
|---|---|---|
| idle | short press (released before 1.5 s) | cycle test modes: idle -> A -> B -> C -> D -> idle. A test mode returns to idle after 3 minutes |
| any | hold 1.5 s to 10 s, then let go | nothing (the status LED blinks amber from 1.5 s on as a warning) |
| any | hold 10 s | factory reset: stop any call, erase the `kidphone` NVS namespace and the WiFi driver's copy, then reboot into setup once BOOT is released (or after 30 s if it stays held), so the strapping pin is high at the reset |

The setup page can do the same factory reset (`POST /api/factory_reset`,
**Advanced** on the page, type `RESET`).

The onboard RGB light is the phone's status (table above). Each contact light
is on while that person can be called, off when the slot is empty or they are
outside their hours, and blinks while they are being called. With no call up,
the same lights show the connection: a quick blink of every light when Wi-Fi
is down, a slow blink when Wi-Fi is up but Twilio is not signed in, and the
usual pattern when signed in, with the handset up or down. The table is
under Updating your phone.

What the earpiece plays:

- idle, any state (ready, no WiFi, not set up): silence (exact digital
  zeros). With `APP_IDLE_DIAL_TONE 1` instead: no WiFi = slow quiet beep
  (480 Hz, 250 ms every 3 s), Twilio not set up = US reorder (480 + 620 Hz,
  250 ms on/off), ready = US dial tone (mode C)
- a press that cannot call: the spoken prompt for it, then (bedtime, empty
  slot or outside their hours) US busy for 2.5 s, then silence
- emergency override reached: C5 E5 G5 C6 at 150 ms each, a 150 ms rest,
  the same four again (1.35 s), then the call as usual
- after a failed call (4xx/5xx/6xx, no response, DNS, not set up), or a call
  Twilio answered and hung up within 5 s: the spoken prompt for it (table in
  Setup), then US busy, 480 + 620 Hz, 500 ms on/off, for 5 s, then silence
- after the call length limit or a 90 s ring timeout: the spoken prompt, then
  silence
- calling: nothing until the first provisional response
- ringing: local US ringback (440 + 480 Hz, 2 s on / 4 s off), unless early
  media arrives (a 183 with SDP), in which case the remote audio plays
  instead. Twilio sends a plain 180 with no media, so the ringback is local.
- in call: the remote party; your voice goes out through the mic
- after the call ends (either side): silence

Tones start at phase zero and every start, stop and cadence edge ramps over
5 ms (`APP_TONE_RAMP_MS`); switching away from a tone plays one more 10 ms
block fading to zero first. The prompt clips carry their own 5 ms fades. So
going between silence, prompts and the busy tone does not click.

Placing a call resets any test mode, so the phone always comes back to its
normal idle sound (silence).

### Test modes (BOOT short press, idle only)

Bench checks for the handset audio path (USB audio, the codec chain). The
normal idle sound does not change: without a BOOT press the phone is silent
at idle as above. Mode C is the only way to hear the dial tone by default.


| Mode | What it does | What you should hear |
|---|---|---|
| A | Wideband loopback: mic straight to earpiece | Your own voice, full bandwidth, small delay. |
| B | Telephone loopback: mic, low-pass, decimate to 8 kHz, G.711 mu-law encode and decode, interpolate back up | Your voice, narrow and "phone-like". This is the exact codec chain a call uses. |
| C | US dial tone, 350 Hz + 440 Hz | A steady, slightly beating hum. |
| D | Silence | Nothing (noise floor check). |

### Spoken prompts

The phone speaks nine short sentences (table in Setup), in English, Catalan
or Spanish (NVS `lang`, the setup page's **Voice language** card). They are
made offline by `scripts/gen_prompts.py` and committed as raw 16 kHz mono
16-bit little-endian PCM in `src/prompts/`: `<name>.pcm` English,
`<name>_ca.pcm` Catalan, `<name>_es.pcm` Spanish (about 1 MB per language,
embedded with `EMBED_FILES` in `src/CMakeLists.txt` and
`board_build.embed_files` in `platformio.ini`; the two lists must match). The
names stay flat so every embedded symbol is unique
(`_binary_time_up_ca_pcm_start`). `prompts.c` keeps one clip table per
language; `prompt_set_lang()` (at boot from NVS, and on every save) picks the
table, and the audio task looks the clip up when a prompt starts, so one that
is playing finishes in its own language. The phone never synthesizes
speech and never fetches audio. The audio task plays a prompt through its own
FIR interpolator (16 kHz to the earpiece rate, 3x for the 48 kHz handset,
copied to both channels), one 10 ms block per pass like every other mode, so
it cannot stall or underrun the earpiece. A prompt starting a call is
dropped; a handset whose rate is not a multiple of 16 kHz gets tones only.

Voices (each pinned to a revision and sha256 in the script, and each
trained from scratch on openly licensed recordings, so the generated clips
can be redistributed with this repo):

| Language | Voice | Training data | Clip license |
|---|---|---|---|
| English | [Piper](https://github.com/rhasspy/piper) `en_US-ljspeech-high` | LJ Speech, public domain | public domain |
| Spanish | Piper `es_ES-carlfm-x_low` | [carlfm01 Spanish speech](https://github.com/carlfm01/my-speech-datasets), public domain | public domain |
| Catalan | [Matxa-TTS v2 central Catalan](https://huggingface.co/BSC-LT/matxa-tts-v2-ca-central-graphemes) (GPL-3.0) with the WaveNext vocoder (Apache-2.0), speaker "ona" | Catalan Common Voice (CC0), then Festcat (CC BY-SA 3.0 ES) and OpenSLR 69 (CC BY-SA 4.0) | CC BY-SA 3.0 ES |

The Catalan clips (`src/prompts/*_ca.pcm`, `twilio/no_answer_ca.wav`) use
the Festcat voice "Ona" and are licensed CC BY-SA 3.0 ES, not Apache-2.0:
voice from the Festcat corpus, Universitat Politecnica de Catalunya
(https://festcat.talp.cat); speech model Matxa-TTS by the Barcelona
Supercomputing Center, Projecte Aina and ILENIA. Reuse them under the same
license, with that credit.

Why these voices: the higher-quality Piper Catalan and Spanish voices are
fine-tuned from `lessac` (Blizzard research license), and the Aina
multi-accent Catalan voices (LaFrescat) and the alVoCat vocoder are
non-commercial only. Do not switch to a voice fine-tuned from `lessac` or
trained on non-commercial data without checking its model card first. The
Catalan model has no number or abbreviation expansion: spell those out in
the phrases.

Levels: active speech at about -23 dBFS RMS with peaks held at or below
-7 dBFS, a little under the dial tone (-20 dBFS RMS, -14 dBFS peak) and
about level with the status tones. The earpiece runs at 100 % volume against
a child's ear, so keep it there. Speech is slowed a little (length scale
1.2 English, 1.15 Spanish, 1.1 Catalan) and high-passed at 120 Hz for the small earpiece.

To change a sentence, edit its language's `prompts` in `LANGS` in the script
and run it with only the clips that changed (TTS output varies slightly between runs, so the others
would change too; listen to the result):

```
python3.12 -m venv ~/.venv-piper && ~/.venv-piper/bin/pip install piper-tts
~/.venv-piper/bin/python scripts/gen_prompts.py no_answer   # needs ffmpeg on PATH; no names = all
~/.venv-piper/bin/python scripts/gen_prompts.py --lang ca secret_start
```

Another language: add its clips with `scripts/gen_prompts.py`, a
`PROMPT_LANG_*` value (append, the number is stored in NVS), a table row in
`prompts.c`, the files to both embed lists, an entry in `LANGS` in
`twilio/voice.js` and `k_assets` in `twilio_provision.c`, an option on the
setup page, and a bump of `APP_TW_PROGRAM_VERSION`. Each language costs about
1 MB of the 8 MB app partition, so about three more fit.

`no_answer` also writes `twilio/no_answer.wav` (and `no_answer_ca.wav`,
`no_answer_es.wav` for the other languages), the same mastered clip as
8 kHz mono mu-law WAV (the call's codec, so Twilio does not transcode it),
which Twilio plays on the call when nobody picks up. Call audio reaches the
earpiece with no extra gain, so it is as loud as the phone's own copy.
Changing it (or `twilio/voice.js`) needs a bump of `APP_TW_PROGRAM_VERSION`
so set-up phones ask for **Run setup again**.

## Call flow

```
idle --press--> CALLING   DNS lookup of SIP_DOMAIN, INVITE (no auth)
                          <- 407 Proxy Authentication Required (or 401)
                          -> ACK, then INVITE again with Proxy-Authorization
                          <- 100 Trying
                RINGING   <- 180 Ringing or 183 Session Progress (SDP: start RTP, play ringback)
                IN_CALL   <- 200 OK (SDP) -> ACK, two-way audio
--press/hook--> ENDING    -> BYE (or CANCEL before the answer) <- 200 OK
                IDLE      silent again

idle <--REGISTER--        every 10 min (refresh at half of Expires, 600 s),
                          digest like a call. Contact uses the public
                          address learned from the last response. A CRLF
                          keepalive every 20 s keeps the binding. Outbound
                          calls still work if registration fails.

idle <--INVITE-- INCOMING someone Twilio let through. 100, then 180 (no SDP).
                          lift / button -> 200 with SDP, then ACK
                          hang up or 90 s -> 480; their CANCEL -> 200 + 487
```

A button number is either E.164 or `kidphone-` plus 6 hex digits (another
phone on this account). The phone refuses to call its own name. An inbound
INVITE is accepted only when the caller matches a contact: `X-Kidphone-From`
first (phone-to-phone and PSTN inbound, so the flashing button is the real
caller and not the shared Twilio number), then `P-Asserted-Identity`, then
`From`. No match is 403, with no ring and no prompt.

Also handled: remote BYE (200 OK, back to idle), OPTIONS (200 OK), in-dialog
re-INVITE (200 OK with our SDP), 4xx/5xx/6xx finals (ACK, log, back to idle),
INVITE retransmission per Timer A (500 ms doubling, gives up after 32 s),
BYE/CANCEL retransmission (capped at 4 s, 32 s total), CANCEL deferred until
the first provisional response, a 200 that crosses our CANCEL (ACK then BYE),
digest auth with qop=auth or without qop, a 90 s no-answer timeout (outbound
and inbound).

### NAT

Outbound calls do not depend on registration. The first INVITE of a call
carries the LAN address. Twilio's 407 echoes the top Via with `received=`
(public IP) and `rport=` (public port of the SIP socket); the retried INVITE
uses that public IP:port in Contact and the public IP in the SDP `c=` line.
The SDP `m=` line keeps the local RTP port (10000). RTP is symmetric: one
socket sends and receives. On a call this phone places, sending starts as
soon as a 183 or 200 with SDP arrives so the NAT pinhole opens. On a call
this phone receives, the offer is remembered and sending starts only after
the ACK (a spoofed INVITE never sees the To-tag that ACK has to carry).
Media is accepted from the SDP address, and the port may change. It is also
accepted from another address in Twilio's published media range
`168.86.128.0/18` when the offer itself is in that range, because Twilio
often sends from a sibling of the address in the SDP. A packet from any
other address is dropped, and a packet that arrives before the offer does
not choose where this phone sends. During a call a CRLF keepalive goes to
the SIP peer every 20 s so the remote BYE still gets through the NAT.

Registration uses the same socket. A REGISTER response updates only the
address the next REGISTER publishes (`s_nat_*`). It does not change the
public address of a call already up (`s_pub_*`); that still comes from the
outbound INVITE's own response, and an outbound call still starts from the
LAN address. REGISTER refresh and the registrar CRLF keepalive keep running
during a call, without a fresh DNS lookup. That path, and two-way audio on
an inbound call, still needs a real handset to confirm (see Known issues).

### Twilio side

- Account with an approved Primary Customer Profile (Trust Hub KYC), which is
  required before Twilio will sell a phone number. One US number as caller ID
  (about $1.15/month). Vietnam (or wherever the family is) must be enabled in
  Voice geographic permissions.
- A SIP Domain (`SIP_DOMAIN`) with a credential list containing one
  `kidphone-<6 hex>` user per phone, used for **voice call authentication
  and for SIP registration** (registration itself is free). Both households
  share this one account: Twilio will not dial a SIP domain on a different
  account (error 32214).
- The domain's voice URL, and each voice number's voice URL, point at one
  Twilio Function, source in `twilio/voice.js`. Three kinds of call land
  there:
  - The phone INVITEs `sip:+E164@<domain>`. The domain's credential list
    already digest-authenticated the INVITE (there is no IP ACL). Twilio
    does not pass that username as `SipUsername`. The Function dials when
    the user in the angle-bracket `From` URI is `kidphone-` plus 6 hex
    digits (or, if `SipUsername` is present, when that parameter is that
    same name) and the destination is on **this phone's** list
    (`A_<6 hex>` when that variable exists, even if empty; the shared
    `ALLOWED` union only when this phone has not published `A_<hex>` yet).
    Otherwise it says "Sorry, this phone can't call that number." and hangs
    up, and the Function log names the reason. A bare national number is
    not promoted to E.164. No `answerOnBridge` (see below).
  - The phone INVITEs `sip:kidphone-XXXXXX@<domain>`. Same identity and
    allow check, then `<Dial><Sip>` that user with `X-Kidphone-From` set to
    the authenticated SIP user (not a header the INVITE carried). No PSTN
    leg, and no `answerOnBridge`, so the calling phone's NAT path stays the
    one that already works.
  - Someone calls the Twilio number (`To` is not a `sip:` URI). Failed
    STIR/SHAKEN attestation is rejected. Passed A and Passed B are accepted.
    Passed C, no attestation, and a missing `StirVerstat` ring only when
    `STIR_ALLOW_C` is not `0` (the setup page leaves this on, because
    landlines often have no A/B mark). A phone whose `A_<hex>` variable is
    absent is not rung. `<Dial answerOnBridge="true">` rings the matching
    phones in `PHONES` (at most 10) with `X-Kidphone-From` set to that
    checked number. The PSTN leg is not answered, and should not be billed,
    until a phone sends 200 OK. Anyone else gets `<Reject>` and the phone
    never rings.
    `answerOnBridge` is only used here, where the phone is the callee. It is
    not used on a call the phone itself started: with it, Twilio sent early
    media and then a 200 OK, and behind a home NAT all audio stopped at the
    answer (2026-10-10).
  `CALLER_ID` is the Twilio number on calls the phone places. The `<Dial>`
  (30 s timeout) on those calls has the Function itself as its
  `action`, so Twilio asks it again when the dial ends, with
  `DialCallStatus`, while the phone's leg is still up:
  - `no-answer` or `busy` (declined): `<Play>` the public asset
    `https://<env domain>/no-answer.wav` (or `-ca` / `-es`, see the language
    header below; "They didn't answer the phone.",
    the phone's own Piper voice, 8 kHz mu-law WAV made by
    `scripts/gen_prompts.py`), `<Pause length="4">`, `<Hangup>`. The pause
    keeps the call past `APP_SHORT_CALL_MS` (5 s) so the phone does not add
    its "can't make calls" sentence; change both together. `canceled` (the
    phone hung up while ringing) gets the same answer, which Twilio ignores.
  - `failed` (Geo permissions, trial account, bad number): `<Hangup>` at
    once. The phone sees a call cut off within 5 s and says "The phone can't
    make calls right now. Ask a grown-up to check the phone."
  - `completed`: `<Hangup>`.
- Outbound and phone-to-phone dials do not set `answerOnBridge`. The phone
  plays its own ringback until media starts at the 200 OK. The PSTN-inbound
  dial does set it, as described above. Confirm on hardware that the
  answered inbound call still has audio both ways.
- `TEST_MODE=echo` makes the function answer the phone itself: it speaks,
  records 8 s, and plays the recording back. That tests both audio directions
  with no second phone. Set it back to `off` afterwards (environment variable
  changes need a redeploy).
- The phone sends `INVITE sip:<contact number>@<SIP domain>`, so the user
  part is the E.164 number. Every INVITE also carries
  `X-Kidphone-Lang: en|ca|es` (the prompt language, `APP_SIP_LANG_HEADER`).
  Twilio hands custom `X-` headers to the Function as
  `event['SipHeader_X-Kidphone-Lang']`; `voice.js` looks it up without
  regard to case and treats a missing or unknown value as English. The
  `<Dial>` action request does not repeat SIP headers, so the action URL
  carries the language on as `/voice?lang=ca` (Functions merge query
  parameters into `event`). The language picks the no-answer asset
  (`/no-answer-ca.wav`, `/no-answer-es.wav`) and the `<Say>` text and
  `language` (`ca-ES`, `es-ES`) of the fallback lines; echo test mode stays
  English. A call program older than 0.7.0 ignores the header (English).
- All of the above except buying the number, KYC and geo permissions is now
  done by the phone itself (see Twilio provisioning).

### What it costs

Prices below are Twilio's published US voice rates as of the August and
October 2026 pricing pages. Other countries differ; use the pricing page
for the number you bought. Nothing here adds a second vendor.

| | About |
|---|---|
| The Twilio number | about $1.15 a month, same as before |
| SIP registration | $0 |
| A call the phone places to a real phone number | the PSTN rate (US local about $0.0140/min) plus the SIP interface ($0.004/min) |
| Someone calling the Twilio number, once a child answers | inbound PSTN (US local about $0.0085/min) plus one SIP leg ($0.004/min), about $0.0125/min. Rejected callers are not answered |
| One kid phone calling another | two SIP legs, about $0.008/min, no PSTN |

A trial account still only completes calls to and from numbers verified in
the console.

## Reading the log

Good boot (abridged):

```
I main: kid_phone: button places a SIP call
I config: config: wifi set, twilio provisioned
I config: contact 0: ...1234, schedule off (always available)
I improv: Improv Serial ready on UART0
I setup: setup page: http://kidphone.local/ (port 80)
I wifi: scan: 9 access points, 1 of 2 saved networks in range ("Home" -48 dBm)
I wifi: connecting to "Home" ...
I rtp: media socket on UDP port 10000
I sip: SIP UA ready: UDP port 5062 (not 5060, so a SIP ALG on that port does not rewrite Via)
I usb_audio: ==== EARPIECE READY ====
I audio: engine: mic yes, earpiece yes, telephone path ready, wideband direct copy
I wifi: WIFI UP: ip 192.168.x.y, gw 192.168.x.1
I wifi: connected to "Home"
(no audio mode change: idle stays D, silence; with APP_IDLE_DIAL_TONE 1 it
 goes NOWIFI -> C, or SETUP if Twilio is not set up)
```

A call:

```
I main: BUTTON 0: call Grandma
I sip: calling ...1234 as kidphone-a1b2c3@<SIP_DOMAIN>
I sip: SIP server <SIP_DOMAIN> -> 54.x.x.x:5060, local 192.168.x.y:5062
I sip: CALL STATE IDLE -> CALLING (contact 0)
I sip: SIP >> INVITE sip:+1*******1234@<SIP_DOMAIN> SIP/2.0
I sip: SIP << SIP/2.0 407 Proxy Authentication Required
I sip: NAT: public address 1.2.3.4, SIP port 61234 (local 192.168.x.y:5062); used in Contact and SDP c=
I sip: SIP >> ACK ...
I sip: proxy challenge: realm "sip.twilio.com", qop auth
I sip: SIP >> INVITE ...              (Proxy-Authorization: <redacted>)
I sip: SIP << SIP/2.0 100 Trying
I sip: SIP << SIP/2.0 183 Session Progress
I sip: CALL STATE CALLING -> RINGING (183 session progress)
I sip: early media: remote media 168.86.x.x:1xxxx, PCMU
I rtp: first RTP packet out, ssrc ...
I rtp: first RTP packet in, ssrc ..., 160 byte payload
I sip: SIP << SIP/2.0 200 OK
I sip: dialog: remote target sip:..., 1 route(s)
I sip: CALL STATE RINGING -> IN_CALL (200 OK)
I rtp: rtp 5s: tx 250 pkts (err 0, audio overflow 0) | rx 250 pkts, lost 0, late 0, dup 0, other 0 | jb depth 3, underruns 0, overflow drops 0
I main: BUTTON 0: hang up (state IN_CALL)
I sip: CALL STATE IN_CALL -> ENDING (button)
I sip: SIP >> BYE ...
I sip: SIP << SIP/2.0 200 OK
I sip: CALL STATE ENDING -> IDLE (BYE accepted)
```

Every SIP message's first line is logged as `SIP >>` (sent) or `SIP <<`
(received). With `APP_SIP_LOG_FULL 1` in `app_config.h` (default 0) the full
message follows, indented; at 0 the full dumps are DEBUG only. Authorization header values are always redacted and the
destination number is masked. Retransmissions log one line with
`(retransmit)`.

RTP stats every 5 s during a call: `tx` should be about 250 (50 packets/s),
`rx` the same once media flows, `lost` / `late` near 0, `jb depth` around 3
(the prime level, 60 ms), `underruns` 0 in steady state.

Audio stats every 5 s (all states):

```
I audio: stats 5s: mode CALL | mic 48000Hz/2ch/16b earpiece 48000Hz/2ch/16b | in 240000 out 240000 frames | underruns 0 overruns 0 txfail 0 | mic peak 812 (-32.1 dBFS) | jitter buf 960
```

Failure signs:

- `wifi: could not connect to "X" (reason N, wrong password?)`: that saved
  network refused the password (or timed out); the next one is tried. The
  setup page shows the same under that network and in **Recent connection
  attempts**, no serial needed.
- `wifi: scan: ... 0 of N saved networks in range` then `no saved network
  could be joined, scanning again in 10 s`: none of the saved networks is
  here; it rescans after 10, 20, 40, then every 60 s, forever.
- `sip: ... WiFi lost during the call` / `network changed during the call`:
  the call was ended locally because its network went away.
- `BUTTON n: no WiFi yet, cannot call`: pressed before `WIFI UP`.
- `BUTTON n: not set up yet`: Twilio provisioning has not run.
- `BUTTON n: ... outside their available hours`: schedule says no (busy tone).
- `schedule: clock not synced yet`: NTP not reached; schedules are ignored
  until it is.
- `DNS lookup of ... failed`: WiFi up but no DNS/internet.
- `no response to INVITE (Timer B)`: nothing came back in 32 s (UDP 5062
  blocked, wrong domain).
- `authentication failed` / `403 after digest auth`: the login was rejected
  (run setup again, which sets a fresh password), or another credential list
  on the domain holds the same username.
- `call result: ...`: the same plain-language text the page shows.

What the page says after a failed call (raw SIP status in small text):

| Where it fails | Page message |
|---|---|
| 403 to the INVITE that carried Proxy-Authorization, or 401/407 twice | Twilio rejected the phone's login. Run setup again. |
| 404 | Twilio did not find the phone's setup (SIP domain). Run setup again. |
| 480 / 486 / 600 / 603 | No answer or busy. |
| answered, then Twilio's BYE within 5 s | Twilio could not reach this number. Check Geo permissions for that country, and on a trial account only verified numbers can be called. |
| DNS, no WiFi, no response | The phone could not reach Twilio. Check the WiFi and the internet connection. |

Geo permission and trial-account blocks happen inside the Function's Dial,
after the SIP leg is answered, which is why they show up as a short call.
(A grandparent who declines the call no longer reads the same: the Function then says "They didn't answer the phone." and keeps the call past 5 s.)
- RTP `rx 0 pkts` while IN_CALL: no media back (NAT/latching problem); check
  `NAT:` and `remote media` lines.
- Handset failures (`no handset connected`, `no usable format`, `stream start
  failed`) are as in stage 1; see the USB descriptor dump.

## Known issues and bring-up findings (2026-10-10)

- **DHCP (resolved):** on 2026-10-10 the bench Tenda router stopped answering
  DHCP DISCOVERs from the board entirely (lwIP DHCP debug showed DISCOVERs
  going out and no OFFER ever arriving, even with a different MAC). Power
  cycling the router fixed it with stock firmware settings. If a board
  associates but never gets an IP, restart the router first. The optional
  `WIFI_STATIC_IP` / `WIFI_STATIC_GW` override in `secrets.h` remains for
  debugging.
- The AB17X handset's configuration descriptor is larger than 256 bytes:
  `CONFIG_USB_HOST_CONTROL_TRANSFER_MAX_SIZE=1024` (in `sdkconfig.defaults`).
- Its earpiece isochronous OUT endpoint has MPS 384, which none of the IDF
  FIFO bias presets allow. `usb_audio.c` sets a custom split of the 200-line
  FIFO: RX 88 lines (mic), periodic TX 96 (earpiece), non-periodic TX 16.
- In idle modes the mic is not drained, so the audio stats show about 500
  mic overruns per 5 s. Harmless.
- **XMC D-series flash boot loop (fixed in 0.7.1, 2026-11-04):** some
  N16R8 clone boards carry XMC D-series flash (RDID vendor 0x46, SFDP
  manufacturer 0x20). The stock ESP-IDF 5.5.3 bootloader runs the XM25QHxxC
  startup flow on them, rejects the chip and reboots forever, so the board
  never reaches Improv WiFi (solid red + green lights). Serial shows
  `XMC flash startup fail` / `failed when running XMC startup flow, reboot!`.
  `scripts/patch_xmc_bootloader.py` (a `pre:` extra script in
  `platformio.ini`) patches the framework's `is_xmc_chip_strict()` in place
  with the ESP-IDF master check (0x46 = XMC, no startup flow needed) before
  every build; it is idempotent and fails the build if the source no longer
  matches. Do NOT set `CONFIG_BOOTLOADER_FLASH_XMC_SUPPORT=n` instead: that
  branch rejects every 0x20 chip and would break boards with older XMC
  flash. Drop the script once the bundled ESP-IDF carries the upstream fix
  (the script then reports "already accepts" and does nothing). Read a
  board's flash ID with esptool-js (espressif.github.io/esptool-js) or
  `esptool.py flash_id`.
- **Number changes failed with HTTP 409 (fixed in 0.7.2, 2026-11-05):**
  after the first setup, every change to a phone number failed with
  "Deploying the call program (HTTP 409, Twilio error 20409) Environment
  already has requested deployment", with the key and with the Auth Token
  alike (names, bedtime and call length were not affected). The numbers
  update set `ALLOWED` and then redeployed the build that was already live,
  which Twilio refuses. It now deploys a copy of the live build (see
  "Numbers-only update"). A phone set up before 0.7.2 asks for the Auth Token
  once at its first number change after the update, since its stored key may
  not create builds; that run stores a key with the new policy.
- Bring-up logging is off by default: `APP_SIP_LOG_FULL 0`, and the USB host
  debug tags plus the HPRT port probe are behind `APP_USB_DEBUG` (default 0).
- **An older phone that runs setup overwrites the call program.** Firmware
  0.7.x uploads its own `voice.js` and rewrites `CALLER_ID`. This version
  cannot stop that. Update the other phone first, then run setup here.
  Caller ID is remembered, so this phone's own setup does not pick a
  different number each time.
- **Incoming calls, the hook and the ringer need a real phone (0.8.0).**
  The firmware registers, filters callers and builds the TwiML, but these
  have not been heard on hardware yet: a REGISTER that Twilio accepts
  through a home NAT, an inbound INVITE that arrives, two-way audio after
  `answerOnBridge`, `X-Kidphone-From` lighting the right button (if Twilio
  strips that header the phone falls through to `From` and may decline the
  call), phone-to-phone audio both ways, NO and NC hook wiring, answering
  with a button when no hook is saved, and the I2S ring cadence. Outbound
  PSTN is the path that already worked and was left alone.

## Layout

```
src/main.c            app entry, button task (contact buttons: call / hang up / answer / secret long press or dedicated / press runs and the emergency override; hook switch; applies pin changes live; BOOT: test modes / factory reset), factory reset, effective audio mode
src/pins.c/.h         button and light pins: assignable list, defaults, 10-button preset, validation, GPIO setup
src/call_allow.c/.h   contact targets (E.164 or kidphone-name), inbound caller match, allowlist merge (host-testable)
src/ringer.c/.h       optional MAX98357A I2S ringer (the matched contact's tone)
src/ringtone.c/.h     built-in tones and WAV/MP3 decode (host-testable)
src/ring_mp3.c        minimp3 (public domain) decoder
src/ring_store.c/.h   uploaded sounds in the ringtones partition
src/contact_leds.c/.h one light per contact (available / off / blinking while called or recording a secret; connection pattern when idle)
src/health.c/.h       task watchdog, 30-minute offline restart, last-restart text, OTA confirm after Wi-Fi
src/ota_update.c/.h   setup-page firmware.bin upload into the inactive OTA slot
src/settings_backup.c/.h settings JSON export and import (passwords opt-in)
src/secret.c/.h       secret messages: recording steps, mic to PSRAM at 16 kHz, the one queued secret, send task with retries
src/smtp.c/.h         SMTP client (465 TLS or 587 STARTTLS, mbedtls + certificate bundle, AUTH PLAIN / LOGIN)
src/mime.c/.h         email writer: multipart, base64 streamed from the buffer, RFC 2047 headers (host-testable)
src/wav.c/.h          WAV header and the level boost (host-testable)
src/schedule.c/.h     SNTP, per-contact availability evaluation
src/tz_posix.c/.h     POSIX TZ rule math (no global TZ, host-testable)
src/config_store.c/.h runtime config in NVS (WiFi networks and migration, SIP account, contacts and schedules), secrets.h seeding
src/improv.c/.h       Improv Serial on UART0 (WiFi from the browser flasher)
src/setup_server.c/.h setup web page + JSON API, mDNS kidphone.local
src/setup_page.html   the setup page (embedded in flash)
src/log_buf.c/.h      last 24 KB of ESP_LOG, shown at /log (drops a line rather than blocking)
src/log_page.html     log viewer (embedded in flash)
src/hwtest.c/.h       button and light test, shown at /hwtest
src/hwtest_page.html  button and light test page (embedded in flash)
src/twilio_provision.c/.h Twilio self-provisioning task
src/status_led.c/.h   onboard WS2812 status light
src/wifi.c/.h         WiFi manager: up to 5 saved networks, strongest visible first, backoff, scan, Improv try
src/sip.c/.h          minimal SIP UA over UDP: REGISTER, inbound INVITE, outbound INVITE + digest auth, CANCEL, BYE, NAT handling, call state
src/rtp.c/.h          PCMU RTP sender/receiver tasks, jitter buffer, stream buffer to the audio task
src/usb_audio.c/.h    USB host + UAC driver: hot-plug, descriptor log, format choice, volume/mute
src/audio_engine.c/.h audio task (core 1): mic jitter ring, modes A-D and CALL, prompt playback, emergency tone, stats
src/prompts.c/.h      spoken prompt tables (one per language), language setting and play requests (clips embedded from src/prompts/)
src/prompts/*.pcm     the spoken prompts, 16 kHz mono s16le, made by scripts/gen_prompts.py (<name>.pcm English, <name>_ca.pcm, <name>_es.pcm)
src/app_config.h      all tunables (assignable and default button and LED GPIOs, block size, volumes, buffers, SIP/RTP ports and timers)
src/secrets.h         optional developer override (gitignored; template secrets.h.example)
twilio/voice.js       Twilio Function behind the SIP domain and the phone number (per-phone allowlist, phone-to-phone, inbound PSTN with answerOnBridge, echo test, no-answer sentence in the INVITE's language); embedded and uploaded by provisioning
twilio/no_answer*.wav "They didn't answer the phone." for Twilio's <Play> in English, Catalan (_ca) and Spanish (_es) (8 kHz mu-law, about 17 KB each, made by scripts/gen_prompts.py); embedded and uploaded as public assets
scripts/gen_prompts.py regenerates src/prompts/*.pcm (and twilio/no_answer.wav) with Piper TTS (offline, developer only); pass clip names to regenerate only those
web/                  browser flasher page + ESP Web Tools manifest (scripts/build_web_bin.sh, or install-new-phone.bat on Windows)
install-new-phone.bat/.ps1  Windows: build the browser image, open http://localhost:8000, or USB-flash a COM port
build-update.bat/.ps1       Windows: build firmware.bin into out/kid-phone-update-<version>.bin (keeps NVS)
scripts/win_common.ps1      shared helpers for those scripts (Windows PowerShell 5.1)
components/g711/      G.711 mu-law encode/decode (reusable, pure functions)
components/resampler/ integer-ratio FIR decimator/interpolator (reusable)
```

## Web installer

`web/` is a static one-click installer page built on ESP Web Tools
(`esp-web-tools@10.2.1`, loaded from unpkg; no other third-party requests).
`scripts/build_web_bin.sh` merges bootloader (0x0), partition table (0x8000),
otadata (only if `partitions.csv` has one) and the app (offset read from
`partitions.csv`, app0 at 0x20000) into `web/firmware/kid_phone.bin`, with
flash mode/freq/size read from `sdkconfig.esp32s3` (dio, 80m, 16MB), and
writes the version into `web/manifest.json`.

```sh
scripts/build_web_bin.sh                    # merge the existing build
scripts/build_web_bin.sh --build            # pio run first, then merge
scripts/build_web_bin.sh --version 0.4.0    # set the manifest version
```

On Windows, double-click `install-new-phone.bat`. It runs
`py -m platformio run`, then `py -m esptool` with the same offsets and
flash settings, and sets `web/manifest.json` from `APP_VERSION`.
`build-update.bat` only copies `firmware.bin` to
`out/kid-phone-update-<version>.bin` for **Update firmware**. See
Updating your phone.

Updating a phone from the browser always erases saved settings. The merged
image runs from offset 0 through the end of app0, and `esptool merge_bin`
fills the gap between the partition table and otadata (0x9000 to 0x10000,
`nvs` and `phy_init`) with 0xFF, whether or not the erase option is ticked.
WiFi comes back through Improv; Twilio, contacts, pins, bedtime, the hook,
the ringer and which ringtone was chosen are entered again on the setup
page. Uploaded sounds are past the end of this image. They remain if the
chip was not erased, and they are wiped when **Erase device** is ticked.
The browser image is not an OTA update. To keep settings, use **Update
firmware** on the setup page (the PlatformIO `firmware.bin`) or
`pio run -t upload` (see Updating your phone). The parent-facing steps
are in that section. The
0.7.0 image is about twice the size of 0.6.0's (about 4.7 MB), so the
browser install takes longer.

`web/firmware/*.bin` is gitignored on purpose: the image contains whatever
`src/secrets.h` held at build time (WiFi and SIP credentials). Only publish
an image built with empty secrets, where WiFi comes from Improv Serial and
Twilio from the phone's setup page. Deploy by uploading `web/` including the
`.bin`.

Local preview (Web Serial needs https or localhost):

```sh
python3 -m http.server -d web 8000
# then open http://localhost:8000 in Chrome or Edge
```
