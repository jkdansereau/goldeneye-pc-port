/*
 * Drop-in mod support — runtime layer (mod-loader M1, C3' design).
 * See port/include/rommod.h for the layout contract and the
 * vanilla-untouched gate. The manifest (mod.json) is emitted by
 * tools_pc/modprepare.py; every per-mod artifact is data.
 */

#include <stdlib.h>
#include <string.h>

/* D38/D1134: <stdlib.h> above resolves to the decomp's N64 stub, so the host allocator is
 * declared here -- with size_t instead of the `unsigned long long` spelling that matched
 * Windows' size_t only (AppleClang's size_t is `unsigned long`, so the mismatch is a
 * conflicting-types error there, and -fpermissive is gated to GNU). snprintf/remove stay
 * declared here because this TU pulls in no <stdio.h>. */
extern void *malloc(size_t size);
extern void  free(void *ptr);
extern void *calloc(size_t n, size_t size);
extern int   snprintf(char *str, size_t maxsize, const char *format, ...);
extern int   remove(const char *path);   /* M2 step B: delete the temp mod ROM */

#include "platform.h"
#include "system.h"
#include "fs.h"
#include "romdata.h"  /* M3: romdataResolveBasePath (stamp check pre-romdataInit) */
#include "rommod.h"
#include "romconvert.h" /* M2 step B: romConvertImportMod */
#include "rompatch.h"   /* M2 step B: drop-in patch decoder (xdelta/BPS/IPS) */
#include "modarchive.h" /* D1049: .zip/.7z mod import */
#include "modvalidate.h" /* D1050: per-class content validators */
#include "portaddr.h"   /* D971: cart address -> host pointer */
#include "sha1.h"       /* M3: base-ROM compat stamp */
#include "config.h"
#include "video.h"  /* M4 Rule-2 (D992): videoPresetIsActive (Original N64 preset) */
#include <dirent.h>
#ifndef _WIN32
#include <unistd.h>   /* D1134: rmdir() for the mod staging-tree cleanup (Windows gets it from platform.h) */
#endif
#include <strings.h>   /* M2: strcasecmp (host header, not shadowed) */
#include <sys/stat.h>  /* D1049: stat()/S_ISDIR/S_ISREG for the archive staging tree copy/remove */

/* M2 step B: create the <root>/<stem>/ mod dir before writing a failure
 * stamp (best effort; the write itself reports a failure). */
#if defined(PLATFORM_WINDOWS)
  #include <direct.h>
  #define RMI_MKDIR(p) _mkdir(p)
#else
  #define RMI_MKDIR(p) mkdir(p, 0777)
#endif

/* Order matters: <ultra64.h> must finish first — its PR/ucode.h anchor pulls
 * in pc_protos.h, which itself includes game/ob.h (see pcmodels.c). */
#include <ultra64.h>
#include "game/ob.h"
#include "bondtypes.h"   /* ModelFileHeader (D412 header-count patch) */
#include "game/image.h"  /* g_Textures (pointer under PORT) */
#include "game/chrobjdata.h" /* PitemZ_entries / c_item_entries pointers */
#include "game/chrai.h"      /* g_MaxProps, PORT_PROPS_CEIL */

/* Upper bounds for a mod's tables. Sanity limits on manifest input only —
 * each table is allocated at its exact size. */
#define ROMMOD_MAX_MODEL_ROWS 4096
#define ROMMOD_MAX_TEXTURES   8192
/* texLoadFromGdl masks texnums to 12 bits: any texnum < 4096 can be looked
 * up, so a mod texture table is never shorter than this (+1 end entry). */
#define ROMMOD_TEXNUM_REACH   4096
#include "game/bg.h"         /* struct levelentry */
#include "game/bgfog.h"      /* EnvironmentRecord (fog_tables) */
#include "game/chr.h"        /* list_of_bodies / random_*_heads pointers */
#include "game/gun.h"        /* M4: WeaponStats / AmmoStats / ITEM_IDS / get_ptr_item_statistics */
extern AmmoStats ammo_related[30];  /* M4: gunfire.c's per-ammo-type table (AMMO_RELATED_MAX=30) */
#include "boss.h"            /* struct memallocstring */

extern struct memallocstring memallocstringtable[];

extern struct levelentry levelinfotable[];
extern EnvironmentRecord fog_tables[];

/* Defined in src/game/ob.c (the table is included there from
 * assets/obseg/file_resource_table.inc.c); rom_size array alongside. Same
 * extern-declaration pattern as pcmodels.c / pccg.c. */
extern struct fileentry file_resource_table[];
extern resource_lookup_data_entry resource_lookup_data_array[];
extern s32 file_entry_max;

/* D412: compiled-table slot -> MODELFILEHEADER (port/src/modheaders_gen.c,
 * generated per region). NULL for non-model slots. */
extern struct ModelFileHeader *const rommod_header_slot[];
extern const int rommod_header_slot_count;

#define ROMMOD_CART_BASE      0x10000000u
#define ROMMOD_MAX_FILES      1024  /* C1 tables run to 730 rows (GE+) */
#define ROMMOD_MAX_SIDECARS   1024  /* GF64: 591 changed sidecar-class files */
#define ROMMOD_MAX_REDIRECTS  64
/* Mod-loader M3 compat stamp: must equal tools_pc/modprepare.py's
 * IMPORTER_VERSION. A bump forces every installed mod to be re-imported.
 * v3 = the per-file layout (files/ + segs/ + .import/; no mod ROM image).
 */
#define ROMMOD_IMPORTER_VERSION 3

/* D410: `counter` is the C1 table row (identity index in the ROM's
 * fileoff table); `table_index` is the slot in the compiled per-region
 * file_resource_table[] / resource_lookup_data_array[] — the two differ
 * because the compiled table skips NULLFILE and region-excluded rows.
 * modprepare.py emits both; only table_index may be used for indexing. */
/* rename: non-NULL when the mod's file has a name the compiled table lacks
 * and modprepare reused the slot of a vanilla name the mod dropped; the
 * slot's filename is rewritten so fileGetIndex() finds it by name. */
/* M1 per-file layout: `file` is the row's packed file under the mod root
 * ("files/<NAME>"); `off` is filled by rommodRequest() when it packs the
 * per-file image (the manifest carries no ROM offset any more). */
struct rommodFileRow { int counter, table_index; unsigned int off, size;
                       char *file, *rename; };
/* ns/nt: the (numSwitches, numtextures) the sidecar image was laid out with
 * (0/0 = absent, pccg-class rows). Applied to the compiled MODELFILEHEADER
 * at patch time — a mod that remodeled a file also patched those header
 * counts in its own ROM; without them objecthandler_2.c mis-locates the
 * root node (RootNode = filedata + 8*NS + 12*NT). */
struct rommodSideRow { int counter, table_index; unsigned int offset, size;
                       int ns, nt; char *rename; u32 dsize; /* D1045: inflated size */ };
struct rommodRedirect { unsigned int vanOff, modOff, size; };

static int   s_active = 0;
static char  s_name[64] = "";
static u32   s_baseRomSize = 0;
/* M3 compat stamp (missing = a pre-stamp v1 manifest). */
static u8    s_baseSha1[20];
static int   s_baseSha1Have = 0;
static char  s_modRegion[32] = "";
static int   s_importerVersion = 1;
static int   s_importerVersionHave = 0;  /* field present? (missing = legacy) */
static u8   *s_romImg = NULL;        /* packed per-file image, heap until mapped */
static u32   s_romSize = 0;          /* the packed image size (M1) */
/* D1045: modside.bin, read and checked in rommodRequest(), copied into the
 * cart mapping by rommodLoadExtension(). */
static u8   *s_sideImg = NULL;

/* port/src/rzdecomp.c: 1 when buf[0..len) is a complete RZ stream whose
 * output fits maxOut (*outSize = its decompressed size). */
extern int rzCheckStream(const u8 *buf, u32 len, u32 maxOut, u32 *outSize, const char **why);
/* port/src/rzdecomp.c: like rzCheckStream, but keeps the decompressed bytes
 * (D1050: modvalidateTextBank needs the actual content, not just the size). */
extern int rzInflateToBuffer(const u8 *buf, u32 len, u8 *out, u32 outCap, u32 *outSize, const char **why);

static struct rommodFileRow    s_files[ROMMOD_MAX_FILES];
static int                     s_fileCount = 0;
static struct rommodSideRow    s_sidecars[ROMMOD_MAX_SIDECARS];
static int                     s_sidecarCount = 0;
static u32                     s_sideTotal = 0;
static char                    s_sidePath[1024] = "";
static struct rommodRedirect   s_redirects[ROMMOD_MAX_REDIRECTS];
static int                     s_redirectCount = 0;

/* Texture table (mod.json "textures"; absent = vanilla table/band). */
static u32  *s_texWords = NULL;      /* (hit byte << 24) | size, per texnum */
static int   s_texCount = 0;
static int   s_texTableLive = 0;   /* g_Textures actually repointed */
static u32   s_texBandOff = 0;       /* packed offset of the band copy */
static u32   s_texBandSize = 0;
static u32   s_texReserve = 0;       /* band copy bytes at extension start */
static uintptr_t s_texBase = 0;      /* cart address of the band copy */
/* M1: the mod-root-relative band file ("segs/textures.bin"); empty when the
 * manifest has no texture band. Packed into the image in rommodRequest(). */
static char  s_texBandFile[256] = "";

/* Model tables (mod.json "props" -> PitemZ_entries, "chrs" ->
 * c_item_entries; absent = vanilla). pov/male/head are chrs-only. */
struct rommodModelRow { char *name; float scale, radius, pov; u32 sk;
                        int ns, nm, nr, nt, male, head; };
struct rommodModelTable {
    struct rommodModelRow *rows;
    int count;
    u32 *vanSkel;                    /* N64 skeleton addr per vanilla row */
    int vanSkelCount;
};
static struct rommodModelTable s_propTbl, s_chrTbl;

/* mod.json "limits": {"props": N} — prop pool size for this mod (0 = the
 * default below). */
#define ROMMOD_DEFAULT_PROPS 2048
static int s_propLimit = 0;

/* D1030: mod.json "limits" {"cast_buf", "item_buf"} — the importer's worst
 * body+head+weapon chain for a mod whose models outgrow the PC cast-screen
 * (front.c) and bondview/weapon (gun.c size_item_buffer) buffers. Written
 * only when it exceeds the PC constants below; 0 = keep the constant. */
#define ROMMOD_PC_CAST_BUF 0x25000u
#define ROMMOD_PC_ITEM_BUF 0x23000u
static unsigned int s_castBufReq = 0, s_itemBufReq = 0;

/* levelinfotable overrides (mod.json "levels"; absent = vanilla). */
struct rommodLevelRow { int level; char *bg, *stan; float scale, vis, unk; };
static struct rommodLevelRow *s_levels = NULL;
static int s_levelCount = 0;

/* fog_tables overrides (mod.json "fog"; absent = vanilla). Each row is the
 * 26 pointer-free fields of an EnvironmentRecord, in struct order. */
#define ROMMOD_FOG_FIELDS 26
static double (*s_fog)[ROMMOD_FOG_FIELDS] = NULL;
static int s_fogCount = 0;
static int s_fogVanillaRows = 0;

/* Body / head selection lists (mod.json "headlists"; absent = vanilla):
 * -1-terminated c_item_entries indices, allocated at the mod's length. */
static s32 *s_bodies = NULL, *s_maleHeads = NULL, *s_femaleHeads = NULL;

/* Per-level memory tokens (mod.json "memstrings"; absent = vanilla). */
struct rommodMemRow { int id; char *tokens; };
static struct rommodMemRow *s_mem = NULL;
static int s_memCount = 0;

/* Per-level setup file names (mod.json "setups"; absent = vanilla). Indexed
 * like setup_text_pointers[] (level ID); NULL slot = keep. */
#define ROMMOD_SETUP_SLOTS 57
static char *s_setupNames[ROMMOD_SETUP_SLOTS];
static int s_setupCount = 0;

/* M4 modconfig.txt data core: per-weapon WeaponStats overrides + per-ammo-type
 * MaxAmmo. Parsed from the manifest's "modconfig" section (emitted by
 * modprepare from the mod's modconfig.txt); applied in rommodPatchTable()
 * after obInit. Absent section = vanilla (nothing written). */
#define ROMMOD_MAX_WEAPONCFG 64
#define ROMMOD_MAX_AMMOCFG   32
#define ROMMOD_ITEM_MAX 89   /* ITEM_IDS_MAX (src/bondconstants.h) */
#define ROMMOD_AMMO_MAX  30  /* AMMO_RELATED_MAX (src/game/gunfire.c) */
#define ROMMOD_WCFG_FIELDS 12
static const char *const s_wcfgKeys[ROMMOD_WCFG_FIELDS] = {
    "magSize", "autoFiringRate", "singleFiringRate", "objectsShootThrough",
    "destructionAmount", "inaccuracy", "zoom", "crosshairSpeed",
    "aimLockSpeed", "sway", "forceOfImpact", "ammoType" };
struct rommodWeaponCfgRow { int item; int have[ROMMOD_WCFG_FIELDS]; f32 val[ROMMOD_WCFG_FIELDS]; };
static struct rommodWeaponCfgRow s_weaponCfg[ROMMOD_MAX_WEAPONCFG];
static int s_weaponCfgCount = 0;
struct rommodAmmoCfgRow { int type; int max; };
static struct rommodAmmoCfgRow s_ammoCfg[ROMMOD_MAX_AMMOCFG];
static int s_ammoCfgCount = 0;
/* M4 Rule-2 gameplay hooks (D992): a mod's damage multiplier (x the
 * difficulty-set g_AiDamageModifier / g_AutogunDamageScalar), a per-ammo-type
 * pickup override, and an "All unlocked" request. Inert by default (1.0 /
 * not-set / off) and forced off by the Original N64 preset. */
static f32  s_rommodDamage = 1.0f;
static s32  s_rommodAmmoPickup[ROMMOD_AMMO_MAX];
static char s_rommodAmmoPickupSet[ROMMOD_AMMO_MAX];  /* 0-init = not set */
static int  s_rommodUnlocksAll = 0;


static uintptr_t s_romBase = 0;      /* cart address of the mod ROM copy */
static uintptr_t s_sideBase = 0;     /* cart address of the mod sidecar img */
static int       s_patched = 0;

/* D1041 live swap (files-only mods). A mod that only replaces raw file-table
 * rows can be swapped at the next stage load: the old rows are restored from
 * the snapshot taken when they were patched, and the new mod's packed image
 * is copied into a swap arena reserved at the end of the cart mapping (the
 * file DMA path only reads inside that mapping). Everything else keeps the
 * restart. See docs/dev/findings.md D1041. */
#define ROMMOD_SWAP_ARENA (16u << 20)   /* cart-mapping bytes for a swapped-in pack */
struct rommodSnap { int ti; u8 *hw; u32 romSize; char *filename; };
static struct rommodSnap s_snap[ROMMOD_MAX_FILES];   /* vanilla rows the active mod replaced */
static int       s_snapCount = 0;
static u32       s_arenaSize = 0;      /* 0 until rommodReserveSize() decides */
static int       s_arenaDecided = 0;
static uintptr_t s_arenaBase = 0;      /* cart address of the arena (0 = none) */
static int       s_swapPending = 0;
static char      s_swapName[64] = "";  /* "" = back to vanilla */
static int       s_bootNote = 0;       /* GE_MODSWAP env consumed */
static int       s_swapLive = 1;       /* the running state can be swapped out */
static int       s_swapVerdict = 1;    /* last requested transition can be live */

/* ------------------------------------------------------------------------ */
/* Minimal JSON parser — just enough for the flat mod.json schema (objects,  */
/* arrays, strings, numbers). The file is our own emission, a few KB.        */
/* ------------------------------------------------------------------------ */

enum { JV_NUM, JV_STR, JV_OBJ, JV_ARR };

struct jval {
    int type;
    double num;
    char *str;                       /* JV_STR only (malloc'd) */
    struct jval **child;             /* JV_OBJ/JV_ARR: pairs/elements */
    int nchild;
};

static const char *jpPos;            /* parse cursor */
static int jpErr = 0;
/* D1045: nesting cap. jpValue/jpObject/jpArray recurse, so a hostile
 * 10k-deep "[[[[..." would overflow the stack; mod.json nests 4 deep. */
#define JP_MAX_DEPTH 64
static int jpDepth = 0;
static int jpTooDeep = 0;   /* set when the cap was hit (for the log line) */

static void jpSkipWs(void)
{
    while (*jpPos == ' ' || *jpPos == '\t' || *jpPos == '\n' ||
           *jpPos == '\r')
        jpPos++;
}

static char *jpDupStr(const char *s, const char *e)
{
    char *out = (char *)malloc((unsigned long long)(e - s + 1));
    if (out) {
        memcpy(out, s, (size_t)(e - s));
        out[e - s] = 0;
    }
    return out;
}

static struct jval *jpNew(int type)
{
    struct jval *v = (struct jval *)malloc(sizeof(*v));
    if (v) {
        v->type = type;
        v->num = 0;
        v->str = NULL;
        v->child = NULL;
        v->nchild = 0;
    }
    return v;
}

static void jpFree(struct jval *v)
{
    if (!v)
        return;
    for (int i = 0; i < v->nchild; i++) {
        if (v->type == JV_OBJ) { /* pairs: [key, value] flattened */
            /* D1160: the key is itself a jval node (jpObject allocates it as JV_STR and
             * stores it in child[2i]); freeing only ->str leaked one node per object key,
             * per mod.json parse -- and mod.json is parsed on boot, on every F10 live-swap
             * peek and on every swap apply. */
            jpFree(v->child[2 * i]);
            jpFree(v->child[2 * i + 1]);
        } else {
            jpFree(v->child[i]);
        }
    }
    free(v->child);
    free(v->str);
    free(v);
}

static int jpGrow(struct jval *v, int need)
{
    struct jval **nv = (struct jval **)realloc(
        v->child, sizeof(*nv) * (size_t)(need + 1));
    if (!nv)
        return 0;
    v->child = nv;
    return 1;
}

static struct jval *jpValue(void);

static int jpString(char **out)
{
    const char *s;
    if (*jpPos != '"')
        return 0;
    s = ++jpPos;
    while (*jpPos && *jpPos != '"') {
        if (*jpPos == '\\' && !jpPos[1])
            return 0;
        jpPos++;
    }
    if (*jpPos != '"')
        return 0;
    /* mod.json never contains escapes (our emission); keep it simple. */
    *out = jpDupStr(s, jpPos);
    jpPos++;
    return *out != NULL;
}

static struct jval *jpObject(void)
{
    struct jval *v = jpNew(JV_OBJ);
    if (!v) { jpErr = 1; return NULL; }
    jpPos++; /* { */
    jpSkipWs();
    if (*jpPos == '}') { jpPos++; return v; }
    for (;;) {
        char *key;
        struct jval *val;
        if (!jpString(&key)) { jpErr = 1; jpFree(v); return NULL; }
        jpSkipWs();
        if (*jpPos != ':') { jpErr = 1; free(key); jpFree(v); return NULL; }
        jpPos++;
        jpSkipWs();
        val = jpValue();
        if (!val) { free(key); jpErr = 1; jpFree(v); return NULL; }
        if (!jpGrow(v, v->nchild * 2 + 2)) { free(key); jpErr = 1; jpFree(val); jpFree(v); return NULL; }
        struct jval *kv = jpNew(JV_STR);
        if (!kv) { free(key); jpErr = 1; jpFree(val); jpFree(v); return NULL; }
        kv->str = key;
        v->child[v->nchild * 2] = kv;
        v->child[v->nchild * 2 + 1] = val;
        v->nchild++;
        jpSkipWs();
        if (*jpPos == ',') { jpPos++; jpSkipWs(); continue; }
        if (*jpPos == '}') { jpPos++; return v; }
        jpErr = 1; jpFree(v); return NULL;
    }
}

static struct jval *jpArray(void)
{
    struct jval *v = jpNew(JV_ARR);
    if (!v) { jpErr = 1; return NULL; }
    jpPos++; /* [ */
    jpSkipWs();
    if (*jpPos == ']') { jpPos++; return v; }
    for (;;) {
        struct jval *val = jpValue();
        if (!val) { jpErr = 1; jpFree(v); return NULL; }
        if (!jpGrow(v, v->nchild + 1)) { jpErr = 1; jpFree(val); jpFree(v); return NULL; }
        v->child[v->nchild++] = val;
        jpSkipWs();
        if (*jpPos == ',') { jpPos++; jpSkipWs(); continue; }
        if (*jpPos == ']') { jpPos++; return v; }
        jpErr = 1; jpFree(v); return NULL;
    }
}

static struct jval *jpNested(struct jval *(*fn)(void))
{
    struct jval *v;
    if (jpDepth >= JP_MAX_DEPTH) {
        jpErr = 1;
        jpTooDeep = 1;
        return NULL;
    }
    jpDepth++;
    v = fn();
    jpDepth--;
    return v;
}

static struct jval *jpValue(void)
{
    jpSkipWs();
    switch (*jpPos) {
    case '{': return jpNested(jpObject);
    case '[': return jpNested(jpArray);
    case '"': {
        char *s;
        if (!jpString(&s)) { jpErr = 1; return NULL; }
        struct jval *v = jpNew(JV_STR);
        if (!v) { free(s); jpErr = 1; return NULL; }
        v->str = s;
        return v;
    }
    default: {
        char *end = NULL;
        double d = strtod(jpPos, &end);
        if (end == jpPos) { jpErr = 1; return NULL; }
        jpPos = end;
        struct jval *v = jpNew(JV_NUM);
        if (!v) { jpErr = 1; return NULL; }
        v->num = d;
        return v;
    }
    }
}

/* Object field lookup: returns the value for `key`, or NULL. */
static const struct jval *jpGet(const struct jval *obj, const char *key)
{
    if (!obj || obj->type != JV_OBJ)
        return NULL;
    for (int i = 0; i < obj->nchild; i++) {
        if (strcmp(obj->child[2 * i]->str, key) == 0)
            return obj->child[2 * i + 1];
    }
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* D1045: mod data is untrusted input. Every number the manifest feeds into  */
/* a table, an index, a size or an offset goes through rommodNum(): it must  */
/* be a JSON number, finite, integral when an integer is wanted, and inside  */
/* [lo, hi]. The first failure logs ONE "rommod: ... refused" ERROR line     */
/* naming the field and its value; the caller then refuses the mod, which    */
/* falls back the way a missing mod does (vanilla boot, or the previous mod  */
/* on a live swap).                                                          */
/* ------------------------------------------------------------------------ */

#define ROMMOD_MAX_FILE_SIZE  (32u << 20)   /* one raw file or sidecar row */
#define ROMMOD_MAX_PACK       (256u << 20)  /* packed files + band, and modside.bin */
/* One RZ file's decompressed size. A stage file is inflated into the STAGE
 * bank; a valid stream that fills it leaves the level no memory for its next
 * allocations (a null-pointer fault, not an overrun: the in-place bound in
 * rzdecomp.c holds). The largest mod file seen inflates to 289 KB (GF64; TND64
 * 96 KB); 1 MiB leaves headroom and is one constant to raise. */
#define ROMMOD_MAX_INFLATE    (1u << 20)
#define ROMMOD_MAX_HEADLIST   4096
#define ROMMOD_MAX_NAME       128
#define ROMMOD_MAX_TOKENS     256
#define ROMMOD_F32_LIMIT      1e9           /* |value| for every f32 field */

static int  s_badLogged = 0;   /* one refusal line per manifest */
static char s_fld[96];
#define FLD(...) (snprintf(s_fld, sizeof(s_fld), __VA_ARGS__), s_fld)

static void rommodRefuse(const char *field, const struct jval *v, const char *why)
{
    char val[48];
    if (s_badLogged)
        return;
    s_badLogged = 1;
    if (!v)
        snprintf(val, sizeof(val), "(missing)");
    else if (v->type == JV_NUM)
        snprintf(val, sizeof(val), "%.17g", v->num);
    else if (v->type == JV_STR)
        snprintf(val, sizeof(val), "\"%.36s\"", v->str ? v->str : "");
    else
        snprintf(val, sizeof(val), v->type == JV_ARR ? "(array)" : "(object)");
    sysLogPrintf(LOG_ERROR, "rommod: manifest field %s = %s refused: %s", field, val, why);
}

/* 1 when v is a finite number in [lo, hi] (and integral if `integral`). */
static int rommodNum(const struct jval *v, const char *field, double lo, double hi,
                     int integral, double *out)
{
    char why[96];
    if (!v || v->type != JV_NUM) {
        rommodRefuse(field, v, "not a number");
        return 0;
    }
    /* NaN fails every comparison, so test the accepted range positively. */
    if (!(v->num >= lo && v->num <= hi)) {
        snprintf(why, sizeof(why), "outside [%.17g, %.17g]", lo, hi);
        rommodRefuse(field, v, why);
        return 0;
    }
    if (integral && v->num != (double)(long long)v->num) {
        rommodRefuse(field, v, "not an integer");
        return 0;
    }
    *out = v->num;
    return 1;
}

static int rommodInt(const struct jval *v, const char *field, double lo, double hi, int *out)
{
    double d;
    if (!rommodNum(v, field, lo, hi, 1, &d))
        return 0;
    *out = (int)d;
    return 1;
}

static int rommodU32(const struct jval *v, const char *field, double hi, u32 *out)
{
    double d;
    if (!rommodNum(v, field, 0, hi, 1, &d))
        return 0;
    *out = (u32)d;
    return 1;
}

static int rommodF32(const struct jval *v, const char *field, f32 *out)
{
    double d;
    if (!rommodNum(v, field, -ROMMOD_F32_LIMIT, ROMMOD_F32_LIMIT, 0, &d))
        return 0;
    *out = (f32)d;
    return 1;
}

/* A mod-root-relative path: no absolute path, drive, empty or ".." part. */
static int rommodSafeRelPath(const struct jval *v, const char *field)
{
    const char *p = (v && v->type == JV_STR) ? v->str : NULL;
    if (!p || !p[0] || strlen(p) >= 256 || p[0] == '/' || p[0] == '\\' || strchr(p, ':')) {
        rommodRefuse(field, v, "not a relative path inside the mod");
        return 0;
    }
    for (const char *c = p; *c; ) {
        const char *e = c;
        while (*e && *e != '/' && *e != '\\')
            e++;
        /* D1213: Win32 drops trailing dots and spaces, so ".. " or "..."
         * would resolve to ".."; refuse them as maNameIsSafe does (D1049). */
        if (e == c || (e - c == 2 && c[0] == '.' && c[1] == '.') ||
            e[-1] == '.' || e[-1] == ' ') {
            rommodRefuse(field, v, "not a relative path inside the mod");
            return 0;
        }
        c = *e ? e + 1 : e;
    }
    return 1;
}

static int rommodShortStr(const struct jval *v, const char *field, size_t maxlen)
{
    if (!v || v->type != JV_STR || !v->str || strlen(v->str) >= maxlen) {
        rommodRefuse(field, v, "not a string of a sane length");
        return 0;
    }
    return 1;
}

/* Rows of the compiled (vanilla) guard list, up to its NULL-header end row. */
static int rommodVanillaChrRows(void)
{
    int n = 0;
    while (n < ROMMOD_MAX_MODEL_ROWS && c_item_entries[n].header)
        n++;
    return n;
}

/* Rows of the compiled fog table, including its Id-0 end row. */
static int rommodVanillaFogRows(void)
{
    int n = 0;
    while (n < 1024 && fog_tables[n].Id != 0)
        n++;
    return n + 1;
}

/* ------------------------------------------------------------------------ */
/* Manifest loading                                                          */
/* ------------------------------------------------------------------------ */

/* Optional string field -> malloc'd copy (NULL when absent). */
static char *jpDupField(const struct jval *obj, const char *key)
{
    const struct jval *v = jpGet(obj, key);
    if (!v || v->type != JV_STR || !v->str)
        return NULL;
    return jpDupStr(v->str, v->str + strlen(v->str));
}

/* JSON int array -> malloc'd -1-terminated s32 list (NULL on error). D1045:
 * each entry indexes c_item_entries, and the game counts a list up to its
 * first negative entry and picks an index modulo that count, so an empty list
 * is a divide by zero: 1..ROMMOD_MAX_HEADLIST entries, each in [0, rows). */
static s32 *rommodIntList(const struct jval *a, const char *key, int rows)
{
    s32 *out;
    if (!a || a->type != JV_ARR || a->nchild < 1 || a->nchild > ROMMOD_MAX_HEADLIST) {
        rommodRefuse(FLD("headlists.%s", key), a, "needs 1..4096 entries");
        return NULL;
    }
    out = (s32 *)malloc(sizeof(s32) * (size_t)(a->nchild + 1));
    if (!out)
        return NULL;
    for (int i = 0; i < a->nchild; i++) {
        int x;
        if (!rommodInt(a->child[i], FLD("headlists.%s[%d]", key, i), 0, rows - 1, &x)) {
            free(out);
            return NULL;
        }
        out[i] = x;
    }
    out[a->nchild] = -1;
    return out;
}

/* "props"/"chrs" manifest section -> table. An absent section is fine
 * (vanilla table stays); a malformed or over-capacity one fails the load. */
static int rommodParseModelTable(const struct jval *v, const char *key,
                                 int cap, struct rommodModelTable *t)
{
    const struct jval *vs, *rs;

    if (!v)
        return 1;
    vs = jpGet(v, "vanilla_skeletons");
    rs = jpGet(v, "rows");
    if (v->type != JV_OBJ || !vs || vs->type != JV_ARR || !rs ||
            rs->type != JV_ARR || rs->nchild + 1 > cap) {
        if (!s_badLogged)
            sysLogPrintf(LOG_ERROR, "rommod: bad \"%s\" section (%d rows, "
                         "capacity %d)", key, rs ? rs->nchild : -1, cap - 1);
        s_badLogged = 1;
        return 0;
    }
    if (vs->nchild > ROMMOD_MAX_MODEL_ROWS) {
        rommodRefuse(FLD("%s.vanilla_skeletons", key), vs, "more than 4096 entries");
        return 0;
    }
    t->vanSkel = (u32 *)malloc(sizeof(u32) * (size_t)(vs->nchild + 1));
    t->rows = (struct rommodModelRow *)calloc(
        (unsigned long long)(rs->nchild + 1), sizeof(*t->rows));
    if (!t->vanSkel || !t->rows)
        return 0;
    for (int i = 0; i < vs->nchild; i++)
        if (!rommodU32(vs->child[i], FLD("%s.vanilla_skeletons[%d]", key, i),
                       4294967295.0, &t->vanSkel[i]))
            return 0;
    t->vanSkelCount = vs->nchild;
    for (int i = 0; i < rs->nchild; i++) {
        const struct jval *e = rs->child[i];
        const struct jval *pov = jpGet(e, "pov");
        const struct jval *male = jpGet(e, "male");
        const struct jval *head = jpGet(e, "head");
        struct rommodModelRow *r = &t->rows[i];
        /* D1045: the counts become s16 MODELFILEHEADER fields, from which
         * the loader derives the root node (8*NS + 12*NT into the file). */
        if (!rommodShortStr(jpGet(e, "name"), FLD("%s.rows[%d].name", key, i), ROMMOD_MAX_NAME) ||
            !rommodF32(jpGet(e, "scale"), FLD("%s.rows[%d].scale", key, i), &r->scale) ||
            !rommodF32(jpGet(e, "radius"), FLD("%s.rows[%d].radius", key, i), &r->radius) ||
            !rommodU32(jpGet(e, "sk"), FLD("%s.rows[%d].sk", key, i), 4294967295.0, &r->sk) ||
            !rommodInt(jpGet(e, "ns"), FLD("%s.rows[%d].ns", key, i), 0, 0x7FFF, &r->ns) ||
            !rommodInt(jpGet(e, "nm"), FLD("%s.rows[%d].nm", key, i), 0, 0x7FFF, &r->nm) ||
            !rommodInt(jpGet(e, "nr"), FLD("%s.rows[%d].nr", key, i), 0, 0x7FFF, &r->nr) ||
            !rommodInt(jpGet(e, "nt"), FLD("%s.rows[%d].nt", key, i), 0, 0x7FFF, &r->nt) ||
            (pov && !rommodF32(pov, FLD("%s.rows[%d].pov", key, i), &r->pov)) ||
            (male && !rommodInt(male, FLD("%s.rows[%d].male", key, i), 0, 255, &r->male)) ||
            (head && !rommodInt(head, FLD("%s.rows[%d].head", key, i), 0, 255, &r->head)))
            return 0;
        r->name = jpDupField(e, "name");
        if (!r->name)
            return 0;
        t->count++;
    }
    return 1;
}

static int rommodFindDataFile(const char *rel, char *out, size_t outsz)
{
    static const char *locs[3] = { "$S/", "$E/", "./" };
    for (int i = 0; i < 3; i++) {
        char pathbuf[1024];
        snprintf(pathbuf, sizeof(pathbuf), "%s%s", locs[i], rel);
        if (fsExists(sysResolvePath(pathbuf))) {
            snprintf(out, outsz, "%s", sysResolvePath(pathbuf));
            return 1;
        }
    }
    return 0;
}

/* M3: 40 hex chars (either case) -> 20 raw bytes. 1 on success. */
static int rommodHexToSha1(const char *hex, u8 out[20])
{
    for (int i = 0; i < 40; i++) {
        const char c = hex[i];
        int nib;
        if (c >= '0' && c <= '9')       nib = c - '0';
        else if (c >= 'a' && c <= 'f')  nib = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')  nib = c - 'A' + 10;
        else
            return 0;
        out[i / 2] = (i & 1)
            ? (u8)(out[i / 2] | (u8)nib)
            : (u8)(nib << 4);
    }
    return 1;
}

static int rommodReadFile(const char *path, u8 **out, u32 *outSize)
{
    FSFile *f = fsOpen(path, "rb");
    if (!f)
        return 0;
    u32 size = (u32)fsSize(f);
    /* +1 for the NUL: rommodParseManifest stops on *jpPos == 0, so an
     * unterminated buffer makes a clean EOF read one byte past the end. */
    u8 *buf = (u8 *)malloc((size_t)size + 1);
    int ok = buf && fsRead(f, buf, size) == (int32_t)size;
    fsClose(f);
    if (!ok) {
        free(buf);
        return 0;
    }
    buf[size] = 0;
    *out = buf;
    *outSize = size;
    return 1;
}

/* M1: read exactly `want` bytes of `path` into `dst` (a chunk of the
 * packed mod image). A missing file or a size that disagrees with the
 * manifest is a hard error — the mod was prepared against a different
 * layout and must be re-imported. */
static int rommodReadExact(const char *path, u8 *dst, u32 want)
{
    FSFile *f = fsOpen(path, "rb");
    if (!f) {
        sysLogPrintf(LOG_ERROR,
                     "rommod: mod file %s is missing; re-import the mod "
                     "(tools_pc/modprepare.py)", path);
        return 0;
    }
    u32 got = (u32)fsSize(f);
    if (got != want) {
        sysLogPrintf(LOG_ERROR,
                     "rommod: %s is %u bytes, the manifest says %u; "
                     "re-import the mod", path, got, want);
        fsClose(f);
        return 0;
    }
    int ok = fsRead(f, dst, (int32_t)want) == (int32_t)want;
    fsClose(f);
    if (!ok)
        sysLogPrintf(LOG_ERROR, "rommod: short read of %s", path);
    return ok;
}

static int rommodParseManifest(const char *jsonPath, const u8 *js, u32 jsSize)
{
    jpPos = (const char *)js;
    jpErr = 0;
    jpDepth = 0;
    jpTooDeep = 0;
    s_badLogged = 0;
    struct jval *root = jpValue();
    /* Tolerate trailing whitespace (e.g. a final newline): the EOF check
     * below is *jpPos == 0, and manifests are conventionally \n-terminated.
     * D1045: *jpPos == 0 must also be the real end of the file, so a NUL
     * byte cannot hide trailing data. */
    if (root && !jpErr)
        jpSkipWs();
    if (!root || jpErr || *jpPos != 0 || (u32)(jpPos - (const char *)js) != jsSize) {
        if (root)
            jpFree(root);
        sysLogPrintf(LOG_ERROR, "rommod: %s: JSON parse error at offset %ld%s",
                     jsonPath, (long)(jpPos - (const char *)js),
                     jpTooDeep ? " (nested deeper than 64)" : "");
        return 0;
    }

    const struct jval *v;
    int ok = 1;
    /* D1045: one file-table row per manifest row; a repeat is refused. */
    u8 *rowUsed = (u8 *)calloc((unsigned long long)(file_entry_max > 0 ? file_entry_max : 1), 1);
    if (!rowUsed) {
        jpFree(root);
        return 0;
    }

    if ((v = jpGet(root, "base_rom_size"))) {
        if (!rommodU32(v, "base_rom_size", 0x40000000, &s_baseRomSize))
            ok = 0;
    } else {
        ok = 0;
    }

    /* M3 compat stamp: base ROM sha1 (lowercase hex of the base ROM file
     * bytes) + region + importer version. All three missing = a pre-stamp
     * v1 manifest; the checks in rommodRequest() reject it. */
    if ((v = jpGet(root, "base_rom_sha1")) && v->type == JV_STR) {
        if (strlen(v->str) == 40 && rommodHexToSha1(v->str, s_baseSha1))
            s_baseSha1Have = 1;
    }
    if ((v = jpGet(root, "region")) && v->type == JV_STR)
        snprintf(s_modRegion, sizeof(s_modRegion), "%s", v->str);
    if ((v = jpGet(root, "importer_version"))) {
        if (!rommodInt(v, "importer_version", 0, 1000000, &s_importerVersion))
            ok = 0;
        s_importerVersionHave = 1;   /* missing = legacy v1 manifest */
    }

    if ((v = jpGet(root, "rom_size"))) {
        if (!rommodU32(v, "rom_size", 4294967295.0, &s_romSize))
            ok = 0;
    } else {
        ok = 0;
    }

    /* M1: raw rows carry a file ("files/<NAME>") under the mod root, not a
     * ROM offset; the packed offset (row.off) is filled in rommodRequest()
     * when the per-file image is built. */
    if (ok && (v = jpGet(root, "files")) && v->type == JV_ARR) {
        for (int i = 0; i < v->nchild && s_fileCount < ROMMOD_MAX_FILES; i++) {
            /* cap check below: a silently-truncated manifest is worse than a loud one */
            const struct jval *e = v->child[i];
            struct rommodFileRow *r = &s_files[s_fileCount];
            if (!rommodInt(jpGet(e, "counter"), FLD("files[%d].counter", i), 0, 65535, &r->counter) ||
                !rommodInt(jpGet(e, "table_index"), FLD("files[%d].table_index", i),
                           1, file_entry_max - 1, &r->table_index) ||
                !rommodU32(jpGet(e, "size"), FLD("files[%d].size", i), ROMMOD_MAX_FILE_SIZE, &r->size) ||
                !rommodSafeRelPath(jpGet(e, "file"), FLD("files[%d].file", i)) ||
                (jpGet(e, "rename") &&
                 !rommodShortStr(jpGet(e, "rename"), FLD("files[%d].rename", i), ROMMOD_MAX_NAME))) {
                ok = 0; break;
            }
            if (rowUsed[r->table_index]++) {
                rommodRefuse(FLD("files[%d].table_index", i), jpGet(e, "table_index"),
                             "repeats an earlier row");
                ok = 0; break;
            }
            r->off = 0;   /* filled at pack time */
            r->file = jpDupField(e, "file");
            if (!r->file) {
                ok = 0; break;
            }
            r->rename = jpDupField(e, "rename");
            s_fileCount++;
        }
        if (ok && v->nchild > s_fileCount) {
            sysLogPrintf(LOG_ERROR, "rommod: %d file row(s) exceed ROMMOD_MAX_FILES and were dropped",
                         v->nchild - s_fileCount);
            ok = 0;
        }
    }

    if (ok && (v = jpGet(root, "sidecars")) && v->type == JV_ARR) {
        unsigned long long sideEnd = 0;
        for (int i = 0; i < v->nchild && s_sidecarCount < ROMMOD_MAX_SIDECARS; i++) {
            const struct jval *e = v->child[i];
            const struct jval *ns = jpGet(e, "ns");
            const struct jval *nt = jpGet(e, "nt");
            struct rommodSideRow *r = &s_sidecars[s_sidecarCount];
            /* missing != NS=0: a no-switch file legitimately has ns=0 */
            r->ns = -1;
            r->nt = -1;
            if (!rommodInt(jpGet(e, "counter"), FLD("sidecars[%d].counter", i), 0, 65535, &r->counter) ||
                !rommodInt(jpGet(e, "table_index"), FLD("sidecars[%d].table_index", i),
                           1, file_entry_max - 1, &r->table_index) ||
                !rommodU32(jpGet(e, "offset"), FLD("sidecars[%d].offset", i), ROMMOD_MAX_PACK, &r->offset) ||
                !rommodU32(jpGet(e, "size"), FLD("sidecars[%d].size", i), ROMMOD_MAX_FILE_SIZE, &r->size) ||
                (ns && !rommodInt(ns, FLD("sidecars[%d].ns", i), 0, 0x7FFF, &r->ns)) ||
                (nt && !rommodInt(nt, FLD("sidecars[%d].nt", i), 0, 0x7FFF, &r->nt)) ||
                (jpGet(e, "rename") &&
                 !rommodShortStr(jpGet(e, "rename"), FLD("sidecars[%d].rename", i), ROMMOD_MAX_NAME))) {
                ok = 0; break;
            }
            if (rowUsed[r->table_index]++) {
                rommodRefuse(FLD("sidecars[%d].table_index", i), jpGet(e, "table_index"),
                             "repeats an earlier row");
                ok = 0; break;
            }
            /* D1045: the band end in 64 bits (offset + size wrapped in u32). */
            if ((unsigned long long)r->offset + r->size > sideEnd)
                sideEnd = (unsigned long long)r->offset + r->size;
            if (sideEnd > ROMMOD_MAX_PACK) {
                rommodRefuse(FLD("sidecars[%d].offset", i), jpGet(e, "offset"),
                             "offset + size runs past 256 MiB");
                ok = 0; break;
            }
            r->rename = jpDupField(e, "rename");
            s_sidecarCount++;
        }
        s_sideTotal = (u32)sideEnd;
        if (ok && v->nchild > s_sidecarCount) {
            sysLogPrintf(LOG_ERROR, "rommod: %d sidecar row(s) exceed ROMMOD_MAX_SIDECARS and were dropped",
                         v->nchild - s_sidecarCount);
            ok = 0;
        }
    }

    if (ok && (v = jpGet(root, "audio")) && v->type == JV_OBJ) {
        const struct jval *rs = jpGet(v, "redirects");
        if (rs && rs->type == JV_ARR) {
            for (int i = 0; i < rs->nchild &&
                     s_redirectCount < ROMMOD_MAX_REDIRECTS; i++) {
                const struct jval *e = rs->child[i];
                struct rommodRedirect *r = &s_redirects[s_redirectCount];
                if (!rommodU32(jpGet(e, "van_off"), FLD("audio.redirects[%d].van_off", i), 4294967295.0, &r->vanOff) ||
                    !rommodU32(jpGet(e, "mod_off"), FLD("audio.redirects[%d].mod_off", i), 4294967295.0, &r->modOff) ||
                    !rommodU32(jpGet(e, "size"), FLD("audio.redirects[%d].size", i), ROMMOD_MAX_FILE_SIZE, &r->size)) {
                    ok = 0; break;
                }
                s_redirectCount++;
            }
        }
    }

    if (ok && (v = jpGet(root, "textures")) && v->type == JV_OBJ) {
        const struct jval *bo = jpGet(v, "band_off");
        const struct jval *bs = jpGet(v, "band_size");
        const struct jval *bf = jpGet(v, "band_file");
        const struct jval *ws = jpGet(v, "words");
        if (!ws || ws->type != JV_ARR || ws->nchild > ROMMOD_MAX_TEXTURES) {
            sysLogPrintf(LOG_ERROR, "rommod: bad \"textures\" section "
                         "(%d entries, capacity %d)",
                         ws ? ws->nchild : -1, ROMMOD_MAX_TEXTURES);
            s_badLogged = 1;
            ok = 0;
        } else if (!rommodU32(bo, "textures.band_off", 4294967295.0, &s_texBandOff) ||
                   /* g_Textures offsets are 24-bit (rommodPatchTextures) */
                   !rommodU32(bs, "textures.band_size", 0xFFFFFF, &s_texBandSize) ||
                   (bf && !rommodSafeRelPath(bf, "textures.band_file"))) {
            ok = 0;
        } else {
            s_texWords = (u32 *)malloc(sizeof(u32) * (size_t)(ws->nchild + 1));
            if (!s_texWords) {
                ok = 0;
            } else {
                /* D1045: the table's cumulative sizes are the texture
                 * offsets inside the band copy; they must stay inside it. */
                unsigned long long sum = 0;
                for (int i = 0; ok && i < ws->nchild; i++) {
                    if (!rommodU32(ws->child[i], FLD("textures.words[%d]", i), 4294967295.0, &s_texWords[i]))
                        ok = 0;
                    else if ((sum += s_texWords[i] & 0x7FFFFFu) > s_texBandSize) {
                        rommodRefuse(FLD("textures.words[%d]", i), ws->child[i],
                                     "texture sizes run past band_size");
                        ok = 0;
                    }
                }
                s_texCount = ok ? ws->nchild : 0;
                /* +0x20 slack: texLoad rounds each DMA up to 16 bytes past
                 * an 8-aligned start, so the last texture reads a little
                 * beyond the band end. Keep the mod ROM 16-aligned after. */
                s_texReserve = (s_texBandSize + 0x20 + 15) & ~15u;
                if (bf && bf->type == JV_STR)
                    snprintf(s_texBandFile, sizeof(s_texBandFile), "%s",
                             bf->str);
            }
        }
    }

    if (ok && (v = jpGet(root, "levels")) && v->type == JV_OBJ) {
        const struct jval *rs = jpGet(v, "rows");
        if (!rs || rs->type != JV_ARR) {
            ok = 0;
        } else {
            s_levels = (struct rommodLevelRow *)calloc(
                (unsigned long long)(rs->nchild + 1), sizeof(*s_levels));
            for (int i = 0; s_levels && i < rs->nchild; i++) {
                const struct jval *e = rs->child[i];
                struct rommodLevelRow *r = &s_levels[s_levelCount];
                if (!rommodInt(jpGet(e, "level"), FLD("levels.rows[%d].level", i), 0, LEVELID_MAX, &r->level) ||
                    !rommodF32(jpGet(e, "scale"), FLD("levels.rows[%d].scale", i), &r->scale) ||
                    !rommodF32(jpGet(e, "vis"), FLD("levels.rows[%d].vis", i), &r->vis) ||
                    !rommodF32(jpGet(e, "unk"), FLD("levels.rows[%d].unk", i), &r->unk) ||
                    !rommodShortStr(jpGet(e, "bg"), FLD("levels.rows[%d].bg", i), ROMMOD_MAX_NAME) ||
                    !rommodShortStr(jpGet(e, "stan"), FLD("levels.rows[%d].stan", i), ROMMOD_MAX_NAME)) {
                    ok = 0;
                    break;
                }
                r->bg = jpDupField(e, "bg");
                r->stan = jpDupField(e, "stan");
                if (!r->bg || !r->stan) {
                    ok = 0;
                    break;
                }
                s_levelCount++;
            }
            if (!s_levels)
                ok = 0;
        }
    }

    if (ok && (v = jpGet(root, "limits")) && v->type == JV_OBJ) {
        const struct jval *pl = jpGet(v, "props");
        const struct jval *cb = jpGet(v, "cast_buf");
        const struct jval *ib = jpGet(v, "item_buf");
        int castReq = 0, itemReq = 0;
        if ((pl && !rommodInt(pl, "limits.props", 0, 1 << 20, &s_propLimit)) ||
            (cb && !rommodInt(cb, "limits.cast_buf", 0, 0x4000000 - 1, &castReq)) ||
            (ib && !rommodInt(ib, "limits.item_buf", 0, 0x4000000 - 1, &itemReq)))
            ok = 0;
        s_castBufReq = (unsigned int)castReq;
        s_itemBufReq = (unsigned int)itemReq;
    }

    if (ok && (v = jpGet(root, "setups")) && v->type == JV_OBJ) {
        const struct jval *ns = jpGet(v, "names");
        if (!ns || ns->type != JV_ARR) {
            ok = 0;
        } else {
            for (int i = 0; i < ns->nchild && i < ROMMOD_SETUP_SLOTS; i++) {
                if (ns->child[i]->type == JV_STR && ns->child[i]->str &&
                    ns->child[i]->str[0]) {
                    if (!rommodShortStr(ns->child[i], FLD("setups.names[%d]", i), ROMMOD_MAX_NAME)) {
                        ok = 0;
                        break;
                    }
                    s_setupNames[i] = strdup(ns->child[i]->str);
                    s_setupCount++;
                }
            }
        }
    }

    if (ok && (v = jpGet(root, "memstrings")) && v->type == JV_OBJ) {
        const struct jval *rs = jpGet(v, "rows");
        if (!rs || rs->type != JV_ARR) {
            ok = 0;
        } else {
            s_mem = (struct rommodMemRow *)calloc(
                (unsigned long long)(rs->nchild + 1), sizeof(*s_mem));
            for (int i = 0; s_mem && i < rs->nchild; i++) {
                int id;
                if (!rommodInt(jpGet(rs->child[i], "id"), FLD("memstrings.rows[%d].id", i), 1, 0x7FFFFFFF, &id) ||
                    !rommodShortStr(jpGet(rs->child[i], "tokens"), FLD("memstrings.rows[%d].tokens", i),
                                    ROMMOD_MAX_TOKENS)) {
                    ok = 0;
                    break;
                }
                s_mem[s_memCount].id = id;
                s_mem[s_memCount].tokens = jpDupField(rs->child[i], "tokens");
                if (!s_mem[s_memCount].tokens) {
                    ok = 0;
                    break;
                }
                s_memCount++;
            }
            if (!s_mem)
                ok = 0;
        }
    }

    if (ok && (v = jpGet(root, "fog")) && v->type == JV_OBJ) {
        const struct jval *rs = jpGet(v, "rows");
        const struct jval *vr = jpGet(v, "vanilla_rows");
        /* D1045: the rows are written in place over fog_tables, so their
         * count is checked against the compiled table, not the manifest's
         * own vanilla_rows claim; the game walks the table to its Id-0 row,
         * so a full-size table must keep one. Per-field ranges are the
         * EnvironmentRecord field types (rommodPatchFog). */
        static const struct { double lo, hi; int integral; } fr[ROMMOD_FOG_FIELDS] = {
            { 0, 4294967295.0, 1 },                                        /* Id */
            { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 },         /* Blend, FarFog, NearFog */
            { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 },         /* MaxVis, MaxObf, MinVis */
            { 0, 4294967295.0, 1 },                                        /* Intensity */
            { -2147483648.0, 2147483647.0, 1 }, { -2147483648.0, 2147483647.0, 1 }, /* fog s32 */
            { 0, 255, 1 }, { 0, 255, 1 }, { 0, 255, 1 }, { 0, 255, 1 },   /* sky rgb, clouds */
            { -1e9, 1e9, 0 }, { -32768, 32767, 1 },                        /* CloudRepeat, SkyImageId */
            { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 },         /* cloud rgb */
            { 0, 255, 1 }, { -1e9, 1e9, 0 }, { -32768, 32767, 1 },        /* IsWater, WaterRepeat, WaterImageId */
            { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 } };
        const int real = rommodVanillaFogRows();
        if (!rs || rs->type != JV_ARR || !vr ||
                !rommodInt(vr, "fog.vanilla_rows", 0, 1 << 20, &s_fogVanillaRows)) {
            ok = 0;
        } else if (rs->nchild > real) {
            rommodRefuse("fog.rows", rs, "more rows than the compiled fog table");
            ok = 0;
        } else {
            s_fog = (double (*)[ROMMOD_FOG_FIELDS])calloc(
                (unsigned long long)(rs->nchild + 1), sizeof(*s_fog));
            for (int i = 0; s_fog && i < rs->nchild; i++) {
                const struct jval *e = rs->child[i];
                if (e->type != JV_ARR || e->nchild != ROMMOD_FOG_FIELDS) {
                    rommodRefuse(FLD("fog.rows[%d]", i), e, "needs 26 fields");
                    ok = 0;
                    break;
                }
                for (int k = 0; ok && k < ROMMOD_FOG_FIELDS; k++)
                    if (!rommodNum(e->child[k], FLD("fog.rows[%d][%d]", i, k),
                                   fr[k].lo, fr[k].hi, fr[k].integral, &s_fog[i][k]))
                        ok = 0;
                if (!ok)
                    break;
                s_fogCount++;
            }
            if (!s_fog)
                ok = 0;
            if (ok && s_fogCount == real && s_fog[s_fogCount - 1][0] != 0) {
                rommodRefuse("fog.rows", rs, "a full-size table must end with an Id 0 row");
                ok = 0;
            }
        }
    }

    if (ok && (!rommodParseModelTable(jpGet(root, "props"), "props",
                                      ROMMOD_MAX_MODEL_ROWS, &s_propTbl) ||
               !rommodParseModelTable(jpGet(root, "chrs"), "chrs",
                                      ROMMOD_MAX_MODEL_ROWS, &s_chrTbl)))
        ok = 0;

    /* Body/head lists index the guard list: the mod's own when it ships one,
     * else the compiled one (parsed after the model tables for that). */
    if (ok && (v = jpGet(root, "headlists")) && v->type == JV_OBJ) {
        const int rows = s_chrTbl.count ? s_chrTbl.count : rommodVanillaChrRows();
        s_bodies = rommodIntList(jpGet(v, "bodies"), "bodies", rows);
        s_maleHeads = s_bodies ? rommodIntList(jpGet(v, "male_heads"), "male_heads", rows) : NULL;
        s_femaleHeads = s_maleHeads ? rommodIntList(jpGet(v, "female_heads"), "female_heads", rows) : NULL;
        if (!s_bodies || !s_maleHeads || !s_femaleHeads)
            ok = 0;
    }

    /* Optional mod sidecar image: rom_file-relative "modside.bin" next to
     * the manifest, present iff the prepare step emitted one. */
    if (ok && s_sideTotal) {
        char dir[1024];
        snprintf(dir, sizeof(dir), "%s", jsonPath);
        char *slash = 0;
        for (char *p = dir; *p; p++)
            if (*p == '/' || *p == '\\')
                slash = p;
        size_t dlen = slash ? (size_t)(slash - dir) : 0;
        snprintf(s_sidePath, sizeof(s_sidePath), "%.*s/modside.bin",
                 (int)dlen, dir);
        if (!fsExists(s_sidePath)) {
            sysLogPrintf(LOG_ERROR,
                         "rommod: manifest references sidecars but %s is missing",
                         s_sidePath);
            ok = 0;
        }
    }

    /* M4 modconfig.txt data core: weapon/ammo stat overrides. Absent = vanilla.
     * D1045: an item or ammo type outside the game's tables is still skipped
     * at apply time (rommodPatchWeaponConfig); a value that does not fit its
     * field, or a weapon's ammoType (an ammo_related[] index), is refused. */
    if (ok && (v = jpGet(root, "modconfig")) && v->type == JV_OBJ) {
        static const struct { double lo, hi; int integral; } wr[ROMMOD_WCFG_FIELDS] = {
            { 0, 32767, 1 }, { 0, 255, 1 }, { -128, 127, 1 }, { 0, 255, 1 },  /* mag, rates, shoot-through */
            { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 },
            { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 }, { -1e9, 1e9, 0 },
            { 0, ROMMOD_AMMO_MAX - 1, 1 } };                                 /* ammoType */
        const struct jval *wn = jpGet(v, "weapons");
        if (wn && wn->type == JV_ARR) {
            for (int i = 0; ok && i < wn->nchild && s_weaponCfgCount < ROMMOD_MAX_WEAPONCFG; i++) {
                const struct jval *e = wn->child[i];
                struct rommodWeaponCfgRow *r = &s_weaponCfg[s_weaponCfgCount];
                if (!rommodInt(jpGet(e, "item"), FLD("modconfig.weapons[%d].item", i),
                               -2147483647.0, 2147483647.0, &r->item)) {
                    ok = 0; break;
                }
                for (int k = 0; k < ROMMOD_WCFG_FIELDS; k++) {
                    const struct jval *fv = jpGet(e, s_wcfgKeys[k]);
                    double d = 0;
                    r->have[k] = fv != NULL;
                    if (fv && !rommodNum(fv, FLD("modconfig.weapons[%d].%s", i, s_wcfgKeys[k]),
                                         wr[k].lo, wr[k].hi, wr[k].integral, &d)) {
                        ok = 0; break;
                    }
                    r->val[k] = (f32)d;
                }
                if (ok)
                    s_weaponCfgCount++;
            }
            if (ok && wn->nchild > s_weaponCfgCount)
                sysLogPrintf(LOG_ERROR,
                             "rommod: %d weapon-config row(s) exceed ROMMOD_MAX_WEAPONCFG, dropped",
                             wn->nchild - s_weaponCfgCount);
        }
        const struct jval *am = jpGet(v, "ammos");
        if (ok && am && am->type == JV_ARR) {
            for (int i = 0; i < am->nchild && s_ammoCfgCount < ROMMOD_MAX_AMMOCFG; i++) {
                const struct jval *e = am->child[i];
                if (!rommodInt(jpGet(e, "type"), FLD("modconfig.ammos[%d].type", i),
                               -2147483647.0, 2147483647.0, &s_ammoCfg[s_ammoCfgCount].type) ||
                    !rommodInt(jpGet(e, "max"), FLD("modconfig.ammos[%d].max", i),
                               0, 2147483647.0, &s_ammoCfg[s_ammoCfgCount].max)) {
                    ok = 0; break;
                }
                s_ammoCfgCount++;
            }
        }
        /* M4 Rule-2 gameplay hooks (D992): damage / pickupqty / unlocks. */
        if (ok) {
            const struct jval *dm = jpGet(v, "damage");
            if (dm && dm->type == JV_OBJ) {
                const struct jval *g = jpGet(dm, "global");
                double d;
                if (g && !rommodNum(g, "modconfig.damage.global", 0, 1000, 0, &d))
                    ok = 0;
                else if (g)
                    s_rommodDamage = (f32)d;
            }
            const struct jval *pq = jpGet(v, "pickupqty");
            if (ok && pq && pq->type == JV_ARR) {
                for (int i = 0; i < pq->nchild; i++) {
                    const struct jval *e = pq->child[i];
                    const struct jval *ty = jpGet(e, "type");
                    const struct jval *qq = jpGet(e, "qty");
                    if (!ty || !qq || ty->type != JV_NUM || qq->type != JV_NUM)
                        continue;
                    int t, q;
                    if (!rommodInt(ty, FLD("modconfig.pickupqty[%d].type", i),
                                   -2147483647.0, 2147483647.0, &t) ||
                        !rommodInt(qq, FLD("modconfig.pickupqty[%d].qty", i), 0, 1 << 20, &q)) {
                        ok = 0; break;
                    }
                    if (t < 0 || t >= ROMMOD_AMMO_MAX)
                        continue;
                    s_rommodAmmoPickup[t] = q;
                    s_rommodAmmoPickupSet[t] = 1;
                }
            }
            const struct jval *uk = jpGet(v, "unlocks");
            if (ok && uk && uk->type == JV_OBJ) {
                const struct jval *al = jpGet(uk, "all");
                s_rommodUnlocksAll = 0;
                if (al && al->type == JV_NUM &&
                        !rommodInt(al, "modconfig.unlocks.all", 0, 1, &s_rommodUnlocksAll))
                    ok = 0;
            }
        }
    }

    free(rowUsed);
    jpFree(root);
    return ok;
}

/* D977: mod management (see rommod.h). */
static char s_cfgMod[64];
#define ROMMOD_LIST_MAX 32
static char s_modList[ROMMOD_LIST_MAX][64];
static int s_modListN;

PD_CONSTRUCTOR static void rommodConfigInit(void)
{
    configRegisterString("Game.Mod", s_cfgMod, sizeof(s_cfgMod));
}

const char *rommodConfiguredName(void) { return s_cfgMod; }

void rommodSetConfiguredName(const char *name)
{
    snprintf(s_cfgMod, sizeof(s_cfgMod), "%s", name ? name : "");
}


int rommodListRefresh(void)
{
    static const char *locs[3] = { "$S/mods", "$E/mods", "./mods" };
    s_modListN = 0;
    for (int l = 0; l < 3; l++) {
        char base[1024];
        snprintf(base, sizeof(base), "%s", sysResolvePath(locs[l]));
        DIR *d = opendir(base);
        if (!d)
            continue;
        struct dirent *de;
        while ((de = readdir(d)) != NULL && s_modListN < ROMMOD_LIST_MAX) {
            const char *fn = de->d_name;
            if (fn[0] == '.' || strlen(fn) >= sizeof(s_modList[0]))
                continue;
            char mj[1200];
            snprintf(mj, sizeof(mj), "%s/%s/.import/mod.json", base, fn);
            if (!fsExists(mj))
                continue;   /* e.g. a texture-pack-only mods/<name>/textures */
            int dup = 0;
            for (int k = 0; k < s_modListN; k++)
                if (!strcmp(s_modList[k], fn)) dup = 1;
            if (!dup)
                snprintf(s_modList[s_modListN++], sizeof(s_modList[0]), "%s", fn);
        }
        closedir(d);
    }
    /* sorted by name (insertion sort; the game's include/stdlib.h hides qsort) */
    for (int i = 1; i < s_modListN; i++) {
        char t[64];
        snprintf(t, sizeof(t), "%s", s_modList[i]);
        int j = i - 1;
        for (; j >= 0 && strcmp(s_modList[j], t) > 0; j--)
            memcpy(s_modList[j + 1], s_modList[j], sizeof(s_modList[0]));
        memcpy(s_modList[j + 1], t, sizeof(t));
    }
    return s_modListN;
}

const char *rommodListName(int i)
{
    return (i >= 0 && i < s_modListN) ? s_modList[i] : "";
}

/* ------------------------------------------------------------------------ */
/* D1041: live swap of a files-only mod at the next stage load.             */
/* ------------------------------------------------------------------------ */

/* langInit() loads these seven text banks into the PERMANENT bank once, at
 * boot (L<bank><E|J|P>); a stage-load swap cannot reach them. */
static int rommodIsBootResident(const char *name)
{
    static const char *const banks[] = { "gun", "title", "mpmenu", "propobj",
                                         "mpweapons", "options", "misc" };
    size_t n = strlen(name);
    if (n < 3 || name[0] != 'L')
        return 0;
    if (name[n - 1] != 'E' && name[n - 1] != 'J' && name[n - 1] != 'P')
        return 0;
    for (size_t i = 0; i < sizeof(banks) / sizeof(banks[0]); i++)
        if (strlen(banks[i]) == n - 2 && !strncmp(name + 1, banks[i], n - 2))
            return 1;
    return 0;
}

/* The parsed state is "live" when the mod only replaces raw file rows that a
 * stage load re-reads: no sidecars, texture band, table patches, limits,
 * modconfig or code, and no boot-resident text bank. */
static int rommodStateIsLive(const char **why)
{
    int pk = 0;
    for (int t = 0; t < ROMMOD_AMMO_MAX; t++)
        pk |= s_rommodAmmoPickupSet[t];
    if (s_sidecarCount)                       { *why = "it has model/level sidecars"; return 0; }
    if (s_texCount || s_texBandFile[0])       { *why = "it replaces the texture table"; return 0; }
    if (s_propTbl.count || s_chrTbl.count)    { *why = "it patches the prop/character tables"; return 0; }
    if (s_levelCount || s_fogCount || s_setupCount || s_memCount || s_bodies)
                                              { *why = "it patches level/fog/setup/memory tables"; return 0; }
    if (s_propLimit || s_castBufReq || s_itemBufReq)
                                              { *why = "it raises a capacity limit"; return 0; }
    if (s_weaponCfgCount || s_ammoCfgCount || s_rommodDamage != 1.0f || pk || s_rommodUnlocksAll)
                                              { *why = "it carries a modconfig gameplay layer"; return 0; }
    if (s_redirectCount)                      { *why = "it has audio redirects"; return 0; }
    for (int i = 0; i < s_fileCount; i++) {
        const char *nm = s_files[i].rename;
        if (!nm && s_files[i].table_index > 0 && s_files[i].table_index < file_entry_max)
            nm = file_resource_table[s_files[i].table_index].filename;
        if (nm && rommodIsBootResident(nm)) {
            *why = "it replaces a text bank that is loaded once at boot";
            return 0;
        }
    }
    *why = "";
    return 1;
}

/* Same verdict from the manifest alone, for F10 and as the pre-check before
 * anything is torn down. Any table key counts as "not live", even when empty. */
static int rommodPeekLive(const char *name, const char **why)
{
    char path[1024];
    u8 *js;
    u32 jsSize;
    struct jval *root;
    const struct jval *v;
    int live = 0;
    unsigned long long total = 0;

    *why = "its manifest cannot be read";
    snprintf(path, sizeof(path), "mods/%s/.import/mod.json", name);
    if (!rommodFindDataFile(path, path, sizeof(path)) ||
            !rommodReadFile(path, &js, &jsSize))
        return 0;
    jpPos = (const char *)js;
    jpErr = 0;
    jpDepth = 0;
    root = jpValue();
    if (!root || jpErr) {
        if (root) jpFree(root);
        free(js);
        return 0;
    }
    {
        static const char *const keys[] = { "textures", "levels", "limits", "setups",
            "memstrings", "headlists", "fog", "props", "chrs", "modconfig" };
        const char *bad = 0;
        if ((v = jpGet(root, "importer_version")) && (int)v->num != ROMMOD_IMPORTER_VERSION)
            bad = "it needs a re-import";
        for (size_t i = 0; !bad && i < sizeof(keys) / sizeof(keys[0]); i++)
            if (jpGet(root, keys[i]))
                bad = "it patches tables beyond file rows";
        if (!bad && (v = jpGet(root, "sidecars")) && v->nchild > 0)
            bad = "it has model/level sidecars";
        if (!bad && (v = jpGet(root, "audio")) &&
                (v = jpGet(v, "redirects")) && v->nchild > 0)
            bad = "it has audio redirects";
        if (!bad && (v = jpGet(root, "files")) && v->type == JV_ARR) {
            for (int i = 0; !bad && i < v->nchild; i++) {
                const struct jval *e = v->child[i];
                const struct jval *f = jpGet(e, "file");
                const struct jval *z = jpGet(e, "size");
                const struct jval *r = jpGet(e, "rename");
                const char *nm = (r && r->type == JV_STR && r->str) ? r->str :
                                 (f && f->type == JV_STR && f->str) ? f->str : "";
                const char *sl = strrchr(nm, '/');
                if (sl) nm = sl + 1;
                if (rommodIsBootResident(nm))
                    bad = "it replaces a text bank that is loaded once at boot";
                /* D1045: a size the full load would refuse is refused here */
                if (!z || z->type != JV_NUM ||
                        !(z->num >= 0 && z->num <= ROMMOD_MAX_FILE_SIZE))
                    bad = "its manifest has a bad file size";
                else
                    total = ((total + 15) & ~15ull) + (unsigned long long)z->num;
            }
        }
        if (!bad && total > s_arenaSize)
            bad = "its files do not fit the swap arena";
        if (!bad && !s_arenaBase)
            bad = "no swap arena was reserved at boot";
        if (bad) *why = bad; else { *why = ""; live = 1; }
    }
    jpFree(root);
    free(js);
    return live;
}

/* Everything the manifest and the active mod put into global state, back to
 * the vanilla values. Rows must be restored first (rommodRestoreRows). */
static void rommodResetState(void)
{
    for (int i = 0; i < s_fileCount; i++) {
        free(s_files[i].file);
        free(s_files[i].rename);
    }
    s_fileCount = 0;
    for (int i = 0; i < s_sidecarCount; i++)
        free(s_sidecars[i].rename);
    s_sidecarCount = 0; s_sideTotal = 0; s_sidePath[0] = 0; s_sideBase = 0;
    s_redirectCount = 0;
    free(s_texWords); s_texWords = NULL; s_texCount = 0; s_texTableLive = 0;
    s_texBandOff = 0; s_texBandSize = 0; s_texReserve = 0; s_texBase = 0;
    s_texBandFile[0] = 0;
    memset(&s_propTbl, 0, sizeof(s_propTbl));
    memset(&s_chrTbl, 0, sizeof(s_chrTbl));
    s_propLimit = 0; s_castBufReq = 0; s_itemBufReq = 0;
    s_levels = NULL; s_levelCount = 0;
    s_fog = NULL; s_fogCount = 0; s_fogVanillaRows = 0;
    s_bodies = s_maleHeads = s_femaleHeads = NULL;
    s_mem = NULL; s_memCount = 0;
    for (int i = 0; i < ROMMOD_SETUP_SLOTS; i++) s_setupNames[i] = NULL;
    s_setupCount = 0;
    s_weaponCfgCount = 0; s_ammoCfgCount = 0;
    s_rommodDamage = 1.0f; s_rommodUnlocksAll = 0;
    memset(s_rommodAmmoPickupSet, 0, sizeof(s_rommodAmmoPickupSet));
    free(s_romImg); s_romImg = NULL; s_romSize = 0; s_romBase = 0;
    free(s_sideImg); s_sideImg = NULL;
    s_baseRomSize = 0; s_baseSha1Have = 0; s_modRegion[0] = 0;
    s_importerVersion = 1; s_importerVersionHave = 0;
    s_patched = 0; s_active = 0; s_name[0] = 0;
    g_MaxProps = MAX_PROPS;
}

/* Forget the per-file state a stage load cached: poolRemaining is the
 * decompressed size of the LAST load of that file and is reused as the
 * allocation size of the next one (D48.3), so a swapped row must start over. */
static void rommodInvalidateRow(int ti)
{
    if (resource_lookup_data_array[ti].poolRemaining)
        sysLogPrintf(LOG_INFO, "rommod: swap cleared a cached size (0x%X) for file-table row %d (%s)",
                     resource_lookup_data_array[ti].poolRemaining, ti,
                     file_resource_table[ti].filename ? file_resource_table[ti].filename : "?");
    resource_lookup_data_array[ti].poolRemaining = 0;
    resource_lookup_data_array[ti].pc_size = 0;
    resource_lookup_data_array[ti].rom_remaining = 0;
}

/* Put the file-table rows the active mod replaced back. */
static void rommodRestoreRows(void)
{
    for (int i = 0; i < s_snapCount; i++) {
        const struct rommodSnap *n = &s_snap[i];
        file_resource_table[n->ti].hw_address = n->hw;
        file_resource_table[n->ti].filename = n->filename;
        resource_lookup_data_array[n->ti].rom_size = n->romSize;
        rommodInvalidateRow(n->ti);
    }
    s_snapCount = 0;
}

/* Returns 0 on success; on failure the state is vanilla. */
static int rommodSwapTo(const char *name)
{
    const char *why = "";

    rommodRestoreRows();
    rommodResetState();
    if (!name[0])
        return 0;
    if (rommodRequest(name) != 0) {
        rommodResetState();
        return -1;
    }
    if (!rommodStateIsLive(&why) || !s_arenaBase || s_romSize > s_arenaSize) {
        sysLogPrintf(LOG_WARNING, "rommod: swap to '%s' refused after load: %s",
                     name, why[0] ? why : "its files do not fit the swap arena");
        rommodResetState();
        return -1;
    }
    memcpy(portN64ToHost(s_arenaBase), s_romImg, s_romSize);
    memset((u8 *)portN64ToHost(s_arenaBase) + s_romSize, 0, 64);
    free(s_romImg);
    s_romImg = NULL;
    s_romBase = s_arenaBase;
    rommodPatchTable();
    for (int i = 0; i < s_fileCount; i++)
        if (s_files[i].table_index > 0 && s_files[i].table_index < file_entry_max)
            rommodInvalidateRow(s_files[i].table_index);
    s_swapLive = 1;
    return 0;
}

/* GE_MODSWAP=<name>|none[,<name>|none...]: dev request, one entry per stage
 * load (the first is applied at the first stage load). */
static char s_envSeq[256] = "";

static void rommodSwapNextFromEnv(void)
{
    char *comma;
    char *e = s_envSeq;
    if (!e[0])
        return;
    comma = strchr(e, ',');
    if (comma)
        *comma = 0;
    snprintf(s_swapName, sizeof(s_swapName), "%s", strcmp(e, "none") ? e : "");
    s_swapPending = 1;
    if (comma)
        memmove(s_envSeq, comma + 1, strlen(comma + 1) + 1);
    else
        s_envSeq[0] = 0;
}

static void rommodSwapEnvInit(void)
{
    const char *e;
    if (s_bootNote)
        return;
    s_bootNote = 1;
    e = getenv("GE_MODSWAP");
    if (e && *e) {
        snprintf(s_envSeq, sizeof(s_envSeq), "%s", e);
        rommodSwapNextFromEnv();
    }
}

void rommodRequestSwap(const char *name)
{
    const char *why = "";
    snprintf(s_swapName, sizeof(s_swapName), "%s", name ? name : "");
    s_swapPending = strcmp(s_swapName, s_active ? s_name : "") != 0;
    s_swapVerdict = s_swapLive && (!s_swapName[0] || rommodPeekLive(s_swapName, &why));
    if (s_swapPending && !s_swapVerdict)
        sysLogPrintf(LOG_INFO, "rommod: '%s' needs a restart to apply%s%s",
                     s_swapName[0] ? s_swapName : "(none)",
                     s_swapLive ? ": " : ": the running mod cannot be swapped out live",
                     s_swapLive ? why : "");
}

const char *rommodSwapTag(void)
{
    return s_swapVerdict ? "(next stage)" : "(restart)";
}

/* Called at the top of lvlStageLoad and of the front end's
 * load_briefing_text_for_stage (D1043), both #ifdef PORT and on the game
 * thread: inert unless a swap is pending. */
void rommodSwapApply(void)
{
    const char *why = "";
    char old[64];

    if (!s_swapPending)
        return;
    s_swapPending = 0;
    snprintf(old, sizeof(old), "%s", s_active ? s_name : "");
    if (!strcmp(s_swapName, old)) {
        rommodSwapNextFromEnv();
        return;
    }
    if (!s_swapLive) {
        sysLogPrintf(LOG_WARNING, "rommod: swap to '%s' needs a restart: the running mod "
                     "'%s' cannot be swapped out live",
                     s_swapName[0] ? s_swapName : "(none)", old);
        s_swapVerdict = 0;
        return;
    }
    if (s_swapName[0] && !rommodPeekLive(s_swapName, &why)) {
        sysLogPrintf(LOG_WARNING, "rommod: swap to '%s' needs a restart: %s", s_swapName, why);   /* s_swapName is non-empty here */
        s_swapVerdict = 0;
        return;
    }
    sysLogPrintf(LOG_INFO, "rommod: live swap '%s' -> '%s' (stage load or briefing, D1043)",
                 old[0] ? old : "(none)", s_swapName[0] ? s_swapName : "(none)");
    {
        char want[64];
        snprintf(want, sizeof(want), "%s", s_swapName);
        if (rommodSwapTo(want) != 0) {
            sysLogPrintf(LOG_WARNING, "rommod: swap to '%s' failed; restoring '%s'",
                         want, old[0] ? old : "(none)");
            if (rommodSwapTo(old) != 0) {
                sysLogPrintf(LOG_ERROR, "rommod: could not restore '%s'; running unmodded", old);
                rommodSetConfiguredName("");
            }
            s_swapVerdict = 0;
        }
    }
    s_swapLive = 1;
    rommodSwapNextFromEnv();
}

/* D1045: an RZ row's stream must be complete and inflate to a sane size;
 * a model row's header counts must leave its root node inside the file. */
static int rommodCheckRow(const char *what, int idx, const char *name, const u8 *buf,
                          u32 size, int ns, int nt, u32 *dsize)
{
    u32 out = size;
    const char *why = "";
    /* D1050/D1052: a text-bank or setup-file row needs its decompressed
     * bytes kept (not just checked and discarded, as rzCheckStream does) so
     * modvalidateTextBank()/modvalidateSetupFile() can walk its content
     * below. NULL for every other row class, and for a raw (non-RZ) file,
     * which validates straight out of `buf`. */
    u8 *bankBuf = NULL;
    int isTextBank = modvalidateIsTextBankName(name, NULL);
    int isSetupFile = modvalidateIsSetupName(name, NULL);
    int needsKeptBytes = isTextBank || isSetupFile;
    /* The briefing loader (front.c, load_briefing_text_for_stage) reads a
     * Ubrief*Z file into a fixed 0x200-byte buffer, in place: a larger
     * compressed file would be DMA'd to before the buffer (ob.c
     * load_resource). Vanilla and GF64/TND64 briefings are under 0x40. */
    if ((!strncmp(name, "Ubrief", 6) || strstr(name, "/Ubrief")) && size > 0x200) {
        sysLogPrintf(LOG_ERROR, "rommod: %s[%d] (%s) refused: %u bytes; a briefing is "
                     "loaded into a 0x200-byte buffer", what, idx, name, size);
        return 0;
    }
    if (size >= 2 && buf[0] == 0x11 && buf[1] == 0x72) {
        if (needsKeptBytes) {
            bankBuf = (u8 *)malloc(ROMMOD_MAX_INFLATE);
            if (!bankBuf || !rzInflateToBuffer(buf, size, bankBuf, ROMMOD_MAX_INFLATE, &out, &why)) {
                sysLogPrintf(LOG_ERROR, "rommod: %s[%d] (%s) refused: compressed stream %s "
                             "(limit 0x%X bytes)", what, idx, name,
                             bankBuf ? why : "could not be checked (out of memory)", ROMMOD_MAX_INFLATE);
                free(bankBuf);
                return 0;
            }
        } else if (!rzCheckStream(buf, size, ROMMOD_MAX_INFLATE, &out, &why)) {
            sysLogPrintf(LOG_ERROR, "rommod: %s[%d] (%s) refused: compressed stream %s "
                         "(limit 0x%X bytes)", what, idx, name, why, ROMMOD_MAX_INFLATE);
            return 0;
        }
    }
    if (ns >= 0 && nt >= 0 && 8ull * (u32)ns + 12ull * (u32)nt > out) {
        sysLogPrintf(LOG_ERROR, "rommod: %s[%d] (%s) refused: ns %d / nt %d put the root "
                     "node past the file's 0x%X bytes", what, idx, name, ns, nt, out);
        free(bankBuf);
        return 0;
    }
    if (isTextBank) {
        char reason[256];
        const u8 *tbBuf = bankBuf ? bankBuf : buf;
        u32 tbSize = bankBuf ? out : size;
        if (!modvalidateTextBank(name, tbBuf, tbSize, reason, sizeof(reason))) {
            sysLogPrintf(LOG_ERROR, "rommod: %s[%d] (%s) refused: text bank %s",
                         what, idx, name, reason);
            free(bankBuf);
            return 0;
        }
    }
    if (isSetupFile) {
        char reason[256];
        const u8 *sfBuf = bankBuf ? bankBuf : buf;
        u32 sfSize = bankBuf ? out : size;
        if (!modvalidateSetupFile(name, sfBuf, sfSize, reason, sizeof(reason))) {
            sysLogPrintf(LOG_ERROR, "rommod: %s[%d] (%s) refused: setup file %s",
                         what, idx, name, reason);
            free(bankBuf);
            return 0;
        }
    }
    free(bankBuf);
    if (dsize)
        *dsize = out;
    return 1;
}

/* D1045: a prop/guard table row's header counts against the mod sidecar of
 * the same name (the file the loader will apply them to). Rows naming a
 * file the mod does not ship are left to the compiled header. */
static int rommodCheckModelRows(const char *key, const struct rommodModelTable *t)
{
    for (int i = 0; i < t->count; i++) {
        const struct rommodModelRow *r = &t->rows[i];
        for (int k = 0; k < s_sidecarCount; k++) {
            const struct rommodSideRow *sr = &s_sidecars[k];
            const char *nm = sr->rename ? sr->rename : file_resource_table[sr->table_index].filename;
            if (!nm || strcmp(nm, r->name))
                continue;
            if (8ull * (u32)r->ns + 12ull * (u32)r->nt > sr->dsize) {
                sysLogPrintf(LOG_ERROR, "rommod: %s.rows[%d] (%s) refused: ns %d / nt %d put "
                             "the root node past the file's 0x%X bytes", key, i, r->name,
                             r->ns, r->nt, sr->dsize);
                return 0;
            }
            break;
        }
    }
    return 1;
}

static int rommodRequestOne(const char *name);

int rommodRequest(const char *name)
{
    int rc = rommodRequestOne(name);
    /* D1045: a refused mod must leave nothing behind (a parsed texture
     * table alone switches the D412b DMA guard on for the vanilla game). */
    if (rc != 0)
        rommodResetState();
    return rc;
}

static int rommodRequestOne(const char *name)
{
    char jsonPath[1024];
    u8 *js;
    u32 jsSize;

    if (!name || !*name)
        return 0; /* no mod: everything stays a no-op */

    snprintf(jsonPath, sizeof(jsonPath), "mods/%s/.import/mod.json", name);
    if (!rommodFindDataFile(jsonPath, jsonPath, sizeof(jsonPath))) {
        sysLogPrintf(LOG_ERROR,
                     "rommod: mods/%s/.import/mod.json not found (run "
                     "tools_pc/modprepare.py first; searched $S/, $E/, ./)",
                     name);
        return -1;
    }

    if (!rommodReadFile(jsonPath, &js, &jsSize)) {
        sysLogPrintf(LOG_ERROR, "rommod: cannot read %s", jsonPath);
        return -1;
    }
    if (!rommodParseManifest(jsonPath, js, jsSize)) {
        free(js);
        return -1;
    }
    free(js);

    /* M4 config-only mod (D993): a modconfig.txt-only mod (no ROM bytes) has
     * rom_size 0 + no file rows + no texture band; it applies the modconfig
     * section into the game's tables over the vanilla base. Accept it when it
     * is exactly that shape (no content rows that would need a backing image).
     * A content mod with a zero-size image is still an error. */
    int configOnly = (s_romSize == 0 && s_fileCount == 0 && !s_texBandFile[0]);
    if (!s_baseRomSize) {
        sysLogPrintf(LOG_ERROR, "rommod: manifest missing base_rom_size");
        return -1;
    }
    if (!configOnly && !s_romSize) {
        sysLogPrintf(LOG_ERROR, "rommod: manifest missing rom_size");
        return -1;
    }
    if (configOnly)
        sysLogPrintf(LOG_INFO,
                     "rommod: config-only mod '%s' (no ROM bytes; "
                     "modconfig overrides only)", name);

    /* M3 compat stamp: an importer bump, a region mismatch, or a different
     * base ROM is a hard error — re-importing the mod is the fix. Hash the
     * base ROM FILE on disk: rommodRequest() runs before romdataInit(), so
     * the ROM is not in memory yet, and romdataInit byte-swaps ranges in
     * place afterwards anyway. */
    static const char buildRegion[] =
#if defined(VERSION_EU)
        "pal-final"
#elif defined(VERSION_JP)
        "jpn-final"
#else
        "ntsc-final"
#endif
        ;
    if (s_importerVersion != ROMMOD_IMPORTER_VERSION) {
        if (s_importerVersionHave)
            sysLogPrintf(LOG_ERROR,
                         "rommod: mod '%s' was imported by importer v%d, "
                         "this build needs v%d: re-import it "
                         "(tools_pc/modprepare.py)",
                         name, s_importerVersion, ROMMOD_IMPORTER_VERSION);
        else
            sysLogPrintf(LOG_ERROR,
                         "rommod: mod '%s' has no compat stamp (legacy "
                         "manifest): re-import it (tools_pc/modprepare.py)",
                         name);
        return -1;
    }
    if (strcmp(s_modRegion, buildRegion) != 0) {
        sysLogPrintf(LOG_ERROR,
                     "rommod: mod '%s' was prepared for %s, this build is %s",
                     name, s_modRegion[0] ? s_modRegion : "(unstamped)",
                     buildRegion);
        return ROMMOD_ERR_REGION;   /* main.c defers this past the D978 hand-off */
    }
    {
        char basePath[1024];
        u8 got[20];
        int have = 0;
        if (romdataResolveBasePath(basePath, sizeof(basePath))) {
            /* sysResolvePath() returns a static buffer; use it now. */
            char resolved[1024];
            snprintf(resolved, sizeof(resolved), "%s",
                     sysResolvePath(basePath));
            have = sha1File(resolved, got) == 0;
        }
        if (!s_baseSha1Have || !have ||
                memcmp(s_baseSha1, got, 20) != 0) {
            char want[41], thisr[41];
            sha1Hex(s_baseSha1, want);
            if (have)
                sha1Hex(got, thisr);
            else
                snprintf(thisr, sizeof(thisr), "unreadable");
            sysLogPrintf(LOG_ERROR,
                         "rommod: mod '%s' was prepared against a "
                         "different base ROM (sha1 %.12s, this ROM %.12s)",
                         name, want, thisr);
            return -1;
        }
    }
    /* M1 per-file layout: the mod image is one heap pack of the per-row
     * files (<modroot>/<row.file>, "files/<NAME>") and, when the manifest
     * carries a texture band file, <modroot>/<band_file>
     * ("segs/textures.bin"); every chunk starts 16-byte aligned (zero
     * padding). Each row's off is rewritten to its packed offset,
     * s_texBandOff to the band's packed offset, and s_romSize becomes the
     * packed total — everything downstream (rommodLoadExtension /
     * rommodPatchTable / the texture patch) keeps working on
     * s_romImg/s_romSize/row offsets unchanged. The whole-ROM image and
     * its N64-magic/size checks are gone with the layout: the files are
     * verified against their manifest rows instead. */
    /* Audio redirects still name offsets in a mod ROM image, which this
     * layout no longer has; no importer writes them, so refuse instead of
     * remapping DMA to the wrong bytes. */
    if (s_redirectCount) {
        sysLogPrintf(LOG_ERROR,
                     "rommod: mod '%s' has %d audio redirect(s), which the "
                     "per-file layout does not support yet", name,
                     s_redirectCount);
        return -1;
    }
    char mdir[1024];
    snprintf(mdir, sizeof(mdir), "%s", jsonPath);
    /* modListDir hands us "<modsdir><sep><name>/.import/mod.json" with any
     * mix of separators (the mods dir comes back from the ini as e.g.
     * "data\\mods"). Find the ".import" path segment and strip it: the
     * per-file rows resolve against the directory BEFORE it. */
    char *ip = 0;
    for (char *p = mdir; (p = strstr(p, ".import")) != 0; p++) {
        if ((p == mdir || p[-1] == '/' || p[-1] == '\\') &&
            (p[7] == 0 || p[7] == '/' || p[7] == '\\'))
            ip = p;
    }
    if (!ip) {
        sysLogPrintf(LOG_ERROR, "rommod: %s is not under a .import/ dir",
                     jsonPath);
        return -1;
    }
    char modroot[1024];
    size_t n = (size_t)(ip - mdir);
    while (n && (mdir[n - 1] == '/' || mdir[n - 1] == '\\'))
        n--;
    memcpy(modroot, mdir, n);
    modroot[n] = 0;

    /* The band file holds the runtime's copy range verbatim (band_size +
     * 0x20 DMA slack, clamped at the mod ROM end exactly as
     * rommodLoadExtension clamps it); s_romSize is still the manifest's
     * (informational) mod ROM size here, so the same clamp applies. */
    u32 bandSize = 0;
    if (s_texBandFile[0]) {
        bandSize = s_texBandSize + 0x20;
        if (s_texBandOff >= s_romSize)
            bandSize = 0;
        else if ((unsigned long long)s_texBandOff + bandSize > s_romSize)   /* D1045: no u32 wrap */
            bandSize = s_romSize - s_texBandOff;
    }

    /* D1045: summed in 64 bits and capped; every size is already <= 32 MiB. */
    unsigned long long total = 0;
    for (int i = 0; i < s_fileCount; i++) {
        total = (total + 15) & ~15ull;
        total += s_files[i].size;
    }
    if (bandSize) {
        total = (total + 15) & ~15ull;
        total += bandSize;
    }
    if (total > ROMMOD_MAX_PACK) {
        sysLogPrintf(LOG_ERROR, "rommod: mod '%s' refused: its files pack to %llu bytes "
                     "(limit %u)", name, total, ROMMOD_MAX_PACK);
        return -1;
    }
    /* calloc: the 16-byte alignment gaps must read as zero. A DMA that
     * rounds up past a file's end (texLoad does) must see stable bytes. */
    u8 *img = (u8 *)calloc(1, (size_t)total + 16);
    if (!img)
        return -1;
    u32 pos = 0;
    for (int i = 0; i < s_fileCount; i++) {
        char fpath[2048];
        u32 start = (pos + 15) & ~15u;
        snprintf(fpath, sizeof(fpath), "%s/%s", modroot, s_files[i].file);
        if (!rommodReadExact(fpath, img + start, s_files[i].size)) {
            free(img);
            return -1;
        }
        s_files[i].off = start;
        pos = start + s_files[i].size;
    }
    if (bandSize) {
        char fpath[2048];
        u32 start = (pos + 15) & ~15u;
        snprintf(fpath, sizeof(fpath), "%s/%s", modroot, s_texBandFile);
        if (!rommodReadExact(fpath, img + start, bandSize)) {
            free(img);
            return -1;
        }
        s_texBandOff = start;
        pos = start + bandSize;
    }
    s_romSize = pos;
    s_romImg = img;

    /* D1045: every raw row that is an RZ file must inflate cleanly. */
    for (int i = 0; i < s_fileCount; i++)
        if (!rommodCheckRow("files", i, s_files[i].file, img + s_files[i].off,
                            s_files[i].size, -1, -1, NULL))
            return -1;

    /* D1045: modside.bin is read here, checked against every sidecar row,
     * and copied into the cart mapping later (rommodLoadExtension), so a
     * short or corrupt image is refused before anything is applied. */
    if (s_sideTotal) {
        FSFile *f = fsOpen(s_sidePath, "rb");
        u32 have = f ? (u32)fsSize(f) : 0;
        int okRead = 0;
        if (f && have >= s_sideTotal && (s_sideImg = (u8 *)malloc((size_t)s_sideTotal + 16)) != NULL)
            okRead = fsRead(f, s_sideImg, (int32_t)s_sideTotal) == (int32_t)s_sideTotal;
        if (f)
            fsClose(f);
        if (!okRead) {
            sysLogPrintf(LOG_ERROR, "rommod: mod '%s' refused: %s is %u bytes, the sidecar "
                         "rows need %u", name, s_sidePath, have, s_sideTotal);
            return -1;
        }
        for (int i = 0; i < s_sidecarCount; i++) {
            struct rommodSideRow *r = &s_sidecars[i];
            const char *nm = r->rename ? r->rename : file_resource_table[r->table_index].filename;
            if (!rommodCheckRow("sidecars", i, nm ? nm : "?", s_sideImg + r->offset,
                                r->size, r->ns, r->nt, &r->dsize))
                return -1;
        }
        if (!rommodCheckModelRows("props", &s_propTbl) || !rommodCheckModelRows("chrs", &s_chrTbl))
            return -1;
    }

    snprintf(s_name, sizeof(s_name), "%s", name);
    s_active = 1;

    {
        char stamp[41];
        sha1Hex(s_baseSha1, stamp);
        sysLogPrintf(LOG_INFO,
                     "rommod: mod '%s' stamp ok (sha1 %.12s, %s, "
                     "importer v%d)",
                     s_name, stamp, s_modRegion, s_importerVersion);
    }

    /* Prop pool (g_Props): Setup Editor mods built for the 8 MB Expansion
     * Pak place more props than vanilla's 600 (GF64 Dam exhausts it; the
     * mod's own code raises the pool). Link more slots only for a mod. */
    g_MaxProps = s_propLimit ? s_propLimit : ROMMOD_DEFAULT_PROPS;
    if (g_MaxProps > PORT_PROPS_CEIL)
        g_MaxProps = PORT_PROPS_CEIL;
    if (g_MaxProps < MAX_PROPS)
        g_MaxProps = MAX_PROPS;
    {
        const char *why = "";
        s_swapLive = rommodStateIsLive(&why);
        s_swapVerdict = s_swapLive;
        if (s_swapLive)
            sysLogPrintf(LOG_INFO, "rommod: mod '%s' is files-only (live-swappable at a stage load)", s_name);
        else
            sysLogPrintf(LOG_INFO, "rommod: mod '%s' is restart-only: %s", s_name, why);
    }
    sysLogPrintf(LOG_INFO,
                 "rommod: mod '%s' requested (packed %u bytes from %d "
                 "files%s, base %u; %d sidecar rows, %d audio redirects)",
                 s_name, s_romSize, s_fileCount,
                 s_texBandFile[0] ? " + 1 texture band" : "",
                 s_baseRomSize, s_sidecarCount, s_redirectCount);
    return 0;
}

static u32 s_cartExtra = 0;   /* bytes past the vanilla images in the cart mapping */

unsigned int rommodReserveSize(void)
{
    rommodSwapEnvInit();
    if (!s_arenaDecided) {
        s_arenaDecided = 1;
        /* D1041: the swap arena exists only when a swap is possible (an
         * installed mod, or the GE_MODSWAP dev request): an install with no
         * mods keeps the exact old mapping. */
        if (s_swapPending || rommodListRefresh() > 0)
            s_arenaSize = ROMMOD_SWAP_ARENA;
    }
    s_cartExtra = (s_active ? s_texReserve + s_romSize + s_sideTotal : 0) + s_arenaSize;
    return s_cartExtra;
}

/* Valid cart bytes past the vanilla images: the boot mod region AND the swap
 * arena, whether or not a mod is active right now. */
unsigned int rommodCartExtent(void)
{
    return s_cartExtra;
}

int rommodLoadExtension(unsigned int base)
{
    if (s_arenaSize)
        s_arenaBase = base + (s_active ? s_texReserve + s_romSize + s_sideTotal : 0);
    if (!s_active)
        return 0;

    /* Texture band copy FIRST: g_Textures offsets are 24-bit and relative
     * to the vanilla _imagesSegmentRomStart, so the band must sit within
     * 16 MiB of it (the mod ROM copy itself is too far away). */
    if (s_texReserve) {
        u32 n = s_texBandSize + 0x20;
        /* D1213: the same clamp as the pack step, in 64 bits. A textures
         * section whose band was never loaded keeps the manifest's raw
         * band_off here, so off >= s_romSize must copy nothing, not wrap. */
        if (s_texBandOff >= s_romSize)
            n = 0;
        else if ((unsigned long long)s_texBandOff + n > s_romSize)
            n = s_romSize - s_texBandOff;
        if (n > s_texReserve)
            n = s_texReserve;
        /* D971: `base` and the s_*Base values are N64 cart addresses (the
         * texture-band delta and rommodRedirectCartAddr need cart space);
         * memory is written through portN64ToHost, which is the identity on
         * Windows/Linux and adds PORT_ADDR_BASE on arm64 macOS. */
        memset(portN64ToHost(base), 0, s_texReserve);
        memcpy(portN64ToHost(base), s_romImg + s_texBandOff, n);
        s_texBase = base;
        base += s_texReserve;
    }

    memcpy(portN64ToHost(base), s_romImg, s_romSize);
    free(s_romImg);
    s_romImg = NULL;
    s_romBase = base;

    if (s_sideTotal && s_sideImg) {
        /* D1045: read and checked by rommodRequest() */
        memcpy(portN64ToHost(base + s_romSize), s_sideImg, s_sideTotal);
        free(s_sideImg);
        s_sideImg = NULL;
        s_sideBase = base + s_romSize;
    }

    sysLogPrintf(LOG_INFO, "rommod: mod ROM at 0x%llX (+ sidecars 0x%X)",
                 (unsigned long long)s_romBase, s_sideTotal);
    return 1;
}

unsigned int rommodTotalSize(void)
{
    return s_active ? s_texReserve + s_romSize + s_sideTotal : 0;
}

unsigned int rommodRomBase(void)
{
    return s_active ? (unsigned int)s_romBase : 0;
}

/* D409: fixed 64 KiB. Measured GF64 delta for the seven startup language
 * banks is +0x8070 over vanilla (0xB470 vs 0x3400 inflated); the vanilla
 * bank leaves only ~7-19 KiB headroom before the 0x38000 music heap, so any
 * full-content mod overflows it. 64 KiB covers GF64 with margin; a mod that
 * still overflows spins in mempAllocBytesInBank (loud heartbeat dump). */
#define ROMMOD_PERMANENT_EXTRA_BYTES  0x10000

const char *rommodActiveName(void)
{
    return s_active ? s_name : "";
}

unsigned int rommodPermanentExtra(void)
{
    return s_active ? ROMMOD_PERMANENT_EXTRA_BYTES : 0;
}

unsigned int rommodTextureCount(void)
{
    return (unsigned int)s_texCount;
}

unsigned int rommodCastBufSize(void)
{
    if (!s_active || s_castBufReq <= ROMMOD_PC_CAST_BUF)
        return ROMMOD_PC_CAST_BUF;
    return (s_castBufReq + 0x3Fu) & ~0x3Fu;
}

unsigned int rommodItemBufSize(void)
{
    if (!s_active || s_itemBufReq <= ROMMOD_PC_ITEM_BUF)
        return ROMMOD_PC_ITEM_BUF;
    return (s_itemBufReq + 0x3Fu) & ~0x3Fu;
}

unsigned int rommodTextureCap(unsigned int vanillaCap)
{
    if (!s_texTableLive)
        return vanillaCap;
    return ((unsigned int)s_texCount > vanillaCap) ? (unsigned int)s_texCount
                                                   : vanillaCap;
}

/* Rewrite g_Textures from the mod's table. Runs from rommodPatchTable()
 * (obInit), i.e. after image_entries_load() has already turned vanilla sizes
 * into offsets, so this writes final offsets directly:
 *   entry[i].dataoffset = (band copy - _imagesSegmentRomStart) + cumsum
 * texLoad() then computes _imagesSegmentRomStart + offset exactly as on
 * N64 — including the 8-byte-aligned DMA + (offset & 7) decode start, which
 * lands on the true byte for any band alignment (GF64's is 4 mod 8).
 * PC word layout (image.h): dataoffset bits 0-23, hitTexture 24-27,
 * hitSound 28-31 — numerically the same as the N64 word, so the mod's hit
 * byte is kept as-is. Detail-flag words are zeroed (GF64's 4-byte table has
 * none). */
_Static_assert(sizeof(struct image_entry) == 8,
               "rommodPatchTextures writes g_Textures as u32 pairs");

static void rommodPatchTextures(void)
{
    extern u8 _imagesSegmentRomStart;
    int n = (s_texCount > ROMMOD_TEXNUM_REACH ? s_texCount
                                              : ROMMOD_TEXNUM_REACH) + 1;
    u32 *t;
    u32 delta, off;
    int i;

    if (!s_texCount || !s_texBase)
        return;
    /* D1237: s_texBase is a cart (N64) address (D971), but the linked
     * segment marker's address is a host address -- identical on
     * Windows/Linux, PORT_ADDR_BASE higher on arm64 macOS. Compare in cart
     * space; comparing the raw host address made the guard fire on every
     * macOS mod load and kept the vanilla texture table under mod textures
     * (bad DMAs, then SIGBUS in texInflateNonZlib). portHostToN64 is the
     * identity where PORT_ADDR_BASE is 0. */
    const uintptr_t imagesStart = (uintptr_t)portHostToN64(&_imagesSegmentRomStart);
    delta = (u32)(s_texBase - imagesStart);
    if (imagesStart > s_texBase ||
            delta + s_texBandSize > 0xFFFFFFu) {
        sysLogPrintf(LOG_ERROR,
                     "rommod: texture band copy out of 24-bit reach "
                     "(delta 0x%X + 0x%X); keeping vanilla textures",
                     delta, s_texBandSize);
        return;
    }
    t = (u32 *)calloc((unsigned long long)n, sizeof(struct image_entry));
    if (!t) {
        sysLogPrintf(LOG_ERROR, "rommod: out of memory for the texture "
                     "table; keeping vanilla textures");
        return;
    }
    off = delta;
    for (i = 0; i < s_texCount; i++) {
        t[2 * i]     = (s_texWords[i] & 0xFF000000u) | off;
        t[2 * i + 1] = 0;
        off += s_texWords[i] & 0x7FFFFFu;
    }
    /* End entry (texLoad reads [n+1] for the last size) + a zero-size tail
     * up to the texnum reach, so a texnum past the mod's table decodes as an
     * empty texture instead of reading past the allocation. */
    for (; i < n; i++) {
        t[2 * i]     = off;
        t[2 * i + 1] = 0;
    }
    g_Textures = (struct image_entry *)t;
    s_texTableLive = 1;
    sysLogPrintf(LOG_INFO,
                 "rommod: texture table patched (%d textures, band copy at "
                 "0x%llX, delta 0x%X)", s_texCount,
                 (unsigned long long)s_texBase, delta);
}

/* Skeleton map for one model table: N64 skeleton address -> our compiled
 * ModelSkeleton, learned from vanilla's own rows (vanilla row j uses N64
 * skeleton vanSkel[j] == its compiled header's Skeleton). Must run BEFORE
 * the table is overwritten. `hdrAt(j)` returns vanilla row j's compiled
 * header (NULL at the terminator). */
enum { ROMMOD_MAXSK = 64 };
struct rommodSkelMap { u32 n64[ROMMOD_MAXSK]; ModelSkeleton *pc[ROMMOD_MAXSK];
                       int n; };

static void rommodSkelLearn(struct rommodSkelMap *m,
                            const struct rommodModelTable *t,
                            ModelFileHeader *(*hdrAt)(int), int cap)
{
    int i, k;
    m->n = 0;
    for (i = 0; i < t->vanSkelCount && i < cap; i++) {
        ModelFileHeader *h = hdrAt(i);
        if (!h)
            break;
        for (k = 0; k < m->n && m->n64[k] != t->vanSkel[i]; k++)
            ;
        if (k == m->n && m->n < ROMMOD_MAXSK) {
            m->n64[m->n] = t->vanSkel[i];
            m->pc[m->n++] = h->Skeleton;
        }
    }
}

/* Fresh PC ModelFileHeader from a mod row: counts + radius from the mod's
 * N64 header; RootNode/Switches/Textures stay NULL — load_object_fill_header
 * derives them at load time exactly as for a compiled header. A skeleton no
 * vanilla row uses has no PC equivalent: fall back to the first mapped one
 * and count it. */
static ModelFileHeader *rommodMakeHeader(const struct rommodModelRow *r,
                                         const struct rommodSkelMap *m,
                                         int *unmapped)
{
    ModelFileHeader *h = (ModelFileHeader *)calloc(1, sizeof(*h));
    int k;
    if (!h)
        return NULL;
    for (k = 0; k < m->n && m->n64[k] != r->sk; k++)
        ;
    if (k == m->n) {
        k = 0;
        (*unmapped)++;
    }
    h->Skeleton = m->pc[k];
    h->numSwitches = (s16)r->ns;
    h->numMatrices = (s16)r->nm;
    h->BoundingVolumeRadius = r->radius;
    h->numRecords = (s16)r->nr;
    h->numtextures = (s16)r->nt;
    return h;
}

static ModelFileHeader *rommodPropHdr(int i) { return PitemZ_entries[i].header; }
static ModelFileHeader *rommodChrHdr(int i)  { return c_item_entries[i].header; }

/* Rebuild PitemZ_entries from the mod's item table (props). */
static void rommodPatchProps(void)
{
    struct rommodSkelMap m;
    ItemModelFileRecord *tbl;
    int unmapped = 0, i;

    if (!s_propTbl.count)
        return;
    rommodSkelLearn(&m, &s_propTbl, rommodPropHdr, g_PitemZCount);
    if (!m.n) {
        sysLogPrintf(LOG_ERROR, "rommod: no prop skeletons mapped; keeping "
                     "vanilla props");
        return;
    }
    tbl = (ItemModelFileRecord *)calloc(
        (unsigned long long)(s_propTbl.count + 1), sizeof(*tbl));
    if (!tbl)
        return;
    for (i = 0; i < s_propTbl.count; i++) {
        const struct rommodModelRow *r = &s_propTbl.rows[i];
        ModelFileHeader *h = rommodMakeHeader(r, &m, &unmapped);
        if (!h) {
            /* D1160: the half-built table used to leak here (so did the rows already made).
             * Behaviour is unchanged: vanilla PitemZ_entries stays in place. */
            free(tbl);
            return;
        }
        tbl[i].header = h;
        tbl[i].filename = r->name;
        tbl[i].scale = r->scale;
    }
    /* Terminator: NULL header, like vanilla's last row. */
    tbl[i].header = NULL;
    tbl[i].filename = "";
    tbl[i].scale = 1.0f;
    PitemZ_entries = tbl;
    g_PitemZCount = s_propTbl.count + 1;
    sysLogPrintf(LOG_INFO, "rommod: item table rebuilt (%d props, %d "
                 "skeletons mapped, %d unmapped)", s_propTbl.count, m.n,
                 unmapped);
}

/* Rebuild c_item_entries from the mod's Guard List (bodies + heads). */
static void rommodPatchChrs(void)
{
    struct rommodSkelMap m;
    struct ChrModelFileRecord *tbl;
    int unmapped = 0, i;

    if (!s_chrTbl.count)
        return;
    rommodSkelLearn(&m, &s_chrTbl, rommodChrHdr, ROMMOD_MAX_MODEL_ROWS);
    if (!m.n) {
        sysLogPrintf(LOG_ERROR, "rommod: no chr skeletons mapped; keeping "
                     "vanilla bodies");
        return;
    }
    /* +1: a zeroed {0, 0, 1.0, 0.0, ...} end row, like vanilla's. */
    tbl = (struct ChrModelFileRecord *)calloc(
        (unsigned long long)(s_chrTbl.count + 1), sizeof(*tbl));
    if (!tbl)
        return;
    for (i = 0; i < s_chrTbl.count; i++) {
        const struct rommodModelRow *r = &s_chrTbl.rows[i];
        ModelFileHeader *h = rommodMakeHeader(r, &m, &unmapped);
        if (!h) {
            /* D1160: the half-built table used to leak here (so did the rows already made).
             * Behaviour is unchanged: vanilla c_item_entries stays in place. */
            free(tbl);
            return;
        }
        tbl[i].header = h;
        tbl[i].filename = r->name;
        tbl[i].scale = r->scale;
        tbl[i].pov = r->pov;
        tbl[i].isMale = (u8)r->male;
        tbl[i].hasHead = (u8)r->head;
    }
    tbl[i].scale = 1.0f;
    c_item_entries = tbl;
    sysLogPrintf(LOG_INFO, "rommod: guard list rebuilt (%d bodies/heads, %d "
                 "skeletons mapped, %d unmapped)", s_chrTbl.count, m.n,
                 unmapped);
}

/* Apply the mod's levelinfotable rows (bg/stan file names, world scale,
 * visibility), matched by level ID. The table has the same row count in
 * every GE ROM; rows are updated in place, never added. */
static void rommodPatchLevels(void)
{
    int n = 0;
    for (int i = 0; i < s_levelCount; i++) {
        const struct rommodLevelRow *r = &s_levels[i];
        /* No terminator row: the table ends with the LEVELID_MAX entry. */
        for (int j = 0; ; j++) {
            if (levelinfotable[j].levelID != r->level) {
                if (levelinfotable[j].levelID == LEVELID_MAX)
                    break;
                continue;
            }
            levelinfotable[j].bg_seg_filename = r->bg;
            levelinfotable[j].bg_stan_filename = r->stan;
            levelinfotable[j].levelscale = r->scale;
            levelinfotable[j].visibility = r->vis;
            levelinfotable[j].unknownfloat = r->unk;
            n++;
            break;
        }
    }
    if (s_levelCount)
        sysLogPrintf(LOG_INFO, "rommod: level table patched (%d/%d rows)",
                     n, s_levelCount);
}

/* Apply the mod's fog_tables (per-level fog distances, visibility, sky and
 * water). Pointer-free rows, overwritten in place: the mod's row count
 * (incl. the Id-0 end row) must fit vanilla's, else the table is left alone
 * and the mismatch reported (a larger table would need the pointer
 * treatment the model tables get). */
static void rommodPatchFog(void)
{
    if (!s_fogCount)
        return;
#if defined(VERSION_EU)
    /* D970: the PAL EnvironmentRecord is a different layout (src/game/bgfog.h:
     * s16 blend/far fog, s16 fog intensities, no MinVisrange/Intensity tail,
     * a different sky record). Mod fog rows are authored against the NTSC
     * f32 layout, so writing them here would truncate/misplace values. */
    sysLogPrintf(LOG_WARNING, "rommod: mod fog tables are NTSC-layout; "
                 "keeping vanilla fog on PAL");
    return;
#else
    if (s_fogCount > s_fogVanillaRows) {
        sysLogPrintf(LOG_ERROR, "rommod: mod fog table has %d rows, vanilla "
                     "%d; keeping vanilla fog", s_fogCount, s_fogVanillaRows);
        return;
    }
    for (int i = 0; i < s_fogCount; i++) {
        const double *f = s_fog[i];
        EnvironmentRecord *e = &fog_tables[i];
        e->Id = (u32)f[0];
        e->Visibility.BlendMultiplier = (f32)f[1];
        e->Visibility.FarFog = (f32)f[2];
        e->Visibility.Nfd.NearFog = (f32)f[3];
        e->Visibility.Nfd.MaxVisRange = (f32)f[4];
        e->Visibility.Nfd.MaxObfuscationRange = (f32)f[5];
        e->Visibility.MinVisrange = (f32)f[6];
        e->Visibility.Intensity = (u32)f[7];
        e->Fog.DifferenceFromFarIntensity = (s32)f[8];
        e->Fog.FarIntensity = (s32)f[9];
        e->Sky.Red = (u8)f[10];
        e->Sky.Green = (u8)f[11];
        e->Sky.Blue = (u8)f[12];
        e->Sky.Clouds = (u8)f[13];
        e->Sky.CloudRepeat = (f32)f[14];
        e->Sky.SkyImageId = (s16)f[15];
        e->Sky.CloudRed = (f32)f[16];
        e->Sky.CloudGreen = (f32)f[17];
        e->Sky.CloudBlue = (f32)f[18];
        e->Sky.IsWater = (u8)f[19];
        e->Sky.WaterRepeat = (f32)f[20];
        e->Sky.WaterImageId = (s16)f[21];
        e->Sky.WaterRed = (f32)f[22];
        e->Sky.WaterGreen = (f32)f[23];
        e->Sky.WaterBlue = (f32)f[24];
        e->Sky.WaterConcavity = (f32)f[25];
    }
    sysLogPrintf(LOG_INFO, "rommod: fog table patched (%d rows)",
                 s_fogCount);
#endif /* VERSION_EU */
}

/* M4 modconfig.txt data core: write the mod's weapon/ammo overrides into the
 * game's own tables (WeaponStats via get_ptr_item_statistics,
 * ammo_related[].MaxAmmo). Runs from rommodPatchTable() after obInit, like the
 * other patches. No modconfig section -> counts are 0 -> nothing written
 * (vanilla byte-identical). Out-of-bounds rows are skipped, not a crash. A row
 * targeting a model-less item writes the shared default stats (a modconfig
 * should target weapon items); that is a modauthor error, not a fault. */
static void rommodPatchWeaponConfig(void)
{
    int wn = 0, an = 0;
    for (int i = 0; i < s_weaponCfgCount; i++) {
        const struct rommodWeaponCfgRow *r = &s_weaponCfg[i];
        if (r->item < 0 || r->item >= ROMMOD_ITEM_MAX)
            continue;
        WeaponStats *w = get_ptr_item_statistics((ITEM_IDS)r->item);
        if (!w)
            continue;
        for (int k = 0; k < ROMMOD_WCFG_FIELDS; k++) {
            if (!r->have[k])
                continue;
            switch (k) {
            case 0:  w->MagSize = (s16)r->val[k]; break;
            case 1:  w->AutomaticFiringRate = (u8)r->val[k]; break;
            case 2:  w->SingleFiringRate = (s8)r->val[k]; break;
            case 3:  w->ObjectsShootThrough = (u8)r->val[k]; break;
            case 4:  w->DestructionAmount = r->val[k]; break;
            case 5:  w->Inaccuracy = r->val[k]; break;
            case 6:  w->Zoom = r->val[k]; break;
            case 7:  w->CrosshairSpeed = r->val[k]; break;
            case 8:  w->AimLockSpeed = r->val[k]; break;
            case 9:  w->Sway = r->val[k]; break;
            case 10: w->ForceOfImpact = r->val[k]; break;
            case 11: w->AmmoType = (s32)r->val[k]; break;
            }
        }
        wn++;
    }
    for (int i = 0; i < s_ammoCfgCount; i++) {
        int t = s_ammoCfg[i].type;
        if (t < 0 || t >= ROMMOD_AMMO_MAX)
            continue;
        ammo_related[t].MaxAmmo = (u32)s_ammoCfg[i].max;
        an++;
    }
    if (wn || an)
        sysLogPrintf(LOG_INFO,
                     "rommod: modconfig applied (%d weapon, %d ammo override(s))",
                     wn, an);
}

/* M4 Rule-2 gameplay hooks (D992): the game code (src/game/lv.c damage,
 * src/game/propobj.c pickup) calls these. Each returns the vanilla value
 * (1.0 / -1) when the hook is off (no modconfig block, or the Original N64
 * preset is active, which forces every M4 gameplay override off). */
f32 rommodDamageGlobal(void)
{
    if (videoPresetIsActive(VIDEO_PRESET_N64))
        return 1.0f;
    return s_rommodDamage;
}
s32 rommodAmmoPickupOverride(s32 ammotype)
{
    if (videoPresetIsActive(VIDEO_PRESET_N64))
        return -1;
    if (ammotype < 0 || ammotype >= ROMMOD_AMMO_MAX || !s_rommodAmmoPickupSet[ammotype])
        return -1;
    return s_rommodAmmoPickup[ammotype];
}
static void rommodApplyGameplayOverrides(void)
{
    /* M4 Rule-2 unlocks (D992): enable the existing D257/D442 "All unlocked"
     * live flag (portAllUnlocked), so the mod unlocks every level + 007 mode.
     * The query-time hooks in file2.c read portAllUnlocked live; the Original
     * N64 preset forces this off. */
    if (s_rommodUnlocksAll && !videoPresetIsActive(VIDEO_PRESET_N64)) {
        extern s32 portAllUnlocked;            /* port/src/video.c */
        extern void portAllUnlockedApply(void); /* port/src/main.c */
        portAllUnlocked = 1;
        portAllUnlockedApply();
        sysLogPrintf(LOG_INFO, "rommod: modconfig 'unlocks' enabled (All unlocked)");
    }
    /* M4 Rule-2 damage/pickupqty (D992): the query-time hooks (rommodDamageGlobal
     * / rommodAmmoPickupOverride) read these same values during play; log them at
     * apply time so a mod that sets them is observable (inert at the defaults). */
    int pk = 0;
    for (int t = 0; t < ROMMOD_AMMO_MAX; t++)
        if (s_rommodAmmoPickupSet[t])
            pk++;
    if (s_rommodDamage != 1.0f || pk)
        sysLogPrintf(LOG_INFO,
                     "rommod: modconfig gameplay hooks (damage x%.2f, %d pickupqty override(s))",
                     (double)s_rommodDamage, pk);
}

void rommodPatchTable(void)
{
    int hit = 0, bad = 0;

    if (s_patched || !s_active)
        return;
    s_patched = 1;

    /* Raw-class rows: serve from the mod ROM copy at its own offsets. */
    for (int i = 0; i < s_fileCount; i++) {
        const struct rommodFileRow *r = &s_files[i];
        if (r->table_index <= 0 || r->table_index >= file_entry_max) {
            bad++;
            continue;
        }
        {   /* D1041: remember the vanilla row once, for a live swap-out */
            int k;
            for (k = 0; k < s_snapCount && s_snap[k].ti != r->table_index; k++)
                ;
            if (k == s_snapCount && s_snapCount < ROMMOD_MAX_FILES) {
                s_snap[k].ti = r->table_index;
                s_snap[k].hw = file_resource_table[r->table_index].hw_address;
                s_snap[k].romSize = resource_lookup_data_array[r->table_index].rom_size;
                s_snap[k].filename = file_resource_table[r->table_index].filename;
                s_snapCount++;
            }
        }
        file_resource_table[r->table_index].hw_address =
            (u8 *)portN64ToHost((u32)(s_romBase + r->off));   /* D971: host pointer, as pcmodels stores */
        resource_lookup_data_array[r->table_index].rom_size = r->size;
        if (r->rename)
            file_resource_table[r->table_index].filename = r->rename;
        hit++;
    }

    /* Sidecar-class rows: PC-converted image, same pattern as pcmodels. */
    int hdrPatched = 0;
    for (int i = 0; i < s_sidecarCount; i++) {
        const struct rommodSideRow *r = &s_sidecars[i];
        if (r->table_index <= 0 || r->table_index >= file_entry_max || !s_sideBase) {
            bad++;
            continue;
        }
        file_resource_table[r->table_index].hw_address =
            (u8 *)portN64ToHost((u32)(s_sideBase + r->offset));   /* D971 */
        resource_lookup_data_array[r->table_index].rom_size = r->size;
        if (r->rename)
            file_resource_table[r->table_index].filename = r->rename;
        hit++;

        /* D412: apply the mod's MODELFILEHEADER counts. The sidecar image
         * was laid out with R0 = 8*NS + 12*NT; objecthandler_2.c derives
         * Switches/Textures/RootNode from the header, so a remodeled file
         * (mod-patched NS/NT) needs them applied here or the root node is
         * mis-located. Vanilla-count rows are no-op writes. */
        if (r->ns >= 0 && r->nt >= 0 &&
                r->table_index < rommod_header_slot_count) {
            struct ModelFileHeader *h = rommod_header_slot[r->table_index];
            if (h) {
                h->numSwitches = (s16)r->ns;
                h->numtextures = (s16)r->nt;
                hdrPatched++;
            }
        }
    }

    rommodPatchTextures();
    rommodPatchProps();
    rommodPatchChrs();
    rommodPatchLevels();
    /* Setup file names per level (compiled setup_text_pointers[]): a Setup
     * Editor mod renames them, and the vanilla name would miss its table. */
    if (s_setupCount) {
        for (int i = 0; i < ROMMOD_SETUP_SLOTS; i++)
            if (s_setupNames[i])
                setup_text_pointers[i] = s_setupNames[i];
        sysLogPrintf(LOG_INFO, "rommod: setup names patched (%d slots)",
                     s_setupCount);
    }
    rommodPatchFog();
    {
        /* D1030: one line per raised PC model-buffer constant (none without
         * a mod, or with a mod that fits). The logo/cast allocation in
         * initmenus.c grows by the cast delta. */
        unsigned int cast = rommodCastBufSize(), item = rommodItemBufSize();
        if (cast > ROMMOD_PC_CAST_BUF) {
            sysLogPrintf(LOG_INFO, "rommod: cast-screen model buffer raised 0x%X -> 0x%X",
                         ROMMOD_PC_CAST_BUF, cast);
            sysLogPrintf(LOG_INFO, "rommod: logo/cast stage allocation raised 0x85000 -> 0x%X",
                         0x85000u + (cast - ROMMOD_PC_CAST_BUF));
        }
        if (item > ROMMOD_PC_ITEM_BUF) {
            sysLogPrintf(LOG_INFO, "rommod: bondview/weapon model buffer raised 0x%X -> 0x%X",
                         ROMMOD_PC_ITEM_BUF, item);
            size_item_buffer[0] = item;
            size_item_buffer[1] = item;
        }
    }
    rommodPatchWeaponConfig();   /* M4: modconfig weapon/ammo overrides */
    rommodApplyGameplayOverrides();  /* M4 Rule-2: unlocks (D992) */
    /* Per-level memory tokens (-ma room heap, -mgfx/-mvtx/-mt buffers):
     * Expansion-Pak mods raise them for heavier levels. Matched by row id;
     * read by boss.c at every stage load (and the PC -level_XX injection),
     * all after obInit(). */
    if (s_memCount) {
        int n = 0;
        for (int i = 0; i < s_memCount; i++) {
            for (int k = 0; memallocstringtable[k].id != 0; k++) {
                if (memallocstringtable[k].id == s_mem[i].id) {
                    memallocstringtable[k].string = s_mem[i].tokens;
                    n++;
                    break;
                }
            }
        }
        sysLogPrintf(LOG_INFO, "rommod: memory tokens patched (%d/%d rows)",
                     n, s_memCount);
    }
    /* Body/head lists index the (rebuilt) Guard List; the game counts them
     * in reset_counter_rand_body_head() (boss.c), after obInit(). */
    if (s_bodies) {
        list_of_bodies = s_bodies;
        random_male_heads = s_maleHeads;
        random_female_heads = s_femaleHeads;
        sysLogPrintf(LOG_INFO, "rommod: body/head lists replaced");
    }

    if (bad)
        sysLogPrintf(LOG_WARNING,
                     "rommod: %d row(s) outside the file table ignored", bad);
    sysLogPrintf(LOG_INFO,
                 "rommod: table patched (%d entries, %d model headers, "
                 "for '%s')", hit, hdrPatched, s_name);
}

/* D988: resource-presence query for level-load crash-site guards. A drop-in
 * mod can ship a level-table row without its geometry or setup (a size-0
 * placeholder in the mod's C1 table, with no vanilla fallback); the file
 * loader then serves empty data and the room-build / model-load faults. This
 * lets the game code detect the absence (non-zero rom_size == present) and
 * degrade gracefully instead of SIGSEGV. Vanilla files are always non-zero,
 * so this never fires for a vanilla run. */
int rommodFilePresent(const char *resname)
{
    /* fileGetIndex takes `char *` (the N64 ob.h signature, §11) but only reads
     * the name; the cast is const-safe. */
    s32 i = fileGetIndex((char *) resname);
    return (i > 0) && (resource_lookup_data_array[i].rom_size != 0);
}

/* D1045: 1 when a cart DMA reads the mod's own raw files or sidecars (the
 * served range); the decompressor bounds what such a file may inflate to. */
int rommodServesCartAddr(unsigned int srcPA)
{
    if (!s_active || !s_romBase)
        return 0;
    return srcPA >= (unsigned int)s_romBase &&
           (unsigned long long)srcPA < (unsigned long long)s_romBase + s_romSize + s_sideTotal;
}

unsigned int rommodRedirectCartAddr(unsigned int srcPA, unsigned int size)
{
    if (!s_active || !s_redirectCount)
        return 0;
    for (int i = 0; i < s_redirectCount; i++) {
        const struct rommodRedirect *r = &s_redirects[i];
        unsigned int vanStart = ROMMOD_CART_BASE + r->vanOff;
        if (srcPA >= vanStart && srcPA + size <= vanStart + r->size)
            return (unsigned int)s_romBase + r->modOff +
                   (srcPA - vanStart);
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* M2 step B: boot-time import of drop-in patches and full mod ROMs.        */
/*                                                                          */
/* A patch (.xdelta/.vcdiff/.bps/.ips) or full mod ROM (.z64) dropped into */
/* a mods root is turned into the per-file layout by the bundled converter: */
/* the patch is applied to the base ROM in-process (rompatch), the result  */
/* is staged as <root>/.import-tmp-<stem>.z64, and the converter's         */
/* --mod-import mode runs it through modprepare into <root>/<stem>/.      */
/* Dab's stamp rule: a file is imported only when <root>/<stem>/IMPORT.txt */
/* is missing, or its line 1 `importer: N` carries N <                     */
/* ROMMOD_IMPORTER_VERSION; a failed import writes a failure stamp         */
/* (importer line + `error:` line) so it is NOT retried at the next boot   */
/* (the user deletes the folder to retry, as in Dab).                      */
/* ------------------------------------------------------------------------ */

/* A regular file (MSVCRT's fopen rejects directories, so a successful open */
/* says it is not one; glibc's does not, so stat there).                    */
static int rmiIsRegular(const char *path)
{
#if defined(PLATFORM_WINDOWS)
    FSFile *f = fsOpen(path, "rb");
    if (!f)
        return 0;
    fsClose(f);
    return 1;
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
#endif
}

/* Dab's rule: import when there is no stamp, or line 1 says               */
/* `importer: N` with N < the current importer version. A failure stamp    */
/* (N == current + `error:` line) and an up-to-date stamp are both left    */
/* alone; the user deletes the folder to force a retry.                    */
static int rmiImportNeeded(const char *importTxt)
{
    FSFile *f = fsOpen(importTxt, "rb");
    if (!f)
        return 1;   /* no stamp: import */
    char line[256] = "";
    int32_t n = fsRead(f, line, sizeof(line) - 1);
    fsClose(f);
    if (n <= 0)
        return 1;   /* empty stamp: import */
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
        line[--n] = 0;
    if (strncmp(line, "importer:", 9) == 0) {
        const char *p = line + 9;
        while (*p == ' ' || *p == '\t')
            p++;
        int ver = atoi(p);   /* unrecognised line 1: atoi() -> 0 < 3, import */
        return ver < ROMMOD_IMPORTER_VERSION;
    }
    return 1;   /* not an importer stamp: import */
}

/* A failed import (decoder or stage error) stamps the folder so the        */
/* boot scan will not retry it; the error line tells the user why.        */
static void rmiWriteFailStamp(const char *modDir, const char *msg)
{
    (void)RMI_MKDIR(modDir);
    char path[1400];
    snprintf(path, sizeof(path), "%s/IMPORT.txt", modDir);
    char body[448];
    int len = snprintf(body, sizeof(body), "importer: %d\nerror: %s\n",
                       ROMMOD_IMPORTER_VERSION, msg);
    FSFile *f = fsOpen(path, "wb");
    if (f) {
        fsWrite(f, body, len);
        fsClose(f);
    } else {
        sysLogPrintf(LOG_ERROR, "rommod: cannot write %s", path);
    }
}

static int rmiReadAll(const char *path, u8 **out, u32 *outSize)
{
    FSFile *f = fsOpen(path, "rb");
    if (!f)
        return 0;
    /* D1160: fsSize() is int32_t, so a file over 2 GiB came back negative and the cast to
     * u32 asked malloc for ~4 GiB; a loose patch or .z64 dropped on the window had no size
     * bar at all, while the same content arriving inside a .zip/.7z is capped by
     * MOD_ARCHIVE_MAX_ENTRY/TOTAL. Bar the whole-file import with the bar the pack reader
     * already uses (ROMMOD_MAX_PACK) and name an empty file as empty instead of as
     * unreadable (malloc(0) may return NULL and used to report "cannot read"). */
    int32_t sz = fsSize(f);
    if (sz <= 0) {
        fsClose(f);
        sysLogPrintf(LOG_ERROR, "rommod: '%s' is empty; nothing to import", path);
        return 0;
    }
    if ((u32)sz > ROMMOD_MAX_PACK) {
        fsClose(f);
        sysLogPrintf(LOG_ERROR, "rommod: '%s' is %u bytes, over the %u-byte import limit; refused",
                     path, (unsigned)sz, (unsigned)ROMMOD_MAX_PACK);
        return 0;
    }
    u32 size = (u32)sz;
    u8 *buf = (u8 *)malloc((size_t)size);
    int ok = buf && fsRead(f, buf, (int32_t)size) == (int32_t)size;
    fsClose(f);
    if (!ok) {
        free(buf);
        return 0;
    }
    *out = buf;
    *outSize = size;
    return 1;
}

static int rmiWriteAll(const char *path, const u8 *buf, u32 size)
{
    FSFile *f = fsOpen(path, "wb");
    if (!f)
        return 0;
    int ok = fsWrite(f, buf, (int32_t)size) == (int32_t)size;
    fsClose(f);
    return ok;
}

/* D1049: recursive remove/copy of the archive-extraction staging folder
 * (<root>/.archive-tmp-<stem>, always created and removed by this file
 * alone) and of a prepared-mod-folder candidate found inside an archive.
 * ASCII paths only, like the rest of rommod.c's scans, over trees this file
 * itself extracted (modarchive.c already refused any unsafe entry name, so
 * there is nothing here to defend against beyond the usual file/dir test). */
static void rmiRemoveTree(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return;
    if (!S_ISDIR(st.st_mode)) {
        remove(path);
        return;
    }
    DIR *d = opendir(path);
    if (!d)
        return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        char p[1400];
        snprintf(p, sizeof(p), "%s/%s", path, de->d_name);
        rmiRemoveTree(p);
    }
    closedir(d);
    rmdir(path);
}

static int rmiCopyFile(const char *src, const char *dst)
{
    u8 *buf = NULL;
    u32 n = 0;
    if (!rmiReadAll(src, &buf, &n))
        return 0;
    int ok = rmiWriteAll(dst, buf, n);
    free(buf);
    return ok;
}

static int rmiCopyTree(const char *src, const char *dst)
{
    struct stat st;
    if (stat(src, &st) != 0 || !S_ISDIR(st.st_mode))
        return 0;
    RMI_MKDIR(dst);   /* ignored if it already exists; the first readdir failure below catches a real problem */
    DIR *d = opendir(src);
    if (!d)
        return 0;
    struct dirent *de;
    int ok = 1;
    while (ok && (de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        char s[1400], t[1400];
        snprintf(s, sizeof(s), "%s/%s", src, de->d_name);
        snprintf(t, sizeof(t), "%s/%s", dst, de->d_name);
        struct stat est;
        if (stat(s, &est) != 0) {
            ok = 0;
        } else if (S_ISDIR(est.st_mode)) {
            ok = rmiCopyTree(s, t);
        } else if (S_ISREG(est.st_mode)) {
            ok = rmiCopyFile(s, t);
        }   /* a link or special file: skipped, not an error */
    }
    closedir(d);
    return ok;
}

/* Everything from "apply/read the patch or ROM at `srcPath`" through "run the
 * converter": shared by the plain patch/.z64 case and the D1049 archive case,
 * which differ only in where `stem`/`modDir` come from and where the patch or
 * ROM bytes are read from (`root`/`fn` for the plain case; a path inside an
 * extracted archive's staging folder for the archive case). `logName` is what
 * IMPORT.txt's `source:` line and the log lines name (D995: what the user
 * actually dropped in). */
static int rmiImportStaged(const char *root, const char *stem,
                           const char *modDir, const char *importTxt,
                           const char *srcPath, const char *logName,
                           int isPatch, int background)
{
    if (!rmiImportNeeded(importTxt))
        return ROMMOD_IMPORT_CURRENT;   /* stamp current (or a recorded failure) */

    /* Both import forms need the base ROM (patches against it;
     * the converter's region comes from its SHA-1). */
    char baseRel[1024] = "", baseAbs[1024] = "";
    if (!romdataResolveBasePath(baseRel, sizeof(baseRel))) {
        sysLogPrintf(LOG_ERROR,
            "rommod: no base ROM found for the import of '%s' "
            "(put it at data/ge007.<region>.z64); retry after "
            "adding it", logName);
        return ROMMOD_IMPORT_NO_BASE;   /* no stamp: retry once the ROM is present */
    }
    snprintf(baseAbs, sizeof(baseAbs), "%s", sysResolvePath(baseRel));

    u8 *modRom = NULL;
    u32 modRomLen = 0;
    if (isPatch) {
        u8 *base = NULL, *patchImg = NULL;
        u32 baseLen = 0, patchLen = 0;
        char errbuf[256] = "";
        if (!rmiReadAll(baseAbs, &base, &baseLen) ||
            !rmiReadAll(srcPath, &patchImg, &patchLen)) {
            sysLogPrintf(LOG_ERROR,
                "rommod: cannot read the base ROM or '%s'", logName);
            free(base);
            free(patchImg);
            rmiWriteFailStamp(modDir, "cannot read the base ROM "
                                       "or the patch file");
            return ROMMOD_IMPORT_FAILED;
        }
        u8 *applied = NULL;
        u32 appliedLen = 0;
        /* success: the kind (XDELTA/BPS/IPS); failure: -1, the
         * reason in errbuf (rompatch.h). */
        s32 kind = rompatchApply(base, baseLen, patchImg, patchLen,
                                 &applied, &appliedLen, errbuf,
                                 sizeof(errbuf));
        free(base);
        free(patchImg);
        if (kind < 0) {
            sysLogPrintf(LOG_ERROR, "rommod: applying '%s' failed: %s",
                         logName, errbuf[0] ? errbuf : "unknown error");
            rmiWriteFailStamp(modDir, errbuf[0] ? errbuf
                                                : "unknown error");
            return ROMMOD_IMPORT_FAILED;
        }
        modRom = applied;
        modRomLen = appliedLen;
    } else {
        if (!rmiReadAll(srcPath, &modRom, &modRomLen)) {
            sysLogPrintf(LOG_ERROR, "rommod: cannot read '%s'", logName);
            rmiWriteFailStamp(modDir, "cannot read the mod ROM file");
            return ROMMOD_IMPORT_FAILED;
        }
        /* N64 big-endian magic (80 37 12 40), or it is not a mod
         * ROM and there is nothing to import. */
        if (modRomLen < 4 || modRom[0] != 0x80 || modRom[1] != 0x37 ||
                modRom[2] != 0x12 || modRom[3] != 0x40) {
            sysLogPrintf(LOG_ERROR,
                "rommod: '%s' does not start with the N64 magic "
                "(80 37 12 40); not a mod ROM", logName);
            free(modRom);
            rmiWriteFailStamp(modDir, "not an N64 ROM (missing the "
                                       "80 37 12 40 magic)");
            return ROMMOD_IMPORT_FAILED;
        }
    }

    /* Stage the full mod ROM; the converter reads it from here. */
    char tmp[1400];
    snprintf(tmp, sizeof(tmp), "%s/.import-tmp-%s.z64", root, stem);
    int staged = rmiWriteAll(tmp, modRom, modRomLen);
    free(modRom);
    modRom = NULL;
    if (!staged) {
        sysLogPrintf(LOG_ERROR, "rommod: cannot write %s", tmp);
        rmiWriteFailStamp(modDir, "cannot write the staged mod ROM");
        return ROMMOD_IMPORT_FAILED;
    }

    /* D995: `logName` (what the user dropped in) is what the IMPORT.txt
     * `source:` line must name — `tmp` is the staged ROM. */
    int rc = romConvertImportMod(baseAbs, tmp, stem, root, logName, background);
    /* ALWAYS delete the temp file (success or failure). */
    if (remove(tmp) != 0)
        sysLogPrintf(LOG_WARNING,
            "rommod: cannot delete %s (delete it by hand)", tmp);
    if (rc == 0) {
        sysLogPrintf(LOG_INFO, "rommod: imported '%s' from %s",
                     stem, logName);
        return ROMMOD_IMPORT_OK;
    }
    if (rc == ROMCONVERT_NO_CONVERTER) {
        /* An environment gap, not a bad mod: the converter stamps
         * nothing of its own here, so leave the folder unstamped
         * (like the missing-base-ROM case) and say so plainly. */
        sysLogPrintf(LOG_ERROR,
            "rommod: '%s' not imported — the converter is missing; "
            "it will be retried at the next launch", logName);
        return ROMMOD_IMPORT_NO_CONVERTER;
    }
    sysLogPrintf(LOG_ERROR,
        "rommod: importing '%s' failed (converter exit %d); see "
        "%s/IMPORT.txt", logName, rc, modDir);
    return ROMMOD_IMPORT_CONVERT_FAILED;
}

/* D1049: is `name` (a bare file name, no path) a patch or a full mod ROM —
 * the same test rommodImportFile() uses for a plain drop, reused as the
 * "what counts as a mod" predicate when picking the one candidate out of an
 * extracted archive. */
static int rmiIsPatchOrRom(const char *name, void *arg)
{
    (void)arg;
    size_t len = strlen(name);
    return rompatchIsPatchName(name) != 0 ||
           (len > 4 && strcasecmp(name + len - 4, ".z64") == 0);
}

/* D1049: `fn` is a .zip/.7z sitting in a mods root. Extracted to a staging
 * folder under `root`, classified the same way as a bare drop (exactly one
 * patch/.z64/mod-folder, at the top or one folder inside), then imported
 * under the ARCHIVE's own stem — never the stem of whatever file happened to
 * be inside it. A prepared-mod-folder candidate is copied into place and
 * left for the next rommodListRefresh()/F10 pass to pick up (same as a
 * dropped prepared folder); it is not run through the converter again. */
static int rmiImportArchive(const char *root, const char *fn, const char *stem,
                            const char *modDir, const char *importTxt,
                            int background)
{
    char path[1200], stage[1300];
    char cand[1024], why[220], reason[220];

    if (!rmiImportNeeded(importTxt))
        return ROMMOD_IMPORT_CURRENT;

    snprintf(path, sizeof(path), "%s/%s", root, fn);
    snprintf(stage, sizeof(stage), "%s/.archive-tmp-%s", root, stem);
    rmiRemoveTree(stage);

    if (modArchiveExtract(path, stage, reason, sizeof(reason)) < 0) {
        sysLogPrintf(LOG_ERROR, "rommod: '%s' refused: %s", fn, reason);
        rmiWriteFailStamp(modDir, reason);
        rmiRemoveTree(stage);
        return ROMMOD_IMPORT_FAILED;
    }

    int kind = modArchiveFindCandidate(stage, rmiIsPatchOrRom, NULL, cand,
                                       sizeof(cand), why, sizeof(why));
    if (kind == 0) {
        sysLogPrintf(LOG_ERROR, "rommod: '%s' refused: %s", fn, why);
        rmiWriteFailStamp(modDir, why);
        rmiRemoveTree(stage);
        return ROMMOD_IMPORT_FAILED;
    }

    int rc;
    if (kind == MODARCHIVE_FOUND_FOLDER) {
        /* A prepared mod folder inside the archive: copy its contents to
         * <root>/<stem> and stop (there is nothing to convert; the folder
         * already carries .import/mod.json). rommodListRefresh() lists it
         * on its own next pass. */
        char dst[1400];
        snprintf(dst, sizeof(dst), "%s/%s", root, stem);
        rc = rmiCopyTree(cand, dst) ? ROMMOD_IMPORT_OK : ROMMOD_IMPORT_FAILED;
        if (rc == ROMMOD_IMPORT_OK)
            sysLogPrintf(LOG_INFO, "rommod: imported '%s' (a prepared mod folder) from %s",
                         stem, fn);
        else
            rmiWriteFailStamp(modDir, "could not copy the mod folder out of the archive");
    } else {
        const char *base = strrchr(cand, '/');
        base = base ? base + 1 : cand;
        int isPatch = rompatchIsPatchName(base) != 0;
        rc = rmiImportStaged(root, stem, modDir, importTxt, cand, fn, isPatch, background);
    }

    rmiRemoveTree(stage);
    return rc;
}

/* One candidate in one mods root: the boot scan's per-file step, also the
 * D1046 drop entry point (any thread: it touches only files and locals).
 * `background` = spawn the converter without a console window (a mid-
 * session import must not pop one over the game). D1049: a .zip/.7z is
 * extracted and classified first; everything after that is the same stem/
 * modDir/stamp handling as a plain patch or .z64. */
int rommodImportFile(const char *root, const char *fn, int background)
{
    if (fn[0] == '.')
        return ROMMOD_IMPORT_NOT_CANDIDATE;
    size_t fnlen = strlen(fn);
    int isPatch = rompatchIsPatchName(fn) != 0;
    int isFullRom = fnlen > 4 &&
                    strcasecmp(fn + fnlen - 4, ".z64") == 0;
    int isArchive = !isPatch && !isFullRom && modArchiveIsSupported(fn);
    if (!isPatch && !isFullRom && !isArchive)
        return ROMMOD_IMPORT_NOT_CANDIDATE;

    char path[1200];
    snprintf(path, sizeof(path), "%s/%s", root, fn);
    if (!rmiIsRegular(path))
        return ROMMOD_IMPORT_NOT_CANDIDATE;

    /* stem = the file name minus its last extension. */
    char stem[64];
    const char *dot = strrchr(fn, '.');
    size_t slen = dot ? (size_t)(dot - fn) : fnlen;
    if (slen >= sizeof(stem)) {
        sysLogPrintf(LOG_ERROR, "rommod: '%s' is too long to import "
                     "(the mod name fits in %d chars)", fn,
                     (int)sizeof(stem) - 1);
        return ROMMOD_IMPORT_NAME_TOO_LONG;
    }
    memcpy(stem, fn, slen);
    stem[slen] = 0;

    char modDir[1400];
    snprintf(modDir, sizeof(modDir), "%s/%s", root, stem);
    char importTxt[1600];
    snprintf(importTxt, sizeof(importTxt), "%s/IMPORT.txt", modDir);

    if (isArchive)
        return rmiImportArchive(root, fn, stem, modDir, importTxt, background);
    return rmiImportStaged(root, stem, modDir, importTxt, path, fn, isPatch, background);
}

int rommodImportPending(void)
{
    /* Same mods roots as rommodListRefresh(); import into the root the */
    /* source file was found in.                                         */
    static const char *locs[3] = { "$S/mods", "$E/mods", "./mods" };
    int imported = 0, pending = 0;

    for (int l = 0; l < 3; l++) {
        char root[1024];
        snprintf(root, sizeof(root), "%s", sysResolvePath(locs[l]));
        DIR *d = opendir(root);
        if (!d)
            continue;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            int r = rommodImportFile(root, de->d_name, 0);
            if (r == ROMMOD_IMPORT_OK)
                imported++;
            if (r == ROMMOD_IMPORT_OK || r == ROMMOD_IMPORT_NO_CONVERTER ||
                    r == ROMMOD_IMPORT_CONVERT_FAILED)
                pending++;   /* the converter was asked (as before) */
        }
        closedir(d);
    }

    if (pending)
        sysLogPrintf(LOG_INFO, "rommod: import scan done (%d of %d imported)",
                     imported, pending);
    return imported;
}
