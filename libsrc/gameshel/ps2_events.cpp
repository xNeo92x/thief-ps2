// PS2 event pump.  There is no OS event queue: pads are polled by the
// gamepad layer from the game loop (src/ui/joypoll.cpp), so the per-frame
// pump has nothing to do.  Movies are skipped with Cross, Circle or Start.
#if defined(_EE) || defined(DARK_PLATFORM_PS2)

#include <gamepad.h>
#include "sdl_events.h"

bool DarkPumpSDLEvents()
{
   return false;   // never quit from the OS side
}

bool DarkPumpMovieEvents(bool allowSkip, const char *)
{
   if (!allowSkip)
      return false;
   GamepadUpdate();
   for (unsigned i = 0; i < GAMEPAD_MAX_CONTROLLERS; ++i)
   {
      const sGamepadState *state = GamepadGetState(i);
      if (state && state->connected &&
          (state->buttons_pressed & ((1u << kGamepadButtonA) | (1u << kGamepadButtonB) |
                                     (1u << kGamepadButtonMenu))))
         return true;
   }
   return false;
}

#endif
