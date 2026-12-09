/*
 * STUN binding request / XOR-MAPPED-ADDRESS (RFC 5389), plus a check for
 * addresses that must not be published in a SIP Contact or SDP c= line.
 * No sockets here: the caller sends the request and feeds the reply back.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* True for a globally routable IPv4 address. Private, loopback, link-local,
 * CGNAT (100.64/10) and multicast are not. */
bool stun_addr_is_public(const char *dotted);

/* Write a 20-byte Binding request. txid receives the 12-byte transaction id. */
size_t stun_binding_request(uint8_t *buf, size_t cap, uint8_t txid[12]);

/* First two bits clear and the RFC 5389 magic cookie present. */
bool stun_is_message(const uint8_t *buf, size_t len);

/* Success response whose transaction id matches, with an IPv4 mapped address.
 * Prefers XOR-MAPPED-ADDRESS, then MAPPED-ADDRESS. */
bool stun_xor_mapped(const uint8_t *buf, size_t len, const uint8_t txid[12], char *ip, size_t ip_len,
                     uint16_t *port);
