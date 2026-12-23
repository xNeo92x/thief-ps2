// StreamExists: same answers as before, how many questions to the disc
#include <storeapi.h>
#include <storeman.h>
#include <zipstfct.h>
#include <filestrm.h>
#include <filespec.h>
#include <filepath.h>
#include <str.h>
#include <vector>
#include <string>
#include <random>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#undef lseek
#undef read
#undef close
static long g_stats, g_opendirs;
extern "C" int ShimOpen(const char* n, int f, ...) { return open(n, f); }
extern "C" int ShimClose(int fd) { return close(fd); }
extern "C" off_t ShimLseek(int fd, off_t o, int w) { return lseek(fd, o, w); }
extern "C" ssize_t ShimRead(int fd, void* p, size_t n) { return read(fd, p, n); }
extern "C" uint32 ShimMs(void) { return 5000; }
extern "C" unsigned long Ps2PurgeResourceCache(unsigned long) { return 0; }
extern "C" void _ResThreadLock(void) {}
extern "C" void _ResThreadUnlock(void) {}
extern "C" int stat(const char* p, struct stat* s) { ++g_stats; return fstatat(AT_FDCWD, p, s, 0); }
extern "C" int lstat(const char* p, struct stat* s) { return fstatat(AT_FDCWD, p, s, AT_SYMLINK_NOFOLLOW); }
int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  std::string base = argv[1];
  chdir(base.c_str());
  auto* pMan = new cStorageManager{};
  IStoreFactory* pFac = MakeZipStorageFactory(); pMan->RegisterFactory(pFac); pFac->Release();
  const char* dirs[] = { "", "RES/", "SAVES/", "LEER/", "GIBTSNICHT/", "RES\\", "RES/tief/" };
  const char* names[] = { "DARK.GAM", "dark.gam", "Foo.wav", "foo.wav", "FOO.WAV", "foo.pcx", "a b.txt", "RES", "SAVES", "tief", "snd.crf", "none.wav", "RES/snd.crf", "RES\\snd.crf",
     "tief/drin.wav", "tief\\drin.wav", "drin.wav", "windlp1.wav", "windlp1.mp3", "x.tga", "..", ".", "noext", "NOEXT" };
  std::mt19937 rng(3);
  for (int round = 0; round < 3; ++round)
    for (auto* d : dirs) {
      IStore* st = pMan->GetStore((base + "/" + d).c_str(), FALSE);
      if (!st) { printf("%d [%s] no storage\n", round, d); continue; }
      for (auto* n : names) printf("%d [%s] %s = %d\n", round, d, n, !!st->StreamExists(n));
      for (auto* n : { "DARK.GAM", "Foo.wav", "snd.crf", "drin.wav", "fehlt.wav" }) {
        IStoreStream* s = st->OpenStream(n, 0); char b[64] = {}; long r = -1;
        if (s) { r = s->Read(60, b); s->Close(); s->Release(); }
        printf("%d [%s] open %s: %ld '%s'\n", round, d, n, r, b); }
      if (round == 1) st->Refresh(FALSE);
      st->Release(); }
  long s0 = g_stats;
  { IStore* st = pMan->GetStore((base + "/RES/").c_str(), FALSE); char n[32];
    for (int i = 0; i < 200; ++i) { sprintf(n, "ton%d.wav", i); st->StreamExists(n); }
    fprintf(stderr, "200 new names: %ld questions to the disc\n", g_stats - s0); st->Release(); }
  // path arithmetic (filesystem.cpp)
  for (auto* p : { "RES", "RES\\", "res/", ".\\RES", "./RES/", "RES\\tief\\drin.wav", "a\\b\\c.txt", "", "GIBTSNICHT\\x", "..\\RES" }) {
    cFilePath fp(p); cFileSpec fs(fp, "sub\\name.ext"); cStr full; fs.GetFullPath(full);
    printf("path '%s' -> '%s' there=%d | '%s' '%s' | %s\n", p, fp.GetPathName(), !!fp.PathExists(), fs.GetName(), fs.GetFileName(), (const char*)full); }
  pMan->Close(); pMan->Release(); _exit(0); }
