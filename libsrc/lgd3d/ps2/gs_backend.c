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
#include <ps2zone.h>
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

// newlib's memcmp compares byte by byte (~400 cycles for an sState); the
// batch checks run per polygon.
typedef uint32_t __attribute__((may_alias)) u32_alias;   // word access to structs
static inline int st_same(const sState *a, const sState *b)
{
   const u32_alias *x = (const u32_alias *)a, *y = (const u32_alias *)b;
   unsigned i, d = 0;
   for (i = 0; i < sizeof(sState) / 4; ++i) d |= x[i] ^ y[i];
   return !d;
}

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
   struct { const void *pixels; int width, height, rowBytes, depth; const uint8_t *palette; } pending;
   int displayDirect;
   int asyncBlit;              // blit started by the vblank interrupt (present_frame)
   int vblankHandler;
   uint8_t pageOwner[MAX_VRAM_PAGES];   // 1 = used
   int fbp, fbw;                        // draw target: FRAME page and width/64
   sGsTex *clutOwner[CLUT_PAGES * CLUTS_PER_PAGE];
   uint32_t clutOwnerKind;              // bit per slot: 1 = luma clut
   uint32_t batch;                      // increments at every queue flush
   sGsTex *lruHead, *lruTail;
   sGsTex *pendingFree;                 // destroyed while still referenced
   uint8_t gammaLut[256];
   uint8_t vertLut[256];       // gs_unit(gammaLut[i] / 255): vertex colour byte
   uint8_t alphaLut[256];      // gs_unit(i / 255): vertex alpha byte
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
   sGsTex *strip8[2], *strip16[2];
   int stripNext;
   const uint8_t *canvas; int canvasW, canvasH, canvasRow, canvasDepth;
   uint32_t canvasPal[256];
} G;
static uint32_t g_targetGen = 1;   // bumps when render targets (Ps2GsTarget*) go stale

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

// RGB565 canvas pixel -> gamma-corrected GS RGBA32 (alpha 0x80), built lazily.
static uint32_t g_lut565[65536] __attribute__((aligned(64)));
static int g_lut565Valid;
// Without gamma the RGB565 channels map to disjoint output bits, so one
// table per source byte (2 KB, fits the EE's 8 KB data cache) suffices:
// out = hi[c >> 8] | lo[c & 0xff].
static uint32_t g_lut565Hi[256] __attribute__((aligned(64)));
static uint32_t g_lut565Lo[256] __attribute__((aligned(64)));
static int g_lutLinear;

// Opaque 16-bit canvases (menus, loading screens) keep their converted CT32
// copy and the 16-bit source of the last frame: only rows that changed are
// converted again, and the strips upload straight from the CT32 copy.
static struct {
   uint32_t *conv;     // w * h CT32, 128-byte aligned (DMA source); written
                       // through UCAB only, so it is never in the D-cache
   uint64_t *hash;     // h * 2 row checksums of the last converted source
   int w, h, valid;
} g_canvasCache;
static int g_canvasCacheOff;

static void vs_sync(void);

// Called when the heap runs out (src/entry/ps2_alloc.c): the 1.2 MB canvas
// copy only speeds up animated menus, so it goes first. Canvases are then
// converted strip by strip without the cache.
void Ps2LowMemory(void)
{
   vs_sync();   // the cache rows can be DMA sources of the running stream
   if (g_canvasCache.conv || g_canvasCache.hash) {
      free(g_canvasCache.conv);
      free(g_canvasCache.hash);
      g_canvasCache.conv = NULL;
      g_canvasCache.hash = NULL;
      g_canvasCache.valid = 0;
      g_canvasCache.w = g_canvasCache.h = 0;
      printf("[gs] low memory: canvas cache released\n");
   }
   g_canvasCacheOff = 1;
}

static void build_gamma(float gamma)
{
   int i;
   G.gamma = gamma;
   g_lut565Valid = 0;
   g_canvasCache.valid = 0;
   for (i = 0; i < 256; ++i)
      G.gammaLut[i] = clamp_u8(powf(i / 255.0f, gamma) * 255.0f + 0.5f);
   for (i = 0; i < 256; ++i) {
      G.vertLut[i] = gs_unit(G.gammaLut[i] / 255.0f);
      G.alphaLut[i] = gs_unit(i / 255.0f);
   }
}

// ---------------------------------------------------------------------------
// GIF packet emission (into gsKit's current draw queue)

static void flush_queue(void);

// TEMP: [zone] gs:* accumulators, reported once a second by perf_report.
static uint32_t g_zFlush, g_zFlushN, g_zUp, g_zUpN, g_zVerts, g_zVertsN, g_zUpBytes;
static volatile uint32_t g_vbCalls, g_vbKicks, g_vbBusy;
static uint32_t g_blitWaited;   // cycles spent in wait_blit since the last present
static uint32_t g_dbgWorkMs, g_dbgFrames, g_dbgAsync;
static uint32_t g_dbgMaxMs, g_dbgHitches;   // TEMP: longest frame, frames over 50 ms
static inline uint32_t gs_cycles(void)
{
   uint32_t c;
   __asm__ volatile("mfc0 %0, $9" : "=r"(c));
   return c;
}

// The one-shot queue is 2 x 256 KB instead of gsKit's 2 x 1 MB default
// (the PS2 has 32 MB for everything). Run the queue early when a packet
// would not fit.
#define GS_QUEUE_BYTES (256 * 1024)
static void queue_reserve(int bytes)
{
   GSQUEUE *q = G.gs->CurQueue;
   if ((uint8_t *)q->pool_cur + bytes + 256 > (uint8_t *)q->pool_max[q->dbuf])
      flush_queue();
}

// ---------------------------------------------------------------------------
// VIF1 packet stream (ps2_vu1 1, the default)
//
// Instead of gsKit's GIF-channel queue, the backend builds one DMA chain for
// VIF1 (channel 1). GIF data (register writes, sprites, REGLIST draws) goes
// through VIF DIRECT (PATH2); texture uploads are REF tags whose data is a
// DIRECT payload; triangle batches from lgd3d are unpacked into VU1 memory
// and turned into GS packets by the VU1 microprogram (vu1_lgd3d.vsm), which
// kicks them to the GS over PATH1. VIF processes the chain in order, and a
// FLUSH before the first DIRECT after a VU batch keeps the register writes
// behind the VU's packets. The chain reuses gsKit's one-shot queue buffers.

#define VIF_NOP 0u
#define VIF_STCYCL(cl, wl) ((0x01u << 24) | ((uint32_t)(wl) << 8) | (uint32_t)(cl))
#define VIF_OFFSET(o) ((0x02u << 24) | (uint32_t)(o))
#define VIF_BASE(b) ((0x03u << 24) | (uint32_t)(b))
#define VIF_FLUSHE (0x10u << 24)
#define VIF_FLUSH (0x11u << 24)
#define VIF_MSCAL(a) ((0x14u << 24) | (uint32_t)(a))
#define VIF_MPG(n, a) ((0x4Au << 24) | (((uint32_t)(n) & 0xff) << 16) | (uint32_t)(a))
#define VIF_DIRECT(q) ((0x50u << 24) | ((uint32_t)(q) & 0xffff))
#define VIF_UNPACK_V4_32(num, addr, flg) \
   ((0x6Cu << 24) | (((uint32_t)(num) & 0xff) << 16) | ((flg) ? 0x8000u : 0u) | (uint32_t)(addr))
#define DMATAG_CNT(qwc) ((uint64_t)(qwc) | (1ull << 28))
#define DMATAG_REF(qwc, addr) \
   ((uint64_t)(qwc) | (3ull << 28) | ((uint64_t)((uint32_t)(addr) & 0x0FFFFFFFu) << 32))
#define DMATAG_END(qwc) ((uint64_t)(qwc) | (7ull << 28))
#define D1_CHCR ((volatile uint32_t *)0x10009000)
#define D1_MADR ((volatile uint32_t *)0x10009010)
#define D1_QWC  ((volatile uint32_t *)0x10009020)
#define D1_TADR ((volatile uint32_t *)0x10009030)
#define VIF1_STAT  ((volatile uint32_t *)0x10003C00)
#define VIF1_FBRST ((volatile uint32_t *)0x10003C10)
#define VIF1_ERR   ((volatile uint32_t *)0x10003C20)

// VU1 data memory layout (qwords), see vu1_lgd3d.vsm.
#define VU_BATCH 42                     // vertices per batch (14 triangles)
#define VU_STATE_QW 16                  // A+D state packet per pass, at most
#define VU_BUF_QW (5 + 2 * VU_STATE_QW + 4 * VU_BATCH)   // input buffer: 205
#define VU_BASE 8
#define VU_OFFSET VU_BUF_QW

extern uint32_t PS2Vu1Lgd3d_CodeStart[], PS2Vu1Lgd3d_CodeEnd[], PS2Vu1Lgd3d_Init[];
extern uint32_t PS2Vu1Lgd3d_Raw[];
extern uint32_t PS2Vu1Lgd3d_Fans[];
extern uint32_t PS2Vu1Lgd3d_Model[];
extern uint32_t PS2Vu1Lgd3d_World[];
extern uint32_t PS2Vu1Lgd3d_WorldS[];
#define VU_OUT_QW 286                   // each output buffer (vu1_lgd3d.vsm)

static struct {
   int on;
   uint32_t *buf[2], *end[2];
   int cur;
   uint32_t *p;          // write position, always qword aligned
   uint32_t *endp;       // end of the current buffer, same segment as p
   uint32_t *seg;        // open CNT tag
   uint32_t *direct;     // open DIRECT code
   uint32_t directQw;
   int vuBusy;           // VU batches since the last FLUSH
   int inflight;         // the other buffer's DMA was started without waiting
   float cSx, cSy;       // constants in VU memory (scale)
   int constValid;
   uint32_t batches, verts;   // TEMP statistics
   int rawAddr;          // MSCAL address of the raw-vertex entry
   int fansAddr;         // MSCAL address of the multi-fan entry
   int modelAddr;        // MSCAL address of the model entry
   int worldAddr;        // MSCAL address of the world entry
   int worldSAddr;       // MSCAL address of the baked-world entry
} V;

static void vu_fan_close(void);
static void vu_md_close(void);
static void vu_w_close(void);

// 1: vu_draw copies lgd3d vertices as they are and VU1 computes fog, q and
// the texture rebase (PS2Vu1Lgd3d_Raw); 0: the EE prepares them (entry 0).
int g_ps2VuRaw = 1;

static void flush_queue(void);

static inline void vs_close_direct(void)
{
   if (V.direct) { *V.direct = VIF_DIRECT(V.directQw); V.direct = NULL; }
}
static inline void vs_close_seg(void)
{
   vs_close_direct();
   if (V.seg) {
      *(uint64_t *)V.seg = DMATAG_CNT((uint32_t)(V.p - V.seg) / 4 - 1);
      V.seg = NULL;
   }
}
static inline void vs_open_seg(void)
{
   if (!V.seg) {
      V.seg = V.p;
      V.p[2] = VIF_NOP; V.p[3] = VIF_NOP;
      V.p += 4;
   }
}
static inline void vs_word4(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
   V.p[0] = a; V.p[1] = b; V.p[2] = c; V.p[3] = d; V.p += 4;
}
// Room for qw more qwords plus the segment/END overhead, else kick.
static void vu_fan_close_why(const char *why);
static inline void vs_ensure(int qw)
{
   vu_fan_close_why("fb:ensure");
   vu_fan_close();
   if (V.p + (qw + 8) * 4 > V.endp) flush_queue();
}

static void vs_write_consts(void)
{
   float *f;
   vs_close_direct();
   vs_open_seg();
   // The constants are read by every batch: wait for running ones.
   vs_word4(VIF_FLUSHE, VIF_STCYCL(1, 1), VIF_NOP, VIF_UNPACK_V4_32(3, 0, 0));
   f = (float *)V.p;
   f[0] = G.sx; f[1] = G.sy; f[2] = -16777215.0f; f[3] = 1.0f;
   f[4] = G.gs->OffsetX / 16.0f; f[5] = G.gs->OffsetY / 16.0f; f[6] = 16777215.0f; f[7] = 0.0f;
   f[8] = 1.0f; f[9] = 0.5f; f[10] = 255.5f; f[11] = 1.0f / 1073741824.0f;   // 2^-30
   V.p += 12;
   V.cSx = G.sx; V.cSy = G.sy; V.constValid = 1;
}

// The CPU writes the VIF chain through the uncached accelerated segment
// (0x30000000): stores are merged in the UCAB and never allocate D-cache
// lines (a cached store miss fills the 64-byte line from memory first, and
// every vertex writes a fresh line).  Nothing reads the chain back.  When the
// mode changes, the cache is written back and invalidated first, so no stale
// cached line of a buffer can be written over the uncached data later.
int g_ps2VifUcab = 1;   // !ucab 0 writes the chain through the cache
static int g_vifUcabCur = -1;

// Ps2GsDrawSprite's open packet (see there).
static struct {
   uint64_t *tag;          // the open packet's GIF tag (in the UCAB stream:
                           // written, never read back)
   uint32_t *end;          // V.p after its last sprite
   int n;                  // sprites in the packet (the tag's NLOOP)
   float kx, ky, ox, oy;   // screen -> 12.4 GS coordinates
   float tw, th;           // texture size in UV units (texels * 16)
   sGsTex *base;
   int fbp, fbw;
   float sx, sy;
   sState st;
} SP;

static void vs_begin_buffer(void)
{
   SP.tag = NULL;
   if (g_vifUcabCur != g_ps2VifUcab) {
      FlushCache(0);
      g_vifUcabCur = g_ps2VifUcab;
   }
   V.p = (uint32_t *)(((uint32_t)V.buf[V.cur] & 0x0FFFFFFFu) |
                      (g_vifUcabCur ? 0x30000000u : 0u));
   V.endp = (uint32_t *)(((uint32_t)V.end[V.cur] & 0x0FFFFFFFu) |
                         (g_vifUcabCur ? 0x30000000u : 0u));
   V.seg = V.direct = NULL;
   V.vuBusy = 0;
   vs_open_seg();
   vs_word4(VIF_STCYCL(1, 1), VIF_BASE(VU_BASE), VIF_OFFSET(VU_OFFSET), VIF_NOP);
   V.constValid = 0;
}

// GIF data of qw qwords (including the caller's own GIF tags).
static uint64_t *vif_gif(int qw)
{
   uint32_t *r;
   vu_fan_close_why("fb:gif");   // TEMP
   vs_ensure(qw + 2);
   if (!V.direct) {
      vs_open_seg();
      vs_word4(V.vuBusy ? VIF_FLUSH : VIF_NOP, VIF_NOP, VIF_NOP, 0);
      V.vuBusy = 0;
      V.direct = V.p - 1;
      V.directQw = 0;
   }
   r = V.p;
   V.p += qw * 4;
   V.directQw += qw;
   return (uint64_t *)r;
}

// TEMP experiment (!spinpause N): wait loops poll the DMA/VIF registers
// only every N loop iterations of a short delay, to see whether the polling
// itself slows other bus traffic (sound to the IOP).
int g_ps2SpinPause = 0;
static inline void spin_pause(void)
{
   int n = g_ps2SpinPause;
   while (n-- > 0) __asm__ volatile("nop; nop; nop; nop; nop; nop; nop; nop");
}
static inline void wait_gif_dma(void)
{
   while (*(volatile uint32_t *)0x1000A000 & 0x100) spin_pause();
}

static void vs_wait_idle(void)
{
   while (*D1_CHCR & 0x100) spin_pause();
   // The DMA ends when the VIF has the last codes; FLUSH there waits for
   // the VU and PATH1, so wait until the VIF is idle with an empty FIFO.
   while (*VIF1_STAT & 0x1F000003u) spin_pause();
}

static void free_pending(void);
static uint32_t g_zSync, g_zSyncN;   // TEMP: waits for an async stream

// Wait for a stream started by vs_kick(0) (present_frame): before the next
// kick and before the CPU changes memory that stream may still read
// (textures, CLUTs, canvas strips) or frees it.
static void vs_sync(void)
{
   uint32_t t0;
   if (!V.inflight) return;
   t0 = gs_cycles();
   vs_wait_idle();
   V.inflight = 0;
   g_zSync += gs_cycles() - t0; ++g_zSyncN;
   free_pending();
}

static void vs_kick(int wait)
{
   vu_fan_close_why("fb:kick");   // TEMP
   vu_fan_close();
   vs_sync();
   vs_close_seg();
   // END tag: its VIF codes wait for the last VU batch and its packet.
   *(uint64_t *)V.p = DMATAG_END(0);
   V.p[2] = VIF_NOP; V.p[3] = VIF_FLUSH;
   V.p += 4;
   FlushCache(0);
   __asm__ volatile("sync.l" ::: "memory");   // drain the UCAB
   *D1_QWC = 0;
   *D1_TADR = (uint32_t)V.buf[V.cur] & 0x0FFFFFFFu;
   *D1_CHCR = 0x145;     // from memory, chain mode, transfer tags' VIF codes, start
   if (wait) vs_wait_idle();
   else V.inflight = 1;
   V.cur ^= 1;
   vs_begin_buffer();
}

static void vs_send_image(const void *mem, int w, int h, uint32_t vram, int psm, int tbw)
{
   int qw = (gsKit_texture_size(w, h, psm) + 15) / 16;
   const uint8_t *src = (const uint8_t *)mem;
   vu_fan_close_why("fb:upload");   // TEMP
   uint64_t *g = vif_gif(5);
   g[0] = GIF_TAG_AD(4); g[1] = GIF_AD;
   g[2] = GS_SETREG_BITBLTBUF(0, 0, 0, vram / 256, tbw, psm); g[3] = GS_BITBLTBUF;
   g[4] = GS_SETREG_TRXPOS(0, 0, 0, 0, 0); g[5] = GS_TRXPOS;
   g[6] = GS_SETREG_TRXREG(w, h); g[7] = GS_TRXREG;
   g[8] = GS_SETREG_TRXDIR(0); g[9] = GS_TRXDIR;
   while (qw > 0) {
      int n = qw > 32767 ? 32767 : qw;
      g = vif_gif(1);
      g[0] = GIF_TAG(n, 1, 0, 0, GSKIT_GIF_FLG_IMAGE, 0); g[1] = 0;
      vs_close_seg();
      vs_ensure(2);
      // REF tag: the texture's own memory is the DIRECT payload.
      *(uint64_t *)V.p = DMATAG_REF(n, src);
      V.p[2] = VIF_NOP; V.p[3] = VIF_DIRECT(n);
      V.p += 4;
      src += n * 16;
      qw -= n;
   }
   g = vif_gif(2);
   g[0] = GIF_TAG_AD(1); g[1] = GIF_AD;
   g[2] = 0; g[3] = GS_TEXFLUSH;
}

static void vs_init(void)
{
   const int codeDw = (int)(PS2Vu1Lgd3d_CodeEnd - PS2Vu1Lgd3d_CodeStart) / 2;
   const int initAddr = (int)(PS2Vu1Lgd3d_Init - PS2Vu1Lgd3d_CodeStart) / 2;
   int at;
   GSQUEUE *q = G.gs->Os_Queue;
   int i;
   V.buf[0] = (uint32_t *)((uint32_t)q->pool[0] & 0x0FFFFFFFu);
   V.buf[1] = (uint32_t *)((uint32_t)q->pool[1] & 0x0FFFFFFFu);
   V.end[0] = (uint32_t *)((uint32_t)q->pool_max[0] & 0x0FFFFFFFu);
   V.end[1] = (uint32_t *)((uint32_t)q->pool_max[1] & 0x0FFFFFFFu);
   V.rawAddr = (int)(PS2Vu1Lgd3d_Raw - PS2Vu1Lgd3d_CodeStart) / 2;
   V.fansAddr = (int)(PS2Vu1Lgd3d_Fans - PS2Vu1Lgd3d_CodeStart) / 2;
   V.modelAddr = (int)(PS2Vu1Lgd3d_Model - PS2Vu1Lgd3d_CodeStart) / 2;
   V.worldAddr = (int)(PS2Vu1Lgd3d_World - PS2Vu1Lgd3d_CodeStart) / 2;
   V.worldSAddr = (int)(PS2Vu1Lgd3d_WorldS - PS2Vu1Lgd3d_CodeStart) / 2;
   printf("[vu1] pools %p-%p %p-%p code %d dwords init @%d raw @%d\n", q->pool[0], q->pool_max[0],
          q->pool[1], q->pool_max[1], codeDw, initAddr, V.rawAddr);
   *VIF1_FBRST = 1;      // reset VIF1
   *VIF1_ERR = 0;
   V.cur = 0;
   V.on = 1;
   vs_begin_buffer();
   // Upload the microprogram; one MPG takes at most 256 instructions.
   for (at = 0; at < codeDw; at += 128) {
      const int k = codeDw - at > 128 ? 128 : codeDw - at;
      while (((uint32_t)V.p & 15) != 12) *V.p++ = VIF_NOP;   // MPG data on a dword boundary
      *V.p++ = VIF_MPG(k, at);
      for (i = 0; i < k * 2; ++i) *V.p++ = PS2Vu1Lgd3d_CodeStart[at * 2 + i];
   }
   while ((uint32_t)V.p & 15) *V.p++ = VIF_NOP;
   vs_word4(VIF_NOP, VIF_NOP, VIF_NOP, VIF_MSCAL(initAddr));
   V.vuBusy = 1;
   vs_kick(1);
}

// Allocation of GIF data for the emitters below: VIF DIRECT or gsKit queue.
static uint64_t *gs_alloc_qw(int qw)
{
   if (V.on) return vif_gif(qw);
   queue_reserve(qw * 16 + 16);
   return gsKit_heap_alloc(G.gs, qw - 1, (qw - 1) * 16, GIF_AD);
}
#define gs_heap_alloc(qsize, bsize, type) gs_alloc_qw((qsize) + 1)

static void send_image(const void *mem, int w, int h, uint32_t vram, int psm, int tbw, int clut)
{
   if (V.on) { vs_send_image(mem, w, h, vram, psm, tbw); return; }
   queue_reserve(4096);
   gsKit_texture_send_inline(G.gs, (u32 *)mem, w, h, vram, psm, tbw, clut);
}

static void ad_regs(int count, const uint64_t *pairs)   // pairs: value, reg
{
   int i;
   uint64_t *p = gs_heap_alloc(count, count * 16, GIF_AD);
   *p++ = GIF_TAG_AD(count);
   *p++ = GIF_AD;
   for (i = 0; i < count * 2; ++i)
      *p++ = pairs[i];
}

// The GIF only outputs a tag's PRIM field (PRE=1) in PACKED mode; REGLIST
// packets ignore it and draw with whatever PRIM was last written (usually
// nothing visible). Every REGLIST draw sets PRIM through A+D first.
static void set_prim(uint64_t prim)
{
   uint64_t r[2] = { prim, GS_PRIM };
   ad_regs(1, r);
}

unsigned Ps2GsBatch(void) { return (unsigned)G.batch; }
extern volatile const char *g_ps2Where;

static void wait_blit(void);

static void flush_queue(void)
{
   uint32_t zt0 = gs_cycles();
   wait_blit();                // the frame's blit reads the CT32 buffer
   g_ps2Where = "gif";
   if (V.on) {
      vs_kick(1);              // waits until VIF1 and the VU are done
   } else {
      FlushCache(0);           // EE texture copies are DMA REF sources
      gsKit_queue_exec(G.gs);
      // gsKit_queue_exec only starts the GIF DMA. Strip and texture uploads
      // are REF tags into EE buffers that get rewritten right after a flush,
      // so wait until the DMA has read them (otherwise the first canvas
      // strip showed rows of a later strip).
      wait_gif_dma();
   }
   g_zFlush += gs_cycles() - zt0; ++g_zFlushN;
   ++G.batch;
   g_ps2Where = "game";
   ++G.statFlushes;
   free_pending();
}

// Free textures that were destroyed while still queued.
static void free_pending(void)
{
   while (G.pendingFree) {
      sGsTex *t = G.pendingFree;
      G.pendingFree = t->next;
      free(t->mem); free(t->rawPal); free(t->clut); free(t->lumaClut);
      free(t);
   }
}

// End of a 3D frame (present_frame): start the stream and return; the GS
// and VU1 finish the frame while the game computes the next one.
static void flush_queue_async(void)
{
   uint32_t zt0 = gs_cycles();
   if (!V.on) { flush_queue(); return; }
   wait_blit();
   vs_kick(0);
   g_zFlush += gs_cycles() - zt0; ++g_zFlushN;
   ++G.batch;
   ++G.statFlushes;
   // pendingFree is released by vs_sync once the stream is done.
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
   // 16x16 CT32 block; TEXFLUSH is appended.
   send_image(src, 16, 16, clut_addr(*slot), GS_PSM_CT32, 1, GS_CLUT_PALLETE);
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
      uint32_t zt0 = gs_cycles();
      send_image(t->mem, t->w, t->h, (u32)t->vramPage * GS_PAGE_BYTES, t->psm, t->tbw,
                 GS_CLUT_TEXTURE);
      g_zUp += gs_cycles() - zt0; ++g_zUpN; g_zUpBytes += t->bytes;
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
   vs_sync();   // the CLUTs are DMA sources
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

// Set by the texture loader for lightmaps (src/portal/porthw.c makes them
// 32-bit with RGB_LIGHTING). Lightmaps are only ever applied through their
// luminance (lumaClut), so one with more than 256 colours is stored as a grey
// T8 of its luminance instead of CT32, which the lightmap passes can't use.
int g_ps2TexLumaFallback;

static int luma_texture(const uint8_t *rgba, int w, int h, int rowBytes,
                        uint8_t *idx, uint32_t *pal)
{
   int x, y;
   for (y = 0; y < h; ++y) {
      const uint8_t *s = rgba + y * rowBytes;
      for (x = 0; x < w; ++x, s += 4)
         idx[y * w + x] = (uint8_t)((s[0] * 77 + s[1] * 150 + s[2] * 29) >> 8);
   }
   for (x = 0; x < 256; ++x)
      pal[x] = 0xff000000u | (x << 16) | (x << 8) | x;
   return 1;
}

static int finish_fill(sGsTex *t);

// T8 straight from 8-bit indices and a 256-entry RGBA palette (bytes r, g, b,
// a): the converter no longer builds a w * h * 4 RGBA image that palettize()
// would only turn back into indices (256 KB for a 256x256 texture, which a
// fragmented heap could not provide).  Each source texel is repeated
// (1 << sw) x (1 << sh) times, as the RGBA converter does.
static int fill_texture_t8(sGsTex *t, const uint8_t *src, int srcW, int srcH,
                           int srcRow, int sw, int sh, const uint32_t *pal)
{
   const int repX = 1 << sw, repY = 1 << sh;
   uint8_t *idx;
   int x, y, r, grey = 1;
   if ((srcW << sw) != t->w || (srcH << sh) != t->h) return 0;
   vs_sync();   // t->mem and the CLUTs are DMA sources
   if (!t->rawPal && !(t->rawPal = (uint32_t *)malloc(1024))) return 0;
   if (!t->clut && !(t->clut = (uint32_t *)aligned_alloc128(1024))) return 0;
   idx = aligned_alloc128(t->w * t->h);
   if (!idx) return 0;
   for (y = 0; y < srcH; ++y) {
      const uint8_t *s = src + y * srcRow;
      uint8_t *d = idx + (y << sh) * t->w;
      if (repX == 1)
         memcpy(d, s, srcW);
      else
         for (x = 0; x < srcW; ++x)
            for (r = 0; r < repX; ++r) d[(x << sw) + r] = s[x];
      for (r = 1; r < repY; ++r) memcpy(d + r * t->w, d, t->w);
   }
   for (x = 0; x < 256 && grey; ++x) {
      const uint32_t c = pal[x];
      grey = (c & 0xff) == ((c >> 8) & 0xff) && (c & 0xff) == ((c >> 16) & 0xff) &&
             (c >> 24) == 0xff;
   }
   free(t->mem);
   t->mem = idx;
   t->psm = GS_PSM_T8;
   t->grey = grey;            // statistics only
   memcpy(t->rawPal, pal, 1024);
   build_cluts(t);
   t->bytes = (t->w * t->h + 15) & ~15;
   return finish_fill(t);
}

static int fill_texture(sGsTex *t, const void *rgba, int rowBytes)
{
   vs_sync();   // t->mem is a DMA source
   uint8_t *idx = aligned_alloc128(t->w * t->h);
   uint32_t pal[256];
   int grey;
   if (!idx) return 0;
   if (palettize((const uint8_t *)rgba, t->w, t->h, rowBytes, idx, pal, &grey) ||
       (g_ps2TexLumaFallback &&
        (grey = luma_texture((const uint8_t *)rgba, t->w, t->h, rowBytes, idx, pal)))) {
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
   return finish_fill(t);
}

// Buffer width, VRAM pages and DMA readiness after the pixels changed.
static int finish_fill(sGsTex *t)
{
   // PSMT8 needs an even buffer width; CT32 any.
   t->tbw = (t->w + 63) / 64;
   if (t->psm == GS_PSM_T8 && (t->tbw & 1)) ++t->tbw;
   t->pages = (gsKit_texture_size(t->tbw * 64, 1 << t->th, t->psm) +
               GS_PAGE_BYTES - 1) / GS_PAGE_BYTES;
   SyncDCache(t->mem, t->mem + t->bytes);
   t->dirty = 1;
   g_ps2TexLumaFallback = 0;     // the hint covers one texture only
   return 1;
}

// ---------------------------------------------------------------------------
// Draw-state emission

// GS state of a draw as A+D pairs (value, register); returns the pair count.
static int state_regs(uint64_t *r, int pass, sGsTex *tex, int luma, int tfx, int level)
{
   int n = 0;
   int zmsk = !G.st.depthWrite;
   int ztst = G.st.depthCompare ? ZTST_GEQUAL : ZTST_ALWAYS;
   uint32_t fbmsk = 0;
   uint64_t alpha = GS_SETREG_ALPHA(0, 1, 0, 1, 0);   // Cs*As + Cd*(1-As)

   if (pass == 'A') {             // lightmap -> destination alpha only
      fbmsk = 0x00FFFFFFu;
      // A VU1 batch runs pass A for all its fans, then pass B.  With the z
      // test (deferred world polygons from many cells in one batch) pass A
      // writes z too, so a hidden fan's pass A cannot replace the alpha of
      // a nearer fan of the same batch before that fan's pass B reads it.
      zmsk = !(G.st.depthCompare && G.st.depthWrite);
      ztst = ZTST_GEQUAL;
   } else if (pass == 'B') {      // base * destination alpha
      alpha = GS_SETREG_ALPHA(0, 2, 1, 2, 0);
   } else switch (G.st.blend) {
      case kRenderBackendBlendAdd:      alpha = GS_SETREG_ALPHA(0, 2, 0, 1, 0); break;
      case kRenderBackendBlendMultiply: alpha = GS_SETREG_ALPHA(1, 2, 0, 2, 0); break;
      default: break;
   }

   r[n++] = GS_SETREG_FRAME_1(G.fbp, G.fbw, GS_PSM_CT32, fbmsk);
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
   return n / 2;
}

static void emit_state(int pass, sGsTex *tex, int luma, int tfx, int level)
{
   uint64_t r[16];
   ad_regs(state_regs(r, pass, tex, luma, tfx, level), r);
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
   // Repeating textures on big surfaces (floors, columns) have texture
   // coordinates far from 0. The GS turns S/Q into a fixed-point texel
   // address with limited range and precision, so large coordinates make the
   // texture swim. Shift each triangle by the integer part of its smallest
   // u and v; with REPEAT wrapping this samples the same texels.
   const int rebase = textured && step == 3 && G.st.wrap[useUv1 ? 1 : 0];
   float du = 0.0f, dv = 0.0f;
   // Hoisted out of the vertex loop: the packet stores through uint64_t
   // pointers, so the compiler would reload G's fields for every vertex.
   const float sx16 = G.sx * 16.0f, sy16 = G.sy * 16.0f;
   const float offx = (float)G.gs->OffsetX, offy = (float)G.gs->OffsetY;
   const uint8_t *vlut = G.vertLut;
   // Most draws use one colour for all vertices (world polygons are white):
   // convert a colour only when it differs from the previous vertex's.
   float pr = -1.0f, pg = -1.0f, pb = -1.0f, pa = -1.0f;
   uint32_t col = 0;
   count -= count % step;
   uint32_t zt0 = gs_cycles();

   while (done < count) {
      int n = count - done, words, qw, i;
      uint64_t *p;
      const sRenderBackendVertex *s;
      if (n > VERTS_PER_PACKET) n = VERTS_PER_PACKET;
      words = n * 3;
      qw = (words + 1) / 2;
      set_prim(primReg);
      p = gs_heap_alloc(qw, qw * 16, GIF_AD);
      *p++ = GIF_TAG(n, 1, 1, primReg, GSKIT_GIF_FLG_REGLIST, 3);
      *p++ = regs;
      s = &v[done];
      for (i = 0; i < n; ++i, ++s) {
         float q = s->rhw > 0.0f ? s->rhw : 1.0f;
         float u = useUv1 ? s->u1 : s->u0, vv = useUv1 ? s->v1 : s->v0;
         // Packets hold whole triangles (VERTS_PER_PACKET % 3 == 0), so a
         // triangle starts every third vertex of a packet.
         if (rebase && i % 3 == 0) {
            float mu = u, mv = vv;
            int k;
            for (k = 1; k < 3; ++k) {
               float tu = useUv1 ? s[k].u1 : s[k].u0, tv = useUv1 ? s[k].v1 : s[k].v0;
               if (tu < mu) mu = tu;
               if (tv < mv) mv = tv;
            }
            du = (float)(int)mu; if (du > mu) du -= 1.0f;   // floor
            dv = (float)(int)mv; if (dv > mv) dv -= 1.0f;
         }
         if (rebase) { u -= du; vv -= dv; }
         if (s->r != pr || s->g != pg || s->b != pb || s->a != pa) {
            pr = s->r; pg = s->g; pb = s->b; pa = s->a;
            col = vlut[clamp_u8(pr * 255.0f)] | (vlut[clamp_u8(pg * 255.0f)] << 8) |
                  (vlut[clamp_u8(pb * 255.0f)] << 16) | ((uint32_t)gs_unit(pa) << 24);
         }
         union { float f; uint32_t u; } qf, sf, tf;
         uint32_t x = (uint32_t)(s->x * sx16 + offx);
         uint32_t y = (uint32_t)(s->y * sy16 + offy);
         float zf = s->z < 0.0f ? 0.0f : (s->z > 1.0f ? 1.0f : s->z);
         uint32_t z = (uint32_t)((1.0f - zf) * 16777215.0f);   // GEQUAL depth
         uint8_t fogv = clamp_u8(s->fog * 255.0f + 0.5f);
         qf.f = q; sf.f = u * q; tf.f = vv * q;
         *p++ = (uint64_t)col | ((uint64_t)qf.u << 32);          // RGBAQ
         *p++ = GS_SETREG_STQ(sf.u, tf.u);
         *p++ = GS_SETREG_XYZF(x & 0xffff, y & 0xffff, z, fogv);
      }
      if (words & 1) *p++ = 0;   // REGLIST padding, discarded by the GIF
      done += n;
   }
   g_zVerts += gs_cycles() - zt0; g_zVertsN += count;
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
   ++g_targetGen;   // cached render targets hold gamma-corrected colours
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

static const uint32_t g_clearRGB = 0;   // clear colour, 0xBBGGRR
static int g_fillAlpha = 0x80;          // 0 while clearing a render target

static void fill_rect(int x0, int y0, int x1, int y1, int color, int depth, uint32_t rgb);
static void clear_rect(int x0, int y0, int x1, int y1, int color, int depth)
{
   fill_rect(x0, y0, x1, y1, color, depth, g_clearRGB);
}

static void fill_rect(int x0, int y0, int x1, int y1, int color, int depth, uint32_t rgb)
{
   // Untextured sprite; Z = 0 is "farthest" in GEQUAL.
   uint64_t r[8];
   uint64_t *p;
   r[0] = GS_SETREG_FRAME_1(G.fbp, G.fbw, GS_PSM_CT32, color ? 0 : 0xFFFFFFFFu);
   r[1] = GS_FRAME_1;
   r[2] = GS_SETREG_ZBUF_1(G.gs->ZBuffer / 8192, G.gs->PSMZ, !depth);
   r[3] = GS_ZBUF_1;
   r[4] = GS_SETREG_TEST_1(0, 0, 0, 0, 0, 0, 1, ZTST_ALWAYS);
   r[5] = GS_TEST_1;
   ad_regs(3, r);
   // gsKit_heap_alloc sizes exclude the GIF tag qword it reserves itself:
   // 3 regs + padding = 2 qwords. A larger size leaves stale qwords in the
   // packet that the GIF parses as tags and can stall on.
   set_prim(GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 0, 0, 0, 0, 0, 0, 0));
   p = gs_heap_alloc(2, 32, GIF_AD);
   *p++ = GIF_TAG(1, 1, 1, GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 0, 0, 0, 0, 0, 0, 0),
                  GSKIT_GIF_FLG_REGLIST, 3);
   *p++ = GS_RGBAQ | ((uint64_t)GS_XYZ2 << 4) | ((uint64_t)GS_XYZ2 << 8) |
          ((uint64_t)GIF_NOP << 12);
   *p++ = GS_SETREG_RGBAQ(rgb & 0xff, (rgb >> 8) & 0xff, (rgb >> 16) & 0xff, g_fillAlpha, 0x3f800000);
   *p++ = GS_SETREG_XYZ((uint32_t)(x0 * G.sx * 16.0f + G.gs->OffsetX),
                        (uint32_t)(y0 * G.sy * 16.0f + G.gs->OffsetY), 0);
   *p++ = GS_SETREG_XYZ((uint32_t)(x1 * G.sx * 16.0f + G.gs->OffsetX),
                        (uint32_t)(y1 * G.sy * 16.0f + G.gs->OffsetY), 0);
   *p++ = 0;
}

static unsigned g_sceneFrame = ~0u;   // present count when a 3D scene began
static unsigned g_frameNo;   // presents so far

int RenderBackendBeginScene(void)
{
   if (!G.open) return 0;
   if (!G.preserve) clear_rect(0, 0, G.logicalW, G.logicalH, 1, 1);
   G.sceneActive = 1;
   g_sceneFrame = g_frameNo;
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
// TEMP: the draw state as bits for the [sky] line (ptdrawhw.c): 0-3 blend
// mode, 4 alpha test, 5 z test, 6 z write, 7 fog, 8 repeating texture,
// 9 not the frame's draw buffer.
unsigned Ps2GsStateBits(void)
{
   return ((unsigned)G.st.blend & 15u) | (unsigned)(G.st.alphaTest != 0) << 4 |
          (unsigned)(G.st.depthCompare != 0) << 5 | (unsigned)(G.st.depthWrite != 0) << 6 |
          (unsigned)(G.st.fog != 0) << 7 | (unsigned)(G.st.wrap[0] != 0) << 8 |
          (unsigned)(G.fbp != (int)(G.gs->ScreenBuffer[0] / 8192)) << 9;
}
void RenderBackendSetBlend(int blendMode) { G.st.blend = blendMode; }
void RenderBackendSetAlphaTest(int enabled) { G.st.alphaTest = enabled; }
void RenderBackendSetSampler(int level, int wrap, int smooth)
{
   if (level < 0 || level > 1) return;
   G.st.wrap[level] = wrap; G.st.smooth[level] = smooth;
}

// For lgd3d_set_texture_wrapping: TRUE when the sampler already has this
// state (other callers set it directly, so lgd3d's own copy is not enough).
int Ps2GsSamplerIs(int level, int wrap, int smooth)
{
   return level >= 0 && level <= 1 && G.st.wrap[level] == wrap &&
          G.st.smooth[level] == smooth;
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

void *RenderBackendCreateTextureT8(int width, int height, const uint8_t *src,
                                   int srcW, int srcH, int srcRow, int sw, int sh,
                                   const uint32_t *pal)
{
   sGsTex *t;
   if (width <= 0 || height <= 0 || width > 1024 || height > 1024 || !src || !pal)
      return NULL;
   t = (sGsTex *)calloc(1, sizeof(*t));
   if (!t) return NULL;
   t->w = width; t->h = height;
   t->tw = ilog2_ceil(width); t->th = ilog2_ceil(height);
   t->vramPage = t->clutSlot = t->lumaSlot = -1;
   t->lastBatch = t->uploadBatch = ~0u;
   if (!fill_texture_t8(t, src, srcW, srcH, srcRow, sw, sh, pal)) {
      free(t->mem); free(t->rawPal); free(t->clut);
      free(t);
      return NULL;
   }
   lru_touch(t);
   return t;
}

int RenderBackendUpdateTextureT8(void *texture, int width, int height,
                                 const uint8_t *src, int srcW, int srcH,
                                 int srcRow, int sw, int sh, const uint32_t *pal)
{
   sGsTex *t = (sGsTex *)texture;
   int oldPages;
   if (!t || width != t->w || height != t->h || !src || !pal) return 0;
   if (t->uploadBatch == G.batch || t->lastBatch == G.batch) flush_queue();
   oldPages = t->pages;
   if (!fill_texture_t8(t, src, srcW, srcH, srcRow, sw, sh, pal)) return 0;
   if (t->pages != oldPages) release_vram(t);
   return 1;
}

// EE memory held by a texture (pixels and palettes), as the [tex] line counts.
unsigned RenderBackendTextureBytes(const void *texture)
{
   const sGsTex *t = (const sGsTex *)texture;
   if (!t) return 0;
   return t->w * t->h * (t->psm == GS_PSM_T8 ? 1 : 4) + (t->rawPal ? 1024 : 0) +
          (t->clut ? 1024 : 0) + (t->lumaClut ? 1024 : 0);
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

// Runs the GS queue if textures destroyed while queued are waiting to be
// freed. Returns 1 if that released memory.
int RenderBackendReclaim(void)
{
   if (!G.pendingFree) return 0;
   flush_queue();
   return 1;
}

void RenderBackendDestroyTexture(void *texture)
{
   sGsTex *t = (sGsTex *)texture;
   int i;
   if (!t) return;
   vs_sync();   // the running stream may still read its memory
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

static int draw_impl(int primitive, const sRenderBackendVertex *vertices,
                     int vertexCount, int useSecondTexture);
static uint32_t g_drawCycles, g_drawCalls;   // TEMP: [zone] gs:draw

int RenderBackendDraw(int primitive, const sRenderBackendVertex *vertices,
                      int vertexCount, int useSecondTexture)
{
   uint32_t t0, t1;
   int r;
   __asm__ volatile("mfc0 %0, $9" : "=r"(t0));
   r = draw_impl(primitive, vertices, vertexCount, useSecondTexture);
   __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
   g_drawCycles += t1 - t0;
   ++g_drawCalls;
   return r;
}

static int draw_impl(int primitive, const sRenderBackendVertex *vertices,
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

// ---------------------------------------------------------------------------
// lgd3d triangles through VU1 (legacy_primitives.c, PS2 only).
//
// Takes lgd3d's own vertices (screen x/y, z, rhw, ARGB colour, fog in the
// specular alpha, u/v) and an optional index list, and writes them once into
// the VIF1 stream; VU1 does the GS conversion. Replaces, for single-texture
// draws, ModernConvertVertex + RenderBackendDraw + emit_vertices. Returns 0
// when the VU1 path is off (the caller then takes the old path).

typedef struct { float sx, sy, sz, rhw; uint32_t color, specular; float tu, tv; } sPs2LVert;
typedef char sPs2LVertSize[sizeof(sPs2LVert) == 32 ? 1 : -1];

// One pass of a VU draw: its GS state (A+D pairs), PRIM, which texture
// coordinates (byte offset in the vertex) and whether to rebase them.
typedef struct {
   uint64_t regs[16];
   int nregs;
   uint64_t prim;
   int uvOff, rebase;
} sVuPass;

static void vu_pass(sVuPass *ps, int pass, sGsTex *tex, int luma, int tfx, int level,
                    int uvOff, int textured, int abe, int fog)
{
   ps->nregs = state_regs(ps->regs, pass, tex, luma, tfx, level);
   ps->prim = GS_SETREG_PRIM(GS_PRIM_PRIM_TRIANGLE, 1, textured, fog, abe, 0, 0, 0, 0);
   ps->uvOff = uvOff;
   ps->rebase = textured && G.st.wrap[level];
}

static inline uint32_t *vu_copy_block(uint32_t *w, const sVuPass *ps)
{
   uint64_t *q = (uint64_t *)w;
   int k;
   if (!ps->nregs) return w;
   *q++ = GIF_TAG(ps->nregs, 0, 0, 0, GSKIT_GIF_FLG_PACKED, 1);
   *q++ = GIF_AD;
   for (k = 0; k < ps->nregs * 2; ++k) *q++ = ps->regs[k];
   return (uint32_t *)q;
}

static inline uint32_t *vu_tag(uint32_t *w, const sVuPass *ps, int n, int eop, int fan)
{
   uint64_t *q = (uint64_t *)w;
   const uint64_t prim = fan ? (ps->prim & ~(uint64_t)7) | GS_PRIM_PRIM_TRIFAN : ps->prim;
   q[0] = GIF_TAG(n, eop, 1, prim, GSKIT_GIF_FLG_PACKED, 3);
   q[1] = ((uint64_t)GS_ST) | ((uint64_t)GS_RGBAQ << 4) | ((uint64_t)GS_XYZF2 << 8);
   return w + 4;
}

#define VU_VERT(i) ((const sPs2LVert *)(vb + stride * (idx ? idx[done + (i)] : done + (i))))

// Triangle list (count vertices, through idx if given) in one or two passes.
// fan: the count vertices are one triangle fan (count <= VU_BATCH); the GS
// draws it as PRIM TRIFAN, so each polygon vertex is prepared once instead of
// once per triangle, and repeating textures are rebased per polygon.
static void vu_draw(const uint8_t *vb, int stride, const unsigned short *idx, int count,
                    const sVuPass *p1, const sVuPass *p2, int fogLinear, float fogDist,
                    int fan)
{
   const uint8_t *vlut = G.vertLut, *alut = G.alphaLut;
   const float invDist = fogLinear && fogDist > 0.0f ? 1.0f / fogDist : 0.0f;
   const int fog = G.st.fog;
   const int npass = p2 ? 2 : 1;
   const int c1 = p1->nregs ? p1->nregs + 1 : 0, c2 = p2 && p2->nregs ? p2->nregs + 1 : 0;
   uint32_t prevColor = 0, cr = 0, cg = 0, cb = 0, ca = 0;
   uint32_t vt[16] __attribute__((aligned(16)));
   int havePrev = 0, done = 0;
   const int raw = g_ps2VuRaw;
   uint32_t prevSpec = 0;
   int haveSpec = 0;

   vu_fan_close_why("fb:vudraw");   // TEMP
   if (!V.constValid || V.cSx != G.sx || V.cSy != G.sy) {
      vs_ensure(4);
      vs_write_consts();
   }
   if (!fan) count -= count % 3;
   while (done < count) {
      int n = count - done, i, size;
      uint32_t *w;
      float du1 = 0.0f, dv1 = 0.0f, du2 = 0.0f, dv2 = 0.0f;
      PS2_ZONE_BEGIN(zv);   // TEMP
      if (n > VU_BATCH) n = VU_BATCH;
      size = 5 + c1 + c2 + 4 * n;
      vs_ensure(size + 2);
      vs_close_direct();
      vs_open_seg();
      vs_word4(VIF_NOP, VIF_NOP, VIF_NOP, VIF_UNPACK_V4_32(size, 0, 1));
      w = V.p;
      w[0] = (uint32_t)c1; w[1] = (uint32_t)npass; w[2] = (uint32_t)n; w[3] = (uint32_t)c2;
      w = vu_copy_block(w + 4, p1);
      w = vu_tag(w, p1, n, npass == 1, fan);
      if (p2) {
         w = vu_copy_block(w, p2);
         w = vu_tag(w, p2, n, 1, fan);
      } else {
         // keep the layout: header counts 3 fixed qwords (header, 2 tags)
         w[0] = w[1] = w[2] = w[3] = 0;
         w += 4;
      }
      {
         // Raw entry: (invDist, fogOn, rebase1, rebase2), (group, 0, 0, 0).
         float *h = (float *)w;
         h[0] = invDist; h[1] = fog ? 1.0f : 0.0f;
         h[2] = p1->rebase ? 1.0f : 0.0f; h[3] = p2 && p2->rebase ? 1.0f : 0.0f;
         w[4] = (uint32_t)(fan ? n : 3); w[5] = w[6] = w[7] = 0;
         w += 8;
      }
      PS2_ZONE_LAP(zv, "gs:vuhdr");
      PS2_ZONE_COUNT("gs:vuvtx", n);
      if (raw) {
         const int uvOff1 = p1->uvOff, uvOff2 = p2 ? p2->uvOff : p1->uvOff;
         for (i = 0; i < n; ++i, w += 16) {
            const sPs2LVert *s = VU_VERT(i);
            const uint32_t *sw = (const uint32_t *)s;
            const uint32_t *a = (const uint32_t *)((const uint8_t *)s + uvOff1);
            const uint32_t *b = (const uint32_t *)((const uint8_t *)s + uvOff2);
            vt[0] = sw[0]; vt[1] = sw[1]; vt[2] = sw[2]; vt[3] = sw[3];
            vt[4] = a[0]; vt[5] = a[1]; vt[6] = b[0]; vt[7] = b[1];
            if (!havePrev || s->color != prevColor) {
               const uint32_t c = s->color;
               prevColor = c; havePrev = 1;
               vt[8] = vlut[(c >> 16) & 255]; vt[9] = vlut[(c >> 8) & 255];
               vt[10] = vlut[c & 255]; vt[11] = alut[c >> 24];
            }
            if (!haveSpec || s->specular != prevSpec) {
               prevSpec = s->specular; haveSpec = 1;
               ((float *)vt)[12] = (float)(prevSpec >> 24);
            }
            {
               uint64_t r0, r1, r2, r3;
               __asm__ volatile(
                  "lq %0, 0(%4)\n lq %1, 16(%4)\n lq %2, 32(%4)\n lq %3, 48(%4)\n"
                  "sq %0, 0(%5)\n sq %1, 16(%5)\n sq %2, 32(%5)\n sq %3, 48(%5)\n"
                  : "=&r"(r0), "=&r"(r1), "=&r"(r2), "=&r"(r3)
                  : "r"(vt), "r"(w) : "memory");
            }
         }
      } else
      for (i = 0; i < n; ++i, w += 16) {
         const sPs2LVert *s = VU_VERT(i);
         float *f = (float *)vt;
         const float q = s->rhw > 0.0f ? s->rhw : 1.0f;
         const float *uv1 = (const float *)((const uint8_t *)s + p1->uvOff);
         float fg = 0.0f;
         if ((fan ? i == 0 : i % 3 == 0) && (p1->rebase || (p2 && p2->rebase))) {
            const int m = fan ? n : 3;
            int k;
            for (k = 0; k < npass; ++k) {
               const sVuPass *ps = k ? p2 : p1;
               float mu, mv, du, dv;
               int e;
               if (!ps->rebase) continue;
               mu = mv = 1e30f;
               for (e = 0; e < m; ++e) {
                  const float *a = (const float *)((const uint8_t *)VU_VERT(i + e) + ps->uvOff);
                  if (a[0] < mu) mu = a[0];
                  if (a[1] < mv) mv = a[1];
               }
               du = (float)(int)mu; if (du > mu) du -= 1.0f;   // floor
               dv = (float)(int)mv; if (dv > mv) dv -= 1.0f;
               if (k) { du2 = du; dv2 = dv; } else { du1 = du; dv1 = dv; }
            }
         }
         if (fog) {
            fg = (float)(s->specular >> 24);
            if (invDist > 0.0f) {
               // ModernConvertVertex's linear table fog.
               float vis = 1.0f - (s->rhw > 0.0f ? (1.0f / s->rhw) * invDist : 1.0f);
               if (vis < 0.0f) vis = 0.0f; else if (vis > 1.0f) vis = 1.0f;
               fg *= vis;
            }
            fg += 0.5f;
            if (fg > 255.5f) fg = 255.5f;
         }
         if (!havePrev || s->color != prevColor) {
            const uint32_t c = s->color;
            prevColor = c; havePrev = 1;
            cr = vlut[(c >> 16) & 255]; cg = vlut[(c >> 8) & 255];
            cb = vlut[c & 255]; ca = alut[c >> 24];
         }
         f[0] = s->sx; f[1] = s->sy; f[2] = s->sz; f[3] = fg;
         f[4] = uv1[0] - du1; f[5] = uv1[1] - dv1; f[6] = 1.0f; f[7] = q;
         if (p2) {
            const float *uv2 = (const float *)((const uint8_t *)s + p2->uvOff);
            f[8] = uv2[0] - du2; f[9] = uv2[1] - dv2; f[10] = 1.0f; f[11] = q;
         }
         vt[12] = cr; vt[13] = cg; vt[14] = cb; vt[15] = ca;
         // The vertex is built in a cached scratch block and stored as four
         // whole qwords: through the UCAB every load between single-word
         // stores ends the write gathering, so word stores went out one by
         // one (TX79 manual 6.x, uncached accelerated stores).
         {
            uint64_t r0, r1, r2, r3;
            __asm__ volatile(
               "lq %0, 0(%4)\n lq %1, 16(%4)\n lq %2, 32(%4)\n lq %3, 48(%4)\n"
               "sq %0, 0(%5)\n sq %1, 16(%5)\n sq %2, 32(%5)\n sq %3, 48(%5)\n"
               : "=&r"(r0), "=&r"(r1), "=&r"(r2), "=&r"(r3)
               : "r"(vt), "r"(w) : "memory");
         }
      }
      V.p = w;
      PS2_ZONE_END(zv, "gs:vuloop");
      vs_word4(VIF_NOP, VIF_NOP, VIF_NOP, VIF_MSCAL(raw ? V.rawAddr : 0));
      V.vuBusy = 1;
      ++V.batches; V.verts += n * npass;
      done += n;
   }
}

// World polygon batching (!mtbatch 0 = one VU batch per polygon).
// Consecutive lightmapped fans with the same passes, textures and state go
// to VU1 as one batch (PS2Vu1Lgd3d_Fans writes a GIF tag per fan), instead
// of a header, state check and MSCAL per polygon.  The batch stays open in
// the chain; anything else that writes the chain closes it first
// (vs_ensure, vs_kick), so the order of draws is kept.
int g_ps2MtBatch = 1;
static struct {
   int open;
   uint32_t *unpack;      // UNPACK code, its size is set at close
   uint32_t *hdr;         // header qword, n is set at close
   int n, fans, c1, c2, npass, uvOff1, uvOff2;
   sGsTex *base, *lm;
   int fogLinear;
   float fogDist;
   int fbp, fbw;
   sState st;
} F;

static const char *g_fanWhy;   // TEMP: who closed the last fan batch
static void vu_fan_close_why(const char *why)
{
   if (F.open && !g_fanWhy) g_fanWhy = why;
}
static void vu_fan_close(void)
{
   vu_md_close();
   vu_w_close();
   if (!F.open) return;
   F.open = 0;
   *F.unpack = VIF_UNPACK_V4_32(5 + F.c1 + F.c2 + 4 * F.n, 0, 1);
   F.hdr[2] = (uint32_t)F.n;
   vs_word4(VIF_NOP, VIF_NOP, VIF_NOP, VIF_MSCAL(V.fansAddr));
   V.vuBusy = 1;
   ++V.batches; V.verts += F.n * F.npass;
   PS2_ZONE_COUNT("gs:fanbatch", 1);   // TEMP
}

// Room in the VU input and output buffers for one more fan of k vertices.
static inline int vu_fan_room(int k)
{
   const int n = F.n + k;
   return n <= VU_BATCH && 5 + F.c1 + F.c2 + 4 * n <= VU_BUF_QW &&
          F.c1 + F.c2 + F.npass * (F.fans + 1 + 3 * n) + 2 <= VU_OUT_QW;
}

static void vu_fan_open(const sVuPass *p1, const sVuPass *p2, int fogLinear, float fogDist,
                        sGsTex *base, sGsTex *lm)
{
   const float invDist = fogLinear && fogDist > 0.0f ? 1.0f / fogDist : 0.0f;
   const int c1 = p1->nregs ? p1->nregs + 1 : 0, c2 = p2 && p2->nregs ? p2->nregs + 1 : 0;
   uint32_t *w;
   vu_fan_close();
   if (!V.constValid || V.cSx != G.sx || V.cSy != G.sy) {
      vs_ensure(4);
      vs_write_consts();
   }
   vs_ensure(5 + c1 + c2 + 4 * VU_BATCH + 3);
   vs_close_direct();
   vs_open_seg();
   vs_word4(VIF_NOP, VIF_NOP, VIF_NOP, 0);
   F.unpack = V.p - 1;
   w = F.hdr = V.p;
   w[0] = (uint32_t)c1; w[1] = (uint32_t)(p2 ? 2 : 1); w[2] = 0; w[3] = (uint32_t)c2;
   w = vu_copy_block(w + 4, p1);
   w = vu_tag(w, p1, 0, 0, 1);              // template: NLOOP set per fan by VU1
   if (p2) {
      w = vu_copy_block(w, p2);
      w = vu_tag(w, p2, 0, 0, 1);
   } else {
      w[0] = w[1] = w[2] = w[3] = 0;
      w += 4;
   }
   {
      float *h = (float *)w;
      uint64_t *q;
      h[0] = invDist; h[1] = G.st.fog ? 1.0f : 0.0f;
      h[2] = p1->rebase ? 1.0f : 0.0f; h[3] = p2 && p2->rebase ? 1.0f : 0.0f;
      // End tag: PACKED, one NOP register, EOP.
      q = (uint64_t *)(w + 4);
      q[0] = GIF_TAG(1, 1, 0, 0, GSKIT_GIF_FLG_PACKED, 1);
      q[1] = 0xF;
      w += 8;
   }
   V.p = w;
   F.open = 1;
   F.n = F.fans = 0;
   F.c1 = c1; F.c2 = c2; F.npass = p2 ? 2 : 1;
   F.uvOff1 = p1->uvOff; F.uvOff2 = p2 ? p2->uvOff : p1->uvOff;
   F.base = base; F.lm = lm;
   F.fogLinear = fogLinear; F.fogDist = fogDist;
   F.fbp = G.fbp; F.fbw = G.fbw;
   F.st = G.st;
}

// One fan of n lgd3d vertices with lightmap u, v (40 bytes each).
static void vu_fan_add(const uint8_t *vb, int n)
{
   const uint8_t *vlut = G.vertLut, *alut = G.alphaLut;
   uint32_t vt[16] __attribute__((aligned(16)));
   uint32_t *w = V.p;
   uint32_t prevColor = 0, prevSpec = 0;
   int i, haveColor = 0, haveSpec = 0;
   for (i = 0; i < n; ++i, w += 16) {
      const sPs2LVert *s = (const sPs2LVert *)(vb + 40 * i);
      const uint32_t *sw = (const uint32_t *)s;
      const uint32_t *a = (const uint32_t *)((const uint8_t *)s + F.uvOff1);
      const uint32_t *b = (const uint32_t *)((const uint8_t *)s + F.uvOff2);
      vt[0] = sw[0]; vt[1] = sw[1]; vt[2] = sw[2]; vt[3] = sw[3];
      vt[4] = a[0]; vt[5] = a[1]; vt[6] = b[0]; vt[7] = b[1];
      if (!haveColor || s->color != prevColor) {
         const uint32_t c = s->color;
         prevColor = c; haveColor = 1;
         vt[8] = vlut[(c >> 16) & 255]; vt[9] = vlut[(c >> 8) & 255];
         vt[10] = vlut[c & 255]; vt[11] = alut[c >> 24];
      }
      if (!haveSpec || s->specular != prevSpec) {
         prevSpec = s->specular; haveSpec = 1;
         ((float *)vt)[12] = (float)(prevSpec >> 24);
      }
      vt[13] = i ? 0u : (uint32_t)n;   // fan size on the fan's first vertex
      {
         uint64_t r0, r1, r2, r3;
         __asm__ volatile(
            "lq %0, 0(%4)\n lq %1, 16(%4)\n lq %2, 32(%4)\n lq %3, 48(%4)\n"
            "sq %0, 0(%5)\n sq %1, 16(%5)\n sq %2, 32(%5)\n sq %3, 48(%5)\n"
            : "=&r"(r0), "=&r"(r1), "=&r"(r2), "=&r"(r3)
            : "r"(vt), "r"(w) : "memory");
      }
   }
   V.p = w;
   F.n += n;
   ++F.fans;
}

// MD model polygons (legacy_primitives.c lgd3d_ps2_md_poly, `!mdvu 0` =
// the lgd3d polygon buffer).  The corners go to VU1 as r3 projection-space
// points, u/v and colour, and PS2Vu1Lgd3d_Model projects them (lgd3d's
// setxyz) and draws each polygon as a fan; consecutive polygons with the
// same texture and state share one batch.  Before, each corner was
// converted to screen coordinates by the CPU, written into lgd3d's buffer
// and copied again into the chain at the flush.
int g_ps2MdVu = 1;
#define MD_BATCH 56   // corners per batch: 5 + 17 + 7 + 3 * 56 < VU_BUF_QW
static struct {
   int open;
   uint32_t *unpack, *hdr;
   int n, fans, c1;
   sGsTex *base;
   int luma;
   int fogLinear;
   float fogDist;
   int fbp, fbw;
   float proj[8];
   sState st;
} M;

static void vu_md_close(void)
{
   if (!M.open) return;
   M.open = 0;
   *M.unpack = VIF_UNPACK_V4_32(5 + M.c1 + 7 + 3 * M.n, 0, 1);
   M.hdr[2] = (uint32_t)M.n;
   vs_word4(VIF_NOP, VIF_NOP, VIF_NOP, VIF_MSCAL(V.modelAddr));
   V.vuBusy = 1;
   ++V.batches; V.verts += M.n;
   PS2_ZONE_COUNT("gs:mdbatch", 1);   // TEMP
}

static inline int vu_md_room(int k)
{
   const int n = M.n + k;
   return n <= MD_BATCH && 5 + M.c1 + 7 + 3 * n <= VU_BUF_QW &&
          M.c1 + M.fans + 1 + 3 * n + 2 <= VU_OUT_QW;
}

// proj: kx, ky, kz, kw, cx, cy, cz, fog level (see vu1_lgd3d.vsm).
static void vu_md_open(const sVuPass *p, int fogLinear, float fogDist, const float *proj,
                       sGsTex *base, int luma)
{
   const float invDist = fogLinear && fogDist > 0.0f ? 1.0f / fogDist : 0.0f;
   const int c1 = p->nregs ? p->nregs + 1 : 0;
   uint32_t *w;
   float *f;
   uint64_t *q;
   vu_fan_close();
   if (!V.constValid || V.cSx != G.sx || V.cSy != G.sy) {
      vs_ensure(4);
      vs_write_consts();
   }
   vs_ensure(5 + c1 + 7 + 3 * MD_BATCH + 3);
   vs_close_direct();
   vs_open_seg();
   vs_word4(VIF_NOP, VIF_NOP, VIF_NOP, 0);
   M.unpack = V.p - 1;
   w = M.hdr = V.p;
   w[0] = (uint32_t)c1; w[1] = 1; w[2] = 0; w[3] = 0;
   w = vu_copy_block(w + 4, p);
   w = vu_tag(w, p, 0, 0, 1);               // template: NLOOP set per fan by VU1
   w[0] = w[1] = w[2] = w[3] = 0;           // no second pass
   w += 4;
   f = (float *)w;
   f[0] = invDist; f[1] = G.st.fog ? 1.0f : 0.0f; f[2] = p->rebase ? 1.0f : 0.0f; f[3] = 0.0f;
   q = (uint64_t *)(w + 4);                 // end tag: PACKED, one NOP register, EOP
   q[0] = GIF_TAG(1, 1, 0, 0, GSKIT_GIF_FLG_PACKED, 1);
   q[1] = 0xF;
   f = (float *)(w + 8);                    // matrix (identity), K, C, S
   f[0] = 1.0f; f[1] = 0.0f; f[2] = 0.0f; f[3] = 0.0f;
   f[4] = 0.0f; f[5] = 1.0f; f[6] = 0.0f; f[7] = 0.0f;
   f[8] = 0.0f; f[9] = 0.0f; f[10] = 1.0f; f[11] = 0.0f;
   f[12] = 0.0f; f[13] = 0.0f; f[14] = 0.0f; f[15] = 0.0f;
   f[16] = proj[0]; f[17] = proj[1]; f[18] = proj[2]; f[19] = 0.0f;
   f[20] = proj[4]; f[21] = proj[5]; f[22] = proj[6]; f[23] = 0.0f;
   f[24] = proj[7]; f[25] = 0.0f; f[26] = proj[3]; f[27] = 0.0f;
   V.p = w + 8 + 28;
   M.open = 1;
   M.n = M.fans = 0;
   M.c1 = c1;
   M.base = base; M.luma = luma;
   M.fogLinear = fogLinear; M.fogDist = fogDist;
   M.fbp = G.fbp; M.fbw = G.fbw;
   { int k; for (k = 0; k < 8; ++k) M.proj[k] = proj[k]; }
   M.st = G.st;
}

// One polygon of n corners: pts[i] -> x, y, z (r3 projection space), uv
// (2 floats per corner, NULL = untextured), col lgd3d ARGB colours.
static void vu_md_add(int n, const float *const *pts, const float *uv, const uint32_t *col)
{
   const uint8_t *vlut = G.vertLut, *alut = G.alphaLut;
   uint32_t vt[12] __attribute__((aligned(16)));
   uint32_t *w = V.p;
   uint32_t prevColor = 0;
   int i, haveColor = 0;
   vt[6] = vt[7] = 0;
   if (!uv) vt[4] = vt[5] = 0;
   for (i = 0; i < n; ++i, w += 12) {
      const uint32_t *pw = (const uint32_t *)pts[i];
      vt[0] = pw[0]; vt[1] = pw[1]; vt[2] = pw[2];
      vt[3] = i ? 0u : (uint32_t)n;   // fan size on the fan's first corner
      if (uv) {
         const uint32_t *u = (const uint32_t *)(uv + 2 * i);
         vt[4] = u[0]; vt[5] = u[1];
      }
      if (!haveColor || col[i] != prevColor) {
         const uint32_t c = col[i];
         prevColor = c; haveColor = 1;
         vt[8] = vlut[(c >> 16) & 255]; vt[9] = vlut[(c >> 8) & 255];
         vt[10] = vlut[c & 255]; vt[11] = alut[c >> 24];
      }
      {
         uint64_t r0, r1, r2;
         __asm__ volatile(
            "lq %0, 0(%3)\n lq %1, 16(%3)\n lq %2, 32(%3)\n"
            "sq %0, 0(%4)\n sq %1, 16(%4)\n sq %2, 32(%4)\n"
            : "=&r"(r0), "=&r"(r1), "=&r"(r2)
            : "r"(vt), "r"(w) : "memory");
      }
   }
   V.p = w;
   M.n += n;
   ++M.fans;
}

// Returns 0 when the path is off or cannot take the polygon (the caller
// then uses the lgd3d buffer).  The lgd3d state (texture, blend, fog) must
// already be applied and lgd3d's own buffer empty.
static inline int md_proj_same(const float *a, const float *b)
{
   const u32_alias *x = (const u32_alias *)a, *y = (const u32_alias *)b;
   return !((x[0] ^ y[0]) | (x[1] ^ y[1]) | (x[2] ^ y[2]) | (x[3] ^ y[3]) |
            (x[4] ^ y[4]) | (x[5] ^ y[5]) | (x[6] ^ y[6]) | (x[7] ^ y[7]));
}

// Passes of recent model textures (as g_mtcs for world polygons): valid
// while the texture stays resident and unchanged in the same queue batch
// and the render state is the same.
#define MDC_ENTRIES 4
typedef struct {
   sGsTex *base;
   uint32_t batch;
   int fbp, fbw;
   sState st;
   sVuPass p;
   int valid;
} sMdc;
static sMdc g_mdcs[MDC_ENTRIES];
static int g_mdcNext;

static const sVuPass *md_pass(sGsTex *base, int *lumaOut)
{
   static sVuPass tmp;
   int i, luma = 0;
   sMdc *e;
   *lumaOut = 0;
   for (i = 0; i < MDC_ENTRIES; ++i) {
      e = &g_mdcs[i];
      if (e->valid && e->base == base && e->batch == G.batch && e->fbp == G.fbp &&
          e->fbw == G.fbw && st_same(&e->st, &G.st) &&
          (!base || (base->lastBatch == G.batch && base->vramPage >= 0 && !base->dirty &&
                     (base->psm != GS_PSM_T8 ||
                      (base->clutSlot >= 0 && G.clutOwner[base->clutSlot] == base &&
                       !base->clutDirty)))))
         return &e->p;
   }
   if (base) {
      luma = G.st.blend == kRenderBackendBlendMultiply && ensure_luma(base);
      if (!make_resident(base, luma)) return NULL;
      vu_pass(&tmp, 0, base, luma, TFX_MODULATE, 0, 24, 1,
              G.st.blend != kRenderBackendBlendOpaque, G.st.fog);
   } else {
      vu_pass(&tmp, 0, NULL, 0, TFX_MODULATE, 0, 24, 0,
              G.st.blend != kRenderBackendBlendOpaque, G.st.fog);
   }
   *lumaOut = luma;
   if (luma) return &tmp;   // the luma CLUT state is not part of the key
   e = &g_mdcs[g_mdcNext];
   g_mdcNext = (g_mdcNext + 1) % MDC_ENTRIES;
   e->base = base; e->batch = G.batch; e->fbp = G.fbp; e->fbw = G.fbw;
   e->st = G.st; e->p = tmp; e->valid = 1;
   return &e->p;
}

static unsigned g_mdc[6];   // TEMP
int Ps2GsDrawMdPoly(int n, const float *const *pts, const float *uv, const uint32_t *col,
                    const float *proj, int fogLinear, float fogDist)
{
   sGsTex *base;
   int luma = 0;
   uint32_t t0, t1;
   if (!g_ps2MdVu || !g_ps2VuRaw || !V.on || !G.open || n < 3 || n > MD_BATCH) return 0;
   __asm__ volatile("mfc0 %0, $9" : "=r"(t0));
   base = G.st.tex[0];
   if (M.open && M.base == base && !M.luma && M.fogLinear == fogLinear &&
       M.fogDist == fogDist && M.fbp == G.fbp && M.fbw == G.fbw &&
       V.cSx == G.sx && V.cSy == G.sy && vu_md_room(n) &&
       (!base || (!base->dirty && (base->psm != GS_PSM_T8 || !base->clutDirty))) &&
       md_proj_same(M.proj, proj) && st_same(&M.st, &G.st)) {
      unsigned a0, a1;
      __asm__ volatile("mfc0 %0, $9" : "=r"(a0));
      vu_md_add(n, pts, uv, col);
      __asm__ volatile("mfc0 %0, $9" : "=r"(a1));
      g_mdc[0] += a0 - t0; g_mdc[1] += a1 - a0; ++g_mdc[4];
      PS2_ZONE_COUNT("gs:mdadd", 1);   // TEMP
   } else {
      unsigned o0, o1, o2;
      __asm__ volatile("mfc0 %0, $9" : "=r"(o0));
      const sVuPass *pp = md_pass(base, &luma);
      if (!pp) return 1;
      __asm__ volatile("mfc0 %0, $9" : "=r"(o1));
      vu_md_open(pp, fogLinear, fogDist, proj, base, luma);
      __asm__ volatile("mfc0 %0, $9" : "=r"(o2));
      vu_md_add(n, pts, uv, col);
      g_mdc[2] += o1 - o0; g_mdc[3] += o2 - o1; ++g_mdc[5];
      ++G.statDraws;
   }
   if (g_mdc[4] + g_mdc[5] >= 4000) {   // TEMP
      printf("[mdvu] add: check %u write %u (x%u); open: pass %u open %u (x%u)\n",
             g_mdc[0] / (g_mdc[4] ? g_mdc[4] : 1), g_mdc[1] / (g_mdc[4] ? g_mdc[4] : 1), g_mdc[4],
             g_mdc[2] / (g_mdc[5] ? g_mdc[5] : 1), g_mdc[3] / (g_mdc[5] ? g_mdc[5] : 1), g_mdc[5]);
      memset(g_mdc, 0, sizeof(g_mdc));
   }
   __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
   g_drawCycles += t1 - t0;
   ++g_drawCalls;
   return 1;
}

// Whole MD models (md/render.c md_ps2_list_draw): per texture group one
// Ps2GsMdListBegin (lgd3d state already applied), then each visible
// polygon from the model's baked corner list.  A corner is 3 words: point
// index | light index << 16, u, v; the point is read from the model's r3
// buffer, the colour from a per-model table of GS colour quadwords.
void Ps2GsMdColorQw(int n, const uint32_t *argb, uint32_t *qw)
{
   const uint8_t *vlut = G.vertLut, *alut = G.alphaLut;
   int i;
   for (i = 0; i < n; ++i, qw += 4) {
      const uint32_t c = argb[i];
      qw[0] = vlut[(c >> 16) & 255]; qw[1] = vlut[(c >> 8) & 255];
      qw[2] = vlut[c & 255]; qw[3] = alut[c >> 24];
   }
}

int Ps2GsMdListBegin(const float *proj, int fogLinear, float fogDist)
{
   sGsTex *base;
   int luma = 0;
   const sVuPass *pp;
   if (!g_ps2MdVu || !g_ps2VuRaw || !V.on || !G.open) return 0;
   base = G.st.tex[0];
   if (M.open && M.base == base && !M.luma && M.fogLinear == fogLinear &&
       M.fogDist == fogDist && M.fbp == G.fbp && M.fbw == G.fbw &&
       V.cSx == G.sx && V.cSy == G.sy &&
       (!base || (!base->dirty && (base->psm != GS_PSM_T8 || !base->clutDirty))) &&
       md_proj_same(M.proj, proj) && st_same(&M.st, &G.st))
      return 1;
   pp = md_pass(base, &luma);
   if (!pp) return 0;
   vu_md_open(pp, fogLinear, fogDist, proj, base, luma);
   ++G.statDraws;
   PS2_ZONE_COUNT("gs:mlopen", 1);   // TEMP
   return 1;
}

void Ps2GsMdListPoly(int n, const uint32_t *c, const uint8_t *pts, const unsigned long *ofs,
                     const uint32_t *colQw)
{
   uint32_t vt[12] __attribute__((aligned(16)));
   uint32_t *w;
   int i;
   if (!vu_md_room(n)) {   // batch full: a new one with the same state
      int luma;
      const sVuPass *pp;
      float proj[8];
      for (i = 0; i < 8; ++i) proj[i] = M.proj[i];
      vu_md_close();
      pp = md_pass(M.base, &luma);
      if (!pp) return;
      vu_md_open(pp, M.fogLinear, M.fogDist, proj, M.base, luma);
   }
   w = V.p;
   vt[6] = vt[7] = 0;
   for (i = 0; i < n; ++i, c += 3, w += 12) {
      const uint32_t *pw = (const uint32_t *)(pts + ofs[c[0] & 0xffff]);
      const uint32_t *cq = colQw + 4 * (c[0] >> 16);
      uint64_t r0, r1, r2;
      vt[0] = pw[0]; vt[1] = pw[1]; vt[2] = pw[2];
      vt[3] = i ? 0u : (uint32_t)n;   // fan size on the fan's first corner
      vt[4] = c[1]; vt[5] = c[2];
      __asm__ volatile(
         "lq %0, 0(%3)\n lq %1, 16(%3)\n lq %2, 0(%5)\n"
         "sq %0, 0(%4)\n sq %1, 16(%4)\n sq %2, 32(%4)\n"
         : "=&r"(r0), "=&r"(r1), "=&r"(r2)
         : "r"(vt), "r"(w), "r"(cq) : "memory");
   }
   V.p = w;
   M.n += n;
   ++M.fans;
}

// Triangles of a mesh (mm render.c mm_ps2_render, `!mftri`): the corners
// straight from three arrays of one qword per vertex: the r3
// projection-space point (x, y, z, w), (u, v, -, -) and the GS colour; off
// holds 16 * vertex for the 3 corners of each triangle, in fan order.  The
// first corner's w becomes the fan size 3 on the way (pcpyud/pextlw/pcpyld);
// the arrays are not changed.  The MD batch state must be current
// (Ps2GsMdListBegin).
static inline __attribute__((always_inline))
void md_tri_corner(uint32_t *dst, const uint8_t *p, const uint8_t *u, const uint8_t *c)
{
   uint64_t r0, r1, r2;
   __asm__ volatile(
      "lq %0, 0(%3)\n lq %1, 0(%4)\n lq %2, 0(%5)\n"
      "sq %0, 0(%6)\n sq %1, 16(%6)\n sq %2, 32(%6)\n"
      : "=&r"(r0), "=&r"(r1), "=&r"(r2)
      : "r"(p), "r"(u), "r"(c), "r"(dst) : "memory");
}

static inline __attribute__((always_inline))
void md_tri_first(uint32_t *dst, const uint8_t *p, const uint8_t *u, const uint8_t *c, int three)
{
   uint64_t r0, r1, r2, t;
   __asm__ volatile(
      "lq      %0, 0(%4)\n"
      "lq      %1, 0(%5)\n"
      "lq      %2, 0(%6)\n"
      "pcpyud  %3, %0, %0\n"     // (z, w)
      "pextlw  %3, %8, %3\n"     // (z, 3)
      "pcpyld  %0, %3, %0\n"     // (x, y, z, 3)
      "sq      %0, 0(%7)\n"
      "sq      %1, 16(%7)\n"
      "sq      %2, 32(%7)\n"
      : "=&r"(r0), "=&r"(r1), "=&r"(r2), "=&r"(t)
      : "r"(p), "r"(u), "r"(c), "r"(dst), "r"(three) : "memory");
}

void Ps2GsMdListTris(int ntri, const uint16_t *off, const uint8_t *pts,
                     const uint8_t *uvq, const uint8_t *col)
{
   while (ntri > 0) {
      uint32_t *w;
      int i, k = 0;
      for (;;) {   // triangles that still fit into the open batch
         const int n = M.n + 3 * (k + 1), f = M.fans + k + 1;
         if (k == ntri || n > MD_BATCH || 5 + M.c1 + 7 + 3 * n > VU_BUF_QW ||
             M.c1 + f + 3 * n + 2 > VU_OUT_QW)
            break;
         ++k;
      }
      if (!k) {   // batch full: a new one with the same state
         int luma;
         const sVuPass *pp;
         float proj[8];
         for (i = 0; i < 8; ++i) proj[i] = M.proj[i];
         vu_md_close();
         pp = md_pass(M.base, &luma);
         if (!pp) return;
         vu_md_open(pp, M.fogLinear, M.fogDist, proj, M.base, luma);
         continue;
      }
      w = V.p;
      for (i = 0; i < k; ++i, off += 3, w += 36) {
         const uint32_t a = off[0], b = off[1], c = off[2];
         md_tri_first(w, pts + a, uvq + a, col + a, 3);
         md_tri_corner(w + 12, pts + b, uvq + b, col + b);
         md_tri_corner(w + 24, pts + c, uvq + c, col + c);
      }
      V.p = w;
      M.n += 3 * k;
      M.fans += k;
      ntri -= k;
   }
}

// Particles as GS sprites (pgroup.c disk particles through lgd3d's
// do_quad_light): instead of a quad of 4 lgd3d vertices drawn as two
// triangles through VU1, one SPRITE with UV texel coordinates.  a is the
// top-left, b the bottom-right lgd3d vertex; z, rhw, colour and fog come
// from a, as all four corners share them.  The conversions are VU1's
// (x/y scale and offset, (1 - z) * 16777215, the linear fog), the state is
// Ps2GsDrawLgd3d's.  Sprites with the same state go into one REGLIST packet
// (RGBAQ, UV, XYZF2, UV, XYZF2, NOP = 3 qwords per sprite).  `!sprites 0`.
int g_ps2Sprites = 1;

// Opens a sprite packet for the current state (Ps2GsDrawSprite,
// Ps2GsSpriteBegin). Returns 0 if the texture cannot be made resident.
static int sp_open(void)
{
   sGsTex *base = G.st.tex[0];
   sVuPass ps;
   uint64_t prim, *q;
   if (!make_resident(base, 0)) return 0;
   vu_pass(&ps, 0, base, 0, TFX_MODULATE, 0, 24, 1,
           G.st.blend != kRenderBackendBlendOpaque, G.st.fog);
   ad_regs(ps.nregs, ps.regs);
   prim = (ps.prim & ~(uint64_t)7) | GS_PRIM_PRIM_SPRITE | ((uint64_t)1 << 8);   // FST: UV
   set_prim(prim);
   q = gs_heap_alloc(0, 0, GIF_AD);
   q[0] = GIF_TAG(0, 1, 0, 0, GSKIT_GIF_FLG_REGLIST, 6);
   q[1] = ((uint64_t)GS_RGBAQ) | ((uint64_t)GS_UV << 4) | ((uint64_t)GS_XYZF2 << 8) |
          ((uint64_t)GS_UV << 12) | ((uint64_t)GS_XYZF2 << 16) | ((uint64_t)0xf << 20);
   SP.n = 0;
   SP.tag = q;
   SP.end = V.p;
   SP.base = base; SP.fbp = G.fbp; SP.fbw = G.fbw; SP.sx = G.sx; SP.sy = G.sy;
   SP.st = G.st;
   SP.kx = G.sx * 16.0f; SP.ky = G.sy * 16.0f;
   SP.ox = (float)G.gs->OffsetX; SP.oy = (float)G.gs->OffsetY;
   SP.tw = (float)(16u << base->tw); SP.th = (float)(16u << base->th);
   ++G.statDraws;
   return 1;
}

static inline int sp_usable(void)
{
   sGsTex *base = G.st.tex[0];
   return g_ps2Sprites && V.on && G.open && base &&
          G.st.blend != kRenderBackendBlendMultiply;
}

// Appends one sprite to the open packet (reopened when the stream moved on
// or the buffer is full; the state is the same). col is lgd3d ARGB, sz the
// lgd3d z (clamped here), rhw 1/w for the fog, fogA the specular alpha.
static inline void sp_emit(float x0, float y0, float x1, float y1,
                           float u0, float v0, float u1, float v1,
                           float sz, float rhw, uint32_t col, uint32_t fogA,
                           int fogLinear, float fogDist)
{
   uint64_t *q;
   uint32_t c, z, f = 0;
   if (SP.end != V.p || !V.direct || V.p + 12 + 32 > V.endp || SP.n >= 0x7f00)
      if (!sp_open()) return;
   c = (uint32_t)G.vertLut[(col >> 16) & 255] |
       ((uint32_t)G.vertLut[(col >> 8) & 255] << 8) |
       ((uint32_t)G.vertLut[col & 255] << 16) |
       ((uint32_t)G.alphaLut[col >> 24] << 24);
   sz = sz < 0.0f ? 0.0f : (sz > 1.0f ? 1.0f : sz);
   z = (uint32_t)((1.0f - sz) * 16777215.0f);
   if (SP.st.fog) {   // as the raw VU1 entry
      const float q1 = rhw > 9.3132e-10f ? rhw : 9.3132e-10f;
      float fg = (float)fogA;
      if (fogLinear && fogDist > 0.0f) {
         float vis = 1.0f - (1.0f / fogDist) / q1;
         if (vis < 0.0f) vis = 0.0f; else if (vis > 1.0f) vis = 1.0f;
         fg *= vis;
      }
      fg += 0.5f;
      if (fg > 255.5f) fg = 255.5f;
      f = (uint32_t)(int)fg;
   }
   q = (uint64_t *)V.p;
   q[0] = (uint64_t)c | ((uint64_t)0x3f800000 << 32);   // Q = 1
   q[1] = GS_SETREG_UV((uint32_t)(int)(u0 * SP.tw), (uint32_t)(int)(v0 * SP.th));
   q[2] = (uint64_t)((uint32_t)(int)(x0 * SP.kx + SP.ox) & 0xffff) |
          ((uint64_t)((uint32_t)(int)(y0 * SP.ky + SP.oy) & 0xffff) << 16) |
          ((uint64_t)z << 32) | ((uint64_t)f << 56);
   q[3] = GS_SETREG_UV((uint32_t)(int)(u1 * SP.tw), (uint32_t)(int)(v1 * SP.th));
   q[4] = (uint64_t)((uint32_t)(int)(x1 * SP.kx + SP.ox) & 0xffff) |
          ((uint64_t)((uint32_t)(int)(y1 * SP.ky + SP.oy) & 0xffff) << 16) |
          ((uint64_t)z << 32) | ((uint64_t)f << 56);
   q[5] = 0;
   V.p += 12;
   V.directQw += 3;
   SP.tag[0] = GIF_TAG(++SP.n, 1, 0, 0, GSKIT_GIF_FLG_REGLIST, 6);
   SP.end = V.p;
}

int Ps2GsDrawSprite(const void *va, const void *vb, int fogLinear, float fogDist)
{
   const sPs2LVert *a = (const sPs2LVert *)va, *b = (const sPs2LVert *)vb;
   sGsTex *base = G.st.tex[0];
   if (!sp_usable())
      return 0;
   if (!(SP.tag && SP.end == V.p && V.direct && SP.base == base && !base->dirty &&
         (base->psm != GS_PSM_T8 || !base->clutDirty) &&
         SP.fbp == G.fbp && SP.fbw == G.fbw && SP.sx == G.sx && SP.sy == G.sy &&
         V.p + 12 + 32 <= V.endp && SP.n < 0x7f00 &&
         st_same(&SP.st, &G.st)))
      if (!sp_open()) return 0;
   sp_emit(a->sx, a->sy, b->sx, b->sy, a->tu, a->tv, b->tu, b->tv,
           a->sz, a->rhw, a->color, a->specular >> 24, fogLinear, fogDist);
   return 1;
}

// A group of sprites with one state (particle groups, lgd3d
// lgd3d_ps2_sprites_begin): the state is set and checked once here, then
// Ps2GsSpriteFast only appends. Nothing else may be drawn in between.
int Ps2GsSpriteBegin(void)
{
   if (!sp_usable()) return 0;
   return sp_open();
}

void Ps2GsSpriteFast(float x0, float y0, float x1, float y1,
                     float u0, float v0, float u1, float v1,
                     float sz, float rhw, uint32_t col, uint32_t fogA,
                     int fogLinear, float fogDist)
{
   sp_emit(x0, y0, x1, y1, u0, v0, u1, v1, sz, rhw, col, fogA, fogLinear, fogDist);
}

// Single texture (models, HUD, sprites): lgd3d vertices, 32 bytes each.
int Ps2GsDrawLgd3d(const void *vertices, const unsigned short *indices, int count,
                   int fogLinear, float fogDist)
{
   sGsTex *base;
   sVuPass ps;
   uint32_t t0, t1;
   if (!V.on || !G.open || !vertices || count < 3) return 0;
   __asm__ volatile("mfc0 %0, $9" : "=r"(t0));
   base = G.st.tex[0];
   if (base) {
      int luma = G.st.blend == kRenderBackendBlendMultiply && ensure_luma(base);
      if (!make_resident(base, luma)) return 1;
      vu_pass(&ps, 0, base, luma, TFX_MODULATE, 0, 24, 1,
              G.st.blend != kRenderBackendBlendOpaque, G.st.fog);
   } else {
      vu_pass(&ps, 0, NULL, 0, TFX_MODULATE, 0, 24, 0,
              G.st.blend != kRenderBackendBlendOpaque, G.st.fog);
   }
   vu_draw((const uint8_t *)vertices, 32, indices, count, &ps, NULL, fogLinear, fogDist, 0);
   ++G.statDraws;
   __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
   g_drawCycles += t1 - t0;
   ++g_drawCalls;
   return 1;
}

// Base texture plus lightmap (world polygons): vertices of 40 bytes, the
// lgd3d vertex followed by the lightmap's u, v. Same passes as draw_impl.
// fan: indices is NULL and count vertices form one triangle fan (at most
// PS2_VU_FAN_MAX); otherwise count indexed triangle-list vertices.
int g_ps2WorldFan = 1;   // !fan 0 sends world polygons as triangle lists
int g_ps2MtReuse = 1;    // !mtreuse 0 rebuilds both passes for every polygon

// Passes of recent lightmap draws. While a polygon's base texture and
// lightmap atlas page stay resident in the same queue batch, unchanged, and
// the render state is the same, its passes (TEX0 with VRAM page and CLUT
// slot, TEST, ALPHA, ...) are identical to an earlier polygon's.  World
// polygons alternate between a few base textures within a cell (one entry
// missed on ~60% of them, ~97% of those for a different base texture), so
// a few entries are kept.  Textures used in the current batch are never
// evicted (make_resident), so an entry's VRAM pages stay valid in its batch.
#define MTC_ENTRIES 8
typedef struct {
   sGsTex *base, *lm;
   uint32_t batch;
   int fbp, fbw;
   sState st;
   sVuPass a, b;
   int valid;
} sMtc;
static sMtc g_mtcs[MTC_ENTRIES];
// The keys apart from the ~600-byte entries: the search touches one line.
static struct { sGsTex *base, *lm; } g_mtcKey[MTC_ENTRIES];
static int g_mtcNext;

static int mt_cache_hit(const sMtc *e, sGsTex *base, sGsTex *lm)
{
   return e->valid && e->base == base && e->lm == lm && e->batch == G.batch &&
          base->lastBatch == G.batch && lm->lastBatch == G.batch &&
          base->vramPage >= 0 && lm->vramPage >= 0 && !base->dirty && !lm->dirty &&
          lm->lumaSlot >= 0 && G.clutOwner[lm->lumaSlot] == lm && !lm->lumaDirty &&
          (base->psm != GS_PSM_T8 ||
           (base->clutSlot >= 0 && G.clutOwner[base->clutSlot] == base && !base->clutDirty)) &&
          e->fbp == G.fbp && e->fbw == G.fbw &&
          st_same(&e->st, &G.st);
}

static sMtc *mt_cache_find(sGsTex *base, sGsTex *lm)
{
   int i;
   for (i = 0; i < MTC_ENTRIES; ++i)
      if (g_mtcKey[i].base == base && g_mtcKey[i].lm == lm)
         return mt_cache_hit(&g_mtcs[i], base, lm) ? &g_mtcs[i] : NULL;
   return NULL;
}

// The passes of a lightmapped draw with the lightmap alpha trick (pass A:
// lightmap level -> destination alpha, pass B: base times destination
// alpha), from the cache or built and cached.  0: the surface needs the
// fallback passes (non-grey lightmap, blended, textures not resident).
static int mt_get_passes(sGsTex *base, sGsTex *lm, const sVuPass **pa, const sVuPass **pb)
{
   sMtc *e = NULL;
   int i;
   if (g_ps2MtReuse && G.lightmapAlphaTrick && (e = mt_cache_find(base, lm)) != NULL) {
      *pa = &e->a; *pb = &e->b;
      return 1;
   }
   if (!(G.lightmapAlphaTrick && G.st.blend == kRenderBackendBlendOpaque &&
         ensure_luma(lm) && make_pair_resident(lm, 1, base, 0)))
      return 0;
   // replace this pair's old entry, else the next one round robin
   for (i = 0; i < MTC_ENTRIES && !e; ++i)
      if (g_mtcKey[i].base == base && g_mtcKey[i].lm == lm) e = &g_mtcs[i];
   if (!e) { e = &g_mtcs[g_mtcNext]; g_mtcNext = (g_mtcNext + 1) % MTC_ENTRIES; }
   g_mtcKey[e - g_mtcs].base = base; g_mtcKey[e - g_mtcs].lm = lm;
   vu_pass(&e->a, 'A', lm, 1, TFX_DECAL, 1, 32, 1, 0, 0);
   vu_pass(&e->b, 'B', base, 0, TFX_MODULATE, 0, 24, 1, 1, G.st.fog);
   e->base = base; e->lm = lm; e->batch = G.batch;
   e->fbp = G.fbp; e->fbw = G.fbw; e->st = G.st;
   e->valid = 1;
   *pa = &e->a; *pb = &e->b;
   return 1;
}

// World polygons with lightmap, texture coordinates on VU1
// (PS2Vu1Lgd3d_World; ptdrawhw.c -> lgd3d_ps2_world_fan).  The CPU writes
// per corner the world and the r3 projection-space point and per polygon
// its texture mapping (7 qwords); VU1 computes both passes' u/v and the
// screen position.  Polygons with the same textures and state share a
// batch, as vu_fan_* does for lgd3d vertices.  `!worldvu 0` = the CPU path.
int g_ps2WorldVu = 1;
#define W_MAX_CORNERS 36   // one fan always fits the output: 34 + 2 (1 + 108) + 2
static struct {
   int open;
   uint32_t *unpack, *hdr;
   int n, fans, c1, c2;
   sGsTex *base, *lm;
   int fogLinear;
   float fogDist;
   int fbp, fbw;
   float proj[8];
   uint32_t color;
   sState st;
   int stat;            // baked polygons (PS2Vu1Lgd3d_WorldS, REF tags)
   int addr;            // stat: next VU input address (TOPS relative)
   float cam[12];
} W;

static void vu_w_close(void)
{
   if (!W.open) return;
   W.open = 0;
   if (W.stat) {
      W.hdr[2] = (uint32_t)W.fans;
      vs_word4(VIF_NOP, VIF_NOP, VIF_NOP, VIF_MSCAL(V.worldSAddr));
      V.vuBusy = 1;
      ++V.batches; V.verts += 2 * W.n;
      PS2_ZONE_COUNT("gs:wsbatch", 1);   // TEMP
      return;
   }
   *W.unpack = VIF_UNPACK_V4_32(5 + W.c1 + W.c2 + 4 + 7 * W.fans + 2 * W.n, 0, 1);
   W.hdr[2] = (uint32_t)W.fans;
   vs_word4(VIF_NOP, VIF_NOP, VIF_NOP, VIF_MSCAL(V.worldAddr));
   V.vuBusy = 1;
   ++V.batches; V.verts += 2 * W.n;
   PS2_ZONE_COUNT("gs:wbatch", 1);   // TEMP
}

static inline int vu_w_room(int k)
{
   const int n = W.n + k, f = W.fans + 1;
   if (W.stat)
      return W.addr + 8 + k <= VU_BUF_QW &&
             W.c1 + W.c2 + 2 * (f + 3 * n) + 2 <= VU_OUT_QW;
   return 5 + W.c1 + W.c2 + 4 + 7 * f + 2 * n <= VU_BUF_QW &&
          W.c1 + W.c2 + 2 * (f + 3 * n) + 2 <= VU_OUT_QW;
}

static void vu_w_open(const sVuPass *pa, const sVuPass *pb, int fogLinear, float fogDist,
                      const float *proj, uint32_t color, sGsTex *base, sGsTex *lm)
{
   const float invDist = fogLinear && fogDist > 0.0f ? 1.0f / fogDist : 0.0f;
   const int c1 = pa->nregs ? pa->nregs + 1 : 0, c2 = pb && pb->nregs ? pb->nregs + 1 : 0;
   uint32_t *w;
   float *f;
   uint64_t *q;
   int k;
   vu_fan_close();
   if (!V.constValid || V.cSx != G.sx || V.cSy != G.sy) {
      vs_ensure(4);
      vs_write_consts();
   }
   vs_ensure(VU_BUF_QW + 3);
   vs_close_direct();
   vs_open_seg();
   vs_word4(VIF_NOP, VIF_NOP, VIF_NOP, 0);
   W.unpack = V.p - 1;
   w = W.hdr = V.p;
   w[0] = (uint32_t)c1; w[1] = pb ? 2 : 1; w[2] = 0; w[3] = (uint32_t)c2;
   w = vu_copy_block(w + 4, pa);
   w = vu_tag(w, pa, 0, 0, 1);              // templates: NLOOP set per fan by VU1
   if (pb) {
      w = vu_copy_block(w, pb);
      w = vu_tag(w, pb, 0, 0, 1);
   } else {
      w[0] = w[1] = w[2] = w[3] = 0;
      w += 4;
   }
   f = (float *)w;
   f[0] = invDist; f[1] = G.st.fog ? 1.0f : 0.0f;
   f[2] = pa->rebase ? 1.0f : 0.0f; f[3] = pb && pb->rebase ? 1.0f : 0.0f;
   q = (uint64_t *)(w + 4);                 // end tag: PACKED, one NOP register, EOP
   q[0] = GIF_TAG(1, 1, 0, 0, GSKIT_GIF_FLG_PACKED, 1);
   q[1] = 0xF;
   f = (float *)(w + 8);                    // K, C, S, colour
   f[0] = proj[0]; f[1] = proj[1]; f[2] = proj[2]; f[3] = 0.0f;
   f[4] = proj[4]; f[5] = proj[5]; f[6] = proj[6]; f[7] = 0.0f;
   f[8] = proj[7]; f[9] = 0.0f; f[10] = proj[3]; f[11] = 0.0f;
   w[20] = G.vertLut[(color >> 16) & 255]; w[21] = G.vertLut[(color >> 8) & 255];
   w[22] = G.vertLut[color & 255]; w[23] = G.alphaLut[color >> 24];
   V.p = w + 24;
   W.open = 1;
   W.n = W.fans = 0;
   W.c1 = c1; W.c2 = c2;
   W.base = base; W.lm = lm;
   W.fogLinear = fogLinear; W.fogDist = fogDist;
   W.fbp = G.fbp; W.fbw = G.fbw;
   for (k = 0; k < 8; ++k) W.proj[k] = proj[k];
   W.color = color;
   W.st = G.st;
   W.stat = 0;
}

// A batch of baked polygons (PS2Vu1Lgd3d_WorldS): the header as vu_w_open's
// plus the object-to-camera transform; then per polygon a 2-qword UNPACK
// (lightmap scale and offset) and a REF tag whose UNPACK sends the baked
// block (anchor, mapping, world corners) straight from memory.
static void vu_ws_open(const sVuPass *pa, const sVuPass *pb, int fogLinear, float fogDist,
                       const float *proj, const float *cam, uint32_t color, sGsTex *base,
                       sGsTex *lm, int kind)
{
   float *f;
   int k;
   vu_w_open(pa, pb, fogLinear, fogDist, proj, color, base, lm);
   f = (float *)V.p;
   for (k = 0; k < 3; ++k) {
      f[4 * k] = cam[3 * k]; f[4 * k + 1] = cam[3 * k + 1]; f[4 * k + 2] = cam[3 * k + 2];
      f[4 * k + 3] = 0.0f;
   }
   f[12] = cam[9]; f[13] = cam[10]; f[14] = cam[11]; f[15] = 0.0f;
   V.p += 16;
   W.stat = kind;
   W.addr = 5 + W.c1 + W.c2 + 4 + 4;
   *W.unpack = VIF_UNPACK_V4_32(W.addr, 0, 1);
   for (k = 0; k < 12; ++k) W.cam[k] = cam[k];
}

// GS colour (R, G, B, A ints) of an lgd3d ARGB colour, as vu_w_open's.
static inline void gs_color4(uint32_t *o, uint32_t color)
{
   o[0] = G.vertLut[(color >> 16) & 255]; o[1] = G.vertLut[(color >> 8) & 255];
   o[2] = G.vertLut[color & 255]; o[3] = G.alphaLut[color >> 24];
}

static void vu_ws_add(int n, const void *blk, const float *lslo, uint32_t color)
{
   const uint32_t *c = (const uint32_t *)lslo;
   uint32_t *w;
   vs_word4(VIF_NOP, VIF_NOP, VIF_NOP, VIF_UNPACK_V4_32(3, W.addr, 1));
   w = V.p;
   w[0] = c[0]; w[1] = c[1]; w[2] = 0; w[3] = 0;
   w[4] = c[2]; w[5] = c[3]; w[6] = 0; w[7] = 0;
   gs_color4(w + 8, color);
   V.p += 12;
   W.addr += 3;
   vs_close_seg();
   *(uint64_t *)V.p = DMATAG_REF(5 + n, blk);
   V.p[2] = VIF_NOP; V.p[3] = VIF_UNPACK_V4_32(5 + n, W.addr, 1);
   V.p += 4;
   W.addr += 5 + n;
   vs_open_seg();
   W.n += n;
   ++W.fans;
}

static inline int w_proj_same(const float *a, const float *b);
static inline int cam_same(const float *a, const float *b)
{
   const u32_alias *x = (const u32_alias *)a, *y = (const u32_alias *)b;
   int k;
   for (k = 0; k < 12; ++k)
      if (x[k] != y[k]) return 0;
   return 1;
}

// A baked world polygon (ptdrawhw.c): blk is its block in memory the CPU
// does not cache (anchor with the corner count in w, M0-M2, B, n world
// corners), lslo the lightmap scale and offset, cam the object-to-camera
// transform (3 columns, translation).  0: not drawn (the caller takes the
// CPU path).
int Ps2GsDrawWorldStatic(int n, const void *blk, const float *lslo, const float *proj,
                         const float *cam, uint32_t color, int fogLinear, float fogDist)
{
   sGsTex *base = G.st.tex[0], *lm = G.st.tex[1];
   const sVuPass *pa, *pb;
   uint32_t t0, t1;
   if (!g_ps2WorldVu || !g_ps2VuRaw || !V.on || !G.open || n < 3 || n > W_MAX_CORNERS ||
       !base || !lm)
      return 0;
   __asm__ volatile("mfc0 %0, $9" : "=r"(t0));
   if (W.open && W.stat == 1 && W.base == base && W.lm == lm && W.fogLinear == fogLinear &&
       W.fogDist == fogDist && W.fbp == G.fbp && W.fbw == G.fbw && W.color == color &&
       V.cSx == G.sx && V.cSy == G.sy &&
       !base->dirty && !lm->dirty && !lm->lumaDirty &&
       (base->psm != GS_PSM_T8 || !base->clutDirty) &&
       vu_w_room(n) && w_proj_same(W.proj, proj) && cam_same(W.cam, cam) &&
       st_same(&W.st, &G.st)) {
      vu_ws_add(n, blk, lslo, color);
      PS2_ZONE_COUNT("gs:wsadd", 1);   // TEMP
   } else {
      if (!mt_get_passes(base, lm, &pa, &pb)) return 0;
      vu_ws_open(pa, pb, fogLinear, fogDist, proj, cam, color, base, lm, 1);
      vu_ws_add(n, blk, lslo, color);
      ++G.statDraws;
   }
   __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
   g_drawCycles += t1 - t0;
   ++g_drawCalls;
   return 1;
}

// A baked flat-lit polygon: the base texture only (as Ps2GsDrawLgd3d draws
// lgd3d_lit_trifan's), modulated by color (lgd3d ARGB) per polygon.
int Ps2GsDrawWorldFlat(int n, const void *blk, uint32_t color, const float *proj,
                       const float *cam, int fogLinear, float fogDist)
{
   static const float lslo[4] = { 1.0f, 1.0f, 0.0f, 0.0f };
   sGsTex *base = G.st.tex[0];
   uint32_t t0, t1;
   if (!g_ps2WorldVu || !g_ps2VuRaw || !V.on || !G.open || n < 3 || n > W_MAX_CORNERS ||
       !base || G.st.blend == kRenderBackendBlendMultiply)
      return 0;
   __asm__ volatile("mfc0 %0, $9" : "=r"(t0));
   if (W.open && W.stat == 2 && W.base == base && W.fogLinear == fogLinear &&
       W.fogDist == fogDist && W.fbp == G.fbp && W.fbw == G.fbw &&
       V.cSx == G.sx && V.cSy == G.sy && !base->dirty &&
       (base->psm != GS_PSM_T8 || !base->clutDirty) &&
       vu_w_room(n) && w_proj_same(W.proj, proj) && cam_same(W.cam, cam) &&
       st_same(&W.st, &G.st)) {
      vu_ws_add(n, blk, lslo, color);
      PS2_ZONE_COUNT("gs:wfadd", 1);   // TEMP
   } else {
      sVuPass ps;
      if (!make_resident(base, 0)) return 0;
      vu_pass(&ps, 0, base, 0, TFX_MODULATE, 0, 24, 1,
              G.st.blend != kRenderBackendBlendOpaque, G.st.fog);
      vu_ws_open(&ps, NULL, fogLinear, fogDist, proj, cam, color, base, NULL, 2);
      vu_ws_add(n, blk, lslo, color);
      ++G.statDraws;
   }
   __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
   g_drawCycles += t1 - t0;
   ++g_drawCalls;
   return 1;
}

// Wait until no stream started earlier still runs (it may read baked blocks
// the caller is about to overwrite).
void Ps2GsSyncStream(void) { vs_sync(); }
unsigned Ps2GsFrameNo(void) { return g_frameNo; }

// fc: anchor x, y, z, -, M0 u, v, M1 u, v, M2 u, v, B u, v, LS u, v, LO u, v
static void vu_w_add(int n, const float *const *wp, const float *const *pp, const float *fc)
{
   uint32_t t[8] __attribute__((aligned(16)));
   uint32_t *w = V.p;
   const uint32_t *c = (const uint32_t *)fc;
   int i;
   {
      uint32_t h[28] __attribute__((aligned(16)));
      h[0] = c[0]; h[1] = c[1]; h[2] = c[2]; h[3] = (uint32_t)n;
      h[4] = c[4]; h[5] = c[5]; h[6] = 0; h[7] = 0;
      h[8] = c[6]; h[9] = c[7]; h[10] = 0; h[11] = 0;
      h[12] = c[8]; h[13] = c[9]; h[14] = 0; h[15] = 0;
      h[16] = c[10]; h[17] = c[11]; h[18] = 0; h[19] = 0;
      h[20] = c[12]; h[21] = c[13]; h[22] = 0; h[23] = 0;
      h[24] = c[14]; h[25] = c[15]; h[26] = 0; h[27] = 0;
      for (i = 0; i < 28; i += 4) {
         uint64_t r0;
         __asm__ volatile("lq %0, 0(%1)\n sq %0, 0(%2)\n"
                          : "=&r"(r0) : "r"(h + i), "r"(w + i) : "memory");
      }
      w += 28;
   }
   t[3] = t[7] = 0;
   for (i = 0; i < n; ++i, w += 8) {
      const uint32_t *a = (const uint32_t *)wp[i], *b = (const uint32_t *)pp[i];
      uint64_t r0, r1;
      t[0] = a[0]; t[1] = a[1]; t[2] = a[2];
      t[4] = b[0]; t[5] = b[1]; t[6] = b[2];
      __asm__ volatile("lq %0, 0(%2)\n lq %1, 16(%2)\n sq %0, 0(%3)\n sq %1, 16(%3)\n"
                       : "=&r"(r0), "=&r"(r1) : "r"(t), "r"(w) : "memory");
   }
   V.p = w;
   W.n += n;
   ++W.fans;
}

static inline int w_proj_same(const float *a, const float *b)
{
   const u32_alias *x = (const u32_alias *)a, *y = (const u32_alias *)b;
   return !((x[0] ^ y[0]) | (x[1] ^ y[1]) | (x[2] ^ y[2]) | (x[3] ^ y[3]) |
            (x[4] ^ y[4]) | (x[5] ^ y[5]) | (x[6] ^ y[6]) | (x[7] ^ y[7]));
}

// Returns 0 when the polygon must take the CPU path (the caller then
// computes its u/v).  lgd3d's state (both textures, fog) must be applied
// and its own buffer empty.
int Ps2GsDrawWorldFan(int n, const float *const *wp, const float *const *pp, const float *fc,
                      const float *proj, uint32_t color, int fogLinear, float fogDist)
{
   sGsTex *base = G.st.tex[0], *lm = G.st.tex[1];
   const sVuPass *pa, *pb;
   uint32_t t0, t1;
   if (!g_ps2WorldVu || !g_ps2VuRaw || !V.on || !G.open || n < 3 || n > W_MAX_CORNERS ||
       !base || !lm)
      return 0;
   __asm__ volatile("mfc0 %0, $9" : "=r"(t0));
   if (W.open && !W.stat && W.base == base && W.lm == lm && W.fogLinear == fogLinear &&
       W.fogDist == fogDist && W.fbp == G.fbp && W.fbw == G.fbw && W.color == color &&
       V.cSx == G.sx && V.cSy == G.sy &&
       !base->dirty && !lm->dirty && !lm->lumaDirty &&
       (base->psm != GS_PSM_T8 || !base->clutDirty) &&
       vu_w_room(n) && w_proj_same(W.proj, proj) && st_same(&W.st, &G.st)) {
      vu_w_add(n, wp, pp, fc);
      PS2_ZONE_COUNT("gs:wadd", 1);   // TEMP
   } else {
      if (!mt_get_passes(base, lm, &pa, &pb)) return 0;
      vu_w_open(pa, pb, fogLinear, fogDist, proj, color, base, lm);
      vu_w_add(n, wp, pp, fc);
      ++G.statDraws;
   }
   __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
   g_drawCycles += t1 - t0;
   ++g_drawCalls;
   return 1;
}

int Ps2GsDrawLgd3dMT(const void *vertices, const unsigned short *indices, int count,
                     int fogLinear, float fogDist, int fan)
{
   sGsTex *base = G.st.tex[0], *lm = G.st.tex[1];
   sVuPass a, b;
   const sVuPass *pa, *pb;
   int batch;
   const uint8_t *vb = (const uint8_t *)vertices;
   uint32_t t0, t1;
   if (!V.on || !G.open || !vertices || count < 3 || !base || !lm) return 0;
   __asm__ volatile("mfc0 %0, $9" : "=r"(t0));
   PS2_ZONE_BEGIN(zm);   // TEMP
   PS2_ZONE_COUNT("gs:mtverts", count);
   batch = fan && g_ps2MtBatch && g_ps2VuRaw && count <= VU_BATCH;
   if (batch && F.open && F.base == base && F.lm == lm && F.fogLinear == fogLinear &&
       F.fogDist == fogDist && F.fbp == G.fbp && F.fbw == G.fbw &&
       V.cSx == G.sx && V.cSy == G.sy &&
       !base->dirty && !lm->dirty && !lm->lumaDirty &&
       (base->psm != GS_PSM_T8 || !base->clutDirty) &&
       vu_fan_room(count) && st_same(&F.st, &G.st)) {
      PS2_ZONE_LAP(zm, "gs:fanhit");
      vu_fan_add(vb, count);
      g_fanWhy = NULL;
      PS2_ZONE_END(zm, "gs:fanadd");
      __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
      g_drawCycles += t1 - t0;
      ++g_drawCalls;
      return 1;
   }
   if (batch) {   // TEMP: why the open batch was not extended
      if (!F.open) PS2_ZONE_COUNT(g_fanWhy ? g_fanWhy : "fb:notopen", 1);
      else if (F.base != base) PS2_ZONE_COUNT("fb:base", 1);
      else if (F.lm != lm) PS2_ZONE_COUNT("fb:lm", 1);
      else if (!st_same(&F.st, &G.st)) PS2_ZONE_COUNT("fb:state", 1);
      else if (!vu_fan_room(count)) PS2_ZONE_COUNT("fb:room", 1);
      else PS2_ZONE_COUNT("fb:other", 1);
   }
   g_fanWhy = NULL;
   if (mt_get_passes(base, lm, &pa, &pb)) {
      PS2_ZONE_LAP(zm, "gs:mtpass");
      if (batch) {
         vu_fan_open(pa, pb, fogLinear, fogDist, base, lm);
         vu_fan_add(vb, count);
      } else
      vu_draw(vb, 40, indices, count, pa, pb, fogLinear, fogDist, fan);
      PS2_ZONE_LAP(zm, "gs:mtdraw");
   } else {
      // Fallback (non-grey lightmap or blended surface): base, then a
      // multiply pass using the lightmap's luminance.
      int haveBase = make_resident(base, 0);
      int haveLm = ensure_luma(lm) && make_resident(lm, 1);
      if (haveBase)
         vu_pass(&a, 0, base, 0, TFX_MODULATE, 0, 24, 1,
                 G.st.blend != kRenderBackendBlendOpaque, G.st.fog);
      if (haveLm) {
         int saved = G.st.blend, savedWrite = G.st.depthWrite;
         G.st.blend = kRenderBackendBlendMultiply;
         G.st.depthWrite = 0;
         vu_pass(&b, 0, lm, 1, TFX_MODULATE, 1, 32, 1, 1, 0);
         G.st.blend = saved; G.st.depthWrite = savedWrite;
      }
      if (haveBase && haveLm) vu_draw(vb, 40, indices, count, &a, &b, fogLinear, fogDist, fan);
      else if (haveBase) vu_draw(vb, 40, indices, count, &a, NULL, fogLinear, fogDist, fan);
      else if (haveLm) vu_draw(vb, 40, indices, count, &b, NULL, fogLinear, fogDist, fan);
   }
   ++G.statDraws;
   __asm__ volatile("mfc0 %0, $9" : "=r"(t1));
   g_drawCycles += t1 - t0;
   ++g_drawCalls;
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
#define TRACE(...) do { } while (0)

static void draw_strip_sprite(sGsTex *t, int y0, int lines, int srcW,
                              int dstX0, int dstY0, int dstX1, int dstY1,
                              int alphaTest)
{
   uint64_t r[14], *p;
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
   // CLAMP is left over from earlier draws (or a 0..0 region clamp after
   // reset, which samples only texel 0,0); the strip was just uploaded, so
   // drop stale texture-cache lines too.
   r[10] = GS_SETREG_CLAMP(WRAP_CLAMP, WRAP_CLAMP, 0, 0, 0, 0);
   r[11] = GS_CLAMP_1;
   r[12] = 0;
   r[13] = GS_TEXFLUSH;
   ad_regs(7, r);
   set_prim(GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 1, 0, 0, 0, 1, 0, 0));
   p = gs_heap_alloc(2, 32, GIF_AD);
   *p++ = GIF_TAG(1, 1, 1, GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 1, 0, 0, 0, 1, 0, 0),
                  GSKIT_GIF_FLG_REGLIST, 4);
   *p++ = GS_UV | ((uint64_t)GS_XYZ2 << 4) | ((uint64_t)GS_UV << 8) |
          ((uint64_t)GS_XYZ2 << 12);
   *p++ = GS_SETREG_UV(0, 0);
   *p++ = GS_SETREG_XYZ((uint32_t)(dstX0 * 16 + G.gs->OffsetX),
                        (uint32_t)(dstY0 * 16 + G.gs->OffsetY), 0);
   *p++ = GS_SETREG_UV(srcW << 4, lines << 4);
   *p++ = GS_SETREG_XYZ((uint32_t)(dstX1 * 16 + G.gs->OffsetX),
                        (uint32_t)(dstY1 * 16 + G.gs->OffsetY), 0);
   (void)y0;
}

// Canvas strips alternate between two textures. A queue flush only waits
// for the DMA, not for the GS to finish drawing, so uploading the next strip
// over the one still being drawn showed rows of the next strip at the top
// of the previous one.
static sGsTex *strip_texture_n(int psm, int n)
{
   sGsTex **slot = psm == GS_PSM_T8 ? &G.strip8[n] : &G.strip16[n];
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

static sGsTex *strip_texture(int psm)
{
   G.stripNext ^= 1;
   return strip_texture_n(psm, G.stripNext);
}

// Draw a legacy canvas (8-bit + palette, or 16-bit RGB565) to the frame.
static int g_convRows;   // TEMP perf
static uint32_t g_tRows, g_tUpload, g_tSprite;
static inline uint32_t perf_ticks(void);
static void draw_canvas_cached(const void *pixels, int height, int rowBytes, int y0, int y1)
{
   const int w = g_canvasCache.w;
   int y;
   vs_sync();   // strip and cache rows are DMA sources
   for (y = y0 - y0 % STRIP_LINES; y < y1; y += STRIP_LINES) {
      const int lines = height - y < STRIP_LINES ? height - y : STRIP_LINES;
      sGsTex *t = strip_texture(GS_PSM_CT32);
      uint8_t *ownMem = t->mem;
      int l, x;
      uint32_t ta = perf_ticks(), tb;
      for (l = 0; l < lines; ++l) {
         const uint16_t *s16 = (const uint16_t *)((const uint8_t *)pixels + (y + l) * rowBytes);
         const uint64_t *s64 = (const uint64_t *)s16;
         uint64_t *hh = g_canvasCache.hash + (y + l) * 2;
         uint64_t h1 = 0, h2 = 0;
         uint32_t *d;
         for (x = 0; x < w / 4; ++x) {
            const uint64_t v = s64[x];
            h1 += v;
            h2 = ((h2 << 7) | (h2 >> 57)) ^ v;
         }
         if (g_canvasCache.valid && hh[0] == h1 && hh[1] == h2) continue;
         hh[0] = h1; hh[1] = h2;
         ++g_convRows;
         // The row is in the D-cache now; write the result uncached
         // accelerated (no line fills, no write-back before the DMA).
         d = (uint32_t *)((uintptr_t)(g_canvasCache.conv + (y + l) * w) | 0x30000000u);
         if (g_lutLinear) {
            const uint32_t *s32 = (const uint32_t *)s16;
            for (x = 0; x < w / 2; ++x) {
               const uint32_t c2 = s32[x];
               d[2 * x] = g_lut565Hi[(c2 >> 8) & 0xff] | g_lut565Lo[c2 & 0xff];
               d[2 * x + 1] = g_lut565Hi[c2 >> 24] | g_lut565Lo[(c2 >> 16) & 0xff];
            }
         } else
            for (x = 0; x < w; ++x) d[x] = g_lut565[s16[x]];
      }
      tb = perf_ticks(); g_tRows += tb - ta; ta = tb;
      // The strip texture only lends its VRAM pages here: the upload reads
      // the cached rows directly, so no EE buffer is reused within a batch.
      t->mem = (uint8_t *)(g_canvasCache.conv + y * w);
      t->w = w;
      t->h = lines;
      t->dirty = 1;
      if (!make_resident(t, 0)) { t->mem = ownMem; return; }
      t->mem = ownMem;
      tb = perf_ticks(); g_tUpload += tb - ta; ta = tb;
      draw_strip_sprite(t, y, lines, w,
                        0, (int)(y * G.sy), (int)(w * G.sx), (int)((y + lines) * G.sy), 0);
      g_tSprite += perf_ticks() - ta;
   }
   g_canvasCache.valid = 1;
}

int g_ovScanCpu;   // TEMP (!ovscan): 1 = old CPU scan of the overlay
static int g_canvasDrew;   // draw_canvas drew at least one strip
int g_ps2OvSkip = 1;       // !ovskip 0: scan the HUD canvas every frame

// Overlay canvas rows that held pixels at the last present (the in-game HUD
// canvas is mostly empty): the next clear only zeroes those rows.
static struct {
   const void *pixels;
   int w, h, rowBytes;
   int scanned;    // a full present ran since the last clear
   int partial;    // a present skipped rows: clear everything
   uint8_t row[1024];
} g_ov;

// Which rows of a canvas hold any nonzero byte (nz[y] for y0 <= y < y1).
// The in-game HUD canvas (640x480x2 = 600 KB) is mostly empty, and reading
// it with the CPU is bound by cache misses (~2.4 ms per frame).  The toSPR
// DMA channel (9) streams it into the scratchpad in 8 KB chunks while the
// CPU tests the previous chunk.  Returns 0 if the canvas does not suit DMA.
#define D9_CHCR ((volatile uint32_t *)0x1000D400)
#define D9_MADR ((volatile uint32_t *)0x1000D410)
#define D9_QWC  ((volatile uint32_t *)0x1000D420)
#define D9_SADR ((volatile uint32_t *)0x1000D480)
#define SPR_SCAN_CHUNK 8192   // two chunks fill the 16 KB scratchpad

static void spr_scan_start(const uint8_t *src, int bytes, int buf)
{
   *D9_MADR = (uint32_t)(uintptr_t)src & 0x0fffffffu;
   *D9_SADR = (uint32_t)buf * SPR_SCAN_CHUNK;
   *D9_QWC = (uint32_t)bytes >> 4;
   *D9_CHCR = 0x100;   // STR, normal mode, no tag, no interrupt
}

static int scan_rows_dma(const uint8_t *pixels, int rowBytes, int y0, int y1, uint8_t *nz)
{
   int rows, chunks, c;
   if (((uintptr_t)pixels & 15) || (rowBytes & 15) || rowBytes <= 0 ||
       rowBytes > SPR_SCAN_CHUNK || y1 <= y0)
      return 0;
   if (*D9_CHCR & 0x100) return 0;   // channel busy (nobody else uses it)
   {  // lgd3d polygons pending in the scratchpad (legacy_primitives.c)
      extern int Ps2LgdSprBusy(void);
      if (Ps2LgdSprBusy()) return 0;
   }
   rows = SPR_SCAN_CHUNK / rowBytes;
   chunks = (y1 - y0 + rows - 1) / rows;
   FlushCache(0);   // CPU-written rows must be in memory for the DMA
   spr_scan_start(pixels + y0 * rowBytes,
                  (y1 - y0 < rows ? y1 - y0 : rows) * rowBytes, 0);
   for (c = 0; c < chunks; ++c) {
      const int ya = y0 + c * rows, n = y1 - ya < rows ? y1 - ya : rows;
      const uint64_t *q = (const uint64_t *)(uintptr_t)(0x70000000u + (c & 1) * SPR_SCAN_CHUNK);
      int r, x;
      while (*D9_CHCR & 0x100) ;
      __asm__ volatile("sync.l" ::: "memory");
      if (c + 1 < chunks) {
         const int yb = ya + rows, nb = y1 - yb < rows ? y1 - yb : rows;
         spr_scan_start(pixels + yb * rowBytes, nb * rowBytes, (c + 1) & 1);
      }
      for (r = 0; r < n; ++r) {
         uint64_t o0 = 0, o1 = 0, o2 = 0, o3 = 0;
         for (x = 0; x + 8 <= rowBytes / 8; x += 8) {
            o0 |= q[x] | q[x + 4];
            o1 |= q[x + 1] | q[x + 5];
            o2 |= q[x + 2] | q[x + 6];
            o3 |= q[x + 3] | q[x + 7];
         }
         for (; x < rowBytes / 8; ++x) o0 |= q[x];
         nz[ya + r] = (o0 | o1 | o2 | o3) != 0;
         q += rowBytes / 8;
      }
   }
   return 1;
}

static void draw_canvas(const void *pixels, int width, int height, int rowBytes,
                        int depth, const uint8_t *palette, int transparent,
                        int y0, int y1)
{
   int psm = depth == 8 ? GS_PSM_T8 : GS_PSM_CT32;
   int synced = 0;   // vs_sync() only once a strip is written: waiting for
                     // VU1/GS stalls the CPU, and an empty overlay writes none
   // Remembered for Ps2GsDumpCanvas (development screenshots).
   G.canvas = (const uint8_t *)pixels; G.canvasW = width; G.canvasH = height;
   G.canvasRow = rowBytes; G.canvasDepth = depth;
   if (palette) {
      int i;
      for (i = 0; i < 256; ++i)
         G.canvasPal[i] = palette[i * 3] | (palette[i * 3 + 1] << 8) | (palette[i * 3 + 2] << 16);
   }
   sGsTex *t = strip_texture(psm);
   int y, x, w = width > 1024 ? 1024 : width;
   // The engine opens the display at one size (800x600) and later switches
   // its screen mode (the menus run at 640x480); follow the canvas size.
   if (width > 0 && height > 0 && (width != G.logicalW || height != G.logicalH)) {
      G.logicalW = width;
      G.logicalH = height;
      G.sx = (float)G.width / width;
      G.sy = (float)G.height / height;
   }
   if (y0 < 0) y0 = 0;
   if (y1 > height) y1 = height;
   if (psm != GS_PSM_T8 && !g_lut565Valid) {
      uint32_t c;
      for (c = 0; c < 65536; ++c) {
         uint32_t r = (c >> 11) << 3, g = ((c >> 5) & 63) << 2, b = (c & 31) << 3;
         g_lut565[c] = gamma_rgba(r | (g << 8) | (b << 16) | 0xff000000u, 1);
      }
      for (c = 0; c < 256; ++c) {
         g_lut565Hi[c] = (((c >> 3) << 3) | (((c & 7) << 5) << 8)) | 0x80000000u;   // R, G high bits
         g_lut565Lo[c] = (((c >> 5) << 2) << 8) | ((c & 31) << 19);                   // G low bits, B
      }
      g_lutLinear = G.gamma == 1.0f;
      g_lut565Valid = 1;
   }
   if (psm == GS_PSM_T8 && palette) {
      int i, n;
      for (n = 0; n < 2; ++n) {
         t = strip_texture_n(psm, n);
         for (i = 0; i < 256; ++i)
            t->rawPal[i] = palette[i * 3] | (palette[i * 3 + 1] << 8) |
                           (palette[i * 3 + 2] << 16) |
                           ((transparent && i == 0) ? 0u : 0xff000000u);
         build_cluts(t);
      }
   }
   if (psm != GS_PSM_T8 && !transparent && !g_canvasCacheOff) {
      if (g_canvasCache.w != w || g_canvasCache.h != height) {
         free(g_canvasCache.conv);
         free(g_canvasCache.hash);
         g_canvasCache.conv = (uint32_t *)aligned_alloc128(w * height * 4);
         g_canvasCache.hash = (uint64_t *)malloc(height * 16);
         // Drop any cache lines malloc left on the block before UCAB writes.
         if (g_canvasCache.conv) SyncDCache(g_canvasCache.conv, g_canvasCache.conv + w * height);
         g_canvasCache.w = w;
         g_canvasCache.h = height;
         g_canvasCache.valid = 0;
      }
      if (g_canvasCache.conv && g_canvasCache.hash && !(w & 3)) {
         draw_canvas_cached(pixels, height, rowBytes, y0, y1);
         return;
      }
   }
   // Overlay: find the rows that hold pixels with one DMA pass first.
   static uint8_t s_nz[1024];
   const uint8_t *nzRows = NULL;
   if (transparent && psm != GS_PSM_T8 && height <= 1024 && !g_ovScanCpu) {
      PS2_ZONE_BEGIN(zs);
      if (scan_rows_dma((const uint8_t *)pixels, rowBytes, y0 - y0 % STRIP_LINES, height, s_nz))
         nzRows = s_nz;
      PS2_ZONE_END(zs, "ov:scan");
   }
   for (y = y0 - y0 % STRIP_LINES; y < y1; y += STRIP_LINES) {
      int lines = height - y < STRIP_LINES ? height - y : STRIP_LINES, any = !transparent, l;
      uint32_t zeroRows = 0;   // rows known empty: written only if the strip is drawn
      if (nzRows) {
         for (l = 0; l < lines && !nzRows[y + l]; ++l) ;
         if (l == lines) continue;   // empty strip: nothing to convert or draw
      }
      if (!synced) {
         vs_sync();   // strip textures are DMA sources
         synced = 1;
      }
      t = strip_texture(psm);
      TRACE("[gs] strip y=%d batch=%u upl=%u\n", y, (unsigned)G.batch, (unsigned)t->uploadBatch);
      // Reuse of the strip's EE buffer requires the previous strip's upload
      // to have executed.
      if (t->uploadBatch == G.batch) {
         PS2_ZONE_BEGIN(zf);
         flush_queue();
         PS2_ZONE_END(zf, "ov:stripflush");
      }
      for (l = 0; l < lines; ++l) {
         const uint8_t *s = (const uint8_t *)pixels + (y + l) * rowBytes;
         if (psm == GS_PSM_T8) {
            uint8_t *d = t->mem + l * w;
            memcpy(d, s, w);
            if (!any) for (x = 0; x < w; ++x) if (s[x]) { any = 1; break; }
         } else {
            uint32_t *d = (uint32_t *)t->mem + l * w;
            const uint16_t *s16 = (const uint16_t *)s;
            uint32_t orAll = 0;
            if (nzRows && !nzRows[y + l]) {
               zeroRows |= 1u << l;
               continue;
            }
            if (!nzRows && !((uintptr_t)s & 7) && !(w & 3)) {
               // Overlay canvases (the in-game HUD) are mostly empty rows:
               // test a row with 64-bit loads before converting it.
               const uint64_t *q = (const uint64_t *)s;
               uint64_t o = 0;
               for (x = 0; x < w / 4; ++x) o |= q[x];
               if (!o) {
                  zeroRows |= 1u << l;
                  continue;
               }
            }
            if (g_lutLinear) {
               // Two 1 KB tables instead of the 256 KB one: no D-cache misses.
               const uint32_t *s32 = (const uint32_t *)s16;
               for (x = 0; x < w / 2; ++x) {
                  const uint32_t c2 = s32[x], lo = c2 & 0xffff, hi = c2 >> 16;
                  d[2 * x] = (lo || !transparent) ? (g_lut565Hi[lo >> 8] | g_lut565Lo[lo & 0xff]) : 0;
                  d[2 * x + 1] = (hi || !transparent) ? (g_lut565Hi[hi >> 8] | g_lut565Lo[hi & 0xff]) : 0;
                  orAll |= c2;
               }
               if (w & 1) {
                  const uint32_t c = s16[w - 1];
                  d[w - 1] = (c || !transparent) ? (g_lut565Hi[c >> 8] | g_lut565Lo[c & 0xff]) : 0;
                  orAll |= c;
               }
            } else {
               for (x = 0; x < w; ++x) {
                  uint32_t c = s16[x];
                  d[x] = g_lut565[c];
                  orAll |= c;
               }
               if (transparent)   // colour key: pixel 0 becomes fully transparent
                  for (x = 0; x < w; ++x) if (!s16[x]) d[x] = 0;
            }
            if (orAll) any = 1;
         }
         if (transparent && y + l < 1024) g_ov.row[y + l] = 1;
      }
      if (!any) continue;
      for (l = 0; zeroRows; ++l, zeroRows >>= 1)
         if (zeroRows & 1) memset((uint32_t *)t->mem + l * w, 0, w * 4);
#ifdef DARK_PLATFORM_PS2
      Ps2ZoneAddN("ov:strips", 0, 1);
#endif
      t->w = w;
      t->h = lines;
      SyncDCache(t->mem, t->mem + t->bytes);
      t->dirty = 1;
      TRACE("[gs]   upload %dx%d psm=%d page=%d bytes=%d\n", t->w, t->h, t->psm, t->vramPage, t->bytes);
      if (!make_resident(t, 0)) { TRACE("[gs]   make_resident failed\n"); return; }
      TRACE("[gs]   resident page=%d\n", t->vramPage);
      draw_strip_sprite(t, y, lines, w,
                        0, (int)(y * G.sy), (int)(w * G.sx), (int)((y + lines) * G.sy),
                        transparent);
      g_canvasDrew = 1;
   }
}

// Development screenshot (TEMP, src/entry/ps2_cmdchan.cpp): writes the last
// canvas drawn (the menu screen; in a mission the HUD overlay) as a PPM.
int Ps2GsDumpCanvas(const char *path)
{
   FILE *f;
   uint8_t *line;
   int x, y;
   if (!G.canvas || G.canvasW <= 0 || G.canvasH <= 0) return 0;
   f = fopen(path, "wb");
   if (!f) return 0;
   line = (uint8_t *)malloc(G.canvasW * 3);
   if (!line) { fclose(f); return 0; }
   fprintf(f, "P6\n%d %d\n255\n", G.canvasW, G.canvasH);
   for (y = 0; y < G.canvasH; ++y) {
      const uint8_t *s = G.canvas + y * G.canvasRow;
      for (x = 0; x < G.canvasW; ++x) {
         uint32_t c;
         if (G.canvasDepth == 8) {
            c = G.canvasPal[s[x]];
         } else {
            uint32_t v = s[2 * x] | (s[2 * x + 1] << 8);
            c = ((v >> 11) << 3) | ((((v >> 5) & 63) << 2) << 8) | (((v & 31) << 3) << 16);
         }
         line[3 * x] = c & 0xff; line[3 * x + 1] = (c >> 8) & 0xff; line[3 * x + 2] = (c >> 16) & 0xff;
      }
      fwrite(line, 1, G.canvasW * 3, f);
   }
   free(line);
   fclose(f);
   return 1;
}

// Development screenshot of what the GS drew (TEMP): reads the CT32 draw
// buffer back (GS -> VIF1 -> EE, local->host transfer) in strips of 32 rows
// and writes it as a PPM. Called between frames, when the buffer holds the
// last complete frame. VIF1 path only.
static int dump_vram(const char *path, uint32_t fbp, int fbw, int w, int h);
static int g_dumpAlphaKey;

int Ps2GsDumpScreen(const char *path)
{
   if (!G.open || !V.on) return 0;
   return dump_vram(path, G.gs->ScreenBuffer[0] / 8192, G.width / 64, G.width, G.height);
}

static int dump_vram(const char *path, uint32_t fbp, int fbw, int w, int h)
{
   enum { kRows = 32 };
   uint32_t *buf;
   uint8_t *line;
   FILE *f;
   int y0, x, y;
   if (!G.open || !V.on) return 0;
   f = fopen(path, "wb");
   if (!f) return 0;
   buf = (uint32_t *)aligned_alloc128(fbw * 64 * kRows * 4);
   line = (uint8_t *)malloc(w * 3);
   if (!buf || !line) { free(buf); free(line); fclose(f); return 0; }
   fprintf(f, "P6\n%d %d\n255\n", w, h);
   flush_queue();      // everything drawn, VIF1 idle
   wait_blit();
   for (y0 = 0; y0 < h; y0 += kRows) {
      // The transfer reads whole strips, fbw*64 pixels wide: a width or row
      // count that is not a whole number of qwords hangs the GS.
      const int rows = h - y0 < kRows ? h - y0 : kRows;
      const int rw = fbw * 64;
      uint64_t r[10];
      volatile uint32_t *u = (volatile uint32_t *)((uint32_t)buf | 0x20000000u);   // uncached
      r[0] = GS_SETREG_BITBLTBUF(fbp * 32, fbw, GS_PSM_CT32, 0, 0, 0);
      r[1] = GS_BITBLTBUF;
      r[2] = GS_SETREG_TRXPOS(0, y0, 0, 0, 0);
      r[3] = GS_TRXPOS;
      r[4] = GS_SETREG_TRXREG(rw, kRows);
      r[5] = GS_TRXREG;
      r[6] = 0;
      r[7] = GS_FINISH;
      r[8] = 1;               // local -> host
      r[9] = GS_TRXDIR;
      ad_regs(5, r);
      flush_queue();
      FlushCache(0);          // no dirty lines over the DMA target
      *VIF1_STAT = 1u << 23;  // FDR: VIF1 FIFO towards memory
      *(volatile uint64_t *)0x12001040 = 1;   // BUSDIR: GS -> EE
      *D1_MADR = (uint32_t)buf & 0x0FFFFFFFu;
      *D1_QWC = (uint32_t)(rw * kRows * 4 / 16);
      *D1_CHCR = 0x100;       // to memory, normal mode, start
      while (*D1_CHCR & 0x100) { }
      *(volatile uint64_t *)0x12001040 = 0;
      *VIF1_STAT = 0;
      for (y = 0; y < rows; ++y) {
         for (x = 0; x < w; ++x) {
            uint32_t c = u[y * rw + x];
            if (g_dumpAlphaKey && !(c >> 24)) c = 0xff00ff;   // alpha 0: magenta
            line[3 * x] = c & 0xff; line[3 * x + 1] = (c >> 8) & 0xff; line[3 * x + 2] = (c >> 16) & 0xff;
         }
         fwrite(line, 1, w * 3, f);
      }
   }
   free(buf);
   free(line);
   fclose(f);
   return 1;
}

int RenderBackendPresentCanvasRect(const void *pixels, int width, int height,
   int rowBytes, int depth, const uint8_t *palette, int x0, int y0, int x1, int y1)
{
   (void)x0; (void)x1;
   if (!G.open || !G.overlayEnabled || !G.sceneActive) return 0;
   if (pixels != g_ov.pixels || width != g_ov.w || height != g_ov.h || rowBytes != g_ov.rowBytes ||
       height > 1024 || width > 1024) {
      g_ov.pixels = pixels; g_ov.w = width; g_ov.h = height; g_ov.rowBytes = rowBytes;
      g_ov.partial = 1;
   }
   if (y0 > 0 || y1 < height) g_ov.partial = 1;
   g_ov.scanned = 1;
   {
      // In the mission the HUD canvas is usually empty (shields, gem and
      // inventory are drawn on the GS), yet the scan streams the whole
      // canvas (~0.8 ms).  After 8 empty frames scan only every 4th frame;
      // anything found brings back the scan of every frame.  A new HUD
      // element appears at most 3 frames late.  !ovskip 0 scans always.
      static int s_empty, s_frame;
      int drewBefore = g_canvasDrew;
      if (g_ps2OvSkip && s_empty >= 8 && (++s_frame & 3))
         return 1;
      PS2_ZONE_BEGIN(zo);
      g_canvasDrew = 0;
      draw_canvas(pixels, width, height, rowBytes, depth, palette, 1, y0, y1);
      s_empty = g_canvasDrew ? 0 : s_empty + 1;
      g_canvasDrew |= drewBefore;
      PS2_ZONE_END(zo, "ov:present");
   }
   return 1;
}

int RenderBackendClearOverlayPixels(void *pixels, int width, int height,
                                    int rowBytes, int depth)
{
   int y, ok = g_ov.scanned && !g_ov.partial && pixels == g_ov.pixels &&
               width == g_ov.w && height == g_ov.h && rowBytes == g_ov.rowBytes;
   (void)depth;
   if (ok)
      for (y = 0; y < height; ++y)
         if (g_ov.row[y]) memset((uint8_t *)pixels + y * rowBytes, 0, rowBytes);
   memset(g_ov.row, 0, sizeof g_ov.row);
   g_ov.scanned = 0;
   g_ov.partial = 0;
   return ok;   // 0: caller performs the full clear
}

// ---------------------------------------------------------------------------
// Display: CT32 draw buffer -> CT16 dithered display buffer during vblank.

static void blit_to_display(void)
{
   uint64_t r[16], *p;
   int x;
   // Region clamp to the draw buffer: the 1024x512 texture window would
   // otherwise reach into the Z buffer below row G.height.
   r[12] = GS_SETREG_CLAMP(GS_CMODE_REGION_CLAMP, GS_CMODE_REGION_CLAMP,
                           0, G.width - 1, 0, G.height - 1);
   r[13] = GS_CLAMP_1;
   r[14] = 0;
   r[15] = GS_TEXFLUSH;
   ad_regs(2, r + 12);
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
      set_prim(GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 1, 0, 0, 0, 1, 0, 0));
      p = gs_heap_alloc(2, 32, GIF_AD);
      *p++ = GIF_TAG(1, 1, 1, GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 1, 0, 0, 0, 1, 0, 0),
                     GSKIT_GIF_FLG_REGLIST, 4);
      *p++ = GS_UV | ((uint64_t)GS_XYZ2 << 4) | ((uint64_t)GS_UV << 8) |
             ((uint64_t)GS_XYZ2 << 12);
      *p++ = GS_SETREG_UV(x << 4, 0);
      *p++ = GS_SETREG_XYZ((uint32_t)(x * 16 + G.gs->OffsetX),
                           (uint32_t)(G.gs->OffsetY), 0);
      *p++ = GS_SETREG_UV((x + 32) << 4, G.height << 4);
      *p++ = GS_SETREG_XYZ((uint32_t)((x + 32) * 16 + G.gs->OffsetX),
                           (uint32_t)(G.height * 16 + G.gs->OffsetY), 0);
   }
   r[0] = 0;
   r[1] = GS_DTHE;
   ad_regs(1, r);
}

// TEMP perf: COP0 Count runs at the EE clock (294.912 MHz).
static inline uint32_t perf_ticks(void) { uint32_t c; __asm__ volatile("mfc0 %0, $9" : "=r"(c)); return c; }
static struct { uint32_t start, conv, flush, vsync, blit; int presents, full, rects, canvas, rectArea; } P;
// TEMP profiler: a -pg build (DARK_PS2_GPROF, see build-ps2-prof) writes
// gmon.out to host: after 15 s of menu.
#ifdef DARK_PS2_GPROF
#include <ps2prof.h>
#endif
static void prof_tick(void)
{
#ifdef DARK_PS2_GPROF
   static int seconds;
   ++seconds;
   if (seconds == 5) { gprof_start(); printf("[prof] start\n"); }
   if (seconds == 20) { gprof_stop("host:gmon.out", 1); printf("[prof] end\n"); }
#endif
}

// TEMP: every write to stdout is an IOP call of ~0.76 ms, and line by line
// the report took 19-26 ms of one frame every five seconds: a hitch of its
// own. It now leaves in pieces of one network packet each.
static void report_buffered(int on)
{
   static char packet[1400], line[1024];
   if (on) setvbuf(stdout, packet, _IOFBF, sizeof(packet));
   else setvbuf(stdout, line, _IOLBF, sizeof(line));   // writes the rest out
}

static void perf_report(void)
{
   uint32_t now = perf_ticks();
   if (!P.start) { P.start = now; return; }
   if (now - P.start < 294912000u) return;
   if (!g_ps2ZoneOn) {   // !diag 0: the frame rate only
      printf("[gs] frames=%u async=%u avgwork=%ums max=%ums hitches=%u\n", (unsigned)g_dbgFrames, (unsigned)g_dbgAsync,
             g_dbgFrames ? (unsigned)(g_dbgWorkMs / g_dbgFrames) : 0u, (unsigned)g_dbgMaxMs, (unsigned)g_dbgHitches);
      g_dbgFrames = g_dbgAsync = g_dbgWorkMs = g_dbgMaxMs = g_dbgHitches = 0;
      memset(&P, 0, sizeof(P));
      P.start = now;
      return;
   }
   report_buffered(1);
   printf("[perf] convRows=%d rows=%ums upload=%ums sprite=%ums linear=%d ", g_convRows,
          (unsigned)(g_tRows / 294912u), (unsigned)(g_tUpload / 294912u), (unsigned)(g_tSprite / 294912u), g_lutLinear);
   g_convRows = 0; g_tRows = g_tUpload = g_tSprite = 0;
   { extern void Ps2SndReport(void); Ps2SndReport(); }   // TEMP
   { extern void Ps2RpcReport(void); Ps2RpcReport(); }   // TEMP
   { extern void Ps2AllocStats(unsigned *, unsigned *); unsigned pg, sb; struct mallinfo mi = mallinfo(); Ps2AllocStats(&pg, &sb); printf("[heap] used=%d arena=%d brk=%p slabPages=%u slabUsed=%u ", mi.uordblks, mi.arena, sbrk(0), pg, sb); }
   {  // TEMP: [mem] census once a minute, it takes ~28 ms (ps2_alloc.c)
      extern void Ps2MemCensus(void);
      static unsigned censusSec;
      if (++censusSec >= 60) { censusSec = 0; printf("\n"); Ps2MemCensus(); }
   }
   { extern void Ps2UnalignedStats(uint32_t *, uint32_t *, uint32_t *); uint32_t n, pc, c; Ps2UnalignedStats(&n, &pc, &c); if (n) printf("[ua] total=%u top=%08x:%u ", (unsigned)n, (unsigned)pc, (unsigned)c); }
   { extern unsigned Ps2StackUsed(void); printf("[stack] %u ", Ps2StackUsed()); }
   {
     Ps2ZoneAddN("gs:draw", g_drawCycles, g_drawCalls);
     Ps2ZoneAddN("gs:flushwait", g_zFlush, g_zFlushN);
     Ps2ZoneAddN("gs:sync", g_zSync, g_zSyncN); g_zSync = g_zSyncN = 0;
     Ps2ZoneAddN("gs:texupload", g_zUp, g_zUpN);
     Ps2ZoneAddN("gs:verts", g_zVerts, g_zVertsN);
     printf("[gs] upload %u KB/s vblank calls=%u kicks=%u busy=%u\n", (unsigned)(g_zUpBytes >> 10),
            (unsigned)g_vbCalls, (unsigned)g_vbKicks, (unsigned)g_vbBusy);
     printf("[gs] frames=%u async=%u avgwork=%ums max=%ums hitches=%u\n", (unsigned)g_dbgFrames, (unsigned)g_dbgAsync,
            g_dbgFrames ? (unsigned)(g_dbgWorkMs / g_dbgFrames) : 0u, (unsigned)g_dbgMaxMs, (unsigned)g_dbgHitches);
     g_dbgFrames = g_dbgAsync = g_dbgWorkMs = g_dbgMaxMs = g_dbgHitches = 0;
     g_vbCalls = g_vbKicks = g_vbBusy = 0;
     printf("[vu1] batches=%u verts=%u\n", (unsigned)V.batches, (unsigned)V.verts);
     V.batches = V.verts = 0;
     g_zFlush = g_zFlushN = g_zUp = g_zUpN = g_zVerts = g_zVertsN = g_zUpBytes = 0;
     g_drawCycles = g_drawCalls = 0; }
   { extern void Ps2ZoneReport(void); Ps2ZoneReport(); }
   { extern void Ps2DblReport(void); Ps2DblReport(); }   // TEMP
   {
      sGsTex *t; unsigned n = 0, bytes = 0, grey = 0, small = 0;
      for (t = G.lruHead; t; t = t->next) {
         ++n;
         bytes += t->w * t->h * (t->psm == GS_PSM_T8 ? 1 : 4) + (t->rawPal ? 1024 : 0) + (t->clut ? 1024 : 0) + (t->lumaClut ? 1024 : 0);
         grey += t->grey; small += t->w * t->h <= 4096;
      }
      printf("[tex] n=%u bytes=%u grey=%u small=%u ", n, bytes, grey, small);
   }
   {  // TEMP: texture manager under memory pressure (legacy_texture*.c*)
      extern unsigned g_ps2TexBudget, g_ps2TexBytes, g_ps2TexOverBudget, g_ps2TexFailed;
      extern unsigned g_ps2TexSwaps, g_ps2TexDumps, g_ps2TexGiveUps, g_ps2TexUnbound;
      if (g_ps2TexOverBudget | g_ps2TexFailed | g_ps2TexSwaps | g_ps2TexDumps |
          g_ps2TexGiveUps | g_ps2TexUnbound)
         printf("[tmgr] %u/%u KB over=%u failed=%u swaps=%u dumps=%u giveups=%u unbound=%u ",
                g_ps2TexBytes >> 10, g_ps2TexBudget >> 10, g_ps2TexOverBudget,
                g_ps2TexFailed, g_ps2TexSwaps, g_ps2TexDumps, g_ps2TexGiveUps,
                g_ps2TexUnbound);
      g_ps2TexOverBudget = g_ps2TexFailed = g_ps2TexSwaps = g_ps2TexDumps = 0;
      g_ps2TexGiveUps = g_ps2TexUnbound = 0;
   }
   printf("[perf] 1s: presents=%d full=%d rects=%d canvas=%d rectRows=%d | ms conv=%u flush=%u vsync=%u blit=%u\n",
          P.presents, P.full, P.rects, P.canvas, P.rectArea,
          P.conv / 294912u, P.flush / 294912u, P.vsync / 294912u, P.blit / 294912u);
   report_buffered(0);
   memset(&P, 0, sizeof(P));
   P.start = now;
   prof_tick();
   Ps2ZoneAddN("lp:report", perf_ticks() - now, 1);   // TEMP: this report
}

// Asynchronous display blit. present_frame used to wait for the vertical
// blank and then copy the CT32 draw buffer to the CT16 display buffer: up to
// a whole field per frame (100-150 ms/s at 13 fps). Now it prepares a fixed
// packet and the VBLANK_START interrupt starts its GIF DMA, while the game
// already builds the next frame. The next GS flush waits until that blit has
// been sent (wait_blit), so it can't draw into the buffer being copied.
#define D2_CHCR_REG ((volatile uint32_t *)0x1000A000)
#define D2_MADR_REG ((volatile uint32_t *)0x1000A010)
#define D2_QWC_REG  ((volatile uint32_t *)0x1000A020)
#define BLIT_MAX_COLS 32
static uint64_t g_blitPkt[2 * (1 + 9 + 5 * BLIT_MAX_COLS)] __attribute__((aligned(64)));
static volatile int g_blitPending;
static volatile uint32_t g_blitQwc;

static int vblank_handler(int cause)
{
   (void)cause;
   ++g_vbCalls;
   if (g_blitPending && (*D2_CHCR_REG & 0x100)) ++g_vbBusy;
   if (g_blitPending && !(*D2_CHCR_REG & 0x100) &&
       !(*(volatile uint32_t *)0x10009000 & 0x100) &&          // D1_CHCR: VIF1 DMA done
       !(*(volatile uint32_t *)0x10003C00 & 0x1F000003u)) {    // VIF1_STAT: idle, FIFO empty
      ++g_vbKicks;
      *D2_MADR_REG = (uint32_t)g_blitPkt & 0x0FFFFFFFu;
      *D2_QWC_REG = g_blitQwc;
      *D2_CHCR_REG = 0x101;          // from memory, normal mode, start
      g_blitPending = 0;
   }
   ExitHandler();
   return 0;
}

static void wait_blit(void)
{
   if (!g_blitPending) return;
   {
      uint32_t t0 = gs_cycles();
      uint32_t waited;
      while (g_blitPending) spin_pause();
      wait_gif_dma();
      waited = gs_cycles() - t0;
      P.vsync += waited;
      g_blitWaited += waited;
   }
}

// Same GS work as blit_to_display, as one PACKED A+D packet.
static void build_blit_packet(void)
{
   uint64_t *p = g_blitPkt + 2;
   int x, n = 0;
#define BLIT_AD(val, reg) (*p++ = (uint64_t)(val), *p++ = (uint64_t)(reg), ++n)
   BLIT_AD(GS_SETREG_CLAMP(GS_CMODE_REGION_CLAMP, GS_CMODE_REGION_CLAMP,
                           0, G.width - 1, 0, G.height - 1), GS_CLAMP_1);
   BLIT_AD(0, GS_TEXFLUSH);
   BLIT_AD(GS_SETREG_FRAME_1(G.displayBuffer / 8192, G.width / 64, GS_PSM_CT16, 0), GS_FRAME_1);
   BLIT_AD(GS_SETREG_ZBUF_1(G.gs->ZBuffer / 8192, G.gs->PSMZ, 1), GS_ZBUF_1);
   BLIT_AD(GS_SETREG_TEST_1(0, 0, 0, 0, 0, 0, 1, ZTST_ALWAYS), GS_TEST_1);
   BLIT_AD(GS_SETREG_TEX0(G.gs->ScreenBuffer[0] / 256, G.width / 64, GS_PSM_CT32,
                          10, 9, 0, TFX_DECAL, 0, 0, 0, 0, 0), GS_TEX0_1);
   BLIT_AD(GS_SETREG_TEX1_1(0, 0, 0, 0, 0, 0, 0), GS_TEX1_1);
   BLIT_AD(1, GS_DTHE);              // 4x4 ordered dither to CT16
   for (x = 0; x < G.width && x < 32 * BLIT_MAX_COLS; x += 32) {
      BLIT_AD(GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 1, 0, 0, 0, 1, 0, 0), GS_PRIM);
      BLIT_AD(GS_SETREG_UV(x << 4, 0), GS_UV);
      BLIT_AD(GS_SETREG_XYZ((uint32_t)(x * 16 + G.gs->OffsetX), (uint32_t)G.gs->OffsetY, 0),
              GS_XYZ2);
      BLIT_AD(GS_SETREG_UV((x + 32) << 4, G.height << 4), GS_UV);
      BLIT_AD(GS_SETREG_XYZ((uint32_t)((x + 32) * 16 + G.gs->OffsetX),
                            (uint32_t)(G.height * 16 + G.gs->OffsetY), 0), GS_XYZ2);
   }
   BLIT_AD(0, GS_DTHE);
#undef BLIT_AD
   g_blitPkt[0] = GIF_TAG(n, 1, 0, 0, GSKIT_GIF_FLG_PACKED, 1);
   g_blitPkt[1] = GIF_AD;
   g_blitQwc = (uint32_t)(n + 1);
   G.lastTex0[0] = G.lastTex0[1] = 0;   // the blit changes TEX0
}

int g_ps2AsyncMs = 15;   // present_frame: async above this much frame work
int g_ps2Async3d = 1;    // present_frame: async whenever the frame drew a 3D scene

static void present_frame(void)
{
   static uint32_t lastPresent;
   uint32_t t0 = perf_ticks(), t1, t2, work;
   // The frame's own work, without time spent waiting for the previous blit
   // (else a frame slowed down by those waits would stay asynchronous).
   const int in3d = g_sceneFrame == g_frameNo;   // this frame drew the 3D world
   work = (t0 - lastPresent) - g_blitWaited;
   g_blitWaited = 0;
   {  // TEMP: stutter: the longest frame and frames over 50 ms per second
      const uint32_t frameMs = (t0 - lastPresent) / 294912u;
      extern void Ps2ZoneFrame(unsigned);   // ps2_watchdog.c
      if (frameMs > g_dbgMaxMs) g_dbgMaxMs = frameMs;
      if (frameMs > 50) ++g_dbgHitches;
      Ps2ZoneFrame(frameMs);
   }
   lastPresent = t0;
   g_dbgWorkMs += work / 294912u; ++g_dbgFrames;
   ++P.presents;
   ++g_frameNo;
   // Async only pays off for slow frames (the mission): the next frame's
   // first GS flush must wait for the blit, so a frame that ends before the
   // next vblank (menus, ~11 ms) would drop from 60 to 30 fps.  A frame
   // that cannot make the next vblank anyway (over ~15 ms) goes async:
   // with the old 22 ms limit, frames of 16-22 ms waited for a vsync and
   // ran at 30 fps.  !asyncms n sets the limit.
   // In the mission the synchronous path waits for the GS to finish the
   // frame and then for the vsync: with ~12-15 ms of CPU work plus the GS
   // time that misses the vblank, and the frame takes 33 ms (46-50 fps at
   // 15 ms of work). Frames that drew a 3D scene therefore always present
   // asynchronously: the GS works while the next frame is built (60 fps at
   // 13-15 ms of work). !async3d 0 = the work limit alone.
   if (!G.displayDirect && G.asyncBlit &&
       ((in3d && g_ps2Async3d) || work > (uint32_t)g_ps2AsyncMs * 294912u)) {
      // Start the frame's stream without waiting for it; the vblank handler
      // starts the blit once VIF1 is idle (the frame is complete).
      flush_queue_async();
      t1 = perf_ticks(); P.flush += t1 - t0;
      ++g_dbgAsync;
      build_blit_packet();
      FlushCache(0);
      g_blitPending = 1;
      perf_report();
      return;
   }
   TRACE("[gs] present: flush\n");
   flush_queue();            // render the frame into the CT32 draw buffer
   t1 = perf_ticks(); P.flush += t1 - t0;
   if (G.displayDirect) { perf_report(); return; }
   TRACE("[gs] present: vsync\n");
   gsKit_vsync_wait();       // VERIFY: blit must finish inside vblank
   t2 = perf_ticks(); P.vsync += t2 - t1;
   g_blitWaited += t2 - t1;   // waiting, not work, for the next frame's decision
   TRACE("[gs] present: blit\n");
   blit_to_display();
   flush_queue();
   P.blit += perf_ticks() - t2;
   perf_report();

}

// ---------------------------------------------------------------------------
// runtime.h

// ---------------------------------------------------------------------------
// Render targets: small VRAM areas that keep a rendered picture between
// frames. The HUD health shields (15 models of ~11 polygons, re-rendered
// every frame) are drawn into one only when they change, and the picture is
// copied to the screen as one sprite per frame (src/engfeat/inv_rend.c).

#define TARGET_SLOTS 2
static struct {
   int page, pages;        // VRAM page, -1 when none
   int w, h;               // pixels
   int fbw, tw, th;
   uint32_t key, gen;      // contents: caller's key, generation when drawn
} g_target[TARGET_SLOTS] = { { -1 }, { -1 } };

static int log2_ceil(int v) { int l = 0; while ((1 << l) < v) ++l; return l; }

static void target_release(int slot)
{
   if (g_target[slot].page >= 0) {
      memset(&G.pageOwner[g_target[slot].page], 0, g_target[slot].pages);
      g_target[slot].page = -1;
   }
}

static void target_release_all(void)
{
   int i;
   for (i = 0; i < TARGET_SLOTS; ++i) target_release(i);
}

static void set_scissor(int w, int h)
{
   uint64_t r[2];
   r[0] = GS_SETREG_SCISSOR_1(0, w - 1, 0, h - 1);
   r[1] = GS_SCISSOR_1;
   ad_regs(1, r);
}

// Does the slot hold a picture of this key?
int Ps2GsTargetValid(int slot, uint32_t key)
{
   if (slot < 0 || slot >= TARGET_SLOTS || !G.open) return 0;
   return g_target[slot].page >= 0 && g_target[slot].gen == g_targetGen &&
          g_target[slot].key == key;
}

// Redirect drawing to the slot, cleared to transparent black, size in
// logical pixels; coordinates are relative to its top-left corner.
int Ps2GsTargetBegin(int slot, int w, int h)
{
   int pw, ph, fbw, pages;
   if (slot < 0 || slot >= TARGET_SLOTS || !G.open || w <= 0 || h <= 0) return 0;
   pw = (int)(w * G.sx + 0.999f);
   ph = (int)(h * G.sy + 0.999f);
   if (pw > 1024 || ph > 512) return 0;
   fbw = (pw + 63) / 64;
   pages = fbw * ((ph + 31) / 32);
   if (g_target[slot].page < 0 || g_target[slot].pages < pages) {
      target_release(slot);
      g_target[slot].page = alloc_pages(pages);
      if (g_target[slot].page < 0) return 0;
      g_target[slot].pages = pages;
   }
   g_target[slot].w = pw; g_target[slot].h = ph; g_target[slot].fbw = fbw;
   g_target[slot].tw = log2_ceil(fbw * 64);
   g_target[slot].th = log2_ceil(ph);
   g_target[slot].gen = 0;
   G.fbp = g_target[slot].page;
   G.fbw = fbw;
   set_scissor(pw, ph);
   g_fillAlpha = 0;
   fill_rect(0, 0, w, h, 1, 0, 0);
   g_fillAlpha = 0x80;
   {
      // Every pixel drawn from here on gets alpha >= 0x80, so the copy to
      // the screen keeps it whatever alpha the model's colours carried
      // (bright model vertices overflow into the alpha byte).
      uint64_t r[2] = { 1, GS_FBA_1 };
      ad_regs(1, r);
   }
   return 1;
}

void Ps2GsTargetEnd(int slot, uint32_t key)
{
   uint64_t r[2] = { 0, GS_FBA_1 };
   ad_regs(1, r);
   G.fbp = G.gs->ScreenBuffer[0] / 8192;
   G.fbw = G.width / 64;
   set_scissor(G.width, G.height);
   if (slot >= 0 && slot < TARGET_SLOTS && g_target[slot].page >= 0) {
      g_target[slot].key = key;
      g_target[slot].gen = g_targetGen;
   }
}

// Copy the slot's picture to the screen at logical (x, y); its transparent
// pixels (alpha 0) are skipped.
void Ps2GsTargetDraw(int slot, int x, int y)
{
   uint64_t r[14], *p;
   int px, py, w, h;
   if (slot < 0 || slot >= TARGET_SLOTS || g_target[slot].page < 0) return;
   w = g_target[slot].w; h = g_target[slot].h;
   px = (int)(x * G.sx + 0.5f); py = (int)(y * G.sy + 0.5f);
   r[0] = GS_SETREG_FRAME_1(G.fbp, G.fbw, GS_PSM_CT32, 0);
   r[1] = GS_FRAME_1;
   r[2] = GS_SETREG_ZBUF_1(G.gs->ZBuffer / 8192, G.gs->PSMZ, 1);
   r[3] = GS_ZBUF_1;
   r[4] = GS_SETREG_TEST_1(1, ATST_GEQUAL, 0x01, 0, 0, 0, 1, ZTST_ALWAYS);
   r[5] = GS_TEST_1;
   r[6] = GS_SETREG_TEX0((u32)g_target[slot].page * (GS_PAGE_BYTES / 256), g_target[slot].fbw,
                         GS_PSM_CT32, g_target[slot].tw, g_target[slot].th, 1, TFX_DECAL,
                         0, 0, 0, 0, 0);
   r[7] = GS_TEX0_1;
   r[8] = GS_SETREG_TEX1_1(0, 0, 0, 0, 0, 0, 0);
   r[9] = GS_TEX1_1;
   r[10] = GS_SETREG_CLAMP(WRAP_CLAMP, WRAP_CLAMP, 0, 0, 0, 0);
   r[11] = GS_CLAMP_1;
   r[12] = 0;
   r[13] = GS_TEXFLUSH;    // the picture was drawn after the cache last read it
   ad_regs(7, r);
   set_prim(GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 1, 0, 0, 0, 1, 0, 0));
   p = gs_heap_alloc(2, 32, GIF_AD);
   *p++ = GIF_TAG(1, 1, 1, GS_SETREG_PRIM(GS_PRIM_PRIM_SPRITE, 0, 1, 0, 0, 0, 1, 0, 0),
                  GSKIT_GIF_FLG_REGLIST, 4);
   *p++ = GS_UV | ((uint64_t)GS_XYZ2 << 4) | ((uint64_t)GS_UV << 8) |
          ((uint64_t)GS_XYZ2 << 12);
   // Texel centres sit half a texel in: without the +8 (0.5 in 12.4) the
   // copy lands one pixel right and one down.
   *p++ = GS_SETREG_UV(8, 8);
   *p++ = GS_SETREG_XYZ((uint32_t)(px * 16 + G.gs->OffsetX), (uint32_t)(py * 16 + G.gs->OffsetY), 0);
   *p++ = GS_SETREG_UV((w << 4) + 8, (h << 4) + 8);
   *p++ = GS_SETREG_XYZ((uint32_t)((px + w) * 16 + G.gs->OffsetX),
                        (uint32_t)((py + h) * 16 + G.gs->OffsetY), 0);
}

// Development: the slot's picture, alpha-0 pixels in magenta (TEMP).
int Ps2GsDumpTarget(const char *path, int slot)
{
   int ok;
   if (slot < 0 || slot >= TARGET_SLOTS || g_target[slot].page < 0 || !V.on) return 0;
   g_dumpAlphaKey = 1;
   ok = dump_vram(path, g_target[slot].page, g_target[slot].fbw, g_target[slot].w, g_target[slot].h);
   g_dumpAlphaKey = 0;
   return ok;
}

bool Ps2DarkRenderOpen(int width, int height, const char *title)
{
   char mode[32] = "480p", lines[16] = "448", trick[8] = "1";
   uint32_t texBase;
   (void)title;
   if (G.open) return true;

   config_get_raw("ps2_video_mode", mode, sizeof(mode));
   config_get_raw("ps2_video_height", lines, sizeof(lines));
   config_get_raw("ps2_lightmap_alpha", trick, sizeof(trick));

   G.gs = gsKit_init_global_custom(GS_QUEUE_BYTES, 64 * 1024);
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
   {
      char vu1[8] = "1";      // 0: gsKit GIF queue, no VU1 (the old path)
      config_get_raw("ps2_vu1", vu1, sizeof(vu1));
      if (atoi(vu1)) vs_init();
   }

   G.width = G.gs->Width;
   G.height = G.gs->Height;
   G.logicalW = width > 0 ? width : 640;
   G.logicalH = height > 0 ? height : 480;
   G.sx = (float)G.width / G.logicalW;
   G.sy = (float)G.height / G.logicalH;

   // CT16 display buffer, then CLUT pages, then the texture pool.
   G.displayBuffer = gsKit_vram_alloc(G.gs,
      gsKit_texture_size(G.width, G.height, GS_PSM_CT16), GSKIT_ALLOC_SYSBUFFER);
   {
      char direct[8] = "0";   // 1: display the CT32 draw buffer itself (single-buffered, flickers)
      config_get_raw("ps2_display_direct", direct, sizeof(direct));
      G.displayDirect = atoi(direct) != 0;
   }
   {
      char async[8] = "1";    // 0: wait for vblank and blit in present_frame
      config_get_raw("ps2_async_blit", async, sizeof(async));
      G.asyncBlit = atoi(async) != 0;
      if (G.asyncBlit && G.vblankHandler <= 0) {
         G.vblankHandler = AddIntcHandler(INTC_VBLANK_S, vblank_handler, 0);
         if (G.vblankHandler > 0) EnableIntc(INTC_VBLANK_S);
         else G.asyncBlit = 0;
      }
   }
   if (G.displayDirect) {
      GS_SET_DISPFB1(G.gs->ScreenBuffer[0] / 8192, G.width / 64, GS_PSM_CT32, 0, 0);
      GS_SET_DISPFB2(G.gs->ScreenBuffer[0] / 8192, G.width / 64, GS_PSM_CT32, 0, 0);
   } else {
      GS_SET_DISPFB1(G.displayBuffer / 8192, G.width / 64, GS_PSM_CT16, 0, 0);
      GS_SET_DISPFB2(G.displayBuffer / 8192, G.width / 64, GS_PSM_CT16, 0, 0);
   }
   {
      // gsKit shows the mode's full height (480 lines in 480p) even when the
      // frame buffer has 448: the GS then scans out the 32 rows below the
      // display buffer, i.e. the CLUT pages (a flickering coloured line at
      // the bottom). Show exactly the buffer's rows, centred.
      const int dh = G.height * (G.gs->MagV + 1);
      if (G.gs->DH > dh) {
         const int dx = G.gs->StartX + G.gs->StartXOffset;
         const int dy = G.gs->StartY + G.gs->StartYOffset + (G.gs->DH - dh) / 2;
         printf("[gs] display height %d -> %d\n", G.gs->DH, dh);
         GS_SET_DISPLAY1(dx, dy, G.gs->MagH, G.gs->MagV, G.gs->DW - 1, dh - 1);
         GS_SET_DISPLAY2(dx, dy, G.gs->MagH, G.gs->MagV, G.gs->DW - 1, dh - 1);
      }
   }
   printf("[gs] display DW=%d DH=%d MagH=%d MagV=%d StartY=%d+%d\n", G.gs->DW, G.gs->DH, G.gs->MagH, G.gs->MagV, G.gs->StartY, G.gs->StartYOffset);
   printf("[gs] open %dx%d mode=%s screen=0x%x display=0x%x direct=%d\n", G.width, G.height,
          mode, (unsigned)G.gs->ScreenBuffer[0], (unsigned)G.displayBuffer, G.displayDirect);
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
   {
      // Drawing environment for context 1. gsKit's OffsetX/OffsetY are
      // already in GS 12.4 fixed point (2048 << 4): vertices are
      // x * 16 + OffsetX, and XYOFFSET takes them unshifted.
      uint64_t r[12];
      r[0] = GS_SETREG_XYOFFSET_1(G.gs->OffsetX, G.gs->OffsetY);
      r[1] = GS_XYOFFSET_1;
      r[2] = GS_SETREG_SCISSOR_1(0, G.width - 1, 0, G.height - 1);
      r[3] = GS_SCISSOR_1;
      r[4] = 1;                   // PRMODECONT: attributes from PRIM
      r[5] = GS_PRMODECONT;
      r[6] = 1;                   // COLCLAMP: clamp, don't wrap
      r[7] = GS_COLCLAMP;
      r[8] = 0;                   // FBA_1 off
      r[9] = GS_FBA_1;
      r[10] = 0;                  // PABE off
      r[11] = GS_PABE;
      ad_regs(6, r);
   }
   G.fbp = G.gs->ScreenBuffer[0] / 8192;
   G.fbw = G.width / 64;
   ++g_targetGen;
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
   wait_blit();
   target_release_all();
   V.on = 0;
   if (G.vblankHandler > 0) {
      RemoveIntcHandler(INTC_VBLANK_S, G.vblankHandler);
      G.vblankHandler = 0;
   }
   gsKit_deinit_global(G.gs);
   G.gs = NULL;
   G.open = 0;
}

void Ps2DarkRenderPresent(const void *pixels, int width, int height, int rowBytes,
                       int bitDepth, const uint8_t *palette)
{
   if (!G.open) return;
   G.pending.pixels = NULL;   // this present covers any deferred rect
   uint32_t tc;
   // In a 3D scene the HUD overlay was presented already (ScrnEndFrame ->
   // RenderBackendPresentCanvasRect); this is the display device's visible
   // compatibility buffer, which the screen manager leaves empty then.
   // Skip it, but look at it every 32nd frame: once it ever holds pixels,
   // present it every frame again.
   static int s_visFrame, s_visHasPixels;
   if (G.sceneActive && g_ov.scanned && !s_visHasPixels && (++s_visFrame & 31))
      return;
   if (!G.sceneActive) clear_rect(0, 0, G.logicalW, G.logicalH, 1, 0);
   tc = perf_ticks(); ++P.canvas;
   g_canvasDrew = 0;
   draw_canvas(pixels, width, height, rowBytes, bitDepth, palette, G.sceneActive, 0, height);
   if (G.sceneActive && g_canvasDrew && !s_visHasPixels) {
      s_visHasPixels = 1;
      printf("[gs] visible canvas holds pixels during a scene: presenting it every frame\n");
   }
   P.conv += perf_ticks() - tc;
   // Scene frames are presented once, by DarkRenderEndApplicationFrame.
   if (!G.sceneActive) present_frame();
}

void Ps2DarkRenderPresentRect(const void *pixels, int width, int height, int rowBytes,
   int bitDepth, const uint8_t *palette, int x0, int y0, int x1, int y1)
{
   (void)x0; (void)x1;
   ++P.rects; P.rectArea += y1 - y0;
   // The CT32 draw buffer is redrawn every frame, so a rect update means a
   // full canvas present. Outside 3D scenes the engine sends several per
   // frame (cursor hide/show, buttons); presenting each one showed the
   // in-between states (cursor flicker) and cost a canvas upload and a vsync
   // each. Keep only the last one and present it at the end of the frame.
   if (!G.sceneActive) {
      G.pending.pixels = pixels; G.pending.width = width; G.pending.height = height;
      G.pending.rowBytes = rowBytes; G.pending.depth = bitDepth; G.pending.palette = palette;
      return;
   }
   Ps2DarkRenderPresent(pixels, width, height, rowBytes, bitDepth, palette);
}

static void present_pending(void)
{
   if (!G.pending.pixels) return;
   Ps2DarkRenderPresent(G.pending.pixels, G.pending.width, G.pending.height,
                        G.pending.rowBytes, G.pending.depth, G.pending.palette);
}

bool Ps2DarkRenderTakeResize(int *width, int *height)
{ (void)width; (void)height; return false; }
void Ps2DarkRenderBeginApplicationFrame(void) {}
void Ps2DarkRenderEndApplicationFrame(void)
{
   ++P.full;
   if (G.open && !G.sceneActive) present_pending();
   if (G.open && G.sceneActive) present_frame();
}
void Ps2DarkRenderPresentProgress(void)
{
   if (!G.open) return;
   if (G.pending.pixels && !G.sceneActive) present_pending();
   else present_frame();
}
bool Ps2DarkRenderHasDirectCanvas() { return false; }
void Ps2DarkRenderInvalidateCanvas() {}

bool Ps2DarkRenderPresentMovieFrame(const void *rgba, int width, int height, int rowBytes)
{
   // Interim path for decoded RGBA frames.  The shipping path is PSS on the
   // IPU (docs/ps2-port.md, B6), which never touches this function.
   sGsTex *t;
   vs_sync();
   int y, lines;
   if (!G.open || !rgba || width > 1024) return false;
   clear_rect(0, 0, G.logicalW, G.logicalH, 1, 0);
   for (y = 0; y < height; y += STRIP_LINES) {
      int l;
      t = strip_texture(GS_PSM_CT32);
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
