#!/usr/bin/env python3
"""B4 (ROADMAP #100, docs/dev/TEXPACK-PLAN.md): AI content scorer for the
texture-pack join.

The B3 geometric prefilter (ambiguity_report.py, `scratch/join_ambiguity.csv`)
leaves 65 % of in-scope pack PNGs with >20 candidate texnums. This tool adds
the *content* signal the plan's B4 stage decided on (2026-10-07, D624):

    1. geometric prefilter   -- the B3 candidate lists (input CSV);
    2. content rank          -- two measured scorers:
         * struct (default, winner): the pack PNG is downscaled to the
           candidate's vanilla dims and compared with the vanilla decode
           via mean-centred per-channel normalised cross-correlation
           (RGB, 3ch, both sides dither-blurred with a 1/2x LANCZOS
           round-trip) -- the plan's original downscale-and-compare idea,
           with the D620 hue-tolerance built in (NCC is invariant to
           palette regeneration);
         * clip: open_clip ViT-B-32 embeddings of both sides, cosine
           similarity (kept for A/B; MEASURED WORSE on this pack's
           257 ground-truth pairs, D624).
       Candidates are ranked, top-~5 kept;
    3. auto-accept           -- the top-1 is accepted when its margin over
       the #2 is >= a threshold tuned on the 257 ground-truth pairs;
    4. agent-vision judge    -- the rest get a contact sheet (pack PNG
       beside its top-5 vanilla candidates, labelled) for the agent/maintainer
       to close via an answers CSV;
    5. human queue           -- answers that disagree with the CLIP ranking
       (or "none") go to a queue; everything else is a verdict.

Vanilla textures are decoded straight from the ROM: zlib CI via
`rice_dumper.decode_zlib_ci` (palette + indices), non-CI via
`rice_nonci.decode_nonci_image` (uncompressed/huffman/rle/lookup). Renders
and CLIP embeddings are cached under `scratch/` (regenerable, gitignored);
the tracked artifact is this tool.

Subcommands:

    rank <pack_root> [--scorer struct|clip]
                     render + score, write per-PNG rankings
                         (scratch/join_ranked.csv: pack_relpath, top-5
                         texnums, sims, margin)
    tune <pack_root> [--scorer struct|clip]
                     run the pipeline on the 257 ground-truth pairs
                         (scratch/b0/folder_texnums.json + the
                         rice_ci_fresh CRC join) and print the
                         auto-accept margin vs. precision table
    verdicts <pack_root> --threshold T [--vision]
                         write scratch/join_verdicts.csv (method =
                         auto | vision-pending | out-of-scope);
                         --vision also emits one contact sheet per
                         vision-pending PNG under scratch/join_review/
                         plus the answers.csv template
    apply <pack_root> <answers.csv>
                         merge the vision answers into the verdicts;
                         disagreements (or "none") move to the human
                         queue (scratch/join_review/queue/ + queue.csv)

Machine paths are arguments only (tree-hygiene rule 1). ROM and
imagelist default to `data/ge007.ntsc-final.z64` / `imagelist.u.csv`
next to the repo root; override with --rom / --imagelist.
"""
import argparse
import csv
import json
import os
import sys
import time

import numpy as np
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools_pc"))
sys.path.insert(0, os.path.join(ROOT, "tools_pc", "texpack"))

import texheader          # noqa: E402
from rice_dumper import decode_zlib_ci, n64swap     # noqa: E402
from rice_nonci import decode_nonci_image, n64swap_nonci  # noqa: E402

RENDER_DIR = os.path.join(ROOT, "scratch", "tex_render")
EMB_TEX = os.path.join(ROOT, "scratch", "clip_tex_cache.npz")
EMB_PACK = os.path.join(ROOT, "scratch", "clip_pack_cache.npz")
NCC_VAN = os.path.join(ROOT, "scratch", "ncc_van_cache.pkl")
SHEET_DIR = os.path.join(ROOT, "scratch", "join_review")
CLIP_MODEL = ("ViT-B-32", "openai")
CELL = 256          # contact-sheet cell size
LABEL = 22          # label strip height


# --- vanilla texture rendering ---------------------------------------------

def _ci_image(palette, img, w, h, depth, stride, pal_ia16=False):
    """CI indices + 16-bit palette -> RGBA8.

    Two palette layouts (from the texture format byte, image.h):
    * RGBA16_CI* (fmt 0x09/0x0A): 5551 colour  (r<<11|g<<6|b<<1|a) -- RSP's
      CI16 layout, 5-bit channels expanded to 8.
    * IA16_CI*  (fmt 0x0B/0x0C): 88 greyscale+alpha (i<<8|a) -- the high
      byte is an 8-bit intensity driving R=G=B, the low byte the alpha.
    The old code always assumed 5551, which inflated G/B on the IA16 (gray)
    textures -- the decode-oracle 'different-content' fault in the CI
    population."""
    lut = np.zeros((256, 4), np.uint8)
    s5 = 255 // 31
    for i, v in enumerate(palette[:256]):
        if pal_ia16:
            I = v >> 8        # 8-bit intensity
            A = v & 0xFF      # 8-bit alpha
            lut[i] = [I, I, I, A]
        else:
            lut[i] = [((v >> 11) & 0x1F) * s5,
                      ((v >> 6) & 0x1F) * s5,
                      ((v >> 1) & 0x1F) * s5,
                      (v & 1) * 255]
    px = np.empty((h, w, 4), np.uint8)
    for y in range(h):
        row = img[y * stride:y * stride + (w if depth == 1 else (w + 1) // 2)]
        if depth == 1:
            idx = np.frombuffer(row[:w], np.uint8)
        else:  # 4-bit, high nibble first (same convention as cimax_of)
            b = np.frombuffer(row, np.uint8)
            idx = np.empty(2 * len(b), np.uint8)
            idx[0::2] = (b >> 4) & 0xF
            idx[1::2] = b & 0xF
            idx = idx[:w]
        px[y] = lut[idx]
    return px


def _nonci_image(fmt, pool, w, h):
    """Non-CI pool bytes (N64 domain, tex_channels_to_pixels layout) ->
    RGBA8."""
    px = np.zeros((h, w, 4), np.uint8)
    s5 = 255 // 31
    s4 = 255 // 15
    if fmt in (0, 2):
        aw = (w + 3) & ~3
        for y in range(h):
            base = y * aw * 4
            for x in range(w):
                v = int.from_bytes(pool[base + 4 * x:base + 4 * x + 4], "little")
                px[y, x] = [(v >> 24) & 0xFF, (v >> 16) & 0xFF,
                            (v >> 8) & 0xFF,
                            255 if fmt == 2 else v & 0xFF]
    elif fmt in (1, 3):
        aw = (w + 3) & ~3
        for y in range(h):
            base = y * aw * 2
            for x in range(w):
                v = int.from_bytes(pool[base + 2 * x:base + 2 * x + 2], "little")
                a = 255 if fmt == 3 else (v & 1) * 255
                px[y, x] = [((v >> 11) & 0x1F) * s5, ((v >> 6) & 0x1F) * s5,
                            ((v >> 1) & 0x1F) * s5, a]
    elif fmt == 4:  # IA16: i<<8 | a
        aw = (w + 3) & ~3
        for y in range(h):
            base = y * aw * 2
            for x in range(w):
                v = int.from_bytes(pool[base + 2 * x:base + 2 * x + 2], "little")
                # IA16: 8-bit intensity (v>>8) + 8-bit alpha (v&0xFF). The
                # intensity is ALREADY 8-bit, so use it directly -- a *255
                # here overflows to 0..65025 and truncates mod 256 into an
                # inverted intensity (the decode-oracle 'different-content'
                # fault in fmt4/IA16).
                i, a = v >> 8, v & 0xFF
                px[y, x] = [i, i, i, a]
    elif fmt == 5:  # IA8: i<<4 | a
        aw = (w + 7) & ~7
        for y in range(h):
            base = y * aw
            for x in range(w):
                v = pool[base + x]
                px[y, x] = [(v >> 4) * s4, (v >> 4) * s4,
                            (v >> 4) * s4, (v & 0xF) * s4]
    elif fmt == 7:  # I8
        aw = (w + 7) & ~7
        for y in range(h):
            base = y * aw
            for x in range(w):
                v = pool[base + x]
                px[y, x] = [v, v, v, 255]
    elif fmt == 6:  # GE IA4: 4 bits/pixel = [I1 I0 | A1 A0] (2-bit intensity
        # + 2-bit alpha), 2 pixels/byte, the EVEN pixel in the HIGH nibble.
        # NOT the N64 standard IA4 layout (i0<<5|a0<<4|i1<<1|a1, 4-bit
        # intensity) -- that assumption was the decode-oracle
        # 'different-content' fault in these textures. Each 2-bit field is
        # scaled to 8-bit by *85 (255//3): 0,85,170,255. Verified against
        # the engine GE_TEXDUMP .rgba (20 distinct pool bytes).
        s2 = 255 // 3
        aw = ((w + 15) & ~15) >> 1
        for y in range(h):
            base = y * aw
            for x in range(w):
                v = pool[base + x // 2]
                v = (v & 0xF) if x & 1 else (v >> 4)
                i = ((v >> 2) & 0x3) * s2
                a = (v & 0x3) * s2
                px[y, x] = [i, i, i, a]
    elif fmt == 8:  # I4: 2 samples/byte; the POOL packs the EVEN sample into
        # the HIGH nibble (tex_channels_to_pixels: scratch[pos]<<4 | scratch[pos+1],
        # matching C's dst8[x>>1] = src[pos]<<4 | src[pos+1]). So the even
        # pixel reads the high nibble and the odd pixel the low nibble. (The
        # old read had them swapped -- the decode-oracle 'same-pixel-multiset'
        # fault in I4.)
        aw = ((w + 15) & ~15) >> 1
        for y in range(h):
            base = y * aw
            for x in range(w):
                v = pool[base + x // 2]
                i = (v & 0xF) if x & 1 else (v >> 4)
                px[y, x] = [i * s4, i * s4, i * s4, 255]
    else:
        raise ValueError("bad ROM texture format %d" % fmt)
    return px


def render_texnum(rom, rows, tn):
    """Decode one vanilla texture to RGBA8, or None."""
    off, size = rows[tn]
    if size < 8:
        return None
    ctrl = rom[off]
    if (ctrl >> 6) & 1:  # zlib CI (GE's zlib path is paletted-CI only)
        d = decode_zlib_ci(rom, off, size)
        if d is None:
            return None
        depth, w, h, nc, palette, img, lod, pal_ia16 = d
        # The GE_TEXDUMP .rgba oracle is the *logical* image in natural row
        # order. The engine's texSwapAltRowBytes (image.c texInflateZlib)
        # always alt-row-swaps the base image in RDRAM -- that is an RSP
        # tile-layout detail applied to the uploaded pool and is NOT what the
        # .rgba dump captures. The renderer must emit the unswapped layout;
        # applying n64swap here permutes the rows (the decode-oracle
        # 'same-pixel-multiset' fault). rice_dumper keeps its own swap because
        # the pack's RiceCRC32 join key is computed on the swapped layout --
        # a separate concern from rendering pixels.
        nper = w if depth == 1 else (w + 1) // 2
        stride = (nper + 7) & ~7
        return _ci_image(palette, img, w, h, depth, stride, pal_ia16)
    d = decode_nonci_image(rom[off + 1:off + size], ctrl)
    if d is None:
        return None
    fmt, w, h, _cm, pool = d
    # Same reasoning as the zlib-CI path: the .rgba oracle is the unswapped
    # logical image, so do not apply the RSP alt-row swap here.
    return _nonci_image(fmt, pool, w, h)


def ensure_render(rom, rows, tn):
    out = os.path.join(RENDER_DIR, "%04d.png" % tn)
    if not os.path.exists(out):
        os.makedirs(RENDER_DIR, exist_ok=True)
        px = render_texnum(rom, rows, tn)
        if px is None:
            return None
        Image.fromarray(px, "RGBA").save(out)
    return out


# --- CLIP embeddings ---------------------------------------------------------

_model_cache = {}


def get_model(device="cpu"):
    if "model" not in _model_cache:
        import open_clip
        model, _, preprocess = open_clip.create_model_and_transforms(
            CLIP_MODEL[0], pretrained=CLIP_MODEL[1], device=device)
        model.eval()
        _model_cache["model"] = model
        _model_cache["preprocess"] = preprocess
    return _model_cache["model"], _model_cache["preprocess"]


def _flatten(img):
    """RGBA -> RGB composited over mid-grey (CLIP has no alpha)."""
    img = img.convert("RGBA")
    bg = Image.new("RGB", img.size, (128, 128, 128))
    bg.paste(img, mask=img.getchannel("A"))
    return bg


def embed_paths(paths, batch=32):
    model, preprocess = get_model()
    import torch
    chunks = []
    for i in range(0, len(paths), batch):
        imgs = [preprocess(_flatten(Image.open(p))) for p in paths[i:i + batch]]
        with torch.no_grad():
            v = model.encode_image(torch.stack(imgs))
        chunks.append(v.float().cpu().numpy().astype(np.float16))
    embs = np.concatenate(chunks, axis=0) if chunks else np.zeros((0, 512), np.float16)
    embs /= (np.linalg.norm(embs, axis=1, keepdims=True) + 1e-9)
    return embs


def load_or_embed(pack_root, rels, texnums, rom, rows):
    """(texnum -> emb), (relpath -> emb) with npz caches."""
    tex_emb = {}
    if os.path.exists(EMB_TEX):
        z = np.load(EMB_TEX)
        tex_emb = {int(t): e for t, e in zip(z["texnums"], z["texemb"])}
    todo = [t for t in texnums if t not in tex_emb]
    if todo:
        os.makedirs(os.path.dirname(EMB_TEX), exist_ok=True)
        have, missing = [], []
        for t in todo:
            p = ensure_render(rom, rows, t)
            (have if p else missing).append((t, p))
        if have:
            print("embedding %d vanilla textures (cache %d)..." % (len(have), len(tex_emb)))
            t0 = time.time()
            emb = embed_paths([p for _, p in have])
            for (t, _), e in zip(have, emb):
                tex_emb[t] = e
            np.savez(EMB_TEX, texnums=np.array(sorted(tex_emb)),
                     texemb=np.stack([tex_emb[t] for t in sorted(tex_emb)]))
            print("  embedded in %.1fs (%d failed: %s)" % (
                time.time() - t0, len(missing),
                [t for t, _ in missing][:8]))
    pack_emb = {}
    if os.path.exists(EMB_PACK):
        z = np.load(EMB_PACK)
        pack_emb = {r: e for r, e in zip(z["rels"], z["emb"])}
    todo = [r for r in rels if r not in pack_emb]
    if todo:
        os.makedirs(os.path.dirname(EMB_PACK), exist_ok=True)
        paths = [os.path.join(pack_root, r.replace("/", os.sep)) for r in todo]
        print("embedding %d pack PNGs (cache %d)..." % (len(todo), len(pack_emb)))
        t0 = time.time()
        emb = embed_paths(paths)
        for r, e in zip(todo, emb):
            pack_emb[r] = e
        np.savez(EMB_PACK, rels=np.array(sorted(pack_emb)),
                 emb=np.stack([pack_emb[r] for r in sorted(pack_emb)]))
        print("  embedded in %.1fs" % (time.time() - t0))
    return tex_emb, pack_emb


# --- structural (NCC) scorer -----------------------------------------------

def load_dims(ci_csv, region):
    """texnum -> (w, h): CI census first, then the level census, then the
    image-list non-CI headers (texheader.parse)."""
    import pickle
    dims = {}
    with open(ci_csv, newline="") as f:
        for r in csv.DictReader(f):
            dims[int(r["texnum"])] = (int(r["w"]), int(r["h"]))
    with open(os.path.join(ROOT, "scratch", "level_texnum_census.csv"),
              newline="") as f:
        for r in csv.DictReader(f):
            if r["w"] and r["h"]:
                dims[int(r["texnum"])] = (int(r["w"]), int(r["h"]))
    rom, rows = texheader.load(region)
    for tn, (off, size) in enumerate(rows):
        if tn in dims or size < 5:
            continue
        d = texheader.parse(rom[off:off + 5])
        if not d["zlib"] and d.get("width") and d.get("height"):
            dims[tn] = (int(d["width"]), int(d["height"]))
    return dims


def _blur(im):
    """Dither-blur: 1/2x LANCZOS round-trip (kills the N64 dither pattern
    both in the vanilla decode and the pack's redrawn art)."""
    if im.width < 4 or im.height < 4:
        return im
    return im.resize((im.width // 2, im.height // 2), Image.LANCZOS) \
             .resize((im.width, im.height), Image.LANCZOS)


def _unit3(im):
    a = np.array(im.convert("RGB"), dtype=np.float32)
    out = np.zeros((3, a.shape[0] * a.shape[1]), np.float32)
    for c in range(3):
        v = a[..., c].reshape(-1)
        v -= v.mean()
        n = np.linalg.norm(v)
        if n:
            out[c] = v / n
    return out


def load_van_cache(dims, tns, region):
    """texnum -> unit3 vector of the dither-blurred vanilla decode."""
    import pickle
    van = {}
    if os.path.exists(NCC_VAN):
        van = pickle.load(open(NCC_VAN, "rb"))
    rom, rows = texheader.load(region)
    todo = [t for t in tns if t not in van and t in dims
            and os.path.exists(os.path.join(RENDER_DIR, "%04d.png" % t))]
    if todo:
        for t in todo:
            im = _blur(Image.open(os.path.join(RENDER_DIR, "%04d.png" % t)))
            van[t] = _unit3(im)
        pickle.dump(van, open(NCC_VAN, "wb"))
        print("cached %d vanilla NCC vectors (%d new)" % (len(van), len(todo)))
    return van


def struct_scores(pack_root, rel, cands, dims, van, region):
    """{texnum: ncc} for the pack PNG vs every candidate with dims."""
    pk = Image.open(os.path.join(pack_root, rel.replace("/", os.sep)))
    pkcache = {}
    scores = {}
    for t in cands:
        wh = dims.get(t)
        if not wh or t not in van or not wh[0] or not wh[1]:
            continue
        if wh not in pkcache:
            pkcache[wh] = _unit3(_blur(pk.resize(wh, Image.LANCZOS)))
        scores[t] = float(np.einsum("ij,ij->", pkcache[wh], van[t])) / 3
    return scores


# --- shared input ------------------------------------------------------------

def load_ambiguity(path):
    rows = []
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            cands = [int(t) for t in r["candidates"].split(";") if t]
            r["cands"] = cands
            rows.append(r)
    return rows


def load_ci_crcs(path):
    ci = {}
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            ci[int(r["texnum"])] = r["crc"].upper()
    return ci


def build_gt_pairs(pack_root, ci_csv, folder_json):
    """Ground-truth (relpath, texnum) pairs: the D620 257 folder-attributed
    pairs (scratch/b0/folder_texnums.json) intersected with the pack's
    pack-key CRCs, plus the raw 256-key CRC join (both routes, D616/D620)."""
    ci = load_ci_crcs(ci_csv)
    crc2rel = {}
    for root, _d, files in os.walk(pack_root):
        for fn in files:
            p = fn.split("#")
            if len(p) >= 4 and fn.lower().endswith(".png"):
                rel = os.path.relpath(os.path.join(root, fn), pack_root)
                crc2rel.setdefault(p[1].upper(), rel.replace(os.sep, "/"))
    pairs = set()
    folders = json.load(open(folder_json))
    for fld, tns in folders.items():
        norm = fld.replace("\\", "/")
        for tn in tns:
            rel = crc2rel.get(ci.get(int(tn), "").upper())
            if rel and rel.rsplit("/", 1)[0] == norm:
                pairs.add((rel, int(tn)))
    for tn, crc in ci.items():  # raw key join (256 in GoldenEye-007-HD)
        if crc in crc2rel:
            pairs.add((crc2rel[crc], tn))
    return sorted(pairs)


# --- subcommands -------------------------------------------------------------

def cmd_rank(args):
    amb = load_ambiguity(args.cands)
    rels = sorted({r["pack_relpath"] for r in amb if r["cands"]})
    tns = sorted({t for r in amb for t in r["cands"]})
    rom, rows = texheader.load(args.region)
    if args.scorer == "clip":
        tex_emb, pack_emb = load_or_embed(args.pack_root, rels, tns, rom, rows)
        have_tex = {t for t in tns if t in tex_emb}
        n = miss = 0
        with open(args.out, "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["pack_relpath", "n_cand", "top1", "top5", "sim1", "sim2",
                        "margin", "all_tn;sim"])
            for r in sorted(amb, key=lambda r: r["pack_relpath"]):
                if not r["cands"]:
                    continue
                pk = pack_emb.get(r["pack_relpath"])
                scored = []
                for t in r["cands"]:
                    te = tex_emb.get(t)
                    if te is None:
                        miss += 1
                        continue
                    scored.append((float(pk @ te), t))
                scored.sort(reverse=True)
                topk = [t for _s, t in scored[:args.topk]]
                s1 = scored[0][0] if scored else -1.0
                s2 = scored[1][0] if len(scored) > 1 else -1.0
                n += 1
                w.writerow([r["pack_relpath"], len(r["cands"]),
                            topk[0] if topk else "", ";".join(map(str, topk)),
                            "%.4f" % s1, "%.4f" % s2, "%.4f" % (s1 - s2),
                            ";".join("%d:%.4f" % (t, s) for s, t in scored[:args.topk])])
        print("ranked %d PNGs against %d unique texnums (%d missing emb); wrote %s"
              % (n, len(have_tex), miss, args.out))
        return
    dims = load_dims(args.ci_csv, args.region)
    van = load_van_cache(dims, tns, args.region)
    n = nosc = 0
    with open(args.out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["pack_relpath", "n_cand", "top1", "top5", "sim1", "sim2",
                    "margin", "all_tn;sim"])
        for r in sorted(amb, key=lambda r: r["pack_relpath"]):
            if not r["cands"]:
                continue
            scores = struct_scores(args.pack_root, r["pack_relpath"],
                                   r["cands"], dims, van, args.region)
            scored = sorted(scores.items(), key=lambda kv: -kv[1])
            topk = [t for t, _s in scored[:args.topk]]
            s1 = scored[0][1] if scored else -1.0
            s2 = scored[1][1] if len(scored) > 1 else -1.0
            n += 1
            nosc += 0 if scored else 1
            w.writerow([r["pack_relpath"], len(r["cands"]),
                        topk[0] if topk else "", ";".join(map(str, topk)),
                        "%.4f" % s1, "%.4f" % s2, "%.4f" % (s1 - s2),
                        ";".join("%d:%.4f" % (t, s) for t, s in scored[:args.topk])])
    print("ranked %d PNGs (struct, %d with no scoreable candidate); wrote %s"
          % (n, nosc, args.out))


def cmd_tune(args):
    amb = load_ambiguity(args.cands)
    amb_by_rel = {r["pack_relpath"]: r for r in amb}
    gt = build_gt_pairs(args.pack_root, args.ci_csv, args.folder_json)
    all_gt = gt
    gt = [(rel, tn) for rel, tn in gt if rel in amb_by_rel]
    print("GT pairs with an ambiguity row: %d (of %d known)" % (len(gt), len(all_gt)))
    if args.scorer == "clip":
        rels = sorted({rel for rel, _t in gt})
        tns = sorted({t for _r, t in gt} | {t for rel, _t in gt
                                             for t in amb_by_rel[rel]["cands"]})
        rom, rows = texheader.load(args.region)
        tex_emb, pack_emb = load_or_embed(args.pack_root, rels, tns, rom, rows)
        # the true texnum is in the `joined` set, so the B3 candidate
        # lists exclude it: force it into the ranking for the ground-truth run.
        recs = []
        for rel, true_tn in gt:
            pk = pack_emb.get(rel)
            cands = list(amb_by_rel[rel]["cands"])
            if true_tn not in cands:
                cands.append(true_tn)
            scored = []
            for t in cands:
                te = tex_emb.get(t)
                if te is None:
                    continue
                scored.append((float(pk @ te), t))
            scored.sort(reverse=True)
            if not scored:
                continue
            true_rank = next(i for i, (_s, t) in enumerate(scored) if t == true_tn)
            true_sim = next(s for s, t in scored if t == true_tn)
            others = [s for s, t in scored if t != true_tn]
            margin = true_sim - (others[0] if others else -1.0)
            recs.append((rel, true_tn, true_rank, margin, len(cands)))
    else:
        dims = load_dims(args.ci_csv, args.region)
        tns = sorted({t for _r, t in gt} | {t for rel, _t in gt
                                             for t in amb_by_rel[rel]["cands"]})
        van = load_van_cache(dims, tns, args.region)
        recs = []
        for rel, true_tn in gt:
            cands = list(amb_by_rel[rel]["cands"])
            if true_tn not in cands:
                cands.append(true_tn)
            scores = struct_scores(args.pack_root, rel, cands, dims, van,
                                   args.region)
            if not scores:
                continue
            ranked = sorted(scores.items(), key=lambda kv: -kv[1])
            true_rank = next((i for i, (t, _s) in enumerate(ranked)
                              if t == true_tn), len(ranked))
            margin = (scores[true_tn] - ranked[1][1]) if len(ranked) > 1 else 1.0
            recs.append((rel, true_tn, true_rank, margin, len(cands)))
    in_cands = len(recs)
    r1 = [r for r in recs if r[2] == 0]
    r5 = [r for r in recs if r[2] < 5]
    print("GT in candidate scope: %d/%d  (rest: true texnum has 0 geometric cands)"
          % (in_cands, len(gt)))
    print("rank-1: %d/%d  rank<=5: %d/%d" % (len(r1), in_cands, len(r5), in_cands))
    print("\nthreshold -> auto-accept precision (margin over best-wrong-candidate):")
    print("   t      n_auto  correct  precision")
    margs = sorted({m for *_r, m, _n in recs})
    for t in [0.0, 0.02, 0.04, 0.06, 0.08, 0.10, 0.15, 0.20, 0.25, 0.30, 0.40]:
        n_auto = sum(1 for _rel, _tn, _rk, m, _n in recs if m >= t)
        if n_auto == 0:
            continue
        ok = sum(1 for _rel, _tn, rk, m, _n in recs if m >= t and rk == 0)
        print("  %.2f  %5d  %5d    %5.1f%%" % (
            t, n_auto, ok, 100.0 * ok / n_auto))
    if not margs:
        print("(no margins)")
        return
    print("\nmargin percentiles over the GT: p10=%.3f p50=%.3f p90=%.3f" % (
        np.percentile(margs, 10), np.percentile(margs, 50), np.percentile(margs, 90)))
    # recommended threshold: the largest t that keeps 100 % precision on the
    # auto tier while still covering >= 20 % of the scored GT (a 100%
    # tier of 7 rows is not a useful auto path).
    best = None
    for t in sorted(set(round(m, 2) for m in margs) | {0.05, 0.10, 0.15, 0.20,
                                                        0.25, 0.30},
                    reverse=True):
        n_auto = sum(1 for _rel, _tn, _rk, m, _n in recs if m >= t)
        precise = all(rk == 0 for _rel, _tn, rk, m, _n in recs if m >= t)
        if n_auto and precise and n_auto >= 0.20 * len(recs):
            best = (t, n_auto)
            break
    if best:
        print("recommended threshold: %.2f  (auto tier: %d/%d GT, 100%% precise)"
              % (best[0], best[1], len(recs)))
    else:
        print("recommended threshold: none -- no t keeps 100% precision at "
              ">=20%% coverage; send everything to the vision judge")


def _sheet(out, rel, pw, ph, cells):
    """One pack PNG + its top-k vanilla candidates, one labelled row."""
    n = len(cells)
    sheet = Image.new("RGB", (n * CELL, CELL + LABEL), (30, 30, 30))
    from PIL import ImageDraw
    dr = ImageDraw.Draw(sheet)
    for k, (label, img) in enumerate(cells):
        tile = _flatten(img).resize((CELL, CELL), Image.LANCZOS)
        sheet.paste(tile, (k * CELL, LABEL))
        dr.text((k * CELL + 4, 4), label, fill=(255, 255, 255))
    sheet.save(out)


def out_of_scope_folder(folder):
    """Fix 3 (D624 addendum): Hacks/ packs and Fan Translations are never
    auto-accepted -- they are not vanilla texture content (modded art /
    translated text), so a structural match is meaningless."""
    f = folder.replace("\\", "/")
    return f.startswith("Hacks/") or f == "Hacks" or "Fan Translations" in f


def class_agrees(pack_class, cand_class):
    """Fix 3: a `ciByRGBA` pack image is CI content and may only join a CI
    candidate; any other pack class (`_all`) only a non-CI candidate.
    cand_class is "ci" / "nonci" / None (unknown -> disagree, i.e. never
    auto-accepted)."""
    if cand_class is None:
        return False
    return (pack_class == "ciByRGBA") == (cand_class == "ci")


def cand_class_of(rom, rows, tn):
    """"ci" if the candidate's live GBI format is CI, else "nonci"
    (None when the texnum is outside the image list)."""
    if tn < 0 or tn >= len(rows):
        return None
    off, size = rows[tn]
    if size < 5:
        return None
    d = texheader.parse(rom[off:off + 5])
    return "ci" if d["gbi_fmt"] == 2 else "nonci"


def auto_eligible(row, rk, threshold, cand_class_fn):
    """Fix 3 per-row auto-accept test (the folder-level duplicate check is
    applied afterwards by demote_duplicates). row: dict with folder, class,
    cands; rk: ranked row or None."""
    if out_of_scope_folder(row["folder"]) or rk is None or not rk["top5"]:
        return False
    top1 = int(rk["top5"].split(";")[0])
    if not class_agrees(row["class"], cand_class_fn(top1)):
        return False
    # Exactly one candidate has no runner-up; otherwise the top-2 margin must
    # clear the threshold -- a tie (or near tie) within it is never auto,
    # including the old "<= 3 candidates" shortcut.
    if len(row["cands"]) > 1 and float(rk["margin"]) < threshold:
        return False
    return True


def demote_duplicates(auto_rows):
    """Fix 3: auto_rows = [(folder, rel, texnum)]. Returns the set of rels
    whose (folder, texnum) is claimed by more than one pack image."""
    from collections import defaultdict
    by = defaultdict(list)
    for folder, rel, tn in auto_rows:
        by[(folder, tn)].append(rel)
    bad = set()
    for rels in by.values():
        if len(rels) > 1:
            bad.update(rels)
    return bad


def cmd_verdicts(args):
    amb = load_ambiguity(args.cands)
    ranked = {}
    with open(args.ranked, newline="") as f:
        for r in csv.DictReader(f):
            ranked[r["pack_relpath"]] = r
    rows_out = []
    pending = []
    rom, trows = texheader.load(args.region)
    cand_class_fn = lambda tn: cand_class_of(rom, trows, tn)
    decided = []   # (r, rk, method)
    for r in sorted(amb, key=lambda r: r["pack_relpath"]):
        rk = ranked.get(r["pack_relpath"])
        if not r["cands"] or out_of_scope_folder(r["folder"]):
            decided.append((r, None, "out-of-scope"))
        elif auto_eligible(r, rk, args.threshold, cand_class_fn):
            decided.append((r, rk, "auto"))
        else:
            decided.append((r, rk, "vision-pending"))
    dup = demote_duplicates([
        (r["folder"], r["pack_relpath"], int(rk["top5"].split(";")[0]))
        for r, rk, m in decided if m == "auto"])
    for r, rk, method in decided:
        rel = r["pack_relpath"]
        if method == "auto" and rel in dup:
            method = "vision-pending"
        if method == "out-of-scope":
            rows_out.append([rel, r["folder"], r["class"], len(r["cands"]),
                             method, "", 0.0, ""])
        elif rk is None or not rk["top5"]:
            rows_out.append([rel, r["folder"], r["class"], len(r["cands"]),
                             method, "", 0.0, ""])
            pending.append((r, None))
        else:
            rows_out.append([rel, r["folder"], r["class"], len(r["cands"]),
                             method, rk["top5"].split(";")[0],
                             float(rk["margin"]), rk["top5"]])
            if method == "vision-pending":
                pending.append((r, rk))
    def resolve_out(p):
        return p if os.path.isabs(p) else os.path.join(ROOT, p.lstrip("/"))

    out = resolve_out(args.out)
    with open(out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["pack_relpath", "folder", "class", "n_cand", "method",
                    "texnum", "margin", "top5"])
        w.writerows(rows_out)
    from collections import Counter
    print("verdicts: %s" % dict(Counter(r[4] for r in rows_out)))
    if args.vision and pending:
        os.makedirs(SHEET_DIR, exist_ok=True)
        rom, rows = texheader.load(args.region)
        ans = os.path.join(SHEET_DIR, "answers.csv")
        with open(ans, "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["sheet", "pack_relpath", "choice"])
            for i, (r, rk) in enumerate(pending):
                rel = r["pack_relpath"]
                cells = [("PACK %sx%s" % (r["pw"], r["ph"]),
                          Image.open(os.path.join(args.pack_root,
                                                  rel.replace("/", os.sep))))]
                if rk is not None and rk.get("all_tn;sim"):
                    pairs = rk["all_tn;sim"].split(";")
                    for p in pairs:
                        t, s = p.split(":")
                        cells.append(("tn %s sim %s" % (t, s),
                                      Image.open(os.path.join(RENDER_DIR, "%04d.png" % int(t)))))
                else:
                    for t in r["cands"][:5]:
                        p = ensure_render(rom, rows, t)
                        if p is None:
                            continue
                        cells.append(("tn %s" % t, Image.open(p)))
                sheet = "sheet_%04d_%s.png" % (
                    i, os.path.basename(rel).replace(".png", "")[:40])
                _sheet(os.path.join(SHEET_DIR, sheet), rel,
                       int(r["pw"] or 0), int(r["ph"] or 0), cells)
                w.writerow([sheet, rel, ""])
        print("wrote %d contact sheets + %s (fill 'choice': a listed texnum or 'none')"
              % (len(pending), ans))


def cmd_apply(args):
    """Merge the agent/maintainer answers into the verdicts. A 'none' or
    an off-top-5 answer DISAGREES with the CLIP ranking -> human queue;
    an on-top-5 answer is a vision verdict. The queue sheet is copied
    into scratch/join_review/queue/ for the maintainer."""
    verd = {}
    with open(args.verdicts, newline="") as f:
        for r in csv.DictReader(f):
            verd[r["pack_relpath"]] = r
    answers = {}
    with open(args.answers, newline="") as f:
        for r in csv.DictReader(f):
            if r["choice"].strip():
                answers[r["pack_relpath"]] = r["choice"].strip()
    sheet_of = {}
    ans_csv = os.path.join(SHEET_DIR, "answers.csv")
    if os.path.exists(ans_csv):
        with open(ans_csv, newline="") as f:
            for r in csv.DictReader(f):
                sheet_of[r["pack_relpath"]] = r["sheet"]
    import shutil
    queue_dir = os.path.join(SHEET_DIR, "queue")
    os.makedirs(queue_dir, exist_ok=True)
    n_vision = n_queue = 0
    qrows = []
    for rel, a in sorted(answers.items()):
        v = verd.get(rel)
        if v is None or v["method"] != "vision-pending":
            continue
        top1 = v["texnum"]
        if a == "none":
            method, tn = "human-pending", ""
        elif a in v["top5"].split(";"):
            method, tn = "vision", a
        else:  # off-list pick: not a valid candidate -> human decides
            method, tn = "human-pending", ""
        if method == "human-pending":
            n_queue += 1
            sheet = sheet_of.get(rel, "")
            if sheet and os.path.exists(os.path.join(SHEET_DIR, sheet)):
                shutil.copy(os.path.join(SHEET_DIR, sheet),
                            os.path.join(queue_dir, sheet))
            qrows.append([rel, top1, a, sheet])
        else:
            n_vision += 1
        v["method"], v["texnum"] = method, tn
    with open(os.path.join(SHEET_DIR, "queue.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["pack_relpath", "clip_top1", "answer", "sheet"])
        w.writerows(qrows)
    from collections import Counter
    counts = Counter(v["method"] for v in verd.values())
    out = args.verdicts if os.path.isabs(args.verdicts) \
        else os.path.join(ROOT, args.verdicts.lstrip("/"))
    with open(out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["pack_relpath", "folder", "class", "n_cand", "method",
                    "texnum", "margin", "top5"])
        for rel in sorted(verd):
            v = verd[rel]
            w.writerow([v[k] for k in ("pack_relpath", "folder", "class",
                                       "n_cand", "method", "texnum",
                                       "margin", "top5")])
    print("final verdicts: %s" % dict(counts))
    print("human queue: %d -> %s (sheets under %s) ; updated %s"
          % (n_queue, os.path.join(SHEET_DIR, "queue.csv"), queue_dir, out))


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name, fn in (("rank", cmd_rank), ("tune", cmd_tune),
                     ("verdicts", cmd_verdicts), ("apply", cmd_apply)):
        p = sub.add_parser(name)
        p.set_defaults(fn=fn)
    p = sub.choices["rank"]
    p.add_argument("pack_root")
    p.add_argument("--cands", default=os.path.join(ROOT, "scratch", "join_ambiguity.csv"))
    p.add_argument("--out", default=os.path.join(ROOT, "scratch", "join_ranked.csv"))
    p.add_argument("--topk", type=int, default=5)
    p.add_argument("--scorer", choices=("struct", "clip"), default="struct")
    p.add_argument("--ci-csv", default=os.path.join(ROOT, "scratch", "rice_ci_fresh.csv"))
    p.add_argument("--region", default="ntsc-final")
    p = sub.choices["tune"]
    p.add_argument("pack_root")
    p.add_argument("--cands", default=os.path.join(ROOT, "scratch", "join_ambiguity.csv"))
    p.add_argument("--ci-csv", default=os.path.join(ROOT, "scratch", "rice_ci_fresh.csv"))
    p.add_argument("--folder-json", default=os.path.join(ROOT, "scratch", "b0", "folder_texnums.json"))
    p.add_argument("--scorer", choices=("struct", "clip"), default="struct")
    p.add_argument("--region", default="ntsc-final")
    p = sub.choices["verdicts"]
    p.add_argument("pack_root")
    p.add_argument("--cands", default=os.path.join(ROOT, "scratch", "join_ambiguity.csv"))
    p.add_argument("--ranked", default=os.path.join(ROOT, "scratch", "join_ranked.csv"))
    p.add_argument("--threshold", type=float, required=True)
    p.add_argument("--out", default="scratch/join_verdicts.csv")
    p.add_argument("--vision", action="store_true")
    p.add_argument("--region", default="ntsc-final")
    p = sub.choices["apply"]
    p.add_argument("pack_root")
    p.add_argument("answers")
    p.add_argument("--cands", default=os.path.join(ROOT, "scratch", "join_ambiguity.csv"))
    p.add_argument("--verdicts", default="scratch/join_verdicts.csv")
    p.add_argument("--region", default="ntsc-final")
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
