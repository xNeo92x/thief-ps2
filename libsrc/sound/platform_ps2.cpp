// sndplatform.h for PS2.  No periodic timer thread: returning 0 leaves the
// mixer in eSndTimerBroken, and cSndMixer::Update() then drives group fades
// once per game frame (the engine's existing fallback path).
#if defined(_EE) || defined(DARK_PLATFORM_PS2)

#include <sndplatform.h>
#include <platform_services.h>

uint32 SndTimeMs(void) { return PlatformMilliseconds(); }
uint32 SndStartPeriodicTimer(uint32, SndTimerCallback, void *) { return 0; }
void SndEndPeriodicTimer(uint32) {}
void SndStopPeriodicTimer(uint32, uint32) {}
void SndPrioritizeStreamingThread(void) {}

#endif
