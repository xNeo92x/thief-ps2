// ps2_widen from the engine: the result contains the polygon, no corner moves
// more than allowed, r3's own points stay as they are.
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <random>
#include <vector>
#include <algorithm>
typedef int fix;
typedef struct { fix sx, sy; float w, u, v, i; } grs_point;
typedef struct { float p[3]; unsigned long ccodes; grs_point grp; } r3s_point; typedef r3s_point *r3s_phandle;
#include "widen.inc"
int main(int c, char **a)
{
   std::mt19937 r(c > 1 ? atoi(a[1]) : 1); std::uniform_real_distribution<double> U(0, 1);
   long hist[3] = {}, low = 0, n0 = 0, moved = 0, bad = 0, smaller = 0, changed = 0, corners = 0, still = 0, limited = 0, shortfall = 0, edges = 0; double least = 1e9;
   for (long k = 0; k < 400000; ++k) {
      // convex polygon: points on an ellipse, sorted by angle, sometimes thin, sometimes with doubled corners, both ways round
      int n = 3 + r() % 9; std::vector<double> t(n); for (auto &x : t) x = U(r) * 2 * M_PI; std::sort(t.begin(), t.end());
      double cx = U(r) * 640, cy = U(r) * 480, rx = std::exp(U(r) * 6), ry = U(r) < 0.2 ? rx * 0.01 : std::exp(U(r) * 6), ro = U(r) * 6.28; const bool rev = r() & 1;
      std::vector<r3s_point> p(n), o; std::vector<r3s_phandle> v(n);
      for (int i = 0; i < n; ++i) { double x = rx * cos(t[i]), y = ry * sin(t[i]); p[i].grp.sx = (fix)((cx + x * cos(ro) - y * sin(ro)) * 65536); p[i].grp.sy = (fix)((cy + x * sin(ro) + y * cos(ro)) * 65536); p[i].grp.u = (float)i; }
      if (r() % 10 == 0) { int d = r() % n; p[(d + 1) % n].grp.sx = p[d].grp.sx; p[(d + 1) % n].grp.sy = p[d].grp.sy; }
      if (rev) std::reverse(p.begin(), p.end());
      for (int i = 0; i < n; ++i) v[i] = &p[i]; o = p;
      r3s_phandle *q = ps2_widen(n, v.data()); ++n0;
      if (memcmp(o.data(), p.data(), n * sizeof(p[0]))) ++changed;
      double A = 0, B = 0; for (int i = 0; i < n; ++i) { int j = (i + 1) % n; A += (double)(p[i].grp.sx - p[0].grp.sx) * (p[j].grp.sy - p[0].grp.sy) - (double)(p[j].grp.sx - p[0].grp.sx) * (p[i].grp.sy - p[0].grp.sy); B += (double)(q[i]->grp.sx - q[0]->grp.sx) * (q[j]->grp.sy - q[0]->grp.sy) - (double)(q[j]->grp.sx - q[0]->grp.sx) * (q[i]->grp.sy - q[0]->grp.sy); }
      if (fabs(B) < fabs(A) || (A > 0) != (B > 0 || A == 0)) { ++smaller; static int shown = 0; if (shown++ < 6) { printf("smaller: n=%d A=%.3g px^2 B=%.3g:", n, A/4294967296.0/2, B/4294967296.0/2); for (int i = 0; i < n; ++i) printf(" (%.3f,%.3f)>(%.3f,%.3f)", p[i].grp.sx/65536.0, p[i].grp.sy/65536.0, q[i]->grp.sx/65536.0, q[i]->grp.sy/65536.0); printf("\n"); } } hist[fabs(A)/8589934592.0 < 0.01 ? 0 : fabs(A)/8589934592.0 < 1 ? 1 : 2] += (fabs(B) < fabs(A) || (A > 0) != (B > 0 || A == 0));
      for (int i = 0; i < n; ++i) {
         ++corners; const int dx = abs(q[i]->grp.sx - p[i].grp.sx), dy = abs(q[i]->grp.sy - p[i].grp.sy);
         if (dx > 65536 || dy > 65536 || q[i]->grp.u != p[i].grp.u) ++bad; const bool lim = dx >= 65535 || dy >= 65535; if (lim) ++limited; if (dx || dy) ++moved; else ++still;
      }
      // every edge of the old polygon must now lie inside: its distance to the new edge, outward positive
      if (fabs(A) > 65536.0 * 65536.0 * 4) for (int i = 0; i < n; ++i) {
         int j = (i + 1) % n; double ex = q[j]->grp.sx - q[i]->grp.sx, ey = q[j]->grp.sy - q[i]->grp.sy, l = std::hypot(ex, ey), l0 = std::hypot((double)p[j].grp.sx - p[i].grp.sx, (double)p[j].grp.sy - p[i].grp.sy); if (l < 1 || l0 < 65536.0 * 0.5) continue; const double s = A > 0 ? 1 : -1;
         for (int e : { i, j }) { double d = s * (ex * (p[e].grp.sy - (double)q[i]->grp.sy) - ey * (p[e].grp.sx - (double)q[i]->grp.sx)) / l / 4096.0; ++edges; bool L = false; for (int g : { i, j }) if (abs(q[g]->grp.sx - p[g].grp.sx) >= 65535 || abs(q[g]->grp.sy - p[g].grp.sy) >= 65535) L = true; if (L) { if (d < 0) ++shortfall; } else { if (d < 1.0) { ++low; static int sh = 0; if (sh++ < 6) { printf("low shift %.3f: n=%d edge %d-%d len %.2f:", d, n, i, j, l0/65536); for (int g = 0; g < n; ++g) printf(" (%.3f,%.3f)>(%.3f,%.3f)", p[g].grp.sx/65536.0, p[g].grp.sy/65536.0, q[g]->grp.sx/65536.0, q[g]->grp.sy/65536.0); printf("\n"); } } least = std::min(least, d); } }
      }
   }
   printf("area below 0.01 px: %ld, below 1 px: %ld, larger: %ld; low shifts %ld\n", hist[0], hist[1], hist[2], low);
   printf("%ld polygons, %ld corners: %ld moved, %ld not; wrong steps %ld, smaller %ld, r3 points changed %ld, least outward shift of an edge %.2f/16 pixel; corners at the limit %ld, edges there moved inward %ld of %ld\n", n0, corners, moved, still, bad, smaller, changed, least, limited, shortfall, edges);
   return bad || hist[1] || hist[2] || changed;   // hist[0]: slivers without an area
}
