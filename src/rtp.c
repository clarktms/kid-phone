#include "rtp.h"

#include <errno.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "app_config.h"
#include "call_allow.h"
#include "rtp_plc.h"
#include "stun.h"

static const char *TAG = "rtp";

#define PT_PCMU         0
#define ULAW_SILENCE    0xFF
#define JB_SLOTS        32   /* power of two, > APP_JB_MAX_FRAMES */
#define TX_SB_BYTES     (RTP_FRAME_BYTES * 4)
#define RTP_TOS_EF      0xB8 /* DSCP EF, Wi-Fi WMM voice queue */

_Static_assert(APP_JB_MAX_FRAMES < JB_SLOTS, "APP_JB_MAX_FRAMES must be < JB_SLOTS");
_Static_assert((JB_SLOTS & (JB_SLOTS - 1)) == 0, "JB_SLOTS must be a power of two");
_Static_assert(APP_JB_PRIME_FRAMES >= 1 && APP_JB_PRIME_FRAMES <= APP_JB_PRIME_MAX_FRAMES, "bad jitter buffer prime");
_Static_assert(APP_JB_PRIME_MAX_FRAMES <= APP_JB_MAX_FRAMES, "prime max exceeds jitter buffer");
_Static_assert(APP_JB_MAX_FRAMES >= 15, "jitter buffer must hold a 300 ms burst");
_Static_assert(RTP_FRAME_BYTES == RTP_PLC_FRAME, "PLC frame size must match RTP");

static int s_sock = -1;
static StreamBufferHandle_t s_tx_sb;

/* Public mapping of this socket, learned by a STUN binding request. The
 * receiver task writes it; the SIP task reads it for the SDP c=/m= lines. */
static portMUX_TYPE s_nat_mux = portMUX_INITIALIZER_UNLOCKED;
static struct sockaddr_in s_stun_srv;
static bool s_stun_srv_set;
static uint8_t s_stun_txid[12];
static bool s_stun_txid_set;
static char s_nat_ip[16];
static uint16_t s_nat_port;
static bool s_nat_set;

/* Session state, written by the SIP task, read by the RTP tasks. */
static _Atomic bool s_active;      /* accept rx, drain tx */
static _Atomic bool s_tx_enabled;  /* remote known, send */
static _Atomic bool s_rx_seen;     /* a PCMU packet arrived this session */
static portMUX_TYPE s_remote_mux = portMUX_INITIALIZER_UNLOCKED;
static struct sockaddr_in s_remote; /* where tx goes */
static uint32_t s_offer_addr;        /* SDP address, network order; 0 until set */

/* TX header state, only touched by the sender task after session begin. */
static _Atomic uint32_t s_session_gen;
static uint16_t s_tx_seq;
static uint32_t s_tx_ts, s_tx_ssrc;
static bool s_tx_first;

/* ---------------------------------------------------------------------------
 * Jitter buffer. Pushed by the receiver task (core 0), pulled by the audio
 * task (core 1) in arbitrary chunk sizes. All fields under s_jb_mux.
 * ------------------------------------------------------------------------- */
typedef struct {
    uint8_t data[RTP_FRAME_BYTES];
    uint16_t seq;
    bool valid;
} jb_slot_t;

static portMUX_TYPE s_jb_mux = portMUX_INITIALIZER_UNLOCKED;
static struct {
    jb_slot_t slot[JB_SLOTS];
    bool have_base;     /* first packet seen, play_seq is meaningful */
    bool playing;       /* primed, consuming */
    uint16_t play_seq;  /* next frame to play */
    uint16_t max_seq;   /* highest sequence received */
    size_t offset;      /* bytes of the play_seq frame already pulled */
    uint32_t ssrc;
    /* stats, reset every period */
    uint32_t rx, late, dup, lost, underruns, dropped;
    rtp_prime_t prime;
    rtp_plc_t plc;
    rtp_catchup_t catchup;
    bool concealing;    /* emitting a faded repeat, not a queued frame */
    size_t conceal_off; /* bytes of the current concealed frame already pulled */
    bool dry_counted;   /* this dry spell already raised the prime target */
    bool loss_plc;      /* current missing frame is being concealed */
} J;

static void jb_reset_locked(void)
{
    for (int i = 0; i < JB_SLOTS; i++) {
        J.slot[i].valid = false;
    }
    J.have_base = false;
    J.playing = false;
    J.offset = 0;
    J.concealing = false;
    J.conceal_off = 0;
    J.dry_counted = false;
    J.loss_plc = false;
    rtp_prime_reset(&J.prime);
    rtp_plc_reset(&J.plc);
    rtp_catchup_reset(&J.catchup);
}

/* Frames buffered from play_seq up to the newest received (0 if none ahead). */
static int jb_depth_locked(void)
{
    if (!J.have_base) {
        return 0;
    }
    int d = (int16_t)(uint16_t)(J.max_seq - J.play_seq) + 1;
    return d < 0 ? 0 : d;
}

static void jb_rebase_locked(uint32_t ssrc, uint16_t seq)
{
    jb_reset_locked();
    J.have_base = true;
    J.ssrc = ssrc;
    J.play_seq = seq;
    J.max_seq = (uint16_t)(seq - 1); /* nothing received yet */
}

static void jb_push(uint32_t ssrc, uint16_t seq, const uint8_t *p, size_t n)
{
    taskENTER_CRITICAL(&s_jb_mux);
    if (!J.have_base || ssrc != J.ssrc) {
        jb_rebase_locked(ssrc, seq); /* first packet, or a new source */
    }
    int diff = (int16_t)(uint16_t)(seq - J.play_seq);
    if (diff >= JB_SLOTS * 4 || diff < -JB_SLOTS * 4) {
        jb_rebase_locked(ssrc, seq); /* big jump: sender restart or long outage */
        diff = 0;
    }
    if (diff < 0 || (diff == 0 && J.offset > 0)) {
        J.late++; /* its playout time has passed */
        taskEXIT_CRITICAL(&s_jb_mux);
        return;
    }
    if ((int16_t)(uint16_t)(seq - J.max_seq) > 0) {
        J.max_seq = seq;
    }
    /* Too deep: drop the oldest frames so latency stays bounded. Leave the
     * frame the audio task is in the middle of; the next pull finishes it. */
    while (jb_depth_locked() > APP_JB_MAX_FRAMES && J.offset == 0) {
        J.slot[J.play_seq % JB_SLOTS].valid = false;
        J.play_seq++;
        J.dropped++;
    }
    if ((int16_t)(uint16_t)(seq - J.play_seq) >= 0) {
        jb_slot_t *s = &J.slot[seq % JB_SLOTS];
        if (s->valid && s->seq == seq) {
            J.dup++;
        } else {
            size_t c = n < RTP_FRAME_BYTES ? n : RTP_FRAME_BYTES;
            memcpy(s->data, p, c);
            memset(s->data + c, ULAW_SILENCE, RTP_FRAME_BYTES - c);
            s->seq = seq;
            s->valid = true;
            J.rx++;
        }
    }
    taskEXIT_CRITICAL(&s_jb_mux);
}

void rtp_audio_rx_pull(uint8_t *out, size_t n)
{
    /* Fade spans are applied after the spinlock is released. A pull is one
     * 10 ms audio block or one adapter frame, so a handful of spans is enough. */
    struct {
        size_t out_i;
        size_t frame_i;
        int idx;
        size_t n;
    } fade[4];
    int nf = 0;
    uint8_t conceal_src[RTP_FRAME_BYTES];
    bool have_conceal_src = false;
    uint8_t *const out0 = out;
    size_t filled = 0;

    taskENTER_CRITICAL(&s_jb_mux);
    while (n > 0) {
        if (J.concealing) {
            size_t c = RTP_FRAME_BYTES - J.conceal_off;
            if (c > n) {
                c = n;
            }
            if (!have_conceal_src) {
                memcpy(conceal_src, J.plc.last, RTP_FRAME_BYTES);
                have_conceal_src = true;
            }
            memcpy(out, conceal_src + J.conceal_off, c);
            if (nf < 4) {
                fade[nf].out_i = filled;
                fade[nf].frame_i = J.conceal_off;
                fade[nf].idx = J.plc.conceal_n - 1;
                fade[nf].n = c;
                nf++;
            }
            out += c;
            n -= c;
            filled += c;
            J.conceal_off += c;
            if (J.conceal_off >= RTP_FRAME_BYTES) {
                J.concealing = false;
                J.conceal_off = 0;
            }
            continue;
        }
        if (!J.playing) {
            if (jb_depth_locked() >= J.prime.prime) {
                J.playing = true;
                J.dry_counted = false;
            } else {
                memset(out, ULAW_SILENCE, n);
                break;
            }
        }
        if (J.offset == 0 && jb_depth_locked() == 0) {
            /* Nothing ahead: conceal up to 40 ms, then re-prime. */
            if (!J.dry_counted) {
                J.underruns++;
                rtp_prime_on_underrun(&J.prime);
                J.dry_counted = true;
                rtp_catchup_reset(&J.catchup);
            }
            if (rtp_plc_begin_conceal(&J.plc)) {
                J.concealing = true;
                J.conceal_off = 0;
                continue;
            }
            J.playing = false;
            continue;
        }
        /* A burst leaves the buffer deep. Prefer skipping a pause; if speech
         * stays loud, still drop a frame so latency drains. */
        if (J.offset == 0) {
            jb_slot_t *next = &J.slot[J.play_seq % JB_SLOTS];
            bool have = next->valid && next->seq == J.play_seq;
            bool quiet = !have || rtp_frame_quiet(next->data, RTP_FRAME_BYTES);
            if (rtp_catchup_should_skip(&J.catchup, jb_depth_locked(), J.prime.prime, quiet)) {
                next->valid = false;
                J.play_seq++;
                continue;
            }
            J.loss_plc = !have && rtp_plc_begin_conceal(&J.plc);
        }
        jb_slot_t *s = &J.slot[J.play_seq % JB_SLOTS];
        bool ok = s->valid && s->seq == J.play_seq;
        size_t c = RTP_FRAME_BYTES - J.offset;
        if (c > n) {
            c = n;
        }
        if (ok) {
            memcpy(out, s->data + J.offset, c);
        } else if (J.loss_plc) {
            if (!have_conceal_src) {
                memcpy(conceal_src, J.plc.last, RTP_FRAME_BYTES);
                have_conceal_src = true;
            }
            memcpy(out, conceal_src + J.offset, c);
            if (nf < 4) {
                fade[nf].out_i = filled;
                fade[nf].frame_i = J.offset;
                fade[nf].idx = J.plc.conceal_n - 1;
                fade[nf].n = c;
                nf++;
            }
        } else {
            memset(out, ULAW_SILENCE, c);
        }
        out += c;
        n -= c;
        filled += c;
        J.offset += c;
        if (J.offset >= RTP_FRAME_BYTES) {
            if (ok) {
                rtp_plc_note_good(&J.plc, s->data);
                rtp_prime_on_good_frame(&J.prime);
                J.dry_counted = false;
            } else {
                J.lost++;
            }
            s->valid = false;
            J.play_seq++;
            J.offset = 0;
            J.loss_plc = false;
            /* A burst may have arrived while this frame was playing. */
            while (jb_depth_locked() > APP_JB_MAX_FRAMES) {
                J.slot[J.play_seq % JB_SLOTS].valid = false;
                J.play_seq++;
                J.dropped++;
            }
        }
    }
    taskEXIT_CRITICAL(&s_jb_mux);

    for (int i = 0; i < nf; i++) {
        rtp_plc_fade(conceal_src, fade[i].idx, fade[i].frame_i, out0 + fade[i].out_i, fade[i].n);
    }
}

/* ---------------------------------------------------------------------------
 * Audio TX side
 * ------------------------------------------------------------------------- */

static _Atomic uint32_t s_tx_overflow;

void rtp_audio_tx_push(const uint8_t *ulaw, size_t n)
{
    if (!s_tx_sb) {
        return;
    }
    if (xStreamBufferSend(s_tx_sb, ulaw, n, 0) < n) {
        atomic_fetch_add(&s_tx_overflow, 1);
    }
}

/* ---------------------------------------------------------------------------
 * Session control (SIP task)
 * ------------------------------------------------------------------------- */

static _Atomic uint32_t s_tx_pkts, s_tx_err;
static uint32_t s_rx_other;   /* non-PCMU or malformed, receiver task only */
static int64_t s_next_stats_us;

bool rtp_media_received(void)
{
    return atomic_load(&s_rx_seen);
}

uint16_t rtp_local_port(void)
{
    return APP_RTP_LOCAL_PORT;
}

void rtp_nat_set_server(const struct sockaddr_in *server)
{
    if (!server || server->sin_port == 0) {
        return;
    }
    taskENTER_CRITICAL(&s_nat_mux);
    s_stun_srv = *server;
    s_stun_srv_set = true;
    taskEXIT_CRITICAL(&s_nat_mux);
}

void rtp_nat_probe(void)
{
    if (s_sock < 0 || atomic_load(&s_tx_enabled)) {
        return;
    }
    struct sockaddr_in to;
    taskENTER_CRITICAL(&s_nat_mux);
    bool have = s_stun_srv_set;
    if (have) {
        to = s_stun_srv;
    }
    taskEXIT_CRITICAL(&s_nat_mux);
    if (!have) {
        return;
    }
    uint8_t pkt[20];
    uint8_t txid[12];
    size_t n = stun_binding_request(pkt, sizeof(pkt), txid);
    if (n == 0) {
        return;
    }
    taskENTER_CRITICAL(&s_nat_mux);
    memcpy(s_stun_txid, txid, sizeof(s_stun_txid));
    s_stun_txid_set = true;
    taskEXIT_CRITICAL(&s_nat_mux);
    sendto(s_sock, pkt, n, 0, (struct sockaddr *)&to, sizeof(to));
}

bool rtp_nat_endpoint(char *ip, size_t ip_len, uint16_t *port)
{
    if (!ip || !port || ip_len == 0) {
        return false;
    }
    bool ok = false;
    taskENTER_CRITICAL(&s_nat_mux);
    if (s_nat_set && s_nat_ip[0]) {
        strlcpy(ip, s_nat_ip, ip_len);
        *port = s_nat_port;
        ok = s_nat_port != 0;
    }
    taskEXIT_CRITICAL(&s_nat_mux);
    return ok;
}

void rtp_session_begin(void)
{
    /* The previous call's STUN mapping may have expired. The SIP task probes
     * again before it builds SDP. */
    taskENTER_CRITICAL(&s_nat_mux);
    s_nat_set = false;
    s_nat_ip[0] = '\0';
    s_nat_port = 0;
    s_stun_txid_set = false;
    taskEXIT_CRITICAL(&s_nat_mux);
    atomic_store(&s_tx_enabled, false);
    atomic_store(&s_rx_seen, false);
    taskENTER_CRITICAL(&s_remote_mux);
    memset(&s_remote, 0, sizeof(s_remote));
    s_offer_addr = 0;
    taskEXIT_CRITICAL(&s_remote_mux);
    taskENTER_CRITICAL(&s_jb_mux);
    jb_reset_locked();
    J.rx = J.late = J.dup = J.lost = J.underruns = J.dropped = 0;
    taskEXIT_CRITICAL(&s_jb_mux);
    atomic_store(&s_tx_pkts, 0);
    atomic_store(&s_tx_err, 0);
    atomic_store(&s_tx_overflow, 0);
    s_next_stats_us = esp_timer_get_time() + APP_STATS_PERIOD_MS * 1000LL;
    atomic_fetch_add(&s_session_gen, 1); /* sender picks new SSRC/seq/ts */
    atomic_store(&s_active, true);
}

void rtp_set_remote(const char *ip, uint16_t port)
{
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (inet_aton(ip, &a.sin_addr) == 0 || port == 0) {
        ESP_LOGW(TAG, "bad remote media address %s:%u, not sending", ip, port);
        return;
    }
    bool changed;
    taskENTER_CRITICAL(&s_remote_mux);
    s_offer_addr = a.sin_addr.s_addr;
    changed = s_remote.sin_addr.s_addr != a.sin_addr.s_addr || s_remote.sin_port != a.sin_port;
    if (changed) {
        s_remote = a;
    }
    taskEXIT_CRITICAL(&s_remote_mux);
    if (changed) {
        ESP_LOGI(TAG, "remote media %s:%u, sending from local port %u", ip, port, APP_RTP_LOCAL_PORT);
    }
    atomic_store(&s_tx_enabled, true);
}

static void log_stats(const char *what)
{
    uint32_t rx, late, dup, lost, und, drop;
    int depth;
    taskENTER_CRITICAL(&s_jb_mux);
    rx = J.rx; late = J.late; dup = J.dup; lost = J.lost; und = J.underruns; drop = J.dropped;
    depth = jb_depth_locked();
    J.rx = J.late = J.dup = J.lost = J.underruns = J.dropped = 0;
    taskEXIT_CRITICAL(&s_jb_mux);
    ESP_LOGI(TAG, "%s: tx %" PRIu32 " pkts (err %" PRIu32 ", audio overflow %" PRIu32 ") | rx %" PRIu32
             " pkts, lost %" PRIu32 ", late %" PRIu32 ", dup %" PRIu32 ", other %" PRIu32
             " | jb depth %d, underruns %" PRIu32 ", overflow drops %" PRIu32,
             what, atomic_exchange(&s_tx_pkts, 0), atomic_exchange(&s_tx_err, 0),
             atomic_exchange(&s_tx_overflow, 0), rx, lost, late, dup, s_rx_other, depth, und, drop);
    s_rx_other = 0;
}

void rtp_session_end(void)
{
    if (!atomic_exchange(&s_active, false)) {
        return;
    }
    atomic_store(&s_tx_enabled, false);
    log_stats("rtp final");
    taskENTER_CRITICAL(&s_jb_mux);
    jb_reset_locked();
    taskEXIT_CRITICAL(&s_jb_mux);
}

/* ---------------------------------------------------------------------------
 * Tasks
 * ------------------------------------------------------------------------- */

static void send_frame(const uint8_t *payload)
{
    struct sockaddr_in to;
    taskENTER_CRITICAL(&s_remote_mux);
    to = s_remote;
    taskEXIT_CRITICAL(&s_remote_mux);
    if (to.sin_port == 0) {
        return;
    }
    uint8_t pkt[12 + RTP_FRAME_BYTES];
    pkt[0] = 0x80;                                     /* V=2, no P/X/CC */
    pkt[1] = (s_tx_first ? 0x80 : 0x00) | PT_PCMU;     /* marker on the first packet */
    pkt[2] = s_tx_seq >> 8;
    pkt[3] = s_tx_seq & 0xff;
    pkt[4] = s_tx_ts >> 24;
    pkt[5] = (s_tx_ts >> 16) & 0xff;
    pkt[6] = (s_tx_ts >> 8) & 0xff;
    pkt[7] = s_tx_ts & 0xff;
    pkt[8] = s_tx_ssrc >> 24;
    pkt[9] = (s_tx_ssrc >> 16) & 0xff;
    pkt[10] = (s_tx_ssrc >> 8) & 0xff;
    pkt[11] = s_tx_ssrc & 0xff;
    memcpy(pkt + 12, payload, RTP_FRAME_BYTES);
    /* ENOMEM/ENOBUFS here is the Wi-Fi TX pool or a pbuf, and it comes in
     * bursts. Retry a couple of times; log errno once when a burst starts. */
    static uint32_t err_burst;
    static int err_no;
    int last_err = 0;
    bool sent = false;
    for (int attempt = 0; attempt < 3 && !sent; attempt++) {
        if (sendto(s_sock, pkt, sizeof(pkt), 0, (struct sockaddr *)&to, sizeof(to)) == (int)sizeof(pkt)) {
            sent = true;
            break;
        }
        last_err = errno;
        if (last_err != ENOMEM && last_err != ENOBUFS && last_err != EAGAIN && last_err != EWOULDBLOCK) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    if (sent) {
        atomic_fetch_add(&s_tx_pkts, 1);
        if (err_burst) {
            ESP_LOGW(TAG, "RTP sendto recovered after %" PRIu32 " errors (errno %d)", err_burst, err_no);
            err_burst = 0;
        }
    } else {
        atomic_fetch_add(&s_tx_err, 1);
        if (err_burst == 0) {
            ESP_LOGW(TAG, "RTP sendto failed: errno %d", last_err);
        }
        err_burst++;
        err_no = last_err;
    }
    s_tx_first = false;
    s_tx_seq++;
    s_tx_ts += RTP_FRAME_BYTES;
}

static void tx_task(void *arg)
{
    (void)arg;
    uint8_t frame[RTP_FRAME_BYTES];
    size_t fill = 0;
    uint32_t gen = 0;
    while (1) {
        size_t n = xStreamBufferReceive(s_tx_sb, frame + fill, RTP_FRAME_BYTES - fill,
                                        pdMS_TO_TICKS(APP_RTP_TX_IDLE_MS));
        fill += n;
        bool send_ok = atomic_load(&s_active) && atomic_load(&s_tx_enabled);
        if (fill < RTP_FRAME_BYTES) {
            if (n > 0 || !send_ok) {
                if (!atomic_load(&s_active)) {
                    fill = 0;
                }
                continue;
            }
            /* Audio task supplied nothing for a while: send silence. */
            memset(frame + fill, ULAW_SILENCE, RTP_FRAME_BYTES - fill);
        }
        fill = 0;
        if (!send_ok) {
            continue; /* drop: no session or no remote yet */
        }
        uint32_t g = atomic_load(&s_session_gen);
        if (g != gen) {
            gen = g;
            s_tx_seq = (uint16_t)esp_random();
            s_tx_ts = esp_random();
            s_tx_ssrc = esp_random();
            s_tx_first = true;
            ESP_LOGI(TAG, "first RTP packet out, ssrc %08" PRIx32, s_tx_ssrc);
        }
        send_frame(frame);
    }
}

static void rx_task(void *arg)
{
    (void)arg;
    static uint8_t buf[1500];
    uint32_t rx_gen = 0;
    while (1) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(s_sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
        if (n > 0 && stun_is_message(buf, (size_t)n)) {
            uint8_t txid[12];
            bool check = false;
            taskENTER_CRITICAL(&s_nat_mux);
            if (s_stun_txid_set) {
                memcpy(txid, s_stun_txid, sizeof(txid));
                check = true;
            }
            taskEXIT_CRITICAL(&s_nat_mux);
            char ip[16];
            uint16_t port = 0;
            if (check && stun_xor_mapped(buf, (size_t)n, txid, ip, sizeof(ip), &port) && stun_addr_is_public(ip)) {
                bool changed = false;
                taskENTER_CRITICAL(&s_nat_mux);
                changed = !s_nat_set || strcmp(ip, s_nat_ip) != 0 || port != s_nat_port;
                if (changed) {
                    strlcpy(s_nat_ip, ip, sizeof(s_nat_ip));
                    s_nat_port = port;
                    s_nat_set = true;
                }
                taskEXIT_CRITICAL(&s_nat_mux);
                if (changed) {
                    ESP_LOGI(TAG, "NAT: RTP socket public %s:%u (local port %u)", ip, port, APP_RTP_LOCAL_PORT);
                }
            }
            continue;
        }
        bool active = atomic_load(&s_active);

        if (n > 0 && active) {
            size_t hdr = 12 + (size_t)(buf[0] & 0x0f) * 4;
            size_t len = (size_t)n;
            if (n < 12 || (buf[0] >> 6) != 2 || hdr > len) {
                s_rx_other++;
            } else {
                if (buf[0] & 0x10) { /* header extension */
                    if (hdr + 4 > len) {
                        hdr = len + 1;
                    } else {
                        hdr += 4 + (size_t)((buf[hdr + 2] << 8) | buf[hdr + 3]) * 4;
                    }
                }
                if ((buf[0] & 0x20) && hdr <= len && len > 0) { /* padding */
                    size_t pad = buf[len - 1];
                    len = pad <= len - hdr ? len - pad : 0;
                }
                uint8_t pt = buf[1] & 0x7f;
                if (hdr >= len || pt != PT_PCMU) {
                    s_rx_other++; /* telephone-event, comfort noise, malformed */
                } else {
                    uint16_t seq = (uint16_t)((buf[2] << 8) | buf[3]);
                    uint32_t ssrc = ((uint32_t)buf[8] << 24) | ((uint32_t)buf[9] << 16) |
                                    ((uint32_t)buf[10] << 8) | buf[11];
                    /* Send back to the source only when it is the SDP address
                     * (the port may change) or both are in Twilio's media
                     * range. Anything else is dropped, and nothing is sent
                     * until rtp_set_remote has an offer. A packet that arrives
                     * first must not pick the destination. */
                    uint32_t offer = 0;
                    bool latch = false;
                    bool accept = false;
                    taskENTER_CRITICAL(&s_remote_mux);
                    offer = s_offer_addr;
                    if (offer != 0 && s_remote.sin_port != 0) {
                        uint8_t ob[4], sb[4];
                        memcpy(ob, &offer, 4);
                        memcpy(sb, &from.sin_addr.s_addr, 4);
                        if (call_rtp_source_ok(ob, sb)) {
                            accept = true;
                            if (s_remote.sin_addr.s_addr != from.sin_addr.s_addr || s_remote.sin_port != from.sin_port) {
                                s_remote = from;
                                latch = true;
                            }
                        }
                    }
                    taskEXIT_CRITICAL(&s_remote_mux);
                    if (!accept) {
                        s_rx_other++;
                        continue;
                    }
                    if (latch) {
                        char ip[16];
                        inet_ntoa_r(from.sin_addr, ip, sizeof(ip));
                        ESP_LOGW(TAG, "media arrives from %s:%u (SDP address or Twilio media), sending there",
                                 ip, ntohs(from.sin_port));
                    }
                    uint32_t g = atomic_load(&s_session_gen);
                    if (g != rx_gen) {
                        rx_gen = g;
                        ESP_LOGI(TAG, "first RTP packet in, ssrc %08" PRIx32 ", %u byte payload",
                                 ssrc, (unsigned)(len - hdr));
                    }
                    jb_push(ssrc, seq, buf + hdr, len - hdr);
                    atomic_store(&s_rx_seen, true);
                }
            }
        }

        if (active) {
            int64_t now = esp_timer_get_time();
            if (now >= s_next_stats_us) {
                s_next_stats_us = now + APP_STATS_PERIOD_MS * 1000LL;
                log_stats("rtp 5s");
            }
        }
    }
}

bool rtp_start(void)
{
    s_tx_sb = xStreamBufferCreate(TX_SB_BYTES, RTP_FRAME_BYTES);
    if (!s_tx_sb) {
        ESP_LOGE(TAG, "stream buffer alloc failed");
        return false;
    }
    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_sock < 0) {
        ESP_LOGE(TAG, "socket failed: errno %d", errno);
        return false;
    }
    struct sockaddr_in local = {0};
    local.sin_family = AF_INET;
    local.sin_port = htons(APP_RTP_LOCAL_PORT);
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s_sock, (struct sockaddr *)&local, sizeof(local)) != 0) {
        ESP_LOGE(TAG, "bind to port %d failed: errno %d", APP_RTP_LOCAL_PORT, errno);
        close(s_sock);
        s_sock = -1;
        return false;
    }
    /* Receive timeout so the receiver can print stats with no traffic. */
    struct timeval tv = {.tv_sec = 0, .tv_usec = 100000};
    setsockopt(s_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int snd = 8 * 1024;
    setsockopt(s_sock, SOL_SOCKET, SO_SNDBUF, &snd, sizeof(snd));
    int tos = RTP_TOS_EF;
    if (setsockopt(s_sock, IPPROTO_IP, IP_TOS, &tos, sizeof(tos)) != 0) {
        ESP_LOGW(TAG, "IP_TOS 0x%02x not set: errno %d", RTP_TOS_EF, errno);
    }

    xTaskCreatePinnedToCore(tx_task, "rtp_tx", 4096, NULL, 7, NULL, 0);
    xTaskCreatePinnedToCore(rx_task, "rtp_rx", 4096, NULL, 7, NULL, 0);
    ESP_LOGI(TAG, "media socket on UDP port %d", APP_RTP_LOCAL_PORT);
    return true;
}
