// DualShock 2 backend for the engine's gamepad layer (gamepad_backend.h),
// using ps2sdk libpad.  Replaces the SDL gamepad backend on PS2.
//
// STATUS: written against ps2sdk headers; not yet compiled with the EE
// toolchain or run on hardware.
#if defined(_EE) || defined(DARK_PLATFORM_PS2)

#include <cstdio>
#include <cstring>
#include <libpad.h>

#include <gamepad.h>
#include <gamepad_backend.h>

namespace
{
const int kPorts = 2;
// libpad requires a 64-byte aligned DMA area per port.
char g_padArea[kPorts][256] __attribute__((aligned(64)));
bool g_open[kPorts];
// Pad setup is a small state machine advanced by Ps2Poll, one libpad command
// per stable state. Every command puts the port into PAD_STATE_EXECCMD for a
// few frames; that is not a disconnect.
enum eCfg { kCfgIdle, kCfgWaitMode, kCfgWaitAct, kCfgReady };
eCfg g_cfg[kPorts];
unsigned g_packet[kPorts];
char g_actAlign[6] = { 0, 1, (char)0xff, (char)0xff, (char)0xff, (char)0xff };

// Sticks: 0..255 with 128 centre -> engine raw range, Y up positive.
int Axis(unsigned char value, bool invert)
{
   int v = ((int)value - 128) * 256;
   if (v > GAMEPAD_RAW_AXIS_MAX) v = GAMEPAD_RAW_AXIS_MAX;
   return invert ? -v - 1 : v;
}

// Returns true when the port may be read this frame.
bool AdvanceConfig(int port)
{
   switch (g_cfg[port])
   {
   case kCfgIdle:
      // Force analog (DualShock) mode and lock it so the Analog button cannot
      // drop the pad back to digital mid-game. A pad without modes (digital)
      // reports 0 here and is read as it is.
      if (padInfoMode(port, 0, PAD_MODECURID, 0) == 0)
         return true;
      padSetMainMode(port, 0, PAD_MMODE_DUALSHOCK, PAD_MMODE_LOCK);
      g_cfg[port] = kCfgWaitMode;
      return false;
   case kCfgWaitMode:
      padSetActAlign(port, 0, g_actAlign);   // enable both rumble motors
      g_cfg[port] = kCfgWaitAct;
      return false;
   case kCfgWaitAct:
      g_cfg[port] = kCfgReady;
      return true;
   case kCfgReady:
      return true;
   }
   return true;
}

int Ps2Init()
{
   padInit(0);
   for (int port = 0; port < kPorts; ++port)
      g_open[port] = padPortOpen(port, 0, g_padArea[port]) != 0;
   return 1;
}

}   // namespace (TEMP: reopened below)

// TEMP experiment (!padclose): close the pad ports to see whether padman's
// IOP work slows the sound stream.
extern "C" void Ps2PadCloseAll(void)
{
   for (int port = 0; port < kPorts; ++port)
      if (g_open[port]) { padPortClose(port, 0); g_open[port] = false; }
   std::printf("[cmd] pad ports closed\n");
}

namespace
{

void Ps2Term()
{
   for (int port = 0; port < kPorts; ++port)
      if (g_open[port]) padPortClose(port, 0);
   padEnd();
}

// Input injected by the development command channel (src/entry/ps2_cmdchan.cpp)
// for port 0: engine button bits held in addition to the pad, and sticks
// that replace the pad's.
unsigned g_ovrButtons;
bool g_ovrSticks;
int g_ovrAxis[4];
unsigned g_ovrPacket;

int Ps2PollPad(unsigned index, sGamepadRawState *raw);

int Ps2Poll(unsigned index, sGamepadRawState *raw)
{
   int ok = Ps2PollPad(index, raw);
   if (index != 0 || (!g_ovrButtons && !g_ovrSticks))
      return ok;
   raw->connected = 1;
   raw->packet_number = (ok ? raw->packet_number : 0) + ++g_ovrPacket * 0x10000u;
   raw->buttons |= g_ovrButtons;
   if (g_ovrButtons & (1u << kGamepadButtonLeftTrigger)) raw->left_trigger = GAMEPAD_RAW_TRIGGER_MAX;
   if (g_ovrButtons & (1u << kGamepadButtonRightTrigger)) raw->right_trigger = GAMEPAD_RAW_TRIGGER_MAX;
   if (g_ovrSticks) {
      raw->left_x = g_ovrAxis[0];
      raw->left_y = g_ovrAxis[1];
      raw->right_x = g_ovrAxis[2];
      raw->right_y = g_ovrAxis[3];
   }
   return 1;
}

int Ps2PollPad(unsigned index, sGamepadRawState *raw)
{
   std::memset(raw, 0, sizeof(*raw));
   if (index >= (unsigned)kPorts || !g_open[index])
      return 0;
   const int state = padGetState(index, 0);
   if (state == PAD_STATE_DISCONN || state == PAD_STATE_ERROR)
   {
      g_cfg[index] = kCfgIdle;   // set the next controller up again
      return 0;
   }
   if (state != PAD_STATE_STABLE && state != PAD_STATE_FINDCTP1)
      return 0;                  // identifying, or a command still running
   if (!AdvanceConfig(index))
      return 0;

   struct padButtonStatus status;
   if (padRead(index, 0, &status) == 0)
      return 0;
   const unsigned short pressed = (unsigned short)(0xffff ^ status.btns);

   struct Map { unsigned short ps2; eGamepadButton engine; };
   // Layout follows the Xbox-style naming used by the engine's gamepad layer:
   // Cross=A, Circle=B, Square=X, Triangle=Y, Select=View, Start=Menu.
   static const Map maps[] = {
      { PAD_CROSS, kGamepadButtonA },        { PAD_CIRCLE, kGamepadButtonB },
      { PAD_SQUARE, kGamepadButtonX },       { PAD_TRIANGLE, kGamepadButtonY },
      { PAD_L1, kGamepadButtonLeftShoulder },{ PAD_R1, kGamepadButtonRightShoulder },
      { PAD_SELECT, kGamepadButtonView },    { PAD_START, kGamepadButtonMenu },
      { PAD_L3, kGamepadButtonLeftStick },   { PAD_R3, kGamepadButtonRightStick },
      { PAD_UP, kGamepadButtonDpadUp },      { PAD_DOWN, kGamepadButtonDpadDown },
      { PAD_LEFT, kGamepadButtonDpadLeft },  { PAD_RIGHT, kGamepadButtonDpadRight },
      { PAD_L2, kGamepadButtonLeftTrigger }, { PAD_R2, kGamepadButtonRightTrigger },
   };
   for (const Map &m : maps)
      if (pressed & m.ps2)
         raw->buttons |= 1u << m.engine;

   raw->connected = 1;
   raw->packet_number = ++g_packet[index];
   const bool analog = (status.mode >> 4) == PAD_TYPE_DUALSHOCK;
   if (analog)
   {
      raw->left_x = Axis(status.ljoy_h, false);
      raw->left_y = Axis(status.ljoy_v, true);
      raw->right_x = Axis(status.rjoy_h, false);
      raw->right_y = Axis(status.rjoy_v, true);
   }
   raw->left_trigger = (pressed & PAD_L2) ? GAMEPAD_RAW_TRIGGER_MAX : 0;
   raw->right_trigger = (pressed & PAD_R2) ? GAMEPAD_RAW_TRIGGER_MAX : 0;
   return 1;
}

} // namespace

// Comma-separated button names; "" releases. Returns 0 on an unknown name.
extern "C" int Ps2PadSetButtons(const char *names)
{
   static const struct { const char *name; eGamepadButton b; } kNames[] = {
      { "cross", kGamepadButtonA }, { "circle", kGamepadButtonB },
      { "square", kGamepadButtonX }, { "triangle", kGamepadButtonY },
      { "l1", kGamepadButtonLeftShoulder }, { "r1", kGamepadButtonRightShoulder },
      { "l2", kGamepadButtonLeftTrigger }, { "r2", kGamepadButtonRightTrigger },
      { "l3", kGamepadButtonLeftStick }, { "r3", kGamepadButtonRightStick },
      { "select", kGamepadButtonView }, { "start", kGamepadButtonMenu },
      { "up", kGamepadButtonDpadUp }, { "down", kGamepadButtonDpadDown },
      { "left", kGamepadButtonDpadLeft }, { "right", kGamepadButtonDpadRight },
   };
   unsigned bits = 0;
   int ok = 1;
   const char *p = names;
   while (*p) {
      const char *e = std::strchr(p, ',');
      size_t n = e ? (size_t)(e - p) : std::strlen(p);
      bool found = false;
      for (const auto &k : kNames)
         if (std::strlen(k.name) == n && !std::strncmp(k.name, p, n)) {
            bits |= 1u << k.b;
            found = true;
         }
      if (!found) ok = 0;
      p += n;
      if (*p == ',') ++p;
   }
   g_ovrButtons = bits;
   return ok;
}

extern "C" void Ps2PadSetSticks(int on, float lx, float ly, float rx, float ry)
{
   const float v[4] = { lx, ly, rx, ry };
   for (int i = 0; i < 4; ++i) {
      float c = v[i] < -1.0f ? -1.0f : v[i] > 1.0f ? 1.0f : v[i];
      g_ovrAxis[i] = (int)(c * (float)GAMEPAD_RAW_AXIS_MAX);
   }
   g_ovrSticks = on != 0;
}

namespace
{

void Ps2Rumble(unsigned index, float low, float high)
{
   if (index >= (unsigned)kPorts || g_cfg[index] != kCfgReady)
      return;
   // Motor 0 (small) is on/off; motor 1 (large) takes 0..255.
   char act[6] = { (char)(high > 0.5f ? 1 : 0),
                   (char)(low <= 0.0f ? 0 : low >= 1.0f ? 255 : (int)(low * 255.0f)),
                   0, 0, 0, 0 };
   padSetActDirect(index, 0, act);
}

const sGamepadBackendOps g_ps2Backend = { "ps2pad", Ps2Init, Ps2Term, Ps2Poll, Ps2Rumble };
}

extern "C" const sGamepadBackendOps *GamepadPs2Backend(void)
{
   return &g_ps2Backend;
}

#endif // _EE || DARK_PLATFORM_PS2
