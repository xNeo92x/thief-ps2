// not reached by the test: old resource ids and the software 3D sound of the base class
#include <cstdlib>
#include <cstdio>
#define STUB(n) extern "C" void n(void) { puts("ERROR: stand-in " #n " called"); abort(); }
STUB(ResExtractPartial) STUB(mx_cross_vec) STUB(mx_dot_vec) STUB(mx_mag_vec) STUB(mx_normeq_vec) STUB(mx_sub_vec)
extern "C" { void *gResDesc[4]; }
