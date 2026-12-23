// PC test of the PS2 sound chain with the real sources: archive resource ->
// sound source (auxsnd, sndsrc) -> ADPCM decoder -> ring -> mixer.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
#include <string>
#include <random>
#include <map>
#include <memory>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>
#define private public
#define protected public
#include "ps2_audsrv.cpp"
#undef private
#undef protected
#include <sndsrc.h>
#include <playlist.h>
#include <resapi.h>
#include <auxsnd.h>
extern "C" { void *_gp; }

struct Wav
{
   std::string name;
   std::vector<uint8_t> file;
   int fmt = 0, ch = 0, rate = 0, bits = 0, align = 0;
   uint32_t dataOff = 0, dataLen = 0, samples = 0;
};
static const int g_steps[89] = {7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767};
static const int g_idx[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

// independent reference decoder: the whole file as 16-bit frames
static std::vector<int16_t> Decode(const Wav &w)
{
   std::vector<int16_t> o;
   const uint8_t *d = w.file.data() + w.dataOff;
   if (w.fmt == 1)
   {
      for (uint32_t i = 0; i < w.dataLen / (w.bits / 8); ++i)
         o.push_back(w.bits == 8 ? (int16_t)((d[i] - 128) * 256) : (int16_t)(d[2 * i] | d[2 * i + 1] << 8));
      return o;
   }
   for (uint32_t b = 0; b + 4 <= w.dataLen && o.size() < w.samples; b += w.align)
   {
      int p = (int16_t)(d[b] | d[b + 1] << 8), x = d[b + 2];
      o.push_back(p);
      for (uint32_t k = b + 4; k < b + w.align && k < w.dataLen; ++k)
         for (int h = 0; h < 2; ++h)
         {
            const int c = h ? d[k] >> 4 : d[k] & 15, s = g_steps[x];
            int v = s >> 3;
            if (c & 4) v += s;
            if (c & 2) v += s >> 1;
            if (c & 1) v += s >> 2;
            p = std::max(-32768, std::min(32767, p + (c & 8 ? -v : v)));
            x = std::max(0, std::min(88, x + g_idx[c & 7]));
            o.push_back(p);
         }
   }
   if (o.size() > w.samples) o.resize(w.samples);
   return o;
}

// every `every`th sound of the common format, and all others
static std::vector<Wav> Load(int every, uint32_t minSize)
{
   std::vector<Wav> v;
   int fd = open((std::string(getenv("THIEF_DATA")) + "/RES/snd.crf").c_str(), O_RDONLY);
   long sz = lseek(fd, 0, SEEK_END);
   uint8_t e[22];
   pread(fd, e, 22, sz - 22);
   unsigned n = e[10] | e[11] << 8, len = *(unsigned *)(e + 12), off = *(unsigned *)(e + 16);
   std::vector<uint8_t> d(len);
   pread(fd, d.data(), len, off);
   size_t p = 0;
   int k = 0;
   for (unsigned i = 0; i < n; ++i)
   {
      uint8_t *r = &d[p];
      unsigned fl = r[28] | r[29] << 8, xl = r[30] | r[31] << 8, cl = r[32] | r[33] << 8;
      unsigned us, h;
      memcpy(&us, r + 24, 4);
      memcpy(&h, r + 42, 4);
      Wav w;
      w.name.assign((char *)r + 46, fl);
      p += 46 + fl + xl + cl;
      if (us < minSize) continue;
      uint8_t lh[30];
      pread(fd, lh, 30, h);
      std::vector<uint8_t> f(us);
      pread(fd, f.data(), us, h + 30 + (lh[26] | lh[27] << 8) + (lh[28] | lh[29] << 8));
      if (memcmp(f.data(), "RIFF", 4)) continue;
      size_t q = 12;
      while (q + 8 <= f.size())
      {
         uint32_t l;
         memcpy(&l, &f[q + 4], 4);
         if (!memcmp(&f[q], "fmt ", 4))
         {
            w.fmt = f[q + 8] | f[q + 9] << 8;
            w.ch = f[q + 10];
            memcpy(&w.rate, &f[q + 12], 4);
            w.align = f[q + 20] | f[q + 21] << 8;
            w.bits = f[q + 22];
         }
         if (!memcmp(&f[q], "fact", 4)) memcpy(&w.samples, &f[q + 8], 4);
         if (!memcmp(&f[q], "data", 4))
         {
            w.dataOff = q + 8;
            w.dataLen = std::min<uint32_t>(l, f.size() - q - 8);
            break;
         }
         q += 8 + l + (l & 1);
      }
      if (w.fmt == 17 && w.rate == 22050 && k++ % every) continue;
      if (!w.dataLen) continue;
      if (w.fmt == 1) w.samples = w.dataLen / (w.bits / 8 * w.ch);
      w.file.swap(f);
      v.push_back(std::move(w));
   }
   close(fd);
   return v;
}

static cPs2SndMixer *g_mix;
static bool g_preempt;
static std::mt19937 g_rng(7);
static std::vector<int16_t> g_out;
static long g_partial, g_beyond;
static int R(int k) { return (int)(g_rng() % k); }
static void Chunk()
{
   g_mix->MixChunk();
   g_out.insert(g_out.end(), g_mix->mOut, g_mix->mOut + kChunkFrames * 2);
}

struct FakeRes : IRes
{
   Wav *w;
   int refs = 1;
   FakeRes(Wav *x) : w(x) {}
   STDMETHOD(QueryInterface)(REFIID, void **) { return E_NOINTERFACE; }
   STDMETHOD_(ULONG, AddRef)() { return ++refs; }
   STDMETHOD_(ULONG, Release)() { return --refs; }
   STDMETHOD_(void *, Lock)() { return w->file.data(); }
   STDMETHOD_(void, Unlock)() {}
   STDMETHOD_(unsigned, GetLockCount)() { return 0; }
   STDMETHOD_(IResType *, GetType)() { return 0; }
   STDMETHOD_(const char *, GetName)() { return w->name.c_str(); }
   STDMETHOD_(void, GetCanonPath)(char **) {}
   STDMETHOD_(void, GetCanonPathName)(char **) {}
   STDMETHOD_(IStore *, GetCanonStore)() { return 0; }
   STDMETHOD_(void, GetVariant)(char **) {}
   STDMETHOD_(IStore *, GetStore)() { return 0; }
   STDMETHOD_(void, GetStreamName)(BOOL, char **) {}
   STDMETHOD_(void *, DataPeek)() { return 0; }
   STDMETHOD_(BOOL, Drop)() { return FALSE; }
   STDMETHOD_(long, GetSize)() { return w->file.size(); }
   STDMETHOD_(void *, Extract)(void *) { return 0; }
   STDMETHOD_(void *, PreLoad)() { return 0; }
   STDMETHOD_(int, ExtractPartial)(const long a, const long b, void *p)
   {
      ++g_partial;
      long n = std::min<long>(b + 1, w->file.size()) - a;
      if (n != b + 1 - a) ++g_beyond;   // the last ADPCM block may be short
      if (n < 0) n = 0;
      // the mixer thread may run while the game thread decodes
      if (g_preempt && R(40) == 0) Chunk();
      memcpy(p, w->file.data() + a, n);
      return n;
   }
   STDMETHOD_(void, ExtractBlocks)(void *, const long, tResBlockCallback, void *) {}
   STDMETHOD_(BOOL, AsyncLock)(const int) { return FALSE; }
   STDMETHOD_(BOOL, AsyncExtract)(const int, void *, const long) { return FALSE; }
   STDMETHOD_(BOOL, AsyncPreload)() { return FALSE; }
   STDMETHOD_(BOOL, IsAsyncFulfilled)() { return TRUE; }
   STDMETHOD(AsyncKill)() { return 0; }
   STDMETHOD(GetAsyncResult)(void **) { return 0; }
   STDMETHOD_(void, SetAppData)(DWORD) {}
   STDMETHOD_(DWORD, GetAppData)() { return 0; }
};

struct Voice
{
   std::unique_ptr<FakeRes> res;
   std::vector<int16_t> ref;
   Wav *w = 0;
   ISndSample *smp = 0;
   ISndSource *src = 0;
   char *buf = 0;
   size_t start = 0;
   int ends = 0, loops = 0, wantLoops = 1;
   int32 gl = 0, gr = 0;
   uint32 step = 0;
   bool ring = false;
};
static void EndCB(ISndSample *s, void *p) { ((Voice *)p)->ends++; s->Release(); }
static void LoopCB(ISndSource *, uint32 *a) { Voice *v; memcpy(&v, a + 1, sizeof v); v->loops++; }

// kind 0: one-shot from memory, 1: streamed, 2: streamed loop, 3: loop from memory
static bool Start(Voice &v, int kind, int loops, int volume)
{
   v.res.reset(new FakeRes(v.w));
   v.ref = Decode(*v.w);
   v.wantLoops = loops;
   ISndMixer *m = g_mix;
   void *mem = v.w->file.data();
   const uint32 len = v.w->file.size();
   if (kind == 0) v.smp = CreateMemSoundSource(m, mem, len, EndCB, &v);
   else if (kind == 1) v.smp = CreateNRezStreamedSoundSource(m, v.res.get(), &v.buf, EndCB, &v, &v.src);
   else if (kind == 2) v.smp = CreateNRezStreamedSoundSourceLooped(m, v.res.get(), EndCB, &v, &v.src, loops, LoopCB, &v);
   else v.smp = CreateMemSoundSourceLooped(m, mem, len, EndCB, &v, &v.src, loops, LoopCB, &v);
   if (!v.smp)
   {
      printf("ERROR: %s (kind %d) could not be created\n", v.w->name.c_str(), kind);
      return false;
   }
   v.smp->SetVolume(volume);
   v.start = g_out.size() / 2;
   v.smp->Play();
   cPs2SndSample *s = (cPs2SndSample *)v.smp;
   v.gl = s->mGainL;
   v.gr = s->mGainR;
   v.step = s->mStep;
   v.ring = (s->mStateFlags & kSndFlagStream) != 0;
   return true;
}

// adds the voice's expected output to sum (from frame 0 of g_out on)
static void Expect(const Voice &v, std::vector<int32_t> &sum)
{
   const int ch = v.w->ch;
   const uint64_t one = v.ref.size() / ch, frames = one * (uint64_t)v.wantLoops;
   for (uint64_t i = 0;; ++i)
   {
      const uint64_t pos = i * v.step, f = pos >> 16;
      if (v.ring ? f + 1 >= frames : f >= frames) break;
      const size_t o = v.start + i;
      if (o * 2 + 1 >= sum.size()) break;
      const uint64_t g = f + 1 < frames ? f + 1 : f;
      const int t = (pos >> 1) & 0x7fff;
      auto S = [&](uint64_t k, int c) { return (int)v.ref[(k % one) * ch + c]; };
      const int l = S(f, 0) + (((S(g, 0) - S(f, 0)) * t) >> 15);
      const int r = S(f, ch - 1) + (((S(g, ch - 1) - S(f, ch - 1)) * t) >> 15);
      sum[o * 2] += (l * v.gl) >> 15;
      sum[o * 2 + 1] += (r * v.gr) >> 15;
   }
}
static long Compare(const std::vector<int32_t> &sum, const char *what)
{
   long bad = 0;
   for (size_t i = 0; i < g_out.size(); ++i)
   {
      const int e = std::max(-32768, std::min(32767, (int)sum[i]));
      if (e != g_out[i] && bad++ < 2)
         printf("  %s: output value %zu (%.3f s) is %d instead of %d\n", what, i / 2, i / 2 / 22050.0, g_out[i], e);
   }
   return bad;
}

// game frames of 16.7 ms with hitches; mixer chunks of 23.2 ms in real time
template <class DONE> static void Run(double seconds, double maxHitch, DONE done)
{
   double game = 0, mix = 0;
   while (game < seconds && !done())
   {
      game += R(25) ? 1 / 60.0 : R(1000) / 1000.0 * maxHitch;
      while (mix + 512 / 22050.0 <= game) { Chunk(); mix += 512 / 22050.0; }
      g_preempt = true;
      g_mix->Update();
      g_preempt = false;
   }
}

int main(int argc, char **argv)
{
   setvbuf(stdout, 0, _IOLBF, 0);
   std::vector<Wav> wavs = Load(argc > 1 ? atoi(argv[1]) : 60, 2000);
   ISndMixer *m;
   if (!SndCreatePs2Mixer(&m, NULL)) return 1;
   g_mix = (cPs2SndMixer *)m;
   sSndAttribs a{};
   a.dataType = kSndDataPCM;
   a.sampleRate = 22050;
   a.nChannels = 2;
   a.bitsPerSample = 16;
   g_mix->Init(NULL, 22, &a);

   std::map<std::string, int> kinds;
   long bad = 0, n = 0;
   for (Wav &w : wavs)
   {
      char k[80];
      snprintf(k, sizeof k, "format %d, %d channel, %d Hz, %d bit", w.fmt, w.ch, w.rate, w.bits);
      kinds[k]++;
      for (int kind = 0; kind < 4; ++kind)
      {
         g_out.clear();
         Voice v;
         v.w = &w;
         const int loops = kind >= 2 ? 1 + R(4) : 1;
         if (!Start(v, kind, loops, 0)) { ++bad; continue; }
         Run(w.samples / (double)w.rate * loops + 5, w.rate > 22050 || w.ch * w.bits > 16 ? 0.18 : 0.22, [&] { return v.ends > 0; });
         g_mix->Update();
         std::vector<int32_t> sum(g_out.size());
         Expect(v, sum);
         ++n;
         const long b = Compare(sum, w.name.c_str());
         if (b || v.ends != 1 || (kind >= 2 && v.loops != loops))
         {
            ++bad;
            printf("  ^ kind %d, %s, %d passes: %ld wrong, end %dx, loop messages %d\n", kind, k, loops, b, v.ends, v.loops);
         }
      }
   }
   printf("one by one: %ld playbacks, %ld wrong\n", n, bad);
   for (auto &x : kinds) printf("   %4d x %s\n", x.second, x.first.c_str());

   // many voices at once, started at random
   {
      g_out.clear();
      std::vector<std::unique_ptr<Voice>> vs;
      int alive = 0;
      double t = 0, mt = 0;
      while (t < 120)
      {
         t += R(30) ? 1 / 60.0 : R(180) / 1000.0;
         while (mt + 512 / 22050.0 <= t) { Chunk(); mt += 512 / 22050.0; }
         g_preempt = true;
         g_mix->Update();
         g_preempt = false;
         alive = 0;
         for (auto &v : vs) alive += v->ends == 0;
         if (alive < 16 && R(4) == 0)
         {
            auto v = std::make_unique<Voice>();
            v->w = &wavs[R(wavs.size())];
            const int kind = R(4);
            if (Start(*v, kind, kind >= 2 ? 1 + R(3) : 1, -600 - R(2500))) vs.push_back(std::move(v));
         }
      }
      printf("at once: %zu started, %d active at the end, most slots %d, heap buffers %d\n", vs.size(), alive, g_slotsMax, g_slotMisses);
      std::vector<int32_t> sum(g_out.size());
      for (auto &v : vs) Expect(*v, sum);
      const long b = Compare(sum, "at once");
      printf("at once: %zu output values, %ld wrong\n", g_out.size(), b);
      bad += b != 0;
      for (auto &v : vs) if (!v->ends) v->smp->Stop();
      g_mix->Update();
      long ended = 0;
      for (auto &v : vs) { ended += v->ends; if (v->ends != 1) ++bad; }
      printf("ended: %ld of %zu, slots in use %d, samples %d\n", ended, vs.size(), g_slotsUsed, g_sndLive);
      if (g_slotsUsed || g_sndLive) ++bad;
   }

   // an endless loop and long hitches: gaps, but it goes on; then its gate ends it
   {
      Voice v;
      v.w = &wavs[0];
      g_out.clear();
      Start(v, 2, 0, 0);
      Run(60, 2.0, [] { return false; });
      const uint32 played = ((cPs2SndSample *)v.smp)->mPlayedBytes;
      printf("stalls up to 2 s: %.1f s of 60 played, %d passes reported\n", played / (double)(v.w->rate * 2 * v.w->ch), v.loops);
      v.src->SetGate(0, 1);
      Run(60, 0.02, [&] { return v.ends > 0; });
      printf("loop ended by the gate: %s\n", v.ends == 1 ? "yes" : "NO");
      if (v.ends != 1) ++bad;
   }
   printf("partial reads %ld, shortened at the end %ld\n", g_partial, g_beyond);
   printf("RESULT: %ld errors\n", bad);
   return bad != 0;
}
