// PlayStation 2 Graphics Synthesizer backend for render_backend.h and the
// DarkRender* runtime (runtime.h).  Built only with cmake/ps2.toolchain.cmake.
//
// Design (see docs/ps2-port.md, "P1"):
//
//  * VRAM layout (640x448 default, 640x480 with ps2_video_height 480):
//      draw buffer  PSMCT32 (needs destination alpha, see below)
//      Z buffer     PSMZ24
//      display      PSMCT16 + dither, filled by one blit per frame in vblank
//      remainder    texture cache (~1.3 MB at 448 lines, ~1.08 MB at 480)
//    A CT16 display buffer instead of a second CT32 buffer frees ~0.57 MB for
//    textures; the blit costs ~0.3 ms and runs inside the vertical blank.
//
//  * Textures arrive as RGBA8888.  Anything with <= 256 colours (every Thief
//    world/object texture: they are 8-bit palettized on disc) is stored as
//    PSMT8 + CLUT, a 4x VRAM and upload saving.  Grey textures (all
//    lightmaps) map index = level directly, with no colour search.
//
//  * VRAM is a cache: textures keep their EE copy and are uploaded through
//    the GIF queue (PATH3, in order with the draws) when bound.  Eviction is
//    LRU by draw batch, so a texture referenced by a not-yet-executed draw
//    is never overwritten.
//
//  * Gamma is applied to CLUTs and vertex colours, not per pixel.  For
//    modulate chains this is exact: (a*b)^g == a^g * b^g.
//
//  * Two-stage draws (texture x lightmap) use the mono-lightmap trick: the GS
//    blender cannot multiply by destination colour, but it can multiply by
//    destination alpha.  Pass A writes the lightmap's level into framebuffer
//    alpha only (FBMSK = 0x00FFFFFF); pass B draws the base texture with
//    ALPHA = (Cs - 0) * Ad >> 7 + 0.  Thief Gold's lightmaps are grey, so this
//    is exact; it also gives 2x overbright headroom for free.
//
// STATUS: written against gsKit/ps2sdk headers; not yet compiled with the
// EE toolchain or run on hardware.  Points marked "VERIFY" need checking on
// a console.

#if defined(_EE) || defined(DARK_PLATFORM_PS2)

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <malloc.h>

#include <kernel.h>
#include <gsKit.h>
#include <gsInline.h>
#include <dmaKit.h>

#include <render_backend.h>
#include "../runtime.h"

// The engine's config reader (libsrc/config).
extern bool config_get_raw(const char *varname, char *buf, int bufsize);

// ---------------------------------------------------------------------------
// GS register value helpers (field layouts from the GS User's Manual)

#define ATST_GEQUAL   5
#define ZTST_ALWAYS   1
#define ZTST_GEQUAL   2
#define TFX_MODULATE  0
#define TFX_DECAL     1
#define WRAP_REPEAT   0
#define WRAP_CLAMP    1

#define GS_REG_DIMX_ADDR 0x44
#define GS_PAGE_BYTES 8192
#define CLUT_BYTES    1024          // 256 x CT32
#define CLUTS_PER_PAGE (GS_PAGE_BYTES / CLUT_BYTES)
#define CLUT_PAGES    8             // 64 resident palettes
#define MAX_VRAM_PAGES 512          // 4 MB / 8 KB

#define VERTS_PER_PACKET 168        // multiple of 3 (triangles) and 2 (lines)

// ---------------------------------------------------------------------------
// Texture objects

typedef struct sGsTex sGsTex;
struct sGsTex
{
   int w, h;               // texel size as given by the engine
   int tw, th;             // log2 of the power-of-two GS addressing size
   int psm;                // GS_PSM_T8 or GS_PSM_CT32
   int tbw;                // buffer width in 64-pixel units
   int bytes;              // EE image size, multiple of 16
   int pages;              // VRAM pages needed
   uint8_t *mem;           // EE image, 128-byte aligned
   uint32_t *rawPal;       // 256 RGBA palette before gamma (T8 only)
   uint32_t *clut;         // CSM1-ordered, gamma applied (T8 only)
   uint32_t *lumaClut;     // alpha = luma/2, rgb = 0 (T8 only, lazy)
   int grey;               // every texel has r == g == b
   int vramPage;           // -1 when not resident
   int clutSlot, lumaSlot; // -1 when not resident
   uint32_t lastBatch;     // last GIF batch that referenced it
   uint32_t uploadBatch;   // batch of the last upload (EE copy is DMA source)
   int dirty;              // EE copy changed since upload
   int clutDirty;
   int lumaDirty;
   sGsTex *prev, *next;    // LRU list, most recent at head
};

typedef struct sState
{
   int depthCompare, depthWrite;
   int blend;
   int alphaTest;
   int wrap[2], smooth[2];
   int fog;
   uint32_t fogRgb;
   sGsTex *tex[2];
} sState;

static struct
{
   GSGLOBAL *gs;
   int open;
   int width, height;          // GS framebuffer size
   int logicalW, logicalH;     // engine's logical canvas size
   float sx, sy;               // logical -> framebuffer scale
   uint32_t displayBuffer;     // CT16 display buffer VRAM address
   int poolFirstPage, poolPages;
   int clutFirstPage;
   uint8_t pageOwner[MAX_VRAM_PAGES];   // 1 = used
   sGsTex *clutOwner[CLUT_PAGES * CLUTS_PER_PAGE];
   uint32_t clutOwnerKind;              // bit per slot: 1 = luma clut
   uint32_t batch;                      // increments at every queue flush
   sGsTex *lruHead, *lruTail;
   sGsTex *pendingFree;                 // destroyed while still referenced
   uint8_t gammaLut[256];
   float gamma;
   sState st, stack[8];
   int stackDepth;
   int sceneActive;
   int preserve;
   int overlayEnabled;
   int lightmapAlphaTrick;
   uint32_t lastTex0[2];
   // per-frame statistics for the bench log
   uint32_t statUploadBytes, statDraws, statFlushes;
   FILE *trace;
   // canvas strips
   sGsTex *strip8, *strip16;
   const uint8_t *canvas; int canvasW, canvasH, canvasRow, canvasDepth;
   uint32_t canvasPal[256];
} G;

// ---------------------------------------------------------------------------
// Small helpers

static int ilog2_ceil(int v)
{
   int l = 0;
   while ((1 << l) < v) ++l;
   return l;
}

static inline uint8_t clamp_u8(float v)
{
   if (v <= 0.0f) return 0;
   if (v >= 255.0f) return 255;
   return (uint8_t)v;
}

// GS colour scale: 0x80 == 1.0 in MODULATE, 0xFF ~= 2.0.
static inline uint8_t gs_unit(float v)
{
   return clamp_u8(v * 128.0f + 0.5f);
}

static uint8_t *aligned_alloc128(int bytes)
{
   return (uint8_t *)memalign(128, (bytes + 127) & ~127);
}

static void lru_unlink(sGsTex *t)
{
   if (t->prev) t->prev->next = t->next; else if (G.lruHead == t) G.lruHead = t->next;
   if (t->next) t->next->prev = t->prev; else if (G.lruTail == t) G.lruTail = t->prev;
   t->prev = t->next = NULL;
}

static void lru_touch(sGsTex *t)
{
   if (G.lruHead == t) return;
   lru_unlink(t);
   t->next = G.lruHead;
   if (G.lruHead) G.lruHead->prev = t;
   G.lruHead = t;
   if (!G.lruTail) G.lruTail = t;
}

static void build_gamma(float gamma)
{
   int i;
   G.gamma = gamma;
   for (i = 0; i < 256; ++i)
      G.gammaLut[i] = clamp_u8(powf(i / 255.0f, gamma) * 255.0f + 0.5f);
}

// ---------------------------------------------------------------------------
// GIF packet emission (into gsKit's current draw queue)

static void ad_regs(int count, const uint64_t *pairs)   // pairs: value, reg
{
   int i;
   uint64_t *p = gsKit_heap_alloc(G.gs, count, count * 16, GIF_AD);
   *p++ = GIF_TAG_AD(count);
   *p++ = GIF_AD;
   for (i = 0; i < count * 2; ++i)
      *p++ = pairs[i];
}

static void flush_queue(void)
{
   FlushCache(0);              // EE texture copies are DMA REF sources
   gsKit_queue_exec(G.gs);
   ++G.batch;
   ++G.statFlushes;
   // Free textures that were destroyed while still queued.
   while (G.pendingFree) {
      sGsTex *t = G.pendingFree;
      G.pendingFree = t->next;
      free(t->mem); free(t->rawPal); free(t->clut); free(t->lumaClut);
      free(t);
   }
}

// ---------------------------------------------------------------------------
// VRAM cache

static void release_vram(sGsTex *t)
{
   int i;
   if (t->vramPage >= 0) {
      for (i = 0; i < t->pages; ++i)
         G.pageOwner[t->vramPage + i] = 0;
      t->vramPage = -1;
   }
}

static void release_clut_slot(int slot)
{
   sGsTex *o = G.clutOwner[slot];
   if (!o) return;
   if (o->clutSlot == slot) o->clutSlot = -1;
   if (o->lumaSlot == slot) o->lumaSlot = -1;
   G.clutOwner[slot] = NULL;
}

static int find_pages(int pages)
{
   int i, run = 0;
   for (i = G.poolFirstPage; i < G.poolFirstPage + G.poolPages; ++i) {
      run = G.pageOwner[i] ? 0 : run + 1;
      if (run == pages) return i - pages + 1;
   }
   return -1;
}

// Evict least recently used textures that no queued draw references.
static int evict_for(int pages)
{
   sGsTex *t;
   int at;
   for (;;) {
      at = find_pages(pages);
      if (at >= 0) return at;
      for (t = G.lruTail; t; t = t->prev)
         if (t->vramPage >= 0 && t->lastBatch != G.batch)
            break;
      if (!t) return -1;
      release_vram(t);
   }
}

static int alloc_pages(int pages)
{
   int at = evict_for(pages);
   if (at < 0) {
      // Everything resident is used by this batch: run it, then retry.
      flush_queue();
      at = evict_for(pages);
   }
   if (at < 0) {
      // Fragmentation: drop the whole cache.
      sGsTex *t;
      for (t = G.lruHead; t; t = t->next) release_vram(t);
      at = find_pages(pages);
   }
   if (at >= 0) memset(&G.pageOwner[at], 1, pages);
   return at;
}

static int alloc_clut_slot(void)
{
   static int hand;
   int n = CLUT_PAGES * CLUTS_PER_PAGE, i;
   for (i = 0; i < n; ++i) {
      int s = (hand + i) % n;
      sGsTex *o = G.clutOwner[s];
      if (!o || o->lastBatch != G.batch) {
         release_clut_slot(s);
         hand = s + 1;
         return s;
      }
   }
   flush_queue();
   release_clut_slot(hand % n);
   return hand++ % n;
}

static uint32_t clut_addr(int slot)
{
   return (uint32_t)(G.clutFirstPage * GS_PAGE_BYTES + slot * CLUT_BYTES);
}

static void upload_clut(sGsTex *t, int luma)
{
   int *slot = luma ? &t->lumaSlot : &t->clutSlot;
   uint32_t *src = luma ? t->lumaClut : t->clut;
   if (*slot < 0) {
      *slot = alloc_clut_slot();
      G.clutOwner[*slot] = t;
   } else if (luma ? !t->lumaDirty : !t->clutDirty) {
      return;
   }
   // 16x16 CT32 block; TEXFLUSH is appended by gsKit.
   gsKit_texture_send_inline(G.gs, (u32 *)src, 16, 16, clut_addr(*slot),
                             GS_PSM_CT32, 1, GS_CLUT_PALLETE);
   G.statUploadBytes += CLUT_BYTES;
   G.lastTex0[0] = G.lastTex0[1] = 0;     // force CLUT reload
   if (luma) t->lumaDirty = 0; else t->clutDirty = 0;
}

static int make_resident(sGsTex *t, int luma)
{
   if (t->vramPage < 0) {
      t->vramPage = alloc_pages(t->pages);
      if (t->vramPage < 0) return 0;
      t->dirty = 1;
   }
   if (t->dirty) {
      gsKit_texture_send_inline(G.gs, (u32 *)t->mem, t->w, t->h,
         (u32)t->vramPage * GS_PAGE_BYTES, t->psm, t->tbw, GS_CLUT_TEXTURE);
      G.statUploadBytes += t->bytes;
      t->uploadBatch = G.batch;
      t->dirty = 0;
      G.lastTex0[0] = G.lastTex0[1] = 0;
   }
   if (t->psm == GS_PSM_T8)
      upload_clut(t, luma);
   t->lastBatch = G.batch;
   lru_touch(t);
   return 1;
}

// Both textures of a two-pass draw must survive each other's allocation:
// a queue flush inside the second allocation makes the first evictable.
static int make_pair_resident(sGsTex *a, int lumaA, sGsTex *b, int lumaB)
{
   int tries;
   for (tries = 0; tries < 3; ++tries) {
      if (!make_resident(a, lumaA) || !make_resident(b, lumaB)) return 0;
      if (a->vramPage >= 0 && a->lastBatch == G.batch &&
          (a->psm != GS_PSM_T8 || (lumaA ? a->lumaSlot : a->clutSlot) >= 0))
         return 1;
   }
   return 0;
}

static uint64_t tex0_value(sGsTex *t, int luma, int tfx)
{
   uint32_t cbp = 0;
   int cpsm = 0, cld = 0;
   if (t->psm == GS_PSM_T8) {
      cbp = clut_addr(luma ? t->lumaSlot : t->clutSlot) / 256;
      cld = 1;
   }
   return GS_SETREG_TEX0((u32)t->vramPage * GS_PAGE_BYTES / 256, t->tbw, t->psm,
                         t->tw, t->th, 1, tfx, cbp, cpsm, 0, 0, cld);
}

// ---------------------------------------------------------------------------
// Texture conversion

static uint32_t luma_of(uint32_t rgba)
{
   uint32_t r = rgba & 0xff, g = (rgba >> 8) & 0xff, b = (rgba >> 16) & 0xff;
   return (r * 77 + g * 150 + b * 29) >> 8;
}

// CSM1 stores a 256-entry palette with index bits 3 and 4 swapped.
static inline int csm1_index(int i)
{
   return (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
}

static uint32_t gamma_rgba(uint32_t c, int alphaScale)
{
   uint32_t a = c >> 24;
   if (alphaScale) a = (a + 1) >> 1;   // GS alpha: 0x80 == 1.0
   return G.gammaLut[c & 0xff] | (G.gammaLut[(c >> 8) & 0xff] << 8) |
          (G.gammaLut[(c >> 16) & 0xff] << 16) | (a << 24);
}

static void build_cluts(sGsTex *t)
{
   int i;
   for (i = 0; i < 256; ++i)
      t->clut[csm1_index(i)] = gamma_rgba(t->rawPal[i], 1);
   if (t->lumaClut)
      for (i = 0; i < 256; ++i) {
         uint32_t l = G.gammaLut[luma_of(t->rawPal[i])];
         t->lumaClut[csm1_index(i)] = ((l + 1) >> 1) << 24;   // alpha only
      }
   t->clutDirty = 1;
   t->lumaDirty = 1;
}

// Returns 1 and fills idx/pal when the image has <= 256 distinct colours.
static int palettize(const uint8_t *rgba, int w, int h, int rowBytes,
                     uint8_t *idx, uint32_t *pal, int *grey)
{
   uint32_t keys[512];
   uint8_t vals[512];
   int used = 0, x, y, isGrey = 1;
   memset(keys, 0, sizeof(keys));
   memset(vals, 0, sizeof(vals));

   // Fast path: grey with opaque alpha (all lightmaps).
   for (y = 0; y < h && isGrey; ++y) {
      const uint8_t *s = rgba + y * rowBytes;
      for (x = 0; x < w; ++x, s += 4)
         if (s[0] != s[1] || s[1] != s[2] || s[3] != 0xff) { isGrey = 0; break; }
   }
   *grey = isGrey;
   if (isGrey) {
      for (y = 0; y < h; ++y) {
         const uint8_t *s = rgba + y * rowBytes;
         for (x = 0; x < w; ++x) idx[y * w + x] = s[x * 4];
      }
      for (x = 0; x < 256; ++x)
         pal[x] = 0xff000000u | (x << 16) | (x << 8) | x;
      return 1;
   }

   for (y = 0; y < h; ++y) {
      const uint32_t *s = (const uint32_t *)(rgba + y * rowBytes);
      for (x = 0; x < w; ++x) {
         uint32_t c = s[x], key = c | 1u;     // 0 marks empty slots
         uint32_t hsh = (c * 2654435761u) >> 23;
         while (keys[hsh] && keys[hsh] != key) hsh = (hsh + 1) & 511;
         if (!keys[hsh]) {
            if (used == 256) return 0;
            keys[hsh] = key;
            vals[hsh] = (uint8_t)used;
            pal[used++] = c;
         }
         idx[y * w + x] = vals[hsh];
      }
   }
   // Colours that differ only in bit 0 of red collide on the key: re-check.
   for (y = 0; y < h; ++y) {
      const uint32_t *s = (const uint32_t *)(rgba + y * rowBytes);
      for (x = 0; x < w; ++x)
         if (pal[idx[y * w + x]] != s[x]) return 0;
   }
   for (x = used; x < 256; ++x) pal[x] = 0;
   return 1;
}

static int fill_texture(sGsTex *t, const void *rgba, int rowBytes)
{
   uint8_t *idx = aligned_alloc128(t->w * t->h);
   uint32_t pal[256];
   int grey;
   if (!idx) return 0;
   if (palettize((const uint8_t *)rgba, t->w, t->h, rowBytes, idx, pal, &grey)) {
      free(t->mem);
      t->mem = idx;
      t->psm = GS_PSM_T8;
      t->grey = grey;
      if (!t->rawPal) t->rawPal = (uint32_t *)malloc(1024);
      if (!t->clut) t->clut = (uint32_t *)aligned_alloc128(1024);
      memcpy(t->rawPal, pal, 1024);
      build_cluts(t);
      t->bytes = (t->w * t->h + 15) & ~15;
   } else {
      int y, x;
      uint32_t *img = (uint32_t *)aligned_alloc128(t->w * t->h * 4);
      free(idx);
      if (!img) return 0;
      for (y = 0; y < t->h; ++y) {
         const uint32_t *s = (const uint32_t *)((const uint8_t *)rgba + y * rowBytes);
         for (x = 0; x < t->w; ++x) img[y * t->w + x] = gamma_rgba(s[x], 1);
      }
      free(t->mem);
      t->mem = (uint8_t *)img;
      t->psm = GS_PSM_CT32;
      t->grey = 0;
      t->bytes = t->w * t->h * 4;
   }
   // PSMT8 needs an even buffer width; CT32 any.
   t->tbw = (t->w + 63) / 64;
   if (t->psm == GS_PSM_T8 && (t->tbw & 1)) ++t->tbw;
   t->pages = (gsKit_texture_size(t->tbw * 64, 1 << t->th, t->psm) +
               GS_PAGE_BYTES - 1) / GS_PAGE_BYTES;
   SyncDCache(t->mem, t->mem + t->bytes);
   t->dirty = 1;
   return 1;
}

// ---------------------------------------------------------------------------
// Draw-state emission

static void emit_state(int pass, sGsTex *tex, int luma, int tfx, int level)
{
   uint64_t r[16];
   int n = 0;
   int zmsk = !G.st.depthWrite;
   int ztst = G.st.depthCompare ? ZTST_GEQUAL : ZTST_ALWAYS;
   uint32_t fbmsk = 0;
   uint64_t alpha = GS_SETREG_ALPHA(0, 1, 0, 1, 0);   // Cs*As + Cd*(1-As)

   if (pass == 'A') {             // lightmap -> destination alpha only
      fbmsk = 0x00FFFFFFu;
      zmsk = 1;
      ztst = ZTST_GEQUAL;
   } else if (pass == 'B') {      // base * destination alpha
      alpha = GS_SETREG_ALPHA(0, 2, 1, 2, 0);
   } else switch (G.st.blend) {
      case kRenderBackendBlendAdd:      alpha = GS_SETREG_ALPHA(0, 2, 0, 1, 0); break;
      case kRenderBackendBlendMultiply: alpha = GS_SETREG_ALPHA(1, 2, 0, 2, 0); break;
      default: break;
   }

   r[n++] = GS_SETREG_FRAME_1(G.gs->ScreenBuffer[0] / 8192, G.width / 64,
                              GS_PSM_CT32, fbmsk);
   r[n++] = GS_FRAME_1;
   r[n++] = GS_SETREG_ZBUF_1(G.gs->ZBuffer / 8192, G.gs->PSMZ, zmsk);
   r[n++] = GS_ZBUF_1;
   r[n++] = GS_SETREG_TEST_1(G.st.alphaTest && pass != 'A', ATST_GEQUAL, 0x40, 0,
                             0, 0, 1, ztst);
   r[n++] = GS_TEST_1;
   r[n++] = alpha;
   r[n++] = GS_ALPHA_1;
   if (tex) {
      uint64_t t0 = tex0_value(tex, luma, tfx);
      r[n++] = t0;
      r[n++] = GS_TEX0_1;
      r[n++] = GS_SETREG_TEX1_1(0, 0, G.st.smooth[level], G.st.smooth[level], 0, 0, 0);
      r[n++] = GS_TEX1_1;
      r[n++] = GS_SETREG_CLAMP(G.st.wrap[level] ? WRAP_REPEAT : WRAP_CLAMP,
                                 G.st.wrap[level] ? WRAP_REPEAT : WRAP_CLAMP,
                                 0, 0, 0, 0);
      r[n++] = GS_CLAMP_1;
   }
   if (G.st.fog) {
      r[n++] = G.st.fogRgb & 0xffffff;
      r[n++] = GS_FOGCOL;
   }
   ad_regs(n / 2, r);
}

static void emit_vertices(int primitive, const sRenderBackendVertex *v, int count,
                          int textured, int useUv1, int abe, int fog)
{
   int prim = primitive == kRenderBackendLines ? GS_PRIM_PRIM_LINE
            : primitive == kRenderBackendPoints ? GS_PRIM_PRIM_POINT
            : GS_PRIM_PRIM_TRIANGLE;
   int step = primitive == kRenderBackendLines ? 2 : primitive == kRenderBackendPoints ? 1 : 3;
   uint64_t primReg = GS_SETREG_PRIM(prim, 1, textured, fog, abe, 0, 0, 0, 0);
   uint64_t regs = ((uint64_t)GS_RGBAQ) | ((uint64_t)GS_ST << 4) |
                   ((uint64_t)GS_XYZF2 << 8);
   int done = 0;
   count -= count % step;

   while (done < count) {
      int n = count - done, words, qw, i;
      uint64_t *p;
      if (n > VERTS_PER_PACKET) n = VERTS_PER_PACKET;
      words = n * 3;
      qw = (words + 1) / 2;
      p = gsKit_heap_alloc(G.gs, qw, qw * 16, GIF_AD);
      *p++ = GIF_TAG(n, 1, 1, primReg, GSKIT_GIF_FLG_REGLIST, 3);
      *p++ = regs;
      for (i = 0; i < n; ++i) {
         const sRenderBackendVertex *s = &v[done + i];
         float q = s->rhw > 0.0f ? s->rhw : 1.0f;
         float u = useUv1 ? s->u1 : s->u0, vv = useUv1 ? s->v1 : s->v0;
         union { float f; uint32_t u; } qf, sf, tf;
         uint32_t x = (uint32_t)((s->x * G.sx + G.gs->OffsetX) * 16.0f);
         uint32_t y = (uint32_t)((s->y * G.sy + G.gs->OffsetY) * 16.0f);
         float zf = s->z < 0.0f ? 0.0f : (s->z > 1.0f ? 1.0f : s->z);
         uint32_t z = (uint32_t)((1.0f - zf) * 16777215.0f);   // GEQUAL depth
         uint8_t fogv = clamp_u8(s->fog * 255.0f + 0.5f);
         qf.f = q; sf.f = u * q; tf.f = vv * q;
         *p++ = GS_SETREG_RGBAQ(gs_unit(G.gammaLut[clamp_u8(s->r * 255.0f)] / 255.0f),
                                gs_unit(G.gammaLut[clamp_u8(s->g * 255.0f)] / 255.0f),
                                gs_unit(G.gammaLut[clamp_u8(s->b * 255.0f)] / 255.0f),
                                gs_unit(s->a), qf.u);
         *p++ = GS_SETREG_STQ(sf.u, tf.u);
         *p++ = GS_SETREG_XYZF(x & 0xffff, y & 0xffff, z, fogv);
      }
      if (words & 1) *p++ = 0;   // REGLIST padding, discarded by the GIF
      done += n;
   }
   ++G.statDraws;
}

// ---------------------------------------------------------------------------
// render_backend.h

int RenderBackendAvailable(void) { return G.open; }

void RenderBackendSetGamma(float gamma)
{
   sGsTex *t;
   if (!(gamma > 0.0f) || gamma == G.gamma) return;
   build_gamma(gamma);
   for (t = G.lruHead; t; t = t->next)
      if (t->psm == GS_PSM_T8) build_cluts(t);
}

void RenderBackendSetPhysicalDeviceIndex(int index) { (void)index; }
void RenderBackendSetScaleToWindow(int enabled) { (void)enabled; }
void RenderBackendSetFitToViewport(int enabled) { (void)enabled; }
void RenderBackendSetPreserveCanvas(int enabled) { G.preserve = enabled; }
int RenderBackendPreserveCanvas(void) { return G.preserve; }
void RenderBackendSetCanvasOverlayEnabled(int enabled) { G.overlayEnabled = enabled; }
int RenderBackendCanvasOverlayEnabled(void) { return G.overlayEnabled; }
void RenderBackendSetWindowedClientSizeHint(int width, int height) { (void)width; (void)height; }

int RenderBackendGetClientSize(int *width, int *height)
{
   if (!width || !height || !G.open) return 0;
   *width = G.logicalW; *height = G.logicalH;
   return 1;
}
int RenderBackendGetSettledClientSize(int *width, int *height)
{ return RenderBackendGetClientSize(width, height); }
int RenderBackendGetLogicalSize(int *width, int *height)
{ return RenderBackendGetClientSize(width, height); }
int RenderBackendClientToLogicalPoint(int *x, int *y) { return x && y && G.open; }
int RenderBackendLogicalToClientPoint(int *x, int *y) { return x && y && G.open; }

static void clear_rect(int x0, int y0, int x1, int y1, int color, int depth)
{
   // Untextured sprite; Z = 0 is "farthest" in GEQUAL.
   uint64_t r[8];
   uint64_t *p;
   r[0] = GS_SETREG_FRAME_1(G.gs->ScreenBuffer[0] / 8192, G.width / 64, GS_PSM_CT32,
                            color ? 0 : 0xFFFFFFFFu);
   r[1] = GS_FRAME_1;
   r[2] = GS_SETREG_ZBUF_1(G.gs->ZBuffer / 8192, G.gs->PSMZ, !depth);
   r[3] = GS_ZBUF_1;
   r[4] = GS_SETREG_TEST_1(0, 0, 0, 0, 0, 0, 1, ZTST_ALWAYS);
   r[5] = GS_TEST_1;
   ad_regs(3, r);
   p = gsKit_heap_alloc(G.gs, 3, 48, GIF_AD);
   *p++ = GIF_TAG(1, 1, 1, GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 0, 0, 0, 0, 0, 0, 0),
                  GSKIT_GIF_FLG_REGLIST, 3);
   *p++ = GS_RGBAQ | ((uint64_t)GS_XYZ2 << 4) | ((uint64_t)GS_XYZ2 << 8) |
          ((uint64_t)GIF_NOP << 12);
   *p++ = GS_SETREG_RGBAQ(0, 0, 0, 0x80, 0x3f800000);
   *p++ = GS_SETREG_XYZ((uint32_t)((x0 * G.sx + G.gs->OffsetX) * 16.0f),
                        (uint32_t)((y0 * G.sy + G.gs->OffsetY) * 16.0f), 0);
   *p++ = GS_SETREG_XYZ((uint32_t)((x1 * G.sx + G.gs->OffsetX) * 16.0f),
                        (uint32_t)((y1 * G.sy + G.gs->OffsetY) * 16.0f), 0);
   *p++ = 0;
}

int RenderBackendBeginScene(void)
{
   if (!G.open) return 0;
   if (!G.preserve) clear_rect(0, 0, G.logicalW, G.logicalH, 1, 1);
   G.sceneActive = 1;
   return 1;
}

void RenderBackendDeactivateScene(void) { G.sceneActive = 0; }
void RenderBackendClearDepth(void) { clear_rect(0, 0, G.logicalW, G.logicalH, 0, 1); }
void RenderBackendClearDepthRect(int x0, int y0, int x1, int y1)
{ clear_rect(x0, y0, x1, y1, 0, 1); }
void RenderBackendClearCanvasRegion(int x, int y, int width, int height)
{ clear_rect(x, y, x + width, y + height, 1, 0); }

void RenderBackendPushDrawState(void)
{
   if (G.stackDepth < 8) G.stack[G.stackDepth++] = G.st;
}
void RenderBackendPopDrawState(void)
{
   if (G.stackDepth > 0) G.st = G.stack[--G.stackDepth];
}
void RenderBackendSetDepth(int compareEnabled, int writeEnabled)
{ G.st.depthCompare = compareEnabled; G.st.depthWrite = writeEnabled; }
void RenderBackendSetBlend(int blendMode) { G.st.blend = blendMode; }
void RenderBackendSetAlphaTest(int enabled) { G.st.alphaTest = enabled; }
void RenderBackendSetSampler(int level, int wrap, int smooth)
{
   if (level < 0 || level > 1) return;
   G.st.wrap[level] = wrap; G.st.smooth[level] = smooth;
}
void RenderBackendSetFog(int enabled, uint32_t rgb)
{
   G.st.fog = enabled;
   // engine passes 0x00RRGGBB; FOGCOL is R | G<<8 | B<<16
   G.st.fogRgb = ((rgb >> 16) & 0xff) | (rgb & 0xff00) | ((rgb & 0xff) << 16);
}

void *RenderBackendCreateTexture(int width, int height, const void *rgba, int rowBytes)
{
   sGsTex *t;
   if (width <= 0 || height <= 0 || width > 1024 || height > 1024 || !rgba)
      return NULL;
   t = (sGsTex *)calloc(1, sizeof(*t));
   if (!t) return NULL;
   t->w = width; t->h = height;
   t->tw = ilog2_ceil(width); t->th = ilog2_ceil(height);
   t->vramPage = t->clutSlot = t->lumaSlot = -1;
   t->lastBatch = t->uploadBatch = ~0u;
   if (!fill_texture(t, rgba, rowBytes ? rowBytes : width * 4)) {
      free(t);
      return NULL;
   }
   lru_touch(t);
   return t;
}

int RenderBackendUpdateTexture(void *texture, int width, int height,
                               const void *rgba, int rowBytes)
{
   sGsTex *t = (sGsTex *)texture;
   int oldPages;
   if (!t || width != t->w || height != t->h || !rgba) return 0;
   // The EE copy is the DMA source of an upload still sitting in the queue.
   if (t->uploadBatch == G.batch || t->lastBatch == G.batch) flush_queue();
   oldPages = t->pages;
   if (!fill_texture(t, rgba, rowBytes ? rowBytes : width * 4)) return 0;
   if (t->pages != oldPages) release_vram(t);
   return 1;
}

void RenderBackendDestroyTexture(void *texture)
{
   sGsTex *t = (sGsTex *)texture;
   int i;
   if (!t) return;
   release_vram(t);
   for (i = 0; i < CLUT_PAGES * CLUTS_PER_PAGE; ++i)
      if (G.clutOwner[i] == t) G.clutOwner[i] = NULL;
   lru_unlink(t);
   if (G.st.tex[0] == t) G.st.tex[0] = NULL;
   if (G.st.tex[1] == t) G.st.tex[1] = NULL;
   if (t->lastBatch == G.batch || t->uploadBatch == G.batch) {
      t->next = G.pendingFree;     // still a DMA source for this batch
      G.pendingFree = t;
      return;
   }
   free(t->mem); free(t->rawPal); free(t->clut); free(t->lumaClut);
   free(t);
}

void RenderBackendBindTexture(int level, void *texture)
{
   if (level >= 0 && level <= 1) G.st.tex[level] = (sGsTex *)texture;
}

static int ensure_luma(sGsTex *t)
{
   if (t->psm != GS_PSM_T8) return 0;
   if (!t->lumaClut) {
      t->lumaClut = (uint32_t *)aligned_alloc128(1024);
      if (!t->lumaClut) return 0;
      build_cluts(t);
   }
   return 1;
}

int RenderBackendDraw(int primitive, const sRenderBackendVertex *vertices,
                      int vertexCount, int useSecondTexture)
{
   sGsTex *base = G.st.tex[0], *lm = G.st.tex[1];
   if (!G.open || !vertices || vertexCount <= 0) return 0;

   if (useSecondTexture && lm && base) {
      if (G.lightmapAlphaTrick && G.st.blend == kRenderBackendBlendOpaque &&
          ensure_luma(lm) && make_pair_resident(lm, 1, base, 0)) {
         // Pass A: lightmap level -> destination alpha.
         emit_state('A', lm, 1, TFX_DECAL, 1);
         emit_vertices(primitive, vertices, vertexCount, 1, 1, 0, 0);
         // Pass B: base texture * destination alpha.
         emit_state('B', base, 0, TFX_MODULATE, 0);
         emit_vertices(primitive, vertices, vertexCount, 1, 0, 1, G.st.fog);
         return 1;
      }
      // Fallback (non-grey lightmap or blended surface): base, then a
      // multiply pass using the lightmap's luminance.  Exact for grey.
      if (make_resident(base, 0)) {
         emit_state(0, base, 0, TFX_MODULATE, 0);
         emit_vertices(primitive, vertices, vertexCount, 1, 0,
                       G.st.blend != kRenderBackendBlendOpaque, G.st.fog);
      }
      if (ensure_luma(lm) && make_resident(lm, 1)) {
         int saved = G.st.blend, savedWrite = G.st.depthWrite;
         G.st.blend = kRenderBackendBlendMultiply;
         G.st.depthWrite = 0;
         emit_state(0, lm, 1, TFX_MODULATE, 1);
         emit_vertices(primitive, vertices, vertexCount, 1, 1, 1, 0);
         G.st.blend = saved; G.st.depthWrite = savedWrite;
      }
      return 1;
   }

   if (base) {
      int luma = G.st.blend == kRenderBackendBlendMultiply && ensure_luma(base);
      if (!make_resident(base, luma)) return 0;
      emit_state(0, base, luma, TFX_MODULATE, 0);
   } else {
      emit_state(0, NULL, 0, TFX_MODULATE, 0);
   }
   emit_vertices(primitive, vertices, vertexCount, base != NULL, 0,
                 G.st.blend != kRenderBackendBlendOpaque, G.st.fog);
   return 1;
}

void RenderBackendTraceReset(void)
{
   char path[128];
   if (G.trace) { fclose(G.trace); G.trace = NULL; }
   if (config_get_raw("render_trace", path, sizeof(path)) && path[0])
      G.trace = fopen(path, "w");
}

void RenderBackendTrace(const char *format, ...)
{
   va_list args;
   if (!G.trace || !format) return;
   va_start(args, format);
   vfprintf(G.trace, format, args);
   va_end(args);
   fputc('\n', G.trace);
}

// Per-frame counters for src/portal/ptbench.cpp.
void RenderBackendPs2FrameStats(uint32_t *uploadBytes, uint32_t *draws, uint32_t *flushes)
{
   if (uploadBytes) *uploadBytes = G.statUploadBytes;
   if (draws) *draws = G.statDraws;
   if (flushes) *flushes = G.statFlushes;
   G.statUploadBytes = G.statDraws = G.statFlushes = 0;
}

// ---------------------------------------------------------------------------
// Legacy 2D canvas (menus, HUD, books, automap) and movie frames.
//
// The canvas is streamed through one small VRAM slot in 32-line strips:
// upload strip, draw sprite, next strip.  Only strips containing non-zero
// pixels are sent while a 3D scene is under the overlay.

#define STRIP_LINES 32

static void draw_strip_sprite(sGsTex *t, int y0, int lines, int srcW,
                              int dstX0, int dstY0, int dstX1, int dstY1,
                              int alphaTest)
{
   uint64_t r[10], *p;
   r[0] = GS_SETREG_FRAME_1(G.gs->ScreenBuffer[0] / 8192, G.width / 64, GS_PSM_CT32, 0);
   r[1] = GS_FRAME_1;
   r[2] = GS_SETREG_ZBUF_1(G.gs->ZBuffer / 8192, G.gs->PSMZ, 1);
   r[3] = GS_ZBUF_1;
   r[4] = GS_SETREG_TEST_1(alphaTest, ATST_GEQUAL, 0x01, 0, 0, 0, 1, ZTST_ALWAYS);
   r[5] = GS_TEST_1;
   r[6] = tex0_value(t, 0, TFX_DECAL);
   r[7] = GS_TEX0_1;
   r[8] = GS_SETREG_TEX1_1(0, 0, 0, 0, 0, 0, 0);
   r[9] = GS_TEX1_1;
   ad_regs(5, r);
   p = gsKit_heap_alloc(G.gs, 2, 32, GIF_AD);
   *p++ = GIF_TAG(1, 1, 1, GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 1, 0, 0, 0, 1, 0, 0),
                  GSKIT_GIF_FLG_REGLIST, 4);
   *p++ = GS_UV | ((uint64_t)GS_XYZ2 << 4) | ((uint64_t)GS_UV << 8) |
          ((uint64_t)GS_XYZ2 << 12);
   *p++ = GS_SETREG_UV(0, 0);
   *p++ = GS_SETREG_XYZ((uint32_t)((dstX0 + G.gs->OffsetX) * 16),
                        (uint32_t)((dstY0 + G.gs->OffsetY) * 16), 0);
   *p++ = GS_SETREG_UV(srcW << 4, lines << 4);
   *p++ = GS_SETREG_XYZ((uint32_t)((dstX1 + G.gs->OffsetX) * 16),
                        (uint32_t)((dstY1 + G.gs->OffsetY) * 16), 0);
   (void)y0;
}

static sGsTex *strip_texture(int psm)
{
   sGsTex **slot = psm == GS_PSM_T8 ? &G.strip8 : &G.strip16;
   if (!*slot) {
      sGsTex *t = (sGsTex *)calloc(1, sizeof(*t));
      t->w = 640; t->h = STRIP_LINES;
      t->tw = 10; t->th = 5;
      t->psm = psm;
      t->tbw = 16;
      t->bytes = 1024 * STRIP_LINES * (psm == GS_PSM_T8 ? 1 : 4);
      t->mem = aligned_alloc128(t->bytes);
      t->pages = (gsKit_texture_size(1024, STRIP_LINES, psm) + GS_PAGE_BYTES - 1) / GS_PAGE_BYTES;
      t->vramPage = t->clutSlot = t->lumaSlot = -1;
      t->lastBatch = t->uploadBatch = ~0u;
      if (psm == GS_PSM_T8) {
         t->rawPal = (uint32_t *)malloc(1024);
         t->clut = (uint32_t *)aligned_alloc128(1024);
      }
      *slot = t;
   }
   return *slot;
}

// Draw a legacy canvas (8-bit + palette, or 16-bit RGB565) to the frame.
static void draw_canvas(const void *pixels, int width, int height, int rowBytes,
                        int depth, const uint8_t *palette, int transparent,
                        int y0, int y1)
{
   int psm = depth == 8 ? GS_PSM_T8 : GS_PSM_CT32;
   sGsTex *t = strip_texture(psm);
   int y, x, w = width > 1024 ? 1024 : width;
   if (y0 < 0) y0 = 0;
   if (y1 > height) y1 = height;
   if (psm == GS_PSM_T8 && palette) {
      int i;
      for (i = 0; i < 256; ++i)
         t->rawPal[i] = palette[i * 3] | (palette[i * 3 + 1] << 8) |
                        (palette[i * 3 + 2] << 16) |
                        ((transparent && i == 0) ? 0u : 0xff000000u);
      build_cluts(t);
   }
   for (y = y0 - y0 % STRIP_LINES; y < y1; y += STRIP_LINES) {
      int lines = height - y < STRIP_LINES ? height - y : STRIP_LINES, any = !transparent, l;
      // Reuse of the strip's EE buffer requires the previous strip's upload
      // to have executed.
      if (t->uploadBatch == G.batch) flush_queue();
      for (l = 0; l < lines; ++l) {
         const uint8_t *s = (const uint8_t *)pixels + (y + l) * rowBytes;
         if (psm == GS_PSM_T8) {
            uint8_t *d = t->mem + l * w;
            memcpy(d, s, w);
            if (!any) for (x = 0; x < w; ++x) if (s[x]) { any = 1; break; }
         } else {
            uint32_t *d = (uint32_t *)t->mem + l * w;
            const uint16_t *s16 = (const uint16_t *)s;
            for (x = 0; x < w; ++x) {
               uint16_t c = s16[x];
               uint32_t r = (c >> 11) << 3, g = ((c >> 5) & 63) << 2, b = (c & 31) << 3;
               d[x] = gamma_rgba(r | (g << 8) | (b << 16) |
                                 ((transparent && !c) ? 0u : 0xff000000u), 1);
               any |= c != 0;
            }
         }
      }
      if (!any) continue;
      t->w = w;
      t->h = lines;
      SyncDCache(t->mem, t->mem + t->bytes);
      t->dirty = 1;
      if (!make_resident(t, 0)) return;
      draw_strip_sprite(t, y, lines, w,
                        0, (int)(y * G.sy), (int)(w * G.sx), (int)((y + lines) * G.sy),
                        transparent);
   }
}

int RenderBackendPresentCanvasRect(const void *pixels, int width, int height,
   int rowBytes, int depth, const uint8_t *palette, int x0, int y0, int x1, int y1)
{
   (void)x0; (void)x1;
   if (!G.open || !G.overlayEnabled || !G.sceneActive) return 0;
   draw_canvas(pixels, width, height, rowBytes, depth, palette, 1, y0, y1);
   return 1;
}

int RenderBackendClearOverlayPixels(void *pixels, int width, int height,
                                    int rowBytes, int depth)
{
   (void)pixels; (void)width; (void)height; (void)rowBytes; (void)depth;
   return 0;   // caller performs the full clear
}

// ---------------------------------------------------------------------------
// Display: CT32 draw buffer -> CT16 dithered display buffer during vblank.

static void blit_to_display(void)
{
   uint64_t r[12], *p;
   int x;
   r[0] = GS_SETREG_FRAME_1(G.displayBuffer / 8192, G.width / 64, GS_PSM_CT16, 0);
   r[1] = GS_FRAME_1;
   r[2] = GS_SETREG_ZBUF_1(G.gs->ZBuffer / 8192, G.gs->PSMZ, 1);
   r[3] = GS_ZBUF_1;
   r[4] = GS_SETREG_TEST_1(0, 0, 0, 0, 0, 0, 1, ZTST_ALWAYS);
   r[5] = GS_TEST_1;
   r[6] = GS_SETREG_TEX0(G.gs->ScreenBuffer[0] / 256, G.width / 64, GS_PSM_CT32,
                         10, 9, 0, TFX_DECAL, 0, 0, 0, 0, 0);
   r[7] = GS_TEX0_1;
   r[8] = GS_SETREG_TEX1_1(0, 0, 0, 0, 0, 0, 0);
   r[9] = GS_TEX1_1;
   r[10] = 1;                    // DTHE on: 4x4 ordered dither to CT16
   r[11] = GS_DTHE;
   ad_regs(6, r);
   // 32-pixel columns keep the GS texture cache page-friendly.
   for (x = 0; x < G.width; x += 32) {
      p = gsKit_heap_alloc(G.gs, 2, 32, GIF_AD);
      *p++ = GIF_TAG(1, 1, 1, GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 1, 0, 0, 0, 1, 0, 0),
                     GSKIT_GIF_FLG_REGLIST, 4);
      *p++ = GS_UV | ((uint64_t)GS_XYZ2 << 4) | ((uint64_t)GS_UV << 8) |
             ((uint64_t)GS_XYZ2 << 12);
      *p++ = GS_SETREG_UV(x << 4, 0);
      *p++ = GS_SETREG_XYZ((uint32_t)((x + G.gs->OffsetX) * 16),
                           (uint32_t)(G.gs->OffsetY * 16), 0);
      *p++ = GS_SETREG_UV((x + 32) << 4, G.height << 4);
      *p++ = GS_SETREG_XYZ((uint32_t)((x + 32 + G.gs->OffsetX) * 16),
                           (uint32_t)((G.height + G.gs->OffsetY) * 16), 0);
   }
   r[0] = 0;
   r[1] = GS_DTHE;
   ad_regs(1, r);
}

static void present_frame(void)
{
   flush_queue();            // render the frame into the CT32 draw buffer
   gsKit_vsync_wait();       // VERIFY: blit must finish inside vblank
   blit_to_display();
   flush_queue();
}

// ---------------------------------------------------------------------------
// runtime.h

bool Ps2DarkRenderOpen(int width, int height, const char *title)
{
   char mode[32] = "480p", lines[16] = "448", trick[8] = "1";
   uint32_t texBase;
   (void)title;
   if (G.open) return true;

   config_get_raw("ps2_video_mode", mode, sizeof(mode));
   config_get_raw("ps2_video_height", lines, sizeof(lines));
   config_get_raw("ps2_lightmap_alpha", trick, sizeof(trick));

   G.gs = gsKit_init_global();
   if (!strcmp(mode, "480p")) {
      // Progressive 31 kHz: best input for HDMI mods such as Retro GEM,
      // no interlace combing, full vertical resolution every frame.
      G.gs->Mode = GS_MODE_DTV_480P;
      G.gs->Interlace = GS_NONINTERLACED;
      G.gs->Field = GS_FRAME;
   } else if (!strcmp(mode, "pal")) {
      G.gs->Mode = GS_MODE_PAL;
      G.gs->Interlace = GS_INTERLACED;
      G.gs->Field = GS_FRAME;
   } else {
      G.gs->Mode = GS_MODE_NTSC;
      G.gs->Interlace = GS_INTERLACED;
      G.gs->Field = GS_FRAME;
   }
   G.gs->Width = 640;
   G.gs->Height = atoi(lines) == 480 ? 480 : 448;
   G.gs->PSM = GS_PSM_CT32;
   G.gs->PSMZ = GS_PSMZ_24;
   G.gs->ZBuffering = GS_SETTING_ON;
   G.gs->DoubleBuffering = GS_SETTING_OFF;
   G.gs->PrimAlphaEnable = GS_SETTING_ON;
   G.gs->Dithering = GS_SETTING_OFF;

   dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC,
               D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);
   dmaKit_chan_init(DMA_CHANNEL_GIF);
   gsKit_init_screen(G.gs);
   gsKit_mode_switch(G.gs, GS_ONESHOT);

   G.width = G.gs->Width;
   G.height = G.gs->Height;
   G.logicalW = width > 0 ? width : 640;
   G.logicalH = height > 0 ? height : 480;
   G.sx = (float)G.width / G.logicalW;
   G.sy = (float)G.height / G.logicalH;

   // CT16 display buffer, then CLUT pages, then the texture pool.
   G.displayBuffer = gsKit_vram_alloc(G.gs,
      gsKit_texture_size(G.width, G.height, GS_PSM_CT16), GSKIT_ALLOC_SYSBUFFER);
   GS_SET_DISPFB1(G.displayBuffer / 8192, G.width / 64, GS_PSM_CT16, 0, 0);
   GS_SET_DISPFB2(G.displayBuffer / 8192, G.width / 64, GS_PSM_CT16, 0, 0);
   texBase = (G.gs->CurrentPointer + GS_PAGE_BYTES - 1) & ~(GS_PAGE_BYTES - 1);
   G.clutFirstPage = texBase / GS_PAGE_BYTES;
   G.poolFirstPage = G.clutFirstPage + CLUT_PAGES;
   G.poolPages = MAX_VRAM_PAGES - G.poolFirstPage;

   {
      // Standard 4x4 ordered-dither matrix for the CT32 -> CT16 blit.
      static const int dm[4][4] = { {-4, 2, -3, 3}, {0, -2, 1, -1},
                                    {-3, 3, -4, 2}, {1, -1, 0, -2} };
      uint64_t dimx = 0, r[2];
      int i, j;
      for (i = 0; i < 4; ++i)
         for (j = 0; j < 4; ++j)
            dimx |= (uint64_t)(dm[i][j] & 7) << (i * 16 + j * 4);
      r[0] = dimx; r[1] = GS_REG_DIMX_ADDR;
      ad_regs(1, r);
   }
   build_gamma(1.0f);
   G.st.depthCompare = G.st.depthWrite = 1;
   G.st.wrap[0] = G.st.wrap[1] = 1;
   G.overlayEnabled = 1;
   G.lightmapAlphaTrick = atoi(trick) != 0;
   G.open = 1;
   RenderBackendTraceReset();
   RenderBackendTrace("gs: %dx%d mode=%s pool=%d pages (%d KB)", G.width, G.height,
                      mode, G.poolPages, G.poolPages * 8);
   return true;
}

void Ps2DarkRenderClose(void)
{
   if (!G.open) return;
   flush_queue();
   gsKit_deinit_global(G.gs);
   G.gs = NULL;
   G.open = 0;
}

void Ps2DarkRenderPresent(const void *pixels, int width, int height, int rowBytes,
                       int bitDepth, const uint8_t *palette)
{
   if (!G.open) return;
   if (!G.sceneActive) clear_rect(0, 0, G.logicalW, G.logicalH, 1, 0);
   draw_canvas(pixels, width, height, rowBytes, bitDepth, palette, G.sceneActive, 0, height);
   // Scene frames are presented once, by DarkRenderEndApplicationFrame.
   if (!G.sceneActive) present_frame();
}

void Ps2DarkRenderPresentRect(const void *pixels, int width, int height, int rowBytes,
   int bitDepth, const uint8_t *palette, int x0, int y0, int x1, int y1)
{
   (void)x0; (void)x1; (void)y0; (void)y1;
   // The CT32 draw buffer is redrawn every frame, so present everything.
   Ps2DarkRenderPresent(pixels, width, height, rowBytes, bitDepth, palette);
}

bool Ps2DarkRenderTakeResize(int *width, int *height)
{ (void)width; (void)height; return false; }
void Ps2DarkRenderBeginApplicationFrame(void) {}
void Ps2DarkRenderEndApplicationFrame(void)
{
   if (G.open && G.sceneActive) present_frame();
}
void Ps2DarkRenderPresentProgress(void) { if (G.open) present_frame(); }
bool Ps2DarkRenderHasDirectCanvas() { return false; }
void Ps2DarkRenderInvalidateCanvas() {}

bool Ps2DarkRenderPresentMovieFrame(const void *rgba, int width, int height, int rowBytes)
{
   // Interim path for decoded RGBA frames.  The shipping path is PSS on the
   // IPU (docs/ps2-port.md, B6), which never touches this function.
   sGsTex *t;
   int y, lines;
   if (!G.open || !rgba || width > 1024) return false;
   t = strip_texture(GS_PSM_CT32);
   clear_rect(0, 0, G.logicalW, G.logicalH, 1, 0);
   for (y = 0; y < height; y += STRIP_LINES) {
      int l;
      lines = height - y < STRIP_LINES ? height - y : STRIP_LINES;
      if (t->uploadBatch == G.batch) flush_queue();
      for (l = 0; l < lines; ++l) {
         const uint32_t *s = (const uint32_t *)((const uint8_t *)rgba + (y + l) * rowBytes);
         uint32_t *d = (uint32_t *)t->mem + l * width;
         int x;
         for (x = 0; x < width; ++x) d[x] = gamma_rgba(s[x] | 0xff000000u, 1);
      }
      t->w = width;
      t->h = lines;
      SyncDCache(t->mem, t->mem + t->bytes);
      t->dirty = 1;
      if (!make_resident(t, 0)) return false;
      draw_strip_sprite(t, y, lines, width,
                        0, y * G.height / height, G.width, (y + lines) * G.height / height, 0);
   }
   present_frame();
   return true;
}

// render_backend.h hook; the runtime-level progress call does the work.
void RenderBackendPresentProgress(void) { Ps2DarkRenderPresentProgress(); }

// legacy_driver.cpp lists GPUs for the video options screen.
int RenderBackendVulkanEnumeratePhysicalDevices(void) { return 1; }
const char *RenderBackendVulkanPhysicalDeviceName(int index)
{
   return index == 0 ? "PlayStation 2 Graphics Synthesizer" : "";
}

#endif // _EE || DARK_PLATFORM_PS2
