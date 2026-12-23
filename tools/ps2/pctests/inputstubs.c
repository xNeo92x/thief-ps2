#include <stdio.h>
#include <string.h>
unsigned short kb_cnv_table[1024][3];
unsigned char kb_state(unsigned char c) { return 0; }
void kb_flush(void) {}
int kb_cook_real(int a, unsigned short *c, void *r, int b) { *c = 0; *(unsigned char*)r = 0; return 0; }
int kbd_modifier_state = 0;
FILE *PlatformCachedFopen(const char *p, const char *m) { return fopen(p, m); }
void mouse_consume_relative_motion(void *x, void *y) {}
int mouse_get_xy(short *x, short *y) { *x = *y = 0; return 0; }
int mouse_put_xy(int x, int y) { return 0; }
int uiGetCurrentSlab(void *a) { return 0; }
int uiHideMouse(void *a) { return 0; }
int uiShowMouse(void *a) { return 0; }
int uiInstallRegionHandler() { return 0; }
int uiRemoveRegionHandler() { return 0; }
void uiSetMouseMotionPolling(int a) {}
void *grd_canvas;
