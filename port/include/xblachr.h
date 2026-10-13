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
};

/* Dab beanRigFromModel for a character body header (ModelFileHeader *): 1 when
 * every joint was found. */
int xblaChrRig(const void *obj, struct XbcRig *rig);
const char *xblaChrSkelName(int sk);

/* GE_XBCHRRIG=1: the first time a character header is drawn, its rig is logged. */
void xblaChrDebugNode(const void *obj);

#endif
