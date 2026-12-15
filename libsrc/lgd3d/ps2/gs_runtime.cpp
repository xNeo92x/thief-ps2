// C++-linkage runtime.h entry points for the PS2 GS backend.  runtime.h is a
// C++ header, while gs_backend.c is C, so the backend exports Ps2DarkRender*
// with C linkage and this file forwards to them.
#if defined(_EE) || defined(DARK_PLATFORM_PS2)

#include <runtime.h>

extern "C" {
bool Ps2DarkRenderOpen(int width, int height, const char *title);
void Ps2DarkRenderClose(void);
void Ps2DarkRenderPresent(const void *pixels, int width, int height, int rowBytes,
                          int bitDepth, const uint8_t *palette);
bool Ps2DarkRenderTakeResize(int *width, int *height);
void Ps2DarkRenderBeginApplicationFrame(void);
void Ps2DarkRenderEndApplicationFrame(void);
void Ps2DarkRenderPresentProgress(void);
bool Ps2DarkRenderHasDirectCanvas(void);
void Ps2DarkRenderInvalidateCanvas(void);
void Ps2DarkRenderPresentRect(const void *pixels, int width, int height, int rowBytes,
   int bitDepth, const uint8_t *palette, int x0, int y0, int x1, int y1);
bool Ps2DarkRenderPresentMovieFrame(const void *rgba, int width, int height,
                                    int rowBytes);
}

bool DarkRenderOpen(int width, int height, const char *title)
{ return Ps2DarkRenderOpen(width, height, title); }
void DarkRenderClose(void) { Ps2DarkRenderClose(); }
void DarkRenderPresent(const void *pixels, int width, int height, int rowBytes,
                       int bitDepth, const uint8_t *palette)
{ Ps2DarkRenderPresent(pixels, width, height, rowBytes, bitDepth, palette); }
bool DarkRenderTakeResize(int *width, int *height)
{ return Ps2DarkRenderTakeResize(width, height); }
void DarkRenderBeginApplicationFrame(void) { Ps2DarkRenderBeginApplicationFrame(); }
void DarkRenderEndApplicationFrame(void) { Ps2DarkRenderEndApplicationFrame(); }
void DarkRenderPresentProgress(void) { Ps2DarkRenderPresentProgress(); }
bool DarkRenderHasDirectCanvas() { return Ps2DarkRenderHasDirectCanvas(); }
void DarkRenderInvalidateCanvas() { Ps2DarkRenderInvalidateCanvas(); }
void DarkRenderPresentRect(const void *pixels, int width, int height, int rowBytes,
   int bitDepth, const uint8_t *palette, int x0, int y0, int x1, int y1)
{ Ps2DarkRenderPresentRect(pixels, width, height, rowBytes, bitDepth, palette, x0, y0, x1, y1); }
bool DarkRenderPresentMovieFrame(const void *rgba, int width, int height, int rowBytes)
{ return Ps2DarkRenderPresentMovieFrame(rgba, width, height, rowBytes); }

#endif
