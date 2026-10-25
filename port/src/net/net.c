/*
 * D1055: co-op netplay layer, phase P0 — the transport skeleton.
 *
 * ENet v1.3.17 (port/external/enet/, vendored with its LICENSE.enet; see
 * docs/dev/findings.md D1055) drives everything here. P0 scope: host/client
 * init on a single game-side thread boundary, two channels (0 reliable
 * control / 1 unreliable data), LAN connect by typed address, a
 * connectionless presence query (own magic "GECQP01" + a version byte - NET_MAGIC
 * in net.h, NOT port-net's PDQM\x01), and the connect handshake carrying the full file-level ROM
 * identity (region + ROM file name + size + sha256). Mismatch = refuse at
 * connect with a human-readable reason; the peer sees the reason string.
 *
 * Parser law (architecture note §1.5, Q7 ruling): every peer byte is
 * bounds-checked before use; on error the packet is dropped and logged and
 * the session state stays valid — the process is never aborted/trapped from
 * a bad packet. ENet's own protocol bytes are validated by ENet; this law
 * applies to every byte of every netplay message, connectionless or not.
 *
 * Threading contract: one owning thread (the pre-game main thread in the
 * GE_NETPROBE probe; the game thread from P1). ENet is not thread-safe;
 * nothing here takes a lock.
 */

#include <PR/ultratypes.h>

#include "platform.h"
#include "system.h"
#include "net/net.h"
#include "net/netplay.h"   /* D1056: the P1 payload handlers (MOVE/STATE) */
#include "net/sha256.h"
#include "net/coopdoor.h"   /* D1076 (R1): the door wire handlers */
#include "net/coopmode.h"   /* D1091 (R4): COOP_OBJ / MISSION_END handlers */
#include "net/netchr.h"     /* R2 (D1078): the guard snapshot handler */
#include "enet/enet.h"

/* D38: <string.h> resolves to the decomp stub (no memcmp), so declare the
 * host helpers the port files actually need, the way sha1.c does. */
extern void *memcpy(void *to, const void *from, unsigned long long n);
extern int memcmp(const void *a, const void *b, unsigned long long n);
extern size_t strlen(const char *s);

/* ------------------------------------------------------------------ */
/* state                                                               */
/* ------------------------------------------------------------------ */

static int          s_initialized = 0;
static ENetHost    *s_netHost = NULL;      /* listen server (NULL when idle); named for
                                             mingw inaddr.h's legacy #define s_host
                                             (a BSD in_addr macro, D1055) */
static ENetHost    *s_client = NULL;    /* joining client */
static ENetPeer    *s_clientPeer = NULL;
static ENetAddress  s_serverAddr;       /* typed address the client joined */
static int          s_presenceAnswered = 0;
static int          s_clientState = NET_CLIENT_NONE;
static char         s_refuseReason[NET_REJECT_REASON_MAX];
static struct netRomIdentity s_localId; /* server: our ROM identity */
static int          s_localIdSet = 0;
static struct netRomIdentity s_pendingId; /* client: identity to hand over */
static int          s_pendingIdSet = 0;

/* D1056: the server's accepted peer (the one whose ROM-identity CONNECT
 * was accepted). The netplay layer polls netServerPeerConnected() for the
 * pre-game wait and the mid-game disconnect detection. */
static ENetPeer     *s_serverPeer = NULL;
static int           s_serverPeerConnected = 0;

/* The recon's rate cap (port-net §2.2: 128 KiB/s both ways); ENet 0 = the
 * unlimited default. What the cap actually does, measured in the vendored copy
 * (D1163): host.c:336-400 turns measured peer->outgoingDataTotal into
 * peer->packetThrottleLimit, and protocol.c:1489-1494 applies that throttle in the
 * UNRELIABLE send branch - over the cap, unreliable datagrams (this layer's
 * per-frame MOVE/STATE traffic) are DROPPED, while reliable control packets are
 * queued and resent. So it is an outgoing-loss regulator, not a queue limit, and it
 * says nothing about inbound volume: netServerDrain/netClientDrain take whatever a
 * single service call delivered, bounded only by the socket receive buffer. No
 * inbound message budget is imposed here. */
#define NET_BANDWIDTH (128 * 1024)
/* The listen host's peer slots (enet_host_create's 2nd argument): co-op v1
 * is one client; headroom for the P1 session. */
#define NET_HOST_PEER_COUNT 8

/* ------------------------------------------------------------------ */
/* small wire helpers (big-endian on the wire, host order in the head) */
/* ------------------------------------------------------------------ */

static u16 netU16BE(const u8 *p)
{
    return (u16)(((u16)p[0] << 8) | (u16)p[1]);
}

static u32 netU32BE(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) |
           ((u32)p[2] << 8)  |  (u32)p[3];
}

/* Encode one envelope. Returns the byte count, or 0 on a too-small buffer
 * (a programming error: every caller sizes its buffer for the message).
 * Exported (D1063) so the netplay layer can build its own messages. */
size_t netMsgEncode(u8 *out, size_t cap, u16 kind,
                    const void *payload, u16 payloadLen)
{
    if (cap < NET_MSG_OVERHEAD + (size_t)payloadLen)
        return 0;
    memcpy(out, NET_MAGIC, NET_MAGIC_LEN);
    out[8] = (u8)(kind >> 8);
    out[9] = (u8)(kind & 0xff);
    out[10] = (u8)(payloadLen >> 8);
    out[11] = (u8)(payloadLen & 0xff);
    if (payloadLen)
        memcpy(out + NET_MSG_OVERHEAD, payload, payloadLen);
    return NET_MSG_OVERHEAD + (size_t)payloadLen;
}

/*
 * The envelope parser — the parser law in one place. Every byte is read
 * only after the length that covers it has been checked; on any violation
 * the packet is logged and dropped (return 0) and the caller keeps its
 * state valid. No abort, no trap, no assert: a truncated or garbage packet
 * is an expected input, not a crash.
 */
static int netMsgParse(const u8 *p, size_t n, u16 *kind, u16 *payloadLen,
                       const u8 **payload)
{
    if (n < (size_t)NET_MSG_OVERHEAD) {
        sysLogPrintf(LOG_WARNING,
            "NET: dropping peer message: %u byte(s) < the %d-byte envelope "
            "(truncated; dropped, session kept)", (unsigned)n,
            NET_MSG_OVERHEAD);
        return 0;
    }
    if (memcmp(p, NET_MAGIC, NET_MAGIC_LEN) != 0) {
        /* D1163: this used to read "expected GECQP01\\x03" while NET_MAGIC was 0x07 - a
         * stale version byte in the line an operator reads while diagnosing a refused
         * peer. Name the expected value by reading it from the macro, so this string
         * cannot go stale again (the §D1071/§D1100 stale-comment class). */
        sysLogPrintf(LOG_WARNING,
            "NET: dropping peer message: bad magic (this build expects \"GECQP01\" + "
            "version 0x%02x; dropped, session kept)", (unsigned)(u8)NET_MAGIC[7]);
        return 0;
    }
    *kind = netU16BE(p + 8);
    *payloadLen = netU16BE(p + 10);
    if (n < (size_t)NET_MSG_OVERHEAD + (size_t)*payloadLen) {
        sysLogPrintf(LOG_WARNING,
            "NET: dropping peer message kind %u: declared %u payload byte(s) "
            "but only %u present (truncated; dropped, session kept)",
            (unsigned)*kind, (unsigned)*payloadLen,
            (unsigned)(n - NET_MSG_OVERHEAD));
        return 0;
    }
    *payload = p + NET_MSG_OVERHEAD;
    return 1;
}

/* ASCII-clamp a fixed NUL-padded wire string (the F6 class: a peer string
 * is display-only until P1 and must never carry a signed-index byte).
 * Returns the number of bytes clamped (0 = already clean). */
static int netAsciiClamp(char *s, size_t n)
{
    size_t i;
    int bad = 0;
    s[n - 1] = 0;
    for (i = 0; i < n - 1; i++)
        if ((u8)s[i] >= 0x80) {
            s[i] = '?';
            bad++;
        }
    return bad;
}

/*
 * Parse a CONNECT payload (strictly sized). Returns 0 + logs on a bad
 * size — the caller turns that into a refuse-with-reason.
 */
static int netMsgParseConnect(const u8 *p, u16 payloadLen,
                              struct netRomIdentity *id)
{
    if (payloadLen != NET_CONNECT_PAYLOAD_SIZE) {
        sysLogPrintf(LOG_WARNING,
            "NET: dropping CONNECT message: payload is %u byte(s), expected "
            "%d (malformed; refused)", (unsigned)payloadLen,
            NET_CONNECT_PAYLOAD_SIZE);
        return 0;
    }
    memcpy(id->region, p, NET_ROM_REGION_MAX);
    {
        int bad = netAsciiClamp(id->region, NET_ROM_REGION_MAX);
        memcpy(id->romName, p + NET_ROM_REGION_MAX, NET_ROM_NAME_MAX);
        bad += netAsciiClamp(id->romName, NET_ROM_NAME_MAX);
        if (bad > 0) {
            sysLogPrintf(LOG_WARNING,
                "NET-SAN: identity sanitized: %d non-ASCII byte(s) "
                "clamped to '?' (the handshake decision is unaffected "
                "by the clamp itself)", bad);
        }
    }
    id->size = netU32BE(p + NET_ROM_REGION_MAX + NET_ROM_NAME_MAX);
    memcpy(id->sha256, p + NET_ROM_REGION_MAX + NET_ROM_NAME_MAX + 4, 32);
    return 1;
}

static void netEncodeConnectPayload(u8 *out, const struct netRomIdentity *id)
{
    memcpy(out, id->region, NET_ROM_REGION_MAX);
    memcpy(out + NET_ROM_REGION_MAX, id->romName, NET_ROM_NAME_MAX);
    u8 *q = out + NET_ROM_REGION_MAX + NET_ROM_NAME_MAX;
    q[0] = (u8)(id->size >> 24);
    q[1] = (u8)(id->size >> 16);
    q[2] = (u8)(id->size >> 8);
    q[3] = (u8)(id->size & 0xff);
    memcpy(q + 4, id->sha256, 32);
}

static void netAddrStr(const ENetAddress *a, char *out, size_t n)
{
    /* ENet stores the IP's network-order bytes (7F 00 00 01 for 127.0.0.1)
     * in a host-order u32: set via inet_pton/unix or a raw s_addr copy on
     * win32, so on this LE port the FIRST octet is the LOW byte. Verified
     * against the loopback print (D1055). */
    snprintf(out, n, "%u.%u.%u.%u:%u",
             (unsigned)a->host & 0xff,
             (unsigned)(a->host >> 8) & 0xff,
             (unsigned)(a->host >> 16) & 0xff,
             (unsigned)(a->host >> 24) & 0xff,
             (unsigned)a->port);
}

/* ------------------------------------------------------------------ */
/* server: ROM-identity check + handshake reply                        */
/* ------------------------------------------------------------------ */

static void netSendRefuse(ENetPeer *peer, const char *reason)
{
    u8 msg[NET_MSG_OVERHEAD + NET_REJECT_REASON_MAX];
    size_t n = netMsgEncode(msg, sizeof(msg), NET_MSG_REFUSE,
                            reason, (u16)strlen(reason));
    if (n && peer) {
        ENetPacket *pkt = enet_packet_create(msg, n, ENET_PACKET_FLAG_RELIABLE);
        if (pkt)
            enet_peer_send(peer, NET_CHANNEL_RELIABLE, pkt);
        else
            sysLogPrintf(LOG_ERROR, "NET: cannot allocate the REFUSE packet");
        /* Give the client a moment to read the reason before the reset
         * arrives (loopback: immediate; LAN: the reliable queue holds it). */
        enet_peer_disconnect_later(peer, 1000);
    }
    sysLogPrintf(LOG_WARNING, "NET: refusing connect: %s", reason);
}

static int netIdMatch(const struct netRomIdentity *srv,
                      const struct netRomIdentity *cli,
                      char *reason, size_t reasonCap)
{
    char ah[65], bh[65];
    if (strcmp(srv->region, cli->region) != 0) {
        snprintf(reason, reasonCap,
                 "region mismatch: server=%s client=%s",
                 srv->region, cli->region);
        return 0;
    }
    if (strcmp(srv->romName, cli->romName) != 0) {
        snprintf(reason, reasonCap,
                 "ROM file name mismatch: server='%.40s' client='%.40s'",
                 srv->romName, cli->romName);
        return 0;
    }
    if (srv->size != cli->size) {
        snprintf(reason, reasonCap,
                 "ROM file size mismatch: server=%lu bytes client=%lu bytes",
                 (unsigned long)srv->size, (unsigned long)cli->size);
        return 0;
    }
    if (memcmp(srv->sha256, cli->sha256, 32) != 0) {
        netSha256Hex(srv->sha256, ah);
        netSha256Hex(cli->sha256, bh);
        snprintf(reason, reasonCap,
                 "ROM file sha256 mismatch: server=%s... client=%s...",
                 ah, bh);
        return 0;
    }
    return 1;
}

/* D1164 (netplay review lane #2, F1): session authority. The parser law bounds every
 * byte of a message, and every game-state handler gates on ROLE (s_role == NP_ROLE_HOST,
 * netplayIsHost(), netCoopActive()) - but nothing bounded a game-affecting message to the
 * peer whose ROM identity had actually been verified. The host listens with
 * NET_HOST_PEER_COUNT (8) slots, s_serverPeer is assigned only in the CONNECT branch, and
 * a refused peer is dropped with enet_peer_disconnect_later(..., 1000): about a second,
 * with its unreliable-channel datagrams already in flight. A second peer on the same UDP
 * port - refused or never-handshaked - could therefore drive the live game state: MOVE
 * (the remote seat's pad/camera/position), RESPAWN_REQ (mp_respawn_handler on the remote
 * seat), DOOR_USE (doorActivateWrapper on a real door) and NAME. This gate states the
 * missing law: game state is applied only for the peer that completed the ROM-identity
 * handshake. CONNECT stays open, since that is how a peer becomes the session peer; the
 * connectionless presence query never reaches this function. */
#define NET_MAX_UNAUTH_LOGS 8
static unsigned s_unauthLogged = 0;

static int netServerSessionPeer(ENetPeer *peer, u16 kind)
{
    if (peer != NULL && peer == s_serverPeer)
        return 1;
    if (s_unauthLogged < NET_MAX_UNAUTH_LOGS) {
        char who[64];
        s_unauthLogged++;
        if (peer != NULL)
            netAddrStr(&peer->address, who, sizeof(who));
        else
            snprintf(who, sizeof(who), "(no peer)");
        sysLogPrintf(LOG_WARNING,
            "NET: dropping kind %u from a peer outside the session (%s): this host applies "
            "game state only for the peer that completed the ROM-identity handshake "
            "(session kept; further such drops logged up to %d times)",
            (unsigned)kind, who, NET_MAX_UNAUTH_LOGS);
    }
    return 0;
}

static void netServerHandleReceive(ENetPeer *peer, const u8 *data, size_t n)
{
    u16 kind, payloadLen;
    const u8 *payload;
    char reason[NET_REJECT_REASON_MAX];

    if (!netMsgParse(data, n, &kind, &payloadLen, &payload)) {
        /* Parser law: drop + log + keep the session valid. ENet still owns
         * the connection; nothing here depends on the bad bytes. */
        return;
    }

    switch (kind) {
    case NET_MSG_CONNECT:
        if (!s_localIdSet) {
            snprintf(reason, sizeof(reason),
                     "server has no ROM identity to check against");
            netSendRefuse(peer, reason);
            return;
        }
        if (!netMsgParseConnect(payload, payloadLen, &s_pendingId)) {
            snprintf(reason, sizeof(reason),
                     "malformed CONNECT message (bad payload size; see the "
                     "NET log line above)");
            netSendRefuse(peer, reason);
            return;
        }
        if (!netIdMatch(&s_localId, &s_pendingId, reason, sizeof(reason))) {
            netSendRefuse(peer, reason);
            return;
        }
        {
            u8 msg[NET_MSG_OVERHEAD];
            size_t m = netMsgEncode(msg, sizeof(msg), NET_MSG_ACCEPT, NULL, 0);
            char who[64];
            netAddrStr(&peer->address, who, sizeof(who));
            if (m) {
                ENetPacket *pkt = enet_packet_create(
                    msg, m, ENET_PACKET_FLAG_RELIABLE);
                if (pkt)
                    enet_peer_send(peer, NET_CHANNEL_RELIABLE, pkt);
            }
            sysLogPrintf(LOG_NOTE,
                "NET: handshake accepted: %s (region=%s file=%.40s "
                "size=%lu sha256 match)", who, s_localId.region,
                s_localId.romName, (unsigned long)s_localId.size);
            /* D1056: this peer is the netplay session's client. */
            s_serverPeer = peer;
            s_serverPeerConnected = 1;
        }
        break;

    case NET_MSG_MOVE:
        /* D1056: the per-frame move (unreliable ch1). The envelope is
         * already validated above; the handler bounds-checks its own
         * payload and drops + logs on any violation (parser law). */
        if (!netServerSessionPeer(peer, kind))
            break;
        netplayServerOnMove(payload, payloadLen);
        break;

    case NET_MSG_RESPAWN_REQ:
        /* D1063: the client's dead local player asks the server for a
         * new life (reliable ch0, empty payload). The server -- which
         * owns the remote seat's state -- respawns it and broadcasts the
         * event. The handler bounds-checks the payload (parser law).
         * Without this case the request fell through to the unknown-kind
         * drop and the dead player could never respawn (D1064). */
        if (!netServerSessionPeer(peer, kind))
            break;
        netplayServerOnRespawnReq(payload, payloadLen);
        break;

    case NET_MSG_DOOR_USE:
        /* D1076 (R1): the client's door use request (reliable ch0, [ordinal u16]);
         * the handler validates and bounds-checks (parser law). */
        if (!netServerSessionPeer(peer, kind))
            break;
        netCoopDoorOnUse(payload, payloadLen);
        break;

    case NET_MSG_NAME:
        /* D1065: the client's display name (reliable ch0, the fixed
         * 24-byte ASCII field). The handler bounds-checks the payload
         * (parser law). */
        if (!netServerSessionPeer(peer, kind))
            break;
        netplayServerOnName(payload, payloadLen);
        break;

    case NET_MSG_PRESENCE_QUERY:
    case NET_MSG_PRESENCE_RESPONSE:
        /* Those are connectionless; one on a connected channel is noise. */
        sysLogPrintf(LOG_WARNING,
            "NET: dropping unexpected connectionless kind %u on a "
            "connected channel", (unsigned)kind);
        break;

    case NET_MSG_ACCEPT:
    case NET_MSG_REFUSE:
    case NET_MSG_STAGE_START:
    case NET_MSG_STAGE_END:
    case NET_MSG_NAME_HOST:
    case NET_MSG_SCORES:
    case NET_MSG_DOOR_EVT:
    case NET_MSG_DOOR_KEY:
    case NET_MSG_SNAP:
    case NET_MSG_COOP_OBJ:
    case NET_MSG_MISSION_END:
        sysLogPrintf(LOG_WARNING,
            "NET: dropping client->server kind %u (server-only message)",
            (unsigned)kind);
        break;

    default:
        sysLogPrintf(LOG_WARNING,
            "NET: dropping unknown message kind %u (version mismatch?); "
            "session kept", (unsigned)kind);
        break;
    }
}

/*
 * ENet raw-packet intercept (set on both hosts): the ONLY entry point for
 * connectionless traffic. Our magic is handled here; anything else returns
 * 0 and ENet validates/drops it through its own parser. This is how the
 * presence query reaches the server at all — ENet has no public
 * connectionless send/recv API, so both sides drive the raw socket the
 * same way port-net does with PDQM\x01.
 */
static int ENET_CALLBACK netIntercept(ENetHost *host, ENetEvent *event)
{
    const u8 *d = host->receivedData;
    size_t n = host->receivedDataLength;

    if (n < NET_MAGIC_LEN)
        return 0;  /* shorter than the magic: not ours; ENet decides */
    if (memcmp(d, NET_MAGIC, NET_MAGIC_LEN) != 0)
        return 0;  /* not our magic: ENet validates/drops */

    if (n < (size_t)NET_MSG_OVERHEAD) {
        sysLogPrintf(LOG_WARNING,
            "NET: dropping connectionless message: %u byte(s) carry the "
            "magic but no kind field (truncated; dropped)", (unsigned)n);
        return 1;
    }
    {
        u16 kind = netU16BE(d + 8);
        u16 plen = netU16BE(d + 10);
        if (n < (size_t)NET_MSG_OVERHEAD + (size_t)plen) {
            sysLogPrintf(LOG_WARNING,
                "NET: dropping connectionless kind %u: %u of %u payload "
                "byte(s) present (truncated; dropped)", (unsigned)kind,
                (unsigned)(n - NET_MSG_OVERHEAD), (unsigned)plen);
            return 1;
        }
        if (host == s_netHost) {
            if (kind == NET_MSG_PRESENCE_QUERY && plen == 0) {
                u8 resp[NET_MSG_OVERHEAD];
                ENetBuffer buf;
                char who[64];
                size_t m = netMsgEncode(resp, sizeof(resp),
                                        NET_MSG_PRESENCE_RESPONSE, NULL, 0);
                netAddrStr(&host->receivedAddress, who, sizeof(who));
                if (!m)
                    return 1;
                buf.data = resp;
                buf.dataLength = m;
                sysLogPrintf(LOG_NOTE,
                    "NET: presence query from %s — responding", who);
                enet_socket_send(host->socket, &host->receivedAddress,
                                 &buf, 1);
                return 1;
            }
            sysLogPrintf(LOG_WARNING,
                "NET: dropping unexpected connectionless kind %u at the "
                "host", (unsigned)kind);
            return 1;
        }
        if (kind == NET_MSG_PRESENCE_RESPONSE && plen == 0) {
            s_presenceAnswered = 1;
            sysLogPrintf(LOG_NOTE, "NET: presence response from the server");
            return 1;
        }
        sysLogPrintf(LOG_WARNING,
            "NET: dropping unexpected connectionless kind %u at the client",
            (unsigned)kind);
        return 1;
    }
}

/* ------------------------------------------------------------------ */
/* client: handshake send + event handling                             */
/* ------------------------------------------------------------------ */

static void netClientSendConnect(void)
{
    u8 payload[NET_CONNECT_PAYLOAD_SIZE];
    u8 msg[NET_MSG_OVERHEAD + NET_CONNECT_PAYLOAD_SIZE];
    if (!s_pendingIdSet || !s_clientPeer)
        return;
    netEncodeConnectPayload(payload, &s_pendingId);
    {
        size_t n = netMsgEncode(msg, sizeof(msg), NET_MSG_CONNECT,
                                payload, (u16)sizeof(payload));
        if (!n)
            return;
        ENetPacket *pkt = enet_packet_create(
            msg, n, ENET_PACKET_FLAG_RELIABLE);
        if (pkt)
            enet_peer_send(s_clientPeer, NET_CHANNEL_RELIABLE, pkt);
        else
            sysLogPrintf(LOG_ERROR, "NET: cannot allocate the CONNECT packet");
    }
}

static void netClientHandleReceive(ENetPacket *pkt)
{
    u16 kind, payloadLen;
    const u8 *payload;

    if (!netMsgParse((const u8 *)pkt->data, pkt->dataLength,
                     &kind, &payloadLen, &payload)) {
        /* Parser law: a bad server message is dropped + logged; the
         * session state stays as it was. */
        return;
    }
    switch (kind) {
    case NET_MSG_ACCEPT:
        if (payloadLen != 0) {
            sysLogPrintf(LOG_WARNING,
                "NET: dropping ACCEPT with %u payload byte(s) (expected 0)",
                (unsigned)payloadLen);
            return;
        }
        s_clientState = NET_CLIENT_CONNECTED;
        sysLogPrintf(LOG_NOTE,
            "NET: handshake accepted by the server (ROM identity matched)");
        break;

    case NET_MSG_REFUSE: {
        size_t rn = payloadLen;
        if (rn >= NET_REJECT_REASON_MAX)
            rn = NET_REJECT_REASON_MAX - 1;
        memcpy(s_refuseReason, payload, rn);
        s_refuseReason[rn] = 0;
        netAsciiClamp(s_refuseReason, rn + 1);
        s_clientState = NET_CLIENT_REFUSED;
        sysLogPrintf(LOG_WARNING,
            "NET: server refused the connect: %s", s_refuseReason);
        break;
    }

    case NET_MSG_STATE:
        /* D1056: the server-recorded player state (unreliable ch1). The
         * handler bounds-checks its own payload (parser law). */
        netplayClientOnState(payload, payloadLen);
        break;

    case NET_MSG_RESPAWN_EVT:
        /* D1063: the server set player <id> on a new life (reliable ch0,
         * [playerId u8]); every machine mirrors it by running
         * mp_respawn_handler() for the named player. The handler
         * bounds-checks the payload (parser law). Without this case the
         * event fell through to the unexpected-kind drop and the peer's
         * mirror of the respawned player stayed dead (D1064). */
        netplayClientOnRespawnEvent(payload, payloadLen);
        break;

    case NET_MSG_STAGE_START:
    case NET_MSG_STAGE_END:
        /* D1065: the stage-lifecycle sync (reliable ch0). The handlers
         * bounds-check their own payloads (parser law). */
        if (kind == NET_MSG_STAGE_START)
            netplayClientOnStageStart(payload, payloadLen);
        else
            netplayClientOnStageEnd(payload, payloadLen);
        break;

    case NET_MSG_SCORES:
        /* D1067: the host's MP score tables (reliable ch0). The handler
         * bounds-checks the payload (parser law). */
        netplayClientOnScores(payload, payloadLen);
        break;

    case NET_MSG_DOOR_EVT:
        netCoopDoorOnEvt(payload, payloadLen);   /* D1076 (R1) */
        break;

    case NET_MSG_DOOR_KEY:
        netCoopDoorOnKey(payload, payloadLen);   /* D1076 (R1) */
        break;

    case NET_MSG_SNAP:
        netChrOnSnap(payload, payloadLen);   /* R2 (D1078): one netent part */
        break;

    case NET_MSG_COOP_OBJ:
        netCoopObjOnMsg(payload, payloadLen);   /* R4 (D1091): host objective statuses (stores only) */
        break;

    case NET_MSG_MISSION_END:
        netCoopMissionEndOnMsg(payload, payloadLen);   /* R4 (D1091): stores; the game thread applies */
        break;

    case NET_MSG_NAME_HOST:
        /* D1065: the host's display name (reliable ch0, the fixed
         * 24-byte ASCII field). */
        netplayClientOnNameHost(payload, payloadLen);
        break;

    case NET_MSG_NAME:
    case NET_MSG_DOOR_USE:
        sysLogPrintf(LOG_WARNING,
            "NET: dropping server message of client->server kind %u "
            "(version mismatch?)", (unsigned)kind);
        break;

    default:
        sysLogPrintf(LOG_WARNING,
            "NET: dropping unexpected server message kind %u",
            (unsigned)kind);
        break;
    }
}

/* ------------------------------------------------------------------ */
/* event pumping                                                       */
/* ------------------------------------------------------------------ */

static void netServerEvent(ENetEvent *ev)
{
    switch (ev->type) {
        case ENET_EVENT_TYPE_CONNECT: {
            char who[64];
            netAddrStr(&ev->peer->address, who, sizeof(who));
            sysLogPrintf(LOG_NOTE, "NET: client connected (ENet) from %s",
                         who);
            break;
        }
        case ENET_EVENT_TYPE_RECEIVE:
            netServerHandleReceive(ev->peer, (const u8 *)ev->packet->data,
                                   ev->packet->dataLength);
            enet_packet_destroy(ev->packet);
            break;

        case ENET_EVENT_TYPE_DISCONNECT: {
            char who[64];
            netAddrStr(&ev->peer->address, who, sizeof(who));
            sysLogPrintf(LOG_NOTE, "NET: client disconnected: %s", who);
            if (ev->peer == s_serverPeer) {
                s_serverPeer = NULL;
                s_serverPeerConnected = 0;
            }
            break;
        }
        default:
            break;
    }
}

/* enet_host_check_events only sees the queued incoming events; the main
 * event flow is delivered inline by enet_host_service (see netPoll). */
static void netServerDrain(void)
{
    ENetEvent ev;
    while (enet_host_check_events(s_netHost, &ev) > 0)
        netServerEvent(&ev);
}

static void netClientEvent(ENetEvent *ev)
{
    switch (ev->type) {
        case ENET_EVENT_TYPE_CONNECT:
            s_clientPeer = ev->peer;
            s_clientState = NET_CLIENT_HANDSHAKING;
            sysLogPrintf(LOG_NOTE,
                "NET: connected to the server (ENet); sending the ROM "
                "identity handshake");
            netClientSendConnect();
            break;

        case ENET_EVENT_TYPE_RECEIVE:
            netClientHandleReceive(ev->packet);
            enet_packet_destroy(ev->packet);
            break;

        case ENET_EVENT_TYPE_DISCONNECT:
            if (s_clientPeer == ev->peer)
                s_clientPeer = NULL;
            if (s_clientState == NET_CLIENT_REFUSED) {
                /* The reason was already printed with the REFUSE. */
            } else {
                /* This ENet generation's ENetEvent.data is a 32-bit
                 * enet_uint32 — never carry a 64-bit pointer in it; use
                 * small integer reason codes only. */
                sysLogPrintf(LOG_WARNING,
                    "NET: disconnected (reason code %u)",
                    (unsigned)ev->data);
            }
            s_clientState = NET_CLIENT_DISCONNECTED;
            break;

        default:
            break;
    }
}

/* enet_host_check_events only sees the queued incoming events; the main
 * event flow is delivered inline by enet_host_service (see netPoll). */
static void netClientDrain(void)
{
    ENetEvent ev;
    while (enet_host_check_events(s_client, &ev) > 0)
        netClientEvent(&ev);
}

/* ------------------------------------------------------------------ */
/* public API                                                          */
/* ------------------------------------------------------------------ */

int netInit(void)
{
    if (s_initialized)
        return 0;
    if (enet_initialize() < 0) {
        sysLogPrintf(LOG_ERROR,
            "NET: enet_initialize failed (UDP unavailable?); netplay off");
        return -1;
    }
    s_initialized = 1;
    return 0;
}

static void netTearDownHost(void)
{
    if (s_netHost) {
        enet_host_destroy(s_netHost);
        s_netHost = NULL;
    }
}

static void netTearDownClient(void)
{
    if (s_client) {
        enet_host_destroy(s_client);
        s_client = NULL;
    }
    s_clientPeer = NULL;
}

void netDeinit(void)
{
    netTearDownHost();
    netTearDownClient();
    if (s_initialized) {
        enet_deinitialize();
        s_initialized = 0;
    }
    s_presenceAnswered = 0;
    s_clientState = NET_CLIENT_NONE;
    s_refuseReason[0] = 0;
    s_localIdSet = 0;
    s_pendingIdSet = 0;
    s_serverPeer = NULL;
    s_serverPeerConnected = 0;
}

int netHostStart(u16 port)
{
    ENetAddress any;
    if (netInit() != 0)
        return -1;
    if (s_netHost)
        return -1;
    any.host = ENET_HOST_ANY;
    any.port = port;
    /* the 2nd argument of enet_host_create is the peer COUNT, not the
     * port: co-op v1 is one client, with headroom. */
    s_netHost = enet_host_create(&any, NET_HOST_PEER_COUNT, NET_CHANNEL_COUNT,
                                 8, 0);
    if (!s_netHost) {
        sysLogPrintf(LOG_ERROR, "NET: enet_host_create failed: port %u "
                    "will not bind (in use?)", (unsigned)port);
        return -1;
    }
    s_netHost->intercept = netIntercept;
    enet_host_bandwidth_limit(s_netHost, NET_BANDWIDTH, NET_BANDWIDTH);
    sysLogPrintf(LOG_NOTE,
        "NET: listening on 0.0.0.0:%u — client: join 127.0.0.1:%u (or this "
        "machine's LAN address) with the same ROM",
        (unsigned)port, (unsigned)port);
    return 0;
}

void netHostStop(void)
{
    netTearDownHost();
}

u16 netHostPort(void)
{
    return s_netHost ? s_netHost->address.port : 0;
}

void netSetLocalIdentity(const struct netRomIdentity *id)
{
    if (!id)
        return;
    s_localId = *id;
    s_localIdSet = 1;
}

int netClientStart(void)
{
    ENetAddress any;
    if (netInit() != 0)
        return -1;
    if (s_client)
        return 0;
    any.host = ENET_HOST_ANY;
    any.port = 0;  /* ephemeral */
    /* one peer slot: enet_host_connect fails on a 0-peer host. */
    s_client = enet_host_create(&any, 1, NET_CHANNEL_COUNT, 1, 0);
    if (!s_client) {
        sysLogPrintf(LOG_ERROR, "NET: enet_host_create (client) failed");
        return -1;
    }
    s_client->intercept = netIntercept;
    enet_host_bandwidth_limit(s_client, NET_BANDWIDTH, NET_BANDWIDTH);
    return 0;
}

int netClientConnect(const char *host, u16 port,
                     const struct netRomIdentity *id)
{
    ENetAddress to;
    if (netClientStart() != 0)
        return -1;
    if (s_clientState == NET_CLIENT_CONNECTING ||
        s_clientState == NET_CLIENT_HANDSHAKING ||
        s_clientState == NET_CLIENT_CONNECTED) {
        sysLogPrintf(LOG_ERROR, "NET: already connecting/connected "
                    "(state %d)", (int)s_clientState);
        return -1;
    }
    if (!id) {
        sysLogPrintf(LOG_ERROR, "NET: connect without a ROM identity");
        return -1;
    }
    if (enet_address_set_host_ip(&to, host) != 0) {
        sysLogPrintf(LOG_ERROR, "NET: cannot resolve address '%s'", host);
        return -1;
    }
    to.port = port;
    s_serverAddr = to;
    s_pendingId = *id;
    s_pendingIdSet = 1;
    s_presenceAnswered = 0;
    s_refuseReason[0] = 0;
    {
        ENetPeer *peer = enet_host_connect(s_client, &to,
                                           NET_CHANNEL_COUNT, 0);
        if (!peer) {
            sysLogPrintf(LOG_ERROR, "NET: enet_host_connect failed for %s:%u",
                         host, (unsigned)port);
            return -1;
        }
        s_clientPeer = peer;
        s_clientState = NET_CLIENT_CONNECTING;
        {
            char who[64];
            netAddrStr(&to, who, sizeof(who));
            sysLogPrintf(LOG_NOTE, "NET: joining %s", who);
        }
    }
    return 0;
}

void netClientStop(void)
{
    netTearDownClient();
    s_clientState = NET_CLIENT_NONE;
    s_refuseReason[0] = 0;
}

int netPresenceQuery(const char *host, u16 port)
{
    ENetAddress to;
    u8 q[NET_MSG_OVERHEAD];
    ENetBuffer buf;
    size_t n;
    if (netClientStart() != 0)
        return -1;
    if (enet_address_set_host_ip(&to, host) != 0) {
        sysLogPrintf(LOG_ERROR, "NET: cannot resolve address '%s'", host);
        return -1;
    }
    to.port = port;
    n = netMsgEncode(q, sizeof(q), NET_MSG_PRESENCE_QUERY, NULL, 0);
    if (!n)
        return -1;
    buf.data = q;
    buf.dataLength = n;
    if (enet_socket_send(s_client->socket, &to, &buf, 1) < 0) {
        sysLogPrintf(LOG_ERROR, "NET: presence query send to %s:%u failed",
                     host, (unsigned)port);
        return -1;
    }
    s_presenceAnswered = 0;
    sysLogPrintf(LOG_NOTE, "NET: presence query sent to %s:%u",
                 host, (unsigned)port);
    return 0;
}

/* The badpacket gate's raw garbage sender: connectionless, no magic check
 * on the caller's side — the point is that the PEER's parser law holds. */
int netClientSendRawConnless(const char *host, u16 port,
                             const void *data, u32 len)
{
    ENetAddress to;
    ENetBuffer buf;
    if (netClientStart() != 0)
        return -1;
    if (enet_address_set_host_ip(&to, host) != 0)
        return -1;
    to.port = port;
    buf.data = (enet_uint8 *)data;
    buf.dataLength = len;
    if (enet_socket_send(s_client->socket, &to, &buf, 1) < 0)
        return -1;
    return 0;
}

int netClientSendRaw(u8 channel, const void *data, u32 len)
{
    ENetPacket *pkt;
    if (!s_clientPeer) {
        sysLogPrintf(LOG_ERROR, "NET: raw send with no connected peer");
        return -1;
    }
    pkt = enet_packet_create(data, len, ENET_PACKET_FLAG_RELIABLE);
    if (!pkt)
        return -1;
    if (enet_peer_send(s_clientPeer, channel, pkt) < 0) {
        enet_packet_destroy(pkt);
        return -1;
    }
    return 0;
}

/* D1056: the P1 unreliable senders — the per-frame move (C->S) and the
 * server-recorded state (S->C) ride the unreliable data channel.
 * ENet 1.3 has no UNRELIABLE flag: a packet with no RELIABLE bit is the
 * unreliable one. */
int netClientSendRawUnreliable(const void *data, u32 len)
{
    ENetPacket *pkt;
    if (!s_clientPeer) {
        sysLogPrintf(LOG_ERROR, "NET: unreliable send with no connected peer");
        return -1;
    }
    pkt = enet_packet_create(data, len, 0);
    if (!pkt)
        return -1;
    if (enet_peer_send(s_clientPeer, NET_CHANNEL_UNRELIABLE, pkt) < 0) {
        enet_packet_destroy(pkt);
        return -1;
    }
    return 0;
}

/* D1063: reliable server -> peers (ucmds-that-matter). Same envelope
 * and parser law as netServerSendRawUnreliable(); ENET_PACKET_FLAG_RELIABLE
 * so the respawn event cannot be silently dropped. */
int netServerSendRaw(u8 channel, const void *data, u32 len)
{
    ENetPacket *pkt;

    if (channel >= NET_CHANNEL_COUNT)
        return -1;
    if (!s_serverPeer) {
        sysLogPrintf(LOG_NOTE, "NET: netServerSendRaw with no connected peer; dropped");
        return -1;
    }

    pkt = enet_packet_create(data, len, ENET_PACKET_FLAG_RELIABLE);
    if (!pkt) {
        sysLogPrintf(LOG_NOTE, "NET: enet_packet_create failed (len %u)", (unsigned)len);
        return -1;
    }
    if (enet_peer_send(s_serverPeer, channel, pkt) != 0) {
        enet_packet_destroy(pkt);
        sysLogPrintf(LOG_NOTE, "NET: enet_peer_send (reliable) failed");
        return -1;
    }
    return 0;
}

int netServerSendRawUnreliable(const void *data, u32 len)
{
    ENetPacket *pkt;
    if (!s_serverPeer) {
        sysLogPrintf(LOG_ERROR, "NET: server send with no accepted peer");
        return -1;
    }
    pkt = enet_packet_create(data, len, 0);
    if (!pkt)
        return -1;
    if (enet_peer_send(s_serverPeer, NET_CHANNEL_UNRELIABLE, pkt) < 0) {
        enet_packet_destroy(pkt);
        return -1;
    }
    return 0;
}

/* D1056: 1 while an accepted client is connected (set on the handshake
 * accept, cleared on disconnect / teardown). */
int netServerPeerConnected(void)
{
    return s_serverPeerConnected;
}

void netPoll(void)
{
    ENetEvent ev;
    /* This ENet generation delivers each event inline through the pointer
     * passed to enet_host_service (returning 1 mid-pump); check_events
     * only sees the incoming queue, so the service-delivered event must
     * be handled here and the queue drained as well. */
    if (s_netHost) {
        int r = enet_host_service(s_netHost, &ev, 0);
        if (r < 0) {
            sysLogPrintf(LOG_ERROR,
                "NET: host socket service failed; stopping the host "
                "(the process keeps running)");
            netTearDownHost();
        } else {
            if (r > 0)
                netServerEvent(&ev);
            netServerDrain();
        }
    }
    if (s_client) {
        int r = enet_host_service(s_client, &ev, 0);
        if (r < 0) {
            sysLogPrintf(LOG_ERROR,
                "NET: client socket service failed; stopping the client "
                "(the process keeps running)");
            netTearDownClient();
            s_clientState = NET_CLIENT_DISCONNECTED;
        } else {
            if (r > 0)
                netClientEvent(&ev);
            netClientDrain();
        }
    }
}

int netPresenceAnswered(void)
{
    return s_presenceAnswered;
}

int netClientState(void)
{
    return s_clientState;
}

const char *netGetRefuseReason(void)
{
    return s_refuseReason;
}
