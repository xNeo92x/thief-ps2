// PlayStation 2 sound backend: an EE software mixer feeding ps2sdk audsrv.
//
// All voices are mixed in 16.16 fixed point into one stereo 16-bit stream at
// 22050 Hz (the highest rate Thief's assets use; audsrv upsamples to the
// SPU2's 48 kHz on the IOP).  Semantics mirror cALSndSample in openal.cpp:
// static vs. streamed buffers, AvailToWrite/LoadBufferIndirect/CheckStream,
// millibel volume, DirectSound-style pan, pitch, inverse-distance-clamped 3D
// attenuation and occlusion as a one-pole low-pass.  Reverb is not offered
// (the game falls back to its dry mix, as with DirectSound without EAX).
//
// Threading: a mixer thread with higher priority than the game is woken by
// audsrv's fill-buffer callback.  It never spins on the mixer lock: if the
// game holds it, the thread sleeps 1 ms and retries, so the lower-priority
// thread can release it.  Stream refills still happen in cSndMixer::Update()
// on the game thread (mpThread stays NULL), as in the original non-threaded
// path.
//
// STATUS: written against ps2sdk headers; not yet compiled with the EE
// toolchain or run on hardware.
#if defined(_EE) || defined(DARK_PLATFORM_PS2)

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

// ps2sdk's kernel.h declares Exit(s32), which clashes with lg's
// Exit(int, const char*); rename the kernel one, which is unused here.
#define Exit ps2_kernel_Exit
#include <kernel.h>
#undef Exit
#include <delaythread.h>
#include <audsrv.h>

#include <lgsndi.h>
#include <comtools.h>
#include <lg.h>
#include <mixerlck.h>
#include <mprintf.h>
#include <stdio.h>
#include "ps2_mix.h"

#define IS_STREAM  (mStateFlags & kSndFlagStream)
#define IS_LOOP    (mStateFlags & kSndFlagLooped)
#define IS_AUDIBLE (mStateFlags & kSndFlagAudible)
#define MIXER_MUTEX cMixerAutoLock mixerLock(mpMixer->MutexRef())

// TEMP: !sndtone 1 outputs a 440 Hz test tone instead of the mix.
extern "C" { int g_ps2SndTone = 0; }

namespace
{
const int kOutputRate = 22050;
const int kChunkFrames = 512;                  // ~23 ms per mix chunk
const int kChunkBytes = kChunkFrames * 4;      // stereo s16
// Lower number = higher priority.  ps2_main.cpp drops the game thread to 64.
const int kMixerThreadPriority = 32;

// TEMP diagnostics (Ps2SndReport)
static unsigned g_tonePhase;
static volatile unsigned g_sndChunks, g_sndVoiceSum, g_sndVoiceMax, g_sndPeak,
   g_sndActive, g_sndUnderruns, g_sndSamples, g_sndAudible, g_sndSilentGain;
static volatile int g_sndMaster, g_sndGroup0, g_sndQueued, g_sndAvail;
static volatile unsigned g_sndFills, g_sndWakes;
static volatile unsigned g_sndMixCycles;   // EE cycles in MixChunk
static volatile int g_sndLive, g_sndBufBytes, g_sndBufMax;   // [mem] snd: live samples, buffer bytes
static inline unsigned SndCycles(void)
{
   unsigned c = 0;
#ifdef _EE   // (the PC test of this file has no such counter)
   __asm__ volatile("mfc0 %0, $9" : "=r"(c));
#endif
   return c;
}
const int kMixerStackSize = 16 * 1024;

float MillibelsToGain(int32 millibels)
{
   if (millibels <= kSndMinVolume)
      return 0.0f;
   if (millibels >= 0)
      return 1.0f;
   return std::pow(10.0f, static_cast<float>(millibels) / 2000.0f);
}

int32 GainToQ15(float gain)
{
   if (gain <= 0.0f) return 0;
   if (gain >= 1.0f) return 32768;
   return static_cast<int32>(gain * 32768.0f);
}

float Dot(const sSndVector &a, const sSndVector &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
sSndVector Cross(const sSndVector &a, const sSndVector &b)
{
   sSndVector r;
   r.x = a.y * b.z - a.z * b.y;
   r.y = a.z * b.x - a.x * b.z;
   r.z = a.x * b.y - a.y * b.x;
   return r;
}

// Buffers for the samples and the streams' rings. From the heap these 10-90
// KB blocks came and went with every sound and helped to cut it up, and a
// sound that found no block stayed silent (run 327). Used under the mixer
// lock.
const uint32 kSlotBytes = 22528;   // 0.51 s of 16-bit mono at 22050 Hz
const int kSlots = 10;             // further voices take heap blocks
uint8 g_slots[kSlots][kSlotBytes] __attribute__((aligned(64)));
bool g_slotUsed[kSlots];
int g_slotsUsed, g_slotsMax, g_slotMisses;   // TEMP: [mem] snd

uint8 *AllocBuffer(uint32 bytes)
{
   if (bytes <= kSlotBytes)
      for (int i = 0; i < kSlots; ++i)
         if (!g_slotUsed[i])
         {
            g_slotUsed[i] = true;
            if (++g_slotsUsed > g_slotsMax) g_slotsMax = g_slotsUsed;
            return g_slots[i];
         }
   ++g_slotMisses;
   return static_cast<uint8 *>(std::malloc(bytes ? bytes : 1));
}

void FreeBuffer(uint8 *buffer)
{
   if (buffer >= g_slots[0] && buffer < g_slots[0] + sizeof(g_slots))
   {
      g_slotUsed[(buffer - g_slots[0]) / kSlotBytes] = false;
      --g_slotsUsed;
   }
   else
      std::free(buffer);
}
}

class cPs2SndSample;

class cPs2SndMixer : public cSndMixer
{
   DECLARE_UNAGGREGATABLE();

public:
   cPs2SndMixer();
   virtual ~cPs2SndMixer();

   STDMETHOD_(eSndError, Init)(sSndSetup *setup, uint32 channels, sSndAttribs *attribs);
   STDMETHOD_(ISndSample *, CreateRawSample)(eSndSampleCreateFlagSet flags, void *data,
                                              uint32 len, uint32 samples, sSndAttribs *attribs);
   STDMETHOD_(void, Update)(void);
   STDMETHOD_(void, Pause)(void) { mPaused = true; }
   STDMETHOD_(void, Resume)(void) { mPaused = false; }
   STDMETHOD_(void, Set3DPosition)(sSndVector *position) { m3DPosition = *position; Respatialize(); }
   STDMETHOD_(void, Set3DOrientation)(sSndVector *front, sSndVector *top)
   { m3DFrontVector = *front; m3DTopVector = *top; Respatialize(); }
   STDMETHOD_(void, Set3DVelocity)(sSndVector *velocity) { m3DVelocity = *velocity; }
   STDMETHOD_(void, Set3DEnvironment)(sSndEnvironment *environment)
   { m3DEnvironment = *environment; Respatialize(); }
   STDMETHOD_(void, Set3DMethod)(eSnd3DMethod method) { m3DMixMethod = method; }
   STDMETHOD_(void, Get3DMethodCapabilities)(uint32 *methods)
   { if (methods) *methods = kSnd3DMethodNone | kSnd3DMethodPanVol | kSnd3DMethodSoftware; }
   STDMETHOD_(void, Set3DDeferMode)(BOOL defer) { m3DDeferFlag = defer != FALSE; }
   STDMETHOD_(void, FreeHWChannelCount)(int32 *channels, int32 *channels3D)
   { if (channels) *channels = 0; if (channels3D) *channels3D = 0; }
   STDMETHOD_(int32, Init3DReverb)(void) { return kREVERB_InitFail; }
   STDMETHOD_(void, Shutdown3DReverb)(void) {}
   STDMETHOD_(BOOL, Have3DReverb)(void) { return FALSE; }
   STDMETHOD_(BOOL, CanDo3DReverb)(void) { return FALSE; }
   STDMETHOD_(BOOL, Set3DReverbSettings)(ReverbSettings *) { return FALSE; }
   STDMETHOD_(BOOL, Get3DReverbSettings)(ReverbSettings *settings)
   { if (settings) std::memset(settings, 0, sizeof(*settings)); return FALSE; }
   STDMETHOD_(BOOL, Have3DOcclusion)(void) { return m3DMixMethod != kSnd3DMethodNone; }
   STDMETHOD_(const char *, GetBackendName)(void) { return "ps2-audsrv"; }
   STDMETHOD_(uint32, GetCapabilities)(void) { return kSndCapPositional | kSndCapOcclusion; }
   STDMETHOD_(int32, Kludge)(int, void *, int32) { return 0; }

   const sSndVector &ListenerPosition() const { return m3DPosition; }
   const sSndVector &ListenerFront() const { return m3DFrontVector; }
   const sSndVector &ListenerTop() const { return m3DTopVector; }
   float Rolloff() const { return m3DEnvironment.rolloffFactor; }

   // Statistics for the bench overlay / CSV.
   uint32 mMixedVoicesLastChunk;
   uint32 mUnderruns;

private:
   static int FillCallback(void *arg);
   static void ThreadEntry(void *arg);
   void ThreadLoop();
   void MixChunk();
   void Respatialize();

   int mSema;
   int mThread;
   bool mRunning;
   volatile bool mPaused;
   int32 mAccum[kChunkFrames * 2];
   short mOut[kChunkFrames * 2] __attribute__((aligned(64)));
   unsigned char mStack[kMixerStackSize] __attribute__((aligned(16)));
};

class cPs2SndSample : public cSndSample
{
   DECLARE_UNAGGREGATABLE();

public:
   cPs2SndSample(cPs2SndMixer *mixer, eSndSampleCreateFlagSet flags);
   virtual ~cPs2SndSample();

   STDMETHOD_(void, SetPan)(int32 pan);
   STDMETHOD_(void, SetFrequency)(uint32 frequency);
   STDMETHOD_(uint32, AvailToWrite)(void);
   uint32 FillNow(void);
   STDMETHOD_(void, CheckStream)(void);
   STDMETHOD_(BOOL, BufferReady)(uint32 len);
   STDMETHOD_(eSndError, LoadBufferIndirect)(SndLoadFunction loader, void *data, uint32 len);
   STDMETHOD_(void, SilenceFill)(uint32 bytes);
   STDMETHOD_(void, Set3DPosition)(sSndVector *p) { m3DPosition = *p; Spatialize(); }
   STDMETHOD_(void, Set3DVelocity)(sSndVector *v) { m3DVelocity = *v; }
   STDMETHOD_(void, Set3DConeAngles)(uint32 inside, uint32 outside)
   { m3DConeInnerAngle = inside; m3DConeOuterAngle = outside; }
   STDMETHOD_(void, Set3DConeOrientation)(sSndVector *o) { m3DConeOrientation = *o; }
   STDMETHOD_(void, Set3DDistanceRange)(float minimum, float maximum)
   { m3DMinDistance = minimum; m3DMaxDistance = maximum; Spatialize(); }
   STDMETHOD_(void, Set3DMode)(eSnd3DMode mode) { m3DMode = mode; Spatialize(); }
   STDMETHOD_(void, SetAmbientVolume)(int32 volume) { mAmbientVolume = volume; }
   STDMETHOD_(void, Set3DMethod)(eSnd3DMethod method) { m3DMethod = method; Spatialize(); }
   STDMETHOD_(eSnd3DMethod, Get3DMethod)(void) { return m3DMethod; }
   STDMETHOD_(void, Set3DReverbMix)(float) {}
   STDMETHOD_(void, Set3DOcclusion)(int32 millibels);
   STDMETHOD_(int32, Kludge)(int, void *, int32) { return 0; }

   virtual BOOL IsPlaying(void) { return mVoiceActive; }
   virtual BOOL MakeAudible(void);
   // True once if the last start could not make the sample audible while it
   // is meant to play (cPs2SndMixer::Update ends it).
   bool TakeStartFailed(void)
   {
      if (!mStartFailed)
         return false;
      mStartFailed = false;
      return !IS_AUDIBLE && mState == kSndStatePlaying;
   }

   void Spatialize(void);
   // Called by the mixer thread with the mixer lock held.  Returns false when
   // the voice has finished.
   bool Mix(int32 *accum, int frames);

protected:
   virtual void LLStop(void) { mVoiceActive = false; }
   virtual void LLRelease(void);
   virtual void LLInit(void) {}
   virtual eSndError LLStart(void);
   virtual void LLPause(void) { mVoicePaused = true; }
   virtual void LLResume(void) { mVoicePaused = false; }
   virtual void LLUnMute(void);
   virtual void LLSetPosition(uint32 pos);
   virtual uint32 LLGetPosition(void);
   virtual void LLSetVolume(int32 volume);

private:
   cPs2SndMixer *mPs2Mixer;
   uint8 *mData;              // static sample or stream ring
   uint32 mDataLen;           // bytes valid (static) / ring size (stream)
   uint32 mWritePos;          // stream ring write offset (bytes)
   uint32 mQueuedBytes;       // stream bytes written but not consumed
   uint32 mPlayedBytes;       // stream bytes consumed in total
   uint32 mFrames;            // static sample length in frames
   uint64_t mCursor;          // 32.32 position in frames (static) or ring frames
   uint32 mStep;              // 16.16 frames per output frame
   int32 mVolumeMb;
   int32 mGainL, mGainR;      // Q15 final gains
   int32 mSpatialMb;          // extra attenuation from distance
   int32 mSpatialPan;         // pan from 3D position (kSndPan units)
   int32 mOcclusion;
   int32 mLowpassCoef;        // Q15; 32768 = bypass
   int32 mLowpassL, mLowpassR;
   volatile bool mVoiceActive;
   volatile bool mVoicePaused;
   bool mStartFailed;

   uint32 FrameBytes() const { return mBytesPerSample ? mBytesPerSample : 1; }
   void UpdateGains(void);
   void Write(const void *data, uint32 len);
};

BOOL SndCreatePs2Mixer(ISndMixer **mixer, IUnknown *outer)
{
   if (mixer == NULL || outer != NULL)
      return FALSE;
   *mixer = new cPs2SndMixer;
   return *mixer != NULL;
}

IMPLEMENT_UNAGGREGATABLE_SELF_DELETE(cPs2SndMixer, ISndMixer);
IMPLEMENT_UNAGGREGATABLE_SELF_DELETE(cPs2SndSample, ISndSample);

// ---------------------------------------------------------------------------
// Mixer

cPs2SndMixer::cPs2SndMixer()
   : mMixedVoicesLastChunk(0), mUnderruns(0), mSema(-1), mThread(-1),
     mRunning(false), mPaused(false)
{
}

cPs2SndMixer::~cPs2SndMixer()
{
   if (mRunning)
   {
      mRunning = false;
      audsrv_on_fillbuf(0, NULL, NULL);
      SignalSema(mSema);
      // The thread exits its loop on the next wake-up; give it a moment.
      DelayThread(30 * 1000);
      TerminateThread(mThread);
      DeleteThread(mThread);
      audsrv_stop_audio();
   }
   if (mSema >= 0)
      DeleteSema(mSema);
   Destroy();
}

STDMETHODIMP_(eSndError) cPs2SndMixer::Init(sSndSetup *, uint32 channels, sSndAttribs *)
{
   if (mRunning)
      return kSndDeviceAlready;
   // audsrv_init starts an EE thread at priority 96 that receives the IOP's
   // "buffer has room" callbacks.  The game thread runs at 64 and is rarely
   // idle, so that thread hardly ran: the IOP got ~20% of the data it needs
   // and the SPU2 replayed stale buffers (distorted, "electronic" sound).
   // Find the thread audsrv_init created and run it above the game.
   ee_thread_status_t st;
   if (audsrv_init() != 0)
   {
      mprintf("audsrv: init failed (%s); audio is disabled\n", audsrv_get_error_string());
      return kSndCantCreateDevice;
   }
   for (int id = 1; id < 256; ++id)
   {
      std::memset(&st, 0, sizeof(st));
      if (ReferThreadStatus(id, &st) < 0 || st.status == 0)
         continue;
      printf("[snd] thread %d status %d func %p prio %d/%d\n", id, st.status, st.func,
             st.initial_priority, st.current_priority);   // TEMP
      if (st.initial_priority == 96)
      {
         ChangeThreadPriority(id, kMixerThreadPriority - 1);
         mprintf("audsrv: callback thread %d priority %d -> %d\n", id, st.current_priority,
                 kMixerThreadPriority - 1);
      }
   }
   struct audsrv_fmt_t format;
   format.freq = kOutputRate;
   format.bits = 16;
   format.channels = 2;
   if (audsrv_set_format(&format) != 0)
      return kSndCantSetupDevice;
   audsrv_set_volume(MAX_VOLUME);

   mNumMixerChans = static_cast<int32>(channels);
   mNumFreeMixerChans = static_cast<int32>(channels);
   std::memset(&mPrimaryAttribs, 0, sizeof(mPrimaryAttribs));
   mPrimaryAttribs.sampleRate = kOutputRate;
   mPrimaryAttribs.bitsPerSample = 16;
   mPrimaryAttribs.nChannels = 2;
   mPrimaryAttribs.dataType = kSndDataPCM;
   mPrimaryAttribs.bytesPerBlock = 4;
   mPrimaryAttribs.samplesPerBlock = 1;
   mPrimaryAttribs.numSamples = ~0u;
   for (int group = 0; group <= kSndNumGroups; ++group)
      mGroupVolumes[group] = 0;
   mGroupFadesActive = FALSE;
   mMasterVolume = 0;
   mTimerState = eSndTimerUnknown;

   ee_sema_t sema;
   std::memset(&sema, 0, sizeof(sema));
   sema.init_count = 0;
   sema.max_count = 1;
   mSema = CreateSema(&sema);

   ee_thread_t thread;
   std::memset(&thread, 0, sizeof(thread));
   thread.func = reinterpret_cast<void *>(&cPs2SndMixer::ThreadEntry);
   thread.stack = mStack;
   thread.stack_size = sizeof(mStack);
   thread.gp_reg = &_gp;
   thread.initial_priority = kMixerThreadPriority;
   mThread = CreateThread(&thread);
   if (mSema < 0 || mThread < 0)
      return kSndCantSetupDevice;
   mRunning = true;
   StartThread(mThread, this);

   // Prime ~70 ms of silence so the first real chunk never underruns.
   std::memset(mOut, 0, sizeof(mOut));
   for (int i = 0; i < 3; ++i)
      audsrv_play_audio(reinterpret_cast<const char *>(mOut), kChunkBytes);
   audsrv_on_fillbuf(kChunkBytes, &cPs2SndMixer::FillCallback, this);
   mprintf("audsrv: software mixer, %u voices, %d Hz stereo\n",
           static_cast<unsigned>(channels), kOutputRate);
   return kSndOk;
}

int cPs2SndMixer::FillCallback(void *arg)
{
   // Runs in interrupt context.
   g_sndFills++;   // TEMP
   iSignalSema(static_cast<cPs2SndMixer *>(arg)->mSema);
   return 0;
}

void cPs2SndMixer::ThreadEntry(void *arg)
{
   static_cast<cPs2SndMixer *>(arg)->ThreadLoop();
   ExitDeleteThread();
}

void cPs2SndMixer::ThreadLoop()
{
   while (mRunning)
   {
      WaitSema(mSema);
      g_sndWakes++;   // TEMP
      g_sndAvail = audsrv_available();
      while (mRunning && audsrv_available() >= kChunkBytes)
      {
         // Never spin on the lock at high priority: the holder is a lower
         // priority thread and would never run.
         while (!mMutex.try_lock())
            DelayThread(1000);
         const unsigned t0 = SndCycles();   // TEMP
         MixChunk();
         g_sndMixCycles += SndCycles() - t0;   // TEMP
         mMutex.unlock();
         audsrv_play_audio(reinterpret_cast<const char *>(mOut), kChunkBytes);
      }
      g_sndQueued = audsrv_queued();
      if (g_sndQueued < kChunkBytes)
         ++mUnderruns;
   }
}

// TEMP diagnostics, printed once per second by Ps2SndReport (gs_backend.c).

void Ps2SndSrcCounts(uint32 *pMade, uint32 *pDestroyed);   // sndsrc.cpp

// [mem] snd: samples and sound sources alive, sample buffer bytes now and
// at most since the last census.
extern "C" void Ps2SndCensus(void)
{
   uint32 made = 0, destroyed = 0;
   Ps2SndSrcCounts(&made, &destroyed);
   printf("[mem] snd samples=%d created=%u sources=%u buffers=%dK max=%dK slots=%d max=%d of %d, heap blocks=%d\n",
          g_sndLive, g_sndSamples, (unsigned)(made - destroyed), g_sndBufBytes >> 10, g_sndBufMax >> 10,
          g_slotsUsed, g_slotsMax, kSlots, g_slotMisses);
   g_sndBufMax = g_sndBufBytes;
   g_slotsMax = g_slotsUsed;
   g_slotMisses = 0;
}

extern "C" void Ps2SndReport(void)
{
   printf("[snd] chunks=%u voices avg=%u max=%u peak=%u audible=%u silentGain=%u created=%u underruns=%u master=%d group0=%d queued=%d avail=%d fills=%u wakes=%u mixus=%u ",
          g_sndChunks, g_sndChunks ? g_sndVoiceSum / g_sndChunks : 0, g_sndVoiceMax, g_sndPeak,
          g_sndAudible, g_sndSilentGain, g_sndSamples, g_sndUnderruns, g_sndMaster, g_sndGroup0,
          g_sndQueued, g_sndAvail, g_sndFills, g_sndWakes,
          (unsigned)(g_sndMixCycles / 295u));
   g_sndMixCycles = 0;
   g_sndChunks = g_sndVoiceSum = g_sndVoiceMax = g_sndPeak = g_sndSilentGain = 0;
   g_sndFills = g_sndWakes = 0;
}

void cPs2SndMixer::MixChunk()
{
   std::memset(mAccum, 0, sizeof(mAccum));
   uint32 voices = 0;
   if (!mPaused)
   {
      for (cSndSample *sample = mpAudibleListHead; sample != NULL; sample = sample->Next())
         if (static_cast<cPs2SndSample *>(sample)->Mix(mAccum, kChunkFrames))
            ++voices;
   }
   mMixedVoicesLastChunk = voices;
   g_sndChunks++;
   g_sndVoiceSum += voices;
   if (voices > g_sndVoiceMax) g_sndVoiceMax = voices;
   g_sndUnderruns = mUnderruns;
   g_sndMaster = mMasterVolume;
   g_sndGroup0 = mGroupVolumes[0];
   {
      unsigned n = 0;
      for (cSndSample *sample = mpAudibleListHead; sample != NULL; sample = sample->Next())
         ++n;
      g_sndAudible = n;
   }
   for (int i = 0; i < kChunkFrames * 2; ++i)
   {
      const int32 v = mAccum[i];
      const unsigned a = (unsigned)(v < 0 ? -v : v);
      if (a > g_sndPeak) g_sndPeak = a;
      mOut[i] = static_cast<short>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
   }
   if (g_ps2SndTone)
      for (int i = 0; i < kChunkFrames; ++i)
      {
         // Triangle wave, 440 Hz (no libm in the mixer thread).
         g_tonePhase += (unsigned)(440.0 * 65536.0 * 65536.0 / kOutputRate);
         const int t = (int)(g_tonePhase >> 16);   // 0..65535
         const int tri = t < 32768 ? t - 16384 : 49151 - t;   // -16384..16383
         mOut[2 * i] = mOut[2 * i + 1] = (short)(tri / 2);
      }
}

void cPs2SndMixer::Respatialize()
{
   for (cSndSample *sample = mpAudibleListHead; sample != NULL; sample = sample->Next())
      static_cast<cPs2SndSample *>(sample)->Spatialize();
}

STDMETHODIMP_(ISndSample *) cPs2SndMixer::CreateRawSample(
   eSndSampleCreateFlagSet flags, void *data, uint32 len, uint32 samples,
   sSndAttribs *attribs)
{
   if (attribs != NULL && attribs->dataType != kSndDataPCM)
      return NULL;   // ADPCM is decoded by sndutil before it reaches the mixer
   // One-shots that a sound source decodes into the sample (data NULL:
   // auxsnd's CreateMemSoundSource) were allocated whole, ~650 KB of PCM for
   // a 15 s voice-over line, on a heap that runs near its limit in missions.
   // A failed allocation left the line silent and its schema never ended, so
   // the training's voice-over manager waited forever. What does not fit a
   // buffer slot plays from a ring of that size, like every stream: the
   // source refills it (CheckStream) and ends it with a zero-length load at
   // the playlist end. Looped ones (CreateMemSoundSourceLooped) already were
   // streams, but with a ring as long as the whole sound (outdoor ambience:
   // 200-400 KB each).
   if ((flags == kSndSampleNormal || flags == kSndSampleStream) && data == NULL &&
       attribs != NULL)
   {
      const uint32 fb = (attribs->bitsPerSample / 8) * attribs->nChannels;
      if (fb != 0 && (flags == kSndSampleStream || len > kSlotBytes))
      {
         flags = kSndSampleStream;
         len = kSlotBytes / fb * fb;
      }
   }
   cPs2SndSample *sample = new cPs2SndSample(this, flags);
   g_sndSamples++;   // TEMP
   if (sample == NULL || !sample->Init(attribs, data, len, samples))
   {
      SafeRelease(sample);
      return NULL;
   }
   if (flags != kSndSampleStream && flags != kSndSampleInternal && data != NULL)
   {
      if (sample->MakeAudible())
         sample->LoadBuffer(static_cast<uint8 *>(data), len);
      else
         SafeRelease(sample);
   }
   if (sample != NULL)
      sample->SetGroupVolume(mMasterVolume + mGroupVolumes[0]);
   return sample;
}

STDMETHODIMP_(void) cPs2SndMixer::Update()
{
   cSndMixer::Update();
   // A sample whose start failed (no free voice, or no memory for its
   // buffer) stays on the inaudible list in the playing state, and
   // CleanUpFinishedSamples only looks at audible ones: it never ended, so
   // its schema never finished and scripts waiting for SchemaDone (the
   // training's voice-over manager) waited forever. End one per update;
   // Stop() runs its end callback, as for a sound that finished.
   cMixerAutoLock lock(MutexRef());
   for (cSndSample *s = mpInaudibleListHead; s != NULL; s = s->Next())
   {
      if (static_cast<cPs2SndSample *>(s)->TakeStartFailed())
      {
         printf("[snd] start failed, ending %p\n", (void *)s);   // TEMP
         s->Stop();
         break;
      }
   }
}

// ---------------------------------------------------------------------------
// Sample

cPs2SndSample::cPs2SndSample(cPs2SndMixer *mixer, eSndSampleCreateFlagSet flags)
   : cSndSample(mixer, flags), mPs2Mixer(mixer), mData(NULL), mDataLen(0),
     mWritePos(0), mQueuedBytes(0), mPlayedBytes(0), mFrames(0), mCursor(0),
     mStep(1u << 16), mVolumeMb(0), mGainL(32768), mGainR(32768), mSpatialMb(0),
     mSpatialPan(0), mOcclusion(0), mLowpassCoef(32768), mLowpassL(0), mLowpassR(0),
     mVoiceActive(false), mVoicePaused(false), mStartFailed(false)
{
   g_sndLive++;   // TEMP
}

cPs2SndSample::~cPs2SndSample()
{
   g_sndLive--;   // TEMP
   MIXER_MUTEX;
   if (mData != NULL || IS_AUDIBLE)
   {
      mpMixer->DoTrace(reinterpret_cast<void *>(static_cast<uintptr_t>(mBufferLen)),
                       kSndBufferFree);
      LLRelease();
      mpMixer->FreeChannel();
   }
}

BOOL cPs2SndSample::MakeAudible(void)
{
   MIXER_MUTEX;
   if (IS_AUDIBLE)
      return TRUE;
   if (!mpMixer->AllocChannel(this))
   {
      printf("[snd] no voice free for %p (%u bytes%s)\n", (void *)this,
             (unsigned)mBufferLen, IS_STREAM ? ", stream" : "");   // TEMP
      mStartFailed = true;
      return FALSE;
   }
   mDataLen = mBufferLen;
   mData = AllocBuffer(mDataLen);
   if (mData == NULL)
   {
      printf("[snd] no memory for %u sample bytes\n", (unsigned)mDataLen);   // TEMP
      mDataLen = 0;
      mpMixer->FreeChannel();
      mStartFailed = true;
      return FALSE;
   }
   mStartFailed = false;
   g_sndBufBytes += (int)mDataLen;   // TEMP
   if (g_sndBufBytes > g_sndBufMax) g_sndBufMax = g_sndBufBytes;
   mWritePos = mQueuedBytes = mPlayedBytes = 0;
   mCursor = 0;
   mFrames = 0;
   mLowpassL = mLowpassR = 0;
   MoveToList(mpMixer->AudibleHead());
   SetFlags(kSndFlagAudible);
   mpMixer->DoTrace(reinterpret_cast<void *>(static_cast<uintptr_t>(mBufferLen)),
                    kSndBufferAllocate);
   mGroupVolume = mpMixer->GetGroupVolume(mGroup) + mpMixer->GetMasterVolume();
   SetVolume(mVolume);
   SetFrequency(static_cast<uint32>(mFrequency));
   Spatialize();
   return TRUE;
}

void cPs2SndSample::LLRelease(void)
{
   mVoiceActive = false;
   if (mData != NULL)
   {
      g_sndBufBytes -= (int)mDataLen;   // TEMP
      FreeBuffer(mData);
   }
   mData = NULL;
   mDataLen = mQueuedBytes = mWritePos = 0;
}

eSndError cPs2SndSample::LLStart(void)
{
   if (mData == NULL)
      return kSndUnknownError;
   if (fnFillCB != NULL && AvailToWrite() != 0)
      fnFillCB(this, mpFillCBData, FillNow());
   if (mInitBuffPos != -1)
   {
      SetPosition(static_cast<uint32>(mInitBuffPos));
      mInitBuffPos = -1;
   }
   mVoicePaused = false;
   mVoiceActive = true;
   return kSndOk;
}

void cPs2SndSample::LLUnMute(void)
{
   if (MakeAudible() && fnFillCB != NULL)
      fnFillCB(this, mpFillCBData, FillNow());
}

void cPs2SndSample::LLSetPosition(uint32 frame)
{
   cMixerAutoLock lock(mpMixer->MutexRef());
   if (!IS_STREAM)
      mCursor = static_cast<uint64_t>(std::min(frame, mFrames)) << 32;
}

uint32 cPs2SndSample::LLGetPosition(void)
{
   if (mData == NULL)
      return mBasePos;
   if (IS_STREAM)
      return mPlayedBytes / FrameBytes();
   return static_cast<uint32>(mCursor >> 32);
}

void cPs2SndSample::LLSetVolume(int32 volume)
{
   mVolumeMb = volume;
   UpdateGains();
}

STDMETHODIMP_(void) cPs2SndSample::SetPan(int32 pan)
{
   mPan = std::max(static_cast<int32>(kSndPanLeft), std::min(pan, static_cast<int32>(kSndPanRight)));
   UpdateGains();
}

STDMETHODIMP_(void) cPs2SndSample::SetFrequency(uint32 frequency)
{
   frequency = std::max(static_cast<uint32>(kSndMinFrequency),
                        std::min(frequency, static_cast<uint32>(kSndMaxFrequency)));
   mFrequency = static_cast<int32>(frequency);
   // mFrequency is the playback rate in frames/s; resample to the output rate.
   mStep = static_cast<uint32>((static_cast<uint64_t>(frequency) << 16) / kOutputRate);
}

STDMETHODIMP_(void) cPs2SndSample::Set3DOcclusion(int32 millibels)
{
   mOcclusion = std::max(static_cast<int32>(kSndMinVolume), std::min(millibels, static_cast<int32>(0)));
   // OpenAL maps occlusion to the low-pass GAINHF.  A one-pole filter with
   // coefficient = HF gain gives a comparable muffling for ~1 cycle/sample.
   const float hf = mPs2Mixer->Have3DOcclusion() ? MillibelsToGain(mOcclusion) : 1.0f;
   mLowpassCoef = std::max(GainToQ15(hf), static_cast<int32>(1024));
}

void cPs2SndSample::Spatialize(void)
{
   const bool positional = m3DMethod == kSnd3DMethodSoftware ||
                           m3DMethod == kSnd3DMethodHardware;
   if (!positional)
   {
      mSpatialMb = 0;
      mSpatialPan = 0;
      UpdateGains();
      return;
   }
   sSndVector rel = m3DPosition;
   sSndVector front = mPs2Mixer->ListenerFront();
   sSndVector top = mPs2Mixer->ListenerTop();
   if (m3DMode != kSnd3DModeHeadRelative)
   {
      const sSndVector &listener = mPs2Mixer->ListenerPosition();
      rel.x -= listener.x; rel.y -= listener.y; rel.z -= listener.z;
   }
   else
   {
      front.x = 0; front.y = 0; front.z = -1;
      top.x = 0; top.y = 1; top.z = 0;
   }
   const float dist = std::sqrt(Dot(rel, rel));
   // AL_INVERSE_DISTANCE_CLAMPED, matching openal.cpp's distance model.
   const float ref = m3DMinDistance > 0.0f ? m3DMinDistance : 1.0f;
   const float maxd = m3DMaxDistance > ref ? m3DMaxDistance : ref;
   const float clamped = std::max(ref, std::min(dist, maxd));
   const float rolloff = mPs2Mixer->Rolloff();
   const float gain = ref / (ref + rolloff * (clamped - ref));
   mSpatialMb = gain <= 0.0001f ? kSndMinVolume
                                : static_cast<int32>(2000.0f * std::log10(gain));
   // Equal-power-ish pan from the lateral component.
   sSndVector right = Cross(front, top);
   const float rlen = std::sqrt(Dot(right, right));
   float lateral = 0.0f;
   if (dist > 0.001f && rlen > 0.0001f)
      lateral = Dot(rel, right) / (dist * rlen);
   // Full side = -20 dB on the far ear, like DirectSound's pan law region
   // used by the game for 2D sounds.
   mSpatialPan = static_cast<int32>(lateral * 2000.0f);
   UpdateGains();
}

void cPs2SndSample::UpdateGains(void)
{
   const int32 total = mVolumeMb + mSpatialMb;
   // DirectSound pan: positive attenuates the left channel and vice versa.
   const int32 pan = std::max(static_cast<int32>(kSndPanLeft),
                              std::min(static_cast<int32>(kSndPanRight), mPan + mSpatialPan));
   const int32 left = total - (pan > 0 ? pan : 0);
   const int32 right = total + (pan < 0 ? pan : 0);
   mGainL = GainToQ15(MillibelsToGain(left));
   mGainR = GainToQ15(MillibelsToGain(right));
}

STDMETHODIMP_(uint32) cPs2SndSample::AvailToWrite(void)
{
   if (!IS_AUDIBLE || mData == NULL)
      return 0;
   if (!IS_STREAM)
      return mLastWrite == 0 ? mBufferLen : 0;
   const uint32 freeBytes = mDataLen > mQueuedBytes ? mDataLen - mQueuedBytes : 0;
   return freeBytes > 4 ? freeBytes - 4 : 0;
}

// How much to put into the buffer at once: a quarter of a second, or half of
// the room when the ring runs low (long frames). Filling all of it at the
// start decoded a whole second and read two pieces of the archive in one
// frame (~6 ms); the next frames do the rest now.
uint32 cPs2SndSample::FillNow(void)
{
   const uint32 available = AvailToWrite();
   if (!IS_STREAM)
      return available;
   // Never 0 with room left: a fill of 0 bytes means the end of the stream.
   uint32 bytes = static_cast<uint32>(mAttribs.sampleRate) / 4 * FrameBytes();
   if (bytes < available / 2) bytes = available / 2;
   if (bytes < 1024) bytes = 1024;
   bytes &= ~static_cast<uint32>(3);
   return bytes < available ? bytes : available;
}

STDMETHODIMP_(BOOL) cPs2SndSample::BufferReady(uint32 len)
{
   return len == 0 || (mData != NULL && len <= AvailToWrite());
}

void cPs2SndSample::Write(const void *data, uint32 len)
{
   cMixerAutoLock lock(mpMixer->MutexRef());
   const uint8 *src = static_cast<const uint8 *>(data);
   if (!IS_STREAM)
   {
      std::memcpy(mData, src, len);
      mFrames = len / FrameBytes();
      mLastWrite = len;
      return;
   }
   while (len > 0)
   {
      const uint32 n = std::min(len, mDataLen - mWritePos);
      std::memcpy(mData + mWritePos, src, n);
      mWritePos = (mWritePos + n) % mDataLen;
      mQueuedBytes += n;
      src += n;
      len -= n;
   }
}

STDMETHODIMP_(eSndError) cPs2SndSample::LoadBufferIndirect(
   SndLoadFunction loader, void *loaderData, uint32 len)
{
   if (IS_STREAM && len == 0)
   {
      SetFlags(kSndFlagEndOfData);
      return kSndOk;
   }
   if (loader == NULL || len > AvailToWrite())
      return kSndUnknownError;
   if (!IS_STREAM)
   {
      void *source = loader(loaderData, mData, len);
      if (source != mData)
         std::memcpy(mData, source, len);
      mFrames = len / FrameBytes();
      mLastWrite = len;
      return kSndOk;
   }
   // Streams: straight into the ring, in two parts if it wraps. The mixer
   // thread reads only what mQueuedBytes covers, so it needs no lock while
   // the loader decodes.
   while (len > 0)
   {
      const uint32 part = std::min(len, mDataLen - mWritePos);
      uint8 *dest = mData + mWritePos;
      void *source = loader(loaderData, dest, part);
      if (source != dest)
         std::memcpy(dest, source, part);
      cMixerAutoLock lock(mpMixer->MutexRef());
      mWritePos = (mWritePos + part) % mDataLen;
      mQueuedBytes += part;
      len -= part;
   }
   return kSndOk;
}

STDMETHODIMP_(void) cPs2SndSample::SilenceFill(uint32 bytes)
{
   if (bytes == 0 || bytes > AvailToWrite())
      return;
   const uint8 silence = mAttribs.bitsPerSample == 8 ? 0x80 : 0;
   uint8 block[256];
   std::memset(block, silence, sizeof(block));
   while (bytes > 0)
   {
      const uint32 n = std::min<uint32>(bytes, sizeof(block));
      Write(block, n);
      bytes -= n;
   }
}

STDMETHODIMP_(void) cPs2SndSample::CheckStream(void)
{
   if (!IS_STREAM || mData == NULL)
      return;
   // Mix interpolates towards the next frame, so it never consumes the
   // last one: a finished stream ends with one frame queued. Waiting for
   // less kept every streamed sample (speech) "playing" forever, so its
   // end callback never ran and the voice-over system dropped every later
   // line ("Welcome, young Garrett" and then silence).
   if ((mStateFlags & kSndFlagEndOfData) && mQueuedBytes < 2 * FrameBytes())
   {
      printf("[snd] stream %p ends, %u bytes played\n", (void *)this,
             (unsigned)mPlayedBytes);   // TEMP
      DeferredStop();
      return;
   }
   const uint32 available = AvailToWrite();
   // Refill once an eighth of the ring is free (~64 ms), which leaves the
   // rest for a long frame. Reads from the disc do not depend on it: the
   // archive's read cursors (filestrm.cpp) fetch 8 KB, 0.7 s of ADPCM.
   if (!(mStateFlags & kSndFlagEndOfData) && fnFillCB != NULL && available != 0 &&
       available >= mDataLen / 8)
      fnFillCB(this, mpFillCBData, FillNow());
}


bool cPs2SndSample::Mix(int32 *accum, int frames)
{
   if (!mVoiceActive || mVoicePaused || mData == NULL)
      return false;
   if (mGainL == 0 && mGainR == 0)
      g_sndSilentGain++;   // TEMP
   if (mGainL == 0 && mGainR == 0 && !IS_STREAM && !IS_LOOP)
   {
      // Inaudible one-shot: advance time only.
      mCursor += static_cast<uint64_t>(mStep) * frames << 16;
      if ((mCursor >> 32) >= mFrames)
         mVoiceActive = false;
      return false;
   }

   const uint32 fb = FrameBytes();
   sPs2MixVoice voice;
   voice.data = mData;
   voice.dataLen = mDataLen;
   voice.readBase = 0;
   voice.frames = mFrames;
   voice.bits = mAttribs.bitsPerSample;
   voice.channels = mAttribs.nChannels;
   voice.ring = IS_STREAM != 0;
   voice.loop = IS_LOOP != 0;
   if (voice.ring)
   {
      voice.readBase = mWritePos + mDataLen - mQueuedBytes;
      if (voice.readBase >= mDataLen)
         voice.readBase -= mDataLen;
      voice.frames = mQueuedBytes / fb;
   }
   voice.cursor = mCursor;
   voice.step = mStep;
   voice.gains.left = mGainL;
   voice.gains.right = mGainR;
   voice.gains.lowpass = mLowpassCoef;
   voice.gains.stateL = mLowpassL;
   voice.gains.stateR = mLowpassR;

   // Q15 gain applied per voice: 32 full-scale voices still fit in int32.
   if (!Ps2MixVoice(accum, frames, voice))
      mVoiceActive = false;

   mCursor = voice.cursor;
   mLowpassL = voice.gains.stateL;
   mLowpassR = voice.gains.stateR;
   if (voice.ring)
   {
      const uint32 consumed = static_cast<uint32>(mCursor >> 32);
      const uint32 bytes = std::min(consumed * fb, mQueuedBytes);
      mQueuedBytes -= bytes;
      mPlayedBytes += bytes;
      mCursor -= static_cast<uint64_t>(consumed) << 32;
   }
   return true;
}

#endif // _EE || DARK_PLATFORM_PS2
