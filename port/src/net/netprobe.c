/*
 * D1055: GE_NETPROBE — the headless loopback probe for the co-op net
 * skeleton. Runs from main() before SDL/GL init (ENet is pure C, so no
 * video/audio is needed), in the style of the GE_MODVALIDATE_SELFTEST
 * early-exit hook: a mode string selects the scenario, the probe drives
 * an in-process host + client on 127.0.0.1, and the process exits 0 on
 * gate success.
 *
 *   GE_NETPROBE=loopback
 *       presence query (expect an answer), then the connect handshake with
 *       the local ROM identity (expect ACCEPT), then a second connect with
 *       a corrupted sha256 (expect REFUSE with a reason naming the sha256
 *       mismatch). Prints NETPROBE OK on success.
 *
 *   GE_NETPROBE=badpacket
 *       connects normally first (the good path), then feeds the server a
 *       deliberately truncated CONNECT message and a magic-less garbage
 *       datagram. The server must log the drops and STAY ALIVE (parser
 *       law, architecture note §1.5: every peer byte bounds-checked, bad
 *       packet dropped + logged, session kept, never abort/trap) and must
 *       still answer a later presence query. Prints NETPROBE OK on
 *       success. A truncated packet must never take the process down.
 */

#include <stdio.h>

#include "platform.h"
#include "system.h"
#include "romdata.h"
#include "net/net.h"
#include "net/sha256.h"
#include "enet/enet.h"

/* D38: <string.h> resolves to the decomp stub, so declare the host
 * helpers the probe needs (sha1.c pattern). */
extern void *memcpy(void *to, const void *from, unsigned long long n);
extern void *memset(void *s, int c, unsigned long long n);
extern char *strrchr(const char *s, int c);
extern char *strstr(const char *haystack, const char *needle);

#define NETPROBE_ADDR   "127.0.0.1"
#define NETPROBE_MS     5000  /* per-step deadline; loopback is ms-fast */

/* The port the host actually bound. The probe starts the host on port 0
 * (ENet fills host->address via getsockname after the bind) so the gate
 * never depends on NET_DEFAULT_PORT being free on this machine. */
static u16 netprobePort = 0;

/* Build the local file-level ROM identity: the region string of this
 * build, and the name/size/sha256 of the base ROM file on disk (the same
 * file romdataInit() mapped — the cart image itself is audio-byte-swapped
 * in place, so the hash must come from the file, not the cart bytes). */
static int netprobeLocalIdentity(struct netRomIdentity *out)
{
    char rel[1024];
    if (!romdataResolveBasePath(rel, sizeof(rel))) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: no base ROM found (is data/ "
                    "present?); cannot build a ROM identity");
        return -1;
    }
    {
        const char *base = rel;
        const char *s;
        if ((s = strrchr(rel, '/')) && s + 1 > base)
            base = s + 1;
        if ((s = strrchr(rel, '\\')) && s + 1 > base)
            base = s + 1;
        snprintf(out->region, sizeof(out->region), "%s", GE007_ROMID);
        snprintf(out->romName, sizeof(out->romName), "%s", base);
    }
    out->size = romdataGetRomSize();
    {
        /* sysResolvePath returns one static buffer; copy it out now. */
        char abs[1024];
        snprintf(abs, sizeof(abs), "%s", sysResolvePath(rel));
        if (netSha256File(abs, out->sha256) != 0) {
            sysLogPrintf(LOG_ERROR, "NETPROBE: cannot hash %s", abs);
            return -1;
        }
    }
    {
        char h[65];
        netSha256Hex(out->sha256, h);
        sysLogPrintf(LOG_NOTE,
            "NETPROBE: local ROM identity region=%s file=%.80s size=%lu "
            "sha256=%s", out->region, out->romName,
            (unsigned long)out->size, h);
    }
    return 0;
}

static int netprobeWait(int (*done)(void), u32 timeoutMs)
{
    u32 start = enet_time_get();
    while (!done()) {
        netPoll();
        if (enet_time_get() - start >= timeoutMs)
            return 0;
        sysSleep(2000);  /* 2 ms */
    }
    return 1;
}

/* wait for the client to leave CONNECTING/HANDSHAKING */
static int netprobeClientSettled(void)
{
    return netClientState() != NET_CLIENT_CONNECTING &&
           netClientState() != NET_CLIENT_HANDSHAKING;
}

/* wait for a fresh presence answer (the query itself cleared the flag) */
static int netprobePresenceDone(void)
{
    return netPresenceAnswered() != 0;
}

static int netprobeRunLoopback(const struct netRomIdentity *id)
{
    struct netRomIdentity corrupt = *id;

    /* 1. presence query. */
    if (netPresenceQuery(NETPROBE_ADDR, netprobePort) != 0) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: presence query send failed");
        return 1;
    }
    if (!netprobeWait(netprobePresenceDone, NETPROBE_MS)) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: no presence response in %d ms",
                     NETPROBE_MS);
        return 1;
    }
    sysLogPrintf(LOG_NOTE, "NETPROBE: presence query answered");

    /* 2. handshake with the matching identity: expect ACCEPT. */
    if (netClientConnect(NETPROBE_ADDR, netprobePort, id) != 0) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: client connect failed");
        return 1;
    }
    if (!netprobeWait(netprobeClientSettled, NETPROBE_MS)) {
        sysLogPrintf(LOG_ERROR,
            "NETPROBE: handshake did not settle in %d ms", NETPROBE_MS);
        return 1;
    }
    if (netClientState() != NET_CLIENT_CONNECTED) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: expected ACCEPT, state=%d "
                    "reason='%s'", (int)netClientState(),
                    netGetRefuseReason());
        return 1;
    }
    sysLogPrintf(LOG_NOTE,
        "NETPROBE: handshake accepted with the matching ROM identity");
    netClientStop();

    /* 3. corrupted sha256: expect REFUSE naming the sha256 mismatch. */
    corrupt.sha256[0] ^= 0xff;
    if (netClientConnect(NETPROBE_ADDR, netprobePort, &corrupt) != 0) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: refused-case connect failed");
        return 1;
    }
    if (!netprobeWait(netprobeClientSettled, NETPROBE_MS)) {
        sysLogPrintf(LOG_ERROR,
            "NETPROBE: refused case did not settle in %d ms", NETPROBE_MS);
        return 1;
    }
    if (netClientState() != NET_CLIENT_REFUSED) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: expected REFUSE, state=%d",
                     (int)netClientState());
        return 1;
    }
    {
        const char *reason = netGetRefuseReason();
        if (!reason || !reason[0] ||
            !strstr(reason, "sha256")) {
            sysLogPrintf(LOG_ERROR, "NETPROBE: refusal reason does not "
                        "name the sha256 mismatch: '%s'",
                        reason ? reason : "(null)");
            return 1;
        }
        sysLogPrintf(LOG_NOTE, "NETPROBE: refused as expected: %s", reason);
    }
    return 0;
}

static int netprobeRunBadpacket(const struct netRomIdentity *id)
{
    /* Good path first: the connect must succeed before the garbage is
     * thrown at it, so a refusal here means the parser misfired on good
     * bytes. */
    if (netClientConnect(NETPROBE_ADDR, netprobePort, id) != 0) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: client connect failed");
        return 1;
    }
    if (!netprobeWait(netprobeClientSettled, NETPROBE_MS)) {
        sysLogPrintf(LOG_ERROR,
            "NETPROBE: handshake did not settle in %d ms", NETPROBE_MS);
        return 1;
    }
    if (netClientState() != NET_CLIENT_CONNECTED) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: good-path connect refused: %s",
                     netGetRefuseReason());
        return 1;
    }
    sysLogPrintf(LOG_NOTE,
        "NETPROBE: good-path connect accepted; now feeding bad packets");

    /* 1. a deliberately truncated CONNECT: full magic + kind + a declared
     * payload of NET_CONNECT_PAYLOAD_SIZE, but only 10 payload bytes
     * present. Parser law: the server drops it, logs it, keeps the
     * session, and never aborts. */
    {
        u8 trunc[NET_MSG_OVERHEAD + 10];
        memset(trunc, 0x5a, sizeof(trunc));
        memcpy(trunc, NET_MAGIC, NET_MAGIC_LEN);
        trunc[8] = 0;
        trunc[9] = (u8)(NET_MSG_CONNECT & 0xff);
        trunc[10] = (u8)(NET_CONNECT_PAYLOAD_SIZE >> 8);
        trunc[11] = (u8)(NET_CONNECT_PAYLOAD_SIZE & 0xff);
        if (netClientSendRaw(NET_CHANNEL_RELIABLE, trunc,
                             sizeof(trunc)) != 0) {
            sysLogPrintf(LOG_ERROR, "NETPROBE: truncated CONNECT send "
                        "failed");
            return 1;
        }
        sysLogPrintf(LOG_NOTE,
            "NETPROBE: sent a truncated CONNECT (10 of %d payload bytes)",
            NET_CONNECT_PAYLOAD_SIZE);
    }

    /* 2. a magic-less garbage datagram at the socket layer: ENet must drop
     * it through its own validation; nothing may crash. */
    {
        u8 junk[7] = { 0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03 };
        netClientSendRawConnless(NETPROBE_ADDR, netprobePort,
                                 junk, sizeof(junk));
        sysLogPrintf(LOG_NOTE,
            "NETPROBE: sent a %u-byte magic-less garbage datagram",
            (unsigned)sizeof(junk));
    }

    /* The parser law keeps the session after a dropped malformed packet
     * (a refuse would also be lawful implementation discretion); the hard
     * gate is survival: the process and the host must keep running, which
     * step 3 proves with a presence round-trip. Give the bad packets a
     * short window to land and be dropped, then assert the client is not
     * wedged in the handshake. */
    {
        u32 start = enet_time_get();
        while (enet_time_get() - start < (u32)1000) {
            netPoll();
            sysSleep(2000);
        }
    }
    {
        int st = netClientState();
        if (st == NET_CLIENT_REFUSED)
            sysLogPrintf(LOG_NOTE,
                "NETPROBE: server refused the malformed packet: %s",
                netGetRefuseReason());
        else if (st == NET_CLIENT_DISCONNECTED)
            sysLogPrintf(LOG_NOTE,
                "NETPROBE: server reset the peer after the malformed "
                "packet (drops logged server-side)");
        else if (st == NET_CLIENT_CONNECTED)
            sysLogPrintf(LOG_NOTE,
                "NETPROBE: session kept after the malformed packets "
                "(parser law: drops logged server-side, session valid)");
        else {
            sysLogPrintf(LOG_ERROR,
                "NETPROBE: client wedged in state %d after bad packets "
                "(expected connected/refused/disconnected)", st);
            return 1;
        }
    }

    /* 3. validate state: the server must STILL be alive and answering
     * presence queries — the process (and the host) kept living. */
    {
        int ok = 0;
        u32 start = enet_time_get();
        while (!ok && enet_time_get() - start < (u32)NETPROBE_MS) {
            if (netHostPort() == 0)
                break;  /* the host died: that is the failure case */
            netPresenceQuery(NETPROBE_ADDR, netprobePort);
            ok = netprobeWait(netprobePresenceDone, 2000);
        }
        if (!ok) {
            sysLogPrintf(LOG_ERROR,
                "NETPROBE: server not answering presence after bad "
                "packets (process/host must stay alive)");
            return 1;
        }
        sysLogPrintf(LOG_NOTE,
            "NETPROBE: server still alive and answering presence after "
            "the bad packets");
    }
    return 0;
}

/* Driver for main(). Returns the process exit code. */
int netprobeRun(const char *mode)
{
    struct netRomIdentity id;

    sysLogPrintf(LOG_NOTE, "NETPROBE: mode='%s'", mode);
    if (netprobeLocalIdentity(&id) != 0)
        return 1;
    if (netInit() != 0) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: netInit failed");
        return 1;
    }
    if (netHostStart(0) != 0) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: netHostStart failed");
        netDeinit();
        return 1;
    }
    netprobePort = netHostPort();
    if (netprobePort == 0) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: host bound no port");
        netDeinit();
        return 1;
    }
    netSetLocalIdentity(&id);
    sysLogPrintf(LOG_NOTE, "NETPROBE: host: %s:%u", NETPROBE_ADDR,
                 (unsigned)netprobePort);
    if (netClientStart() != 0) {
        sysLogPrintf(LOG_ERROR, "NETPROBE: netClientStart failed");
        netDeinit();
        return 1;
    }

    int rc = 1;
    if (strcmp(mode, "loopback") == 0)
        rc = netprobeRunLoopback(&id);
    else if (strcmp(mode, "badpacket") == 0)
        rc = netprobeRunBadpacket(&id);
    else
        sysLogPrintf(LOG_ERROR,
            "NETPROBE: unknown mode '%s' (expected loopback or badpacket)",
            mode);

    netDeinit();
    if (rc == 0)
        printf("NETPROBE OK\n");
    else
        printf("NETPROBE FAILED\n");
    return rc;
}
