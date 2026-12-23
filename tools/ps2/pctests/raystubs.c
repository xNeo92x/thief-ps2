#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
long g_mprints;
void mprintf(const char *f, ...) { va_list a; if (++g_mprints <= 5) { va_start(a, f); vprintf(f, a); va_end(a); } }
int DbgReportError(int a, const char *f, ...) { puts("DbgReportError"); return 0; }
int _CriticalMsg(const char *m, const char *file, int line, int on) { printf("CRITICAL %s %s:%d\n", m, file, line); exit(3); }
