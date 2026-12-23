// PC test: ray and sphere casts of the PS2 build (single precision, quick
// edge test) against the versions before, on the user's own levels.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <cfenv>
#include <vector>
#include <chrono>
#include <csignal>
#include <unistd.h>
#include <lg.h>
#include <matrix.h>
#include <wr.h>
#include <wrbsp.h>
#include <port.h>
#include <sphrcst.h>
#include <sphrcsts.h>
#include <timings.h>

extern "C" {
PortalCell *wr_cell[32768]; int wr_num_cells;
wrBspNode *g_wrBspTree; int g_wrBspTreeSize;
extern int g_ps2SphFar;
bool old_PortalRaycast(Location *, Location *, Location *, int);
bool old_PortalRaycastRefs(Location *, Location *, Location *, int);
int old_SphrSpherecastStatic(Location *, Location *, mxs_real, uchar);
int old_ComputeCellForLocation(Location *);
extern int old_PortalRaycastPlane, old_PortalRaycastCell; extern float old_PortalRaycastTime;
extern int old_PortalRaycastRefCount, old_PortalRaycastRef[];
extern sSphrContact old_gaSphrContact[]; extern sSphrContactData old_gaSphrContactData[];
extern int old_gSphrContactCount, old_gSphrContactDataCount, old_gSphrCellCount, old_gaSphrCellsReached[];
int config_is_defined(const char *) { return 0; }
extern int PortalRaycastRefCount, PortalRaycastRef[];
}
static std::vector<mxs_vector> lights; extern "C" { long g_exact_edges; }
#define exact_edges g_exact_edges
extern "C" int g_ps2ZoneOn; int g_ps2ZoneOn = 1;
extern "C" void Ps2ZoneAddAt(int *slot, const char *, unsigned, unsigned n) { exact_edges += n; }

static uint32_t seed = 1;
static uint32_t rnd() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static float rf(float a, float b) { return a + (b - a) * (rnd() % 1000003) / 1000003.0f; }

static void load(const char *path)
{
   FILE *f = fopen(path, "rb"); if (!f) { perror(path); exit(1); }
   auto rd = [&](void *p, size_t n) { if (n && fread(p, n, 1, f) != 1) { puts("short"); exit(1); } };
   rd(&wr_num_cells, 4);
   for (int c = 0; c < wr_num_cells; ++c) {
      int h[8]; float s[4]; rd(h, 32); rd(s, 16);
      PortalCell *p = wr_cell[c] = (PortalCell *)calloc(1, sizeof(PortalCell));
      p->num_vertices = h[0]; p->num_polys = h[1]; p->num_render_polys = h[2]; p->num_portal_polys = h[3]; p->num_planes = h[4];
      p->medium = h[6]; p->sphere_center.x = s[0]; p->sphere_center.y = s[1]; p->sphere_center.z = s[2]; p->sphere_radius = s[3];
      p->vpool = (Vertex *)malloc(12 * h[0] + 1); rd(p->vpool, 12 * h[0]);
      p->poly_list = (PortalPolygonCore *)malloc(8 * h[1] + 1); rd(p->poly_list, 8 * h[1]);
      p->portal_poly_list = p->poly_list + p->num_polys - p->num_portal_polys;
      p->plane_list = (PortalPlane *)malloc(16 * h[4] + 1); rd(p->plane_list, 16 * h[4]);
      int k = (h[5] + 3) & ~3; p->vertex_list = (uchar *)malloc(k + 1); rd(p->vertex_list, k);
      p->light_indices = (ushort *)malloc(2 * h[7] + 2); std::vector<int> li(h[7]); rd(li.data(), 4 * h[7]);
      for (int i = 0; i < h[7]; ++i) p->light_indices[i] = li[i];
   }
   int ne; rd(&ne, 4); PortalPlane *ex = new PortalPlane[ne + 1]; rd(ex, 16 * ne);
   rd(&g_wrBspTreeSize, 4); g_wrBspTree = new wrBspNode[g_wrBspTreeSize];
   for (int i = 0; i < g_wrBspTreeSize; ++i) {
      int n[5]; rd(n, 20); wrBspNode *w = &g_wrBspTree[i]; w->parent_index = n[0];
      w->plane = n[1] == -1 ? (n[2] == -1 ? NULL : &ex[n[2]]) : &wr_cell[n[1]]->plane_list[n[2]];
      w->inside_index = n[3]; w->outside_index = n[4];
   }
   int nl; rd(&nl, 4); lights.resize(nl); rd(lights.data(), 12 * nl); fclose(f);
}

static void loc(Location *l, float x, float y, float z) { MakeLocation(l, x, y, z); }
static void loc(Location *l, const mxs_vector &v) { MakeLocation(l, v.x, v.y, v.z); }

// a point inside of a random cell, now and then close to a corner, an edge or a plane
static mxs_vector point(int *cell)
{
   for (;;) {
      int c = rnd() % wr_num_cells; PortalCell *p = wr_cell[c]; mxs_vector v = {{0, 0, 0}}; float w = 0;
      if (!p->num_vertices) continue;
      for (int i = 0; i < p->num_vertices; ++i) { float a = rf(0, 1); a *= a; if (rnd() % 6 == 0) a *= 50; v.x += a * p->vpool[i].x; v.y += a * p->vpool[i].y; v.z += a * p->vpool[i].z; w += a; }
      if (w <= 0) continue;
      v.x /= w; v.y /= w; v.z /= w;
      int k = rnd() % 8;
      if (k == 0) { v.x = floorf(v.x * 2) / 2; v.y = floorf(v.y * 2) / 2; }                     // on the grid
      if (k == 1 && p->num_planes) { PortalPlane *q = &p->plane_list[rnd() % p->num_planes];     // just above a plane
         float d = v.x * q->normal.x + v.y * q->normal.y + v.z * q->normal.z + q->plane_constant - rf(0.0005f, 0.02f);
         v.x -= d * q->normal.x; v.y -= d * q->normal.y; v.z -= d * q->normal.z; }
      Location l; loc(&l, v); if (old_ComputeCellForLocation(&l) == CELL_INVALID) continue;
      *cell = l.cell; return v;
   }
}
static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static const char *g_lev; static long g_it;
static void hang(int) { printf("HANG %s it %ld\n", g_lev, g_it); _exit(1); }

static long total, tie, differ, unexplained, refdiff, celldiff;
static void rays(long n)
{
   for (g_it = 0; g_it < n; ++g_it) {
      int c; mxs_vector a = point(&c), b; int kind = rnd() % 6, zero = rnd() & 1;
      if (kind == 0 && !lights.empty()) { b = lights[rnd() % lights.size()]; zero = 0; }
      else if (kind == 1) { int d; b = point(&d); }
      else if (kind == 2) { b = a; b.z -= rf(0.01f, 12); }
      else if (kind == 3) { b = a; b.el[rnd() % 2] += rf(-40, 40); }
      else if (kind == 4) { b = a; b.x += rf(-2, 2); b.y += rf(-2, 2); b.z += rf(-.5f, .5f); }
      else { b = a; b.x += rf(-100, 100); b.y += rf(-100, 100); b.z += rf(-20, 20); }
      Location s, e, h1, h2; loc(&s, a); loc(&e, b);
      if (rnd() & 1) { s.cell = c; s.hint = c; }
      Location s2 = s, e2 = e; memset(&h1, 0, sizeof h1); h2 = h1;
      alarm(5);
      bool r1 = old_PortalRaycast(&s, &e, &h1, zero), r2 = PortalRaycast(&s2, &e2, &h2, zero);
      ++total;
      if (ComputeCellForLocation(&s2) != old_ComputeCellForLocation(&s)) ++celldiff;
      const bool same = r1 == r2 && (r1 || (fabsf(h1.vec.x - h2.vec.x) < .002f && fabsf(h1.vec.y - h2.vec.y) < .002f && fabsf(h1.vec.z - h2.vec.z) < .002f));
      if (!same) {
         ++differ;
         // Does the old version give the new answer for a ray moved by up to 0.002?
         bool ok = false;
         for (int t = 0; t < 400 && !ok; ++t) {
            Location s3, e3, h3; float m = t < 200 ? .0005f : .002f;
            loc(&s3, a.x + rf(-m, m), a.y + rf(-m, m), a.z + rf(-m, m)); loc(&e3, b.x + rf(-m, m), b.y + rf(-m, m), b.z + rf(-m, m));
            bool r3 = old_PortalRaycast(&s3, &e3, &h3, zero);
            ok = r3 == r2 && (r3 || (fabsf(h3.vec.x - h2.vec.x) < .02f && fabsf(h3.vec.y - h2.vec.y) < .02f && fabsf(h3.vec.z - h2.vec.z) < .02f));
         }
         if (!ok) { ++unexplained; if (unexplained <= 6) printf("  ? %s it %ld kind %d zero %d: (%.4f %.4f %.4f)->(%.4f %.4f %.4f) old %d (%.4f %.4f %.4f) new %d (%.4f %.4f %.4f)\n", g_lev, g_it, kind, zero, a.x, a.y, a.z, b.x, b.y, b.z, r1, h1.vec.x, h1.vec.y, h1.vec.z, r2, h2.vec.x, h2.vec.y, h2.vec.z); }
      } else if (old_PortalRaycastCell != PortalRaycastCell || (!r1 && old_PortalRaycastPlane != PortalRaycastPlane)) ++tie;
      if (rnd() % 8 == 0) { // the variant that lists the cells: must agree with the plain one
         Location h3; Location s4 = s2, e4 = e2; bool r4 = PortalRaycastRefs(&s4, &e4, &h3, zero);
         if (r4 != r2) ++refdiff;
      }
   }
}

static long casts, contacts, sdiff, near_edges, all_edges, prefix_bad;
static void spheres(long n)
{
   static const float R[] = { .1f, .25f, .5f, 1.0f, 1.2f, 1.7f, 2.5f };
   for (g_it = 0; g_it < n; ++g_it) {
      int c; mxs_vector a = point(&c), b; float r = R[rnd() % 7];
      // put it against a surface of its cell most of the time, as objects are
      if (rnd() % 4) { PortalCell *p = wr_cell[c]; if (p->num_planes) { PortalPlane *q = &p->plane_list[rnd() % p->num_planes];
         float d = a.x * q->normal.x + a.y * q->normal.y + a.z * q->normal.z + q->plane_constant - r - rf(-.0005f, .02f);
         a.x -= d * q->normal.x; a.y -= d * q->normal.y; a.z -= d * q->normal.z; } }
      Location s; loc(&s, a); if (old_ComputeCellForLocation(&s) == CELL_INVALID) continue;
      b = a; int k = rnd() % 4; float l = k == 0 ? 20.f : k == 1 ? 3.f : .6f;
      b.x += rf(-l, l); b.y += rf(-l, l); if (rnd() & 1) b.z += rf(-l, l) * .3f;
      if (rnd() % 16 == 0) { b = a; b.el[rnd() % 3] += rf(-l, l); }
      Location e; loc(&e, b); Location s2 = s, e2 = e; alarm(5);
      int n1;
      Location s3 = s2, e3 = e2; uchar f = (uchar)(rnd() & 1);
      n1 = old_SphrSpherecastStatic(&s3, &e3, r, f); s3 = s2; e3 = e2;
      exact_edges = 0; g_ps2SphFar = 0; SphrSpherecastStatic(&s3, &e3, r, f); all_edges += exact_edges;
      s3 = s2; e3 = e2; exact_edges = 0; g_ps2SphFar = 1; int n2 = SphrSpherecastStatic(&s3, &e3, r, f); near_edges += exact_edges;
      ++casts; contacts += n1;
      if (n1 != n2 || old_gSphrCellCount != gSphrCellCount || memcmp(old_gaSphrCellsReached, gaSphrCellsReached, 4 * gSphrCellCount)
          || (n1 && (memcmp(old_gaSphrContact, gaSphrContact, n1 * sizeof(sSphrContact)) || old_gSphrContactDataCount != gSphrContactDataCount
                     || memcmp(old_gaSphrContactData, gaSphrContactData, gSphrContactDataCount * sizeof(sSphrContactData))))) {
         if (++sdiff <= 6) {
            printf("  sphere differs: %s it %ld r %.2f contacts %d/%d data %d/%d cells %d/%d\n", g_lev, g_it, r, n1, n2, old_gSphrContactDataCount, gSphrContactDataCount, old_gSphrCellCount, gSphrCellCount);
            for (int w = 0; w < 2; ++w) { sSphrContact *q = w ? gaSphrContact : old_gaSphrContact; sSphrContactData *d = w ? gaSphrContactData : old_gaSphrContactData;
               for (int i = 0; i < (w ? n2 : n1); ++i) { printf("    %s kind %d time %.9g world %.6f %.6f %.6f:", w ? "new" : "old", q[i].kind, q[i].time, q[i].point_in_world.x, q[i].point_in_world.y, q[i].point_in_world.z);
                  for (int j = q[i].first_contact_data; j != -1; j = d[j].next) printf(" [%d: %d/%d/%d/%d]", j, d[j].cell_index, d[j].polygon_index, d[j].vertex_offset, d[j].vertex_in_poly); puts(""); } }
         }
      }
   }
}

int main(int argc, char **argv)
{
   long nr = atol(argv[1]), ns = atol(argv[2]); int ee = atoi(argv[3]); seed = atoi(argv[4]) * 7919 + 1;
   signal(SIGALRM, hang);
   for (int i = 5; i < argc; ++i) {
      g_lev = strrchr(argv[i], '/') + 1; load(argv[i]);
      for (int c = 0; c < wr_num_cells; ++c) { // planes with solid polygons come first in every cell?
         PortalCell *p = wr_cell[c]; bool solid[256] = {}; for (int k = 0; k < p->num_polys - p->num_portal_polys; ++k) solid[p->poly_list[k].planeid] = true;
         bool gap = false; for (int k = 0; k < p->num_planes; ++k) { if (!solid[k]) gap = true; else if (gap) { ++prefix_bad; break; } } }
      if (ee) fesetround(FE_TOWARDZERO);
      rays(nr); spheres(ns); fesetround(FE_TONEAREST); alarm(0);
   }
   printf("%s rays %ld: other cell or plane at the same point %ld, other result %ld (not within 0.002: %ld), cell search differs %ld, refs variant differs %ld\n", ee ? "EE rounding," : "PC rounding,", total, tie, differ, unexplained, celldiff, refdiff);
   printf("sphere casts %ld, contacts %ld, different %ld, edges needing the exact test %.2f per cast (before: %.1f); cells where a portal-only plane precedes a solid one: %ld\n", casts, contacts, sdiff, (double)near_edges / casts, (double)all_edges / casts, prefix_bad);
   return unexplained || sdiff * 100000 > casts;
}
