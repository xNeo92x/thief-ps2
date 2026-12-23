// Runs a script module: creates every class and sends it every message.
#include "env.h"
#include <chrono>
#include <cstdlib>
using namespace osm32;



static void Add32(sMessage &m, uint32_t v) { for (int i = 0; i < 4; ++i) m.extension.push_back((uint8_t)(v >> (8 * i))); }
static void AddText(sMessage &m, const char *s) { sMessage::sStringPatch p; p.offset = m.extension.size(); p.value = s; Add32(m, 0); m.extensionStrings.push_back(p); }

struct sResult { uint64_t hash; uint64_t calls; unsigned messages, created, failed; double seconds; std::set<std::string> errors; std::set<std::string> missing; std::vector<uint64_t> trail; std::vector<sCallLog> log; };

static const char *const g_names[] = {
 "Create", "BeginScript", "Sim", "PhysMadePhysical", "ObjRoomTransit", "ObjectRoomEnter", "CreatureRoomEnter", "PlayerRoomEnter", "PlayerRoomExit",
 "DarkGameModeChange", "SchemaDone", "SoundDone", "TurnOn", "TurnOff", "Timer", "FrobWorldBegin", "FrobWorldEnd", "FrobInvBegin", "FrobInvEnd", "FrobToolBegin", "FrobToolEnd",
 "Contained", "Container", "TweqComplete", "DoorOpening", "DoorOpen", "DoorClosing", "DoorClose", "DoorHalt", "QuestChange", "Damage", "Slain", "PhysCollision",
 "PhysContactCreate", "PhysContactDestroy", "PhysEnter", "PhysExit", "PhysMadeNonPhysical", "Alertness", "HighAlert", "AIModeChange", "SignalAI", "PatrolPoint",
 "WorldSelect", "WorldDeSelect", "WorldDeFocus", "WorldFocus", "InvSelect", "InvDeSelect", "InvFocus", "InvDeFocus", "HitsTaken?", "VoiceOver", "VODone", "Toggle", "Open", "Close", "Lock", "Unlock",
 "NowLocked", "NowUnlocked", "MotionStart", "MotionEnd", "MotionFlagReached", "ObjActResult", "MediumTransition", "WaypointReached", "MovingTerrainWaypoint", "StartWindup", "StartAttack", "EndAttack",
 "BashStimStimulus", "FireStimStimulus", "WaterStimStimulus", "KnockoutStimulus", "RestoreStimStimulus", "Combine", "PickStateChange", "Difficulty", "SynchUp", "Refresh", "Reset", "SuccessfulBackstab", "Unused?", "EndScript" };

static void Build(sMessage &m, const char *name, cTestEnv &e)
{
   m.name = name;
   m.from = (int)(e.Rand() & 511); m.to = (int)(e.Rand() & 511); m.time = e.Rand() & 0xfffff; m.flags = 0;
   for (int i = 0; i < 3; ++i)
   {
      const uint32_t r = e.Rand() & 7;
      m.data[i].type = r < 3 ? kValueUndefined : r < 5 ? kValueInteger : r == 5 ? kValueString : r == 6 ? kValueObject : kValueFloat;
      m.data[i].bits = m.data[i].type ? e.Value() : 0;
      if (r == 5) m.data[i].text = (e.Rand() & 1) ? "KE1TR020" : "3";
      if (r == 7) { float f = 1.25f; memcpy(&m.data[i].bits, &f, 4); }
   }
   const std::string n = name;
   auto words = [&](int k) { for (int i = 0; i < k; ++i) Add32(m, e.Rand() & 63); };
   if (n.find("Room") != std::string::npos) words(5);
   else if (n == "Timer") AddText(m, (e.Rand() & 1) ? "TurnOff" : "Fade");
   else if (n.compare(0, 4, "Frob") == 0) { Add32(m, 12); Add32(m, 13); Add32(m, 14); words(2); float f = 0.75f; uint32_t b; memcpy(&b, &f, 4); Add32(m, b); Add32(m, 0); }
   else if (n == "SchemaDone" || n == "SoundDone") { words(4); AddText(m, "doorslide1_cl"); }
   else if (n.compare(0, 6, "Motion") == 0) { words(1); AddText(m, "bh112550"); words(1); }
   else if (n == "QuestChange") { AddText(m, "goal_state_0"); words(2); }
   else if (n == "SignalAI") AddText(m, "alert");
   else if (n.compare(0, 4, "Phys") == 0) words(16);
   else if (n == "Sim") Add32(m, 1);
   else words(4);
}

sResult RunModule(const char *path, uint64_t seed, unsigned stride, int maxMessages, bool keepLog)
{
   sResult r = {};
   cTestEnv env(seed);
   env.keepLog = keepLog;
   cModule module;
   std::string error;
   auto t0 = std::chrono::steady_clock::now();
   const char *base = strrchr(path, '/'); base = base ? base + 1 : path;
   if (!module.Load(path, base, &env, &error)) { r.errors.insert("load: " + error); r.hash = env.logHash; r.calls = env.calls; return r; }
   r.trail.push_back(env.logHash);
   env.module = &module;
   std::vector<uint32_t> scripts;
   for (size_t i = seed % stride; i < module.Classes().size(); i += stride)
   {
      uint32_t script = 0; error.clear();
      if (module.CreateScript(module.Classes()[i], 100 + (int)i, &script, &error)) { scripts.push_back(script); ++r.created; }
      else { r.errors.insert(module.Classes()[i].name + " create: " + error); ++r.failed; }
      env.Mix(script);
      r.trail.push_back(env.logHash);
   }
   env.nestedScripts = scripts;
   const int count = sizeof(g_names) / sizeof(*g_names);
   for (int k = 0; k < count && k < maxMessages; ++k)
      for (size_t i = 0; i < scripts.size(); ++i)
      {
         sMessage m; Build(m, g_names[k], env);
         sValue reply; reply.type = kValueInteger; reply.bits = 1;
         uint32_t result = 0; error.clear();
         const bool ok = module.ReceiveMessage(scripts[i], m, &reply, 0, &result, &error);
         ++r.messages;
         env.Mix(ok); env.Mix(result); env.Mix(reply.type); env.Mix(reply.bits);
         for (char c : reply.text) env.Mix((uint8_t)c);
         if (!ok) { ++r.failed; r.errors.insert(error.substr(0, 90)); for (char c : error) env.Mix((uint8_t)c); }
         r.trail.push_back(env.logHash);
      }
   uint32_t ignored;
   for (size_t i = 0; i < scripts.size(); ++i) { error.clear(); module.CallCom(scripts[i], 2, 0, 0, &ignored, &error); env.Mix(ignored); r.trail.push_back(env.logHash); }
   // the whole guest memory at the end
   for (uint64_t a = 0; a < 0x100000000ull; a += 4096)
   {
      uint32_t length; const uint8_t *p = module.Memory().ReadSpan((uint32_t)a, &length);
      if (!p) { if (!(a & 0x3fffff)) { bool any = false; for (int j = 0; j < 1024 && !any; j += 64) any = module.Memory().ReadSpan((uint32_t)a + j * 4096, &length) != 0; if (!any) a += 0x3ff000; } continue; }
      const uint32_t *w = (const uint32_t *)p;
      // the stack below the stack pointer holds left-overs only, but both cores must agree on them too
      uint64_t h = 0; for (int j = 0; j < 1024; ++j) h = h * 1099511628211ull + w[j];
      if (h) { env.Mix((uint32_t)a); env.Mix((uint32_t)h); env.Mix((uint32_t)(h >> 32)); }
   }
   r.trail.push_back(env.logHash);
   r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
   r.hash = env.logHash; r.calls = env.calls; r.missing = env.missing; r.log = env.log;
   return r;
}
