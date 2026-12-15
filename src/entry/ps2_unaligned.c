// Unaligned load/store emulation for the EE (R5900).
//
// The Dark Engine comes from x86 and keeps many structures packed to 1 byte
// because they are stored that way in mission and save files: Position
// (22 bytes), Location, limb, torso and others. Members of these structures
// get passed around as `mxs_vector *` and friends, and on the EE a lw/lwc1
// from an address that is not a multiple of 4 raises an address error
// exception instead of working slowly.
//
// This handler catches address errors (causes 4 and 5), emulates the faulting
// lh/lhu/lw/lwu/ld/sh/sw/sd/lwc1/swc1 byte by byte, and resumes. A fault in a
// branch delay slot (common: `jr ra` with a store in the slot) also emulates
// the branch. Anything it can't handle goes to the previous handler
// (ps2link's crash screen).
//
// Each emulated access costs a few microseconds, so the most frequent
// addresses are counted (Ps2UnalignedStats) and should be fixed in the code.

#include <kernel.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
   uint64_t gpr[32][2];     // 128-bit GPRs, sq/lq
   uint64_t hi, lo, hi1, lo1, sa;
   uint32_t handled;        // set by the C handler
   uint32_t prev;           // handler to chain to when not handled
} UaFrame;

UaFrame g_uaFrame __attribute__((aligned(64)));
static uint8_t g_uaStack[8192] __attribute__((aligned(64)));
uint8_t *g_uaStackTop = g_uaStack + sizeof(g_uaStack) - 64;
static void *g_uaPrev[2];

#define UA_SLOTS 64
#undef UA_SLOTS
#define UA_SLOTS 256
static struct { uint32_t epc, ra, count; } g_uaSlots[UA_SLOTS];
static volatile uint32_t g_uaTotal;

uint32_t Ps2UnalignedHandle(UaFrame *f);

// Level-1 exception vector. The kernel jumps here with every register live
// except k0/k1 (same convention as libeedebug's __ee_level1_ex_vector).
__asm__(
   ".set push\n"
   ".set noreorder\n"
   ".set noat\n"
   ".text\n"
   ".globl Ps2UnalignedVector\n"
   ".type Ps2UnalignedVector,@function\n"
   "Ps2UnalignedVector:\n"
   "   lui   $k0, %hi(g_uaFrame)\n"
   "   addiu $k0, $k0, %lo(g_uaFrame)\n"
   "   sq $0, 0($k0)\n   sq $1, 16($k0)\n   sq $2, 32($k0)\n   sq $3, 48($k0)\n"
   "   sq $4, 64($k0)\n  sq $5, 80($k0)\n  sq $6, 96($k0)\n  sq $7, 112($k0)\n"
   "   sq $8, 128($k0)\n sq $9, 144($k0)\n sq $10, 160($k0)\n sq $11, 176($k0)\n"
   "   sq $12, 192($k0)\n sq $13, 208($k0)\n sq $14, 224($k0)\n sq $15, 240($k0)\n"
   "   sq $16, 256($k0)\n sq $17, 272($k0)\n sq $18, 288($k0)\n sq $19, 304($k0)\n"
   "   sq $20, 320($k0)\n sq $21, 336($k0)\n sq $22, 352($k0)\n sq $23, 368($k0)\n"
   "   sq $24, 384($k0)\n sq $25, 400($k0)\n"
   "   sq $28, 448($k0)\n sq $29, 464($k0)\n sq $30, 480($k0)\n sq $31, 496($k0)\n"
   "   mfhi  $k1\n   sd $k1, 512($k0)\n"
   "   mflo  $k1\n   sd $k1, 520($k0)\n"
   "   mfhi1 $k1\n   sd $k1, 528($k0)\n"
   "   mflo1 $k1\n   sd $k1, 536($k0)\n"
   "   mfsa  $k1\n   sd $k1, 544($k0)\n"
   "   lui   $sp, %hi(g_uaStackTop)\n"
   "   lw    $sp, %lo(g_uaStackTop)($sp)\n"
   "   jal   Ps2UnalignedHandle\n"
   "   move  $a0, $k0\n"
   "   lui   $k0, %hi(g_uaFrame)\n"
   "   addiu $k0, $k0, %lo(g_uaFrame)\n"
   "   ld $k1, 512($k0)\n   mthi  $k1\n"
   "   ld $k1, 520($k0)\n   mtlo  $k1\n"
   "   ld $k1, 528($k0)\n   mthi1 $k1\n"
   "   ld $k1, 536($k0)\n   mtlo1 $k1\n"
   "   ld $k1, 544($k0)\n   mtsa  $k1\n"
   "   lq $1, 16($k0)\n  lq $2, 32($k0)\n  lq $3, 48($k0)\n"
   "   lq $4, 64($k0)\n  lq $5, 80($k0)\n  lq $6, 96($k0)\n  lq $7, 112($k0)\n"
   "   lq $8, 128($k0)\n lq $9, 144($k0)\n lq $10, 160($k0)\n lq $11, 176($k0)\n"
   "   lq $12, 192($k0)\n lq $13, 208($k0)\n lq $14, 224($k0)\n lq $15, 240($k0)\n"
   "   lq $16, 256($k0)\n lq $17, 272($k0)\n lq $18, 288($k0)\n lq $19, 304($k0)\n"
   "   lq $20, 320($k0)\n lq $21, 336($k0)\n lq $22, 352($k0)\n lq $23, 368($k0)\n"
   "   lq $24, 384($k0)\n lq $25, 400($k0)\n"
   "   lq $28, 448($k0)\n lq $29, 464($k0)\n lq $30, 480($k0)\n lq $31, 496($k0)\n"
   "   lw    $k1, 552($k0)\n"
   "   beqz  $k1, 1f\n"
   "   nop\n"
   "   sync.p\n"
   "   eret\n"
   "   nop\n"
   "1: lw    $k0, 556($k0)\n"
   "   jr    $k0\n"
   "   nop\n"
   ".size Ps2UnalignedVector, .-Ps2UnalignedVector\n"
   ".set pop\n");

void Ps2UnalignedVector(void);

static inline uint32_t cop0_cause(void) { uint32_t v; __asm__ volatile("mfc0 %0, $13" : "=r"(v)); return v; }
static inline uint32_t cop0_epc(void) { uint32_t v; __asm__ volatile("mfc0 %0, $14" : "=r"(v)); return v; }
static inline uint32_t cop0_badvaddr(void) { uint32_t v; __asm__ volatile("mfc0 %0, $8" : "=r"(v)); return v; }
static inline void cop0_set_epc(uint32_t v) { __asm__ volatile("mtc0 %0, $14\n sync.p" :: "r"(v)); }

static uint32_t fpr_get(int n)
{
   uint32_t v = 0;
#define G(i) case i: __asm__ volatile("mfc1 %0, $f" #i : "=r"(v)); break;
   switch (n) {
   G(0) G(1) G(2) G(3) G(4) G(5) G(6) G(7) G(8) G(9) G(10) G(11) G(12) G(13) G(14) G(15)
   G(16) G(17) G(18) G(19) G(20) G(21) G(22) G(23) G(24) G(25) G(26) G(27) G(28) G(29) G(30) G(31)
   }
#undef G
   return v;
}

static void fpr_set(int n, uint32_t v)
{
#define S(i) case i: __asm__ volatile("mtc1 %0, $f" #i :: "r"(v)); break;
   switch (n) {
   S(0) S(1) S(2) S(3) S(4) S(5) S(6) S(7) S(8) S(9) S(10) S(11) S(12) S(13) S(14) S(15)
   S(16) S(17) S(18) S(19) S(20) S(21) S(22) S(23) S(24) S(25) S(26) S(27) S(28) S(29) S(30) S(31)
   }
#undef S
}

static int valid_data(uint32_t a, uint32_t n)
{
   uint32_t e = a + n;
   if (e < a) return 0;
   if (a >= 0x00080000u && e <= 0x02000000u) return 1;            // main RAM
   if (a >= 0x20080000u && e <= 0x22000000u) return 1;            // uncached
   if (a >= 0x30080000u && e <= 0x32000000u) return 1;            // UCAB
   if (a >= 0x70000000u && e <= 0x70004000u) return 1;            // scratchpad
   return 0;
}

static int valid_code(uint32_t pc)
{
   return !(pc & 3) && pc >= 0x00100000u && pc < 0x02000000u;
}

#define R(f, r) ((f)->gpr[(r)][0])

// Target of the branch at `pc` whose delay slot faulted. Returns 0 if the
// branch isn't one we know.
static int branch_next(UaFrame *f, uint32_t pc, uint32_t *next)
{
   uint32_t insn = *(const uint32_t *)pc;
   uint32_t op = insn >> 26, rs = (insn >> 21) & 31, rt = (insn >> 16) & 31, rd = (insn >> 11) & 31;
   int64_t a = (int64_t)R(f, rs), b = (int64_t)R(f, rt);
   uint32_t rel = pc + 4 + ((uint32_t)(int32_t)(int16_t)insn << 2);
   int taken;

   switch (op) {
   case 0:
      if ((insn & 0x3f) == 8) { *next = (uint32_t)a; return 1; }                  // jr
      if ((insn & 0x3f) == 9) {                                                    // jalr
         *next = (uint32_t)a;
         if (rd) R(f, rd) = (uint64_t)(int64_t)(int32_t)(pc + 8);
         return 1;
      }
      return 0;
   case 1:
      switch (rt) {
      case 0: case 2: case 16: case 18: taken = a < 0; break;                       // bltz(l)(al)
      case 1: case 3: case 17: case 19: taken = a >= 0; break;                      // bgez(l)(al)
      default: return 0;
      }
      if (rt & 16) R(f, 31) = (uint64_t)(int64_t)(int32_t)(pc + 8);
      break;
   case 2: case 3:
      *next = ((pc + 4) & 0xf0000000u) | ((insn & 0x03ffffffu) << 2);
      if (op == 3) R(f, 31) = (uint64_t)(int64_t)(int32_t)(pc + 8);
      return 1;
   case 4: case 20: taken = a == b; break;
   case 5: case 21: taken = a != b; break;
   case 6: case 22: taken = a <= 0; break;
   case 7: case 23: taken = a > 0; break;
   case 17:
      if (rs != 8) return 0;                                                       // bc1f/t(l)
      {
         uint32_t fcr;
         __asm__ volatile("cfc1 %0, $31" : "=r"(fcr));
         taken = ((fcr >> 23) & 1) == (rt & 1);
      }
      break;
   default:
      return 0;
   }
   *next = taken ? rel : pc + 8;
   return 1;
}

// Keyed by faulting pc and $ra: for leaf helpers such as mx_mat_mul_vec,
// $ra names the caller that passed the misaligned pointer.
static void count(uint32_t pc, uint32_t ra)
{
   int i;
   ++g_uaTotal;
   for (i = 0; i < UA_SLOTS; ++i) {
      if (g_uaSlots[i].epc == pc && g_uaSlots[i].ra == ra) { ++g_uaSlots[i].count; return; }
      if (!g_uaSlots[i].epc) { g_uaSlots[i].epc = pc; g_uaSlots[i].ra = ra; g_uaSlots[i].count = 1; return; }
   }
}

uint32_t Ps2UnalignedHandle(UaFrame *f)
{
   uint32_t cause = cop0_cause(), epc = cop0_epc(), bad = cop0_badvaddr();
   uint32_t exc = (cause >> 2) & 31;
   uint32_t pc = (cause & 0x80000000u) ? epc + 4 : epc, next, insn, op, base, rt, addr, size;
   uint8_t *p;

   f->handled = 0;
   f->prev = (uint32_t)g_uaPrev[exc == 5];
   if (!valid_code(pc) || bad == pc) return 0;                // instruction fetch
   insn = *(const uint32_t *)pc;
   op = insn >> 26; base = (insn >> 21) & 31; rt = (insn >> 16) & 31;
   switch (op) {
   case 0x21: case 0x25: case 0x29: size = 2; break;          // lh lhu sh
   case 0x23: case 0x27: case 0x2b: case 0x31: case 0x39: size = 4; break;  // lw lwu sw lwc1 swc1
   case 0x37: case 0x3f: size = 8; break;                     // ld sd
   default: return 0;
   }
   addr = (uint32_t)R(f, base) + (uint32_t)(int32_t)(int16_t)insn;
   if (addr != bad || !valid_data(addr, size)) return 0;
   if (cause & 0x80000000u) {
      if (!branch_next(f, epc, &next)) return 0;
   } else {
      next = epc + 4;
   }

   p = (uint8_t *)addr;
   switch (op) {
   case 0x21: { int16_t v; memcpy(&v, p, 2); if (rt) R(f, rt) = (uint64_t)(int64_t)v; break; }
   case 0x25: { uint16_t v; memcpy(&v, p, 2); if (rt) R(f, rt) = v; break; }
   case 0x23: { int32_t v; memcpy(&v, p, 4); if (rt) R(f, rt) = (uint64_t)(int64_t)v; break; }
   case 0x27: { uint32_t v; memcpy(&v, p, 4); if (rt) R(f, rt) = v; break; }
   case 0x37: { uint64_t v; memcpy(&v, p, 8); if (rt) R(f, rt) = v; break; }
   case 0x29: { uint16_t v = (uint16_t)R(f, rt); memcpy(p, &v, 2); break; }
   case 0x2b: { uint32_t v = (uint32_t)R(f, rt); memcpy(p, &v, 4); break; }
   case 0x3f: { uint64_t v = R(f, rt); memcpy(p, &v, 8); break; }
   case 0x31: { uint32_t v; memcpy(&v, p, 4); fpr_set(rt, v); break; }
   case 0x39: { uint32_t v = fpr_get(rt); memcpy(p, &v, 4); break; }
   }
   count(pc, (uint32_t)R(f, 31));
   cop0_set_epc(next);
   f->handled = 1;
   return 1;
}

static void uninstall(void)
{
   if (g_uaPrev[0]) SetVCommonHandler(4, g_uaPrev[0]);
   if (g_uaPrev[1]) SetVCommonHandler(5, g_uaPrev[1]);
   FlushCache(0);
   FlushCache(2);
}

void Ps2UnalignedInstall(void)
{
   if (g_uaPrev[0]) return;
   g_uaPrev[0] = GetExceptionHandler(4);
   g_uaPrev[1] = GetExceptionHandler(5);
   FlushCache(0);
   SetVCommonHandler(4, (void *)Ps2UnalignedVector);
   SetVCommonHandler(5, (void *)Ps2UnalignedVector);
   FlushCache(0);
   FlushCache(2);
   atexit(uninstall);

   // Self-test: one integer and one FPU load from odd addresses.
   {
      static uint8_t buf[16] __attribute__((aligned(16)));
      float fv = 1.5f, fr;
      uint32_t wv = 0x12345678u, wr;
      memcpy(buf + 1, &wv, 4);
      memcpy(buf + 6, &fv, 4);
      uint8_t *q = buf;
      __asm__ volatile("" : "+r"(q));       // hide the alignment from gcc
      wr = *(volatile uint32_t *)(q + 1);
      fr = *(volatile float *)(q + 6);
      printf("[ua] installed, selftest %s (total=%u)\n",
             (wr == wv && fr == fv) ? "ok" : "FAILED", (unsigned)g_uaTotal);
   }
}

// Total emulated accesses so far and the most frequent address (for [perf]).
void Ps2UnalignedStats(uint32_t *total, uint32_t *topPc, uint32_t *topCount)
{
   int i;
   *total = g_uaTotal;
   *topPc = *topCount = 0;
   for (i = 0; i < UA_SLOTS; ++i)
      if (g_uaSlots[i].count > *topCount) { *topCount = g_uaSlots[i].count; *topPc = g_uaSlots[i].epc; }
}

// Prints every recorded address with its count.
void Ps2UnalignedDump(void)
{
   int i;
   // Top 16 by count, then reset so the next dump shows the current scene.
   int k;
   for (k = 0; k < 16; ++k) {
      int best = -1;
      for (i = 0; i < UA_SLOTS && g_uaSlots[i].epc; ++i)
         if (g_uaSlots[i].count && (best < 0 || g_uaSlots[i].count > g_uaSlots[best].count)) best = i;
      if (best < 0) break;
      printf("[ua] %08x ra=%08x %u\n", (unsigned)g_uaSlots[best].epc, (unsigned)g_uaSlots[best].ra,
             (unsigned)g_uaSlots[best].count);
      g_uaSlots[best].count = 0;
   }
   for (i = 0; i < UA_SLOTS; ++i) g_uaSlots[i].epc = g_uaSlots[i].ra = g_uaSlots[i].count = 0;
}
