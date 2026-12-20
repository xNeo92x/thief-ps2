// Default portable host environment for legacy 32-bit OSM modules.

#ifndef __OSM32ENV_H
#define __OSM32ENV_H

#include <osm_emu/osm32rt.h>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace osm32
{

// getenv() takes newlib's environment lock (a semaphore on the PS2) on every
// call, and several ran per host call: read the switches once.
inline bool TraceEnabled()
{
   static const bool enabled = getenv("DARK_OSM32_TRACE") != nullptr;
   return enabled;
}

inline bool ScriptDebugEnabled()
{
   static const bool enabled = [] {
      const char *value = getenv("DARK_SCRIPT_DEBUG");
      return value && *value;
   }();
   return enabled;
}


// Implements the platform APIs needed by the VC6 runtime embedded in the
// original OSMs. Engine-facing script and service calls remain explicit
// virtual hooks, so no host pointer or platform ABI leaks into guest memory.
class cEnvironment : public iEnvironment
{
public:
   cEnvironment();

   virtual bool Prepare(cImage *image, cMemory *memory,
                        std::string *error);
   virtual uint32_t ScriptManagerAddress() const;
   virtual uint32_t PrintAddress() const;
   virtual uint32_t AllocatorAddress() const;
   virtual uint32_t AllocGuest(uint32_t size, std::string *error);
   virtual bool FreeGuest(uint32_t address, std::string *error);

   const cGuestHeap &Heap() const { return m_heap; }

   virtual uint32_t ProfileKey(uint32_t address, const sCpuState &state,
                               const cMemory &memory) const;
   virtual void Describe(uint32_t key, char *text, size_t size) const;

   virtual bool Handles(uint32_t address) const;
   virtual bool Invoke(uint32_t address, sCpuState *state, cMemory *memory,
                       std::string *error);

protected:
   bool GetScriptServiceId(uint32_t object, uint16_t *id) const;
   virtual bool InvokeScriptManager(unsigned slot, sCpuState *state,
                                    cMemory *memory, std::string *error);
   virtual bool InvokeScriptService(unsigned slot, sCpuState *state,
                                    cMemory *memory, std::string *error);
   virtual void DebugOutput(const std::string &text);

private:
   struct sServiceProxy
   {
      uint16_t id;
      uint32_t object;
      uint32_t vtable;
      uint32_t references;
   };

   struct sInitializerContext
   {
      uint32_t current;
      uint32_t end;
      bool stopOnError;
   };

   struct sAtom
   {
      std::string name;
      uint32_t references;
   };

   bool InvokeAllocator(unsigned slot, sCpuState *state, cMemory *memory,
                        std::string *error);
   bool BeginInitializers(bool stopOnError, sCpuState *state,
                          cMemory *memory, std::string *error);
   bool ContinueInitializers(sCpuState *state, cMemory *memory,
                             std::string *error);
   bool InvokeImport(const sImport &item, sCpuState *state, cMemory *memory,
                     std::string *error);

   const std::vector<sImport> *m_imports;
   cGuestHeap m_heap;
   uint32_t m_moduleHandle;
   uint32_t m_lastError;
   std::vector<bool> m_tlsUsed;
   std::vector<uint32_t> m_tlsValues;
   std::vector<sAtom> m_atoms;
   std::vector<sServiceProxy> m_services;
   std::vector<sInitializerContext> m_initializers;
};

} // namespace osm32

#endif // __OSM32ENV_H
