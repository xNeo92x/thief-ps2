// Inner loops of the PS2 software mixer (ps2_audsrv.cpp), without any PS2
// dependency so that they can be tested on a PC.
//
// A run mixes output frames whose source frames lie in one piece of memory:
// the caller cuts a chunk at the end of a sample and at the end of a stream
// ring. Fetching every frame through a 64-bit position with the ring and
// end checks inside the loop cost ~100 cycles per output frame and voice;
// nearly all of Thief's sounds are mono, 16-bit once decoded and recorded
// at the output rate.
#pragma once

#include <cstdint>
#include <cstring>

struct sPs2MixGains
{
   int32_t left, right;      // Q15 gains
   int32_t lowpass;          // Q15 one-pole coefficient, 32768 = off
   int32_t stateL, stateR;   // the filter's state
};

// How many output frames can be made from avail (>= 2) source frames, each
// one interpolated with its successor. pos: 16-bit fraction of the first
// one, step: 16.16.
static inline int Ps2MixRunFrames(uint32_t avail, uint32_t pos, uint32_t step, int wanted)
{
   if (avail > 0x4000)
      avail = 0x4000;   // more than a chunk can use, and no overflow below
   const uint32_t room = ((avail - 1) << 16) - pos;
   if (step == 0)
      return wanted;
   const uint32_t n = (room + step - 1) / step;
   return n < static_cast<uint32_t>(wanted) ? static_cast<int>(n) : wanted;
}

template <typename SAMPLE> static inline int32_t Ps2MixLoad(SAMPLE s);
template <> inline int32_t Ps2MixLoad<int16_t>(int16_t s) { return s; }
template <> inline int32_t Ps2MixLoad<uint8_t>(uint8_t s) { return (static_cast<int32_t>(s) - 128) * 256; }

// Not inlined: together in one function GCC keeps the loops' pointers on the
// stack.
template <typename SAMPLE, bool FILTER>
__attribute__((noinline)) static void Ps2MixMono(int32_t *out, const SAMPLE *src, uint32_t pos, uint32_t step, int n, sPs2MixGains &g)
{
   const int32_t gl = g.left, gr = g.right, lp = g.lowpass;
   int32_t state = g.stateL;
   if (step == 0x10000 && pos == 0)
   {
      // At the output rate: no interpolation.
      for (; n > 0; --n, out += 2)
      {
         int32_t v = Ps2MixLoad(*src++);
         if (FILTER)
            v = state += ((v - state) * lp) >> 15;
         out[0] += (v * gl) >> 15;
         out[1] += (v * gr) >> 15;
      }
   }
   else
   {
      for (; n > 0; --n, out += 2)
      {
         const SAMPLE *s = src + (pos >> 16);
         const int32_t a = Ps2MixLoad(s[0]);
         int32_t v = a + (((Ps2MixLoad(s[1]) - a) * static_cast<int32_t>((pos >> 1) & 0x7fff)) >> 15);
         if (FILTER)
            v = state += ((v - state) * lp) >> 15;
         out[0] += (v * gl) >> 15;
         out[1] += (v * gr) >> 15;
         pos += step;
      }
   }
   g.stateL = g.stateR = state;
}

template <typename SAMPLE, bool FILTER>
__attribute__((noinline)) static void Ps2MixStereo(int32_t *out, const SAMPLE *src, uint32_t pos, uint32_t step, int n, sPs2MixGains &g)
{
   for (; n > 0; --n, out += 2)
   {
      const SAMPLE *s = src + 2 * (pos >> 16);
      const int32_t t = static_cast<int32_t>((pos >> 1) & 0x7fff);
      const int32_t l0 = Ps2MixLoad(s[0]), r0 = Ps2MixLoad(s[1]);
      int32_t l = l0 + (((Ps2MixLoad(s[2]) - l0) * t) >> 15);
      int32_t r = r0 + (((Ps2MixLoad(s[3]) - r0) * t) >> 15);
      if (FILTER)
      {
         l = g.stateL += ((l - g.stateL) * g.lowpass) >> 15;
         r = g.stateR += ((r - g.stateR) * g.lowpass) >> 15;
      }
      out[0] += (l * g.left) >> 15;
      out[1] += (r * g.right) >> 15;
      pos += step;
   }
}

// n output frames into out (stereo, added); src: the first source frame.
static inline void Ps2MixRun(int32_t *out, const void *src, int bits, int channels, uint32_t pos,
                             uint32_t step, int n, sPs2MixGains &g)
{
   const bool filter = g.lowpass < 32768;
   if (bits == 8)
   {
      const uint8_t *s = static_cast<const uint8_t *>(src);
      if (channels == 2)
         filter ? Ps2MixStereo<uint8_t, true>(out, s, pos, step, n, g) : Ps2MixStereo<uint8_t, false>(out, s, pos, step, n, g);
      else
         filter ? Ps2MixMono<uint8_t, true>(out, s, pos, step, n, g) : Ps2MixMono<uint8_t, false>(out, s, pos, step, n, g);
   }
   else
   {
      const int16_t *s = static_cast<const int16_t *>(src);
      if (channels == 2)
         filter ? Ps2MixStereo<int16_t, true>(out, s, pos, step, n, g) : Ps2MixStereo<int16_t, false>(out, s, pos, step, n, g);
      else
         filter ? Ps2MixMono<int16_t, true>(out, s, pos, step, n, g) : Ps2MixMono<int16_t, false>(out, s, pos, step, n, g);
   }
}

// One voice: a sample in memory or a stream's ring.
struct sPs2MixVoice
{
   const uint8_t *data;
   uint32_t dataLen;         // ring: its size in bytes
   uint32_t readBase;        // ring: byte offset of the first queued frame
   uint32_t frames;          // frames in the sample, or queued in the ring
   int bits, channels;
   bool ring, loop;
   uint64_t cursor;          // 32.32, frames from the start (sample) or from readBase (ring)
   uint32_t step;            // 16.16 source frames per output frame
   sPs2MixGains gains;
};

// Mixes up to frames output frames. Returns false when a one-shot reached
// its end; a ring that runs dry just stops.
static inline bool Ps2MixVoice(int32_t *out, int frames, sPs2MixVoice &v)
{
   const uint32_t fb = static_cast<uint32_t>(v.bits / 8 * v.channels);
   while (frames > 0)
   {
      uint32_t frame = static_cast<uint32_t>(v.cursor >> 32);
      const uint8_t *src, *next;   // this frame, and the start of the next piece
      uint32_t avail;              // frames that follow in memory, this one included
      if (v.ring)
      {
         if (frame + 1 >= v.frames)
            return true;   // starved: wait for the game thread to refill
         uint32_t at = v.readBase + frame * fb;
         if (at >= v.dataLen)
            at -= v.dataLen;
         src = v.data + at;
         next = v.data;
         avail = (v.dataLen - at) / fb;
         if (avail > v.frames - frame)
            avail = v.frames - frame;
      }
      else
      {
         if (frame >= v.frames)
         {
            if (!v.loop || v.frames == 0)
               return false;
            v.cursor -= static_cast<uint64_t>(v.frames) << 32;
            frame -= v.frames;
            if (frame >= v.frames)
               continue;
         }
         src = v.data + frame * fb;
         next = v.loop ? v.data : src;
         avail = v.frames - frame;
      }

      const uint32_t pos = static_cast<uint32_t>(v.cursor >> 16) & 0xffff;
      int16_t pair[4];
      if (avail < 2)
      {
         // The last frame before the end or the wrap.
         std::memcpy(pair, src, fb);
         std::memcpy(reinterpret_cast<uint8_t *>(pair) + fb, next, fb);
         src = reinterpret_cast<const uint8_t *>(pair);
         avail = 2;
      }
      const int n = Ps2MixRunFrames(avail, pos, v.step, frames);
      Ps2MixRun(out, src, v.bits, v.channels, pos, v.step, n, v.gains);
      out += 2 * n;
      frames -= n;
      v.cursor += (static_cast<uint64_t>(v.step) << 16) * static_cast<uint32_t>(n);
   }
   return true;
}
