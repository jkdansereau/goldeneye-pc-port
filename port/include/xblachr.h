/*
 * XBLA HD characters (port/src/xblachr.c): Dab's character path on GoldenEye's
 * model tree. Parity map section 5.
 */
#ifndef XBLACHR_H
#define XBLACHR_H

enum {
    XBC_SK_BASE, XBC_SK_BACK, XBC_SK_NECK, XBC_SK_POSITION,
    XBC_SK_LF_SHOULDER, XBC_SK_LF_ELBOW, XBC_SK_LF_WRIST,
    XBC_SK_RT_SHOULDER, XBC_SK_RT_ELBOW, XBC_SK_RT_WRIST,
    XBC_SK_LF_HIP, XBC_SK_LF_KNEE, XBC_SK_LF_ANKLE,
    XBC_SK_RT_HIP, XBC_SK_RT_KNEE, XBC_SK_RT_ANKLE,
    XBC_SK_COUNT
};

#define XBC_MAXMTX 64

/* D942, Dab struct beanrig (the rest half): each Bean bone's joint on the
 * model, its matrix, and every joint's rest by matrix */
struct XbcRig {
    int have[XBC_SK_COUNT];
    float joint[XBC_SK_COUNT][3];
    int mtx[XBC_SK_COUNT];
    int hasrest[XBC_MAXMTX];
    float rest[XBC_MAXMTX][3];
    int badlimb, badcount, missing;   /* why not, for the log */
    /* D943, the fit (Dab beanFitRig / beanFitPalette): each bone's turn onto
     * the rig, its linear map (turn + stretch, or the branch fit), the figure's
     * scale, and per matrix the palette entry (3 rows of 4) that takes a Bean
     * vertex (at the rig's scale) into that matrix's own space */
    float rot[XBC_SK_COUNT][3][3];
    float lin[XBC_SK_COUNT][3][3];
    float scale;
    int haspal[XBC_MAXMTX];
    float pal[XBC_MAXMTX][12];
};

/* Dab beanBoneNameIs: a pose bone's name is the joint's, or the joint's with a
 * suffix of '_' 'W' 'P' 'R' 'E' only. -1 when it is none of them. */
int xblaChrSkelOf(const char *name);

/* Dab beanFitRig (+ beanFitPalette): from Bean's bind per joint. 1 on success. */
int xblaChrFit(struct XbcRig *rig, const float bind[XBC_SK_COUNT][3], const int *havebind);

/* Dab beanRigFromModel for a character body header (ModelFileHeader *): 1 when
 * every joint was found. */
int xblaChrRig(const void *obj, struct XbcRig *rig);
const char *xblaChrSkelName(int sk);

/* GE_XBCHRRIG=1: the first time a character header is drawn, its rig is logged. */
void xblaChrDebugNode(const void *obj);

/* D944: the list to draw for a character body's DL node (model.c): the body
 * skinned (on the first node drawn), nothing (its other nodes), the node's own
 * list (the neck under a separate head), or NULL - not an HD body. Off unless
 * GE_XBCHARS=1. */
void *xblaChrNodeGdl(const void *model, const void *node, const void *orig, const void *base,
                     Gfx **gdl, int fading);
/* 1 when header obj draws as an HD body: its N64 translucent lists are skipped */
int xblaChrModelIsHd(const void *obj);
/* D1003: model headers GoldenEye loads as copies of an original's (the
 * intro's Bond, his head and his gun, bondview2.c solo_char_load) */
void xblaChrNoteCopy(const void *copy, const void *orig);
const void *xblaChrCanon(const void *obj);

#endif
