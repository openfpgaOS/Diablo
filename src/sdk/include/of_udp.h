//------------------------------------------------------------------------------
// SPDX-License-Identifier: Apache-2.0
// SPDX-FileType: SOURCE
// SPDX-FileCopyrightText: (c) 2026, ThinkElastic <Think@Elastic.com>
//------------------------------------------------------------------------------

/*
 * of_udp.h -- UDP over the link port: over Wi-Fi through a ChisLink, or between Pockets
 * over a link cable or GBA wireless adapters
 *
 * The OS moves the packets in the background; sending and receiving only touch
 * queues.  The ChisLink has to know the Wi-Fi's name and password already.
 *
 *   of_wifi_info_t w;
 *   while (of_wifi(1, &w) == OF_WIFI_JOINING) ...      show something, wait
 *   if (w.state == OF_WIFI_ON) s = of_udp_open(0);
 *
 * The ChisLink cannot join the Wi-Fi beside a Bluetooth controller.  So the OS lets
 * go of the controller until the Wi-Fi is on, for up to 45 s.  Give it a minute.
 *
 * Addresses are numbers in host order: 192.168.1.20 is 0xC0A80114.
 * Do not call these from an interrupt callback.
 */

#ifndef OF_UDP_H
#define OF_UDP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OF_UDP_MAX      1400    /* bytes in a packet */
#define OF_UDP_SOCKETS  2

enum {
    OF_WIFI_UNSUPPORTED = -1,   /* the OS or the core cannot do it */
    OF_WIFI_NO_ADAPTER  = 0,    /* no ChisLink answers */
    OF_WIFI_OFF         = 1,    /* there is one, nobody asked for Wi-Fi */
    OF_WIFI_JOINING     = 2,
    OF_WIFI_ON          = 3,
};

typedef struct of_wifi_info {
    int32_t  state;             /* OF_WIFI_* */
    uint32_t ip, gateway;       /* 0 until the Wi-Fi is on */
    uint32_t error;             /* last Wi-Fi error, a number of the ESP32 */
    uint32_t losses;            /* how often the ChisLink stopped answering.  If
                                 * it restarted, its sockets are gone: open new
                                 * ones when a connection dies after a loss. */
    uint32_t pad;               /* bit 0: a Bluetooth controller is connected.
                                 * To find faults: bits 1-15 where the driver is
                                 * with it, 16-31 how many reports it sent. */
    uint32_t lost;              /* the last of the losses: opcode, channel, state
                                 * and kind of failure, a byte each */
    uint32_t slips, odd;        /* commands said again or answers lost, without
                                 * a loss; the last word that did not belong */
} of_wifi_info_t;

#include "of_services.h"     /* without a table, as on a PC, all of this fails politely */

/* For of_wifi().  Let the player choose, and use that number from then on or
 * OF_NET_ANY, which keeps the choice.  Without a choice, OF_NET_ANY looks for a
 * ChisLink first, then for the others.
 *   Cable, wireless: OF_WIFI_ON after three seconds even if nobody else is there
 *   yet, so that this one can host.  Everything works as on a small network of its
 *   own.  OF_WIFI_NO_ADAPTER: no wireless adapter, or no Pocket on the cable yet. */
enum {
    OF_NET_ASK      = 0,        /* only the state */
    OF_NET_ANY      = 1,
    OF_NET_CHISLINK = 2,
    OF_NET_CABLE    = 3,        /* OF_WIFI_UNSUPPORTED if the core cannot do it */
    OF_NET_WIRELESS = 4,
    OF_NET_FOUND    = 5,        /* asks what is on the port, and changes nothing.  Returns
                                 * OF_NET_CHISLINK, _CABLE or _WIRELESS, 0 for nothing, -1
                                 * if it is not known.  The OS looked at boot.  Good for the
                                 * first choice in a menu: a cable cannot always be seen,
                                 * and a ChisLink may still wake up. */
};

/* Never waits.  want = 1 turns the Wi-Fi on.  Returns the state. */
static inline int of_wifi(int want, of_wifi_info_t *out)
{
    of_wifi_info_t none = { OF_WIFI_UNSUPPORTED, 0, 0, 0, 0, 0, 0, 0, 0 };

    if (OF_SVC_HAS(wifi))
        return OF_SVC->wifi(want, out);
    if (out)
        *out = none;
    return OF_WIFI_UNSUPPORTED;
}

/* A socket on this port, 0 for any.  Returns 1 or more, or -1.  Needs
 * OF_WIFI_ON.  May take some milliseconds, at most five seconds. */
static inline int of_udp_open(uint16_t port)
{
    return OF_SVC_HAS(udp_open) ? OF_SVC->udp_open(port) : -1;
}

/* Sends what is still queued first. */
static inline void of_udp_close(int sock)
{
    if (OF_SVC_HAS(udp_close))
        OF_SVC->udp_close(sock);
}

/* Returns len, or 0 if the queue is full: the packet is lost, as on any
 * network.  -1: no such socket, or too long.  ip 0xFFFFFFFF is everyone on the
 * local network. */
static inline int of_udp_send(int sock, uint32_t ip, uint16_t port,
                              const void *data, uint32_t len)
{
    return OF_SVC_HAS(udp_send) ? OF_SVC->udp_send(sock, ip, port, data, len) : -1;
}

/* Bytes of the next packet, cut at size.  0: none.  -1: no such socket.  The OS
 * asks the ChisLink for packets only while the app keeps calling this. */
static inline int of_udp_recv(int sock, uint32_t *ip, uint16_t *port,
                              void *data, uint32_t size)
{
    return OF_SVC_HAS(udp_recv) ? OF_SVC->udp_recv(sock, ip, port, data, size) : -1;
}

/* Address of a name ("host.example").  0, or -1.  Waits, at most five seconds. */
static inline int of_resolve(const char *name, uint32_t *ip)
{
    return OF_SVC_HAS(resolve) ? OF_SVC->resolve(name, ip) : -1;
}
#ifdef __cplusplus
}
#endif

#endif /* OF_UDP_H */
