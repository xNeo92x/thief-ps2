#pragma once
#include <unistd.h>
#include <fcntl.h>
#include <platform_services.h>
extern "C" { int ShimOpen(const char*, int, ...); int ShimClose(int); off_t ShimLseek(int, off_t, int); ssize_t ShimRead(int, void*, size_t); uint32 ShimMs(void); }
#define lseek ShimLseek
#define read ShimRead
#define close ShimClose
#define PlatformOpen ShimOpen
#define PlatformMilliseconds ShimMs
