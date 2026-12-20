// Host/guest ABI helpers shared by the embedded OSM runtime.

#include <osm_emu/osm32bridge.h>

#include <algorithm>
#include <cstdio>
#include <vector>

namespace
{

bool Fail(std::string *error, const char *message)
{
   if (error)
      *error = message;
   return false;
}

uint32_t Align16(uint32_t size)
{
   if (!size)
      size = 1;
   return (size + 15u) & ~15u;
}

} // namespace

namespace osm32
{

bool ReadStackArgument(const sCpuState &state, const cMemory &memory,
                       unsigned index, uint32_t *value, std::string *error)
{
   const uint64_t address = static_cast<uint64_t>(state.reg[kEsp]) + 4ull +
                            static_cast<uint64_t>(index) * 4ull;
   if (address > 0xffffffffull)
      return Fail(error, "guest stack argument address overflow");
   return memory.Read32(static_cast<uint32_t>(address), value, error);
}

bool ReturnStdcall(sCpuState *state, cMemory *memory, unsigned argumentBytes,
                   uint32_t result, std::string *error)
{
   uint32_t returnAddress;
   if (!memory->Read32(state->reg[kEsp], &returnAddress, error))
      return false;
   const uint64_t newStack = static_cast<uint64_t>(state->reg[kEsp]) + 4ull +
                             argumentBytes;
   if (newStack > 0xffffffffull)
      return Fail(error, "guest stdcall stack overflow");
   state->reg[kEax] = result;
   state->reg[kEsp] = static_cast<uint32_t>(newStack);
   state->eip = returnAddress;
   return true;
}

cGuestHeap::cGuestHeap()
 : m_memory(0),
   m_base(0),
   m_end(0),
   m_next(0)
{
}

bool cGuestHeap::Initialize(cMemory *memory, uint32_t base, uint32_t size,
                            std::string *error)
{
   if (!memory || !size)
      return Fail(error, "invalid guest heap configuration");
   const uint64_t end = static_cast<uint64_t>(base) + size;
   if (end > 0x100000000ull)
      return Fail(error, "guest heap wraps the address space");
   if (!memory->Map(base, size, kMemRead | kMemWrite, error))
      return false;
   m_memory = memory;
   m_base = base;
   m_end = end;
   m_next = base;
   m_blocks.clear();
   for (unsigned i = 0; i < kClassCount; ++i)
      m_free[i].clear();
   return true;
}

unsigned cGuestHeap::Class(uint32_t capacity)
{
   if (capacity <= kExactClasses * 16u)
      return capacity / 16u - 1u;
   // 1025..2048 -> 64, 2049..4096 -> 65, ...
   unsigned c = kExactClasses;
   for (uint32_t limit = 2048; capacity > limit && c < kClassCount - 1u;
        limit <<= 1)
      ++c;
   return c;
}

size_t cGuestHeap::FindIndex(uint32_t address) const
{
   size_t low = 0, high = m_blocks.size();
   while (low < high)
   {
      const size_t middle = (low + high) / 2;
      if (m_blocks[middle].address < address)
         low = middle + 1;
      else
         high = middle;
   }
   return low < m_blocks.size() && m_blocks[low].address == address
      ? low : static_cast<size_t>(-1);
}

void cGuestHeap::Release(size_t index)
{
   sBlock &block = m_blocks[index];
   block.capacity |= 1;
   m_free[Class(Capacity(block))].push_back(static_cast<uint32_t>(index));
}

uint32_t cGuestHeap::Alloc(uint32_t size, std::string *error)
{
   if (!m_memory)
   {
      Fail(error, "guest heap is not initialized");
      return 0;
   }
   if (size > 0xfffffff0u)
   {
      Fail(error, "guest allocation is too large");
      return 0;
   }
   const uint32_t capacity = Align16(size);

   // Reuse the most recently freed block of the smallest class that fits.
   for (unsigned c = Class(capacity); c < kClassCount; ++c)
   {
      std::vector<uint32_t> &list = m_free[c];
      for (size_t i = list.size(); i != 0; --i)
      {
         sBlock &block = m_blocks[list[i - 1]];
         if (Capacity(block) < capacity)
            continue;   // only in the power-of-two classes
         list[i - 1] = list.back();
         list.pop_back();
         block.capacity &= ~15u;
         block.size = size;
         if (error) error->clear();
         return block.address;
      }
   }

   if (static_cast<uint64_t>(m_next) + capacity > m_end)
   {
      Fail(error, "guest heap exhausted");
      return 0;
   }
   sBlock block;
   block.address = m_next;
   block.size = size;
   block.capacity = capacity;
   m_blocks.push_back(block);
   m_next += capacity;
   if (error) error->clear();
   return block.address;
}

uint32_t cGuestHeap::Realloc(uint32_t address, uint32_t size,
                             std::string *error)
{
   if (!address)
      return Alloc(size, error);
   if (!size)
   {
      Free(address, error);
      return 0;
   }

   size_t index = FindIndex(address);
   if (index == static_cast<size_t>(-1) || IsFree(m_blocks[index]))
   {
      Fail(error, "guest realloc received an invalid pointer");
      return 0;
   }
   if (size <= Capacity(m_blocks[index]))
   {
      m_blocks[index].size = size;
      if (error) error->clear();
      return address;
   }

   const uint32_t oldSize = m_blocks[index].size;
   const uint32_t replacement = Alloc(size, error);
   if (!replacement)
      return 0;
   uint8_t chunk[256];
   for (uint32_t done = 0; done < oldSize; )
   {
      const uint32_t n = oldSize - done < sizeof(chunk)
         ? oldSize - done : static_cast<uint32_t>(sizeof(chunk));
      for (uint32_t i = 0; i < n; ++i)
         if (!m_memory->Read8(address + done + i, &chunk[i], error))
            return 0;
      if (!m_memory->Load(replacement + done, chunk, n, error))
         return 0;
      done += n;
   }
   // Alloc may have grown the block list; find the old block again.
   index = FindIndex(address);
   Release(index);
   if (error) error->clear();
   return replacement;
}

bool cGuestHeap::Free(uint32_t address, std::string *error)
{
   if (!address)
      return true;
   const size_t index = FindIndex(address);
   if (index == static_cast<size_t>(-1) || IsFree(m_blocks[index]))
   {
      if (error)
      {
         char detail[128];
         snprintf(detail, sizeof(detail),
                  "guest free received invalid pointer 0x%08x", address);
         *error = detail;
      }
      return false;
   }
   Release(index);
   if (error) error->clear();
   return true;
}

uint32_t cGuestHeap::GetSize(uint32_t address) const
{
   const size_t index = FindIndex(address);
   return index != static_cast<size_t>(-1) && !IsFree(m_blocks[index])
      ? m_blocks[index].size : 0xffffffffu;
}

int cGuestHeap::DidAlloc(uint32_t address) const
{
   const size_t index = FindIndex(address);
   return index != static_cast<size_t>(-1) && !IsFree(m_blocks[index]) ? 1 : 0;
}

} // namespace osm32
