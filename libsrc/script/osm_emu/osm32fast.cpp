// The fast core of the IA-32 interpreter for legacy OSM modules.
//
// cCpu::Step (osm32cpu.cpp) takes every instruction apart each time it runs,
// ~370 EE cycles apiece. Here guest code is decoded once, into blocks of
// 8-byte operations that are then run one after the other. The guest and the
// host see no difference: registers, flags, memory and the texts of errors
// are those of Step. Whatever is rare is left to it: x87, string and 16-bit
// instructions, and every memory access that fails.
//
// A block follows the code from its first instruction to the next one that
// always leaves it, so conditional jumps are exits in its middle. An exit
// holds the number of the operation to go on with. At first that is a Resolve
// operation, which finds (or decodes) the block and corrects the exit.
//
// Flags are not computed but remembered: the last result and two values whose
// comparison gives the carry (see eFlagKind).

#include <osm_emu/osm32cpu.h>
#include <ps2zone.h>

#include <cstring>

namespace osm32
{

int g_osmFast = 1;
sOsmFastStats g_osmFastStats;

namespace
{

const uint32_t kFlagCarry = 0x00000001;
const uint32_t kFlagParity = 0x00000004;
const uint32_t kFlagAdjust = 0x00000010;
const uint32_t kFlagZero = 0x00000040;
const uint32_t kFlagSign = 0x00000080;
const uint32_t kFlagOverflow = 0x00000800;
const uint32_t kArithmeticFlags = kFlagCarry | kFlagParity | kFlagAdjust |
                                  kFlagZero | kFlagSign | kFlagOverflow;

// R = 32-bit register, I = immediate value, M = memory, 8 = a byte.
#define OSM_OPERATIONS(X) \
   X(Resolve) X(Jump) X(Plain) \
   X(MovRR) X(MovRI) X(Mov8RR) X(Mov8RI) \
   X(Load) X(Store) X(StoreI) X(Load8) X(Store8) X(Store8I) \
   X(LoadZero8) X(LoadSign8) X(Zero8) X(Sign8) X(Zero16) X(Sign16) \
   X(Index1) X(Index2) X(Index4) X(Index8) X(Lea) X(Clear) \
   X(AddRR) X(AddRI) X(OrRR) X(OrRI) X(AndRR) X(AndRI) \
   X(SubRR) X(SubRI) X(XorRR) X(XorRI) X(CmpRR) X(CmpRI) X(CmpMI) \
   X(TestRR) X(TestRI) X(TestR) \
   X(AdcRR) X(AdcRI) X(SbbRR) X(SbbRI) X(SbbR) \
   X(Inc) X(Dec) X(Neg) X(Not) X(Shl) X(Shr) X(Sar) \
   X(Add8RR) X(Add8RI) X(Or8RR) X(Or8RI) X(And8RR) X(And8RI) \
   X(Sub8RR) X(Sub8RI) X(Xor8RR) X(Xor8RI) X(Cmp8RR) X(Cmp8RI) X(Cmp8MI) \
   X(Test8RR) X(Test8RI) X(Test8R) X(Sbb8RR) X(Sbb8RI) \
   X(ImulRR) X(ImulRI) X(Mul) X(Imul) X(Div) X(Idiv) X(Cdq) \
   X(Push) X(PushI) X(Pop) X(Leave) X(Call) X(CallR) X(JumpR) X(Ret) \
   X(JB) X(JAE) X(JE) X(JNE) X(JBE) X(JA) X(JS) X(JNS) \
   X(JL) X(JGE) X(JLE) X(JG) X(JLE0) X(JG0) X(JAny) X(SetAny)

enum eOperation
{
#define OSM_NAME(name) kDo##name,
   OSM_OPERATIONS(OSM_NAME)
#undef OSM_NAME
   kOperationCount
};

struct sOp
{
   uint16_t go;      // the handler's distance from the first one
   uint8_t d;        // registers: their byte offsets in sCpuState::reg
   uint8_t s;        // (exits: the instructions from the block's start)
   uint32_t v;       // displacement, immediate value or number of an operation
};

// Before each block stands a header: go = the next header of its hash chain,
// s = the module's code id, v = the guest address.
enum
{
   kOps = 8192,
   kHeads = 1024,
   kBlockInstructions = 32,
   kBlockOps = 256                  // more than the longest block takes
};

struct sBlocks
{
   sOp op[kOps];                    // op[0] is not used: 0 = none
   uint16_t head[kHeads];
   unsigned used;
   unsigned drops;                  // how often everything was dropped
   uint32_t ids[8];                 // code ids in use, a bit each
};
sBlocks g_blocks __attribute__((aligned(64)));

uintptr_t g_firstHandler;
uint16_t g_handler[kOperationCount];

inline unsigned HashOf(uint32_t eip, unsigned id)
{
   return (eip ^ (eip >> 10) ^ (id << 5)) & (kHeads - 1);
}

inline unsigned FindBlock(uint32_t eip, unsigned id)
{
   unsigned i = g_blocks.head[HashOf(eip, id)];
   while (i && (g_blocks.op[i].v != eip || g_blocks.op[i].s != id))
      i = g_blocks.op[i].go;
   return i;
}

// Where the registers live, as byte offsets in sCpuState::reg.
enum
{
   kRegEax = kEax * 4,
   kRegEcx = kEcx * 4,
   kRegEdx = kEdx * 4,
   kRegEsp = kEsp * 4,
   kRegEbp = kEbp * 4,
   kRegZero = kRegisterCount * 4,   // sCpuState::scratch: always zero,
   kRegAddress = kRegZero + 4,      // a computed address,
   kRegValue = kRegZero + 8         // an operand from memory
};

inline unsigned Reg8(unsigned reg)
{
   return reg < 4 ? reg * 4 : (reg - 4) * 4 + 1;
}

// What the four remembered values mean. For every kind: zero = (result == 0),
// sign = its top bit, carry = (left < right). Values of 8-bit instructions
// are kept in the top byte, so the same comparisons work for them.
enum eFlagKind
{
   kFlagsKnown,         // all in sCpuState::eflags (and result, left, right)
   kFlagsLogic,         // no overflow, no adjust
   kFlagsLogicOverflow, // a shift by one that overflowed
   kFlagsAdd,           // left = result, right = the first operand
   kFlagsSub,           // left - right
   kFlagsInc,           // carry from before
   kFlagsDec,
   kFlagsLogic8,
   kFlagsAdd8,
   kFlagsSub8
};

bool EvenParity(uint32_t value)
{
   value ^= value >> 4;
   return ((0x9669u >> (value & 15)) & 1) != 0;
}

///////////////////////////////////////////////////////////////////////////////
//
// Decoding
//

class cDecoder
{
public:
   cDecoder(cMemory &memory, sOp *out, unsigned number, uint32_t eip)
    : at(eip),
      count(0),
      n(0),
      done(false),
      m_memory(memory),
      m_out(out),
      m_number(number),
      m_exits(0),
      m_flags(kUnknown),
      m_unused(0),
      m_page(0),
      m_pageAddress(1)
   {
   }

   void Instruction();
   void JumpTo(uint32_t target);

   void AddExits();

   uint32_t at;                     // the next guest instruction
   unsigned count;                  // instructions so far
   unsigned n;                      // operations so far
   bool done;

private:
   struct sOperand
   {
      bool isRegister;
      unsigned reg;
      unsigned base;
      uint32_t offset;
   };
   enum { kUnknown, kFromSub, kFromLogic };
   enum { kLongest = 16 };          // no instruction decoded here is longer

   unsigned Fetch();
   uint32_t Byte() { return *m_code++; }
   uint32_t SignedByte() { return static_cast<int32_t>(static_cast<int8_t>(Byte())); }
   uint32_t Long()
   {
      uint32_t value;
      memcpy(&value, m_code, 4);
      m_code += 4;
      return value;
   }
   // The address of the next instruction, once all bytes have been read.
   uint32_t Next() const { return at + static_cast<uint32_t>(m_code - m_start); }
   unsigned Operand(sOperand *operand);
   void Emit(unsigned operation, unsigned d, unsigned s, uint32_t v)
   {
      sOp &op = m_out[n++];
      op.go = g_handler[operation];
      op.d = static_cast<uint8_t>(d);
      op.s = static_cast<uint8_t>(s);
      op.v = v;
   }
   void Exit(uint32_t target);
   void Branch(unsigned condition, uint32_t target);
   void Setter(int flags);          // the next operation sets all flags
   void MaybeUnused();              // it does no more than that and an addition
   void Reader() { m_unused = 0; m_flags = kUnknown; }
   unsigned LoadOperand(const sOperand &operand);
   unsigned LoadOperand8(const sOperand &operand);
   bool Arithmetic(unsigned kind, unsigned d, unsigned s);
   bool ArithmeticI(unsigned kind, unsigned d, uint32_t value);
   bool Arithmetic8(unsigned kind, unsigned d, unsigned s);
   bool Arithmetic8I(unsigned kind, unsigned d, uint32_t value);
   bool Decode(unsigned code);

   cMemory &m_memory;
   sOp *m_out;
   unsigned m_number;               // of m_out[0] in the table
   struct { unsigned op; uint32_t target; } m_exit[kBlockInstructions + 2];
   unsigned m_exits;
   int m_flags;
   unsigned m_unusedOp[8];          // operations whose flags nobody has used
   unsigned m_unused;
   const uint8_t *m_code;           // the instruction's next byte
   const uint8_t *m_start;          // and its first one
   const uint8_t *m_page;           // the guest page it is in, in host memory
   uint32_t m_pageAddress;
   uint8_t m_window[2 * kLongest];  // an instruction at the end of a page
};

// Points m_code to the instruction at `at` and returns how many of its bytes
// can be fetched (at most kLongest).
unsigned cDecoder::Fetch()
{
   const uint32_t offset = at & 4095;
   if (at - offset != m_pageAddress)
   {
      m_pageAddress = at - offset;
      m_page = m_memory.CodePage(m_pageAddress);
      m_memory.MarkDecoded(m_pageAddress);
   }
   if (m_page && offset <= 4096 - kLongest)
   {
      m_code = m_start = m_page + offset;
      return kLongest;
   }
   unsigned have = 0;
   memset(m_window, 0, sizeof(m_window));
   while (have < kLongest && m_memory.Fetch8(at + have, &m_window[have], 0))
      ++have;
   if (offset > 4096 - kLongest)
      m_memory.MarkDecoded(m_pageAddress + 4096);
   m_code = m_start = m_window;
   return have;
}

// Reads a ModRM operand; an index register takes an operation of its own.
unsigned cDecoder::Operand(sOperand *operand)
{
   const unsigned modrm = Byte();
   const unsigned mod = modrm >> 6;
   operand->isRegister = mod == 3;
   operand->reg = modrm & 7;
   operand->base = kRegZero;
   operand->offset = 0;
   if (mod != 3)
   {
      unsigned base = modrm & 7, index = 4, scale = 0;
      if (base == 4)
      {
         const unsigned sib = Byte();
         scale = sib >> 6;
         index = (sib >> 3) & 7;
         base = sib & 7;
      }
      if (base == 5 && mod == 0)
         operand->offset = Long();
      else
         operand->base = base * 4;
      if (mod == 1)
         operand->offset = SignedByte();
      else if (mod == 2)
         operand->offset = Long();
      if (index != 4)
      {
         Emit(kDoIndex1 + scale, index * 4, operand->base, operand->offset);
         operand->base = kRegAddress;
         operand->offset = 0;
      }
   }
   return (modrm >> 3) & 7;
}

void cDecoder::Exit(uint32_t target)
{
   m_exit[m_exits].op = n;
   m_exit[m_exits].target = target;
   ++m_exits;
}

void cDecoder::JumpTo(uint32_t target)
{
   Reader();
   Exit(target);
   Emit(kDoJump, 0, count, 0);
   done = true;
}

// The Resolve operations of the exits stand behind the block's last one.
void cDecoder::AddExits()
{
   for (unsigned i = 0; i < m_exits; ++i)
   {
      const unsigned owner = m_number + m_exit[i].op;
      m_out[m_exit[i].op].v = m_number + n;
      Emit(kDoResolve, owner & 255, owner >> 8, m_exit[i].target);
   }
}

void cDecoder::Branch(unsigned condition, uint32_t target)
{
   static const uint8_t plain[16] = {
      kDoJAny, kDoJAny, kDoJB, kDoJAE, kDoJE, kDoJNE, kDoJBE, kDoJA,
      kDoJS, kDoJNS, kDoJAny, kDoJAny, kDoJAny, kDoJAny, kDoJAny, kDoJAny
   };
   static const uint8_t afterSub[4] = { kDoJL, kDoJGE, kDoJLE, kDoJG };
   static const uint8_t afterLogic[4] = { kDoJS, kDoJNS, kDoJLE0, kDoJG0 };
   unsigned operation = plain[condition];
   if (condition >= 12 && m_flags == kFromSub)
      operation = afterSub[condition - 12];
   else if (condition >= 12 && m_flags == kFromLogic)
      operation = afterLogic[condition - 12];
   m_unused = 0;
   Exit(target);
   Emit(operation, condition, count, 0);
}

// All flags are about to be set anew: whatever set them since the last use
// was only an addition.
void cDecoder::Setter(int flags)
{
   for (unsigned i = 0; i < m_unused; ++i)
   {
      sOp &op = m_out[m_unusedOp[i]];
      if (op.go == g_handler[kDoSubRI])
         op.v = 0u - op.v;
      op.go = g_handler[kDoLea];
      op.s = op.d;
   }
   m_unused = 0;
   m_flags = flags;
}

void cDecoder::MaybeUnused()
{
   if (m_unused < sizeof(m_unusedOp) / sizeof(m_unusedOp[0]))
      m_unusedOp[m_unused++] = n;
}

unsigned cDecoder::LoadOperand(const sOperand &operand)
{
   if (operand.isRegister)
      return operand.reg * 4;
   Emit(kDoLoad, kRegValue, operand.base, operand.offset);
   return kRegValue;
}

unsigned cDecoder::LoadOperand8(const sOperand &operand)
{
   if (operand.isRegister)
      return Reg8(operand.reg);
   Emit(kDoLoad8, kRegValue, operand.base, operand.offset);
   return kRegValue;
}

// kind: add, or, adc, sbb, and, sub, xor, cmp
bool cDecoder::Arithmetic(unsigned kind, unsigned d, unsigned s)
{
   static const uint8_t operations[8] = {
      kDoAddRR, kDoOrRR, kDoAdcRR, kDoSbbRR,
      kDoAndRR, kDoSubRR, kDoXorRR, kDoCmpRR
   };
   if (kind == 2 || kind == 3)
   {
      Reader();
      Emit(kind == 3 && d == s ? static_cast<unsigned>(kDoSbbR) : operations[kind],
           d, s, 0);
      return true;
   }
   Setter(kind == 0 ? kUnknown : kind == 5 || kind == 7 ? kFromSub : kFromLogic);
   if (d == s && (kind == 5 || kind == 6))
   {
      m_flags = kFromLogic;
      Emit(kDoClear, d, 0, 0);
   }
   else if (d == s && (kind == 1 || kind == 4))
      Emit(kDoTestR, d, 0, 0);
   else
      Emit(operations[kind], d, s, 0);
   return true;
}

bool cDecoder::ArithmeticI(unsigned kind, unsigned d, uint32_t value)
{
   static const uint8_t operations[8] = {
      kDoAddRI, kDoOrRI, kDoAdcRI, kDoSbbRI,
      kDoAndRI, kDoSubRI, kDoXorRI, kDoCmpRI
   };
   if (kind == 2 || kind == 3)
      Reader();
   else
      Setter(kind == 0 ? kUnknown : kind == 5 || kind == 7 ? kFromSub : kFromLogic);
   if (kind == 0 || kind == 5)
      MaybeUnused();
   Emit(operations[kind], d, 0, value);
   return true;
}

bool cDecoder::Arithmetic8(unsigned kind, unsigned d, unsigned s)
{
   static const uint8_t operations[8] = {
      kDoAdd8RR, kDoOr8RR, 0, kDoSbb8RR,
      kDoAnd8RR, kDoSub8RR, kDoXor8RR, kDoCmp8RR
   };
   if (kind == 2)
      return false;
   if (kind == 3)
      Reader();
   else
      Setter(kind == 0 ? kUnknown : kind == 5 || kind == 7 ? kFromSub : kFromLogic);
   if (d == s && (kind == 1 || kind == 4))
      Emit(kDoTest8R, d, 0, 0);
   else
      Emit(operations[kind], d, s, 0);
   return true;
}

bool cDecoder::Arithmetic8I(unsigned kind, unsigned d, uint32_t value)
{
   static const uint8_t operations[8] = {
      kDoAdd8RI, kDoOr8RI, 0, kDoSbb8RI,
      kDoAnd8RI, kDoSub8RI, kDoXor8RI, kDoCmp8RI
   };
   if (kind == 2)
      return false;
   if (kind == 3)
      Reader();
   else
      Setter(kind == 0 ? kUnknown : kind == 5 || kind == 7 ? kFromSub : kFromLogic);
   Emit(operations[kind], d, 0, value & 255);
   return true;
}

void cDecoder::Instruction()
{
   const unsigned first = n;
   const unsigned exits = m_exits;
   const unsigned have = Fetch();
   ++count;
   if (!Decode(Byte()) || static_cast<unsigned>(m_code - m_start) > have)
   {
      // Step does it, or says what is wrong with it.
      n = first;
      m_exits = exits;
      Reader();
      Emit(kDoPlain, 0, count, at);
      done = true;
   }
   at = Next();
}

// False: an instruction for Step.
bool cDecoder::Decode(unsigned code)
{
   sOperand operand;
   if (code < 0x40)
   {
      const unsigned kind = code >> 3;
      switch (code & 7)
      {
         case 0: case 2:
         {
            const unsigned reg = Reg8(Operand(&operand));
            const bool toMemory = !(code & 2) && !operand.isRegister && kind != 7;
            if (toMemory && (kind == 2 || kind == 3))
               return false;
            const unsigned other = LoadOperand8(operand);
            if (!((code & 2) ? Arithmetic8(kind, reg, other)
                             : Arithmetic8(kind, other, reg)))
               return false;
            if (toMemory)
               Emit(kDoStore8, kRegValue, operand.base, operand.offset);
            return true;
         }
         case 1: case 3:
         {
            const unsigned reg = Operand(&operand) * 4;
            const bool toMemory = !(code & 2) && !operand.isRegister && kind != 7;
            if (toMemory && (kind == 2 || kind == 3))
               return false;
            const unsigned other = LoadOperand(operand);
            if (code & 2)
               Arithmetic(kind, reg, other);
            else
               Arithmetic(kind, other, reg);
            if (toMemory)
               Emit(kDoStore, kRegValue, operand.base, operand.offset);
            return true;
         }
         case 4:
            return Arithmetic8I(kind, kRegEax, Byte());
         case 5:
            if (kind == 2 || kind == 3)
               return false;
            return ArithmeticI(kind, kRegEax, Long());
      }
      if (code != 0x0f)
         return false;
      code = Byte();
      if ((code & 0xf0) == 0x80)
      {
         const uint32_t distance = Long();
         Branch(code & 15, Next() + distance);
         return true;
      }
      if ((code & 0xf0) == 0x90)
      {
         Operand(&operand);
         if (!operand.isRegister)
            return false;
         m_unused = 0;
         Emit(kDoSetAny, Reg8(operand.reg), code & 15, 0);
         return true;
      }
      const unsigned reg = Operand(&operand) * 4;
      switch (code)
      {
         case 0xaf:
         {
            const unsigned other = LoadOperand(operand);
            Reader();
            Emit(kDoImulRR, reg, other, 0);
            return true;
         }
         case 0xb6: case 0xbe:
            if (operand.isRegister)
               Emit(code == 0xb6 ? kDoZero8 : kDoSign8, reg, Reg8(operand.reg), 0);
            else
               Emit(code == 0xb6 ? kDoLoadZero8 : kDoLoadSign8, reg,
                    operand.base, operand.offset);
            return true;
         case 0xb7: case 0xbf:
            if (!operand.isRegister)
               return false;
            Emit(code == 0xb7 ? kDoZero16 : kDoSign16, reg, operand.reg * 4, 0);
            return true;
      }
      return false;
   }

   const unsigned low = (code & 7) * 4;
   switch (code & 0xf8)
   {
      case 0x40: case 0x48:
         // keeps the carry, so what came before must stay
         m_flags = kUnknown;
         MaybeUnused();
         Emit(code < 0x48 ? kDoInc : kDoDec, low, 0, code < 0x48 ? 1 : ~0u);
         return true;
      case 0x50:
         Emit(kDoPush, low, 0, 0);
         return true;
      case 0x58:
         Emit(kDoPop, low, 0, 0);
         return true;
      case 0x70: case 0x78:
      {
         const uint32_t distance = SignedByte();
         Branch(code & 15, Next() + distance);
         return true;
      }
      case 0xb0:
         Emit(kDoMov8RI, Reg8(code & 7), 0, Byte());
         return true;
      case 0xb8:
         Emit(kDoMovRI, low, 0, Long());
         return true;
   }

   switch (code)
   {
      case 0x68:
         Emit(kDoPushI, 0, 0, Long());
         return true;
      case 0x6a:
         Emit(kDoPushI, 0, 0, SignedByte());
         return true;
      case 0x69: case 0x6b:
      {
         const unsigned reg = Operand(&operand) * 4;
         const unsigned other = LoadOperand(operand);
         Reader();
         Emit(kDoImulRI, reg, other, code == 0x69 ? Long() : SignedByte());
         return true;
      }
      case 0x80:
      {
         const unsigned kind = Operand(&operand);
         if (operand.isRegister)
            return Arithmetic8I(kind, Reg8(operand.reg), Byte());
         if (kind == 2 || kind == 3)
            return false;
         if (kind == 7)
         {
            Setter(kFromSub);
            Emit(kDoCmp8MI, Byte(), operand.base, operand.offset);
            return true;
         }
         LoadOperand8(operand);
         Arithmetic8I(kind, kRegValue, Byte());
         Emit(kDoStore8, kRegValue, operand.base, operand.offset);
         return true;
      }
      case 0x81: case 0x83:
      {
         const unsigned kind = Operand(&operand);
         const uint32_t value = code == 0x81 ? Long() : SignedByte();
         if (operand.isRegister)
            return ArithmeticI(kind, operand.reg * 4, value);
         if (kind == 2 || kind == 3)
            return false;
         if (kind == 7 && value + 128 < 256)
         {
            Setter(kFromSub);
            Emit(kDoCmpMI, value & 255, operand.base, operand.offset);
            return true;
         }
         LoadOperand(operand);
         ArithmeticI(kind, kRegValue, value);
         if (kind != 7)
            Emit(kDoStore, kRegValue, operand.base, operand.offset);
         return true;
      }
      case 0x84:
      {
         const unsigned reg = Reg8(Operand(&operand));
         const unsigned other = LoadOperand8(operand);
         Setter(kFromLogic);
         Emit(reg == other ? kDoTest8R : kDoTest8RR, other, reg, 0);
         return true;
      }
      case 0x85:
      {
         const unsigned reg = Operand(&operand) * 4;
         const unsigned other = LoadOperand(operand);
         Setter(kFromLogic);
         Emit(reg == other ? kDoTestR : kDoTestRR, other, reg, 0);
         return true;
      }
      case 0x86: case 0x87:
      {
         const unsigned reg = Operand(&operand);
         if (!operand.isRegister)
            return false;
         const unsigned move = code == 0x86 ? kDoMov8RR : kDoMovRR;
         const unsigned a = code == 0x86 ? Reg8(reg) : reg * 4;
         const unsigned b = code == 0x86 ? Reg8(operand.reg) : operand.reg * 4;
         Emit(move, kRegValue, b, 0);
         Emit(move, b, a, 0);
         Emit(move, a, kRegValue, 0);
         return true;
      }
      case 0x88: case 0x8a:
      {
         const unsigned reg = Reg8(Operand(&operand));
         if (!operand.isRegister)
            Emit(code == 0x88 ? kDoStore8 : kDoLoad8, reg, operand.base,
                 operand.offset);
         else if (code == 0x88)
            Emit(kDoMov8RR, Reg8(operand.reg), reg, 0);
         else
            Emit(kDoMov8RR, reg, Reg8(operand.reg), 0);
         return true;
      }
      case 0x89: case 0x8b:
      {
         const unsigned reg = Operand(&operand) * 4;
         if (!operand.isRegister)
            Emit(code == 0x89 ? kDoStore : kDoLoad, reg, operand.base,
                 operand.offset);
         else if (code == 0x89)
            Emit(kDoMovRR, operand.reg * 4, reg, 0);
         else
            Emit(kDoMovRR, reg, operand.reg * 4, 0);
         return true;
      }
      case 0x8d:
      {
         const unsigned reg = Operand(&operand) * 4;
         if (operand.isRegister)
            return false;
         Emit(kDoLea, reg, operand.base, operand.offset);
         return true;
      }
      case 0x90: case 0x9b:
         return true;
      case 0x99:
         Emit(kDoCdq, 0, 0, 0);
         return true;
      case 0xa0: case 0xa1: case 0xa2: case 0xa3:
      {
         static const uint8_t operations[4] = {
            kDoLoad8, kDoLoad, kDoStore8, kDoStore
         };
         Emit(operations[code & 3], kRegEax, kRegZero, Long());
         return true;
      }
      case 0xa8:
         Setter(kFromLogic);
         Emit(kDoTest8RI, kRegEax, 0, Byte());
         return true;
      case 0xa9:
         Setter(kFromLogic);
         Emit(kDoTestRI, kRegEax, 0, Long());
         return true;
      case 0xc1: case 0xd1:
      {
         const unsigned kind = Operand(&operand);
         const unsigned bits = code == 0xc1 ? Byte() & 31 : 1;
         if (!operand.isRegister || kind < 4)
            return false;
         if (!bits)
            return true;
         Setter(kUnknown);
         Emit(kind == 5 ? kDoShr : kind == 7 ? kDoSar : kDoShl,
              operand.reg * 4, 0, bits);
         return true;
      }
      case 0xc2: case 0xc3:
      {
         uint32_t bytes = 0;
         if (code == 0xc2)
         {
            bytes = Byte();
            bytes |= Byte() << 8;
         }
         Reader();
         Emit(kDoRet, 0, count, bytes);
         done = true;
         return true;
      }
      case 0xc6: case 0xc7:
      {
         if (Operand(&operand) != 0)
            return false;
         const uint32_t value = code == 0xc6 ? Byte() : Long();
         if (operand.isRegister)
         {
            if (code == 0xc6)
               Emit(kDoMov8RI, Reg8(operand.reg), 0, value);
            else
               Emit(kDoMovRI, operand.reg * 4, 0, value);
         }
         else if (code == 0xc6)
            Emit(kDoStore8I, value, operand.base, operand.offset);
         else if (value + 128 < 256)
            Emit(kDoStoreI, value & 255, operand.base, operand.offset);
         else
         {
            Emit(kDoMovRI, kRegValue, 0, value);
            Emit(kDoStore, kRegValue, operand.base, operand.offset);
         }
         return true;
      }
      case 0xc9:
         Emit(kDoLeave, 0, 0, 0);
         return true;
      case 0xe8:
      {
         const uint32_t distance = Long();
         Emit(kDoCall, 0, 0, Next());
         JumpTo(Next() + distance);
         return true;
      }
      case 0xe9: case 0xeb:
      {
         const uint32_t distance = code == 0xe9 ? Long() : SignedByte();
         JumpTo(Next() + distance);
         return true;
      }
      case 0xf6:
      {
         const unsigned kind = Operand(&operand);
         if (kind != 0)
            return false;
         const unsigned other = LoadOperand8(operand);
         Setter(kFromLogic);
         Emit(kDoTest8RI, other, 0, Byte());
         return true;
      }
      case 0xf7:
      {
         const unsigned kind = Operand(&operand);
         if (kind == 1 || ((kind == 2 || kind == 3) && !operand.isRegister))
            return false;
         const unsigned other = LoadOperand(operand);
         switch (kind)
         {
            case 0:
               Setter(kFromLogic);
               Emit(kDoTestRI, other, 0, Long());
               return true;
            case 2:
               Emit(kDoNot, other, 0, 0);
               return true;
            case 3:
               Setter(kFromSub);
               Emit(kDoNeg, other, 0, 0);
               return true;
            case 4: case 5:
               Reader();
               Emit(kind == 4 ? kDoMul : kDoImul, other, 0, 0);
               return true;
         }
         Emit(kind == 6 ? kDoDiv : kDoIdiv, other, 0, 0);
         return true;
      }
      case 0xff:
      {
         const unsigned kind = Operand(&operand);
         if (kind == 3 || kind == 5 || kind == 7)
            return false;
         const unsigned other = LoadOperand(operand);
         switch (kind)
         {
            case 0: case 1:
               m_flags = kUnknown;
               MaybeUnused();
               Emit(kind == 0 ? kDoInc : kDoDec, other, 0, kind == 0 ? 1 : ~0u);
               if (!operand.isRegister)
                  Emit(kDoStore, kRegValue, operand.base, operand.offset);
               return true;
            case 6:
               Emit(kDoPush, other, 0, 0);
               return true;
         }
         Reader();
         if (kind == 2)
            Emit(kDoCallR, other, count, Next());
         else
            Emit(kDoJumpR, other, count, 0);
         done = true;
         return true;
      }
   }
   return false;
}

// Decodes the block at an address and returns the number of its header.
unsigned DecodeBlock(cMemory &memory, uint32_t eip, unsigned id)
{
   PS2_ZONE_BEGIN(zd);
   if (!g_blocks.used || g_blocks.used + kBlockOps > kOps)
      DropDecodedBlocks();
   const unsigned number = g_blocks.used;
   sOp &header = g_blocks.op[number];
   cDecoder decoder(memory, &header + 1, number + 1, eip);
   do
   {
      decoder.Instruction();
      if (decoder.count == kBlockInstructions && !decoder.done)
         decoder.JumpTo(decoder.at);
   }
   while (!decoder.done);
   decoder.AddExits();

   uint16_t &head = g_blocks.head[HashOf(eip, id)];
   header.go = head;
   header.d = 0;
   header.s = static_cast<uint8_t>(id);
   header.v = eip;
   head = static_cast<uint16_t>(number);
   g_blocks.used = number + 1 + decoder.n;
   g_osmFastStats.blocks++;
   g_osmFastStats.instructions += decoder.count;
   if (g_blocks.used > g_osmFastStats.mostOps)
      g_osmFastStats.mostOps = g_blocks.used;
   PS2_ZONE_END(zd, "osm:decode");
   return number;
}

// The guest instruction an operation belongs to; before = those that come
// before it in its block. Decodes the block once more, for the errors only.
uint32_t WhereIs(cMemory &memory, unsigned number, unsigned *before)
{
   unsigned header = 0;
   for (unsigned h = 0; h < kHeads; ++h)
      for (unsigned i = g_blocks.head[h]; i; i = g_blocks.op[i].go)
         if (i < number && i > header)
            header = i;
   sOp ops[kBlockOps];
   cDecoder decoder(memory, ops, header + 1, g_blocks.op[header].v);
   while (true)
   {
      const uint32_t at = decoder.at;
      *before = decoder.count;
      decoder.Instruction();
      if (header + 1 + decoder.n > number || decoder.done)
         return at;
   }
}

} // namespace

void DropDecodedBlocks()
{
   if (g_blocks.used == 1)
      return;
   g_blocks.used = 1;
   ++g_blocks.drops;
   g_osmFastStats.drops++;
   memset(g_blocks.head, 0, sizeof(g_blocks.head));
}

unsigned NewCodeId()
{
   for (unsigned id = 1; id < 256; ++id)
      if (!(g_blocks.ids[id >> 5] & (1u << (id & 31))))
      {
         g_blocks.ids[id >> 5] |= 1u << (id & 31);
         return id;
      }
   return 0;
}

void FreeCodeId(unsigned id)
{
   DropDecodedBlocks();
   g_blocks.ids[id >> 5] &= ~(1u << (id & 31));
}

///////////////////////////////////////////////////////////////////////////////
//
// Running
//

// eflags for the remembered values.
uint32_t cCpu::FastFlags(unsigned kind, uint32_t result, uint32_t left,
                         uint32_t right) const
{
   if (kind == kFlagsKnown)
      return m_state.eflags;
   uint32_t flags = m_state.eflags & ~kArithmeticFlags;
   if (left < right)
      flags |= kFlagCarry;
   if (!result)
      flags |= kFlagZero;
   if (result & 0x80000000u)
      flags |= kFlagSign;
   if (EvenParity(kind >= kFlagsLogic8 ? result >> 24 : result & 255))
      flags |= kFlagParity;

   uint32_t a = 0, b = 0;
   switch (kind)
   {
      case kFlagsLogic: case kFlagsLogic8:
         return flags;
      case kFlagsLogicOverflow:
         return flags | kFlagOverflow;
      case kFlagsAdd: case kFlagsAdd8:
         a = right;
         b = result - right;
         break;
      case kFlagsInc:
         a = result - 1;
         b = 1;
         break;
      case kFlagsSub: case kFlagsSub8:
         a = left;
         b = right;
         break;
      case kFlagsDec:
         a = result + 1;
         b = 1;
         break;
   }
   if ((a ^ b ^ result) & (kind >= kFlagsLogic8 ? 0x10000000u : 0x10u))
      flags |= kFlagAdjust;
   const bool sum = kind == kFlagsAdd || kind == kFlagsAdd8 || kind == kFlagsInc;
   if ((sum ? ~(a ^ b) : a ^ b) & (a ^ result) & 0x80000000u)
      flags |= kFlagOverflow;
   return flags;
}

#define R(o) (*reinterpret_cast<uint32_t *>(regs + (o)))
#define R8(o) (*reinterpret_cast<uint8_t *>(regs + (o)))
#define LIKELY(x) __builtin_expect(!!(x), 1)

#define GO goto *reinterpret_cast<const void *>(handlers + op->go)
#define NEXT do { ++op; GO; } while (0)

// Memory accesses: to = the value, a = the guest address.
#define READ32(to) \
   do { \
      const cMemory::sLook &page = look[(a >> 12) & (cMemory::kLookSize - 1)]; \
      if (LIKELY((a & 0xfffff003u) == page.tag)) \
         to = *reinterpret_cast<const uint32_t *>(page.add + a); \
      else \
      { \
         uint32_t read; \
         if (!m_memory.ReadMiss(a, 4, &read)) \
            goto fault; \
         to = read; \
      } \
   } while (0)
#define READ8(to) \
   do { \
      const cMemory::sLook &page = look[(a >> 12) & (cMemory::kLookSize - 1)]; \
      if (LIKELY((a & 0xfffff000u) == page.tag)) \
         to = *reinterpret_cast<const uint8_t *>(page.add + a); \
      else \
      { \
         uint32_t read; \
         if (!m_memory.ReadMiss(a, 1, &read)) \
            goto fault; \
         to = read; \
      } \
   } while (0)
#define WRITE32(from) \
   do { \
      const cMemory::sLook &page = \
         look[cMemory::kLookSize + ((a >> 12) & (cMemory::kLookSize - 1))]; \
      if (LIKELY((a & 0xfffff003u) == page.tag)) \
         *reinterpret_cast<uint32_t *>(page.add + a) = (from); \
      else if (!m_memory.WriteMiss(a, 4, (from))) \
         goto fault; \
   } while (0)
#define WRITE8(from) \
   do { \
      const cMemory::sLook &page = \
         look[cMemory::kLookSize + ((a >> 12) & (cMemory::kLookSize - 1))]; \
      if (LIKELY((a & 0xfffff000u) == page.tag)) \
         *reinterpret_cast<uint8_t *>(page.add + a) = static_cast<uint8_t>(from); \
      else if (!m_memory.WriteMiss(a, 1, (from))) \
         goto fault; \
   } while (0)

#define SET_LOGIC(r) (kind = kFlagsLogic, result = (r), right = left)
#define SET_ADD(r, x) (kind = kFlagsAdd, result = left = (r), right = (x))
#define SET_SUB(r, x, y) \
   (kind = kFlagsSub, result = (r), left = (x), right = (y))
#define SET_LOGIC8(r) (kind = kFlagsLogic8, result = (r) << 24, right = left)

// The same operation with a register and with an immediate value.
#define BOTH(name, body) \
   name##RR: { const uint32_t y = R(op->s); body } NEXT; \
   name##RI: { const uint32_t y = op->v; body } NEXT;
#define BOTH8(name, body) \
   name##RR: { const uint32_t y = R8(op->s); body } NEXT; \
   name##RI: { const uint32_t y = op->v; body } NEXT;

// An exit: counts the block's instructions and goes on at op->v.
#define LEAVE_BLOCK \
   do { \
      left_ -= op->s; \
      if (left_ < 0) \
         goto limit; \
      op = ops + op->v; \
      GO; \
   } while (0)
#define BRANCH(condition) \
   do { \
      if (condition) \
         LEAVE_BLOCK; \
      NEXT; \
   } while (0)

// Without the first argument it only fills in the table of its handlers.
int __attribute__((noinline, noclone))
cCpu::FastLoop(const uint32_t *stopAddress, int *left_out, std::string *error)
{
   static const void *const labels[kOperationCount] = {
#define OSM_LABEL(name) &&name,
      OSM_OPERATIONS(OSM_LABEL)
#undef OSM_LABEL
   };
   if (!stopAddress)
   {
      uintptr_t first = ~static_cast<uintptr_t>(0), last = 0;
      for (unsigned i = 0; i < kOperationCount; ++i)
      {
         const uintptr_t label = reinterpret_cast<uintptr_t>(labels[i]);
         if (label < first) first = label;
         if (label > last) last = label;
      }
      if (last - first > 0xffff)
         return kRunFault;
      for (unsigned i = 0; i < kOperationCount; ++i)
         g_handler[i] = static_cast<uint16_t>(
            reinterpret_cast<uintptr_t>(labels[i]) - first);
      g_firstHandler = first;
      return kRunStopped;
   }

   char *const regs = reinterpret_cast<char *>(m_state.reg);
   const cMemory::sLook *const look = m_memory.Look();
   sOp *const ops = g_blocks.op;
   const uintptr_t handlers = g_firstHandler;
   const unsigned id = m_memory.CodeId();
   int left_ = *left_out;
   const sOp *op;
   uint32_t eip = m_state.eip;
   uint32_t a;
   uint32_t result, left, right;    // see eFlagKind
   unsigned kind;
   goto flags;

   // An address that no exit leads to directly.
enter:
   if (eip == *stopAddress)
   {
      m_state.eip = eip;
      m_state.eflags = FastFlags(kind, result, left, right);
      *left_out = left_;
      return kRunStopped;
   }
   {
      const unsigned number = FindBlock(eip, id);
      if (LIKELY(number))
      {
         op = ops + number + 1;
         GO;
      }
   }
   if (!m_host || !m_host->Handles(eip))
   {
      op = ops + DecodeBlock(m_memory, eip, id) + 1;
      GO;
   }
   --left_;

   // The instruction at eip is for Step.
step:
   m_state.eip = eip;
   m_state.eflags = FastFlags(kind, result, left, right);
   if (!Step(error))
   {
      AddFaultContext(eip, error);
      return kRunFault;
   }
   eip = m_state.eip;
flags:
   kind = kFlagsKnown;
   result = (m_state.eflags & kFlagZero) ? 0
          : (m_state.eflags & kFlagSign) ? 0x80000000u : 1;
   left = 0;
   right = m_state.eflags & kFlagCarry;
   if (LIKELY((m_state.eflags & (kFlagZero | kFlagSign)) !=
              (kFlagZero | kFlagSign)))
      goto enter;
   // zero and negative at once (from POPFD): no result has that
   *left_out = left_;
   return kRunLimit + 1;

   // An access failed (or hit decoded code) and has changed nothing.
fault:
   {
      unsigned before;
      eip = WhereIs(m_memory, static_cast<unsigned>(op - ops), &before);
      left_ -= before + 1;
      goto step;
   }

limit:
   if (error)
      *error = "guest instruction limit exceeded";
   return kRunLimit;

Resolve:
   {
      const unsigned owner = op->d | static_cast<unsigned>(op->s) << 8;
      const unsigned drops = g_blocks.drops;
      eip = op->v;
      unsigned number = FindBlock(eip, id);
      if (!number)
      {
         if (eip == *stopAddress || (m_host && m_host->Handles(eip)))
            goto enter;
         number = DecodeBlock(m_memory, eip, id);
      }
      if (g_blocks.drops == drops)
         ops[owner].v = number + 1;
      op = ops + number + 1;
      GO;
   }

Jump:
   LEAVE_BLOCK;

Plain:
   left_ -= op->s;
   eip = op->v;
   if (left_ < 0)
      goto limit;
   goto step;

MovRR:
   R(op->d) = R(op->s);
   NEXT;
MovRI:
   R(op->d) = op->v;
   NEXT;
Mov8RR:
   R8(op->d) = R8(op->s);
   NEXT;
Mov8RI:
   R8(op->d) = static_cast<uint8_t>(op->v);
   NEXT;

Load:
   a = R(op->s) + op->v;
   {
      uint32_t x;
      READ32(x);
      R(op->d) = x;
   }
   NEXT;
Store:
   a = R(op->s) + op->v;
   WRITE32(R(op->d));
   NEXT;
StoreI:
   a = R(op->s) + op->v;
   WRITE32(static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(op->d))));
   NEXT;
Load8:
   a = R(op->s) + op->v;
   {
      uint32_t x;
      READ8(x);
      R8(op->d) = static_cast<uint8_t>(x);
   }
   NEXT;
Store8:
   a = R(op->s) + op->v;
   WRITE8(R8(op->d));
   NEXT;
Store8I:
   a = R(op->s) + op->v;
   WRITE8(op->d);
   NEXT;
LoadZero8:
   a = R(op->s) + op->v;
   {
      uint32_t x;
      READ8(x);
      R(op->d) = x;
   }
   NEXT;
LoadSign8:
   a = R(op->s) + op->v;
   {
      uint32_t x;
      READ8(x);
      R(op->d) = static_cast<int32_t>(static_cast<int8_t>(x));
   }
   NEXT;
Zero8:
   R(op->d) = R8(op->s);
   NEXT;
Sign8:
   R(op->d) = static_cast<int32_t>(static_cast<int8_t>(R8(op->s)));
   NEXT;
Zero16:
   R(op->d) = R(op->s) & 0xffff;
   NEXT;
Sign16:
   R(op->d) = static_cast<int32_t>(static_cast<int16_t>(R(op->s)));
   NEXT;

Index1:
   R(kRegAddress) = R(op->s) + R(op->d) + op->v;
   NEXT;
Index2:
   R(kRegAddress) = R(op->s) + (R(op->d) << 1) + op->v;
   NEXT;
Index4:
   R(kRegAddress) = R(op->s) + (R(op->d) << 2) + op->v;
   NEXT;
Index8:
   R(kRegAddress) = R(op->s) + (R(op->d) << 3) + op->v;
   NEXT;
Lea:
   R(op->d) = R(op->s) + op->v;
   NEXT;

Clear:
   R(op->d) = 0;
   SET_LOGIC(0);
   NEXT;

   BOTH(Add, { const uint32_t x = R(op->d); const uint32_t r = x + y;
               R(op->d) = r; SET_ADD(r, x); })
   BOTH(Or, { const uint32_t r = R(op->d) | y; R(op->d) = r; SET_LOGIC(r); })
   BOTH(And, { const uint32_t r = R(op->d) & y; R(op->d) = r; SET_LOGIC(r); })
   BOTH(Xor, { const uint32_t r = R(op->d) ^ y; R(op->d) = r; SET_LOGIC(r); })
   BOTH(Sub, { const uint32_t x = R(op->d); const uint32_t r = x - y;
               R(op->d) = r; SET_SUB(r, x, y); })
   BOTH(Cmp, { const uint32_t x = R(op->d); SET_SUB(x - y, x, y); })
   BOTH(Test, { SET_LOGIC(R(op->d) & y); })
CmpMI:
   a = R(op->s) + op->v;
   {
      uint32_t x;
      READ32(x);
      const uint32_t y =
         static_cast<int32_t>(static_cast<int8_t>(op->d));
      SET_SUB(x - y, x, y);
   }
   NEXT;
TestR:
   SET_LOGIC(R(op->d));
   NEXT;

   BOTH(Adc, {
      const uint32_t x = R(op->d);
      const bool carry = left < right;
      const uint32_t r = x + y + carry;
      SetAdcFlags(x, y, carry, r);
      R(op->d) = r;
      kind = kFlagsKnown; result = r; left = 0;
      right = m_state.eflags & kFlagCarry; })
   BOTH(Sbb, {
      const uint32_t x = R(op->d);
      const bool borrow = left < right;
      const uint32_t r = x - y - borrow;
      SetSbbFlags(x, y, borrow, r);
      R(op->d) = r;
      kind = kFlagsKnown; result = r; left = 0;
      right = m_state.eflags & kFlagCarry; })
SbbR:
   {
      const uint32_t borrow = left < right;
      R(op->d) = 0u - borrow;
      SET_SUB(0u - borrow, 0, borrow);
   }
   NEXT;

Inc:
   result = R(op->d) + 1;
   R(op->d) = result;
   kind = kFlagsInc;
   NEXT;
Dec:
   result = R(op->d) - 1;
   R(op->d) = result;
   kind = kFlagsDec;
   NEXT;
Neg:
   {
      const uint32_t x = R(op->d);
      R(op->d) = 0u - x;
      SET_SUB(0u - x, 0, x);
   }
   NEXT;
Not:
   R(op->d) = ~R(op->d);
   NEXT;

Shl:
   {
      const uint32_t x = R(op->d);
      const unsigned bits = op->v;
      result = x << bits;
      left = 0;
      right = (x >> (32 - bits)) & 1;
      kind = bits == 1 && (result >> 31) != right ? kFlagsLogicOverflow
                                                  : kFlagsLogic;
      R(op->d) = result;
   }
   NEXT;
Shr:
   {
      const uint32_t x = R(op->d);
      const unsigned bits = op->v;
      result = x >> bits;
      left = 0;
      right = (x >> (bits - 1)) & 1;
      kind = bits == 1 && (x >> 31) ? kFlagsLogicOverflow : kFlagsLogic;
      R(op->d) = result;
   }
   NEXT;
Sar:
   {
      const uint32_t x = R(op->d);
      const unsigned bits = op->v;
      result = static_cast<uint32_t>(static_cast<int32_t>(x) >> bits);
      left = 0;
      right = (x >> (bits - 1)) & 1;
      kind = kFlagsLogic;
      R(op->d) = result;
   }
   NEXT;

   BOTH8(Add8, { const uint32_t x = static_cast<uint32_t>(R8(op->d)) << 24;
                 result = left = x + (y << 24);
                 right = x;
                 kind = kFlagsAdd8;
                 R8(op->d) = static_cast<uint8_t>(result >> 24); })
   BOTH8(Sub8, { left = static_cast<uint32_t>(R8(op->d)) << 24;
                 right = y << 24;
                 result = left - right;
                 kind = kFlagsSub8;
                 R8(op->d) = static_cast<uint8_t>(result >> 24); })
   BOTH8(Cmp8, { left = static_cast<uint32_t>(R8(op->d)) << 24;
                 right = y << 24;
                 result = left - right;
                 kind = kFlagsSub8; })
   BOTH8(Or8, { const uint32_t r = R8(op->d) | y;
                R8(op->d) = static_cast<uint8_t>(r); SET_LOGIC8(r); })
   BOTH8(And8, { const uint32_t r = R8(op->d) & y;
                 R8(op->d) = static_cast<uint8_t>(r); SET_LOGIC8(r); })
   BOTH8(Xor8, { const uint32_t r = R8(op->d) ^ y;
                 R8(op->d) = static_cast<uint8_t>(r); SET_LOGIC8(r); })
   BOTH8(Test8, { const uint32_t r = R8(op->d) & y; SET_LOGIC8(r); })
   BOTH8(Sbb8, {
      const uint8_t x = R8(op->d);
      const bool borrow = left < right;
      const uint8_t r = static_cast<uint8_t>(x - y - borrow);
      SetSbbFlags8(x, static_cast<uint8_t>(y), borrow, r);
      R8(op->d) = r;
      kind = kFlagsKnown; result = static_cast<uint32_t>(r) << 24; left = 0;
      right = m_state.eflags & kFlagCarry; })
Cmp8MI:
   a = R(op->s) + op->v;
   {
      uint32_t x;
      READ8(x);
      left = x << 24;
      right = static_cast<uint32_t>(op->d) << 24;
      result = left - right;
      kind = kFlagsSub8;
   }
   NEXT;
Test8R:
   {
      const uint32_t r = R8(op->d);
      SET_LOGIC8(r);
   }
   NEXT;

   {
      int64_t product;
      bool wide;
ImulRR:
      product = static_cast<int64_t>(static_cast<int32_t>(R(op->d))) *
                static_cast<int32_t>(R(op->s));
      R(op->d) = static_cast<uint32_t>(product);
      wide = product != static_cast<int32_t>(product);
      goto multiplied;
ImulRI:
      product = static_cast<int64_t>(static_cast<int32_t>(R(op->s))) *
                static_cast<int32_t>(op->v);
      R(op->d) = static_cast<uint32_t>(product);
      wide = product != static_cast<int32_t>(product);
      goto multiplied;
Imul:
      product = static_cast<int64_t>(static_cast<int32_t>(R(kRegEax))) *
                static_cast<int32_t>(R(op->d));
      R(kRegEax) = static_cast<uint32_t>(product);
      R(kRegEdx) = static_cast<uint32_t>(static_cast<uint64_t>(product) >> 32);
      wide = product != static_cast<int32_t>(product);
      goto multiplied;
Mul:
      {
         const uint64_t bits = static_cast<uint64_t>(R(kRegEax)) * R(op->d);
         R(kRegEax) = static_cast<uint32_t>(bits);
         R(kRegEdx) = static_cast<uint32_t>(bits >> 32);
         wide = (bits >> 32) != 0;
      }
multiplied:
      // sets carry and overflow only
      m_state.eflags = FastFlags(kind, result, left, right) &
                       ~(kFlagCarry | kFlagOverflow);
      if (wide)
         m_state.eflags |= kFlagCarry | kFlagOverflow;
      kind = kFlagsKnown;
      left = 0;
      right = wide;
   }
   NEXT;

Div:
   {
      const uint32_t y = R(op->d);
      const uint32_t low = R(kRegEax);
      const uint32_t high = R(kRegEdx);
      if (high >= y)
         goto fault;                // by zero, or the result is too large
      if (LIKELY(!high))
      {
         R(kRegEax) = low / y;
         R(kRegEdx) = low % y;
      }
      else
      {
         const uint64_t x = static_cast<uint64_t>(high) << 32 | low;
         R(kRegEax) = static_cast<uint32_t>(x / y);
         R(kRegEdx) = static_cast<uint32_t>(x % y);
      }
   }
   NEXT;
Idiv:
   {
      const int32_t y = static_cast<int32_t>(R(op->d));
      const int32_t low = static_cast<int32_t>(R(kRegEax));
      const int32_t high = static_cast<int32_t>(R(kRegEdx));
      if (!y || (y == -1 && !low))
         goto fault;                // Step knows the rare cases
      if (LIKELY(high == low >> 31 && y != -1))
      {
         R(kRegEax) = static_cast<uint32_t>(low / y);
         R(kRegEdx) = static_cast<uint32_t>(low % y);
      }
      else
      {
         const int64_t x = static_cast<int64_t>(
            static_cast<uint64_t>(static_cast<uint32_t>(high)) << 32 |
            static_cast<uint32_t>(low));
         const int64_t q = x / y;
         if (q != static_cast<int32_t>(q))
            goto fault;
         R(kRegEax) = static_cast<uint32_t>(q);
         R(kRegEdx) = static_cast<uint32_t>(x % y);
      }
   }
   NEXT;
Cdq:
   R(kRegEdx) = static_cast<uint32_t>(static_cast<int32_t>(R(kRegEax)) >> 31);
   NEXT;

Push:
   a = R(kRegEsp) - 4;
   WRITE32(R(op->d));
   R(kRegEsp) = a;
   NEXT;
PushI:
   a = R(kRegEsp) - 4;
   WRITE32(op->v);
   R(kRegEsp) = a;
   NEXT;
Pop:
   a = R(kRegEsp);
   {
      uint32_t x;
      READ32(x);
      R(kRegEsp) = a + 4;
      R(op->d) = x;
   }
   NEXT;
Leave:
   a = R(kRegEbp);
   {
      uint32_t x;
      READ32(x);
      R(kRegEsp) = a + 4;
      R(kRegEbp) = x;
   }
   NEXT;

Call:                               // the Jump comes next
   a = R(kRegEsp) - 4;
   WRITE32(op->v);
   R(kRegEsp) = a;
   ++op;
   LEAVE_BLOCK;
CallR:
   {
      const uint32_t target = R(op->d);
      a = R(kRegEsp) - 4;
      WRITE32(op->v);
      R(kRegEsp) = a;
      eip = target;
   }
   left_ -= op->s;
   if (left_ < 0)
      goto limit;
   goto enter;
JumpR:
   eip = R(op->d);
   left_ -= op->s;
   if (left_ < 0)
      goto limit;
   goto enter;
Ret:
   a = R(kRegEsp);
   {
      uint32_t x;
      READ32(x);
      eip = x;
   }
   R(kRegEsp) = a + 4 + op->v;
   left_ -= op->s;
   if (left_ < 0)
      goto limit;
   goto enter;

JB:
   BRANCH(left < right);
JAE:
   BRANCH(left >= right);
JE:
   BRANCH(!result);
JNE:
   BRANCH(result);
JBE:
   BRANCH(left < right || !result);
JA:
   BRANCH(left >= right && result);
JS:
   BRANCH(static_cast<int32_t>(result) < 0);
JNS:
   BRANCH(static_cast<int32_t>(result) >= 0);
JL:                                 // these four after a subtraction
   BRANCH(static_cast<int32_t>(left) < static_cast<int32_t>(right));
JGE:
   BRANCH(static_cast<int32_t>(left) >= static_cast<int32_t>(right));
JLE:
   BRANCH(static_cast<int32_t>(left) <= static_cast<int32_t>(right));
JG:
   BRANCH(static_cast<int32_t>(left) > static_cast<int32_t>(right));
JLE0:                               // these two after a logic instruction
   BRANCH(static_cast<int32_t>(result) <= 0);
JG0:
   BRANCH(static_cast<int32_t>(result) > 0);
JAny:
   m_state.eflags = FastFlags(kind, result, left, right);
   BRANCH(Condition(op->d));
SetAny:
   m_state.eflags = FastFlags(kind, result, left, right);
   R8(op->d) = Condition(op->s) ? 1 : 0;
   NEXT;
}

cCpu::eRunResult cCpu::RunFast(uint32_t stopAddress, uint64_t instructionLimit,
                               std::string *error)
{
   if (!g_firstHandler && FastLoop(0, 0, 0) != kRunStopped)
      g_osmFast = 0;
   if (!m_memory.CodeId())
      m_memory.SetCodeId(NewCodeId());
   // The loop checks the stop address between blocks only.
   uint8_t code;
   if (!g_osmFast || !m_memory.CodeId() || m_memory.Fetch8(stopAddress, &code, 0))
      return RunPlain(stopAddress, instructionLimit, error);

   const int limit = instructionLimit < 0x7fffff00u
      ? static_cast<int>(instructionLimit) : 0x7fffff00;
   int left = limit;
   const int result = FastLoop(&stopAddress, &left, error);
   if (result > kRunLimit)
      return RunPlain(stopAddress, left, error);
   if (result == kRunStopped)
   {
      if (error) error->clear();
      PS2_ZONE_COUNT("osm:insn", static_cast<unsigned>(limit - left));
   }
   return static_cast<eRunResult>(result);
}

} // namespace osm32
