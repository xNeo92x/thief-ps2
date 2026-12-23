#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <lnkquer_.h>
#include <linkknow.h>
#include <config.h>
#include <mprintf.h>
EXTERN int mprintf(const char *f, ...) { va_list a; va_start(a, f); int r = vprintf(f, a); va_end(a); return r; }
EXTERN bool config_get_raw(const char *, char *, int) { return false; }
EXTERN bool config_get_single_value(const char *, int, config_valptr) { return false; }
EXTERN void LGAPI _CriticalMsg(const char *m, const char *f, unsigned l) { fprintf(stderr, "%s (%s:%u)\n", m, f ? f : "", l); abort(); }
EXTERN const char *_LogFmt(const char *f, ...) { return f; }
ILinkManagerInternal *cLinkManagerKnower::linkMan = NULL;
#include <objspace.h>
extern "C" { extern const GUID IID_IObjIDSink = { 1 }; extern const GUID IID_IObjIDManager = { 2 }; }
ILinkQuery *CreateInverseLinkQuery(ILinkQuery *) { abort(); }
extern "C" void *PoolCreate(const char *, unsigned) { return NULL; }
extern "C" void PoolDestroy(void *) {}
