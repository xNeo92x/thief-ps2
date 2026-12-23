// small stand-ins the sound chain needs from other libraries
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
extern "C" {
void *(*f_malloc)(size_t) = malloc;
void (*f_free)(void *) = free;
int mprintf(const char *, ...) { return 0; }
void _CriticalMsg(const char *m, const char *f, unsigned short l) { printf("ERROR: CriticalMsg %s %s:%d\n", m, f, l); abort(); }
FILE *PlatformFopen(const char *n, const char *m) { return fopen(n, m); }
unsigned PlatformMilliseconds(void) { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (unsigned)(t.tv_sec * 1000 + t.tv_nsec / 1000000); }
struct GUID_ { unsigned a; unsigned short b, c; unsigned char d[8]; };
extern const GUID_ IID_IUnknown = { 0, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
}
