// PS2 stand-in for the SDL window layer (display_window.h) and the Vulkan
// renderer's event bridge.  The GS backend owns the screen; there is no
// window, cursor or resize on a console.
#if defined(_EE) || defined(DARK_PLATFORM_PS2)

#include <display_window.h>
#include <event_bridge.h>

namespace
{
bool g_open;
bool g_relativeMouse;
// Matches the GS backend's default 640x448/480 output.
int g_width = 640, g_height = 448;
}

bool SDLDisplayOpenWindow(int width, int height, const char *)
{
   if (width > 0) g_width = width;
   if (height > 0) g_height = height;
   g_open = true;
   return true;
}
void SDLDisplayCloseWindow(void) { g_open = false; }
SDL_Window *SDLDisplayGetWindow(void)
{
   // Non-null sentinel: callers only test for presence.
   return g_open ? reinterpret_cast<SDL_Window *>(&g_open) : nullptr;
}
void SDLDisplayGetWindowMetrics(int *clientWidth, int *clientHeight,
                                int *drawableWidth, int *drawableHeight)
{
   if (clientWidth) *clientWidth = g_width;
   if (clientHeight) *clientHeight = g_height;
   if (drawableWidth) *drawableWidth = g_width;
   if (drawableHeight) *drawableHeight = g_height;
}
bool SDLDisplayWindowIsMinimized(void) { return false; }
bool SDLDisplayStartupWindowPending(void) { return false; }
bool SDLDisplayShowForPresentation(void) { return true; }
void SDLDisplayRevealAfterPresent(void) {}
bool SDLDisplaySetFullscreen(bool) { return true; }
void SDLDisplaySetTitle(const char *) {}
void SDLDisplaySetNativeCursorVisible(bool) {}
void SDLDisplaySetMousePositionLogical(int, int) {}
void SDLDisplaySetRelativeMouse(bool enabled) { g_relativeMouse = enabled; }
void SDLDisplaySetFocused(bool) {}
bool SDLDisplayRelativeMouseActive(void) { return g_relativeMouse; }
void SDLDisplaySetWindowedClientSizeHint(int, int) {}

bool DarkRenderBeginEventPump(void) { return true; }
void DarkRenderWindowResized(void) {}
void DarkRenderWindowMinimized(void) {}
void DarkRenderWindowRestored(void) {}
void DarkRenderApplicationSuspended(void) {}
void DarkRenderApplicationResumed(void) {}
void DarkRenderEndEventPump(void) {}

#endif
