#ifndef PORT_NET_NET_H
#define PORT_NET_NET_H

/*
 * D1055: co-op netplay layer — the transport envelope and its laws.
 *
 * Status note (2026-10-26, supersedes the "phase P0 — transport skeleton
 * only" wording this header carried since D1055, which the tree outgrew):
 * P1 (input relay + the server-side remote sim), P2 (the fenced `src/game`
 * co-op hooks), P3 (`NET_MSG_STAGE_START` / `_END`, stage syncids, peer
 * names) and R1-R4 (doors, guards, objects, objectives + the mission report)
 * have all landed. The layer is experimental and deliberately unshipped —
 * v0.7.0 ships no netplay artifact (leakage gate: 0 net strings / 0 net
 * symbols / 0 net compile units in every faithful build). Current scope and
 * open items live in docs/ROADMAP.md §8 and §8a.
 *
 * What exists: ENet host/client init driven from one game-side thread
 * boundary, two channels (0 = reliable control, 1 = unreliable data), LAN
 * connect by typed address, a connectionless presence query (own magic, not
 * port-net's PDQM\x01), and a connect handshake carrying the full file-level
 * ROM identity (region string + ROM file name + size + sha256). A mismatch
 * is refused at connect with a human-readable reason.
 *
 * Session law (OWED, §8a): the parser law below bounds every *byte* a peer
 * sends; nothing bounds the *number* of requests a peer may issue. What has
 * landed is idempotence, not a budget — the stage launch and the follow path
 * refuse a request naming a stage this side is already in or already loading
 * (D1169, D1170), and the host sends the mission end once per stage
 * (`s_reportSentStage`, D1091). A per-session rate/queue limit for repeated
 * *distinct* requests is not implemented, and it is the reason a `GE_ONLINE`
 * preview build is not a release artifact.
 *
 * Parser law (architecture note §1.5): every peer byte is bounds-checked
 * before use; on error the packet is dropped and logged and the session
 * state is validated — the process is never abort()/trap()'d from a bad
 * packet. See netMsgParse()/netMsgParseConnect() in port/src/net/net.c.
 *
 * Threading: the contract is written in port/include/net/netplay.h (the
 * pre-game main thread boots the session; the per-frame work runs on the game
 * thread from netplay_playback_handler, with the sched-thread input publish
 * ordered by the message-queue mutex). ENet is not thread-safe; no call
 * below takes a lock beyond that ordering.
 */

#include <PR/ultratypes.h>
#include <stddef.h>   /* size_t (the envelope builder's signature) */

#ifdef __cplusplus
extern "C" {
#endif

/* Port 27101: the architecture note's choice (port-net uses 27100, the
 * security-held PR #141 stack used 27007 — avoid both). */
#define NET_DEFAULT_PORT 27101

/* ENet channel map (host channelLimit is NET_CHANNEL_COUNT). */
#define NET_CHANNEL_RELIABLE  0   /* control: handshake, ucmds-that-matter */
#define NET_CHANNEL_UNRELIABLE 1  /* data: per-frame moves (P1) */
#define NET_CHANNEL_COUNT     2

/* Wire envelope, big-endian: [magic 8][kind u16][payloadLen u16][payload].
 * The magic is this port's own ("GECQP01" + a version byte), NOT port-net's
 * PDQM\x01 — presence packets must not be interchangeable between ports.
 * The version byte rejects a mismatched peer at connect ("bad magic"). */
/* R2 (D1078): version byte 0x05 -- NET_MOVE_ACK + NET_MSG_SNAP (0x04 = D1074 tile ordinals). */
/* D1074: version byte 0x03 — the tile-ordinal fields on STATE / MOVE-POS and the RESPAWN_EVT pad field (0x02 = the D1073 STAGE_START mode/difficulty fields). */
/* D1079: version byte 0x06 -- STAGE_START gains the stage RNG seed (+4 bytes). */
/* R4 (D1091): version byte 0x07 -- NET_MSG_COOP_OBJ + NET_MSG_MISSION_END. */
#define NET_MAGIC "GECQP01\x07"
#define NET_MAGIC_LEN 8
#define NET_MSG_OVERHEAD 12   /* magic + kind + payloadLen */

enum {
    NET_MSG_PRESENCE_QUERY = 1,    /* C->S connectionless, empty payload */
    NET_MSG_PRESENCE_RESPONSE = 2, /* S->C connectionless, empty payload */
    NET_MSG_CONNECT = 3,           /* C->S reliable ch0: rom identity */
    NET_MSG_ACCEPT = 4,            /* S->C reliable ch0, empty payload */
    NET_MSG_REFUSE = 5             /* S->C reliable ch0: reason string */
};

#define NET_ROM_REGION_MAX 24  /* "ntsc-final" / "pal-final" / "jpn-final" */
#define NET_ROM_NAME_MAX   80
#define NET_REJECT_REASON_MAX 128
#define NET_CONNECT_PAYLOAD_SIZE \
    (NET_ROM_REGION_MAX + NET_ROM_NAME_MAX + 4 + 32)

/* File-level ROM identity: the region the build will load, and the ROM file
 * the game will load (name + size + sha256 of the file on disk). */
struct netRomIdentity {
    char region[NET_ROM_REGION_MAX];
    char romName[NET_ROM_NAME_MAX];
    u32  size;
    u8   sha256[32];
};

/* Client session results (queried by the probe; P1 polls from the game
 * thread). The refuse reason is ASCII, NUL-terminated, ready to print. */
enum {
    NET_CLIENT_NONE = 0,     /* no connect issued */
    NET_CLIENT_CONNECTING,   /* enet_host_connect in flight / ENet handshake */
    NET_CLIENT_HANDSHAKING,  /* CONNECT sent, awaiting ACCEPT/REFUSE */
    NET_CLIENT_CONNECTED,    /* ACCEPT received */
    NET_CLIENT_REFUSED,      /* REFUSE received (reason in netGetRefuseReason) */
    NET_CLIENT_DISCONNECTED  /* peer reset/reset-by-server/lost */
};

int  netInit(void);          /* enet_initialize; 0 on success */
void netDeinit(void);        /* tears down host + client + enet_deinitialize */

/* Server side. Returns 0 on success, -1 if the port will not bind.
 * The host prints its typed address so a client can type it in. */
int  netHostStart(u16 port);
void netHostStop(void);
u16  netHostPort(void);
/* The server's own ROM identity for the handshake check; valid once
 * netSetLocalIdentity() has run. */
void netSetLocalIdentity(const struct netRomIdentity *id);

/* Client side. netClientConnect(): resolve "host" (name or dotted quad)
 * and start the connect: ENet connection, then the ROM-identity
 * handshake. Returns 0 once the connect is queued, -1 on bad
 * address/init. netClientStart() creates the client host (0 on
 * success, -1 if the ENet init/create fails). */
int  netClientStart(void);
int  netClientConnect(const char *host, u16 port,
                      const struct netRomIdentity *id);
void netClientStop(void);

/* Connectionless presence query to a typed address (port-net's PDQM shape,
 * our magic). The answer is recorded and observable via
 * netPresenceAnswered(). */
int  netPresenceQuery(const char *host, u16 port);

/* Pump both hosts (0-ms service) and dispatch events/state. Call in a
 * loop from the owning thread; the probe bounds it with a deadline.
 * ENet generation note (D1055): events are delivered inline through the
 * enet_host_service pointer and are NOT queued for check_events, so all
 * event handling happens inside this function. */
void netPoll(void);

/* Observables. */
int   netPresenceAnswered(void);
int   netClientState(void);
const char *netGetRefuseReason(void);  /* "" until a REFUSE arrives */
/* D1056: 1 while an accepted client is connected (set on the handshake
 * accept, cleared on disconnect / teardown). The netplay layer polls it
 * for the pre-game wait and the mid-game disconnect detection. */
int   netServerPeerConnected(void);
/* Send raw bytes over the client's reliable channel (the probe's
 * badpacket gate feeds a deliberately truncated handshake through here). */
int   netClientSendRaw(u8 channel, const void *data, u32 len);
/* D1056: the P1 unreliable senders -- the per-frame move (C->S) and the
 * server-recorded state (S->C) ride the unreliable data channel. */
int   netClientSendRawUnreliable(const void *data, u32 len);
int   netServerSendRawUnreliable(const void *data, u32 len);
/* D1063: the RELIABLE server sender -- ucmds-that-matter (the respawn
 * event) to every connected peer, same envelope as the unreliable one. */
int   netServerSendRaw(u8 channel, const void *data, u32 len);
/* Envelope builder (shared by the layer's message constructors):
 * NET_MSG_OVERHEAD header + payload, big-endian. Returns the byte count
 * or 0 if the payload would not fit (logged; parser law: no abort). */
size_t netMsgEncode(u8 *out, size_t cap, u16 kind,
                    const void *payload, u16 payloadLen);
/* Send raw bytes connectionless to a typed address (the badpacket gate's
 * garbage at the socket layer; no magic is required of the caller — the
 * peer's parser law is what is under test). */
int   netClientSendRawConnless(const char *host, u16 port,
                               const void *data, u32 len);

/* The GE_NETPROBE headless loopback probe (port/src/net/netprobe.c):
 * mode "loopback" or "badpacket"; returns the process exit code (0 = gate
 * passed). Runs before SDL/GL init, from the pre-game main thread. */
int   netprobeRun(const char *mode);

#ifdef __cplusplus
}
#endif

#endif /* PORT_NET_NET_H */
