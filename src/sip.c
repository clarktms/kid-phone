#include "sip.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "mbedtls/md5.h"

#include "app_config.h"
#include "app_task.h"
#include "call_allow.h"
#include "config_store.h"
#include "health.h"
#include "prompts.h"
#include "rtp.h"
#include "schedule.h"
#include "stun.h"
#include "wifi.h"

static const char *TAG = "sip";

#define RX_BUF_BYTES    3072
#define MAX_HDRS        48
#define MAX_ROUTES      4
#define URI_MAX         256
#define MAX_VIAS        6
#define VIA_MAX         300
#define ALLOW_METHODS   "INVITE, ACK, CANCEL, BYE, OPTIONS"

/* ---------------------------------------------------------------------------
 * Small string helpers
 * ------------------------------------------------------------------------- */

typedef struct {
    char *b;
    size_t cap;
    size_t len;
    bool overflow;
} sb_t;

static void sb_init(sb_t *s, char *buf, size_t cap)
{
    s->b = buf;
    s->cap = cap;
    s->len = 0;
    s->overflow = false;
    buf[0] = '\0';
}

static void sb_printf(sb_t *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sb_printf(sb_t *s, const char *fmt, ...)
{
    if (s->overflow) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s->b + s->len, s->cap - s->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= s->cap - s->len) {
        s->overflow = true;
        s->b[s->len] = '\0';
        return;
    }
    s->len += (size_t)n;
}

/* Bounded copy of n bytes (or up to NUL) into out, always terminated. */
static void copy_n(char *out, size_t out_len, const char *src, size_t n)
{
    if (out_len == 0) {
        return;
    }
    size_t i = 0;
    for (; i < n && i + 1 < out_len && src[i]; i++) {
        out[i] = src[i];
    }
    out[i] = '\0';
}

static void rand_hex(char *out, size_t nbytes)
{
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < nbytes; i++) {
        uint8_t v = (uint8_t)esp_random();
        out[2 * i] = hx[v >> 4];
        out[2 * i + 1] = hx[v & 15];
    }
    out[2 * nbytes] = '\0';
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* ---------------------------------------------------------------------------
 * Logging: first line always at INFO, full message at INFO or DEBUG.
 * Authorization values are redacted, the destination number is masked.
 * ------------------------------------------------------------------------- */

/* SIP account and destination of the current call, copied from
 * config_store at call start (provisioning may change them at runtime). */
static char s_domain[96];
static char s_user[33];
static char s_pass[65];
static char s_dest[20];

static void mask_line(char *line)
{
    const char *d = s_dest;
    if (d[0] == '+') {
        d++;
    }
    size_t dl = strlen(d);
    if (dl <= 4) {
        return;
    }
    char *p = line;
    while ((p = strstr(p, d)) != NULL) {
        memset(p, '*', dl - 4);
        p += dl;
    }
}

static void redact_line(char *line)
{
    static const char *k_secret_hdrs[] = {"Authorization:", "Proxy-Authorization:"};
    for (size_t i = 0; i < sizeof(k_secret_hdrs) / sizeof(k_secret_hdrs[0]); i++) {
        size_t n = strlen(k_secret_hdrs[i]);
        if (strncasecmp(line, k_secret_hdrs[i], n) == 0) {
            strcpy(line + n, " <redacted>");
            return;
        }
    }
}

static void log_msg_ex(const char *dir, const char *buf, size_t len, bool dump, bool full, const char *note)
{
    char line[320];
    size_t pos = 0;
    bool first = true;
    while (pos < len) {
        size_t e = pos;
        while (e < len && buf[e] != '\n') {
            e++;
        }
        size_t l = e - pos;
        if (l > 0 && buf[pos + l - 1] == '\r') {
            l--;
        }
        copy_n(line, sizeof(line), buf + pos, l);
        if (l >= sizeof(line)) {
            strcpy(line + sizeof(line) - 4, "...");
        }
        redact_line(line);
        mask_line(line);
        if (first) {
            ESP_LOGI(TAG, "SIP %s %s%s", dir, line, note ? note : "");
            first = false;
            if (!dump && !full) {
                return;
            }
        } else if (full || APP_SIP_LOG_FULL) {
            ESP_LOGI(TAG, "    %s", line);
        } else {
            ESP_LOGD(TAG, "    %s", line);
        }
        pos = e + 1;
    }
}

/* ---------------------------------------------------------------------------
 * Message parsing (destructive, in place)
 * ------------------------------------------------------------------------- */

typedef struct {
    const char *name;
    const char *value;
} hdr_t;

typedef struct {
    bool is_req;
    const char *method; /* request */
    const char *ruri;
    int code;           /* response */
    const char *reason;
    hdr_t h[MAX_HDRS];
    int nh;
    const char *body;
    size_t body_len;
} msg_t;

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) {
        *--e = '\0';
    }
    return s;
}

/* Find header #idx by full name or single-letter compact form (0 for none). */
static const char *hdr_get(const msg_t *m, const char *name, char compact, int idx)
{
    for (int i = 0; i < m->nh; i++) {
        const char *n = m->h[i].name;
        bool match = strcasecmp(n, name) == 0 ||
                     (compact && n[0] && !n[1] && tolower((unsigned char)n[0]) == compact);
        if (match && idx-- == 0) {
            return m->h[i].value;
        }
    }
    return NULL;
}

static bool parse_msg(char *buf, size_t len, msg_t *m)
{
    memset(m, 0, sizeof(*m));
    buf[len] = '\0';

    char *hend = strstr(buf, "\r\n\r\n");
    size_t sep = 4;
    if (!hend) {
        hend = strstr(buf, "\n\n");
        sep = 2;
    }
    char *body = NULL;
    if (hend) {
        *hend = '\0';
        body = hend + sep;
    }

    char *save = NULL;
    char *line = strtok_r(buf, "\n", &save);
    if (!line) {
        return false;
    }
    line = trim(line);
    if (strncmp(line, "SIP/2.0 ", 8) == 0) {
        m->is_req = false;
        m->code = atoi(line + 8);
        char *r = strchr(line + 8, ' ');
        m->reason = r ? r + 1 : "";
        if (m->code < 100 || m->code > 699) {
            return false;
        }
    } else {
        m->is_req = true;
        char *sp = strchr(line, ' ');
        if (!sp) {
            return false;
        }
        *sp = '\0';
        m->method = line;
        m->ruri = sp + 1;
        char *sp2 = strchr(sp + 1, ' ');
        if (sp2) {
            *sp2 = '\0';
        }
    }

    while ((line = strtok_r(NULL, "\n", &save)) != NULL && m->nh < MAX_HDRS) {
        if (line[0] == ' ' || line[0] == '\t') {
            continue; /* folded continuation line: not supported, skipped */
        }
        char *colon = strchr(line, ':');
        if (!colon) {
            continue;
        }
        *colon = '\0';
        m->h[m->nh].name = trim(line);
        m->h[m->nh].value = trim(colon + 1);
        m->nh++;
    }

    if (body) {
        size_t avail = len - (size_t)(body - buf);
        const char *cl = hdr_get(m, "Content-Length", 'l', 0);
        size_t want = cl ? (size_t)atoi(cl) : avail;
        m->body = body;
        m->body_len = want < avail ? want : avail;
    }
    return true;
}

/* Length of the first element of a comma-joined header value. */
static size_t elem_len(const char *v)
{
    size_t n = 0;
    bool in_q = false, in_a = false;
    while (v[n]) {
        char c = v[n];
        if (c == '"') {
            in_q = !in_q;
        } else if (!in_q && c == '<') {
            in_a = true;
        } else if (!in_q && c == '>') {
            in_a = false;
        } else if (!in_q && !in_a && c == ',') {
            break;
        }
        n++;
    }
    return n;
}

/* First element of a possibly comma-joined header value (e.g. the top Via). */
static void first_elem(const char *v, char *out, size_t out_len)
{
    copy_n(out, out_len, v, elem_len(v));
}

/*
 * ;name=value parameter of a header (outside any <...>). Returns true if the
 * parameter is present (out gets "" for a flag parameter like ;lr).
 */
static bool param_get(const char *v, const char *name, char *out, size_t out_len)
{
    const char *gt = strchr(v, '>');
    const char *p = gt ? gt : v;
    size_t nl = strlen(name);
    while ((p = strchr(p, ';')) != NULL) {
        p++;
        while (*p == ' ') {
            p++;
        }
        if (strncasecmp(p, name, nl) == 0 && (p[nl] == '=' || p[nl] == ';' || p[nl] == '\0' ||
                                              p[nl] == ',' || p[nl] == ' ')) {
            size_t n = 0;
            if (p[nl] == '=') {
                const char *s = p + nl + 1;
                if (*s == '"') {
                    s++;
                    while (s[n] && s[n] != '"') {
                        n++;
                    }
                } else {
                    while (s[n] && s[n] != ';' && s[n] != ',' && s[n] != ' ' && s[n] != '>') {
                        n++;
                    }
                }
                copy_n(out, out_len, s, n);
            } else if (out_len) {
                out[0] = '\0';
            }
            return true;
        }
    }
    return false;
}

/* URI of a name-addr ("<sip:...>;params") or addr-spec ("sip:...;params"). */
static void uri_of(const char *v, char *out, size_t out_len)
{
    const char *lt = strchr(v, '<');
    if (lt) {
        const char *gt = strchr(lt, '>');
        copy_n(out, out_len, lt + 1, gt ? (size_t)(gt - lt - 1) : strlen(lt + 1));
        return;
    }
    size_t n = 0;
    while (v[n] && v[n] != ';' && v[n] != ' ' && v[n] != ',') {
        n++;
    }
    copy_n(out, out_len, v, n);
}

/* key="value" or key=token inside a Digest challenge. */
static bool auth_param(const char *v, const char *key, char *out, size_t out_len)
{
    const char *p = v;
    if (strncasecmp(p, "Digest", 6) == 0) {
        p += 6;
    }
    size_t kl = strlen(key);
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == '\t') {
            p++;
        }
        const char *k = p;
        while (*p && *p != '=' && *p != ',') {
            p++;
        }
        size_t this_kl = (size_t)(p - k);
        while (this_kl && k[this_kl - 1] == ' ') {
            this_kl--;
        }
        if (*p != '=') {
            continue;
        }
        p++;
        while (*p == ' ') {
            p++;
        }
        const char *val;
        size_t vl = 0;
        if (*p == '"') {
            val = ++p;
            while (p[vl] && p[vl] != '"') {
                vl++;
            }
            p += vl;
            if (*p == '"') {
                p++;
            }
        } else {
            val = p;
            while (p[vl] && p[vl] != ',' && p[vl] != ' ') {
                vl++;
            }
            p += vl;
        }
        if (this_kl == kl && strncasecmp(k, key, kl) == 0) {
            copy_n(out, out_len, val, vl);
            return true;
        }
    }
    return false;
}

/* ---------------------------------------------------------------------------
 * State
 * ------------------------------------------------------------------------- */

/* Calls the phone ends on its own timers (anything else: END_NORMAL).
 * END_NETWORK: the WiFi went away or the phone moved to another network
 * (new local IP), so the call's addresses are dead. */
typedef enum { END_NORMAL = 0, END_TIME_LIMIT, END_RING_TIMEOUT, END_NETWORK } end_kind_t;

/* CMD_START + n = call contact n (0..CFG_MAX_CONTACTS-1).
 * CMD_ANSWER and CMD_DIAL are above that range (CFG_MAX_CONTACTS is 24). */
typedef enum { CMD_HANGUP = 0, CMD_START = 1, CMD_ANSWER = 64, CMD_DIAL = 96 } cmd_t;

/* Number for CMD_DIAL, copied before the command is queued. */
static char s_dial_num[20];

typedef struct {
    bool valid;
    bool proxy;          /* 407 (Proxy-Authorization) vs 401 (Authorization) */
    char realm[96];
    char nonce[160];
    char opaque[160];
    bool qop_auth;
    uint32_t nc;
} auth_t;

typedef struct {
    bool active;
    char call_id[48];
    char local_tag[12];
    char from_hdr[160];       /* <sip:user@domain>;tag=local_tag */
    char to_hdr[160];         /* <sip:number@domain>, no tag */
    char ruri[128];
    auth_t auth;
    int auth_tries;
    int bye_auth_tries;
    bool hangup_pending;      /* user hung up: CANCEL or BYE as soon as possible */
    char sdp_sess[16];
    int64_t call_start_ms;

    /* INVITE client transaction */
    uint32_t cseq;
    char inv_branch[40];
    char inv_msg[2048];
    int inv_len;
    int64_t inv_start_ms, inv_next_ms;
    uint32_t inv_interval;
    bool inv_provisional;
    int inv_final;            /* 0 until a final response */
    char ack_msg[1024];       /* last ACK, resent on a retransmitted final */
    int ack_len;

    /* dialog */
    char dlg_to_hdr[256];     /* To of the 200 OK, with the remote tag */
    char remote_target[URI_MAX];
    char route[MAX_ROUTES][URI_MAX];
    int n_route;
    uint32_t local_cseq;
    int64_t keepalive_ms;
    int64_t ending_deadline_ms;

    /* non-INVITE client transaction (BYE or CANCEL) */
    bool nit_active;
    char nit_method[8];
    char nit_branch[40];
    uint32_t nit_cseq;
    char nit_msg[1536];
    int nit_len;
    int64_t nit_start_ms, nit_next_ms;
    uint32_t nit_interval;

    /* outcome, recorded by end_call() */
    end_kind_t end_kind;      /* the phone itself ended it on a limit */
    bool failed;              /* never connected: error final, Timer B */
    int fail_code;            /* SIP status of the failing final, 0 if none */
    bool remote_bye;
    int64_t answer_ms;        /* 0 until answered */
    int64_t max_call_ms;      /* hang up this long after the answer */

    /* network watch */
    int64_t net_check_ms;     /* next check */
    int64_t net_down_ms;      /* WiFi down since, 0 = up */

    /* Inbound INVITE (we are the UAS). vias/cseq are copied off the request
     * because the receive buffer is reused. From of our in-dialog requests
     * is C.from_hdr (our To, with our tag); To is C.dlg_to_hdr (their From). */
    bool inbound;
    bool acked;
    struct sockaddr_in peer;  /* where this call's requests and responses go */
    char vias[MAX_VIAS][VIA_MAX];
    int nvias;
    char in_cseq[40];
    char ring_msg[1800];
    int ring_len;
    char ok_msg[2400];
    int ok_len;
    int64_t ok_next_ms;
    uint32_t ok_interval;
    int64_t ok_start_ms;

    /* Inbound SDP offer. Media starts when the 200 is sent, not at the ACK.
     * pcmu_pt / te_pt are -1 until the offer names them. The 200 answers
     * with that PCMU payload and with telephone-event only when the offer
     * listed it (an extra payload in the answer is a malformed SDP). */
    char offer_ip[16];
    unsigned offer_port;
    bool offer_set;
    int offer_pcmu_pt;
    int offer_te_pt;
    char offer_te_fmtp[48];
    char offer_dir[16];
} call_t;

static call_t C;
static QueueHandle_t s_cmd_q;
static _Atomic int s_state = CALL_IDLE;
static int s_sock = -1;
static struct sockaddr_in s_server;
static char s_local_ip[16];
static char s_pub_ip[16];     /* NAT public address learned from Via received= */
static uint16_t s_pub_port;   /* and rport= */
/* Public mapping of the SIP socket, kept across calls. Contact uses it so
 * Twilio can send the ACK to an address that reaches this phone. A private
 * Via received= is ignored (a SIP ALG echoes the LAN address). STUN fills
 * the gap. s_nat_from_via means the mapping was learned toward Twilio. */
static char s_nat_ip[16];
static uint16_t s_nat_port;
static bool s_nat_public;
static bool s_nat_from_via;
static uint16_t s_rport_hint;
static struct sockaddr_in s_stun_srv;
static bool s_stun_resolved;
static int64_t s_stun_retry_ms;
static int64_t s_stun_next_ms;
static int64_t s_rtp_stun_next_ms;
static int64_t s_stun_wait_until;
static uint8_t s_sip_stun_txid[12];
static bool s_sip_stun_txid_set;
static char s_rx[RX_BUF_BYTES + 1];

/* Result of the last call, read by main (prompt, busy tone) and the setup page. */
static portMUX_TYPE s_res_mux = portMUX_INITIALIZER_UNLOCKED;
static sip_result_t s_result;
static _Atomic uint32_t s_result_seq;

static _Atomic int s_contact = -1;

/* Map where and how a call failed to a parent-facing explanation. A 403 is
 * only a login problem if it answers an INVITE that carried our credentials:
 * Twilio rejects a wrong password with 403 after digest auth (seen on
 * 2026-10-10 when two credential lists held the same username). Geo
 * permission and trial-account blocks happen behind the Function, which has
 * already answered the SIP leg, so they show up as a very short call. */
static void classify(sip_result_t *r, bool auth_sent, end_kind_t end, bool inbound)
{
    const char *kind = "", *msg = "";
    if (end == END_TIME_LIMIT) {
        kind = "timeup";
        msg = "The call reached the time limit, so the phone hung up.";
    } else if (end == END_RING_TIMEOUT && !r->answered) {
        kind = "noanswer";
        msg = "Nobody answered.";
    } else if (end == END_NETWORK) {
        kind = "network";
        msg = "The WiFi connection dropped, so the call ended. Check the WiFi and the internet connection.";
    } else if (r->failed) {
        switch (r->code) {
        case 0:
            if (strstr(r->reason, "not set up")) {
                kind = "setup";
                msg = "The phone is not connected to Twilio yet. Finish setup first.";
            } else if (strstr(r->reason, "no number")) {
                kind = "setup";
                msg = "Nobody is set up on this button.";
            } else if (strstr(r->reason, "this phone")) {
                kind = "setup";
                msg = "That button is this phone's own name. Put the other phone's name there.";
            } else {
                kind = "network";
                msg = "The phone could not reach Twilio. Check the WiFi and the internet connection.";
            }
            break;
        case 401:
        case 407:
            kind = "login";
            msg = "Twilio rejected the phone's login. Run setup again.";
            break;
        case 403:
            if (auth_sent) {
                kind = "login";
                msg = "Twilio rejected the phone's login. Run setup again.";
            } else {
                kind = "other";
                msg = "Twilio refused the call.";
            }
            break;
        case 404:
            kind = "domain";
            msg = "Twilio did not find the phone's setup (SIP domain). Run setup again.";
            break;
        case 480:
        case 486:
        case 600:
        case 603:
            kind = "busy";
            msg = "No answer or busy.";
            break;
        default:
            kind = "other";
            msg = "The call did not go through.";
            break;
        }
    } else if (inbound && r->answered && r->remote_hangup && r->talk_ms < 1500) {
        /* The child leg was up. A BYE a few tens of milliseconds after the
         * ACK is Twilio ending it, not a geo-permission failure on a number
         * this phone tried to call. */
        kind = "twbye";
        msg = "Twilio hung up right after the phone answered.";
    } else if (!inbound && r->answered && r->remote_hangup && r->talk_ms < APP_SHORT_CALL_MS) {
        kind = "unreachable";
        msg = "Twilio could not reach this number. Check Geo permissions for that country, and on a trial "
              "account only verified numbers can be called.";
    }
    strlcpy(r->kind, kind, sizeof(r->kind));
    strlcpy(r->message, msg, sizeof(r->message));
}

static void record_result(bool failed, int code, bool answered, bool remote, uint32_t talk_ms, const char *why,
                          bool auth_sent, end_kind_t end, bool inbound)
{
    sip_result_t r = {0};
    r.failed = failed;
    r.code = code;
    r.answered = answered;
    r.remote_hangup = remote;
    r.talk_ms = talk_ms;
    r.contact = atomic_load(&s_contact);
    strlcpy(r.reason, why, sizeof(r.reason));
    classify(&r, auth_sent, end, inbound);
    if (r.message[0]) {
        ESP_LOGW(TAG, "call result: %s (%s%s%d)", r.message, why, code ? ", SIP " : ", code ", code);
    }
    portENTER_CRITICAL(&s_res_mux);
    r.seq = s_result.seq + 1;
    s_result = r;
    portEXIT_CRITICAL(&s_res_mux);
    atomic_store(&s_result_seq, r.seq);
}

int sip_call_contact_index(void)
{
    return sip_call_state() == CALL_IDLE ? -1 : atomic_load(&s_contact);
}

void sip_last_result(sip_result_t *out)
{
    portENTER_CRITICAL(&s_res_mux);
    *out = s_result;
    portEXIT_CRITICAL(&s_res_mux);
}

uint32_t sip_result_seq(void)
{
    return atomic_load(&s_result_seq);
}

const char *sip_call_state_name(call_state_t s)
{
    switch (s) {
    case CALL_IDLE: return "IDLE";
    case CALL_CALLING: return "CALLING";
    case CALL_RINGING: return "RINGING";
    case CALL_INCOMING: return "INCOMING";
    case CALL_IN_CALL: return "IN_CALL";
    case CALL_ENDING: return "ENDING";
    default: return "?";
    }
}

call_state_t sip_call_state(void)
{
    return (call_state_t)atomic_load(&s_state);
}

static void set_state(call_state_t s, const char *why)
{
    call_state_t old = sip_call_state();
    if (old == s) {
        return;
    }
    atomic_store(&s_state, s);
    ESP_LOGI(TAG, "CALL STATE %s -> %s (%s)", sip_call_state_name(old), sip_call_state_name(s), why);
}

void sip_call_contact(int idx)
{
    if (idx < 0 || idx >= CFG_MAX_CONTACTS) {
        idx = 0;
    }
    cmd_t c = (cmd_t)(CMD_START + idx);
    if (s_cmd_q) {
        xQueueSend(s_cmd_q, &c, 0);
    }
}

void sip_call_target(const char *number)
{
    if (!number || !number[0]) {
        return;
    }
    strlcpy(s_dial_num, number, sizeof(s_dial_num));
    cmd_t c = CMD_DIAL;
    if (s_cmd_q) {
        xQueueSend(s_cmd_q, &c, 0);
    }
}

void sip_call_hangup(void)
{
    cmd_t c = CMD_HANGUP;
    if (s_cmd_q) {
        xQueueSend(s_cmd_q, &c, 0);
    }
}

void sip_call_answer(void)
{
    cmd_t c = CMD_ANSWER;
    if (s_cmd_q) {
        xQueueSend(s_cmd_q, &c, 0);
    }
}

/* ---------------------------------------------------------------------------
 * Sending
 * ------------------------------------------------------------------------- */

static void send_to_ex(const char *buf, int len, const struct sockaddr_in *to, bool dump, bool full, const char *note)
{
    log_msg_ex(">>", buf, (size_t)len, dump, full, note);
    if (sendto(s_sock, buf, (size_t)len, 0, (const struct sockaddr *)to, sizeof(*to)) != len) {
        ESP_LOGW(TAG, "sendto failed: errno %d", errno);
    }
}

static void send_to(const char *buf, int len, const struct sockaddr_in *to, bool dump, const char *note)
{
    send_to_ex(buf, len, to, dump, false, note);
}

static void md5_hex(const char *s, char out[33])
{
    static const char hx[] = "0123456789abcdef";
    uint8_t d[16];
    mbedtls_md5((const unsigned char *)s, strlen(s), d);
    for (int i = 0; i < 16; i++) {
        out[2 * i] = hx[d[i] >> 4];
        out[2 * i + 1] = hx[d[i] & 15];
    }
    out[32] = '\0';
}

/* Append an Authorization / Proxy-Authorization line for method + uri. */
static void add_auth(sb_t *s, auth_t *a, const char *method, const char *uri)
{
    char tmp[512], ha1[33], ha2[33], resp[33], cnonce[17];

    snprintf(tmp, sizeof(tmp), "%s:%s:%s", s_user, a->realm, s_pass);
    md5_hex(tmp, ha1);
    memset(tmp, 0, sizeof(tmp));
    snprintf(tmp, sizeof(tmp), "%s:%s", method, uri);
    md5_hex(tmp, ha2);
    if (a->qop_auth) {
        a->nc++;
        rand_hex(cnonce, 8);
        snprintf(tmp, sizeof(tmp), "%s:%s:%08" PRIx32 ":%s:auth:%s", ha1, a->nonce, a->nc, cnonce, ha2);
    } else {
        snprintf(tmp, sizeof(tmp), "%s:%s:%s", ha1, a->nonce, ha2);
    }
    md5_hex(tmp, resp);

    sb_printf(s, "%s: Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", response=\"%s\", algorithm=MD5",
              a->proxy ? "Proxy-Authorization" : "Authorization", s_user, a->realm, a->nonce, uri, resp);
    if (a->opaque[0]) {
        sb_printf(s, ", opaque=\"%s\"", a->opaque);
    }
    if (a->qop_auth) {
        sb_printf(s, ", qop=auth, nc=%08" PRIx32 ", cnonce=\"%s\"", a->nc, cnonce);
    }
    sb_printf(s, "\r\n");
}

/* Parse the challenge of a 401/407 into a. Returns false if unusable. */
static bool take_challenge(const msg_t *m, auth_t *a, bool *stale)
{
    bool proxy = m->code == 407;
    const char *v = hdr_get(m, proxy ? "Proxy-Authenticate" : "WWW-Authenticate", 0, 0);
    *stale = false;
    if (!v || strncasecmp(v, "Digest", 6) != 0) {
        ESP_LOGE(TAG, "%d without a Digest challenge", m->code);
        return false;
    }
    char alg[24] = "", qop[48] = "", st[8] = "", nonce[sizeof(C.auth.nonce)] = "";
    auth_param(v, "algorithm", alg, sizeof(alg));
    if (alg[0] && strcasecmp(alg, "MD5") != 0) {
        ESP_LOGE(TAG, "unsupported digest algorithm %s", alg);
        return false;
    }
    if (!auth_param(v, "nonce", nonce, sizeof(nonce))) {
        ESP_LOGE(TAG, "challenge without nonce");
        return false;
    }
    if (auth_param(v, "stale", st, sizeof(st))) {
        *stale = strcasecmp(st, "true") == 0;
    }
    if (strcmp(nonce, a->nonce) != 0) {
        a->nc = 0;
    }
    strcpy(a->nonce, nonce);
    a->proxy = proxy;
    a->realm[0] = a->opaque[0] = '\0';
    auth_param(v, "realm", a->realm, sizeof(a->realm));
    auth_param(v, "opaque", a->opaque, sizeof(a->opaque));
    a->qop_auth = false;
    if (auth_param(v, "qop", qop, sizeof(qop))) {
        /* qop is a list, e.g. "auth,auth-int": look for the plain "auth" token. */
        char *save = NULL;
        for (char *t = strtok_r(qop, ", ", &save); t; t = strtok_r(NULL, ", ", &save)) {
            if (strcasecmp(t, "auth") == 0) {
                a->qop_auth = true;
            }
        }
        if (!a->qop_auth) {
            ESP_LOGW(TAG, "challenge offers qop without plain auth, trying without qop");
        }
    }
    a->valid = true;
    ESP_LOGI(TAG, "%s challenge: realm \"%s\", qop %s%s", proxy ? "proxy" : "www", a->realm,
             a->qop_auth ? "auth" : "none", *stale ? ", stale nonce" : "");
    return true;
}

static void build_sdp(char *out, size_t cap)
{
    /* c= and m= describe the RTP socket, not the SIP socket. STUN on that
     * socket learns its own public port. The SIP public address is the
     * fallback when that probe has not answered yet. */
    char rtp_ip[16];
    uint16_t rtp_port = 0;
    const char *c_ip = s_pub_ip;
    const char *port_from = "local port, RTP STUN has no mapping";
    if (rtp_nat_endpoint(rtp_ip, sizeof(rtp_ip), &rtp_port) && stun_addr_is_public(rtp_ip)) {
        c_ip = rtp_ip;
        port_from = "RTP STUN";
    } else {
        rtp_port = rtp_local_port();
    }
    /* An empty session id makes "o=-  1 IN IP4 ..." which parsers read as
     * session-version "IN". Outbound sets sdp_sess; inbound used to leave
     * it zeroed, and Twilio ACK'd that 200 and then sent BYE. */
    const char *sess = C.sdp_sess[0] ? C.sdp_sess : "1";
    int pcmu_pt = 0;
    int te_pt = 101;
    bool te = true;
    const char *fmtp = "0-15";
    const char *dir = "sendrecv";
    if (C.inbound) {
        if (C.offer_pcmu_pt >= 0) {
            pcmu_pt = C.offer_pcmu_pt;
        } else {
            ESP_LOGW(TAG, "inbound offer has no PCMU; answering payload 0 anyway");
        }
        te = C.offer_te_pt >= 96 && C.offer_te_pt <= 127;
        if (te) {
            te_pt = C.offer_te_pt;
            if (C.offer_te_fmtp[0]) {
                fmtp = C.offer_te_fmtp;
            }
        }
        if (strcmp(C.offer_dir, "sendonly") == 0) {
            dir = "recvonly";
        } else if (strcmp(C.offer_dir, "recvonly") == 0) {
            dir = "sendonly";
        } else if (strcmp(C.offer_dir, "inactive") == 0) {
            dir = "inactive";
        }
    }
    sb_t s;
    sb_init(&s, out, cap);
    sb_printf(&s,
              "v=0\r\n"
              "o=- %s 1 IN IP4 %s\r\n"
              "s=kid_phone\r\n"
              "c=IN IP4 %s\r\n"
              "t=0 0\r\n"
              "m=audio %u RTP/AVP %d",
              sess, c_ip, c_ip, rtp_port, pcmu_pt);
    if (te) {
        sb_printf(&s, " %d", te_pt);
    }
    sb_printf(&s, "\r\n");
    sb_printf(&s, "a=rtpmap:%d PCMU/8000\r\n", pcmu_pt);
    if (te) {
        sb_printf(&s, "a=rtpmap:%d telephone-event/8000\r\n", te_pt);
        sb_printf(&s, "a=fmtp:%d %s\r\n", te_pt, fmtp);
    }
    sb_printf(&s, "a=ptime:20\r\n");
    sb_printf(&s, "a=%s\r\n", dir);
    ESP_LOGI(TAG, "SDP o=- %s 1 c=%s m=%u (%s) pcmu %d telephone-event %s dir %s", sess, c_ip, rtp_port, port_from,
             pcmu_pt, te ? "yes" : "omitted", dir);
}

static void via_line(sb_t *s, const char *branch)
{
    sb_printf(s, "Via: SIP/2.0/UDP %s:%d;branch=%s;rport\r\n", s_local_ip, APP_SIP_LOCAL_PORT, branch);
}

static void contact_line(sb_t *s)
{
    sb_printf(s, "Contact: <sip:%s@%s:%u>\r\n", s_user, s_pub_ip, s_pub_port);
}

/* New INVITE transaction: fresh branch, current CSeq, auth if challenged. */
static void send_invite(void)
{
    char sdp[512];
    build_sdp(sdp, sizeof(sdp));

    char rnd[17];
    rand_hex(rnd, 8);
    snprintf(C.inv_branch, sizeof(C.inv_branch), "z9hG4bK%s", rnd);

    sb_t s;
    sb_init(&s, C.inv_msg, sizeof(C.inv_msg));
    sb_printf(&s, "INVITE %s SIP/2.0\r\n", C.ruri);
    via_line(&s, C.inv_branch);
    sb_printf(&s, "Max-Forwards: 70\r\n");
    sb_printf(&s, "From: %s\r\n", C.from_hdr);
    sb_printf(&s, "To: %s\r\n", C.to_hdr);
    sb_printf(&s, "Call-ID: %s\r\n", C.call_id);
    sb_printf(&s, "CSeq: %" PRIu32 " INVITE\r\n", C.cseq);
    contact_line(&s);
    if (C.auth.valid) {
        add_auth(&s, &C.auth, "INVITE", C.ruri);
    }
    sb_printf(&s, "Allow: " ALLOW_METHODS "\r\n");
    sb_printf(&s, "User-Agent: " APP_SIP_USER_AGENT "\r\n");
    /* The Twilio Function plays the English no-answer sentence. Older
     * Functions still read this header and treat "en" as English. */
    sb_printf(&s, APP_SIP_LANG_HEADER ": %s\r\n", prompt_lang_code(prompt_lang()));
    sb_printf(&s, "Content-Type: application/sdp\r\n");
    sb_printf(&s, "Content-Length: %u\r\n\r\n%s", (unsigned)strlen(sdp), sdp);
    if (s.overflow) {
        ESP_LOGE(TAG, "INVITE too large for buffer");
    }
    C.inv_len = (int)s.len;
    C.inv_provisional = false;
    C.inv_final = 0;
    C.inv_start_ms = now_ms();
    C.inv_interval = APP_SIP_T1_MS;
    C.inv_next_ms = C.inv_start_ms + C.inv_interval;
    send_to(C.inv_msg, C.inv_len, &s_server, true, NULL);
}

/* ACK for a non-2xx final: same branch as the INVITE, To from the response. */
static void send_ack_non2xx(const msg_t *m)
{
    const char *to = hdr_get(m, "To", 't', 0);
    sb_t s;
    sb_init(&s, C.ack_msg, sizeof(C.ack_msg));
    sb_printf(&s, "ACK %s SIP/2.0\r\n", C.ruri);
    via_line(&s, C.inv_branch);
    sb_printf(&s, "Max-Forwards: 70\r\n");
    sb_printf(&s, "From: %s\r\n", C.from_hdr);
    sb_printf(&s, "To: %s\r\n", to ? to : C.to_hdr);
    sb_printf(&s, "Call-ID: %s\r\n", C.call_id);
    sb_printf(&s, "CSeq: %" PRIu32 " ACK\r\n", C.cseq);
    sb_printf(&s, "User-Agent: " APP_SIP_USER_AGENT "\r\n");
    sb_printf(&s, "Content-Length: 0\r\n\r\n");
    C.ack_len = (int)s.len;
    send_to(C.ack_msg, C.ack_len, &s_server, true, NULL);
}

static void route_lines(sb_t *s)
{
    for (int i = 0; i < C.n_route; i++) {
        sb_printf(s, "Route: %s\r\n", C.route[i]);
    }
}

/* ACK for a 2xx: its own transaction (new branch), to the remote target. */
static void send_ack_2xx(void)
{
    char rnd[17], branch[40];
    rand_hex(rnd, 8);
    snprintf(branch, sizeof(branch), "z9hG4bK%s", rnd);
    sb_t s;
    sb_init(&s, C.ack_msg, sizeof(C.ack_msg));
    sb_printf(&s, "ACK %s SIP/2.0\r\n", C.remote_target);
    via_line(&s, branch);
    sb_printf(&s, "Max-Forwards: 70\r\n");
    route_lines(&s);
    sb_printf(&s, "From: %s\r\n", C.from_hdr);
    sb_printf(&s, "To: %s\r\n", C.dlg_to_hdr);
    sb_printf(&s, "Call-ID: %s\r\n", C.call_id);
    sb_printf(&s, "CSeq: %" PRIu32 " ACK\r\n", C.cseq);
    contact_line(&s);
    sb_printf(&s, "User-Agent: " APP_SIP_USER_AGENT "\r\n");
    sb_printf(&s, "Content-Length: 0\r\n\r\n");
    C.ack_len = (int)s.len;
    send_to(C.ack_msg, C.ack_len, &s_server, true, NULL);
}

static void nit_begin(const char *method)
{
    copy_n(C.nit_method, sizeof(C.nit_method), method, strlen(method));
    C.nit_active = true;
    C.nit_start_ms = now_ms();
    C.nit_interval = APP_SIP_T1_MS;
    C.nit_next_ms = C.nit_start_ms + C.nit_interval;
    /* C.peer is the SIP server for an outbound call, and the address the
     * inbound INVITE came from for a call we received. */
    send_to(C.nit_msg, C.nit_len, &C.peer, true, NULL);
}

/* CANCEL: same branch, Request-URI, From, To and CSeq number as the INVITE. */
static void start_cancel(void)
{
    C.hangup_pending = true;
    copy_n(C.nit_branch, sizeof(C.nit_branch), C.inv_branch, sizeof(C.inv_branch));
    C.nit_cseq = C.cseq;
    sb_t s;
    sb_init(&s, C.nit_msg, sizeof(C.nit_msg));
    sb_printf(&s, "CANCEL %s SIP/2.0\r\n", C.ruri);
    via_line(&s, C.nit_branch);
    sb_printf(&s, "Max-Forwards: 70\r\n");
    sb_printf(&s, "From: %s\r\n", C.from_hdr);
    sb_printf(&s, "To: %s\r\n", C.to_hdr);
    sb_printf(&s, "Call-ID: %s\r\n", C.call_id);
    sb_printf(&s, "CSeq: %" PRIu32 " CANCEL\r\n", C.cseq);
    sb_printf(&s, "User-Agent: " APP_SIP_USER_AGENT "\r\n");
    sb_printf(&s, "Content-Length: 0\r\n\r\n");
    C.nit_len = (int)s.len;
    C.ending_deadline_ms = now_ms() + APP_SIP_TIMEOUT_MS;
    nit_begin("CANCEL");
}

/* BYE: in-dialog, next CSeq, auth only after the BYE itself was challenged. */
static void start_bye(void)
{
    C.hangup_pending = true;
    char rnd[17];
    rand_hex(rnd, 8);
    snprintf(C.nit_branch, sizeof(C.nit_branch), "z9hG4bK%s", rnd);
    C.nit_cseq = ++C.local_cseq;
    sb_t s;
    sb_init(&s, C.nit_msg, sizeof(C.nit_msg));
    sb_printf(&s, "BYE %s SIP/2.0\r\n", C.remote_target);
    via_line(&s, C.nit_branch);
    sb_printf(&s, "Max-Forwards: 70\r\n");
    route_lines(&s);
    sb_printf(&s, "From: %s\r\n", C.from_hdr);
    sb_printf(&s, "To: %s\r\n", C.dlg_to_hdr);
    sb_printf(&s, "Call-ID: %s\r\n", C.call_id);
    sb_printf(&s, "CSeq: %" PRIu32 " BYE\r\n", C.nit_cseq);
    if (C.bye_auth_tries > 0 && C.auth.valid) {
        add_auth(&s, &C.auth, "BYE", C.remote_target);
    }
    sb_printf(&s, "User-Agent: " APP_SIP_USER_AGENT "\r\n");
    sb_printf(&s, "Content-Length: 0\r\n\r\n");
    C.nit_len = (int)s.len;
    nit_begin("BYE");
}

/* Response to an incoming request: echo Via (all), From, To, Call-ID, CSeq. */
static void respond(const msg_t *m, int code, const char *reason, const char *extra, const char *body,
                    const struct sockaddr_in *to)
{
    char out[3072];
    sb_t s;
    sb_init(&s, out, sizeof(out));
    sb_printf(&s, "SIP/2.0 %d %s\r\n", code, reason);
    const char *v;
    for (int i = 0; (v = hdr_get(m, "Via", 'v', i)) != NULL; i++) {
        sb_printf(&s, "Via: %s\r\n", v);
    }
    if ((v = hdr_get(m, "From", 'f', 0)) != NULL) {
        sb_printf(&s, "From: %s\r\n", v);
    }
    if ((v = hdr_get(m, "To", 't', 0)) != NULL) {
        char tag[64];
        if (param_get(v, "tag", tag, sizeof(tag))) {
            sb_printf(&s, "To: %s\r\n", v);
        } else {
            /* Out-of-dialog request: add a To tag of our own. */
            rand_hex(tag, 4);
            sb_printf(&s, "To: %s;tag=%s\r\n", v, tag);
        }
    }
    if ((v = hdr_get(m, "Call-ID", 'i', 0)) != NULL) {
        sb_printf(&s, "Call-ID: %s\r\n", v);
    }
    if ((v = hdr_get(m, "CSeq", 0, 0)) != NULL) {
        sb_printf(&s, "CSeq: %s\r\n", v);
    }
    if (extra) {
        sb_printf(&s, "%s", extra);
    }
    /* A response repeats every Record-Route, in the order received, so the
     * ACK comes back through the same proxies as the INVITE. */
    for (int i = 0; (v = hdr_get(m, "Record-Route", 0, i)) != NULL; i++) {
        sb_printf(&s, "Record-Route: %s\r\n", v);
    }
    sb_printf(&s, "User-Agent: " APP_SIP_USER_AGENT "\r\n");
    if (body) {
        sb_printf(&s, "Content-Type: application/sdp\r\nContent-Length: %u\r\n\r\n%s", (unsigned)strlen(body), body);
    } else {
        sb_printf(&s, "Content-Length: 0\r\n\r\n");
    }
    if (s.overflow) {
        ESP_LOGE(TAG, "SIP %d response did not fit", code);
    }
    send_to(out, (int)s.len, to, true, NULL);
}

/* ---------------------------------------------------------------------------
 * Call control
 * ------------------------------------------------------------------------- */

static void end_call(const char *why)
{
    int64_t now = now_ms();
    record_result(C.failed, C.fail_code, C.answer_ms != 0, C.remote_bye,
                  C.answer_ms ? (uint32_t)(now - C.answer_ms) : 0, why, C.auth_tries > 0, C.end_kind, C.inbound);
    rtp_session_end();
    C.active = false;
    C.nit_active = false;
    C.hangup_pending = false;
    set_state(CALL_IDLE, why);
}

/* A call that could not even start (no WiFi, not set up, DNS). */
static void start_failed(const char *why)
{
    ESP_LOGW(TAG, "%s", why);
    record_result(true, 0, false, false, 0, why, false, END_NORMAL, false);
}

/* One STUN binding request on the RTP socket, then a short wait so SDP can
 * name the public media port. Returns immediately when the mapping is known. */
static void wait_rtp_nat(void)
{
    char ip[16];
    uint16_t port = 0;
    if (rtp_nat_endpoint(ip, sizeof(ip), &port)) {
        return;
    }
    rtp_nat_probe();
    int64_t t0 = now_ms();
    while (!rtp_nat_endpoint(ip, sizeof(ip), &port) && now_ms() - t0 < 300) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void start_call(int contact)
{
    const bool dial = contact < 0;
    /* The whole config is several KB (CFG_MAX_CONTACTS slots): heap, not stack. */
    app_cfg_t *cfg = malloc(sizeof(app_cfg_t));
    if (!cfg) {
        atomic_store(&s_contact, dial ? -1 : contact);
        start_failed("out of memory, cannot call");
        return;
    }
    config_get(cfg);
    strlcpy(s_domain, cfg->sip_domain, sizeof(s_domain));
    strlcpy(s_user, cfg->sip_user, sizeof(s_user));
    strlcpy(s_pass, cfg->sip_pass, sizeof(s_pass));
    if (dial) {
        strlcpy(s_dest, s_dial_num, sizeof(s_dest));
    } else {
        strlcpy(s_dest, cfg->contacts[contact].number, sizeof(s_dest));
    }
    bool ready = cfg->provisioned;
    const unsigned max_min = cfg->max_call_min;
    config_wipe(cfg);
    free(cfg);
    atomic_store(&s_contact, dial ? -1 : contact);
    if (dial && !config_call_out_ok(s_dest)) {
        start_failed("that number is not allowed");
        return;
    }

    if (!ready || !s_dest[0]) {
        start_failed(!ready ? "not set up yet, cannot call" : "no number for this contact");
        return;
    }
    char canon[20];
    const call_target_kind_t kind = call_target_parse(s_dest, canon, sizeof(canon));
    if (kind == CALL_TARGET_EMERGENCY && !config_allow_911()) {
        start_failed("911 is turned off");
        return;
    }
    if (kind != CALL_TARGET_PSTN && kind != CALL_TARGET_PEER && kind != CALL_TARGET_EMERGENCY) {
        start_failed("no number for this contact");
        return;
    }
    if (kind == CALL_TARGET_PEER && call_target_is_self(canon, s_user)) {
        start_failed("that button is this phone");
        return;
    }
    strlcpy(s_dest, canon, sizeof(s_dest));
    const char *num = s_dest;
    size_t nl = strlen(num);
    if (!wifi_is_connected() || !wifi_get_ip(s_local_ip, sizeof(s_local_ip))) {
        start_failed("no WiFi, cannot call");
        return;
    }
    if (kind == CALL_TARGET_PEER) {
        ESP_LOGI(TAG, "calling kid phone %s as %s@%s", num, s_user, s_domain);
    } else {
        ESP_LOGI(TAG, "calling ...%s as %s@%s", nl > 4 ? num + nl - 4 : num, s_user, s_domain);
    }

    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM};
    struct addrinfo *res = NULL;
    char port[8];
    snprintf(port, sizeof(port), "%d", APP_SIP_SERVER_PORT);
    health_feed();
    int err = getaddrinfo(s_domain, port, &hints, &res);
    if (err != 0 || !res) {
        ESP_LOGE(TAG, "DNS lookup of %s failed (%d)", s_domain, err);
        if (res) {
            freeaddrinfo(res);
        }
        start_failed("DNS lookup of the SIP domain failed");
        return;
    }
    memcpy(&s_server, res->ai_addr, sizeof(s_server));
    freeaddrinfo(res);
    char sip_ip[16];
    inet_ntoa_r(s_server.sin_addr, sip_ip, sizeof(sip_ip));
    ESP_LOGI(TAG, "SIP server %s -> %s:%d, local %s:%d", s_domain, sip_ip, APP_SIP_SERVER_PORT,
             s_local_ip, APP_SIP_LOCAL_PORT);

    memset(&C, 0, sizeof(C));
    char rnd[17];
    rand_hex(rnd, 8);
    snprintf(C.call_id, sizeof(C.call_id), "%s@%s", rnd, s_local_ip);
    rand_hex(C.local_tag, 4);
    snprintf(C.from_hdr, sizeof(C.from_hdr), "<sip:%s@%s>;tag=%s", s_user, s_domain, C.local_tag);
    snprintf(C.ruri, sizeof(C.ruri), "sip:%s@%s", s_dest, s_domain);
    snprintf(C.to_hdr, sizeof(C.to_hdr), "<%s>", C.ruri);
    snprintf(C.sdp_sess, sizeof(C.sdp_sess), "%" PRIu32, esp_random() % 1000000000u);
    C.cseq = 1 + esp_random() % 1000;
    C.active = true;
    C.call_start_ms = now_ms();
    C.max_call_ms = (int64_t)max_min * 60000;

    /* Contact publishes the SIP socket's public mapping when we have one.
     * s_nat_* is left alone so a registration in progress still knows it. */
    if (s_nat_public && s_nat_ip[0] && s_nat_port) {
        strcpy(s_pub_ip, s_nat_ip);
        s_pub_port = s_nat_port;
    } else {
        strcpy(s_pub_ip, s_local_ip);
        s_pub_port = APP_SIP_LOCAL_PORT;
    }
    C.peer = s_server;

    rtp_session_begin();
    wifi_power_save_off_now();
    char why[24];
    if (dial) {
        snprintf(why, sizeof(why), "dial");
    } else {
        snprintf(why, sizeof(why), "contact %d", contact);
    }
    set_state(CALL_CALLING, why);
    /* Give the RTP STUN probe a moment so the INVITE's m= port is the
     * public one. Outbound already sends RTP as soon as 183/200 arrives. */
    wait_rtp_nat();
    send_invite();
}

static void inbound_decline(void);
static void end_inbound_local(const char *why);
static void inbound_answer(void);
static void inbound_invite(const msg_t *m, const struct sockaddr_in *from);
static void inbound_cancel(const msg_t *m, const struct sockaddr_in *from);
static void inbound_reinvite(const msg_t *m, const struct sockaddr_in *from);
static bool reg_take_response(const msg_t *m);
static void reg_poll(int64_t now);
static bool reg_load_account(void);

static void hangup(const char *why)
{
    switch (sip_call_state()) {
    case CALL_CALLING:
        if (C.inv_provisional) {
            start_cancel();
        } else {
            /* RFC 3261: no CANCEL before a provisional response. Send it when
             * one arrives; Timer B ends the call if nothing ever does. */
            C.hangup_pending = true;
            ESP_LOGI(TAG, "no response yet, CANCEL will follow the first provisional");
        }
        break;
    case CALL_RINGING:
        start_cancel();
        break;
    case CALL_INCOMING:
        /* Not answered yet: a final response, not a BYE. inbound_decline
         * ends the call itself. */
        inbound_decline();
        return;
    case CALL_IN_CALL:
        start_bye();
        break;
    default:
        return;
    }
    rtp_session_end();
    set_state(CALL_ENDING, why);
}

/* Remote media address from an SDP body, if any. */
static void apply_sdp(const msg_t *m, const char *what)
{
    const char *ct = hdr_get(m, "Content-Type", 'c', 0);
    if (!m->body || m->body_len == 0 || !ct || strncasecmp(ct, "application/sdp", 15) != 0) {
        if (C.inv_final >= 200) {
            ESP_LOGW(TAG, "%s without SDP", what);
        }
        return;
    }
    char body[1024];
    copy_n(body, sizeof(body), m->body, m->body_len);
    if (C.inbound) {
        ESP_LOGI(TAG, "INVITE SDP (%u bytes)", (unsigned)m->body_len);
    }
    char ip[16] = "";
    unsigned port = 0;
    bool pcmu = false;
    int pcmu_pt = -1;
    int te_pt = -1;
    int fmtp_pt = -1;
    char fmtp[48] = "";
    char dir[16] = "";
    bool savp = false;
    char *save = NULL;
    for (char *l = strtok_r(body, "\r\n", &save); l; l = strtok_r(NULL, "\r\n", &save)) {
        if (C.inbound) {
            ESP_LOGI(TAG, "INVITE SDP: %s", l);
        }
        if (strncmp(l, "c=IN IP4 ", 9) == 0) {
            copy_n(ip, sizeof(ip), l + 9, strcspn(l + 9, " /"));
        } else if (strncmp(l, "m=audio ", 8) == 0) {
            char *p = l + 8;
            port = (unsigned)strtoul(p, &p, 10);
            if (strstr(l, "RTP/SAVP") != NULL) {
                savp = true;
            }
            p = strstr(p, "RTP/AVP");
            if (p) {
                p += 7;
                while (*p) {
                    char *e = NULL;
                    long pt = strtol(p, &e, 10);
                    if (e == p) {
                        break;
                    }
                    p = e;
                    if (pt == 0) {
                        pcmu = true;
                        pcmu_pt = 0;
                    }
                }
            }
        } else if (strncmp(l, "a=rtpmap:", 9) == 0) {
            char *e = NULL;
            long pt = strtol(l + 9, &e, 10);
            if (e && *e == ' ') {
                if (strncasecmp(e + 1, "PCMU/8000", 9) == 0) {
                    pcmu = true;
                    pcmu_pt = (int)pt;
                } else if (strncasecmp(e + 1, "telephone-event/8000", 20) == 0) {
                    te_pt = (int)pt;
                }
            }
        } else if (strncmp(l, "a=fmtp:", 7) == 0) {
            char *e = NULL;
            long pt = strtol(l + 7, &e, 10);
            if (e && *e == ' ') {
                fmtp_pt = (int)pt;
                copy_n(fmtp, sizeof(fmtp), e + 1, strlen(e + 1));
            }
        } else if (strcmp(l, "a=sendrecv") == 0 || strcmp(l, "a=sendonly") == 0 || strcmp(l, "a=recvonly") == 0 ||
                   strcmp(l, "a=inactive") == 0) {
            copy_n(dir, sizeof(dir), l + 2, strlen(l + 2));
        }
    }
    if (C.inbound) {
        C.offer_pcmu_pt = pcmu_pt;
        C.offer_te_pt = te_pt;
        C.offer_te_fmtp[0] = '\0';
        if (te_pt >= 0 && fmtp_pt == te_pt) {
            copy_n(C.offer_te_fmtp, sizeof(C.offer_te_fmtp), fmtp, strlen(fmtp));
        }
        copy_n(C.offer_dir, sizeof(C.offer_dir), dir, strlen(dir));
        if (savp) {
            ESP_LOGW(TAG, "INVITE SDP offers SRTP (RTP/SAVP); this phone answers plain RTP/AVP");
        }
        ESP_LOGI(TAG, "offer codecs: pcmu pt %d, telephone-event pt %d, dir %s", pcmu_pt, te_pt, dir[0] ? dir : "sendrecv");
    }
    if (!ip[0] || port == 0) {
        ESP_LOGW(TAG, "%s: SDP has no usable c=/m= line", what);
        return;
    }
    ESP_LOGI(TAG, "%s: remote media %s:%u%s", what, ip, port, pcmu ? ", PCMU" : ", WARNING: PCMU not in answer");
    if (strcmp(ip, "0.0.0.0") == 0) {
        return; /* on hold */
    }
    /* Outbound: send as soon as 183/200 arrives so the NAT pinhole opens.
     * Inbound: remember the offer and start sending when the 200 goes out
     * (inbound_answer), not when the ACK arrives. Twilio addresses the ACK
     * to our Contact, which is unreachable until the public mapping is in
     * that URI, and holding RTP until then leaves tx 0 / rx 0. The INVITE
     * itself was already required to come from a Twilio signaling address. */
    if (C.inbound && !C.acked) {
        copy_n(C.offer_ip, sizeof(C.offer_ip), ip, strlen(ip));
        C.offer_port = port;
        C.offer_set = true;
        ESP_LOGI(TAG, "%s: media starts when the 200 is sent", what);
        return;
    }
    rtp_set_remote(ip, (uint16_t)port);
}

/* Store a routable SIP-socket mapping. A public Via received= (the path
 * toward Twilio) replaces a STUN result. A private received= is never stored:
 * some home routers rewrite it back to the LAN address, which is what made
 * REGISTER log "public address 192.168.1.207". */
static void nat_set(const char *ip, uint16_t port, bool from_via, bool update_call)
{
    if (!ip || !ip[0] || !stun_addr_is_public(ip) || port == 0) {
        return;
    }
    bool changed = strcmp(ip, s_nat_ip) != 0 || port != s_nat_port || !s_nat_public;
    strlcpy(s_nat_ip, ip, sizeof(s_nat_ip));
    s_nat_port = port;
    s_nat_public = true;
    if (from_via) {
        s_nat_from_via = true;
    }
    if (update_call) {
        if (strcmp(ip, s_pub_ip) != 0) {
            strcpy(s_pub_ip, ip);
            changed = true;
        }
        if (port != s_pub_port) {
            s_pub_port = port;
            changed = true;
        }
    }
    if (changed) {
        ESP_LOGI(TAG, "NAT: public address %s, SIP port %u (local %s:%d, from %s)%s", s_nat_ip, s_nat_port,
                 s_local_ip, APP_SIP_LOCAL_PORT, from_via ? "Via" : "STUN",
                 update_call ? "; used in this call's Contact" : "; REGISTER Contact");
    }
}

/* Learn our NAT public address from received= / rport= of the top Via.
 * s_nat_* is the address REGISTER publishes. update_call also copies it
 * into s_pub_*, which an outbound INVITE uses. A REGISTER response must
 * not do that: it would rewrite the public address of a call already up. */
static void learn_nat(const msg_t *m, bool update_call)
{
    const char *via = hdr_get(m, "Via", 'v', 0);
    if (!via) {
        return;
    }
    char top[256], rcv[24] = "", rport[8] = "";
    first_elem(via, top, sizeof(top));
    param_get(top, "received", rcv, sizeof(rcv));
    param_get(top, "rport", rport, sizeof(rport));
    int rp = atoi(rport);
    if (rp <= 0 || rp >= 65536) {
        rp = 0;
    }
    if (rcv[0] && !stun_addr_is_public(rcv)) {
        ESP_LOGW(TAG, "NAT: Via received %s is not a public address, ignoring it", rcv);
        rcv[0] = '\0';
    }
    /* An rport that just echoes our local port is not evidence. One that
     * differs is the port Twilio actually replied to, and it wins over the
     * port STUN saw toward a different server (symmetric NAT). */
    if (rp && rp != APP_SIP_LOCAL_PORT) {
        s_rport_hint = (uint16_t)rp;
    }
    if (rcv[0]) {
        uint16_t port = rp ? (uint16_t)rp : (s_nat_port ? s_nat_port : (uint16_t)APP_SIP_LOCAL_PORT);
        nat_set(rcv, port, true, update_call);
    } else if (s_nat_public && s_rport_hint && s_rport_hint != s_nat_port && !s_nat_from_via) {
        nat_set(s_nat_ip, s_rport_hint, false, update_call);
    }
}

/* Capture the dialog from a 2xx: remote tag (To), remote target, route set. */
static void take_dialog(const msg_t *m)
{
    const char *to = hdr_get(m, "To", 't', 0);
    copy_n(C.dlg_to_hdr, sizeof(C.dlg_to_hdr), to ? to : C.to_hdr, sizeof(C.dlg_to_hdr));
    const char *ct = hdr_get(m, "Contact", 'm', 0);
    if (ct) {
        uri_of(ct, C.remote_target, sizeof(C.remote_target));
    } else {
        copy_n(C.remote_target, sizeof(C.remote_target), C.ruri, sizeof(C.ruri));
    }

    /* Record-Route entries in order, then reversed for the UAC route set. */
    char rr[MAX_ROUTES][URI_MAX];
    int n = 0;
    const char *v;
    for (int i = 0; (v = hdr_get(m, "Record-Route", 0, i)) != NULL; i++) {
        const char *p = v;
        while (*p) {
            while (*p == ' ' || *p == ',') {
                p++;
            }
            if (!*p) {
                break;
            }
            size_t el = elem_len(p);
            if (n == MAX_ROUTES || el >= URI_MAX) {
                ESP_LOGW(TAG, "Record-Route entry dropped (too many or too long), in-dialog requests may fail");
            } else {
                copy_n(rr[n], sizeof(rr[n]), p, el);
                n++;
            }
            p += el;
        }
    }
    C.n_route = n;
    for (int i = 0; i < n; i++) {
        strcpy(C.route[i], rr[n - 1 - i]);
    }
    C.local_cseq = C.cseq;
    ESP_LOGI(TAG, "dialog: remote target %s, %d route(s)", C.remote_target, C.n_route);
}

static void on_invite_response(const msg_t *m)
{
    const int code = m->code;
    if (!C.active) {
        if (code >= 200 && C.ack_len) {
            send_to(C.ack_msg, C.ack_len, &s_server, false, " (re-ACK, retransmitted final)");
        }
        return;
    }

    if (code < 200) {
        C.inv_provisional = true;
        if (code > 100 && sip_call_state() == CALL_CALLING && !C.hangup_pending) {
            set_state(CALL_RINGING, code == 183 ? "183 session progress" : "ringing");
        }
        if (code > 100 && sip_call_state() == CALL_RINGING) {
            apply_sdp(m, "early media");
        }
        if (C.hangup_pending && !C.nit_active) {
            start_cancel();
        }
        return;
    }

    if (code < 300) {
        if (C.inv_final >= 200 && C.inv_final < 300) {
            send_to(C.ack_msg, C.ack_len, &s_server, false, " (re-ACK, retransmitted 200)");
            return;
        }
        C.inv_final = code;
        C.inv_provisional = true;
        take_dialog(m);
        send_ack_2xx();
        if (C.hangup_pending) {
            /* Answered while we were hanging up (200 crossed the CANCEL). */
            C.nit_active = false;
            start_bye();
            set_state(CALL_ENDING, "answered after hang up, BYE");
            return;
        }
        apply_sdp(m, "answer");
        C.answer_ms = now_ms();
        C.keepalive_ms = now_ms() + APP_SIP_KEEPALIVE_MS;
        set_state(CALL_IN_CALL, "200 OK");
        return;
    }

    if (C.inv_final >= 300) {
        send_to(C.ack_msg, C.ack_len, &s_server, false, " (re-ACK, retransmitted final)");
        return;
    }
    C.inv_final = code;
    send_ack_non2xx(m);
    if ((code == 401 || code == 407) && !C.hangup_pending) {
        bool stale = false;
        if (take_challenge(m, &C.auth, &stale) && (C.auth_tries == 0 || (stale && C.auth_tries < 3))) {
            C.auth_tries++;
            C.cseq++;
            send_invite();
            return;
        }
        ESP_LOGE(TAG, "authentication failed: SIP user / password do not match the Twilio credential list (run setup again)");
    } else if (code == 403 && C.auth_tries > 0) {
        ESP_LOGE(TAG, "403 after digest auth: Twilio rejected the login (wrong password, or another credential "
                      "list on the domain holds the same username)");
    }
    char why[80];
    if (C.hangup_pending) {
        snprintf(why, sizeof(why), "cancelled: %d %.40s", code, m->reason);
    } else {
        snprintf(why, sizeof(why), "call failed: %d %.40s", code, m->reason);
        C.failed = true;
        C.fail_code = code;
    }
    end_call(why);
}

static void on_nit_response(const msg_t *m)
{
    const int code = m->code;
    if (code < 200) {
        return;
    }
    C.nit_active = false;
    if (strcmp(C.nit_method, "BYE") == 0) {
        bool stale = false;
        if ((code == 401 || code == 407) && C.bye_auth_tries < 2 && take_challenge(m, &C.auth, &stale)) {
            C.bye_auth_tries++;
            start_bye();
            return;
        }
        char why[48];
        if (code < 300) {
            snprintf(why, sizeof(why), "BYE accepted");
        } else {
            snprintf(why, sizeof(why), "BYE answered %d", code);
        }
        end_call(why);
    } else {
        /* CANCEL: on 200 the INVITE finishes with 487, wait for it. */
        if (code >= 300) {
            ESP_LOGW(TAG, "CANCEL rejected (%d), ending locally", code);
            end_call("CANCEL rejected");
        }
    }
}

static void on_response(const msg_t *m)
{
    const char *via = hdr_get(m, "Via", 'v', 0);
    const char *cid = hdr_get(m, "Call-ID", 'i', 0);
    const char *cseq = hdr_get(m, "CSeq", 0, 0);
    if (!via || !cid || !cseq || strcmp(cid, C.call_id) != 0) {
        ESP_LOGW(TAG, "response for an unknown call, ignored");
        return;
    }
    char top[256], branch[64] = "";
    first_elem(via, top, sizeof(top));
    param_get(top, "branch", branch, sizeof(branch));
    const char *method = strchr(cseq, ' ');
    method = method ? method + 1 : "";
    while (*method == ' ') {
        method++;
    }

    if (strcmp(branch, C.inv_branch) == 0 && strcasecmp(method, "INVITE") == 0) {
        /* Only an outbound INVITE response may move this call's public
         * address. REGISTER responses update s_nat_* and leave s_pub_* alone. */
        if (C.active && !C.inbound) {
            learn_nat(m, true);
        }
        on_invite_response(m);
    } else if (C.nit_active && strcmp(branch, C.nit_branch) == 0 && strcasecmp(method, C.nit_method) == 0) {
        on_nit_response(m);
    } else {
        ESP_LOGD(TAG, "stray response (%s), ignored", method);
    }
}

/* Twilio's published signaling ranges, plus the registrar address from the
 * last DNS lookup. A single A record is not enough: another edge in the
 * same region sends the INVITE. */
static bool twilio_signal_from(const struct sockaddr_in *from)
{
    uint8_t ip[4];
    memcpy(ip, &from->sin_addr.s_addr, 4);
    if (call_twilio_signaling_ip(ip)) {
        return true;
    }
    return s_server.sin_port != 0 && s_server.sin_addr.s_addr == from->sin_addr.s_addr;
}

static bool ruri_for_us(const char *ruri)
{
    if (!s_user[0]) {
        (void)reg_load_account();
    }
    char user[40];
    if (!call_sip_uri_user(ruri, user, sizeof(user))) {
        return false;
    }
    return s_user[0] && strcasecmp(user, s_user) == 0;
}

static void log_refused_source(const struct sockaddr_in *from, const char *what)
{
    char ip[16];
    inet_ntoa_r(from->sin_addr, ip, sizeof(ip));
    ESP_LOGW(TAG, "%s from %s refused (not a Twilio signaling address)", what, ip);
}

static void on_request(const msg_t *m, const struct sockaddr_in *from)
{
    const char *cid = hdr_get(m, "Call-ID", 'i', 0);
    bool ours = C.active && cid && strcmp(cid, C.call_id) == 0;
    const call_state_t st = sip_call_state();

    if (strcmp(m->method, "ACK") == 0) {
        char ip[16];
        inet_ntoa_r(from->sin_addr, ip, sizeof(ip));
        if (!(C.inbound && ours)) {
            ESP_LOGI(TAG, "ACK from %s:%u ignored (%s)", ip, (unsigned)ntohs(from->sin_port),
                     C.inbound ? "different Call-ID" : "no inbound call");
        } else {
            /* The INVITE was already checked. An ACK that arrives on the
             * registration flow is the dialog completing, even when a SIP ALG
             * shows a source that is not in Twilio's published ranges. */
            if (!twilio_signal_from(from)) {
                ESP_LOGW(TAG, "ACK from %s:%u is not a known Twilio address; accepting it for this dialog", ip,
                         (unsigned)ntohs(from->sin_port));
            }
            C.acked = true;
            C.ok_len = 0; /* stop retransmitting the 200 */
            if (C.offer_set && C.offer_ip[0] && C.offer_port > 0 && C.offer_port < 65536) {
                rtp_set_remote(C.offer_ip, (uint16_t)C.offer_port);
            }
            ESP_LOGI(TAG, "ACK received from %s:%u, media %s:%u", ip, (unsigned)ntohs(from->sin_port),
                     C.offer_set ? C.offer_ip : "(none)", C.offer_port);
        }
        return;
    }
    if (strcmp(m->method, "OPTIONS") == 0) {
        respond(m, 200, "OK", "Allow: " ALLOW_METHODS "\r\nAccept: application/sdp\r\n", NULL, from);
    } else     if (strcmp(m->method, "BYE") == 0) {
        if (ours) {
            char ip[16];
            inet_ntoa_r(from->sin_addr, ip, sizeof(ip));
            if (!twilio_signal_from(from)) {
                ESP_LOGW(TAG, "BYE from %s:%u is not a known Twilio address; accepting it for this dialog", ip,
                         (unsigned)ntohs(from->sin_port));
            }
            for (int i = 0; i < m->nh; i++) {
                const char *hn = m->h[i].name;
                if (strncasecmp(hn, "Reason", 6) == 0 || strncasecmp(hn, "X-Twilio", 8) == 0) {
                    ESP_LOGW(TAG, "BYE %s: %s", hn, m->h[i].value);
                }
            }
            uint32_t since = C.answer_ms ? (uint32_t)(now_ms() - C.answer_ms) : 0;
            ESP_LOGI(TAG, "BYE for this dialog from %s:%u, %u ms after the answer, acked %s", ip,
                     (unsigned)ntohs(from->sin_port), since, C.acked ? "yes" : "no");
            respond(m, 200, "OK", NULL, NULL, from);
            C.remote_bye = true;
            end_call(st == CALL_IN_CALL ? "remote hung up" : "remote BYE");
        } else {
            respond(m, 481, "Call/Transaction Does Not Exist", NULL, NULL, from);
        }
    } else if (strcmp(m->method, "INVITE") == 0) {
        if (!twilio_signal_from(from)) {
            log_refused_source(from, "INVITE");
            respond(m, 403, "Forbidden", NULL, NULL, from);
        } else if (ours && st == CALL_IN_CALL && !C.inbound) {
            /* Re-INVITE (session refresh or media change): answer with our SDP. */
            apply_sdp(m, "re-INVITE");
            char sdp[512], extra[160];
            build_sdp(sdp, sizeof(sdp));
            sb_t s;
            sb_init(&s, extra, sizeof(extra));
            contact_line(&s);
            sb_printf(&s, "Allow: " ALLOW_METHODS "\r\n");
            respond(m, 200, "OK", extra, sdp, from);
        } else if (C.inbound && ours && (st == CALL_INCOMING || (st == CALL_IN_CALL && !C.acked))) {
            /* Retransmitted INVITE: repeat the last response. */
            if (st == CALL_INCOMING && C.ring_len) {
                send_to(C.ring_msg, C.ring_len, &C.peer, false, " (retransmit 180)");
            } else if (C.ok_len) {
                send_to_ex(C.ok_msg, C.ok_len, &C.peer, true, true, " (retransmit 200)");
            }
        } else if (C.inbound && ours && st == CALL_IN_CALL) {
            apply_sdp(m, "re-INVITE");
            inbound_reinvite(m, from);
        } else if (st == CALL_IDLE) {
            if (!ruri_for_us(m->ruri)) {
                ESP_LOGW(TAG, "INVITE Request-URI is not this phone");
                respond(m, 404, "Not Found", NULL, NULL, from);
            } else {
                inbound_invite(m, from);
            }
        } else {
            respond(m, 486, "Busy Here", NULL, NULL, from);
        }
    } else if (strcmp(m->method, "CANCEL") == 0) {
        if (C.inbound && ours && st == CALL_INCOMING && twilio_signal_from(from)) {
            inbound_cancel(m, from);
        } else if (C.inbound && ours && st == CALL_INCOMING) {
            log_refused_source(from, "CANCEL");
        } else {
            respond(m, 481, "Call/Transaction Does Not Exist", NULL, NULL, from);
        }
    } else {
        respond(m, 501, "Not Implemented", "Allow: " ALLOW_METHODS "\r\n", NULL, from);
    }
}

/* The call's Via, Contact and SDP carry s_local_ip (and the NAT address
 * learned on that network). After a WiFi loss longer than
 * APP_SIP_NET_LOSS_MS, or on a different local IP (the phone joined another
 * saved network), nothing can reach the call any more: end it locally so
 * the phone is free for the next press, which picks up the new address. */
static bool check_network(int64_t now, call_state_t st)
{
    if (st == CALL_ENDING || st == CALL_IDLE || now < C.net_check_ms) {
        return false;
    }
    C.net_check_ms = now + 500;
    char ip[16];
    const char *why = NULL;
    if (wifi_get_ip(ip, sizeof(ip))) {
        C.net_down_ms = 0;
        if (strcmp(ip, s_local_ip) != 0) {
            ESP_LOGW(TAG, "local IP changed (%s -> %s) during the call", s_local_ip, ip);
            why = "network changed during the call";
        }
    } else if (!C.net_down_ms) {
        C.net_down_ms = now;
    } else if (now - C.net_down_ms >= APP_SIP_NET_LOSS_MS) {
        why = "WiFi lost during the call";
    }
    if (!why) {
        return false;
    }
    C.end_kind = END_NETWORK;
    if (!C.inbound) {
        C.failed = C.answer_ms == 0;
    }
    end_inbound_local(why);
    return true;
}

/* Local teardown of an inbound dialog tells Twilio. 480 while still
 * ringing, BYE once we have answered. Then the phone is idle. */
static void end_inbound_local(const char *why)
{
    if (C.inbound && sip_call_state() == CALL_INCOMING) {
        inbound_decline();
        return;
    }
    if (C.inbound && C.answer_ms && !C.remote_bye && !C.nit_active) {
        start_bye();
    }
    end_call(why);
}

static void run_timers(void)
{
    if (!C.active) {
        return;
    }
    const int64_t now = now_ms();
    const call_state_t st = sip_call_state();

    if (check_network(now, st)) {
        return;
    }

    /* INVITE client transaction only. An inbound dialog has inv_start_ms
     * and inv_final left at 0, and must not be torn down by Timer B or
     * have an empty INVITE retransmitted. */
    if (call_invite_retransmit(C.inbound, C.inv_provisional, C.inv_final)) {
        if (now - C.inv_start_ms >= APP_SIP_TIMEOUT_MS) {
            C.failed = true;
            end_call("no response to INVITE (Timer B)");
            return;
        }
        if (C.inv_len > 0 && now >= C.inv_next_ms) {
            send_to(C.inv_msg, C.inv_len, &C.peer, false, " (retransmit)");
            C.inv_interval *= 2;
            C.inv_next_ms = now + C.inv_interval;
        }
    }

    if ((st == CALL_CALLING || st == CALL_RINGING) && now - C.call_start_ms >= APP_SIP_RING_TIMEOUT_MS) {
        C.end_kind = END_RING_TIMEOUT;
        hangup("no answer, ring timeout");
        return;
    }

    /* Call length limit: a clean BYE, then main says "Time's up". */
    if (st == CALL_IN_CALL && C.answer_ms && now - C.answer_ms >= C.max_call_ms) {
        ESP_LOGI(TAG, "call reached the %" PRId64 " min limit, hanging up", C.max_call_ms / 60000);
        C.end_kind = END_TIME_LIMIT;
        hangup("call time limit");
        return;
    }

    /* BYE / CANCEL: Timer E retransmits (capped at T2), Timer F gives up. */
    if (C.nit_active) {
        if (now - C.nit_start_ms >= APP_SIP_TIMEOUT_MS) {
            ESP_LOGW(TAG, "no final response to %s", C.nit_method);
            end_call("transaction timeout");
            return;
        }
        if (now >= C.nit_next_ms) {
            send_to(C.nit_msg, C.nit_len, &C.peer, false, " (retransmit)");
            C.nit_interval = C.nit_interval * 2 > APP_SIP_T2_MS ? APP_SIP_T2_MS : C.nit_interval * 2;
            C.nit_next_ms = now + C.nit_interval;
        }
    }

    if (st == CALL_ENDING && C.ending_deadline_ms && now >= C.ending_deadline_ms) {
        end_call("no final response after CANCEL");
        return;
    }

    if (st == CALL_INCOMING && now - C.call_start_ms >= APP_SIP_IN_RING_MS) {
        ESP_LOGI(TAG, "inbound ring timed out");
        inbound_decline();
        return;
    }
    /* RTP from Twilio means the 200 was received and media has latched, even
     * when the ACK (sent to the Contact URI) has not shown up yet. */
    if (C.inbound && !C.acked && C.answer_ms && rtp_media_received()) {
        C.acked = true;
        C.ok_len = 0;
        ESP_LOGI(TAG, "inbound RTP arrived, dialog confirmed");
    }
    if (C.inbound && C.ok_len && !C.acked && (st == CALL_IN_CALL || st == CALL_ENDING)) {
        if (now - C.ok_start_ms >= APP_SIP_TIMEOUT_MS) {
            ESP_LOGW(TAG, "no ACK to our 200");
            end_inbound_local("no ACK");
            return;
        }
        if (now >= C.ok_next_ms) {
            char ip[16];
            inet_ntoa_r(C.peer.sin_addr, ip, sizeof(ip));
            ESP_LOGI(TAG, "200 retransmit to %s:%u", ip, (unsigned)ntohs(C.peer.sin_port));
            send_to_ex(C.ok_msg, C.ok_len, &C.peer, true, true, " (retransmit 200)");
            C.ok_interval = C.ok_interval * 2 > APP_SIP_T2_MS ? APP_SIP_T2_MS : C.ok_interval * 2;
            C.ok_next_ms = now + C.ok_interval;
        }
    }

    if (st == CALL_IN_CALL && now >= C.keepalive_ms) {
        C.keepalive_ms = now + APP_SIP_KEEPALIVE_MS;
        static const char crlf[] = "\r\n\r\n";
        const struct sockaddr_in *to = C.inbound ? &C.peer : &s_server;
        sendto(s_sock, crlf, 4, 0, (const struct sockaddr *)to, sizeof(*to));
        ESP_LOGD(TAG, "CRLF keepalive");
    }
}

/* ---------------------------------------------------------------------------
 * REGISTER (inbound calls need a binding; outbound calls do not)
 * ------------------------------------------------------------------------- */

typedef struct {
    sip_reg_state_t state;
    char call_id[48];
    char from_tag[12];
    char branch[40];
    uint32_t cseq;
    char msg[1100];
    int len;
    int64_t start_ms;
    int64_t next_ms;
    uint32_t interval;
    int64_t refresh_ms;
    int64_t keepalive_ms;
    int auth_tries;
    auth_t auth;
    int fails;
    bool contact_public;
    bool nat_retried;
    bool txn;             /* a REGISTER is outstanding (refresh stays SIP_REG_OK) */
    char contact_ip[16];     /* Contact host:port last sent in REGISTER */
    uint16_t contact_port;
    uint32_t cfg_gen;
    char bound_ip[16];
    bool saw_down;
} reg_t;

static reg_t R;
static _Atomic int s_reg_state = SIP_REG_OFF;

sip_reg_state_t sip_reg_state(void)
{
    return (sip_reg_state_t)atomic_load(&s_reg_state);
}

static void reg_set(sip_reg_state_t st)
{
    R.state = st;
    atomic_store(&s_reg_state, (int)st);
}

/* Copy the SIP account. A generation change (new password, new setup) makes
 * the next REGISTER go out at once. */
static bool reg_load_account(void)
{
    app_cfg_t *cfg = malloc(sizeof(*cfg));
    if (!cfg) {
        return false;
    }
    config_get(cfg);
    const bool ok = cfg->provisioned && cfg->sip_domain[0] && cfg->sip_user[0] && cfg->sip_pass[0];
    const uint32_t gen = config_generation();
    if (ok) {
        strlcpy(s_domain, cfg->sip_domain, sizeof(s_domain));
        strlcpy(s_user, cfg->sip_user, sizeof(s_user));
        strlcpy(s_pass, cfg->sip_pass, sizeof(s_pass));
        if (gen != R.cfg_gen) {
            R.auth.valid = false;
            R.auth_tries = 0;
            R.refresh_ms = 0;
            R.cfg_gen = gen;
        }
    }
    config_wipe(cfg);
    free(cfg);
    return ok;
}

static bool reg_resolve(void)
{
    if (!wifi_is_connected() || !wifi_get_ip(s_local_ip, sizeof(s_local_ip))) {
        return false;
    }
    health_feed();
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM};
    struct addrinfo *res = NULL;
    char port[8];
    snprintf(port, sizeof(port), "%d", APP_SIP_SERVER_PORT);
    int err = getaddrinfo(s_domain, port, &hints, &res);
    if (err != 0 || !res) {
        if (res) {
            freeaddrinfo(res);
        }
        return false;
    }
    memcpy(&s_server, res->ai_addr, sizeof(s_server));
    freeaddrinfo(res);
    return true;
}

static void reg_fail(const char *why, int wait_ms)
{
    ESP_LOGW(TAG, "REGISTER failed: %s (retry in %d s)", why, wait_ms / 1000);
    R.txn = false;
    reg_set(SIP_REG_FAILED);
    R.fails++;
    R.next_ms = now_ms() + wait_ms;
    R.call_id[0] = '\0';
}

/* with_auth keeps Call-ID and the From tag (the challenge retry, or the
 * second REGISTER that publishes the public Contact). */
static void send_register(bool with_auth)
{
    const bool pub = s_nat_public && s_nat_ip[0] && s_nat_port && stun_addr_is_public(s_nat_ip);
    const char *ip = pub ? s_nat_ip : s_local_ip;
    unsigned port = pub ? s_nat_port : APP_SIP_LOCAL_PORT;
    R.contact_public = pub;
    strlcpy(R.contact_ip, ip, sizeof(R.contact_ip));
    R.contact_port = (uint16_t)port;
    if (!with_auth) {
        char rnd[17];
        rand_hex(rnd, 8);
        snprintf(R.call_id, sizeof(R.call_id), "r%s@%s", rnd, s_local_ip);
        rand_hex(R.from_tag, 4);
        R.cseq = 1 + (esp_random() % 1000);
        R.auth_tries = 0;
        R.nat_retried = false;
    }
    char rnd[17];
    rand_hex(rnd, 8);
    snprintf(R.branch, sizeof(R.branch), "z9hG4bK%s", rnd);

    char uri[128];
    snprintf(uri, sizeof(uri), "sip:%s", s_domain);
    sb_t s;
    sb_init(&s, R.msg, sizeof(R.msg));
    sb_printf(&s, "REGISTER %s SIP/2.0\r\n", uri);
    sb_printf(&s, "Via: SIP/2.0/UDP %s:%d;branch=%s;rport\r\n", s_local_ip, APP_SIP_LOCAL_PORT, R.branch);
    sb_printf(&s, "Max-Forwards: 70\r\n");
    sb_printf(&s, "From: <sip:%s@%s>;tag=%s\r\n", s_user, s_domain, R.from_tag);
    sb_printf(&s, "To: <sip:%s@%s>\r\n", s_user, s_domain);
    sb_printf(&s, "Call-ID: %s\r\n", R.call_id);
    sb_printf(&s, "CSeq: %" PRIu32 " REGISTER\r\n", R.cseq);
    sb_printf(&s, "Contact: <sip:%s@%s:%u>;expires=%d\r\n", s_user, ip, port, APP_SIP_REG_EXPIRES_S);
    sb_printf(&s, "Expires: %d\r\n", APP_SIP_REG_EXPIRES_S);
    if (with_auth && R.auth.valid) {
        add_auth(&s, &R.auth, "REGISTER", uri);
    }
    sb_printf(&s, "Allow: " ALLOW_METHODS "\r\n");
    sb_printf(&s, "User-Agent: " APP_SIP_USER_AGENT "\r\n");
    sb_printf(&s, "Content-Length: 0\r\n\r\n");
    if (s.overflow) {
        reg_fail("REGISTER did not fit", 60000);
        return;
    }
    R.len = (int)s.len;
    R.start_ms = now_ms();
    R.interval = APP_SIP_T1_MS;
    R.next_ms = R.start_ms + R.interval;
    R.txn = true;
    /* A refresh while already registered, including the second REGISTER that
     * publishes the public Contact, stays signed in. Dropping to TRYING
     * blinks every contact lamp in the not-signed-in pattern for the round
     * trip. The first registration, and a retry after a real failure, still
     * show as trying. A final 4xx/5xx or a timeout leaves OK via reg_fail. */
    if (R.state != SIP_REG_OK) {
        reg_set(SIP_REG_TRYING);
    }
    send_to(R.msg, R.len, &s_server, true, NULL);
}

static bool reg_take_response(const msg_t *m)
{
    const char *cid = hdr_get(m, "Call-ID", 'i', 0);
    const char *cseq = hdr_get(m, "CSeq", 0, 0);
    if (!R.call_id[0] || !cid || strcmp(cid, R.call_id) != 0 || !cseq || !strstr(cseq, "REGISTER")) {
        return false;
    }
    learn_nat(m, false);
    const int code = m->code;
    if (code == 401 || code == 407) {
        bool stale = false;
        if (take_challenge(m, &R.auth, &stale) && R.auth_tries < 3) {
            R.auth_tries++;
            R.cseq++;
            send_register(true);
            return true;
        }
        reg_fail("authentication failed", 300000);
        return true;
    }
    if (code >= 200 && code < 300) {
        if (!R.contact_public && s_nat_public && !R.nat_retried) {
            /* Twilio accepted a Contact with our LAN address. Publish the
             * public one from this response before inbound INVITEs can miss. */
            R.nat_retried = true;
            R.cseq++;
            send_register(true);
            return true;
        }
        int sec = APP_SIP_REG_EXPIRES_S;
        const char *ex = hdr_get(m, "Expires", 0, 0);
        if (ex && atoi(ex) >= 30) {
            sec = atoi(ex);
        }
        if (sec > 3600) {
            sec = 3600;
        }
        R.txn = false;
        reg_set(SIP_REG_OK);
        R.fails = 0;
        strlcpy(R.bound_ip, s_local_ip, sizeof(R.bound_ip));
        R.saw_down = false;
        R.refresh_ms = now_ms() + (int64_t)sec * 500;
        R.keepalive_ms = now_ms() + APP_SIP_KEEPALIVE_MS;
        R.call_id[0] = '\0';
        if (!s_nat_public) {
            ESP_LOGW(TAG, "registered, but the NAT address is unknown; incoming calls may not get through");
        }
        ESP_LOGI(TAG, "registered as %s@%s for %d s", s_user, s_domain, sec);
        return true;
    }
    if (code >= 300) {
        char why[40];
        snprintf(why, sizeof(why), "SIP %d", code);
        reg_fail(why, code == 403 || code == 401 ? 300000 : 30000);
    }
    return true;
}

static void reg_keepalive(void)
{
    if (!s_server.sin_port) {
        return;
    }
    /* CRLF on the SIP socket, every APP_SIP_KEEPALIVE_MS (20 s). That is
     * inside a typical 30 s UDP NAT timeout, and it is the same mapping
     * REGISTER created, which is how Twilio's INVITE arrives. The ACK is a
     * separate problem: it is sent to the Contact URI, so that URI has to
     * be this public mapping, not the LAN address. */
    static const char crlf[] = "\r\n\r\n";
    sendto(s_sock, crlf, 4, 0, (const struct sockaddr *)&s_server, sizeof(s_server));
}

static bool stun_resolve(int64_t now)
{
    if (s_stun_resolved) {
        return true;
    }
    if (now < s_stun_retry_ms) {
        return false;
    }
    static const char *const hosts[] = {"stun.l.google.com", "stun.cloudflare.com"};
    static const int ports[] = {19302, 3478};
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM};
    for (int i = 0; i < 2; i++) {
        struct addrinfo *res = NULL;
        char port[8];
        snprintf(port, sizeof(port), "%d", ports[i]);
        int err = getaddrinfo(hosts[i], port, &hints, &res);
        if (err != 0 || !res) {
            if (res) {
                freeaddrinfo(res);
            }
            continue;
        }
        memcpy(&s_stun_srv, res->ai_addr, sizeof(s_stun_srv));
        freeaddrinfo(res);
        s_stun_resolved = true;
        rtp_nat_set_server(&s_stun_srv);
        char ip[16];
        inet_ntoa_r(s_stun_srv.sin_addr, ip, sizeof(ip));
        ESP_LOGI(TAG, "STUN server %s:%d -> %s", hosts[i], ports[i], ip);
        return true;
    }
    s_stun_retry_ms = now + 15000;
    ESP_LOGW(TAG, "STUN server lookup failed, retrying");
    return false;
}

static void stun_send_sip(void)
{
    if (s_sock < 0 || !s_stun_resolved) {
        return;
    }
    uint8_t pkt[20];
    uint8_t txid[12];
    size_t n = stun_binding_request(pkt, sizeof(pkt), txid);
    if (n == 0) {
        return;
    }
    memcpy(s_sip_stun_txid, txid, sizeof(s_sip_stun_txid));
    s_sip_stun_txid_set = true;
    sendto(s_sock, pkt, n, 0, (struct sockaddr *)&s_stun_srv, sizeof(s_stun_srv));
    if (s_stun_wait_until == 0) {
        s_stun_wait_until = now_ms() + 800;
    }
}

/* Binding requests while Wi-Fi is up. Via's public address, once learned,
 * is the mapping toward Twilio and stops the SIP-socket probes. The RTP
 * socket keeps its own probe so SDP m= can name that port. */
static void stun_maintenance(int64_t now)
{
    if (!wifi_is_connected()) {
        return;
    }
    if (!stun_resolve(now)) {
        return;
    }
    if (!s_nat_from_via && now >= s_stun_next_ms) {
        stun_send_sip();
        s_stun_next_ms = now + (s_nat_public ? 30000 : 5000);
    }
    if (now >= s_rtp_stun_next_ms) {
        rtp_nat_probe();
        s_rtp_stun_next_ms = now + 20000;
    }
}

static void nat_take_stun(const uint8_t *buf, size_t n)
{
    if (!s_sip_stun_txid_set || s_nat_from_via) {
        return;
    }
    char ip[16];
    uint16_t port = 0;
    if (!stun_xor_mapped(buf, n, s_sip_stun_txid, ip, sizeof(ip), &port) || !stun_addr_is_public(ip)) {
        return;
    }
    if (s_rport_hint) {
        port = s_rport_hint;
    }
    char prev_ip[16];
    strlcpy(prev_ip, s_nat_ip, sizeof(prev_ip));
    const uint16_t prev_port = s_nat_port;
    nat_set(ip, port, false, false);
    if (R.state == SIP_REG_OK && s_nat_public &&
        (!R.contact_public || strcmp(prev_ip, s_nat_ip) != 0 || prev_port != s_nat_port)) {
        ESP_LOGI(TAG, "NAT: re-REGISTER so the Contact matches %s:%u", s_nat_ip, s_nat_port);
        R.refresh_ms = now_ms();
    }
}

static void nat_forget(void)
{
    s_nat_ip[0] = '\0';
    s_nat_port = 0;
    s_nat_public = false;
    s_nat_from_via = false;
    s_rport_hint = 0;
    s_stun_wait_until = 0;
    s_stun_next_ms = 0;
    s_rtp_stun_next_ms = 0;
}

static void reg_poll(int64_t now)
{
    stun_maintenance(now);
    /* Refresh and the registrar keepalive keep running during a call.
     * They do not DNS-resolve (that would replace s_server) and a REGISTER
     * response updates only s_nat_*, not the live call's s_pub_*. */
    const bool busy = sip_call_state() != CALL_IDLE;
    /* Covers a first registration (TRYING) and a refresh that stayed OK.
     * Retransmits and the timeout run the same way for both. */
    if (R.txn) {
        if (now - R.start_ms >= APP_SIP_TIMEOUT_MS) {
            int wait = 10000;
            for (int i = 0; i < R.fails && i < 5; i++) {
                wait *= 2;
            }
            reg_fail("no response", wait > 300000 ? 300000 : wait);
            return;
        }
        if (now >= R.next_ms && R.len > 0) {
            send_to(R.msg, R.len, &s_server, false, " (retransmit)");
            R.interval = R.interval * 2 > APP_SIP_T2_MS ? APP_SIP_T2_MS : R.interval * 2;
            R.next_ms = now + R.interval;
        }
        return;
    }
    /* Wi-Fi came back, or the phone is on a new address. Register again
     * now instead of waiting out the refresh. During a call, check_network
     * ends it; the register waits until the phone is idle. */
    char ip[16];
    const bool up = wifi_is_connected() && wifi_get_ip(ip, sizeof(ip));
    if (!up) {
        R.saw_down = true;
    } else if (!busy && (R.state == SIP_REG_OK || R.state == SIP_REG_FAILED) &&
               (R.saw_down || (R.bound_ip[0] && strcmp(ip, R.bound_ip) != 0))) {
        ESP_LOGI(TAG, "Wi-Fi is back or the address changed, registering again");
        R.saw_down = false;
        R.refresh_ms = 0;
        R.next_ms = now;
        R.bound_ip[0] = '\0';
        nat_forget();
    }
    if (busy) {
        if (R.state == SIP_REG_OK && s_server.sin_port && s_user[0] && s_domain[0]) {
            if (now >= R.keepalive_ms) {
                R.keepalive_ms = now + APP_SIP_KEEPALIVE_MS;
                reg_keepalive();
            }
            if (now >= R.refresh_ms) {
                send_register(false);
            }
        }
        return;
    }
    if ((R.state == SIP_REG_OK || R.state == SIP_REG_FAILED) && config_generation() != R.cfg_gen) {
        R.refresh_ms = 0;
        R.next_ms = now;
    }
    if (R.state == SIP_REG_OK && now < R.refresh_ms) {
        if (s_server.sin_port && now >= R.keepalive_ms) {
            R.keepalive_ms = now + APP_SIP_KEEPALIVE_MS;
            reg_keepalive();
        }
        return;
    }
    if (R.state == SIP_REG_FAILED && now < R.next_ms) {
        return;
    }
    if (!reg_load_account()) {
        if (R.state != SIP_REG_OFF) {
            reg_set(SIP_REG_OFF);
        }
        R.next_ms = now + 2000;
        return;
    }
    if (!reg_resolve()) {
        reg_fail("cannot reach Twilio", 15000);
        return;
    }
    /* Let the first STUN reply land so the Contact is public on the first
     * REGISTER. 800 ms is one extra round trip; after that, register anyway
     * and refresh when the mapping shows up. */
    if (!s_nat_public && s_stun_wait_until && now < s_stun_wait_until) {
        return;
    }
    send_register(false);
}

/* ---------------------------------------------------------------------------
 * Inbound INVITE (UAS)
 * ------------------------------------------------------------------------- */

/* Response built from the INVITE we saved. From is theirs, To is ours
 * (with our tag). Every Via and every Record-Route is copied in order. */
static void inbound_send(int code, const char *reason, const char *extra, const char *body, char *save, size_t save_cap,
                         int *save_len)
{
    char tmp[2400];
    char *buf = save ? save : tmp;
    size_t cap = save ? save_cap : sizeof(tmp);
    sb_t s;
    sb_init(&s, buf, cap);
    sb_printf(&s, "SIP/2.0 %d %s\r\n", code, reason);
    for (int i = 0; i < C.nvias; i++) {
        sb_printf(&s, "Via: %s\r\n", C.vias[i]);
    }
    sb_printf(&s, "From: %s\r\n", C.dlg_to_hdr);
    sb_printf(&s, "To: %s\r\n", C.from_hdr);
    sb_printf(&s, "Call-ID: %s\r\n", C.call_id);
    sb_printf(&s, "CSeq: %s\r\n", C.in_cseq);
    for (int i = 0; i < C.n_route; i++) {
        sb_printf(&s, "Record-Route: %s\r\n", C.route[i]);
    }
    if (extra) {
        sb_printf(&s, "%s", extra);
    }
    sb_printf(&s, "User-Agent: " APP_SIP_USER_AGENT "\r\n");
    if (body) {
        sb_printf(&s, "Content-Type: application/sdp\r\nContent-Length: %u\r\n\r\n%s", (unsigned)strlen(body), body);
    } else {
        sb_printf(&s, "Content-Length: 0\r\n\r\n");
    }
    if (s.overflow) {
        ESP_LOGE(TAG, "SIP %d did not fit in %u bytes", code, (unsigned)cap);
    }
    if (save_len) {
        *save_len = (int)s.len;
    }
    char ip[16];
    inet_ntoa_r(C.peer.sin_addr, ip, sizeof(ip));
    ESP_LOGI(TAG, "SIP %d to %s:%u (%d Via, %d Record-Route, %u bytes, To %s)", code, ip,
             (unsigned)ntohs(C.peer.sin_port), C.nvias, C.n_route, (unsigned)s.len, C.from_hdr);
    /* The answer Twilio judges. Every header and the SDP are logged. */
    send_to_ex(buf, (int)s.len, &C.peer, true, code == 200 && body != NULL, NULL);
}

/* X-Kidphone-From is set by our Function (the authenticated SIP user, or the
 * STIR-checked PSTN number), not copied from a header the caller sent.
 * on_request has already required a Twilio signaling source. Media starts
 * when the 200 is sent, aimed at the offer address, so a packet that is not
 * from Twilio's media range is still dropped by the RTP receiver. */
static int match_inbound(const msg_t *m, char *who, size_t who_len)
{
    const char *x = hdr_get(m, APP_SIP_FROM_HEADER, 0, 0);
    const char *pai = hdr_get(m, "P-Asserted-Identity", 0, 0);
    const char *from = hdr_get(m, "From", 'f', 0);
    if (!call_allow_caller(x, pai, from, who, who_len)) {
        if (who_len) {
            who[0] = '\0';
        }
        return -1;
    }
    app_cfg_t *cfg = malloc(sizeof(*cfg));
    if (!cfg) {
        return -1;
    }
    config_get(cfg);
    char nums[CFG_MAX_CONTACTS][20];
    for (int i = 0; i < CFG_MAX_CONTACTS; i++) {
        memcpy(nums[i], cfg->contacts[i].number, sizeof(nums[i]));
    }
    if (!s_domain[0]) {
        strlcpy(s_domain, cfg->sip_domain, sizeof(s_domain));
    }
    config_wipe(cfg);
    free(cfg);
    return call_allow_match(who, nums, CFG_MAX_CONTACTS);
}

static void inbound_use_nat(void)
{
    /* The ACK follows this Contact. It has to be the same binding REGISTER
     * published, which is the flow Twilio already uses to deliver the INVITE. */
    if (R.contact_ip[0] && R.contact_port) {
        strlcpy(s_pub_ip, R.contact_ip, sizeof(s_pub_ip));
        s_pub_port = R.contact_port;
        ESP_LOGI(TAG, "inbound Contact is the REGISTER binding %s:%u", s_pub_ip, (unsigned)s_pub_port);
    } else if (s_nat_ip[0]) {
        strlcpy(s_pub_ip, s_nat_ip, sizeof(s_pub_ip));
        s_pub_port = s_nat_port ? s_nat_port : (uint16_t)APP_SIP_LOCAL_PORT;
        ESP_LOGW(TAG, "inbound Contact uses STUN %s:%u (no REGISTER binding yet)", s_pub_ip, (unsigned)s_pub_port);
    } else if (wifi_get_ip(s_local_ip, sizeof(s_local_ip))) {
        strlcpy(s_pub_ip, s_local_ip, sizeof(s_pub_ip));
        s_pub_port = APP_SIP_LOCAL_PORT;
        ESP_LOGW(TAG, "inbound Contact is the LAN address %s:%u", s_pub_ip, (unsigned)s_pub_port);
    }
}

/* Where to send the response: the address the INVITE packet came from.
 * That is the hop that can route it back. A SIP ALG often writes
 * received=<our LAN address> on the top Via; sending the 200 there would
 * address this phone. A public received= that is not the packet source is
 * logged so the next capture shows it, and the packet source is still used. */
static void response_dest(const msg_t *m, const struct sockaddr_in *pkt, struct sockaddr_in *out)
{
    *out = *pkt;
    char pkt_ip[16];
    inet_ntoa_r(pkt->sin_addr, pkt_ip, sizeof(pkt_ip));
    const char *via = hdr_get(m, "Via", 'v', 0);
    char rcv[40] = "";
    char rport[8] = "";
    if (via) {
        char top[VIA_MAX];
        first_elem(via, top, sizeof(top));
        param_get(top, "received", rcv, sizeof(rcv));
        param_get(top, "rport", rport, sizeof(rport));
    }
    int nrr = 0;
    while (hdr_get(m, "Record-Route", 0, nrr)) {
        nrr++;
    }
    ESP_LOGI(TAG, "INVITE from %s:%u, top Via received=%s rport=%s, Record-Route %d, response to %s:%u (packet source)",
             pkt_ip, (unsigned)ntohs(pkt->sin_port), rcv[0] ? rcv : "(none)", rport[0] ? rport : "(none)", nrr, pkt_ip,
             (unsigned)ntohs(pkt->sin_port));
}

static bool inbound_capture(const msg_t *m, const struct sockaddr_in *from)
{
    const char *cid = hdr_get(m, "Call-ID", 'i', 0);
    const char *from_h = hdr_get(m, "From", 'f', 0);
    const char *to_h = hdr_get(m, "To", 't', 0);
    const char *cseq = hdr_get(m, "CSeq", 0, 0);
    if (!cid || !from_h || !to_h || !cseq) {
        return false;
    }
    memset(&C, 0, sizeof(C));
    C.offer_pcmu_pt = -1;
    C.offer_te_pt = -1;
    /* Session id must be a non-empty number. An empty one makes the o= line
     * parse as session-version "IN", and Twilio BYEs immediately after ACK. */
    snprintf(C.sdp_sess, sizeof(C.sdp_sess), "%" PRIu32, 1u + (esp_random() % 1000000000u));
    C.inbound = true;
    C.active = true;
    response_dest(m, from, &C.peer);
    copy_n(C.call_id, sizeof(C.call_id), cid, strlen(cid));
    copy_n(C.dlg_to_hdr, sizeof(C.dlg_to_hdr), from_h, strlen(from_h));
    copy_n(C.in_cseq, sizeof(C.in_cseq), cseq, strlen(cseq));
    C.local_cseq = (uint32_t)strtoul(cseq, NULL, 10);
    char existing[64] = "";
    if (param_get(to_h, "tag", existing, sizeof(existing)) && existing[0]) {
        copy_n(C.from_hdr, sizeof(C.from_hdr), to_h, strlen(to_h));
    } else {
        char tag[12];
        rand_hex(tag, 4);
        snprintf(C.from_hdr, sizeof(C.from_hdr), "%s;tag=%s", to_h, tag);
    }
    const char *v;
    for (int i = 0; i < MAX_VIAS && (v = hdr_get(m, "Via", 'v', i)) != NULL; i++) {
        if (strlen(v) >= sizeof(C.vias[0])) {
            ESP_LOGW(TAG, "Via %d is %u bytes and was truncated", i, (unsigned)strlen(v));
        }
        copy_n(C.vias[C.nvias], sizeof(C.vias[0]), v, strlen(v));
        C.nvias++;
    }
    if (hdr_get(m, "Via", 'v', MAX_VIAS)) {
        ESP_LOGW(TAG, "INVITE has more than %d Via headers; the rest were not copied", MAX_VIAS);
    }
    const char *ct = hdr_get(m, "Contact", 'm', 0);
    if (ct) {
        uri_of(ct, C.remote_target, sizeof(C.remote_target));
    }
    const char *rr;
    for (int i = 0; C.n_route < MAX_ROUTES && (rr = hdr_get(m, "Record-Route", 0, i)) != NULL; i++) {
        const char *p = rr;
        while (*p && C.n_route < MAX_ROUTES) {
            while (*p == ' ' || *p == ',') {
                p++;
            }
            if (!*p) {
                break;
            }
            size_t el = elem_len(p);
            if (el < URI_MAX) {
                copy_n(C.route[C.n_route], sizeof(C.route[0]), p, el);
                C.n_route++;
            }
            p += el;
        }
    }
    C.call_start_ms = now_ms();
    C.max_call_ms = (int64_t)config_max_call_minutes() * 60000;
    return C.nvias > 0;
}

static void mask_who(const char *who, char *out, size_t n)
{
    if (!who || !who[0]) {
        copy_n(out, n, "unknown", 7);
        return;
    }
    if (who[0] != '+') {
        copy_n(out, n, who, strlen(who));
        return;
    }
    size_t len = strlen(who);
    if (len <= 4) {
        copy_n(out, n, who, len);
        return;
    }
    snprintf(out, n, "...%s", who + len - 4);
}

static void inbound_invite(const msg_t *m, const struct sockaddr_in *from)
{
    /* Bedtime declines before any ring state, so the ringer stays quiet
     * and the caller hears nothing from this phone. Contact hours are
     * unchanged: a parent calling outside a contact's window still rings. */
    /* Kid mode only. Grownup is a normal phone: bedtime does not decline. */
    if (!config_is_grownup() && schedule_bedtime_active()) {
        ESP_LOGI(TAG, "inbound during bedtime, declining");
        respond(m, 480, "Temporarily Unavailable", NULL, NULL, from);
        return;
    }
    char who[24];
    const int slot = match_inbound(m, who, sizeof(who));
    char shown[24];
    mask_who(who, shown, sizeof(shown));
    /* 403, and no 180, so this phone does not ring. There is no voicemail
     * to hand the call to. Kid mode is the contact list. Grownup list mode
     * also accepts an approved number. Grownup "any" does not decline. */
    if (slot < 0 && !config_call_in_ok(who)) {
        if (who[0]) {
            config_blocked_note(who);
        }
        ESP_LOGW(TAG, "inbound from %s declined (not allowed), no ring", shown);
        respond(m, 403, "Forbidden", NULL, NULL, from);
        return;
    }
    if (!inbound_capture(m, from)) {
        respond(m, 400, "Bad Request", NULL, NULL, from);
        return;
    }
    atomic_store(&s_contact, slot);
    wifi_power_save_off_now();
    inbound_use_nat();
    rtp_session_begin();
    rtp_nat_probe();
    apply_sdp(m, "inbound offer");
    char why[40];
    if (slot >= 0) {
        snprintf(why, sizeof(why), "inbound button %d", slot + 1);
    } else {
        snprintf(why, sizeof(why), "inbound");
    }
    set_state(CALL_INCOMING, why);
    char extra[180];
    sb_t s;
    sb_init(&s, extra, sizeof(extra));
    contact_line(&s);
    sb_printf(&s, "Allow: " ALLOW_METHODS "\r\n");
    inbound_send(100, "Trying", NULL, NULL, NULL, 0, NULL);
    inbound_send(180, "Ringing", extra, NULL, C.ring_msg, sizeof(C.ring_msg), &C.ring_len);
    if (slot >= 0) {
        ESP_LOGI(TAG, "ringing for %s (button %d)", shown, slot + 1);
    } else {
        ESP_LOGI(TAG, "ringing for %s", shown);
    }
}

static void inbound_decline(void)
{
    if (!C.inbound || sip_call_state() != CALL_INCOMING) {
        return;
    }
    inbound_send(480, "Temporarily Unavailable", NULL, NULL, NULL, 0, NULL);
    end_call("declined");
}

static void inbound_cancel(const msg_t *m, const struct sockaddr_in *from)
{
    respond(m, 200, "OK", NULL, NULL, from);
    inbound_send(487, "Request Terminated", NULL, NULL, NULL, 0, NULL);
    end_call("caller cancelled");
}

static void inbound_answer(void)
{
    if (!C.inbound || sip_call_state() != CALL_INCOMING) {
        return;
    }
    /* The ring already gave STUN time. Wait only if the RTP mapping is
     * still unknown, then send the 200 with that port in SDP. */
    wait_rtp_nat();
    inbound_use_nat();
    char sdp[512];
    build_sdp(sdp, sizeof(sdp));
    char extra[180];
    sb_t s;
    sb_init(&s, extra, sizeof(extra));
    contact_line(&s);
    sb_printf(&s, "Allow: " ALLOW_METHODS "\r\n");
    inbound_send(200, "OK", extra, sdp, C.ok_msg, sizeof(C.ok_msg), &C.ok_len);
    char peer_ip[16];
    inet_ntoa_r(C.peer.sin_addr, peer_ip, sizeof(peer_ip));
    ESP_LOGI(TAG, "answered: 200 to %s:%u, Contact sip:%s@%s:%u", peer_ip, (unsigned)ntohs(C.peer.sin_port),
             s_user, s_pub_ip, (unsigned)s_pub_port);
    if (!stun_addr_is_public(s_pub_ip)) {
        ESP_LOGW(TAG, "answered: Contact is not a public address; Twilio's ACK is sent there");
    }
    /* Symmetric RTP: the first packets open the pinhole Twilio's media will
     * come back through. Do this as soon as the 200 is sent, not after ACK. */
    if (C.offer_set && C.offer_ip[0] && C.offer_port > 0 && C.offer_port < 65536) {
        rtp_set_remote(C.offer_ip, (uint16_t)C.offer_port);
        ESP_LOGI(TAG, "inbound media started at the 200, remote %s:%u", C.offer_ip, C.offer_port);
    }
    C.ok_start_ms = now_ms();
    C.ok_interval = APP_SIP_T1_MS;
    C.ok_next_ms = C.ok_start_ms + C.ok_interval;
    C.answer_ms = C.ok_start_ms;
    C.keepalive_ms = C.ok_start_ms + APP_SIP_KEEPALIVE_MS;
    C.ring_len = 0;
    set_state(CALL_IN_CALL, "answered");
}

static void inbound_reinvite(const msg_t *m, const struct sockaddr_in *from)
{
    char sdp[512], extra[180];
    build_sdp(sdp, sizeof(sdp));
    sb_t s;
    sb_init(&s, extra, sizeof(extra));
    contact_line(&s);
    sb_printf(&s, "Allow: " ALLOW_METHODS "\r\n");
    respond(m, 200, "OK", extra, sdp, from);
}

static void sip_task(void *arg)
{
    (void)arg;
    health_subscribe();
    while (1) {
        health_feed();
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(s_sock, s_rx, RX_BUF_BYTES, 0, (struct sockaddr *)&from, &fl);
        if (n > 0 && stun_is_message((const uint8_t *)s_rx, (size_t)n)) {
            nat_take_stun((const uint8_t *)s_rx, (size_t)n);
        } else if (n > 0) {
            bool blank = true;
            for (int i = 0; i < n && blank; i++) {
                blank = s_rx[i] == '\r' || s_rx[i] == '\n' || s_rx[i] == ' ';
            }
            if (!blank) {
                bool full = (n >= 4 && strncmp(s_rx, "BYE ", 4) == 0) || (n >= 7 && strncmp(s_rx, "INVITE ", 7) == 0);
                log_msg_ex("<<", s_rx, (size_t)n, true, full, NULL);
                msg_t m;
                if (!parse_msg(s_rx, (size_t)n, &m)) {
                    ESP_LOGW(TAG, "unparseable SIP message (%d bytes), ignored", n);
                } else if (m.is_req) {
                    on_request(&m, &from);
                } else if (!reg_take_response(&m)) {
                    on_response(&m);
                }
            }
        }

        cmd_t cmd;
        while (xQueueReceive(s_cmd_q, &cmd, 0) == pdTRUE) {
            if (cmd == CMD_ANSWER) {
                if (sip_call_state() == CALL_INCOMING) {
                    inbound_answer();
                }
            } else if (cmd == CMD_DIAL) {
                if (sip_call_state() == CALL_IDLE) {
                    start_call(-1);
                } else {
                    ESP_LOGW(TAG, "dial ignored, state %s", sip_call_state_name(sip_call_state()));
                }
            } else if (cmd >= CMD_START) {
                if (sip_call_state() == CALL_IDLE) {
                    start_call((int)(cmd - CMD_START));
                } else {
                    ESP_LOGW(TAG, "call start ignored, state %s", sip_call_state_name(sip_call_state()));
                }
            } else {
                hangup("button");
            }
        }

        run_timers();
        reg_poll(now_ms());
    }
}

void sip_start(void)
{
    s_cmd_q = xQueueCreate(8, sizeof(cmd_t));
    assert(s_cmd_q);

    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_sock < 0) {
        ESP_LOGE(TAG, "socket failed: errno %d", errno);
        return;
    }
    struct sockaddr_in local = {0};
    local.sin_family = AF_INET;
    local.sin_port = htons(APP_SIP_LOCAL_PORT);
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s_sock, (struct sockaddr *)&local, sizeof(local)) != 0) {
        ESP_LOGE(TAG, "bind to port %d failed: errno %d", APP_SIP_LOCAL_PORT, errno);
        close(s_sock);
        s_sock = -1;
        return;
    }
    /* Short receive timeout: the same loop also runs commands and timers. */
    struct timeval tv = {.tv_sec = 0, .tv_usec = 20000};
    setsockopt(s_sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    if (!rtp_start()) {
        ESP_LOGE(TAG, "RTP init failed, calls will have no audio");
    }
    /* PSRAM stack: this task uses sockets, not NVS or the flash. */
    if (app_task_create(sip_task, "sip", 12288, NULL, 5, NULL, 0, APP_TASK_PSRAM) != pdPASS) {
        ESP_LOGE(TAG, "SIP task failed (out of PSRAM)");
    }
    ESP_LOGI(TAG, "SIP UA ready: UDP port %d (not 5060, so a SIP ALG on that port does not rewrite Via)",
             APP_SIP_LOCAL_PORT);
}
