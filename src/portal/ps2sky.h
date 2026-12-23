// The background cube (portbg.c) as convex polygons in camera space, for the
// PS2 sky pass (ptdrawhw.c ps2_sky_pass). Plain arithmetic without engine
// types, so it can be tested on the PC.
#ifndef PS2SKY_H
#define PS2SKY_H

#define PS2_SKY_FACES 6
#define PS2_SKY_MAXV  10   // 4 corners and one more per clip plane, rounded up
#define PS2_SKY_NEAR  0.01f

// x, y, z in r3's projection space (x and y carry the screen scale), in units
// of half the cube's edge; u, v in 0..1 over the face's picture.
typedef struct { float x, y, z, u, v; } sPs2SkyVert;

// The faces' corners (sign of world x, y, z) with their u, v: background_vpool,
// background_vertex_list and background_render_list of portbg.c, texture
// 250 + face. The bottom's u and v run from -1 to 0 there, which is the same
// picture (it repeats).
static const signed char g_ps2SkyCorner[PS2_SKY_FACES][4][5] =
{
   { { 1, 1, 1, 1, 1 }, { -1, 1, 1, 0, 1 }, { -1, -1, 1, 0, 0 }, { 1, -1, 1, 1, 0 } },      // top
   { { 1, -1, -1, 1, 1 }, { -1, -1, -1, 0, 1 }, { -1, 1, -1, 0, 0 }, { 1, 1, -1, 1, 0 } },  // bottom
   { { -1, 1, 1, 0, 0 }, { 1, 1, 1, 1, 0 }, { 1, 1, -1, 1, 1 }, { -1, 1, -1, 0, 1 } },      // y+
   { { -1, -1, 1, 0, 0 }, { -1, 1, 1, 1, 0 }, { -1, 1, -1, 1, 1 }, { -1, -1, -1, 0, 1 } },  // x-
   { { 1, -1, 1, 0, 0 }, { -1, -1, 1, 1, 0 }, { -1, -1, -1, 1, 1 }, { 1, -1, -1, 0, 1 } },  // y-
   { { 1, 1, 1, 0, 0 }, { 1, -1, 1, 1, 0 }, { 1, -1, -1, 1, 1 }, { 1, 1, -1, 0, 1 } }       // x+
};

// One face of the cube around the camera, clipped to the near plane and to
// |x| <= xc * z, |y| <= yc * z. cam: the object-to-camera matrix of
// r3_ps2_get_o2c (columns; only the rotation counts, the camera is the
// centre). Returns the corners written to out, 0 when the face is not in view.
static int ps2_sky_face(int face, const float *cam, float xc, float yc, sPs2SkyVert *out)
{
   sPs2SkyVert buf[2][PS2_SKY_MAXV], *src = buf[0], *dst = buf[1];
   int i, k, n = 4;
   for (i = 0; i < 4; ++i)
   {
      const signed char *c = g_ps2SkyCorner[face][i];
      const float x = c[0], y = c[1], z = c[2];
      src[i].x = cam[0] * x + cam[3] * y + cam[6] * z;
      src[i].y = cam[1] * x + cam[4] * y + cam[7] * z;
      src[i].z = cam[2] * x + cam[5] * y + cam[8] * z;
      src[i].u = c[3];
      src[i].v = c[4];
   }
   for (k = 0; k < 5; ++k)
   {
      float d[PS2_SKY_MAXV];
      int in = 0, m = 0;
      for (i = 0; i < n; ++i)
      {
         const sPs2SkyVert *p = &src[i];
         switch (k)
         {
            case 0: d[i] = p->z - PS2_SKY_NEAR; break;
            case 1: d[i] = xc * p->z - p->x; break;
            case 2: d[i] = xc * p->z + p->x; break;
            case 3: d[i] = yc * p->z - p->y; break;
            default: d[i] = yc * p->z + p->y; break;
         }
         in += d[i] >= 0.0f;
      }
      if (in == n)
         continue;
      if (in == 0)
         return 0;
      for (i = 0; i < n; ++i)
      {
         const int j = i + 1 == n ? 0 : i + 1;
         if (d[i] >= 0.0f)
            dst[m++] = src[i];
         if ((d[i] >= 0.0f) != (d[j] >= 0.0f))
         {
            // always from the inner to the outer corner: two faces then get
            // the same point on their common edge
            const int a = d[i] >= 0.0f ? i : j, b = d[i] >= 0.0f ? j : i;
            const float s = d[a] / (d[a] - d[b]);
            dst[m].x = src[a].x + s * (src[b].x - src[a].x);
            dst[m].y = src[a].y + s * (src[b].y - src[a].y);
            dst[m].z = src[a].z + s * (src[b].z - src[a].z);
            dst[m].u = src[a].u + s * (src[b].u - src[a].u);
            dst[m].v = src[a].v + s * (src[b].v - src[a].v);
            ++m;
         }
      }
      n = m;
      {
         sPs2SkyVert *t = src;
         src = dst;
         dst = t;
      }
   }
   if (n < 3)
      return 0;
   for (i = 0; i < n; ++i)
      out[i] = src[i];
   return n;
}

#endif
