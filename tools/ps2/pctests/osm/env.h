// Test environment: the engine's services with made-up but repeatable results.
#pragma once
#include <osm_emu/osm32env.h>
#include <osm_emu/osm32abi.h>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include <set>

struct sSlot { uint16_t id; uint8_t slot; uint8_t bytes; char kind; };
// kind: i int in eax, r result pointer, m multiparm pointer, s string pointer,
// v vector pointer, f float on the x87 stack, l link query pointer
static const sSlot g_slots[] = {
 {0xd7,5,36,'i'},{0xd7,6,36,'i'},{0xd7,7,4,'i'},
 // property, native slots
 {0xda,5,20,'m'},{0xda,6,20,'i'},{0xda,7,16,'i'},{0xda,8,20,'i'},{0xda,9,12,'i'},{0xda,10,12,'i'},{0xda,11,16,'i'},{0xda,12,12,'i'},{0xda,13,12,'i'},
 // object, native slots
 {0xdf,5,12,'r'},{0xdf,6,8,'i'},{0xdf,7,12,'r'},{0xdf,8,8,'i'},{0xdf,9,12,'r'},{0xdf,10,12,'i'},{0xdf,11,12,'s'},{0xdf,12,12,'r'},
 {0xdf,13,12,'i'},{0xdf,14,12,'i'},{0xdf,15,16,'r'},{0xdf,16,16,'r'},{0xdf,17,12,'r'},{0xdf,18,12,'i'},{0xdf,19,12,'v'},{0xdf,20,12,'v'},
 {0xdf,21,20,'i'},{0xdf,22,12,'r'},{0xdf,23,16,'r'},{0xdf,24,12,'i'},{0xdf,25,12,'i'},{0xdf,26,12,'r'},
 {0xf6,5,8,'i'},{0xf6,6,8,'i'},{0xf6,7,8,'i'},{0xf6,8,8,'i'},{0xf6,10,8,'i'},{0xf6,9,12,'i'},
 {0xfb,5,8,'i'},
 {0x16c,5,20,'i'},{0x16c,6,12,'i'},{0x16c,7,8,'i'},{0x16c,8,8,'i'},{0x16c,9,8,'i'},{0x16c,10,8,'i'},{0x16c,11,8,'i'},
 {0x1a0,5,24,'s'},{0x1a0,6,16,'r'},{0x1a0,7,4,'i'},{0x1a0,8,12,'i'},{0x1a0,9,4,'f'},{0x1a0,10,4,'f'},
 {0xee,5,20,'r'},{0xee,6,8,'i'},{0xee,7,20,'r'},{0xee,8,20,'r'},{0xee,9,20,'r'},{0xee,10,16,'i'},{0xee,11,20,'i'},{0xee,12,16,'i'},{0xee,13,16,'i'},{0xee,14,20,'l'},{0xee,15,20,'l'},
 {0xef,5,8,'i'},{0xef,6,12,'s'},{0xef,7,12,'i'},{0xef,8,16,'m'},{0xef,9,16,'i'},
 {0x152,5,16,'i'},{0x152,6,12,'i'},{0x152,7,16,'i'},{0x152,8,8,'i'},{0x152,9,8,'i'},{0x152,10,8,'i'},
 {0xf4,5,52,'i'},{0xf4,6,16,'i'},{0xf4,7,8,'i'},{0xf4,8,12,'s'},{0xf4,9,12,'i'},{0xf4,10,12,'i'},{0xf4,11,12,'i'},{0xf4,12,12,'i'},{0xf4,13,12,'i'},
 // AI, native slots
 {0xe5,5,28,'r'},{0xe5,6,24,'r'},{0xe5,7,28,'r'},{0xe5,8,8,'i'},{0xe5,9,12,'i'},{0xe5,10,8,'i'},{0xe5,11,12,'i'},{0xe5,12,8,'i'},{0xe5,13,12,'i'},{0xe5,14,12,'r'},
 {0x150,5,12,'i'},{0x150,6,16,'i'},{0x150,7,8,'i'},
 {0x111,5,12,'i'},{0x111,6,12,'i'},{0x111,7,16,'i'},{0x111,8,8,'i'},{0x111,9,16,'i'},{0x111,10,8,'i'},
 {0x15d,5,8,'i'},{0x15d,6,8,'i'},{0x15d,7,8,'i'},{0x15d,8,8,'i'},
 {0x10e,5,12,'i'},{0x10e,6,8,'i'},{0x10e,7,12,'i'},{0x10e,8,12,'i'},{0x10e,9,12,'i'},
 {0x16a,5,24,'i'},
 {0x10d,5,16,'i'},{0x1f8,5,12,'i'},{0xfd,5,16,'r'},
 {0x115,5,4,'i'},{0x115,6,4,'i'},{0x115,7,4,'i'},{0x115,8,4,'i'},{0x115,9,4,'i'},{0x115,10,4,'i'},{0x115,11,8,'i'},
 {0x140,8,4,'i'},{0x140,5,8,'i'},{0x140,6,8,'i'},{0x140,7,8,'i'},
 {0x17d,5,20,'i'},{0x17d,6,12,'i'},{0x17d,7,16,'i'},{0x17d,8,12,'i'},{0x17d,9,12,'i'},
 {0xfe,5,20,'i'},{0xfe,6,12,'i'},{0xfe,7,12,'i'},
 {0x153,5,8,'i'},{0x153,6,12,'i'},{0x153,7,12,'i'},
 {0x19f,5,16,'i'},{0x19f,6,12,'i'},{0x19f,7,8,'r'},{0x19f,8,8,'r'},{0x19f,9,8,'i'},{0x19f,10,12,'r'},{0x19f,11,12,'r'},
 {0x1b4,5,4,'i'},{0x1b4,6,4,'i'},{0x1b4,7,8,'i'},{0x1b4,8,8,'i'},{0x1b4,9,8,'i'},{0x1b4,10,12,'i'},{0x1b4,11,12,'i'},{0x1b4,12,8,'f'},{0x1b4,13,12,'i'},{0x1b4,14,12,'i'},
 // physics, native slots
 {0x141,5,12,'i'},{0x141,6,12,'i'},{0x141,7,28,'r'},{0x141,8,12,'i'},{0x141,9,12,'i'},{0x141,10,12,'i'},{0x141,11,8,'i'},{0x141,12,12,'i'},{0x141,13,8,'f'},{0x141,14,8,'i'},{0x141,15,8,'i'},{0x141,16,8,'i'},
 // sound, native slots (no network argument)
 {0xf1,5,20,'r'},{0xf1,6,24,'r'},{0xf1,7,24,'r'},{0xf1,8,20,'r'},{0xf1,9,16,'r'},{0xf1,10,20,'r'},{0xf1,11,20,'r'},{0xf1,12,16,'r'},{0xf1,13,28,'r'},{0xf1,14,16,'r'},{0xf1,15,16,'i'},{0xf1,16,20,'r'},{0xf1,17,8,'i'},{0xf1,18,12,'r'},
};

struct sCallLog { uint32_t address, a, b, eflags; };

class cTestEnv : public osm32::cEnvironment
{
public:
   uint64_t rng;
   std::vector<sCallLog> log;
   uint64_t logHash = 1469598103934665603ull;
   uint64_t calls = 0;
   std::set<std::string> missing;
   std::map<uint32_t, unsigned> kinds;
   bool keepLog = false;
   uint32_t linkVtable = 0;
   struct sLinkQ { uint32_t object; int left; int refs; };
   std::vector<sLinkQ> queries;

   explicit cTestEnv(uint64_t seed) : rng(seed * 0x9e3779b97f4a7c15ull + 12345) {}
   uint32_t Rand() { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)(rng >> 16); }
   void Mix(uint32_t v) { logHash = (logHash ^ v) * 1099511628211ull; }

   virtual bool Handles(uint32_t address) const
   {
      return (address >= 0xf3000000 && address < 0xf3000000 + 9 * 16 && !(address & 15)) ||
             cEnvironment::Handles(address);
   }
   virtual bool Invoke(uint32_t address, osm32::sCpuState *state, osm32::cMemory *memory, std::string *error)
   {
      // everything the engine could see of the call
      Mix(address);
      for (int i = 0; i < 8; ++i) Mix(state->reg[i]);
      Mix(state->eflags); Mix(state->x87Depth); Mix(state->x87Status); Mix(state->x87Control);
      for (unsigned i = 0; i < state->x87Depth; ++i) { uint32_t w[2]; memcpy(w, &state->x87[i], 8); Mix(w[0]); Mix(w[1]); }
      uint32_t arg[8] = {};
      for (int i = 0; i < 8; ++i) memory->Read32(state->reg[4] + 4 * i, &arg[i], 0);
      for (int i = 0; i < 8; ++i) Mix(arg[i]);
      ++calls;
      if (keepLog) { sCallLog l = { address, state->reg[4], arg[0], state->eflags }; log.push_back(l); }
      if (address >= 0xf3000000 && address < 0xf3000000 + 9 * 16)
         return LinkQuery((address - 0xf3000000) / 16, state, memory, error);
      return cEnvironment::Invoke(address, state, memory, error);
   }

   uint32_t Value()
   {
      const uint32_t r = Rand();
      switch (r & 7)
      {
         case 0: return 0;
         case 1: return 1;
         case 2: return (r >> 3) & 15;
         case 3: return 0xffffffffu;
         case 4: return 0u - ((r >> 3) & 4095);
         default: return (r >> 3) & 1023;
      }
   }
   uint32_t Text(osm32::cMemory *memory, std::string *error)
   {
      static const char *const words[] = { "", "a", "door1_op", "TurnOn", "TurnOff", "M-Doorclose", "torch, light 5", "HitsTaken?", "1", "250", "KE1TR020", "SchemaDone", "Vase, Expensive 12", "LootSounds", "true", "x y z w" };
      const char *w = words[Rand() & 15];
      const uint32_t a = AllocGuest(strlen(w) + 1, error);
      if (a) memory->Load(a, w, strlen(w) + 1, error);
      return a;
   }
   bool WriteParm(osm32::cMemory *memory, uint32_t address, std::string *error)
   {
      uint32_t type, data = Value();
      switch (Rand() & 7)
      {
         case 0: type = 0; data = 0; break;
         case 1: case 2: type = 3; data = Text(memory, error); break;
         case 3: { type = 2; float f = (float)(int)(Value()) * 0.25f; memcpy(&data, &f, 4); break; }
         case 4: { type = 4; data = AllocGuest(12, error); float v[3] = { 1.5f, (float)(Rand() & 63), -2.25f }; memory->Load(data, v, 12, error); break; }
         case 5: type = 5; break;
         default: type = 1; break;
      }
      return memory->Write32(address, data, error) && memory->Write32(address + 4, type, error);
   }
   bool ReadParm(osm32::cMemory *memory, uint32_t address, std::string *error)
   {
      uint32_t data, type;
      if (!memory->Read32(address, &data, error) || !memory->Read32(address + 4, &type, error)) return false;
      Mix(data); Mix(type);
      if (type == 3) { for (uint32_t i = 0; i < 4096; ++i) { uint8_t c; if (!memory->Read8(data + i, &c, error)) return false; Mix(c); if (!c) break; } }
      if (type > 5) { if (error) *error = "bad multiparm type"; return false; }
      return true;
   }

   bool LinkQuery(unsigned slot, osm32::sCpuState *state, osm32::cMemory *memory, std::string *error)
   {
      uint32_t object, output;
      osm32::ReadStackArgument(*state, *memory, 0, &object, error);
      sLinkQ *q = 0;
      for (size_t i = 0; i < queries.size(); ++i) if (queries[i].object == object) q = &queries[i];
      if (!q) { if (error) *error = "bad link query"; return false; }
      switch (slot)
      {
         case 0: osm32::ReadStackArgument(*state, *memory, 2, &output, error); return memory->Write32(output, object, error) && osm32::ReturnStdcall(state, memory, 12, 0, error);
         case 1: return osm32::ReturnStdcall(state, memory, 4, ++q->refs, error);
         case 2: return osm32::ReturnStdcall(state, memory, 4, --q->refs, error);
         case 3: return osm32::ReturnStdcall(state, memory, 4, q->left <= 0, error);
         case 4: osm32::ReadStackArgument(*state, *memory, 1, &output, error);
            return memory->Write32(output, Value(), error) && memory->Write32(output + 4, Value(), error) && memory->Write32(output + 8, Value(), error) && osm32::ReturnStdcall(state, memory, 8, 0, error);
         case 5: return osm32::ReturnStdcall(state, memory, 4, Value(), error);
         case 7: --q->left; return osm32::ReturnStdcall(state, memory, 4, 0, error);
      }
      if (error) *error = "link query slot";
      return false;
   }

   virtual bool InvokeScriptManager(unsigned slot, osm32::sCpuState *state, osm32::cMemory *memory, std::string *error)
   {
      uint32_t a[9] = {};
      for (int i = 0; i < 9; ++i) osm32::ReadStackArgument(*state, *memory, i, &a[i], 0);
      ++kinds[0x10000 + slot];
      if (slot == 22) return osm32::ReturnStdcall(state, memory, 8, 0, error);
      if (slot == 26) return ReadParm(memory, a[5], error) && ReadParm(memory, a[6], error) && ReadParm(memory, a[7], error) && WriteParm(memory, a[1], error) && Nested(state, memory) && osm32::ReturnStdcall(state, memory, 32, a[1], error);
      if (slot == 27) return ReadParm(memory, a[4], error) && ReadParm(memory, a[5], error) && ReadParm(memory, a[6], error) && osm32::ReturnStdcall(state, memory, 28, 0, error);
      if (slot == 28) return ReadParm(memory, a[5], error) && osm32::ReturnStdcall(state, memory, 24, Rand() & 0xffff, error);
      if (slot == 29) return osm32::ReturnStdcall(state, memory, 8, Rand() & 1, error);
      if (slot == 30 || slot == 32)
      {
         if (Rand() & 1) return WriteParm(memory, a[2], error) && osm32::ReturnStdcall(state, memory, 12, 0, error);
         return osm32::ReturnStdcall(state, memory, 12, 0x80004005u, error);
      }
      if (slot == 31) return ReadParm(memory, a[2], error) && osm32::ReturnStdcall(state, memory, 12, 0, error);
      return cEnvironment::InvokeScriptManager(slot, state, memory, error);
   }
   // a message sent from inside a script: runs guest code inside the call
   std::vector<uint32_t> nestedScripts;
   osm32::cModule *module = 0;
   int nesting = 0;
   bool Nested(osm32::sCpuState *, osm32::cMemory *)
   {
      if (!module || nestedScripts.empty() || nesting >= 3 || (Rand() & 3)) return true;
      ++nesting;
      osm32::sMessage m;
      m.from = 5; m.to = 7; m.time = 1000; m.flags = 0;
      static const char *const names[] = { "TurnOn", "TurnOff", "Toggle", "VoiceOver" };
      m.name = names[Rand() & 3];
      osm32::sValue reply; uint32_t result = 0; std::string e;
      const bool ok = module->ReceiveMessage(nestedScripts[Rand() % nestedScripts.size()], m, &reply, 0, &result, &e);
      Mix(ok); Mix(result); Mix(reply.type); Mix(reply.bits);
      for (char c : e) Mix((uint8_t)c);
      --nesting;
      return true;
   }

   virtual bool InvokeScriptService(unsigned slot, osm32::sCpuState *state, osm32::cMemory *memory, std::string *error)
   {
      if (slot <= 2) return cEnvironment::InvokeScriptService(slot, state, memory, error);
      uint32_t a[9] = {};
      for (int i = 0; i < 9; ++i) osm32::ReadStackArgument(*state, *memory, i, &a[i], 0);
      uint16_t id;
      if (!GetScriptServiceId(a[0], &id)) { if (error) *error = "bad service"; return false; }
      if (slot == 3 || slot == 4) return osm32::ReturnStdcall(state, memory, 4, 0, error);
      ++kinds[(uint32_t)id << 8 | slot | 0x1000000];
      if (!osm32::GuestServiceMethodExists(osm32::kGuestAbiDark1, id, slot)) { if (error) *error = "method absent"; return false; }
      unsigned native = slot;
      osm32::eAbiService s; bool known = true;
      switch (id) { case 0xda: s = osm32::kAbiServiceProperty; break; case 0xdf: s = osm32::kAbiServiceObject; break; case 0xe5: s = osm32::kAbiServiceAI; break; case 0xf1: s = osm32::kAbiServiceSound; break; case 0x141: s = osm32::kAbiServicePhysics; break; default: known = false; s = osm32::kAbiServiceObject; }
      if (known && !osm32::ResolveServiceMethod(osm32::kGuestAbiDark1, s, slot, &native)) { if (error) *error = "no method"; return false; }
      for (const sSlot &e : g_slots)
      {
         if (e.id != id || e.slot != native) continue;
         switch (e.kind)
         {
            case 'i': return osm32::ReturnStdcall(state, memory, e.bytes, Value(), error);
            case 'r': return memory->Write32(a[1], Value(), error) && osm32::ReturnStdcall(state, memory, e.bytes, a[1], error);
            case 'm': return WriteParm(memory, a[1], error) && osm32::ReturnStdcall(state, memory, e.bytes, a[1], error);
            case 's': return memory->Write32(a[1], Text(memory, error), error) && osm32::ReturnStdcall(state, memory, e.bytes, a[1], error);
            case 'v': { float v[3] = { (float)(Rand() & 255) - 128.0f, 0.5f, 3.0f }; return memory->Load(a[1], v, 12, error) && osm32::ReturnStdcall(state, memory, e.bytes, a[1], error); }
            case 'f': { for (unsigned i = state->x87Depth; i; --i) state->x87[i] = state->x87[i - 1]; state->x87[0] = (float)(Rand() & 0xffff) / 65536.0f; ++state->x87Depth; return osm32::ReturnStdcall(state, memory, e.bytes, 0, error); }
            case 'l':
            {
               if (!linkVtable) { linkVtable = AllocGuest(36, error); for (int i = 0; i < 9; ++i) memory->Write32(linkVtable + 4 * i, 0xf3000000 + 16 * i, error); }
               sLinkQ q; q.object = AllocGuest(4, error); q.left = Rand() & 3; q.refs = 1;
               memory->Write32(q.object, linkVtable, error);
               queries.push_back(q);
               return memory->Write32(a[1], q.object, error) && osm32::ReturnStdcall(state, memory, e.bytes, a[1], error);
            }
         }
      }
      char text[64]; snprintf(text, sizeof text, "missing service %03x slot %u (native %u)", id, slot, native);
      missing.insert(text);
      if (error) *error = text;
      return false;
   }
};
