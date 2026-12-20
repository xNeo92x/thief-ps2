// Host/guest ABI helpers shared by the embedded OSM runtime.

#ifndef __OSM32BRIDGE_H
#define __OSM32BRIDGE_H

#include <osm_emu/osm32cpu.h>

#include <cstdint>
#include <string>
#include <vector>

namespace osm32
{

bool ReadStackArgument(const sCpuState &state, const cMemory &memory,
                       unsigned index, uint32_t *value, std::string *error);
bool ReturnStdcall(sCpuState *state, cMemory *memory, unsigned argumentBytes,
                   uint32_t result, std::string *error);

// The guest's heap (HeapAlloc, the allocator interface, host-made guest
// objects). Bookkeeping stays on the host so the guest cannot corrupt it.
// Blocks are carved in rising address order and never merged, so the block
// list stays sorted: lookups are a binary search, and freed blocks wait in
// size-class lists for reuse.
class cGuestHeap
{
public:
   cGuestHeap();

   bool Initialize(cMemory *memory, uint32_t base, uint32_t size,
                   std::string *error);
   uint32_t Alloc(uint32_t size, std::string *error);
   uint32_t Realloc(uint32_t address, uint32_t size, std::string *error);
   bool Free(uint32_t address, std::string *error);
   uint32_t GetSize(uint32_t address) const;
   int DidAlloc(uint32_t address) const;

   size_t BlockCount() const { return m_blocks.size(); }
   uint32_t BytesCarved() const { return m_next - m_base; }

private:
   struct sBlock
   {
      uint32_t address;
      uint32_t size;
      uint32_t capacity;   // multiple of 16; bit 0 set while free
   };

   enum
   {
      kExactClasses = 64,                 // capacities 16 .. 1024
      kClassCount = kExactClasses + 23    // then one class per power of two
   };

   static unsigned Class(uint32_t capacity);
   static uint32_t Capacity(const sBlock &block) { return block.capacity & ~15u; }
   static bool IsFree(const sBlock &block) { return (block.capacity & 1) != 0; }

   size_t FindIndex(uint32_t address) const;
   void Release(size_t index);

   cMemory *m_memory;
   uint32_t m_base;
   uint64_t m_end;
   uint32_t m_next;
   std::vector<sBlock> m_blocks;
   std::vector<uint32_t> m_free[kClassCount];
};

} // namespace osm32

#endif // __OSM32BRIDGE_H
