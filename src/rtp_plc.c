#include "rtp_plc.h"

#include <string.h>

#include "app_config.h"
#include "g711.h"

void rtp_prime_reset(rtp_prime_t *p)
{
    p->prime = APP_JB_PRIME_FRAMES;
    p->clean_frames = 0;
}

void rtp_prime_on_underrun(rtp_prime_t *p)
{
    if (p->prime < APP_JB_PRIME_MAX_FRAMES) {
        p->prime++;
    }
    p->clean_frames = 0;
}

void rtp_prime_on_good_frame(rtp_prime_t *p)
{
    if (p->prime <= APP_JB_PRIME_FRAMES) {
        p->clean_frames = 0;
        return;
    }
    p->clean_frames++;
    if (p->clean_frames >= APP_JB_PRIME_DECAY_FRAMES) {
        p->prime--;
        p->clean_frames = 0;
    }
}

void rtp_plc_reset(rtp_plc_t *p)
{
    memset(p->last, 0xff, sizeof(p->last));
    p->have_last = false;
    p->conceal_n = 0;
}

void rtp_plc_note_good(rtp_plc_t *p, const uint8_t *frame)
{
    memcpy(p->last, frame, RTP_PLC_FRAME);
    p->have_last = true;
    p->conceal_n = 0;
}

bool rtp_plc_begin_conceal(rtp_plc_t *p)
{
    if (!p->have_last || p->conceal_n >= APP_JB_PLC_MAX_FRAMES) {
        return false;
    }
    p->conceal_n++;
    return true;
}

void rtp_plc_fade(const uint8_t *last, int conceal_idx, size_t frame_off,
                  uint8_t *out, size_t n)
{
    /* Two concealed frames span 320 samples. Gain falls from 1 to 0 across
     * that span so the second frame is quieter than the first. */
    const int total = APP_JB_PLC_MAX_FRAMES * RTP_PLC_FRAME;
    int base = conceal_idx * RTP_PLC_FRAME + (int)frame_off;
    for (size_t i = 0; i < n; i++) {
        int pos = base + (int)i;
        int gain = total - pos;
        if (gain < 0) {
            gain = 0;
        }
        int16_t pcm = g711_ulaw_decode(last[frame_off + i]);
        pcm = (int16_t)((pcm * gain) / total);
        out[i] = g711_ulaw_encode(pcm);
    }
}

bool rtp_frame_quiet(const uint8_t *ulaw, size_t n)
{
    if (n == 0) {
        return true;
    }
    uint32_t sum = 0;
    for (size_t i = 0; i < n; i++) {
        int16_t pcm = g711_ulaw_decode(ulaw[i]);
        sum += (uint32_t)(pcm < 0 ? -pcm : pcm);
    }
    return (sum / n) < (uint32_t)APP_JB_QUIET_MEAN_ABS;
}

void rtp_catchup_reset(rtp_catchup_t *c)
{
    c->waited = 0;
}

bool rtp_catchup_should_skip(rtp_catchup_t *c, int depth, int prime, bool quiet)
{
    if (depth <= prime + APP_JB_CATCHUP_SLACK) {
        c->waited = 0;
        return false;
    }
    if (quiet) {
        c->waited = 0;
        return true;
    }
    c->waited++;
    if (c->waited >= APP_JB_CATCHUP_WAIT) {
        c->waited = 0;
        return true;
    }
    return false;
}
