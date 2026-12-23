// Development command channel (TEMP, remove before release).
//
// When the game was started over ps2link (argv[0] "host:..."), it reads
// host:ps2cmd.txt (build-ps2/ps2cmd.txt on the PC) twice a second. The first
// line is "#<number>"; when the number changes, the other lines run once, in
// order, one batch per change. Written by tools/ps2/ps2cmd.sh.
//
// A line is an engine command (as typed in the command terminal, e.g.
// "add_hp -3"), or one of:
//   !wait <ms>                      pause before the next line
//   !pad <buttons> [ms]             hold buttons (cross,circle,square,triangle,
//                                   l1,r1,l2,r2,l3,r3,select,start,up,down,
//                                   left,right; "none" releases); 0 ms = until
//                                   the next !pad
//   !stick <lx> <ly> <rx> <ry> [ms] sticks, -1..1, y up positive
//   !release                        let go of buttons and sticks
//   !shot                           menu screen -> host:shot.ppm
//   !gsshot                         the GS frame (3D + HUD) -> host:gsshot.ppm
//   !hudcache 0|1                   HUD health shields drawn directly / cached
//   !ovscan 0|1                     overlay rows found by DMA / by the CPU
//   !vu0 0|1                        r3d point transform on the FPU / VU0
//   !fan 0|1                        world polygons as triangle lists / fans
//   !mtreuse 0|1                    lightmap draws rebuild / reuse equal passes
//   !ucab 0|1                       VIF chain written cached / through the UCAB
//   !vuraw 0|1                      VU1 vertices prepared by the EE / raw
//   !mousepoll 0|1                  game-mode mouse poll only on change / always
//   !modelkeep 0|1                  keep the last unreferenced models loaded
//   !lgdspr 0|1                     lgd3d polygon buffer in the scratchpad
//   !mddirect 0|1                   MD polygons straight into lgd3d (no r3)
//   !motcache 0|1                   cache locked motion data pointers
//   !cretvalid 0|1                  PLAYTEST creature position check
//   !cfgcache 0|1                   config lookup cache
//   !uvinline 0|1                   inline world UV loop with prefetch
//   !wrapskip 0|1                   skip unchanged texture wrapping
//   !mlvert 0|1                     vertex-major model lighting
//   !objhide 0|1                    object screen-octagon hiding test
//   !ovskip 0|1                     scan an empty HUD canvas every 4th frame
//   !earlyrej 0|1                   world polygon clip tests before the UVs
//   !mdvu 0|1                       MD model polygons projected and batched on VU1
//   !worldvu 0|1                    world polygon u/v and projection on VU1
//   !wdefer 0|1                     world polygons collected, sorted, z-tested
//   !guard 0|1                      world polygons off the screen edge left to the GS scissor
//   !widen 0|1                      world polygons drawn by the CPU 2/16 pixel wider (gaps)
//   !lminset 0|1                    lightmaps read 1/16 texel inside their border
//   !asyncms n                      frames with more work than n ms present without vsync wait
//   !mdlist 0|1                     whole MD models from baked lists (no BSP walk)
//   !psum 0|1                       portal summaries taken while the cell's points are cached
//   !wr 0|1                         baked world polygons (ptdrawhw.c ps2wr_*)
//   !mmfast 0|1|2                   creature meshes on the PS2 path (2: both, mf:bad* counts)
//   !mftri 0|1                      mesh triangles straight from the point/uv/colour arrays
//   !mmwfast 0|1                    mesh weighted vertices with the polynomial sine
//   !r3objfast 0|1|2                world-parent segment transform (2: compare, r3:o*)
//   !cretjc 0|1                     creature looked up once per mesh model
//   !mlvu0 0|1|2                    light kernel on VU0 (2: compare with the C loop)
//   !mlsoa 0|1                      mesh lights turned into segment space on VU0
//   !diag 0|1                       TEMP zones and per-second reports (0: "[gs] frames" only)
//   !poll ms                        read host:ps2cmd.txt every ms (default 2000; costs the game time);
//                                   without a new batch for 30 s only every 5th time
//   !pc 0|1                         cache miss counters of traversal and world draw ([pc], [pcz], [zdm])
//   !async3d 0|1                    frames that drew a 3D scene present without vsync wait
//   !attcache 0|1                   belt/alt attachments per object cached (drkrutil.cpp)
//   !alphacache 0|1                 the alpha render property per object cached
//   !osm                            script modules: guest memory, heap blocks, messages
//   !osmfast 0|1                    script interpreter: decode code once (osm32fast.cpp)
//   !leakcls bytes                  leak finder for that slab size class (0: off)
//   !skyz 0|1|2                     sky: far-z marks + the port's cube (0: engine, per sky
//                                   polygon; 2: marks + the engine's cube)
//   !aim strength speed             aim assist of the bow (0..2, default 1) and the stick's
//                                   speed while it is up (default 1)
//   !hitch ms                       [hitch] report for frames of at least ms (0: off)
//   !census                         memory census now ([mem] lines)
//   !mlbuf 0|1                      mesh lighting output in a fixed buffer
//   !mtbatch 0|1                    world polygons batched per texture pair on VU1
//   !propframe 0|1                  flush the render property cache every frame
//   !propcache 0|1                  cache ObjHasRefs/ObjRenderType per frame
//   !pgcache 0|1                    cached particle group list, idle groups every 4th frame
//   !wbounds 0|1                    object screen bounds from the world bbox
//   !sphfar 0|1                     sphere casts: edges out of reach skip the exact (double) test
//   !texbudget KB                   EE memory textures may hold (0 = no limit)
//   !sndskip 0|1                    skip re-propagating sounds nothing moved for
//   !sndtone 0|1                    replace the sound mix by a 440 Hz tone
//   !sleep ms                       block the game thread (DelayThread)
//   !spin ms                        busy-loop the game thread (no DMA)
//   !padclose                       close both pad ports (experiment)
//   !spinpause n                    delay between register polls in GS waits
//   !rele 0|1                       DMAC release cycle (D_CTRL.RELE), prints D_CTRL
// Results go to stdout as "[cmd] ..." lines (ps2link console).

extern "C" int DelayThread(int microseconds);
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <command.h>
#include <ps2zone.h>

extern "C" int Ps2LaunchedFromHost(void);   // ps2_main.cpp
extern "C" int Ps2PadSetButtons(const char *names);
extern "C" void Ps2OsmReport(void);   // osm32mod.cpp
extern "C" void Ps2OsmFast(int on);
extern "C" void Ps2LeakSetClass(unsigned bytes);   // ps2_alloc.c
extern "C" int g_ps2SkyZ;                          // ptdrawhw.c
extern "C" int g_ps2HitchMs;                       // ps2_watchdog.c
extern "C" void Ps2AimSet(float strength, float speed);
extern "C" void Ps2MemCensus(void);                // ps2_alloc.c
extern "C" void *Ps2MallocFrom(size_t n, void *ra);   // ps2_alloc.c
extern "C" unsigned g_ps2TexBudget, g_ps2TexBytes;   // legacy_textures.cpp
extern "C" void Ps2PadSetSticks(int on, float lx, float ly, float rx, float ry);
extern "C" int Ps2GsDumpCanvas(const char *path);
extern "C" int Ps2GsDumpScreen(const char *path);
extern "C" int Ps2GsDumpTarget(const char *path, int slot);
extern "C" int g_ps2HudCache;   // inv_rend.c
extern "C" int g_ovScanCpu;     // gs_backend.c
extern "C" int g_ps2Vu0Xform;   // r3d xfrmproj.c
extern "C" int g_ps2Vu0Code;    // r3d xfrmproj.c
extern "C" int g_ps2Sprites;    // gs_backend.c
extern "C" int g_ps2PgSprites;  // pgroup.c
extern "C" int g_ps2PgLight;    // rendobj.cpp
extern "C" int g_ps2MmFast;     // mm render.c
extern "C" int g_ps2MmTri;      // mm render.c
extern "C" int g_ps2MlVu0;      // mlight.c
extern "C" int g_ps2MmWFast;    // mm xformseg.c
extern "C" int g_ps2R3ObjFast;  // r3d object.c
extern "C" int g_ps2CretJointCache;   // creature.cpp
extern "C" int g_ps2MlSoa;      // mlight.c
extern "C" int g_ps2ZoneOn;     // ps2_watchdog.c (TEMP zones and reports)
extern "C" int g_ps2PcOn;       // portal.c
extern "C" int g_ps2Async3d;    // gs_backend.c
extern "C" int g_ps2AttCache;   // src/dark/drkrutil.cpp
extern "C" int g_ps2AlphaCache; // src/render/rendprop.cpp
extern "C" int g_ps2SphFar;     // src/render/sphrcst.cpp
static unsigned g_pollMs = 2000; // !poll: how often host:ps2cmd.txt is read (~7 ms each)
static uint64_t g_batchAt;       // when the last batch came: seldom read without one
extern "C" int g_ps2Vu0Clip;    // r3d xfrmproj.c
extern "C" int g_ps2WorldFan;   // gs_backend.c
extern "C" int g_ps2MtReuse;    // gs_backend.c
extern "C" int g_ps2VifUcab;    // gs_backend.c
extern "C" int g_ps2VuRaw;      // gs_backend.c
extern "C" int g_ps2MousePollAlways;   // libsrc/ui/event.c
extern "C" int g_ps2ModelKeep;   // src/render/objmodel.c
extern int g_ps2SndSkip;   // src/sound/psndinst.cpp
extern "C" int g_ps2WorldBounds;   // src/render/rendobj.cpp
extern "C" int g_ps2PgCache;   // src/render/pgrpprop.cpp
extern "C" int g_ps2PropCache;   // src/render/rendprop.cpp
extern "C" int g_ps2MdDirect;   // libsrc/md/render.c
extern "C" int g_ps2MotDataCache;   // src/motion/motdmnge.c
extern "C" int g_ps2CretValidate;   // src/motion/creature.cpp
extern "C" int g_ps2CfgCache;   // libsrc/config/config.c
extern "C" int g_ps2UvInline;   // src/portal/ptdrawhw.c
extern "C" int g_ps2WrapSkip;   // libsrc/lgd3d/legacy_driver.cpp
extern "C" int g_ps2MlVertexMajor;   // src/render/mlight.c
extern "C" int g_ps2ObjHide;   // src/portal/portal.c
extern "C" int g_ps2OvSkip;   // libsrc/lgd3d/ps2/gs_backend.c
extern "C" int g_ps2EarlyReject;   // src/portal/ptdrawhw.c
extern "C" int g_ps2MdVu;          // libsrc/lgd3d/ps2/gs_backend.c
extern "C" int g_ps2WorldVu;       // libsrc/lgd3d/ps2/gs_backend.c
extern "C" int g_ps2WorldDefer;    // src/portal/ptdrawhw.c
extern "C" int g_ps2GuardBand;     // src/portal/ptdrawhw.c
extern "C" int g_ps2Widen;         // src/portal/ptdrawhw.c
extern "C" int g_ps2LmInset;       // src/portal/porthw.c
extern "C" int g_ps2AsyncMs;       // libsrc/lgd3d/ps2/gs_backend.c
extern "C" int g_ps2MdList;        // libsrc/md/render.c
extern "C" int g_ps2PortalSum;     // src/portal/portal.c
extern "C" int g_ps2Wr;            // src/portal/ptdrawhw.c
extern "C" int g_ps2MmLightBuf;    // libsrc/mm/xformseg.c
extern "C" int g_ps2MtBatch;   // libsrc/lgd3d/ps2/gs_backend.c
extern "C" int g_ps2PropFrame;   // src/render/rendprop.cpp
extern "C" void Ps2LgdSetSpr(int on);   // libsrc/lgd3d/legacy_primitives.c
extern "C" int g_ps2SndTone;   // libsrc/sound/ps2_audsrv.cpp
extern "C" int g_ps2SpinPause;   // gs_backend.c
extern "C" void Ps2PadCloseAll(void);   // libsrc/input/ps2_gamepad.cpp

namespace
{
bool g_busy;
bool g_seen;            // first read only notes the batch number
long g_seq = -1;
std::vector<std::string> g_lines;
size_t g_next;
unsigned long long g_now, g_readAt, g_waitUntil, g_padUntil, g_stickUntil;

unsigned long long NowMs()
{
   unsigned c;
   __asm__ volatile("mfc0 %0, $9" : "=r"(c));
   static unsigned long long cycles;
   static unsigned last;
   static bool init;
   if (!init) { last = c; init = true; }
   cycles += (unsigned)(c - last);   // called every frame: no double wrap
   last = c;
   return cycles / 294912ull;
}

void ReadFile()
{
   FILE *f = std::fopen("host:ps2cmd.txt", "r");
   if (!f) return;
   char line[512];
   long seq = -1;
   std::vector<std::string> lines;
   while (std::fgets(line, sizeof line, f)) {
      size_t n = std::strlen(line);
      while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
      if (seq < 0) {
         if (line[0] != '#') break;
         seq = std::strtol(line + 1, nullptr, 10);
         continue;
      }
      lines.emplace_back(line);
   }
   std::fclose(f);
   if (seq < 0 || seq == g_seq) return;
   g_seq = seq;
   if (!g_seen) {        // left over from an earlier run
      g_seen = true;
      std::printf("[cmd] channel ready (batch %ld already done)\n", seq);
      return;
   }
   g_lines = lines;
   g_next = 0;
   g_waitUntil = 0;
   g_batchAt = g_now;
   std::printf("[cmd] batch %ld: %u lines\n", seq, (unsigned)lines.size());
}

void RunLine(const std::string &s)
{
   const char *p = s.c_str();
   while (*p == ' ' || *p == '\t') ++p;
   if (!*p || (p[0] == '/' && p[1] == '/')) return;
   if (*p != '!') {
      std::printf("[cmd] > %s\n", p);
      const char *r = CommandExecute(p);
      std::printf("[cmd] = %s\n", r ? r : "ok");
      return;
   }
   char op[16] = "", a[128] = "";
   float v[5] = {0, 0, 0, 0, 0};
   if (std::sscanf(p, "!%15s", op) != 1) return;
   if (!std::strcmp(op, "wait")) {
      g_waitUntil = g_now + std::strtoul(p + 5, nullptr, 10);
   } else if (!std::strcmp(op, "pad")) {
      unsigned ms = 0;
      std::sscanf(p, "!pad %127s %u", a, &ms);
      if (!Ps2PadSetButtons(std::strcmp(a, "none") ? a : ""))
         std::printf("[cmd] unknown button in '%s'\n", a);
      g_padUntil = ms ? g_now + ms : 0;
      std::printf("[cmd] pad %s %u ms\n", a, ms);
   } else if (!std::strcmp(op, "stick")) {
      int n = std::sscanf(p, "!stick %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4]);
      if (n < 4) { std::printf("[cmd] !stick needs lx ly rx ry [ms]\n"); return; }
      Ps2PadSetSticks(1, v[0], v[1], v[2], v[3]);
      g_stickUntil = n == 5 && v[4] > 0 ? g_now + (unsigned)v[4] : 0;
      std::printf("[cmd] stick %.2f %.2f %.2f %.2f\n", (double)v[0], (double)v[1],
                  (double)v[2], (double)v[3]);
   } else if (!std::strcmp(op, "shot")) {
      // The menu screen (or the mission's HUD overlay) as host:shot.ppm.
      std::printf("[cmd] shot %s\n", Ps2GsDumpCanvas("host:shot.ppm") ? "written" : "failed");
   } else if (!std::strcmp(op, "gsshot")) {
      // What the GS drew (3D and HUD) as host:gsshot.ppm.
      std::printf("[cmd] gsshot %s\n", Ps2GsDumpScreen("host:gsshot.ppm") ? "written" : "failed");
   } else if (!std::strcmp(op, "tgtshot")) {
      // The HUD render target (slot 0) as host:tgtshot.ppm, alpha 0 magenta.
      std::printf("[cmd] tgtshot %s\n", Ps2GsDumpTarget("host:tgtshot.ppm", 0) ? "written" : "failed");
   } else if (!std::strcmp(op, "hudcache")) {
      g_ps2HudCache = std::atoi(p + 9);
      std::printf("[cmd] hudcache %d\n", g_ps2HudCache);
   } else if (!std::strcmp(op, "sndtone")) {
      g_ps2SndTone = std::atoi(p + 8);
      std::printf("[cmd] sound tone %d\n", g_ps2SndTone);
   } else if (!std::strcmp(op, "spin")) {
      const unsigned ms = std::strtoul(p + 5, nullptr, 10);
      std::printf("[cmd] game thread spins %u ms\n", ms);
      unsigned t0, t;
      __asm__ volatile("mfc0 %0, $9" : "=r"(t0));
      do { __asm__ volatile("mfc0 %0, $9" : "=r"(t)); } while ((t - t0) / 294912u < ms);
   } else if (!std::strcmp(op, "padclose")) {
      Ps2PadCloseAll();
   } else if (!std::strcmp(op, "spinpause")) {
      g_ps2SpinPause = std::atoi(p + 10);
      std::printf("[cmd] spin pause %d\n", g_ps2SpinPause);
   } else if (!std::strcmp(op, "rele")) {
      volatile unsigned *dctrl = (volatile unsigned *)0x1000E000;
      const unsigned old = *dctrl;
      *dctrl = std::atoi(p + 5) ? (old | 2u) : (old & ~2u);
      std::printf("[cmd] D_CTRL %08x -> %08x\n", old, *dctrl);
   } else if (!std::strcmp(op, "sleep")) {
      unsigned ms = std::strtoul(p + 6, nullptr, 10);
      std::printf("[cmd] game thread sleeps %u ms\n", ms);
      for (; ms >= 100; ms -= 100) DelayThread(100 * 1000);
   } else if (!std::strcmp(op, "lgdspr")) {
      Ps2LgdSetSpr(std::atoi(p + 7));
      std::printf("[cmd] lgd3d polygon buffer in %s\n", std::atoi(p + 7) ? "scratchpad" : "RAM");
   } else if (!std::strcmp(op, "propframe")) {
      g_ps2PropFrame = std::atoi(p + 10);
      std::printf("[cmd] property cache per frame %d\n", g_ps2PropFrame);
   } else if (!std::strcmp(op, "mtbatch")) {
      g_ps2MtBatch = std::atoi(p + 8);
      std::printf("[cmd] world polygon batching %d\n", g_ps2MtBatch);
   } else if (!std::strcmp(op, "mlbuf")) {
      g_ps2MmLightBuf = std::atoi(p + 6);
      std::printf("[cmd] mesh light buffer %d\n", g_ps2MmLightBuf);
   } else if (!std::strcmp(op, "vu0code")) {
      g_ps2Vu0Code = std::atoi(p + 8);
      std::printf("[cmd] clip codes in the VU0 loop %d\n", g_ps2Vu0Code);
   } else if (!std::strcmp(op, "vu0clip")) {
      g_ps2Vu0Clip = std::atoi(p + 8);
      std::printf("[cmd] VU0 CLIP codes %d\n", g_ps2Vu0Clip);
   } else if (!std::strcmp(op, "pglight")) {
      g_ps2PgLight = std::atoi(p + 8);
      std::printf("[cmd] particle group lighting %d\n", g_ps2PgLight);
   } else if (!std::strcmp(op, "sphfar")) {
      g_ps2SphFar = std::atoi(p + 7);
      std::printf("[cmd] sphere casts sort out far edges %d\n", g_ps2SphFar);
   } else if (!std::strcmp(op, "mmfast")) {
      g_ps2MmFast = std::atoi(p + 7);
      std::printf("[cmd] mesh fast path %d\n", g_ps2MmFast);
   } else if (!std::strcmp(op, "mftri")) {
      g_ps2MmTri = std::atoi(p + 6);
      std::printf("[cmd] mesh triangle blocks %d\n", g_ps2MmTri);
   } else if (!std::strcmp(op, "mlvu0")) {
      g_ps2MlVu0 = std::atoi(p + 6);
      std::printf("[cmd] VU0 lighting %d\n", g_ps2MlVu0);
   } else if (!std::strcmp(op, "mmwfast")) {
      g_ps2MmWFast = std::atoi(p + 8);
      std::printf("[cmd] fast weighted points %d\n", g_ps2MmWFast);
   } else if (!std::strcmp(op, "r3objfast")) {
      g_ps2R3ObjFast = std::atoi(p + 10);
      std::printf("[cmd] world-parent segment transform %d\n", g_ps2R3ObjFast);
   } else if (!std::strcmp(op, "cretjc")) {
      g_ps2CretJointCache = std::atoi(p + 7);
      std::printf("[cmd] creature joint cache %d\n", g_ps2CretJointCache);
   } else if (!std::strcmp(op, "mlsoa")) {
      g_ps2MlSoa = std::atoi(p + 6);
      std::printf("[cmd] mesh lights on VU0 per segment %d\n", g_ps2MlSoa);
   } else if (!std::strcmp(op, "diag")) {
      g_ps2ZoneOn = std::atoi(p + 5);
      std::printf("[cmd] zones and reports %d\n", g_ps2ZoneOn);
   } else if (!std::strcmp(op, "poll")) {
      int ms = std::atoi(p + 5);
      g_pollMs = ms < 100 ? 100 : (unsigned)ms;
      std::printf("[cmd] command file read every %u ms\n", g_pollMs);
   } else if (!std::strcmp(op, "pc")) {
      g_ps2PcOn = std::atoi(p + 3);
      std::printf("[cmd] cache miss counters %d\n", g_ps2PcOn);
   } else if (!std::strcmp(op, "async3d")) {
      g_ps2Async3d = std::atoi(p + 8);
      std::printf("[cmd] async present in 3D scenes %d\n", g_ps2Async3d);
   } else if (!std::strcmp(op, "attcache")) {
      g_ps2AttCache = std::atoi(p + 9);
      std::printf("[cmd] attachment cache %d\n", g_ps2AttCache);
   } else if (!std::strcmp(op, "osm")) {
      Ps2OsmReport();
   } else if (!std::strcmp(op, "osmfast")) {
      Ps2OsmFast(std::atoi(p + 8));
   } else if (!std::strcmp(op, "leakcls")) {
      Ps2LeakSetClass((unsigned)std::atoi(p + 8));
   } else if (!std::strcmp(op, "census")) {
      Ps2MemCensus();
   } else if (!std::strcmp(op, "skyz")) {
      g_ps2SkyZ = std::atoi(p + 5);
      std::printf("[cmd] sky far-z pass %d\n", g_ps2SkyZ);
   } else if (!std::strcmp(op, "aim")) {
      float strength = 1.0f, speed = 1.0f;
      std::sscanf(p + 4, "%f %f", &strength, &speed);
      Ps2AimSet(strength, speed);
      std::printf("[cmd] aim assist %.2f, stick speed %.2f\n", strength, speed);
   } else if (!std::strcmp(op, "hitch")) {
      g_ps2HitchMs = std::atoi(p + 6);
      std::printf("[cmd] hitch report from %d ms\n", g_ps2HitchMs);
   } else if (!std::strcmp(op, "alphacache")) {
      g_ps2AlphaCache = std::atoi(p + 11);
      std::printf("[cmd] alpha property cache %d\n", g_ps2AlphaCache);
   } else if (!std::strcmp(op, "pgsprites")) {
      g_ps2PgSprites = std::atoi(p + 10);
      std::printf("[cmd] particle group sprites %d\n", g_ps2PgSprites);
   } else if (!std::strcmp(op, "sprites")) {
      g_ps2Sprites = std::atoi(p + 8);
      std::printf("[cmd] particle sprites %d\n", g_ps2Sprites);
   } else if (!std::strcmp(op, "wr")) {
      g_ps2Wr = std::atoi(p + 3);
      std::printf("[cmd] baked world %d\n", g_ps2Wr);
   } else if (!std::strcmp(op, "psum")) {
      g_ps2PortalSum = std::atoi(p + 5);
      std::printf("[cmd] portal summaries %d\n", g_ps2PortalSum);
   } else if (!std::strcmp(op, "mdlist")) {
      g_ps2MdList = std::atoi(p + 7);
      std::printf("[cmd] md list %d\n", g_ps2MdList);
   } else if (!std::strcmp(op, "asyncms")) {
      g_ps2AsyncMs = std::atoi(p + 8);
      std::printf("[cmd] async present above %d ms\n", g_ps2AsyncMs);
   } else if (!std::strcmp(op, "guard")) {
      g_ps2GuardBand = std::atoi(p + 6);
      std::printf("[cmd] guard band %d\n", g_ps2GuardBand);
   } else if (!std::strcmp(op, "widen")) {
      g_ps2Widen = std::atoi(p + 6);
      std::printf("[cmd] widen %d\n", g_ps2Widen);
   } else if (!std::strcmp(op, "lminset")) {
      g_ps2LmInset = std::atoi(p + 8);
      std::printf("[cmd] lightmap inset %d\n", g_ps2LmInset);
   } else if (!std::strcmp(op, "wdefer")) {
      g_ps2WorldDefer = std::atoi(p + 7);
      std::printf("[cmd] world defer %d\n", g_ps2WorldDefer);
   } else if (!std::strcmp(op, "worldvu")) {
      g_ps2WorldVu = std::atoi(p + 8);
      std::printf("[cmd] world u/v on VU1 %d\n", g_ps2WorldVu);
   } else if (!std::strcmp(op, "mdvu")) {
      g_ps2MdVu = std::atoi(p + 5);
      std::printf("[cmd] MD models on VU1 %d\n", g_ps2MdVu);
   } else if (!std::strcmp(op, "earlyrej")) {
      g_ps2EarlyReject = std::atoi(p + 9);
      std::printf("[cmd] early polygon reject %d\n", g_ps2EarlyReject);
   } else if (!std::strcmp(op, "ovskip")) {
      g_ps2OvSkip = std::atoi(p + 7);
      std::printf("[cmd] HUD canvas scan skip %d\n", g_ps2OvSkip);
   } else if (!std::strcmp(op, "objhide")) {
      g_ps2ObjHide = std::atoi(p + 8);
      std::printf("[cmd] object hiding test %d\n", g_ps2ObjHide);
   } else if (!std::strcmp(op, "mlvert")) {
      g_ps2MlVertexMajor = std::atoi(p + 7);
      std::printf("[cmd] vertex-major lighting %d\n", g_ps2MlVertexMajor);
   } else if (!std::strcmp(op, "wrapskip")) {
      g_ps2WrapSkip = std::atoi(p + 9);
      std::printf("[cmd] skip unchanged wrapping %d\n", g_ps2WrapSkip);
   } else if (!std::strcmp(op, "uvinline")) {
      g_ps2UvInline = std::atoi(p + 9);
      std::printf("[cmd] inline world uv %d\n", g_ps2UvInline);
   } else if (!std::strcmp(op, "cfgcache")) {
      g_ps2CfgCache = std::atoi(p + 9);
      std::printf("[cmd] config lookup cache %d\n", g_ps2CfgCache);
   } else if (!std::strcmp(op, "cretvalid")) {
      g_ps2CretValidate = std::atoi(p + 10);
      std::printf("[cmd] creature position check %d\n", g_ps2CretValidate);
   } else if (!std::strcmp(op, "motcache")) {
      g_ps2MotDataCache = std::atoi(p + 9);
      std::printf("[cmd] motion data cache %d\n", g_ps2MotDataCache);
   } else if (!std::strcmp(op, "mddirect")) {
      g_ps2MdDirect = std::atoi(p + 9);
      std::printf("[cmd] md direct %d\n", g_ps2MdDirect);
   } else if (!std::strcmp(op, "propcache")) {
      g_ps2PropCache = std::atoi(p + 10);
      std::printf("[cmd] render property cache %d\n", g_ps2PropCache);
   } else if (!std::strcmp(op, "pgcache")) {
      g_ps2PgCache = std::atoi(p + 8);
      std::printf("[cmd] particle group cache %d\n", g_ps2PgCache);
   } else if (!std::strcmp(op, "texbudget")) {
      g_ps2TexBudget = static_cast<unsigned>(std::atoi(p + 10)) << 10;
      std::printf("[cmd] texture budget %u KB (textures hold %u KB)\n",
                  g_ps2TexBudget >> 10, g_ps2TexBytes >> 10);
   } else if (!std::strcmp(op, "wbounds")) {
      g_ps2WorldBounds = std::atoi(p + 8);
      std::printf("[cmd] world bounds %d\n", g_ps2WorldBounds);
   } else if (!std::strcmp(op, "sndskip")) {
      g_ps2SndSkip = std::atoi(p + 8);
      std::printf("[cmd] sound skip %d\n", g_ps2SndSkip);
   } else if (!std::strcmp(op, "modelkeep")) {
      g_ps2ModelKeep = std::atoi(p + 10);
      std::printf("[cmd] model keep %d\n", g_ps2ModelKeep);
   } else if (!std::strcmp(op, "mousepoll")) {
      g_ps2MousePollAlways = std::atoi(p + 10);
      std::printf("[cmd] mouse poll always %d\n", g_ps2MousePollAlways);
   } else if (!std::strcmp(op, "vuraw")) {
      g_ps2VuRaw = std::atoi(p + 6);
      std::printf("[cmd] vu raw %d\n", g_ps2VuRaw);
   } else if (!std::strcmp(op, "ucab")) {
      g_ps2VifUcab = std::atoi(p + 5);
      std::printf("[cmd] vif ucab %d\n", g_ps2VifUcab);
   } else if (!std::strcmp(op, "mtreuse")) {
      g_ps2MtReuse = std::atoi(p + 8);
      std::printf("[cmd] mt reuse %d\n", g_ps2MtReuse);
   } else if (!std::strcmp(op, "fan")) {
      g_ps2WorldFan = std::atoi(p + 4);
      std::printf("[cmd] world fan %d\n", g_ps2WorldFan);
   } else if (!std::strcmp(op, "vu0")) {
      g_ps2Vu0Xform = std::atoi(p + 4);
      std::printf("[cmd] vu0 xform %d\n", g_ps2Vu0Xform);
   } else if (!std::strcmp(op, "ovscan")) {
      g_ovScanCpu = std::atoi(p + 7);
      std::printf("[cmd] ovscan cpu=%d\n", g_ovScanCpu);
   } else if (!std::strcmp(op, "release")) {
      Ps2PadSetButtons("");
      Ps2PadSetSticks(0, 0, 0, 0, 0);
      g_padUntil = g_stickUntil = 0;
   } else {
      std::printf("[cmd] unknown '%s'\n", p);
   }
}
}

// Called at the start of every frame (loopdisp.cpp, kMsgBeginFrame).
extern "C" void Ps2CmdPoll(void)
{
   if (g_busy || !Ps2LaunchedFromHost()) return;
   g_busy = true;
   g_now = NowMs();
   if (g_now >= g_readAt) {
      g_readAt = g_now + (g_now - g_batchAt < 30000 ? g_pollMs : 5 * g_pollMs);
      PS2_ZONE_BEGIN(zcp);   // TEMP: what the channel costs the game
      ReadFile();
      PS2_ZONE_END(zcp, "lp:cmdpoll");
   }
   if (g_padUntil && g_now >= g_padUntil) { Ps2PadSetButtons(""); g_padUntil = 0; }
   if (g_stickUntil && g_now >= g_stickUntil) { Ps2PadSetSticks(0, 0, 0, 0, 0); g_stickUntil = 0; }
   while (g_next < g_lines.size() && g_now >= g_waitUntil)
      RunLine(g_lines[g_next++]);
   g_busy = false;
}

// TEMP: operator new passes the code that called it to the allocator, so
// the leak finder (!leakcls) names the caller instead of operator new.
// Out of memory ends the program, as the library's operator new did
// (std::bad_alloc is never caught).
extern "C" void Ps2FatalScreen(const char *what, unsigned bytes);   // ps2_main.cpp

void *operator new(std::size_t n)
{
   void *p = Ps2MallocFrom(n ? n : 1, __builtin_return_address(0));
   if (!p)
   {
      std::printf("[mem] operator new(%u) failed\n", (unsigned)n);
      Ps2FatalScreen("out of memory", (unsigned)n);
      std::abort();
   }
   return p;
}

void *operator new[](std::size_t n)
{
   void *p = Ps2MallocFrom(n ? n : 1, __builtin_return_address(0));
   if (!p)
   {
      std::printf("[mem] operator new[](%u) failed\n", (unsigned)n);
      Ps2FatalScreen("out of memory", (unsigned)n);
      std::abort();
   }
   return p;
}
