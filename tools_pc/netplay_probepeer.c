/*
 * netplay_probepeer.c — a deliberately hostile ENet peer for the netplay
 * session-authority gate (D1164 F1 evidence).
 *
 * What it is: a third ENet-speaking peer. It connects to a running host's UDP
 * port, NEVER performs the CONNECT / ROM-identity handshake, and pushes
 * valid-envelope game-state messages anyway: MOVE (ch1, unreliable), DOOR_USE
 * (ch0, reliable), RESPAWN_REQ (ch0) and NAME (ch0). This is exactly the
 * shape D1164 F1 describes: the envelope magic and every length are legal, so
 * the parser law lets them through; only the session law is supposed to stop
 * them.
 *
 * It is a test tool, not part of the game: it is not compiled by CMakeLists.txt
 * and it links the vendored ENet static library that the GE_ONLINE build
 * already produces. Build it with (paths as arguments, nothing defaulted to a
 * machine path):
 *
 *   gcc -O2 -I<enet-include> -DPROBE_MAGIC_BYTES=<8 bytes> \
 *       tools_pc/netplay_probepeer.c <libenet.a> -lwinmm -lws2_32 \
 *       -o <out>/netplay_probepeer.exe
 *
 * tools_pc/netplay_f1_probe.sh does that, and it derives PROBE_MAGIC_BYTES
 * from NET_MAGIC in port/include/net/net.h so this probe cannot silently drift
 * behind a wire-version bump: a mismatched magic would be dropped by the
 * PARSER, which would look like the session gate having worked.
 *
 * Usage: netplay_probepeer <addr> <port> <count> <interval-ms> [door-base]
 *
 * Exit codes: 0 = sent everything (the run's verdict comes from the HOST's
 * log, not from this program), 2 = ENet could not connect, 3 = usage error.
 */

#include <enet/enet.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The port's own integer names (include/PR/ultratypes.h is a game header and
 * this tool deliberately does not pull the game's include tree in). */
typedef unsigned char  u8;
typedef unsigned short u16;
typedef signed char    s8;

#ifndef PROBE_MAGIC_BYTES
#error "build with -DPROBE_MAGIC_BYTES=0x47,0x45,... (the 8 wire magic bytes; see tools_pc/netplay_f1_probe.sh)"
#endif

#define PROBE_OVERHEAD 12

/* Message kinds — mirror port/include/net/netplay.h (kept as literals so this
 * file needs none of the game headers). */
#define KIND_MOVE         6
#define KIND_RESPAWN_REQ  8
#define KIND_STAGE_UNUSED 10
#define KIND_NAME         12
#define KIND_DOOR_USE     17

/* MOVE dirty bits — mirror NET_MOVE_* in port/include/net/netplay.h. */
#define MOVE_STICKX 0x02
#define MOVE_POS    0x40

static const u8 kMagic[8] = { PROBE_MAGIC_BYTES };

static size_t probeEncode(u8 *buf, size_t cap, u16 kind, const u8 *payload, u16 len)
{
    if (cap < (size_t)PROBE_OVERHEAD + len)
        return 0;
    memcpy(buf, kMagic, sizeof(kMagic));
    buf[8]  = (u8)(kind >> 8);
    buf[9]  = (u8)(kind & 0xff);
    buf[10] = (u8)(len >> 8);
    buf[11] = (u8)(len & 0xff);
    if (len)
        memcpy(buf + PROBE_OVERHEAD, payload, len);
    return (size_t)PROBE_OVERHEAD + len;
}

static void putU16(u8 *p, u16 v)
{
    p[0] = (u8)(v >> 8);
    p[1] = (u8)(v & 0xff);
}

static void putF32BE(u8 *p, float v)
{
    /* Big-endian on the wire, from whatever this host is. */
    const u8 *raw = (const u8 *)&v;
    p[0] = raw[3];
    p[1] = raw[2];
    p[2] = raw[1];
    p[3] = raw[0];
}

int main(int argc, char **argv)
{
    const char *addr;
    unsigned port, count, intervalMs, doorBase;
    ENetHost *cli;
    ENetPeer *peer;
    ENetEvent ev;
    int connected = 0;
    unsigned sentMove = 0, sentDoor = 0, sentRespawn = 0, sentName = 0;
    unsigned i;
    u16 seq = 1;

    if (argc < 5) {
        fprintf(stderr,
                "usage: netplay_probepeer <addr> <port> <count> <interval-ms> [door-base]\n"
                "  hostile third peer: sends MOVE/DOOR_USE/RESPAWN_REQ/NAME with valid\n"
                "  magic and no CONNECT handshake. Verdict comes from the host log.\n");
        return 3;
    }
    addr       = argv[1];
    port       = (unsigned)strtoul(argv[2], NULL, 10);
    count      = (unsigned)strtoul(argv[3], NULL, 10);
    intervalMs = (unsigned)strtoul(argv[4], NULL, 10);
    doorBase   = (argc > 5) ? (unsigned)strtoul(argv[5], NULL, 10) : 0u;
    if (count == 0 || intervalMs == 0 || port == 0) {
        fprintf(stderr, "netplay_probepeer: port/count/interval must be non-zero\n");
        return 3;
    }

    if (enet_initialize() != 0) {
        fprintf(stderr, "netplay_probepeer: enet_initialize failed\n");
        return 2;
    }
    cli = enet_host_create(NULL, 1, 2, 0, 0);
    if (cli == NULL) {
        fprintf(stderr, "netplay_probepeer: enet_host_create failed\n");
        enet_deinitialize();
        return 2;
    }
    {
        ENetAddress address;
        address.port = (enet_uint16)port;
        /* Numeric address only: no DNS, no hostname in the tool's output. */
        if (enet_address_set_host(&address, addr) != 0) {
            fprintf(stderr, "netplay_probepeer: bad address '%s'\n", addr);
            enet_host_destroy(cli);
            enet_deinitialize();
            return 3;
        }
        peer = enet_host_connect(cli, &address, 2, 0);
        if (peer == NULL) {
            fprintf(stderr, "netplay_probepeer: enet_host_connect failed\n");
            enet_host_destroy(cli);
            enet_deinitialize();
            return 2;
        }
        if (enet_host_service(cli, &ev, 3000) > 0 &&
            ev.type == ENET_EVENT_TYPE_CONNECT) {
            connected = 1;
            printf("PROBE: connected to %s:%u (ENet level only; no CONNECT handshake)\n",
                   addr, port);
        } else {
            fprintf(stderr, "PROBE: no ENet connect from %s:%u (is the host listening?)\n",
                    addr, port);
            enet_peer_reset(peer);
            enet_host_destroy(cli);
            enet_deinitialize();
            return 2;
        }
    }

    for (i = 0; i < count; i++) {
        u8 buf[64];
        size_t n;

        /* MOVE — the per-frame sample a real client sends: full-right stick
         * plus an absolute position far from anything legal, on the
         * UNRELIABLE channel (the channel a real client's moves ride). */
        {
            u8 pl[24];
            u16 len = 0;
            putU16(pl + len, seq++); len += 2;
            putU16(pl + len, (u16)(MOVE_STICKX | MOVE_POS)); len += 2;
            pl[len++] = (u8)(s8)127;                 /* stickX: full right */
            putF32BE(pl + len, 99999.0f + (float)i); len += 4;
            putF32BE(pl + len, 99999.0f);            len += 4;
            putF32BE(pl + len, 99999.0f);            len += 4;
            putU16(pl + len, 0xFFFFu);               len += 2;  /* tile: none */
            n = probeEncode(buf, sizeof(buf), KIND_MOVE, pl, len);
            if (n && enet_peer_send(peer, 1, enet_packet_create(buf, n, 0)) == 0)
                sentMove++;
        }

        /* DOOR_USE — reliable channel, a plausible door ordinal. */
        {
            u8 pl[2];
            putU16(pl, (u16)((doorBase + i) % 16u));
            n = probeEncode(buf, sizeof(buf), KIND_DOOR_USE, pl, 2);
            if (n && enet_peer_send(peer, 0,
                    enet_packet_create(buf, n, ENET_PACKET_FLAG_RELIABLE)) == 0)
                sentDoor++;
        }

        /* RESPAWN_REQ — reliable, empty payload. */
        if ((i % 4) == 0) {
            n = probeEncode(buf, sizeof(buf), KIND_RESPAWN_REQ, NULL, 0);
            if (n && enet_peer_send(peer, 0,
                    enet_packet_create(buf, n, ENET_PACKET_FLAG_RELIABLE)) == 0)
                sentRespawn++;
        }

        /* NAME — the fixed 24-byte display name. If this ever lands, the host
         * HUD/status shows PEEROUTSIDESESSION: that is the loudest tell. */
        if (i == 0 || (i % 20) == 0) {
            static const char name24[24] = "PEEROUTSIDESESSION\0\0\0\0\0"; /* 18 + 4 NUL + terminator = 23 <= 24 */
            n = probeEncode(buf, sizeof(buf), KIND_NAME, (const u8 *)name24, 24);
            if (n && enet_peer_send(peer, 0,
                    enet_packet_create(buf, n, ENET_PACKET_FLAG_RELIABLE)) == 0)
                sentName++;
        }

        /* Drain whatever the host sends back (STATE/SNAP/DOOR_EVT...). */
        while (enet_host_service(cli, &ev, 0) > 0) {
            if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
                fprintf(stderr, "PROBE: host disconnected us after %u sent packets\n",
                        sentMove + sentDoor + sentRespawn + sentName);
                connected = 0;
                break;
            }
        }
        if (!connected)
            break;
        if (intervalMs) {
            /* Sleep by servicing the host, so reliable acks keep flowing. */
            unsigned slept = 0;
            while (slept < intervalMs) {
                unsigned chunk = (intervalMs - slept > 25u) ? 25u : (intervalMs - slept);
                int r = enet_host_service(cli, &ev, (enet_uint32)chunk);
                slept += chunk;
                if (r > 0 && ev.type == ENET_EVENT_TYPE_DISCONNECT) {
                    fprintf(stderr, "PROBE: host disconnected us (after %u packets)\n",
                            sentMove + sentDoor + sentRespawn + sentName);
                    connected = 0;
                    break;
                }
            }
            if (!connected)
                break;
        }
    }

    printf("PROBE: sent move=%u door=%u respawn=%u name=%u (no CONNECT sent)\n",
           sentMove, sentDoor, sentRespawn, sentName);

    enet_peer_reset(peer);
    enet_host_destroy(cli);
    enet_deinitialize();
    return 0;
}
