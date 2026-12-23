// PC test: the PS2 mixer's sections and the table ADPCM decoder against the
// loops they replaced, bit for bit.
#include "lgstub.h"
#include "imaadpcm.h"
#define IMAHeaderWord OldIMAHeaderWord
#include "old_imaadpcm.h"
#undef IMAHeaderWord
#include "ps2_mix.h"
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <vector>
#include <random>
#include <chrono>

struct Old
{
   const uint8_t *mData; uint32 mDataLen, mWritePos, mQueuedBytes, mPlayedBytes, mFrames;
   uint64_t mCursor; uint32 mStep; int32 mGainL, mGainR, mLowpassCoef, mLowpassL, mLowpassR;
   int bits, ch; bool stream, loop, active;
   uint32 FrameBytes() const { return bits / 8 * ch; }
   void Fetch(uint32 offset, int32 &left, int32 &right) const
   {
      const uint8 *p = mData + offset;
      if (bits == 8) { left = (static_cast<int32>(p[0]) - 128) << 8; right = ch == 2 ? (static_cast<int32>(p[1]) - 128) << 8 : left; }
      else { const short *s = reinterpret_cast<const short *>(p); left = s[0]; right = ch == 2 ? s[1] : left; }
   }
   void Mix(int32 *accum, int frames)
   {
      const int32 gl = mGainL, gr = mGainR, lp = mLowpassCoef;
      const bool filtered = lp < 32768;
      const uint64_t step = static_cast<uint64_t>(mStep) << 16;
      uint32 consumed = 0; const uint32 fb = FrameBytes(); uint32 readBase = 0;
      if (stream) { readBase = mWritePos + mDataLen - mQueuedBytes; if (readBase >= mDataLen) readBase -= mDataLen; }
      const uint32 queuedFrames = stream ? mQueuedBytes / fb : 0;
      for (int i = 0; i < frames; ++i)
      {
         uint32 frame = static_cast<uint32>(mCursor >> 32);
         if (stream) { if (frame + 1 >= queuedFrames) break; }
         else if (frame >= mFrames)
         {
            if (!loop || mFrames == 0) { active = false; break; }
            mCursor -= static_cast<uint64_t>(mFrames) << 32; frame -= mFrames;
         }
         int32 l0, r0, l1, r1;
         const uint32 next = stream ? frame + 1 : (frame + 1 < mFrames ? frame + 1 : (loop ? 0 : frame));
         uint32 o0 = frame * fb, o1 = next * fb;
         if (stream) { o0 += readBase; if (o0 >= mDataLen) o0 -= mDataLen; o1 += readBase; if (o1 >= mDataLen) o1 -= mDataLen; }
         Fetch(o0, l0, r0); Fetch(o1, l1, r1);
         const int32 t = static_cast<int32>((mCursor >> 17) & 0x7fff);
         int32 l = l0 + (((l1 - l0) * t) >> 15), r = r0 + (((r1 - r0) * t) >> 15);
         if (filtered) { mLowpassL += ((l - mLowpassL) * lp) >> 15; mLowpassR += ((r - mLowpassR) * lp) >> 15; l = mLowpassL; r = mLowpassR; }
         accum[i * 2] += (l * gl) >> 15; accum[i * 2 + 1] += (r * gr) >> 15;
         mCursor += step;
      }
      if (stream)
      {
         consumed = static_cast<uint32>(mCursor >> 32);
         const uint32 bytes = std::min(consumed * fb, mQueuedBytes);
         mQueuedBytes -= bytes; mPlayedBytes += bytes; mCursor -= static_cast<uint64_t>(consumed) << 32;
      }
   }
};
static void NewMix(Old &o, int32 *accum, int frames)
{
   const uint32 fb = o.FrameBytes();
   sPs2MixVoice v; v.data = o.mData; v.dataLen = o.mDataLen; v.readBase = 0; v.frames = o.mFrames; v.bits = o.bits; v.channels = o.ch; v.ring = o.stream; v.loop = o.loop;
   if (v.ring) { v.readBase = o.mWritePos + o.mDataLen - o.mQueuedBytes; if (v.readBase >= o.mDataLen) v.readBase -= o.mDataLen; v.frames = o.mQueuedBytes / fb; }
   v.cursor = o.mCursor; v.step = o.mStep; v.gains.left = o.mGainL; v.gains.right = o.mGainR; v.gains.lowpass = o.mLowpassCoef; v.gains.stateL = o.mLowpassL; v.gains.stateR = o.mLowpassR;
   if (!Ps2MixVoice(accum, frames, v)) o.active = false;
   o.mCursor = v.cursor; o.mLowpassL = v.gains.stateL; o.mLowpassR = v.gains.stateR;
   if (v.ring) { const uint32 consumed = (uint32)(o.mCursor >> 32); const uint32 bytes = std::min(consumed * fb, o.mQueuedBytes); o.mQueuedBytes -= bytes; o.mPlayedBytes += bytes; o.mCursor -= (uint64_t)consumed << 32; }
}
int main()
{
   std::mt19937 rng(12345);
   auto R = [&](uint32 n) { return (uint32)(rng() % n); };
   long mixCases = 0, chunks = 0, bad = 0, ends = 0, wraps = 0, starved = 0;
   for (int c = 0; c < 60000; ++c)
   {
      Old a{}; a.bits = R(2) ? 16 : 8; a.ch = R(3) ? 1 : 2; a.stream = R(2); a.loop = R(2); a.active = true;
      const uint32 fb = a.FrameBytes(); const uint32 frames = 1 + (R(5) ? R(6000) : R(8));
      a.mDataLen = frames * fb; std::vector<uint8_t> *data = new std::vector<uint8_t>(a.mDataLen); for (auto &b : *data) b = (uint8_t)rng();
      if (a.bits == 16 && R(4) == 0) for (uint32 i = 0; i < frames * a.ch; ++i) { short s = R(2) ? 32767 : -32768; memcpy(&(*data)[i * 2], &s, 2); }
      a.mData = data->data(); a.mFrames = a.stream ? 0 : frames;
      a.mWritePos = R(frames) * fb; a.mQueuedBytes = a.stream ? R(frames + 1) * fb : 0;
      static const uint32 rates[] = {22050, 11025, 44100, 8000, 100, 100000, 22051, 22049};
      a.mStep = (uint32)(((uint64_t)(R(3) ? rates[R(8)] : 100 + R(99900)) << 16) / 22050);
      a.mCursor = a.stream ? (uint64_t)R(65536) << 16 : ((uint64_t)R(frames) << 32) | (R(2) ? (uint64_t)R(65536) << 16 : 0);
      a.mGainL = R(5) ? R(32769) : 32768; a.mGainR = R(5) ? R(32769) : 0; a.mLowpassCoef = R(2) ? 32768 : 1024 + R(31744);
      a.mLowpassL = a.mLowpassR = (int)R(65536) - 32768; if (a.ch == 2) a.mLowpassR = (int)R(65536) - 32768;
      // The old loop wrapped only once per frame and then read past the end.
      if (!a.stream && a.loop && ((uint64_t)frames << 16) <= a.mStep) { delete data; continue; }
      Old b = a; ++mixCases;
      for (int k = 0; k < 12 && a.active; ++k)
      {
         static int32 x[1024], y[1024]; for (int i = 0; i < 1024; ++i) x[i] = y[i] = (int)R(200000) - 100000;
         const int n = R(3) ? 512 : 1 + R(512);
         a.Mix(x, n); NewMix(b, y, n); ++chunks;
         bool same = memcmp(x, y, sizeof x) == 0 && a.mCursor == b.mCursor && a.active == b.active && a.mQueuedBytes == b.mQueuedBytes && a.mPlayedBytes == b.mPlayedBytes && a.mLowpassL == b.mLowpassL && a.mLowpassR == b.mLowpassR;
         if (!same && bad++ < 10) printf("DIFFERENCE case %d chunk %d bits %d ch %d stream %d loop %d step %x frames %u\n", c, k, a.bits, a.ch, a.stream, a.loop, a.mStep, frames);
         if (!a.active) ++ends;
         if (a.stream) { // refill some
            uint32 freeB = a.mDataLen - a.mQueuedBytes; uint32 w = freeB ? R(freeB / fb + 1) * fb : 0; if (a.mQueuedBytes < 2 * fb) ++starved;
            if (a.mWritePos + w >= a.mDataLen) ++wraps; a.mWritePos = b.mWritePos = (a.mWritePos + w) % a.mDataLen; a.mQueuedBytes += w; b.mQueuedBytes += w; }
      }
      delete data;
   }
   printf("mixer: %ld cases, %ld blocks, %ld differences (ends %ld, ring wraps %ld, ran dry %ld)\n", mixCases, chunks, bad, ends, wraps, starved);

   long dbad = 0, dn = 0;
   for (int c = 0; c < 40000; ++c)
   {
      const int blockBytes = R(2) ? 512 : 256 + 4 * R(64); const int spb = (blockBytes - 4) * 2 + 1;
      std::vector<char> in(blockBytes); for (auto &b : in) b = (char)(R(4) ? rng() : (R(2) ? 0x77 : 0xff));
      in[2] = (char)R(89); in[3] = 0;
      std::vector<short> x(spb + 1, 7), y(spb + 1, 7); char *pa = in.data(), *pb = in.data(); uint32 sa = 0, sb = 0; int done = 0; BOOL hdr = TRUE;
      while (done < spb)
      {
         int n = std::min<int>(spb - done, R(3) ? 2 + R(700) : 2 + R(3)); if (!hdr && R(4) == 0) n = 1;
         if (hdr && n < 2) n = std::min(2, spb);
         pa = OldDecompressPartial(pa, &x[done], n, hdr, &sa); pb = DecompressIMABlockPartial(pb, &y[done], n, hdr, &sb);
         if (pa != pb || (sa & 0xffff) != (sb & 0xffff) || ((sa >> 16) & 0xff) != ((sb >> 16) & 0xff) || ((sa >> 28) & 1) != ((sb >> 28) & 1)) { if (dbad++ < 5) printf("decoder: state differs, case %d at %d (%ld/%ld, %x/%x)\n", c, done, (long)(pa - in.data()), (long)(pb - in.data()), sa, sb); break; }
         done += n; hdr = FALSE;
      }
      if (x != y) { if (dbad++ < 5) printf("decoder: values differ, case %d\n", c); }
      dn += spb;
   }
   printf("decoder: %ld values, %ld differences\n", dn, dbad);
   return bad || dbad;
}
