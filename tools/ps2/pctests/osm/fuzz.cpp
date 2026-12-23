// Random instruction sequences: the plain and the fast core must agree on
// registers, flags, memory, result and error text.
#include <osm_emu/osm32cpu.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
using namespace osm32;

static uint64_t g_rng;
static uint32_t Rand() { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return (uint32_t)(g_rng >> 16); }
static uint32_t Rand(uint32_t n) { return Rand() % n; }

const uint32_t kCode = 0x10001000, kData = 0x20000000, kStackLow = 0x70000000, kStackTop = 0x70004000, kStop = 0xffff0000, kHost = 0xf0000000;

class cHost : public iHostCalls
{
public:
   std::vector<uint32_t> seen;
   virtual bool Handles(uint32_t address) const { return address >= kHost && address < kHost + 64 && !(address & 15); }
   virtual bool Invoke(uint32_t address, sCpuState *s, cMemory *memory, std::string *error)
   {
      seen.push_back(address); for (int i = 0; i < 8; ++i) seen.push_back(s->reg[i]); seen.push_back(s->eflags);
      uint32_t back; if (!memory->Read32(s->reg[kEsp], &back, error)) return false;
      s->reg[kEsp] += 4; s->reg[kEax] = seen.size() * 0x01234567u; s->eip = back;
      if (address == kHost + 16) s->eflags ^= 0x8d5;      // any flags, zero and negative at once too
      return true;
   }
};

// One program: mostly valid instructions with memory operands that hit data.
struct cProgram
{
   std::vector<uint8_t> b; std::vector<uint32_t> starts;
   void B(uint32_t v) { b.push_back((uint8_t)v); }
   void L(uint32_t v) { for (int i = 0; i < 4; ++i) B(v >> (8 * i)); }
   uint32_t Value()
   {
      switch (Rand(12)) { case 0: return 0; case 1: return 1; case 2: return ~0u; case 3: return 0x80000000u; case 4: return 0x7fffffff; case 5: return Rand(256); case 6: return 0u - Rand(256); case 7: return kData + Rand(4096); case 8: return 0x80 << (8 * Rand(4)); default: return Rand() ^ Rand() << 16; }
   }
   uint32_t Address() { const uint32_t r = Rand(40); return r == 0 ? 0x30000000 + Rand(64) : r == 1 ? kData + 4096 - Rand(5) : r == 2 ? kData + 3 * 4096 - Rand(6) : r == 3 && !Rand(40) ? kCode + Rand(4096) : r < 8 ? kData + Rand(8192) : kData + 4 * Rand(256); }
   void RM(uint32_t reg, bool memoryOnly = false, bool registerOnly = false)
   {
      const uint32_t r = Rand(10);
      if (registerOnly || (r < 5 && !memoryOnly)) { B(0xc0 | reg << 3 | Rand(8)); return; }
      if (r < 7) { B(0x05 | reg << 3); L(Address()); return; }                              // [abs]
      if (r == 7) { B(0x45 | reg << 3); B(0u - 4 * Rand(20)); return; }                       // [ebp-x]
      if (r == 8) { B(0x44 | reg << 3); B(0x24); B(4 * Rand(12)); return; }                 // [esp+x]
      const uint32_t mod = Rand(3);                                                         // sib
      const uint32_t base = Rand(8), index = Rand(8);
      B(mod << 6 | reg << 3 | 4); B(Rand(4) << 6 | index << 3 | base);
      if (mod == 1) B(Rand(256)); else if (mod == 2 || base == 5) L(Address());
   }
   void Instruction()
   {
      starts.push_back(b.size());
      static const int arith[] = { 0, 1, 2, 3, 4, 5, 6, 7 };
      switch (Rand(46))
      {
         case 0: case 1: case 2: case 3: B(arith[Rand(8)] << 3 | Rand(4)); RM(Rand(8)); break;
         case 4: { const int k = Rand(8); B(k << 3 | 4); B(Value()); break; }
         case 5: { int k = Rand(8); if (k == 2 || k == 3) k = 7; B(k << 3 | 5); L(Value()); break; }
         case 6: case 7: B(0x40 + Rand(16)); if (b.back() == 0x44 || b.back() == 0x4c) b.back() = 0x90; break;
         case 8: case 9: B(0x50 + Rand(8)); break;
         case 10: case 11: { const int r = Rand(8); B(0x58 + (r == 4 && Rand(8) ? 0 : r)); break; }
         case 12: B(0x68); L(Value()); break;
         case 13: B(0x6a); B(Rand(256)); break;
         case 14: if (Rand(2)) { B(0x69); RM(Rand(8)); L(Value()); } else { B(0x6b); RM(Rand(8)); B(Rand(256)); } break;
         case 15: case 16: B(0x80); RM(Rand(8)); B(Value()); break;
         case 17: case 18: B(0x81); RM(Rand(8)); L(Value()); break;
         case 19: case 20: case 21: B(0x83); RM(Rand(8)); B(Rand(3) ? Rand(4) : Rand(256)); break;
         case 22: B(0x84 + Rand(2)); RM(Rand(8)); break;
         case 23: B(0x86 + Rand(2)); RM(Rand(8)); break;
         case 24: case 25: case 26: B(0x88 + Rand(4)); RM(Rand(8)); break;
         case 27: B(0x8d); RM(Rand(8), Rand(50) != 0); break;
         case 28: { static const int k[] = { 0x90, 0x99, 0x9b, 0x9c, 0xfc, 0xfd, 0xd7, 0x9d }; B(k[Rand(8)]); break; }
         case 29: B(0xa0 + Rand(4)); L(Address()); break;
         case 30: if (Rand(2)) { B(0xa8); B(Value()); } else { B(0xa9); L(Value()); } break;
         case 31: case 32: if (Rand(3)) { B(0xb8 + Rand(8)); if (b.back() == 0xbc) b.back() = 0xb8; L(Value()); } else { B(0xb0 + Rand(8)); B(Value()); } break;
         case 33: case 34: { B(0xc0 + Rand(2)); RM(Rand(8), false, Rand(3) != 0); B(Rand(40)); break; }
         case 35: { B(0xd0 + Rand(4)); RM(Rand(8), false, Rand(3) != 0); break; }
         case 36: if (Rand(2)) { B(0xc6); RM(Rand(30) ? 0 : Rand(8)); B(Value()); } else { B(0xc7); RM(Rand(30) ? 0 : Rand(8)); L(Value()); } break;
         case 37: { const int k = Rand(8); B(0xf6 + Rand(2)); const bool wide = b.back() == 0xf7; RM(k); if (!k) { if (wide) L(Value()); else B(Value()); } break; }
         case 38: { B(0xfe + Rand(2)); RM(Rand(20) ? Rand(2) : 6); break; }
         case 39: { B(0x0f); static const int k[] = { 0xaf, 0xb6, 0xb7, 0xbe, 0xbf }; if (Rand(2)) { B(k[Rand(5)]); RM(Rand(8)); } else { B(0x90 + Rand(16)); RM(Rand(8)); } break; }
         case 40: { B(0x66); static const int k[] = { 0x01, 0x03, 0x29, 0x39, 0x89, 0x8b, 0x85, 0x31 }; B(k[Rand(8)]); RM(Rand(8)); break; }
         case 41: { static const int k[] = { 0xa4, 0xa5, 0xaa, 0xab, 0xa6, 0xae }; if (Rand(4) == 0) { B(0xb9); L(Rand(9)); B(0xf2 + Rand(2)); } B(k[Rand(6)]); break; }
         case 42: { static const int k[] = { 0xd9, 0xdd, 0xd8, 0xdb }; B(k[Rand(4)]); RM(Rand(4)); break; }
         case 43: B(0xc9); break;
         case 44: if (Rand(6)) { B(0xe8); L(1); B(0x90); } else { B(0xff); B(0x15); L(kData + 0x2000 + 4 * Rand(4)); } break;
         default: if (!Rand(6)) { B(Rand(256)); B(Rand(256)); } else { B(0x8b); RM(Rand(8)); }
      }
      // conditional jumps to a near instruction, forward or (rarely) backward
      if (Rand(4) == 0)
      {
         starts.push_back(b.size());
         const uint32_t c = Rand(16);
         m_fix.push_back(b.size() + (Rand(2) ? 0x80000000u : 0));
         if (m_fix.back() >> 31) { B(0x0f); B(0x80 + c); L(0); } else { B(0x70 + c); B(0); }
      }
      if (Rand(40) == 0) { starts.push_back(b.size()); m_fix.push_back(b.size() | 0x40000000u); B(0xe9); L(0); }
   }
   std::vector<uint32_t> m_fix;
   void Finish()
   {
      const uint32_t end = b.size(); B(0xc3); starts.push_back(end);
      for (uint32_t f : m_fix)
      {
         const uint32_t at = f & 0x3fffffff; const bool wide = f >> 31, jump = (f >> 30) & 1;
         size_t i = 0; while (starts[i] <= at) ++i;
         size_t to = i + Rand(4); if (Rand(10) == 0) to = i > 6 ? i - Rand(6) - 1 : 0;
         if (to >= starts.size()) to = starts.size() - 1;
         uint32_t t = starts[to]; const uint32_t next = at + (wide ? 6 : jump ? 5 : 2);
         int32_t d = (int32_t)(t - next);
         if (!wide && !jump && (d > 127 || d < -128)) d = 0;
         if (wide || jump) { for (int k = 0; k < 4; ++k) b[next - 4 + k] = (uint8_t)((uint32_t)d >> (8 * k)); } else b[next - 1] = (uint8_t)d;
      }
   }
};

struct sOutcome { int result; std::string error; sCpuState s; uint64_t memory; std::vector<uint32_t> seen; };
static sOutcome Run(const cProgram &p, const sCpuState &start, uint64_t seed, int fast, uint64_t limit, int runs)
{
   g_osmFast = fast;
   cCpu cpu; cHost host; cpu.SetHostCalls(&host); cMemory &m = cpu.Memory(); std::string e;
   m.Map(kCode & ~0xfffu, 0x3000, kMemRead | kMemWrite | kMemExecute, &e);
   m.Map(kData, 0x3000, kMemRead | kMemWrite, &e); m.Map(kData + 0x4000, 0x1000, kMemRead, &e);
   m.Map(kStackLow, kStackTop - kStackLow, kMemRead | kMemWrite, &e);
   m.Load(kCode, &p.b[0], p.b.size(), &e);
   const uint64_t keep = g_rng; g_rng = seed * 77777 + 5;
   for (int i = 0; i < 512; ++i) m.Write32(kData + 4 * i, Rand(3) ? Rand(300) - 40 : Rand() * 65537u, &e);
   for (int i = 0; i < 4; ++i) m.Write32(kData + 0x2000 + 4 * i, kHost + 16 * i, &e);
   for (int i = 0; i < 64; ++i) m.Write32(kStackTop - 256 + 4 * i, i & 1 ? kData + 4 * i : Rand(5000), &e);
   g_rng = keep;
   sOutcome o; o.result = 0;
   for (int r = 0; r < runs && !o.result; ++r)
   {
      cpu.State() = start; cpu.State().eip = kCode; cpu.State().reg[kEsp] = kStackTop - 260; cpu.State().reg[kEbp] = kStackTop - 160;
      m.Write32(kStackTop - 260, kStop, &e);
      o.error = "?"; o.result = cpu.Run(kStop, limit, &o.error);
   }
   o.s = cpu.State(); o.seen = host.seen; o.memory = 7;
   static const uint32_t spans[][2] = { { kCode & ~0xfffu, 0x3000 }, { kData, 0x3000 }, { kStackLow, kStackTop - kStackLow } };
   for (auto &sp : spans) for (uint32_t a = 0; a < sp[1]; a += 4) { uint32_t v = 0; m.Read32(sp[0] + a, &v, 0); o.memory = (o.memory ^ v) * 1099511628211ull; }
   return o;
}

int main(int c, char **v)
{
   const uint64_t first = strtoull(v[1], 0, 0), count = strtoull(v[2], 0, 0);
   uint64_t bad = 0, stopped = 0, faults = 0, limits = 0;
   for (uint64_t seed = first; seed < first + count; ++seed)
   {
      g_rng = seed * 0x9e3779b97f4a7c15ull + 99; for (int i = 0; i < 4; ++i) Rand();
      cProgram p; const int n = 1 + Rand(seed % 3 ? 12 : 120); for (int i = 0; i < n; ++i) p.Instruction(); p.Finish();
      sCpuState s; for (int i = 0; i < 8; ++i) s.reg[i] = Rand(3) ? kData + 4 * Rand(300) : p.Value();
      s.eflags = 2 | (Rand() & 0x8d5); if (Rand(20)) { if ((s.eflags & 0xc0) == 0xc0) s.eflags &= ~0x80; }
      const uint64_t limit = 3000;
      const sOutcome a = Run(p, s, seed, 0, limit, 3), b = Run(p, s, seed, 1, limit, 3);
      if (a.result == 2 || b.result == 2) { ++limits; if (a.result != b.result && b.result == 2) { ++bad; printf("seed %llu: only one core hit the limit (%d %d)\n", (unsigned long long)seed, a.result, b.result); } continue; }
      if (a.result == 1) ++faults; else ++stopped;
      const bool flags = a.result == 1 || a.s.eflags == b.s.eflags;     // after a fault nobody looks at them
      const bool same = a.result == b.result && a.error == b.error && !memcmp(a.s.reg, b.s.reg, 32) && a.s.eip == b.s.eip && flags && a.memory == b.memory && a.seen == b.seen &&
                        a.s.x87Depth == b.s.x87Depth && !memcmp(a.s.x87, b.s.x87, 64) && a.s.x87Status == b.s.x87Status;
      if (!same && bad++ < 8)
      {
         printf("seed %llu: %d/%d flags %x %x memory %d seen %d\n  plain: %s\n  fast:  %s\n  code:", (unsigned long long)seed, a.result, b.result, a.s.eflags, b.s.eflags, a.memory == b.memory, a.seen == b.seen, a.error.c_str(), b.error.c_str());
         for (uint8_t x : p.b) printf(" %02x", x); printf("\n");
         for (int i = 0; i < 8; ++i) if (a.s.reg[i] != b.s.reg[i]) printf("  reg %d: %08x %08x\n", i, a.s.reg[i], b.s.reg[i]);
      }
   }
   printf("%llu programs: %llu stopped, %llu faults, %llu limit, %llu DIFFERENT (decoded %u instructions, %u drops)\n", (unsigned long long)count, (unsigned long long)stopped, (unsigned long long)faults, (unsigned long long)limits, (unsigned long long)bad, g_osmFastStats.instructions, g_osmFastStats.drops);
   return bad != 0;
}
