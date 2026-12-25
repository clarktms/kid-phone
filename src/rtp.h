/*
 * RTP media for one call: PCMU (payload type 0), 8 kHz, 20 ms frames of
 * 160 bytes, one UDP socket used for both directions (symmetric RTP).
 *
 * Audio side (audio task, core 1):
 *   rtp_audio_tx_push()  mu-law bytes from the mic path, any chunk size
 *   rtp_audio_rx_pull()  mu-law bytes for the earpiece, from the jitter buffer
 * Network side (two tasks on core 0): the sender drains a stream buffer in
 * 160-byte frames, the receiver fills the jitter buffer.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lwip/sockets.h"

#define RTP_FRAME_BYTES 160 /* 20 ms of PCMU at 8 kHz */

/* Bind the media socket and start the sender and receiver tasks. */
bool rtp_start(void);

/* Local media port (for the SDP m= line when the public mapping is unknown). */
uint16_t rtp_local_port(void);

/* STUN server the media socket probes. The SIP task resolves it. */
void rtp_nat_set_server(const struct sockaddr_in *server);

/* One Binding request from the RTP socket, unless a call is already sending.
 * The receiver task stores the mapped address. */
void rtp_nat_probe(void);

/* Public address of the RTP socket, from the last STUN reply. */
bool rtp_nat_endpoint(char *ip, size_t ip_len, uint16_t *port);

/* New call: fresh SSRC, sequence and timestamp, cleared jitter buffer and
 * stats. Incoming packets are accepted from now on; nothing is sent until
 * rtp_set_remote(). */
void rtp_session_begin(void);

/* Remote media address from the SDP (dotted IPv4). Enables sending. May be
 * called again (183 then 200) with the same or a new address. */
void rtp_set_remote(const char *ip, uint16_t port);

/* Stop sending and receiving, log final stats. */
void rtp_session_end(void);

/* Audio task side. Push never blocks (drops when full). Pull always fills
 * n bytes. A missing frame or brief underrun repeats the last good frame
 * with a short fade; longer gaps become mu-law silence (0xFF). */
void rtp_audio_tx_push(const uint8_t *ulaw, size_t n);
void rtp_audio_rx_pull(uint8_t *ulaw, size_t n);

/* True once any PCMU packet has arrived in the current session (early media
 * or answer). Before that the earpiece plays local ringback while ringing. */
bool rtp_media_received(void);
