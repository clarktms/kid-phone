#include "stun.h"

#include <stdio.h>
#include <string.h>

#include "esp_random.h"

#define STUN_MAGIC          0x2112A442u
#define STUN_BINDING_REQ    0x0001u
#define STUN_BINDING_OK     0x0101u
#define STUN_ATTR_MAPPED    0x0001u
#define STUN_ATTR_XOR_MAPPED 0x0020u

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

bool stun_addr_is_public(const char *dotted)
{
    unsigned a, b, c, d;
    if (!dotted || sscanf(dotted, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) {
        return false;
    }
    if (a > 255 || b > 255 || c > 255 || d > 255) {
        return false;
    }
    if (a == 0 || a == 10 || a == 127 || a >= 224) {
        return false;
    }
    if (a == 192 && b == 168) {
        return false;
    }
    if (a == 172 && b >= 16 && b <= 31) {
        return false;
    }
    if (a == 169 && b == 254) {
        return false;
    }
    /* Carrier-grade NAT. Twilio does not send to this range. */
    if (a == 100 && b >= 64 && b <= 127) {
        return false;
    }
    return true;
}

size_t stun_binding_request(uint8_t *buf, size_t cap, uint8_t txid[12])
{
    if (!buf || cap < 20 || !txid) {
        return 0;
    }
    memset(buf, 0, 20);
    buf[0] = (uint8_t)(STUN_BINDING_REQ >> 8);
    buf[1] = (uint8_t)(STUN_BINDING_REQ & 0xff);
    buf[4] = (uint8_t)(STUN_MAGIC >> 24);
    buf[5] = (uint8_t)(STUN_MAGIC >> 16);
    buf[6] = (uint8_t)(STUN_MAGIC >> 8);
    buf[7] = (uint8_t)(STUN_MAGIC & 0xff);
    uint32_t r0 = esp_random();
    uint32_t r1 = esp_random();
    uint32_t r2 = esp_random();
    memcpy(txid, &r0, 4);
    memcpy(txid + 4, &r1, 4);
    memcpy(txid + 8, &r2, 4);
    memcpy(buf + 8, txid, 12);
    return 20;
}

bool stun_is_message(const uint8_t *buf, size_t len)
{
    if (!buf || len < 20 || (buf[0] & 0xc0) != 0) {
        return false;
    }
    return rd32(buf + 4) == STUN_MAGIC;
}

bool stun_xor_mapped(const uint8_t *buf, size_t len, const uint8_t txid[12], char *ip, size_t ip_len,
                     uint16_t *port)
{
    if (!stun_is_message(buf, len) || !txid || !ip || ip_len < 8 || !port) {
        return false;
    }
    if (rd16(buf) != STUN_BINDING_OK || memcmp(buf + 8, txid, 12) != 0) {
        return false;
    }
    size_t msg_len = rd16(buf + 2);
    if (msg_len > len - 20) {
        msg_len = len - 20;
    }
    const uint8_t *p = buf + 20;
    const uint8_t *end = buf + 20 + msg_len;
    const uint8_t *xor_val = NULL;
    const uint8_t *plain = NULL;
    while (p + 4 <= end) {
        uint16_t typ = rd16(p);
        uint16_t alen = rd16(p + 2);
        const uint8_t *val = p + 4;
        if (val + alen > end) {
            break;
        }
        if (alen >= 8 && val[1] == 0x01) {
            if (typ == STUN_ATTR_XOR_MAPPED) {
                xor_val = val;
            } else if (typ == STUN_ATTR_MAPPED) {
                plain = val;
            }
        }
        uint16_t step = (uint16_t)(4 + ((alen + 3) & ~3));
        if (step < 4) {
            break;
        }
        p += step;
    }
    const uint8_t *val = xor_val ? xor_val : plain;
    if (!val) {
        return false;
    }
    uint16_t mapped_port = rd16(val + 2);
    uint32_t mapped_addr = rd32(val + 4);
    if (val == xor_val) {
        mapped_port ^= (uint16_t)(STUN_MAGIC >> 16);
        mapped_addr ^= STUN_MAGIC;
    }
    if (mapped_port == 0) {
        return false;
    }
    snprintf(ip, ip_len, "%u.%u.%u.%u", (unsigned)((mapped_addr >> 24) & 0xff),
             (unsigned)((mapped_addr >> 16) & 0xff), (unsigned)((mapped_addr >> 8) & 0xff),
             (unsigned)(mapped_addr & 0xff));
    *port = mapped_port;
    return true;
}
