#ifndef PORT_NET_NETHASH_H
#define PORT_NET_NETHASH_H

/*
 * D1073: the state-hash desync tool (GE_ONLINE only, log only -- no wire
 * surface). GE_NETHASH=<n> logs one NETHASH line every n in-stage frames:
 *
 *   NETHASH seq=<n> stage=<id> players=<h> doors=<h> chrs.discrete=<h>
 *           chrs.pos=<x,y,z/...> objs=<h> objectives=<h>
 *
 * <h> is FNV-1a (32-bit) over canonical little-endian fields in setup order
 * (no pointers, no padding). GE_NETHASH=<n> samples once per n STATE seqs
 * (~n frames) and stamps the bucket base seq. chrs.pos is a quantized position list, not a
 * hash: tools_pc/netplay_hashdiff.py reports its max error. The host stamps
 * its last published STATE seq; the client stamps the last host seq it
 * applied. Join the two logs on seq.
 */

#ifdef __cplusplus
extern "C" {
#endif

/* Called once per game frame from netplayFrameHook while a session is live.
 * seq = the STATE sequence to stamp; isHost selects the player order. */
void netHashFrame(unsigned seq, int isHost, int inStage);

#ifdef __cplusplus
}
#endif

#endif
