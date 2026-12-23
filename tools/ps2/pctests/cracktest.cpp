// Counts the pixels where a surface behind shows through between two polygons
// (or nothing at all), for random cameras in a real level. The polygons take the
// port's paths: unclipped with the VU's rounding, or clipped by r3 first.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <cfenv>
#include <vector>
#include <map>
#include <algorithm>
struct V3 { float x, y, z; };
struct Cell { int nv, np, nr, npp, npl, med; V3 c; float r; std::vector<V3> v; std::vector<unsigned char> pol, vl; std::vector<float> pl; };
static std::vector<Cell> cell;
static void load(const char *path)
{
   FILE *f = fopen(path, "rb"); if (!f) { perror(path); exit(1); }
   auto rd = [&](void *p, size_t n) { if (n && fread(p, n, 1, f) != 1) { puts("short"); exit(1); } };
   int n; rd(&n, 4); cell.resize(n);
   for (auto &c : cell) {
      int h[8]; float s[4]; rd(h, 32); rd(s, 16);
      c.nv = h[0]; c.np = h[1]; c.nr = h[2]; c.npp = h[3]; c.npl = h[4]; c.med = h[6]; c.c = { s[0], s[1], s[2] }; c.r = s[3];
      c.v.resize(c.nv); rd(c.v.data(), 12 * c.nv); c.pol.resize(8 * c.np); rd(c.pol.data(), 8 * c.np);
      c.pl.resize(4 * c.npl); rd(c.pl.data(), 16 * c.npl); c.vl.resize((h[5] + 3) & ~3); rd(c.vl.data(), c.vl.size());
      std::vector<int> li(h[7]); rd(li.data(), 4 * h[7]);
   }
   fclose(f);
}
enum { W = 640, H = 448 };
static const float CX = 320.0f, CY = 240.0f, SCX = 320.0f, SCY = 320.0f, YS = 448.0f / 480.0f;
static float M[9], POS[3];   // rows of the camera: right, down, forward
static int MODE = 0;         // 0 port now, 1 everything clipped at the screen (original), 2 clipped polygons widened
static float WIDEN = 2;      // sixteenths of a pixel
static float NEARZ = 0.01f;
struct P { float x, y, z; };             // projection space: x and y in pixels * z
struct S { int x, y; double w; };        // 12.4 and 1/z
static P xform(const V3 &a)
{
   const float dx = a.x, dy = a.y, dz = a.z; P p;
   float t[3];
   for (int k = 0; k < 3; ++k) t[k] = M[3*k]*dx + M[3*k+1]*dy + M[3*k+2]*dz - (M[3*k]*POS[0] + M[3*k+1]*POS[1] + M[3*k+2]*POS[2]);
   p.x = t[0] * SCX * 65536.0f; p.y = t[1] * SCY * 65536.0f; p.z = t[2]; return p;
}
static S vu(const P &p)                  // as the VU1 programs: K, C, then sx/ox and ftoi4
{
   const float w = 1.0f / p.z; S s;
   volatile float x = p.x * w * (1.0f / 65536.0f) + (CX + 0.5f / 65536.0f), y = p.y * w * (1.0f / 65536.0f) + (CY + 0.5f / 65536.0f);
   volatile float X = x * 1.0f + (2048.0f - 320.0f), Y = y * YS + (2048.0f - 224.0f);
   s.x = (int)(X * 16.0f) - (2048 - 320) * 16; s.y = (int)(Y * 16.0f) - (2048 - 224) * 16; s.w = 1.0 / p.z; return s;
}
static S cpu(const P &p)                 // r3_project (fix 16.16), then lgd3d and the same scale
{
   const float w = 1.0f / p.z; S s;
   int sx = (int)(p.x * w + CX * 65536.0f), sy = (int)(p.y * w + CY * 65536.0f);
   if (sx < 0) sx = 0; if (sx > 640 * 65536) sx = 640 * 65536; if (sy < 0) sy = 0; if (sy > 480 * 65536) sy = 480 * 65536;
   volatile float X = sx * (1.0f / 65536.0f) + (2048.0f - 320.0f), Y = sy * (1.0f / 65536.0f) * YS + (2048.0f - 224.0f);
   s.x = (int)(X * 16.0f) - (2048 - 320) * 16; s.y = (int)(Y * 16.0f) - (2048 - 224) * 16; s.w = 1.0 / p.z; return s;
}
static float zb[H][W]; static int idb[H][W]; static double tz[H][W]; static int tid[H][W]; static unsigned char tn[H][W];
static inline long long E(const S &a, const S &b, int x, int y) { return (long long)(b.x - a.x) * (y - a.y) - (long long)(b.y - a.y) * (x - a.x); }
static void tri(const S &a, const S &b, const S &c, int id)
{
   long long A = E(a, b, c.x, c.y); if (!A) return;
   const S *q[3] = { &a, &b, &c }; if (A < 0) { std::swap(q[1], q[2]); A = -A; }
   int x0 = std::max(0, (std::min({ a.x, b.x, c.x }) + 15) >> 4), x1 = std::min(W - 1, std::max({ a.x, b.x, c.x }) >> 4);
   int y0 = std::max(0, (std::min({ a.y, b.y, c.y }) + 15) >> 4), y1 = std::min(H - 1, std::max({ a.y, b.y, c.y }) >> 4);
   int bias[3];
   for (int k = 0; k < 3; ++k) { const S &u = *q[k], &v = *q[(k + 1) % 3]; int dx = v.x - u.x, dy = v.y - u.y; bias[k] = (dy < 0 || (dy == 0 && dx > 0)) ? 0 : -1; }
   for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x) {
      long long e0 = E(*q[0], *q[1], x * 16, y * 16), e1 = E(*q[1], *q[2], x * 16, y * 16), e2 = E(*q[2], *q[0], x * 16, y * 16);
      if (e0 + bias[0] < 0 || e1 + bias[1] < 0 || e2 + bias[2] < 0) continue;
      double w = (e0 * q[2]->w + e1 * q[0]->w + e2 * q[1]->w) / (double)A;
      if (w >= zb[y][x]) { zb[y][x] = (float)w; idb[y][x] = id; }
   }
}
static int clip(std::vector<P> &a, float g, bool near_only = false)
{
   for (int k = 0; k < 5; ++k) {
      std::vector<P> o; const int n = (int)a.size();
      if (near_only && k) break;
      auto d = [&](const P &p) { switch (k) { case 0: return p.z - NEARZ; case 1: return g * SCX * 65536.0f * p.z - p.x; case 2: return g * SCX * 65536.0f * p.z + p.x;
                                              case 3: return g * CY * 65536.0f * p.z - p.y; default: return g * CY * 65536.0f * p.z + p.y; } };
      for (int i = 0; i < n; ++i) {
         const P &u = a[i], &v = a[(i + 1) % n]; const float du = d(u), dv = d(v);
         if (du >= 0) o.push_back(u);
         if ((du >= 0) != (dv >= 0)) { const P &in = du >= 0 ? u : v, &ou = du >= 0 ? v : u; const float di = du >= 0 ? du : dv, dq = du >= 0 ? dv : du;
            const float t = di / (di - dq); o.push_back({ in.x + (ou.x - in.x) * t, in.y + (ou.y - in.y) * t, in.z + (ou.z - in.z) * t }); }
      }
      a.swap(o); if (a.size() < 3) return 0;
   }
   return (int)a.size();
}
static void widen(std::vector<S> &s, float by)
{
   const int n = (int)s.size(); double area = 0; std::vector<S> o = s;
   for (int i = 0; i < n; ++i) area += (double)s[i].x * s[(i + 1) % n].y - (double)s[(i + 1) % n].x * s[i].y;
   const double sg = area > 0 ? 1 : -1;
   for (int i = 0; i < n; ++i) {
      const S &a = s[(i + n - 1) % n], &b = s[i], &c = s[(i + 1) % n];
      double ax = b.x - a.x, ay = b.y - a.y, bx = c.x - b.x, by_ = c.y - b.y, la = std::sqrt(ax*ax + ay*ay), lb = std::sqrt(bx*bx + by_*by_);
      if (la < 1e-9 && lb < 1e-9) continue; if (la < 1e-9) { ax = bx; ay = by_; la = lb; } if (lb < 1e-9) { bx = ax; by_ = ay; lb = la; }
      double nx = sg * (ay / la + by_ / lb), ny = -sg * (ax / la + bx / lb);   // sum of the two outward normals
      auto up = [&](double v) { return v > 0.1 ? 1 : v < -0.1 ? -1 : 0; };
      o[i].x = b.x + (int)(by * up(nx)); o[i].y = b.y + (int)(by * up(ny));
   }
   s = o;
}
// Mitre: each corner moves to where the two edges, shifted outward by BY/16
// pixel, meet; at most LIM/16 pixel in x and y.
static double LIM = 16;
static void mitre(std::vector<S> &s, double by)
{
   const int n = (int)s.size(); double area = 0; std::vector<S> o = s;
   for (int i = 0; i < n; ++i) area += (double)s[i].x * s[(i + 1) % n].y - (double)s[(i + 1) % n].x * s[i].y;
   const double sg = area > 0 ? 1 : -1;
   for (int i = 0; i < n; ++i) {
      const S &b = s[i]; int a = i, c = i; double ax = 0, ay = 0, bx = 0, by_ = 0, la = 0, lb = 0;
      for (int k = 1; k < n && la < 1e-9; ++k) { a = (i + n - k) % n; ax = b.x - s[a].x; ay = b.y - s[a].y; la = std::sqrt(ax*ax + ay*ay); }
      for (int k = 1; k < n && lb < 1e-9; ++k) { c = (i + k) % n; bx = s[c].x - b.x; by_ = s[c].y - b.y; lb = std::sqrt(bx*bx + by_*by_); }
      if (la < 1e-9 || lb < 1e-9) continue;
      const double n1x = sg * ay / la, n1y = -sg * ax / la, n2x = sg * by_ / lb, n2y = -sg * bx / lb, d = 1 + n1x*n2x + n1y*n2y;
      double mx = n1x + n2x, my = n1y + n2y; const double k = by / (d > 1e-4 ? d : 1e-4); mx *= k; my *= k;
      const double mm = std::max(std::fabs(mx), std::fabs(my)); if (mm > LIM) { mx *= LIM / mm; my *= LIM / mm; }
      o[i].x = b.x + (int)std::floor(mx + 0.5); o[i].y = b.y + (int)std::floor(my + 0.5);
   }
   s = o;
}
static long polys[3];
static void draw()
{
   for (auto &r : zb) for (auto &x : r) x = 0; for (auto &r : idb) for (auto &x : r) x = -1;
   int id = 0;
   for (size_t ci = 0; ci < cell.size(); ++ci) {
      const Cell &c = cell[ci]; int voff = 0;
      for (int i = 0; i < c.nr; ++i, ++id) {
         const unsigned char *q = &c.pol[8 * i]; const int n = q[1]; const float *pl = &c.pl[4 * q[2]]; const int vo = voff; voff += n;
         if (pl[0]*POS[0] + pl[1]*POS[1] + pl[2]*POS[2] + pl[3] <= 0) continue;
         std::vector<P> p(n); int out = 0, all[5] = { 1, 1, 1, 1, 1 }, behind = 0, guard = 1;
         for (int k = 0; k < n; ++k) { p[k] = xform(c.v[c.vl[vo + k]]); const P &a = p[k]; const float lx = SCX * 65536.0f * a.z, ly = CY * 65536.0f * a.z;
            int f[5] = { a.z < NEARZ, a.x > lx, a.x < -lx, a.y > ly, a.y < -ly }; for (int j = 0; j < 5; ++j) { out |= f[j]; all[j] &= f[j]; } behind |= f[0];
            if (a.x > 4*lx || a.x < -4*lx || a.y > 4*ly || a.y < -4*ly) guard = 0; }
         if (all[0] | all[1] | all[2] | all[3] | all[4]) continue;
         std::vector<S> s;
         if (!out || (MODE != 1 && !behind && guard)) { ++polys[out ? 1 : 0]; for (auto &a : p) s.push_back(vu(a)); }
         else { ++polys[2]; if (!clip(p, 1.0f)) continue; for (auto &a : p) s.push_back(cpu(a)); if (MODE == 2) widen(s, WIDEN); else if (MODE == 3) mitre(s, WIDEN); }
         for (size_t k = 2; k < s.size(); ++k) tri(s[0], s[k - 1], s[k], id);
      }
   }
}
// Doubles. A pixel must be covered when a polygon covers it for sure (0.07
// pixels inside) or when two polygons of about the same depth come together
// there. The outline against something farther away is not a leak.
static const double FAT = 0.07;
static void truth_pass(int pass);
static void truth() { truth_pass(0); truth_pass(1); }
static void truth_pass(int pass)
{
   if (!pass) for (auto &r : tz) for (auto &x : r) x = 0; else for (auto &r : tn) for (auto &x : r) x = 0;
   int id = 0;
   for (size_t ci = 0; ci < cell.size(); ++ci) {
      const Cell &c = cell[ci]; int voff = 0;
      for (int i = 0; i < c.nr; ++i, ++id) {
         const unsigned char *q = &c.pol[8 * i]; const int n = q[1]; const float *pl = &c.pl[4 * q[2]]; const int vo = voff; voff += n;
         if (pl[0]*POS[0] + pl[1]*POS[1] + pl[2]*POS[2] + pl[3] <= 0) continue;
         std::vector<P> p(n); for (int k = 0; k < n; ++k) p[k] = xform(c.v[c.vl[vo + k]]);
         if (!clip(p, 1.05f)) continue;
         const int m = (int)p.size(); std::vector<double> X(m), Y(m), Z(m); double x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9, ar = 0;
         for (int k = 0; k < m; ++k) { X[k] = p[k].x / 65536.0 / p[k].z + CX; Y[k] = (p[k].y / 65536.0 / p[k].z + CY) * YS; Z[k] = 1.0 / p[k].z; x0 = std::min(x0, X[k]); x1 = std::max(x1, X[k]); y0 = std::min(y0, Y[k]); y1 = std::max(y1, Y[k]); }
         for (int k = 0; k < m; ++k) ar += X[k] * Y[(k+1)%m] - X[(k+1)%m] * Y[k];
         if (std::fabs(ar) < 1e-6) continue; const double sg = ar > 0 ? 1 : -1;
         // 1/z is linear on the screen: from the plane
         double best = 0; int bi = 1, bj = 2; for (int a = 1; a < m; ++a) for (int b = a + 1; b < m; ++b) { double t = std::fabs((X[a]-X[0])*(Y[b]-Y[0]) - (X[b]-X[0])*(Y[a]-Y[0])); if (t > best) { best = t; bi = a; bj = b; } }
         const double D = (X[bi]-X[0])*(Y[bj]-Y[0]) - (X[bj]-X[0])*(Y[bi]-Y[0]); if (std::fabs(D) < 1e-6) continue;
         const double gx = ((Z[bi]-Z[0])*(Y[bj]-Y[0]) - (Z[bj]-Z[0])*(Y[bi]-Y[0])) / D, gy = ((X[bi]-X[0])*(Z[bj]-Z[0]) - (X[bj]-X[0])*(Z[bi]-Z[0])) / D;
         for (int y = std::max(0, (int)std::floor(y0)); y <= std::min(H - 1, (int)std::ceil(y1)); ++y) for (int x = std::max(0, (int)std::floor(x0)); x <= std::min(W - 1, (int)std::ceil(x1)); ++x) {
            bool in = true, sure = true;
            for (int k = 0; k < m && in; ++k) { const int j = (k + 1) % m; const double ex = X[j]-X[k], ey = Y[j]-Y[k], l = std::sqrt(ex*ex + ey*ey); if (l < 1e-9) continue;
               const double q = sg * (ex * (y - Y[k]) - ey * (x - X[k])); if (q < -FAT * l) in = false; if (q < FAT * l) sure = false; }
            if (!in) continue;
            const double w = Z[0] + gx * (x - X[0]) + gy * (y - Y[0]);
            if (!pass) { if (w > tz[y][x]) { tz[y][x] = w; tid[y][x] = id; } }
            else if (w > tz[y][x] * 0.98) tn[y][x] += sure ? 2 : 1;
         }
      }
   }
}
static double rnd() { return rand() / (RAND_MAX + 1.0); }
int main(int argc, char **argv)
{
   const int frames = atoi(argv[1]), seed = atoi(argv[2]); load(argv[3]); const int show = argc > 4 ? atoi(argv[4]) : 0;
   if (argc > 5) WIDEN = (float)atof(argv[5]);
   const char *name[] = { "port now", "all clipped at the screen (original)", "clipped ones widened", "clipped ones mitred" };
   long leaks[4] = {}, holes[4] = {}, bad[4] = {}, most[4] = {}, extra[4] = {};
   for (int f = 0; f < frames; ++f) {
      srand(seed * 1000 + f); int ci; do ci = (int)(rnd() * cell.size()); while (cell[ci].r < 3.0f || cell[ci].nr < 1);
      const Cell &c = cell[ci]; POS[0] = c.c.x + (float)(rnd() - 0.5) * c.r * 0.4f; POS[1] = c.c.y + (float)(rnd() - 0.5) * c.r * 0.4f; POS[2] = c.c.z + (float)(rnd() - 0.5) * c.r * 0.2f;
      bool in = true; for (int k = 0; k < c.npl; ++k) if (c.pl[4*k]*POS[0] + c.pl[4*k+1]*POS[1] + c.pl[4*k+2]*POS[2] + c.pl[4*k+3] < 0.8f) in = false;
      if (!in) { POS[0] = c.c.x; POS[1] = c.c.y; POS[2] = c.c.z; }
      const double h = rnd() * 2 * M_PI, p = (rnd() - 0.5) * 0.5; const double fx = cos(h) * cos(p), fy = sin(h) * cos(p), fz = sin(p);
      const double rx = sin(h), ry = -cos(h), rz = 0; const double dx = -(ry * fz - rz * fy), dy = -(rz * fx - rx * fz), dz = -(rx * fy - ry * fx);
      M[0] = (float)rx; M[1] = (float)ry; M[2] = (float)rz; M[3] = (float)dx; M[4] = (float)dy; M[5] = (float)dz; M[6] = (float)fx; M[7] = (float)fy; M[8] = (float)fz;
      if (M[3]*0 + M[5] > 0) { M[3] = -M[3]; M[4] = -M[4]; M[5] = -M[5]; }
      truth();
      for (MODE = 0; MODE < 4; ++MODE) {
         fesetround(FE_TOWARDZERO); draw(); fesetround(FE_TONEAREST);
         long l = 0, o = 0; for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) if (tz[y][x] > 0 && tn[y][x] > 1) {
            if (zb[y][x] < tz[y][x] * 0.95 - 1e-4) { ++l; if (idb[y][x] < 0) ++o; if (show && MODE == show - 1 && l < 8) printf("   frame %d cell %d leak at %d,%d polygon %d instead of %d\n", f, ci, x, y, idb[y][x], tid[y][x]); } }
         leaks[MODE] += l; holes[MODE] += o; bad[MODE] += l > 0; most[MODE] = std::max(most[MODE], l);
      }
   }
   for (int m = 0; m < 4; ++m) printf("%-14s %-38s leaks per frame %.2f (nothing drawn %.2f), frames with leaks %ld of %d, most %ld\n", strrchr(argv[3], '/') ? strrchr(argv[3], '/') + 1 : argv[3], name[m], (double)leaks[m] / frames, (double)holes[m] / frames, bad[m], frames, most[m]);
   printf("polygons per frame: inside %.0f, in the guard band %.0f, clipped %.0f\n", polys[0] / (4.0 * frames), polys[1] / (3.0 * frames), polys[2] / (4.0 * frames));
}
