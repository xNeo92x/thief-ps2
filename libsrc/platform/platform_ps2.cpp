// PlayStation 2 implementation of platform_services.h and platform_io.h.
//
// File I/O goes through ps2sdk's newlib glue, so `mass0:/...` (internal SSD
// or USB through BDM), `cdrom0:\...` and `host:` (ps2link) all work as
// ordinary paths.  Mutexes use kernel semaphores; atomics disable interrupts
// around the operation because the R5900 has no LL/SC.
//
// STATUS: written against ps2sdk headers; not yet compiled with the EE
// toolchain or run on hardware.

#if defined(_EE) || defined(DARK_PLATFORM_PS2)

#include <platform_services.h>
#include <platform_io.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>

#include <kernel.h>
#include <timer.h>
#define NEWLIB_PORT_AWARE   // we do not mix fileXio's descriptors with newlib's
#include <fileXio_rpc.h>
#include <io_common.h>

// platform_io_posix.h maps fopen to PlatformFopen; this file implements it.
#undef fopen

// Set by src/entry/ps2_main.cpp before the engine starts.
extern "C" char g_ps2DataRoot[256];
extern "C" char g_ps2ExecutableDir[256];

namespace
{
BOOL g_batchMode;
char g_clipboard[1024];
BOOL g_textInput;
FILE *g_diagnostics;   // non-null once a session has started; never a real stream
char g_diagnosticsPath[300];

void DiagnosticsAppend(const char *text)
{
   const int fd = open(g_diagnosticsPath, O_WRONLY | O_CREAT | O_APPEND, 0644);
   if (fd < 0) return;
   write(fd, text, strlen(text));
   close(fd);
}
uint64_t g_clockPausedAt;
uint64_t g_clockPausedTotal;
uint32 g_resumeGeneration;

// Separator to put between a directory and a name.  Device roots such as
// "host:" or "cdrom0:" take the name directly ("host:DARK.GAM"); PCSX2's
// host device and cdvdfs both expect that form.
const char *Sep(const char *dir)
{
   size_t len = dir ? strlen(dir) : 0;
   return (len == 0 || dir[len - 1] == ':' || dir[len - 1] == '/') ? "" : "/";
}

bool PathExists(const char *path, bool wantDirectory)
{
   struct stat st;
   if (stat(path, &st) != 0)
      return false;
   return !wantDirectory || S_ISDIR(st.st_mode);
}

// Retail install.cfg files carry absolute Windows paths such as
// "C:\Program Files (x86)\Square Enix\Thief Gold\RES".  Map them onto the
// data root by keeping the shortest trailing part that exists there: a file
// or directory that exists, or a path whose first component is an existing
// directory (so new files under SAVES\ still land in SAVES).  Anything else
// is the install root itself and maps to the data root.
bool RemapDrivePath(const char *in, char *out, size_t capacity)
{
   if (!(isalpha((unsigned char)in[0]) && in[1] == ':' && (in[2] == '\\' || in[2] == '/')))
      return false;
   char rel[300];
   size_t n = 0;
   for (const char *p = in + 3; *p && n + 1 < sizeof(rel); ++p)
      rel[n++] = *p == '\\' ? '/' : *p;
   rel[n] = 0;
   while (n && rel[n - 1] == '/') rel[--n] = 0;

   const char *sep = Sep(g_ps2DataRoot);
   // Candidate suffixes start after each '/', scanning from the shortest.
   for (long i = (long)n - 1; i >= -1; --i)
   {
      if (i >= 0 && rel[i] != '/')
         continue;
      const char *suffix = rel + i + 1;
      if (!*suffix)
         continue;
      char probe[600];
      snprintf(probe, sizeof(probe), "%s%s%s", g_ps2DataRoot, sep, suffix);
      bool ok = PathExists(probe, false);
      if (!ok)
      {
         const char *slash = strchr(suffix, '/');
         if (slash)
         {
            char first[300];
            snprintf(first, sizeof(first), "%s%s%.*s", g_ps2DataRoot, sep,
                     (int)(slash - suffix), suffix);
            ok = PathExists(first, true);
         }
      }
      if (ok)
      {
         snprintf(out, capacity, "%s%s%s", g_ps2DataRoot, sep, suffix);
         return true;
      }
   }
   snprintf(out, capacity, "%s", g_ps2DataRoot);
   return true;
}

// Engine paths use Windows separators; the IOP file systems want '/'
// (cdfs accepts either).  Relative paths resolve against the data root.
void NormalizePath(const char *in, char *out, size_t capacity)
{
   size_t n = 0;
   if (!in) { if (capacity) out[0] = 0; return; }
   if (RemapDrivePath(in, out, capacity)) return;
   if (!strchr(in, ':') && in[0] != '/' && g_ps2DataRoot[0])
   {
      n = snprintf(out, capacity, "%s%s", g_ps2DataRoot, Sep(g_ps2DataRoot));
      if (n >= capacity) n = capacity - 1;
      if (in[0] == '.' && (in[1] == '/' || in[1] == '\\')) in += 2;
   }
   for (; *in && n + 1 < capacity; ++in)
      out[n++] = *in == '\\' ? '/' : *in;
   out[n] = 0;
}

bool WildcardMatch(const char *pattern, const char *name)
{
   // case-insensitive * and ?
   while (*pattern)
   {
      if (*pattern == '*')
      {
         while (*pattern == '*') ++pattern;
         if (!*pattern) return true;
         for (; *name; ++name)
            if (WildcardMatch(pattern, name)) return true;
         return false;
      }
      if (!*name) return false;
      if (*pattern != '?' && tolower((unsigned char)*pattern) != tolower((unsigned char)*name))
         return false;
      ++pattern; ++name;
   }
   return !*name;
}

struct sFindState
{
   DIR *dir;
   char directory[300];
   char pattern[128];
};

bool FindFill(sFindState *state, sPlatformFileFind *find)
{
   struct dirent *entry;
   while ((entry = readdir(state->dir)) != NULL)
   {
      if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
         continue;
      if (!WildcardMatch(state->pattern, entry->d_name))
         continue;
      char full[600];
      struct stat st;
      snprintf(find->name, sizeof(find->name), "%s", entry->d_name);
      snprintf(full, sizeof(full), "%s%s%s", state->directory, Sep(state->directory), entry->d_name);
      find->size = 0;
      find->attributes = 0;
      if (stat(full, &st) == 0)
      {
         find->size = (uint64_t)st.st_size;
         if (S_ISDIR(st.st_mode)) find->attributes |= kPlatformFileDirectory;
      }
      return true;
   }
   return false;
}

struct sSemaMutex
{
   int sema;
   int owner;
   int depth;
};
}

// ---------------------------------------------------------------------------
// Display, memory, user settings

EXTERN int PlatformGetDisplayModes(ePlatformDisplayScope, sPlatformDisplayMode *modes,
                                   int capacity, int *native_width, int *native_height)
{
   if (native_width) *native_width = 640;
   if (native_height) *native_height = 480;
   if (modes && capacity > 0)
   {
      modes[0].width = 640;
      modes[0].height = 480;
      modes[0].bit_depth = 32;
      return 1;
   }
   return 0;
}

EXTERN float PlatformGetTextScale(void) { return 1.0f; }

EXTERN BOOL PlatformGetMemoryStatus(sPlatformMemoryStatus *status)
{
   if (!status) return FALSE;
   struct mallinfo mi = mallinfo();
   const uint32 total = 32u * 1024u * 1024u;
   memset(status, 0, sizeof(*status));
   status->total_physical_bytes = total;
   status->available_physical_bytes =
      (uint32)mi.fordblks + (total > (uint32)mi.arena ? total - (uint32)mi.arena : 0);
   status->total_virtual_bytes = total;
   status->available_virtual_bytes = status->available_physical_bytes;
   status->load_percent = 100 - (uint32)((uint64_t)status->available_physical_bytes * 100 / total);
   return TRUE;
}

// User settings live in a small key=value file next to the game data
// (the SSD is writable; a memory-card save layer is a later step).
static void UserStorePath(const char *store, char *path, size_t capacity)
{
   snprintf(path, capacity, "%s%s%s.usr", g_ps2DataRoot, Sep(g_ps2DataRoot), store ? store : "dark");
}

// The store is cached in memory. File operations on the memory card and on
// FAT over BDM are slow (creating, removing and renaming a file each take a
// noticeable fraction of a second), and the options menu writes seven
// values on exit, usually unchanged: only a real change rewrites the file.
namespace {
struct sUserStore { std::string name, text; bool loaded = false; };
sUserStore g_userStore;

sUserStore &LoadUserStore(const char *store)
{
   const char *name = store ? store : "dark";
   if (!g_userStore.loaded || g_userStore.name != name)
   {
      char path[300];
      g_userStore.name = name;
      g_userStore.text.clear();
      g_userStore.loaded = true;
      UserStorePath(store, path, sizeof(path));
      if (FILE *f = fopen(path, "r"))
      {
         char buf[512];
         size_t n;
         while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
            g_userStore.text.append(buf, n);
         fclose(f);
      }
   }
   return g_userStore;
}

// Offset of the "name=" line in text, or npos.
size_t FindUserLine(const std::string &text, const char *name)
{
   const size_t len = strlen(name);
   for (size_t pos = 0; pos < text.size();)
   {
      if (!text.compare(pos, len, name) && pos + len < text.size() && text[pos + len] == '=')
         return pos;
      const size_t nl = text.find('\n', pos);
      if (nl == std::string::npos) break;
      pos = nl + 1;
   }
   return std::string::npos;
}
}

EXTERN BOOL PlatformReadUserUInt(const char *store, const char *name, uint32 *value)
{
   if (!name || !value) return FALSE;
   const std::string &text = LoadUserStore(store).text;
   const size_t pos = FindUserLine(text, name);
   if (pos == std::string::npos) return FALSE;
   *value = (uint32)strtoul(text.c_str() + pos + strlen(name) + 1, NULL, 10);
   return TRUE;
}

EXTERN BOOL PlatformWriteUserUInt(const char *store, const char *name, uint32 value)
{
   if (!name) return FALSE;
   sUserStore &us = LoadUserStore(store);
   char line[160];
   snprintf(line, sizeof(line), "%s=%u\n", name, (unsigned)value);
   const size_t pos = FindUserLine(us.text, name);
   if (pos != std::string::npos)
   {
      size_t end = us.text.find('\n', pos);
      end = end == std::string::npos ? us.text.size() : end + 1;
      if (!us.text.compare(pos, end - pos, line))
         return TRUE;   // unchanged: no file write
      us.text.replace(pos, end - pos, line);
   }
   else
      us.text += line;

   char path[300];
   UserStorePath(store, path, sizeof(path));
   FILE *out = fopen(path, "w");
   if (!out) return FALSE;
   const bool ok = fwrite(us.text.data(), 1, us.text.size(), out) == us.text.size();
   return fclose(out) == 0 && ok;
}

// Write cache for one file. Opening, creating and closing files on the
// memory card or on FAT over BDM costs far more than the data: the options
// menu rewrote user.bnd twice (bindings, then appended controls) for ~3 s.
// Between Begin and End, PlatformCachedFopen of that path writes to RAM;
// End writes the file once, and only if its content changed.
namespace {
struct sFileCache { bool active = false; std::string path, data; };
sFileCache g_fileCache;

ssize_t FileCacheWrite(void *, const char *buf, size_t size)
{
   g_fileCache.data.append(buf, size);
   return (ssize_t)size;
}

bool ReadWholeFile(const char *path, std::string &out)
{
   FILE *f = fopen(path, "rb");
   if (!f) return false;
   char buf[1024];
   size_t n;
   out.clear();
   while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
      out.append(buf, n);
   fclose(f);
   return true;
}
}

extern "C" void PlatformFileCacheBegin(const char *path)
{
   g_fileCache.active = true;
   g_fileCache.path = path;
   if (!ReadWholeFile(path, g_fileCache.data))
      g_fileCache.data.clear();
}

extern "C" FILE *PlatformCachedFopen(const char *path, const char *mode)
{
   if (!g_fileCache.active || g_fileCache.path != path || (mode[0] != 'w' && mode[0] != 'a'))
      return fopen(path, mode);
   if (mode[0] == 'w')
      g_fileCache.data.clear();
   cookie_io_functions_t functions = {};
   functions.write = FileCacheWrite;
   return fopencookie(nullptr, "a", functions);
}

extern "C" void PlatformFileCacheEnd(void)
{
   if (!g_fileCache.active) return;
   g_fileCache.active = false;
   std::string old;
   if (ReadWholeFile(g_fileCache.path.c_str(), old) && old == g_fileCache.data)
      return;   // unchanged
   if (FILE *f = fopen(g_fileCache.path.c_str(), "wb"))
   {
      fwrite(g_fileCache.data.data(), 1, g_fileCache.data.size(), f);
      fclose(f);
   }
}

EXTERN const char *PlatformGetLanguageCode(void) { return "en"; }

// ---------------------------------------------------------------------------
// Batch mode, dialogs

EXTERN void PlatformSetBatchMode(BOOL enabled) { g_batchMode = enabled; }
EXTERN BOOL PlatformBatchMode(void) { return g_batchMode; }
EXTERN void PlatformBatchReportError(const char *title, const char *message)
{ PlatformShowError(title, message); }
EXTERN int PlatformBatchExitCode(void) { return 0; }

EXTERN void PlatformShowError(const char *title, const char *message)
{
   printf("[error] %s: %s\n", title ? title : "", message ? message : "");
   PlatformDiagnosticsLog("error", title ? title : "app", message ? message : "");
}

EXTERN BOOL PlatformAskYesNo(const char *title, const char *message)
{
   printf("[ask] %s: %s -> no\n", title ? title : "", message ? message : "");
   return FALSE;
}

EXTERN int PlatformPopupMenu(const char *const *, int, int, int) { return -1; }

// ---------------------------------------------------------------------------
// Clocks and threads

static uint64_t BusTicks(void) { return GetTimerSystemTime(); }

EXTERN uint32 PlatformMilliseconds(void)
{
   uint64_t t = (g_clockPausedAt ? g_clockPausedAt : BusTicks()) - g_clockPausedTotal;
   return (uint32)(t / (kBUSCLK / 1000));
}

EXTERN void PlatformSuspendApplicationClock(void)
{
   if (!g_clockPausedAt) g_clockPausedAt = BusTicks();
}

EXTERN void PlatformResumeApplicationClock(void)
{
   if (g_clockPausedAt)
   {
      g_clockPausedTotal += BusTicks() - g_clockPausedAt;
      g_clockPausedAt = 0;
      ++g_resumeGeneration;
   }
}

EXTERN uint32 PlatformApplicationResumeGeneration(void) { return g_resumeGeneration; }
EXTERN uint64_t PlatformCurrentThreadId(void) { return (uint64_t)GetThreadId(); }
EXTERN int PlatformReadKey(void) { return -1; }

// ---------------------------------------------------------------------------
// Heap, libraries, debugging

EXTERN size_t PlatformAllocationSize(void *allocation)
{ return allocation ? malloc_usable_size(allocation) : 0; }
EXTERN void PlatformHeapCheck(void) {}
EXTERN void PlatformHeapMinimize(void) { malloc_trim(0); }

// No dynamic loading on the EE.  Mission scripts are linked statically
// (docs/ps2-port.md, P4).
EXTERN void *PlatformLoadLibrary(const char *) { return NULL; }
EXTERN void *PlatformFindSymbol(void *, const char *) { return NULL; }
EXTERN void PlatformUnloadLibrary(void *) {}

EXTERN void PlatformDebugOutput(const char *text)
{
   if (text) fputs(text, stdout);
}

EXTERN void PlatformDiagnosticsStartSession(const char *application, int, const char *const *)
{
   snprintf(g_diagnosticsPath, sizeof(g_diagnosticsPath),
            "%s%sdarkengine-diagnostics.log", g_ps2DataRoot, Sep(g_ps2DataRoot));
   // Opened per line and closed again (see DiagnosticsAppend): FAT on BDM
   // only records the file size on close, and the console is usually
   // switched off with the game still running.
   remove(g_diagnosticsPath);
   g_diagnostics = (FILE *)1;
   char line[300];
   snprintf(line, sizeof(line), "session %s (ps2)\n", application ? application : "");
   DiagnosticsAppend(line);
}

EXTERN void PlatformDiagnosticsInstallCrashHandlers(void) {}

EXTERN void PlatformDiagnosticsLog(const char *severity, const char *subsystem,
                                   const char *message)
{
   if (!g_diagnostics) return;
   char line[1024];
   snprintf(line, sizeof(line), "[%s] %s: %s\n", severity ? severity : "",
            subsystem ? subsystem : "", message ? message : "");
   DiagnosticsAppend(line);
}

EXTERN void PlatformDiagnosticsLogStack(const char *, const char *, int) {}
EXTERN const char *PlatformDiagnosticsPath(void) { return g_diagnosticsPath; }

EXTERN ePlatformAssertAction PlatformShowAssert(const char *message)
{
   printf("[assert] %s\n", message ? message : "");
   PlatformDiagnosticsLog("assert", "engine", message);
   return kPlatformAssertIgnore;
}

EXTERN void PlatformDebugBreak(void) { __builtin_trap(); }

EXTERN void PlatformExitProcess(int status)
{
   g_diagnostics = NULL;
   exit(status);
}

// ---------------------------------------------------------------------------
// Clipboard and text input

EXTERN BOOL PlatformSetClipboardText(const char *text)
{
   snprintf(g_clipboard, sizeof(g_clipboard), "%s", text ? text : "");
   return TRUE;
}

EXTERN int PlatformGetClipboardText(char *text, int capacity)
{
   if (!text || capacity <= 0) return 0;
   snprintf(text, capacity, "%s", g_clipboard);
   return (int)strlen(text);
}

EXTERN void PlatformSetTextInputActive(BOOL active) { g_textInput = active; }
EXTERN BOOL PlatformTextInputActive(void) { return g_textInput; }

// ---------------------------------------------------------------------------
// Paths, processes, directory search

EXTERN BOOL PlatformGetCurrentDirectory(char *path, int capacity)
{
   if (!path || capacity <= 0) return FALSE;
   if (getcwd(path, capacity)) return TRUE;
   snprintf(path, capacity, "%s", g_ps2DataRoot);
   return TRUE;
}

EXTERN BOOL PlatformGetExecutableDirectory(char *path, int capacity)
{
   if (!path || capacity <= 0 || !g_ps2ExecutableDir[0]) return FALSE;
   snprintf(path, capacity, "%s", g_ps2ExecutableDir);
   return TRUE;
}

EXTERN BOOL PlatformRunProcess(const char *, const char *const *, int, const char *,
                               tPlatformProcessOutput, void *, uint32 *exit_code)
{
   if (exit_code) *exit_code = 1;
   return FALSE;
}

EXTERN BOOL PlatformRelaunchSelf(const char *const *, int, const char *) { return FALSE; }

EXTERN BOOL PlatformResolvePath(const char *path, char *resolved, int capacity)
{
   struct stat st;
   if (!path || !resolved || capacity <= 0) return FALSE;
   // Like the desktop resolver, keep relative paths relative: callers such
   // as the resource store join them onto an already-anchored directory.
   // ps2_main chdir()s to the data root, so newlib resolves them from there.
   if (!strchr(path, ':') && path[0] != '/' && path[0] != '\\')
   {
      size_t n = 0;
      if (path[0] == '.' && (path[1] == '/' || path[1] == '\\')) path += 2;
      for (; *path && n + 1 < (size_t)capacity; ++path)
         resolved[n++] = *path == '\\' ? '/' : *path;
      resolved[n] = 0;
      return stat(n ? resolved : ".", &st) == 0;
   }
   NormalizePath(path, resolved, (size_t)capacity);
   return stat(resolved, &st) == 0;
}

EXTERN BOOL PlatformCopyFiles(const char *pattern, const char *source_dir,
                              const char *destination_dir)
{
   char spec[300];
   sPlatformFileFind find;
   BOOL ok = TRUE;
   snprintf(spec, sizeof(spec), "%s%s%s", source_dir, Sep(source_dir), pattern);
   if (!PlatformFindFirst(spec, &find)) return TRUE;
   do
   {
      char from[600], to[600], src[600], dst[600];
      static char buffer[64 * 1024];
      FILE *in, *out;
      size_t n;
      if (find.attributes & kPlatformFileDirectory) continue;
      snprintf(from, sizeof(from), "%s%s%s", source_dir, Sep(source_dir), find.name);
      snprintf(to, sizeof(to), "%s%s%s", destination_dir, Sep(destination_dir), find.name);
      NormalizePath(from, src, sizeof(src));
      NormalizePath(to, dst, sizeof(dst));
      in = fopen(src, "rb");
      out = in ? fopen(dst, "wb") : NULL;
      if (!in || !out) ok = FALSE;
      while (in && out && (n = fread(buffer, 1, sizeof(buffer), in)) > 0)
         if (fwrite(buffer, 1, n, out) != n) { ok = FALSE; break; }
      if (in) fclose(in);
      if (out) fclose(out);
   } while (PlatformFindNext(&find));
   PlatformFindClose(&find);
   return ok;
}

EXTERN BOOL PlatformFindFirst(const char *pattern, sPlatformFileFind *find)
{
   char full[300];
   const char *slash;
   sFindState *state;
   if (!pattern || !find) return FALSE;
   NormalizePath(pattern, full, sizeof(full));
   state = (sFindState *)calloc(1, sizeof(*state));
   if (!state) return FALSE;
   slash = strrchr(full, '/');
   if (slash)
   {
      size_t len = (size_t)(slash - full);
      memcpy(state->directory, full, len);
      state->directory[len] = 0;
      snprintf(state->pattern, sizeof(state->pattern), "%s", slash + 1);
   }
   else if (const char *colon = strchr(full, ':'))
   {
      // "host:*.mis": the device root is the directory.
      size_t len = (size_t)(colon - full) + 1;
      memcpy(state->directory, full, len);
      state->directory[len] = 0;
      snprintf(state->pattern, sizeof(state->pattern), "%s", colon + 1);
   }
   else
   {
      snprintf(state->directory, sizeof(state->directory), "%s", g_ps2DataRoot);
      snprintf(state->pattern, sizeof(state->pattern), "%s", full);
   }
   state->dir = opendir(state->directory);
   if (!state->dir || !FindFill(state, find))
   {
      if (state->dir) closedir(state->dir);
      free(state);
      find->implementation = NULL;
      return FALSE;
   }
   find->implementation = state;
   return TRUE;
}

EXTERN BOOL PlatformFindNext(sPlatformFileFind *find)
{
   sFindState *state = find ? (sFindState *)find->implementation : NULL;
   return state && FindFill(state, find);
}

EXTERN void PlatformFindClose(sPlatformFileFind *find)
{
   sFindState *state = find ? (sFindState *)find->implementation : NULL;
   if (!state) return;
   closedir(state->dir);
   free(state);
   find->implementation = NULL;
}

// ---------------------------------------------------------------------------
// Synchronization

EXTERN BOOL PlatformMutexInit(sPlatformMutex *mutex)
{
   ee_sema_t desc;
   sSemaMutex *m;
   if (!mutex) return FALSE;
   m = (sSemaMutex *)malloc(sizeof(*m));
   if (!m) return FALSE;
   memset(&desc, 0, sizeof(desc));
   desc.init_count = 1;
   desc.max_count = 1;
   m->sema = CreateSema(&desc);
   m->owner = -1;
   m->depth = 0;
   if (m->sema < 0) { free(m); return FALSE; }
   mutex->implementation = m;
   return TRUE;
}

EXTERN void PlatformMutexTerm(sPlatformMutex *mutex)
{
   sSemaMutex *m = mutex ? (sSemaMutex *)mutex->implementation : NULL;
   if (!m) return;
   DeleteSema(m->sema);
   free(m);
   mutex->implementation = NULL;
}

// Recursive: the sound mixer re-enters its lock from callbacks.
EXTERN void PlatformMutexLock(sPlatformMutex *mutex)
{
   sSemaMutex *m = mutex ? (sSemaMutex *)mutex->implementation : NULL;
   int self = GetThreadId();
   if (!m) return;
   if (m->owner == self) { ++m->depth; return; }
   WaitSema(m->sema);
   m->owner = self;
   m->depth = 1;
}

EXTERN void PlatformMutexUnlock(sPlatformMutex *mutex)
{
   sSemaMutex *m = mutex ? (sSemaMutex *)mutex->implementation : NULL;
   if (!m || m->owner != GetThreadId()) return;
   if (--m->depth == 0)
   {
      m->owner = -1;
      SignalSema(m->sema);
   }
}

// Single-core EE without LL/SC: a short interrupt-disabled section is atomic.
#define ATOMIC_BODY(expr) do { DI(); expr; EI(); } while (0)

EXTERN long PlatformAtomicLoad(volatile long *value) { return *value; }
EXTERN long PlatformAtomicIncrement(volatile long *value)
{ long r; ATOMIC_BODY(r = ++*value); return r; }
EXTERN long PlatformAtomicDecrement(volatile long *value)
{ long r; ATOMIC_BODY(r = --*value); return r; }
EXTERN long PlatformAtomicExchange(volatile long *value, long replacement)
{ long r; ATOMIC_BODY(r = *value; *value = replacement); return r; }
EXTERN long PlatformAtomicAdd(volatile long *value, long amount)
{ long r; ATOMIC_BODY(r = *value; *value += amount); return r; }
EXTERN long PlatformAtomicCompareExchange(volatile long *value, long replacement, long expected)
{ long r; ATOMIC_BODY(r = *value; if (r == expected) *value = replacement); return r; }

// ---------------------------------------------------------------------------
// platform_io_posix.h

EXTERN FILE *PlatformFopen(const char *path, const char *mode)
{
   char full[300];
   NormalizePath(path, full, sizeof(full));
   return fopen(full, mode);
}

EXTERN int PlatformOpen(const char *path, int flags, ...)
{
   char full[300];
   int mode = 0644;
   if (flags & O_CREAT)
   {
      va_list args;
      va_start(args, flags);
      mode = va_arg(args, int);
      va_end(args);
   }
   NormalizePath(path, full, sizeof(full));
   return open(full, flags, mode);
}

// Big files through our IOP module fastfile (src/entry/iop/fastfile.c): a
// seek there does not follow the file's cluster chain. The descriptors are
// fileXio's, not newlib's. Ps2FastOpen returns a negative number if the file
// cannot be opened that way; the caller then uses the normal path.
EXTERN bool g_ps2FastFile = false;   // set once the module is loaded

EXTERN int Ps2FastOpen(const char *path)
{
   char name[310] = "fast:";
   if (!g_ps2FastFile) return -1;
   NormalizePath(path, name + 5, sizeof(name) - 5);
   // No cluster chains there, and nothing the module could read directly.
   if (strncmp(name + 5, "host", 4) == 0 || strncmp(name + 5, "cdrom", 5) == 0) return -1;
   return fileXioOpen(name, FIO_O_RDONLY, 0);
}

EXTERN int Ps2FastRead(int fd, void *buffer, int size) { return fileXioRead(fd, buffer, size); }
EXTERN int Ps2FastSeek(int fd, int offset, int whence) { return fileXioLseek(fd, offset, whence); }
EXTERN int Ps2FastClose(int fd) { return fileXioClose(fd); }

EXTERN int PlatformAccess(const char *path, int)
{
   char full[300];
   struct stat st;
   NormalizePath(path, full, sizeof(full));
   return stat(full, &st) == 0 ? 0 : -1;
}

EXTERN int PlatformChangeDirectory(const char *path)
{
   char full[300];
   NormalizePath(path, full, sizeof(full));
   return chdir(full);
}

EXTERN int PlatformRemoveDirectory(const char *path)
{
   char full[300];
   NormalizePath(path, full, sizeof(full));
   return rmdir(full);
}

EXTERN int PlatformUnlink(const char *path)
{
   char full[300];
   NormalizePath(path, full, sizeof(full));
   return unlink(full);
}

#endif // _EE || DARK_PLATFORM_PS2
