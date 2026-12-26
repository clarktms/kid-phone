/*
 * Compile-time configuration for the kid_phone firmware.
 * Credentials, SIP account and contacts are runtime config in NVS
 * (config_store.c); src/secrets.h is only an optional developer override.
 */
#pragma once

/* Contact buttons and LEDs: button i calls contact i, its light (optional)
 * shows whether contact i can be called right now. The parent picks the pins
 * on the setup page (NVS "pins", see config_store.h and pins.h); a contact
 * without a light still calls, it just has no availability or bedtime light.
 *
 * Buttons: momentary switch between the GPIO and GND, internal pull-up.
 * LEDs: active high, GPIO -> 330 ohm -> LED -> GND (or an LED module with a
 * built-in resistor).
 *
 * Pins a parent may assign on the ESP32-S3 N16R8 DevKitC clone (YD-ESP32-S3),
 * every one broken out on the headers:
 *   1, 2, 4-18, 21, 38-42, 47 (24 pins)
 * Left out:
 *   0, 3, 45, 46   strapping pins (0 is also the BOOT button, APP_BOOT_GPIO)
 *   19, 20         native USB D-/D+, the USB host port for the handset
 *   22-25          do not exist on the ESP32-S3
 *   26-32          SPI flash
 *   33-37          octal PSRAM (N16R8)
 *   43, 44         UART0: console, flashing and Improv Serial
 *   48             onboard WS2812 status LED (APP_LED_GPIO)
 * 39-42 are the pad JTAG pins, but JTAG on this build goes over the USB
 * Serial/JTAG peripheral (eFuse default) and the native USB pins belong to the
 * USB host anyway, so nothing uses pad JTAG and they are plain GPIOs. 15/16
 * are the optional 32 kHz crystal pins, unused on the DevKitC. 38 drives the
 * RGB LED on some other DevKitC boards, but not on this one. Nothing else in
 * the firmware claims a GPIO. Order here is the order the page lists them.
 * CFG_MAX_CONTACTS matches the count, so every pin can be a button (with no
 * lights). */
#define APP_ASSIGNABLE_GPIOS    {1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 21, 38, 39, 40, 41, 42, 47}
#define APP_NUM_ASSIGNABLE      24
/* Pins used when NVS has no "pins" entry (every phone set up before 0.5.0,
 * and after a factory reset): four buttons on GPIO 4-7 with lights on 15-18.
 * They sit next to each other on the left header, so the buttons share one
 * run and the LEDs another. */
#define APP_DEFAULT_BUTTONS     4
#define APP_BUTTON_GPIOS        {4, 5, 6, 7}
#define APP_CONTACT_LED_GPIOS   {15, 16, 17, 18}
/* Optional 10-button case (Clark's printed case: buttons 0-9, each with a
 * light). Not the factory default — the setup page applies it. The DevKitC-1
 * left header (USB ports down) breaks out, top to bottom, 4 5 6 7 15 16 17
 * 18 8 9 10 11 12 13 14. The right header breaks out 1 2 42 41 40 39 38 47
 * 21. Buttons take the first ten left-header pins, lights the rest of the
 * left header plus five on the right, and the four pins that remain are the
 * hook switch and the MAX98357A ringer (BCLK, LRC, DIN). That is all 24
 * assignable pins, each used once; test/host_test.c checks it. */
#define APP_PRESET_10_BUTTONS   10
#define APP_PRESET_10_BUTTON_GPIOS {4, 5, 6, 7, 15, 16, 17, 18, 8, 9}
#define APP_PRESET_10_LED_GPIOS    {10, 11, 12, 13, 14, 38, 39, 40, 41, 42}
#define APP_PRESET_10_HOOK_GPIO    21
#define APP_PRESET_10_I2S_BCLK     1
#define APP_PRESET_10_I2S_WS       2
#define APP_PRESET_10_I2S_DOUT     47
#define APP_BUTTON_DEBOUNCE_MS  30
#define APP_BUTTON_POLL_MS      5
/* Contact buttons with secret messages off (the default) only call and hang
 * up: one action per press, on the press edge, never on a hold. A button set
 * to "long press" secrets calls on the release instead and starts a secret
 * once held APP_SECRET_HOLD_MS; a dedicated secret button records on a press
 * (main.c). The parent-only controls are on the board's BOOT
 * button instead (GPIO 0, active low, on-board pull-up). GPIO 0 is a
 * strapping pin: it is only read at runtime, never driven, and the reboot
 * after a factory reset waits for it to be released so the chip does not
 * come back up in download mode.
 *   short press (released before APP_BUTTON_LONG_MS), idle: cycle the audio
 *     test modes A-D. A test mode returns to idle after APP_TEST_MODE_MS
 *   hold APP_FACTORY_RESET_MS, any state: erase the NVS config (WiFi,
 *     Twilio, contacts) and reboot into setup; the status LED warns from
 *     APP_BUTTON_LONG_MS on, and releasing before the end cancels */
#define APP_BOOT_GPIO           0
#define APP_BUTTON_LONG_MS      1500
/* A BOOT short-press test mode returns to idle on its own. */
#define APP_TEST_MODE_MS        (3 * 60 * 1000)
#define APP_FACTORY_RESET_MS    10000
/* After the BOOT reset has erased the config, reboot anyway if the button is
 * still held this long (stuck switch). */
#define APP_BOOT_RELEASE_WAIT_MS 30000
/* Contact LED blink half-period while that contact is being called. */
#define APP_CONTACT_LED_BLINK_MS 300
/* Busy tone length when a button has no contact or the contact is outside
 * their available hours (no call is placed). */
#define APP_SHORT_BUSY_MS       2500
/* Presses are ignored while a spoken prompt plays and for this long after a
 * call ends or fails, so mashing a button cannot place a burst of calls. */
#define APP_PRESS_COOLDOWN_MS   3000
/* Manual dial mode (setup page, off by default). Hold a trigger button this
 * long to enter. Distinct from APP_SECRET_HOLD_MS (1500) so a long-press
 * secret and a dial hold cannot share a slot. */
#define APP_MANUAL_DIAL_HOLD_MS 2000
/* Stutter dial tone while collecting digits: 350+440 Hz, on then a short gap. */
#define APP_MANUAL_DIAL_ON_MS   400
#define APP_MANUAL_DIAL_OFF_MS  120
/* Emergency override (NVS emerg_taps, setup page, off by default): the same
 * contact button pressed that many times in a row calls that person even at
 * bedtime or outside their available hours. A press counts toward the run if
 * it comes within APP_EMERGENCY_GAP_MS of the one before (a longer pause, or
 * another button, starts over). Counts the page accepts: off (0) or LO..HI.
 * When the run reaches the count the phone plays the emergency tone, then
 * calls: four rising notes (C5 E5 G5 C6, APP_EMERGENCY_NOTE_MS each), a
 * pause of one note, the four again. Nothing else on the phone sounds like
 * it. */
#define APP_EMERGENCY_GAP_MS    1500
#define APP_EMERGENCY_TAPS_LO   5
#define APP_EMERGENCY_TAPS_HI   50
#define APP_EMERGENCY_NOTE_MS   150
#define APP_EMERGENCY_TONE_MS   (9 * APP_EMERGENCY_NOTE_MS)
#define APP_EMERGENCY_AMPL      0.10f

/* Availability schedules: re-evaluated this often (and on config changes). */
#define APP_SCHED_EVAL_MS       1000
/* SNTP servers (the only non-Twilio hosts the phone talks to). Needs
 * CONFIG_LWIP_SNTP_MAX_SERVERS >= 2 in sdkconfig.defaults. */
#define APP_NTP_SERVER_1        "pool.ntp.org"
#define APP_NTP_SERVER_2        "time.google.com"

/* A call that Twilio answers and then hangs up within this long most likely
 * never reached the far end (geo permissions, trial account). twilio/voice.js
 * (NO_ANSWER_PAUSE_S) keeps its "didn't answer" ending longer than this:
 * change both together. */
#define APP_SHORT_CALL_MS       5000

/* Audio block size in milliseconds. Every pass of the audio task moves one
 * block. 10 ms is 80 samples at 8 kHz (half of a 20 ms PCMU RTP frame). */
#define APP_BLOCK_MS            10

/* Earpiece volume (0..100, normalized by the driver to the device dB range). */
#define APP_SPK_VOLUME_PCT      100
/* Mic volume, only applied if the device exposes a mic volume control.
 * Percent of that handset's own range. On the LIXADA handset the range is
 * 0 to +32 dB. 80% is +25.6 dB and the idle noise sat at about -1.8 dBFS.
 * 20% is +6.4 dB and speech peaks landed around -30 to -37 dBFS. 35% is
 * +11.2 dB on that handset. There is no digital AGC: 0.9.8 chased every
 * spike to full scale and the cell heard that as garble. A fixed boost
 * (0, +3, +6, +9, or +12 dB, default +9 when nothing is saved) is
 * applied after a 300 Hz high-pass and does not change from sample to sample.
 * A saved choice, including +3, is left as it is.
 * A call log of "in 0" frames means the mic stream delivered no samples. */
#define APP_MIC_VOLUME_PCT      35

/* Idle earpiece sound when no hook switch is configured. 0 (default): the
 * earpiece is silent whenever the phone is idle, in every state (ready, no
 * WiFi, not set up), so a handset on the table does not play a tone all day.
 * Sound only follows a press: the spoken prompt, the short busy tone after a
 * failed call or refused press, ringback and the call itself, then silence
 * again. The contact lights show whether the phone can call. 1: the old idle
 * status tones (dial tone when ready, slow beep with no WiFi, reorder when
 * not set up).
 * With a hook switch saved, this flag is not used for the off-hook idle
 * sound: off-hook and ready plays the dial tone, on-hook is silence. */
#define APP_IDLE_DIAL_TONE      0

/* Tone start, stop and cadence edges ramp over this long (no clicks). */
#define APP_TONE_RAMP_MS        5

/* US dial tone: 350 Hz + 440 Hz, each tone at this linear amplitude
 * (fraction of full scale). 0.1 each is about -14 dBFS peak for the sum. */
#define APP_DIALTONE_AMPL       0.10f
/* Local ringback while the far end rings (US cadence). */
#define APP_RINGBACK_AMPL       0.10f
#define APP_RINGBACK_ON_MS      2000
#define APP_RINGBACK_OFF_MS     4000

/* Status tones (the handset is the phone's status display):
 *   WiFi up, not set up    "setup needed": US reorder, 480 + 620 Hz, 250/250 ms
 *   call failed            US busy, 480 + 620 Hz, 500/500 ms, for APP_BUSY_TONE_MS
 *   no WiFi                slow single beep, 480 Hz, 250 ms every 3 s (quiet,
 *                          so a parent can tell "dead" from "offline") */
#define APP_STATUS_TONE_AMPL    0.08f
#define APP_REORDER_ON_MS       250
#define APP_REORDER_OFF_MS      250
#define APP_BUSY_ON_MS          500
#define APP_BUSY_OFF_MS         500
#define APP_BUSY_TONE_MS        5000
#define APP_NOWIFI_BEEP_HZ      480.0f
#define APP_NOWIFI_ON_MS        250
#define APP_NOWIFI_OFF_MS       2750

/* Telephone-band low-pass corner for the 126-tap polyphase decimator. */
#define APP_TEL_CUTOFF_HZ       3400.0f
/* Spoken prompts (16 kHz clips): low-pass corner of the interpolator to the
 * earpiece rate, under the clips' 8 kHz Nyquist limit. */
#define APP_PROMPT_CUTOFF_HZ    7000.0f

/* Driver ring buffers, in blocks of APP_BLOCK_MS. The TX ring depth sets most
 * of the output latency; the write call blocks when it is full, which is what
 * paces the audio task to the device clock. At 48 kHz stereo 16-bit a block
 * is 1920 bytes, so the RX ring (8 blocks) is 15360 bytes and malloc puts it
 * in PSRAM (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL is 8192). The TX ring stays
 * at 4 blocks so that latency stays about 40 ms; that allocation is internal.
 * Keep the RX ring above 8192 bytes or it moves back into internal RAM. */
#define APP_TX_RING_BLOCKS      4
#define APP_RX_RING_BLOCKS      8

/* Mic jitter buffer (between USB input and the output path), in blocks.
 * Loopback starts consuming once PRIME blocks are buffered; anything above
 * MAX is dropped (counted as an overrun) to keep latency bounded. */
#define APP_MIC_PRIME_BLOCKS    2
#define APP_MIC_MAX_BLOCKS      6

#define APP_STATS_PERIOD_MS     5000

/* ---------------------------------------------------------------------------
 * Stage 2: WiFi, SIP, RTP
 * ------------------------------------------------------------------------- */

/* WiFi connection policy (src/wifi.c). At boot and after every disconnect
 * the phone scans all channels, then tries the saved networks it can see,
 * strongest first. A round where none of them works is followed by a pause
 * that starts at BACKOFF_MIN and doubles up to BACKOFF_MAX, then a rescan,
 * forever. ATTEMPT_MS bounds one connect attempt (association, WPA handshake
 * and DHCP); SCAN_TIMEOUT_MS bounds one scan. */
#define APP_WIFI_BACKOFF_MIN_MS 10000
#define APP_WIFI_BACKOFF_MAX_MS 60000
#define APP_WIFI_ATTEMPT_MS     20000
#define APP_WIFI_SCAN_TIMEOUT_MS 10000

/* A call whose WiFi is gone this long, or that finds the phone on a new IP
 * address (another network), is ended locally: its SIP and media addresses
 * are dead. */
#define APP_SIP_NET_LOSS_MS     10000

/* SIP over UDP. One local socket, bound to this port, used for both send
 * and receive. The server is SIP_DOMAIN (secrets.h) on APP_SIP_SERVER_PORT. */
/* Not 5060. Many home-router SIP ALGs only rewrite UDP port 5060, and this
 * phone's router rewrites Via received= back to the LAN address while that
 * ALG is on. 5062 with ;rport still lets Twilio report the mapped port.
 * Twilio's registrar stays on APP_SIP_SERVER_PORT (5060). */
#define APP_SIP_LOCAL_PORT      5062
#define APP_SIP_SERVER_PORT     5060
#define APP_VERSION             "1.0.2"
#define APP_SIP_USER_AGENT      "kid_phone/" APP_VERSION
/* Saved Wi-Fi, and no call up, but disconnected this long: restart.
 * A phone with no saved network (first setup) is left alone. */
#define APP_OFFLINE_REBOOT_MS   (30 * 60 * 1000)
/* How long a REGISTER binding asks to live. Twilio allows 60..3600 s and
 * may answer with a shorter Expires; the phone refreshes at half of whatever
 * came back. A CRLF keepalive (APP_SIP_KEEPALIVE_MS) keeps the home NAT
 * mapping open between refreshes so an inbound INVITE can arrive. */
#define APP_SIP_REG_EXPIRES_S   600
/* Inbound ring gives up locally after this long if the caller never cancels
 * (Twilio's own <Dial> timeout is shorter). */
#define APP_SIP_IN_RING_MS      90000

/* RFC 3261 timers. T1 = first retransmit interval, doubling each time;
 * non-INVITE retransmits cap at T2; transactions give up after 64*T1. */
#define APP_SIP_T1_MS           500
#define APP_SIP_T2_MS           4000
#define APP_SIP_TIMEOUT_MS      (64 * APP_SIP_T1_MS)

/* Give up on a call nobody answers: CANCEL after this long. */
#define APP_SIP_RING_TIMEOUT_MS 90000

/* Longest call, in minutes: the phone sends BYE and says "Time's up". The
 * parent sets it on the setup page (NVS "max_call_min"); out-of-range
 * values are refused there and replaced by the default on load. */
#define APP_CALL_MAX_MIN_DEFAULT 30
#define APP_CALL_MAX_MIN_LO     1
#define APP_CALL_MAX_MIN_HI     120

/* Bedtime (parent sets it on the setup page, off by default): one nightly
 * window in the home time zone when the lights are off and a press says
 * "It's sleep time" instead of calling. These are the times the page offers
 * before the parent changes them. */
#define APP_BEDTIME_START_DEFAULT (19 * 60 + 30)
#define APP_BEDTIME_END_DEFAULT   (7 * 60)

/* During a call, send a CRLF keepalive to the SIP server this often so the
 * home NAT keeps the SIP mapping open for the remote BYE. */
#define APP_SIP_KEEPALIVE_MS    20000

/* 1: print every full SIP message at INFO (bring-up). 0 (default): full messages at
 * DEBUG only, first lines still at INFO. Authorization header values are
 * always redacted and the destination number is masked to its last 4 digits. */
#define APP_SIP_LOG_FULL        0

/* RTP: local port for the media socket (send and receive, symmetric RTP). */
#define APP_RTP_LOCAL_PORT      10000

/* Receive jitter buffer, in 20 ms PCMU frames. Playout starts once PRIME
 * frames are buffered, so a clean call stays about 60 ms. Each underrun
 * raises that target by one frame, up to PRIME_MAX, and a clean stretch
 * walks it back down. MAX is the burst headroom: a 150-300 ms Wi-Fi stall
 * delivers that many frames at once. After a burst the buffer skips a quiet
 * frame when it can, and a loud frame if none appears soon, so latency
 * drains without chopping speech on every skip. MAX must stay below
 * JB_SLOTS in rtp.c. */
#define APP_JB_PRIME_FRAMES     3
#define APP_JB_PRIME_MAX_FRAMES 6
#define APP_JB_PRIME_DECAY_FRAMES 600 /* 12 s of clean 20 ms frames */
#define APP_JB_MAX_FRAMES       16
#define APP_JB_PLC_MAX_FRAMES   2    /* conceal at most 40 ms, then silence */
#define APP_JB_CATCHUP_SLACK    2    /* drain once depth is above prime+slack */
#define APP_JB_CATCHUP_WAIT     12   /* drop a loud frame if no pause in ~240 ms */
#define APP_JB_QUIET_MEAN_ABS   400  /* mean |sample| below this is a pause */

/* If the audio task supplies nothing for this long during a call (no
 * handset), the RTP sender emits a silence frame so the NAT pinhole stays open. */
#define APP_RTP_TX_IDLE_MS      60

/* 1: USB host bring-up logging (HUB/ENUM/USBH debug tags, uac-host debug
 * during open, HPRT root port probe task). 0 for normal use. */
#define APP_USB_DEBUG           0

/* ---------------------------------------------------------------------------
 * Setup: Improv Serial, setup web page, Twilio provisioning, status LED
 * ------------------------------------------------------------------------- */

/* mDNS hostname: the setup page is at http://kidphone.local/ */
#define APP_HOSTNAME            "kidphone"
#define APP_DEVICE_NAME         "Kid Phone"
#define APP_FIRMWARE_NAME       "kid_phone"

/* Improv Serial runs on the console UART (the COM port), same baud as logs. */
#define APP_IMPROV_UART         0
#define APP_IMPROV_RX_BUF       1024
/* How long Improv waits for WiFi to come up after receiving credentials. */
#define APP_IMPROV_CONNECT_MS   20000

/* Setup web server (esp_http_server), port 80, LAN only (station interface).
 * The stack must stay at or under CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL so
 * xTaskCreate keeps it in internal RAM. The handlers call NVS and OTA. */
#define APP_HTTP_PORT           80
#define APP_HTTP_STACK          8192
/* Public firmware site. The phone fetches the update manifest and app image
 * over HTTPS with the certificate bundle (no leaf pinning, no secrets). */
#define APP_OTA_HOST            "kidphone.clarktms.com"
#define APP_OTA_FIRMWARE_BASE   "https://kidphone.clarktms.com/firmware/"
#define APP_OTA_MANIFEST_URL    "https://kidphone.clarktms.com/firmware/manifest-update.json"
/* TLS + OTA flash writes. Internal RAM: a flash write turns the cache off,
 * so this stack cannot live in PSRAM. Created on the first check or install. */
#define APP_OTA_STACK           16384
/* Largest request body: a full contact list (CFG_MAX_CONTACTS slots with
 * schedules and secret emails) is about 14 KB. */
#define APP_HTTP_MAX_BODY       20480

/* Twilio provisioning task. TLS + JSON parsing need a big stack. The stack
 * lives in PSRAM: NVS writes from that task run on the internal nvsio helper
 * (config_store), because a flash write turns the cache off. */
#define APP_PROV_STACK          16384
/* Internal-RAM helper that performs NVS writes for tasks whose stack is in
 * PSRAM. Same size as the HTTP server stack, which already saves contacts. */
#define APP_NVS_STACK           8192
#define APP_PROV_HTTP_TIMEOUT_MS 20000
/* Twilio requests that fail in transport, or get 429 / 5xx, are tried up to
 * this many times in all, waiting APP_PROV_RETRY_MS, 2x, 4x between tries
 * (creates only when they provably never reached Twilio, see
 * twilio_provision.c). */
#define APP_PROV_HTTP_TRIES     4
#define APP_PROV_RETRY_MS       1000
/* Largest Twilio API response accepted (list pages land in PSRAM). */
#define APP_PROV_MAX_RESP       (256 * 1024)
#define APP_PROV_BUILD_TIMEOUT_MS 120000
#define APP_PROV_BUILD_POLL_MS  3000
/* npm dependencies of the Twilio Function build. voice.js only uses the
 * Twilio global (twiml); the helper library is listed explicitly so the
 * build does not depend on Twilio's implicit defaults. */
#define APP_PROV_FN_DEPS        "[{\"name\":\"twilio\",\"version\":\"5.0.0\"}]"
/* Twilio resource names (rerunning setup finds and reuses these). */
#define APP_TW_NAME             "kid-phone"
/* SIP login of this phone: prefix + last 3 bytes of the WiFi STA MAC in hex
 * (kidphone-a1b2c3), so several phones can share one Twilio account. */
#define APP_TW_SIP_USER_PREFIX  "kidphone-"
/* Login name used by older firmware; provisioning deletes credentials whose
 * username starts with this from the kid-phone credential list. */
#define APP_TW_LEGACY_SIP_USER  "handset1"
#define APP_TW_ENV_NAME         "prod"
#define APP_TW_FN_NAME          "voice"
/* Serverless Asset with the "They didn't answer the phone." clip:
 * twilio/no_answer.wav as "no-answer", public at
 * https://<env domain>/no-answer.wav. voice.js plays that path when the
 * INVITE says English, and when the language header is missing. */
#define APP_TW_ASSET_NAME       "no-answer"
/* SIP header with the prompt language on every INVITE. This firmware sends
 * "en". voice.js treats a missing or unknown value as English and plays
 * /no-answer.wav. Twilio hands X- headers to the Function as
 * event["SipHeader_<name>"]; must match LANG_HEADER in twilio/voice.js. */
#define APP_SIP_LANG_HEADER     "X-Kidphone-Lang"
/* What a full setup installs in Twilio (voice.js and its assets). Bump it
 * whenever twilio/voice.js or an asset changes: a phone whose stored value
 * (NVS tw_prog, 0 = set up before this marker existed) is lower shows "Run
 * setup again" on the setup page. Numbers-only updates deploy a copy of the
 * build that is live and do not change it.
 *   2  (2026-10-18): Dial action, spoken "They didn't answer the phone."
 *   3  (2026-11-02, 0.7.0): no-answer clip and say() lines in the phone's
 *      language (X-Kidphone-Lang header, no-answer-ca / no-answer-es assets)
 *   4  (2026-11-06, 0.8.0): SIP registration, inbound PSTN to the phones that
 *      list the caller, phone-to-phone by SIP user (no PSTN hop)
 *   5  (2026-11-06, 0.8.1): digest username (SipUsername) authorizes the SIP
 *      leg, inbound fails closed without A_<hex>, STIR/SHAKEN check
 *   6  (2026-12-09, 0.9.5): SipUsername is optional. Twilio authenticates the
 *      INVITE but does not send that parameter, so the From user
 *      (kidphone-<hex>) authorizes the call when it is absent.
 *      0.9.6 does not change voice.js, so this stays 6.
 *   7  (2026-12-16, 0.9.16): M_<hex> is kid ("k") or grownup (gaa, gal, gla,
 *      gll). Grownup outgoing "any" skips the allowlist. A grownup phone is
 *      offered every inbound call so it can decline one that is not listed
 *      without ringing. Kid phones stay on A_<hex>.
 *   8  (2026-12-22, 0.9.21): outbound 911 is allowed for an authenticated
 *      phone. The phone itself still places that call only when 911 is
 *      turned on. Full phone is gaa.
 *      0.9.22 does not change voice.js, so this stays 8.
 *      0.9.23 does not change voice.js, so this stays 8.
 *      0.9.24 does not change voice.js, so this stays 8.
 *      1.0.1 does not change voice.js, so this stays 8. */
#define APP_TW_PROGRAM_VERSION  8
/* Header on a Twilio <Dial><Sip> that names the real caller (another kid
 * phone, or the PSTN number). The From Twilio shows the callee is often the
 * shared caller-id number, which would light the wrong button. Must match
 * FROM_HEADER in twilio/voice.js. */
#define APP_SIP_FROM_HEADER     "X-Kidphone-From"
/* Per-phone allowlist variable: "A_" plus the 6 hex digits of the SIP user
 * (A_a1b2c3). The shared ALLOWED variable is the union, for a phone that has
 * not published its own list yet. Must match voice.js. */
#define APP_TW_ALLOW_PREFIX     "A_"
/* Per-phone mode: "M_" plus the same 6 hex digits. "k" or one of the grownup
 * codes from call_policy_code(). Must match phoneMode in twilio/voice.js. */
#define APP_TW_MODE_PREFIX      "M_"
#define APP_TW_PHONES_VAR       "PHONES"
#define APP_TW_SIP_DOMAIN_VAR   "SIP_DOMAIN"
/* "0" refuses attestation C and missing attestation. Unset or "1" allows
 * them (landlines). Must match stirAllowC in twilio/voice.js. */
#define APP_TW_STIR_VAR         "STIR_ALLOW_C"
/* Twilio <Dial> rings at most this many SIP endpoints at once. */
#define APP_TW_MAX_PHONES       10

/* ---------------------------------------------------------------------------
 * Secret messages: a recording from the handset mic, emailed by the phone
 * itself over SMTP (secret.c, smtp.c)
 * ------------------------------------------------------------------------- */

/* During a connected call, holding any contact button this long toggles the
 * loudspeaker. A shorter press still hangs up, on the release. */
#define APP_SPEAKER_HOLD_MS     2000

/* Hold a "long press" button this long to start a secret (shorter = a call
 * on release). */
#define APP_SECRET_HOLD_MS      1500
/* The beep after "Tell your secret after the beep!", and the "time's up"
 * beep at the length limit. Recording starts APP_SECRET_BEEP_GAP_MS after
 * the beep, so the beep itself is not in it. */
#define APP_SECRET_BEEP_HZ      880.0f
#define APP_SECRET_BEEP_AMPL    0.10f
#define APP_SECRET_BEEP_MS      250
#define APP_SECRET_BEEP_GAP_MS  150
/* Recording format: mono 16-bit at this rate (the mic rate must be a whole
 * multiple of it: 48 kHz, 32 kHz or 16 kHz). Low-pass corner of the
 * decimator in front of it, under the 8 kHz Nyquist limit. */
#define APP_SECRET_RATE         16000
#define APP_SECRET_CUTOFF_HZ    6800.0f
/* Shorter recordings are thrown away (an accidental hold, a quick double
 * press): no email. */
#define APP_SECRET_MIN_MS       2000
/* Longest recording in seconds, set on the setup page (NVS sec_max_s). The
 * buffer for the whole length is taken from PSRAM when a secret starts:
 * 32 KB per second, 3.75 MB at the top of the range. */
#define APP_SECRET_MAX_S_DEFAULT 60
#define APP_SECRET_MAX_S_LO     10
#define APP_SECRET_MAX_S_HI     120
/* Secrets allowed in any 60 minutes (NVS sec_cap_hr); past it a press plays
 * the busy tone. */
#define APP_SECRET_CAP_DEFAULT  5
#define APP_SECRET_CAP_LO       1
#define APP_SECRET_CAP_HI       20
/* Gentle level boost before sending (wav.h): at most this much gain. */
#define APP_SECRET_MAX_GAIN     4.0f
/* Display name on the email when the page leaves it empty. */
#define APP_SECRET_FROM_DEFAULT "Kid Phone"
/* SMTP ports: implicit TLS (the default, as Gmail uses) and STARTTLS. */
#define APP_SMTP_PORT_TLS       465
#define APP_SMTP_PORT_STARTTLS  587
/* Each SMTP step (connect, every reply, every write) gives up after this. */
#define APP_SECRET_SMTP_TIMEOUT_MS 20000
/* Send task. The TLS handshake (certificate chain check, ECDHE) needs a
 * big stack; the mbedtls buffers themselves are in PSRAM
 * (CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC). */
#define APP_SECRET_STACK        12288
/* A secret that cannot be sent is tried again after RETRY_MIN, doubling up
 * to RETRY_MAX, for TRIES tries in all (time with no WiFi does not count).
 * Errors a retry cannot fix (login refused, recipient refused, no such
 * server) give up at once. */
#define APP_SECRET_RETRY_MIN_MS 15000
#define APP_SECRET_RETRY_MAX_MS (16 * 60 * 1000)
#define APP_SECRET_TRIES        8

/* Onboard WS2812 RGB LED (GPIO 48 on this DevKitC clone; some boards use 38). */
#define APP_LED_GPIO            48
/* Peak channel value, 0..255. Low: it is a bedroom object. */
#define APP_LED_BRIGHTNESS      24
