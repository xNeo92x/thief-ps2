/*
@Copyright Looking Glass Studios, Inc.
1996,1997,1998,1999,2000 Unpublished Work.
*/

// $Header: r:/t2repos/thief2/src/object/trcache_.h,v 1.6 2000/01/29 13:25:23 adurant Exp $
#pragma once

#ifndef __TRCACHE__H
#define __TRCACHE__H

#include <aggmemb.h>
#include <trcache.h>

#include <dynarray.h>


////////////////////////////////////////////////////////////
// DONOR CACHE IMPLEMENTATION
//
// A table of eight-byte entries in sets of eight, one set to a 64-byte cache 
// line.  The entry used last is the first of its set; a full set loses its 
// last one. 
//
// The traits of an object lie in consecutive sets, so flushing an object
// looks at one set per trait and not at the whole table. 
//

//------------------------------------------------------------
// Internal types
//

struct alignas(8) sDonorEntry
{
   uint  key;       // the object above, the trait below; 0 is a free entry
   short donor; 
   short through; 
};

//
// Trait descriptions and cache accumulations
//
// Dynamic array of sDonorCacheStats structures type definition.
typedef cDynArray<sDonorCacheStats> DonorStats;
// Dynamic array of sTraitDescs structures type definition.
typedef cDynArray<const sTraitDesc*> TraitDescriptions;

//------------------------------------------------------------
// IMPLEMENTATION CLASS
//

class cDonorCache : public IDonorCache
{
   DECLARE_AGGREGATION(cDonorCache);

public:
   cDonorCache(IUnknown* pOuter);
   virtual ~cDonorCache();

   //
   // IDonorCache methods
   //

   STDMETHOD_(TraitID,NewTrait)(const sTraitDesc* tDesc);
   STDMETHOD(SetDonor)(ObjID obj, TraitID trait, ObjID donor, ObjID thru);
   STDMETHOD_(BOOL,GetDonor)(ObjID obj, TraitID trait, ObjID* donor, ObjID* through);
   STDMETHOD(Clear)();
   STDMETHOD(Flush)(ObjID obj, TraitID trait);  
   STDMETHOD(FlushObjSet)(IObjectQuery* objs, TraitID traits);
   STDMETHOD(SetParams)(const sDonorCacheParams* params);
   STDMETHOD(GetParams)(sDonorCacheParams* params);
   STDMETHOD(GetTotalStats)(sDonorCacheStats* stats);
   STDMETHOD(GetStatsByTrait)(TraitID trait, sDonorCacheStats* stats);
   STDMETHOD(GetByTraitName)(const char* name, sDonorCacheStats* stats);
   STDMETHOD(GetMaxID)();
   STDMETHOD(GetCacheEntries)();


protected:
   //
   // Aggregate protocol
   //
   HRESULT Init();
   HRESULT End();

   //
   // Internals
   //

   enum { kWays = 8 };                  // entries in a set

   static uint Key(ObjID obj, TraitID trait) 
   { 
      return (uint)(ushort)obj << 16 | (ushort)trait; 
   }

   uint NumSets() const { return Table ? SetMask + 1 : 0; }

   sDonorEntry* Set(uint num) { return Table + (num & SetMask) * kWays; }
   sDonorEntry* Set(ObjID obj, TraitID trait) 
   { 
      return Set((uint)obj * 97 + (uint)trait); 
   }

   BOOL Usable(ObjID obj) const;
   void Resize(ulong entries); 
   void Drop(sDonorEntry* set, int i); 
   void DropAll(); 

   //
   // Objects that may have entries, so that flushing any other costs nothing.  
   // Those outside the range always may.  
   //
   enum { kMinFlag = -8192, kMaxFlag = 8192 }; 

   static BOOL HasFlag(ObjID obj) { return obj >= kMinFlag && obj < kMaxFlag; }
   uint& FlagWord(ObjID obj) { return Flags[(obj - kMinFlag) / 32]; }
   static uint FlagBit(ObjID obj) { return 1u << ((obj - kMinFlag) % 32); }

private:
   sDonorEntry* Table;                  // aligned to a cache line
   char* Memory;                        // the block it is in
   uint SetMask;                        // the number of sets is a power of two

   uint Flags[(kMaxFlag - kMinFlag) / 32]; 

   sDonorCacheParams Params;
   // Donor statistics dynamic array of sDonorCacheStats structures.
   DonorStats  StatsByID;
   // Trait descriptions dynamic array of STraitDesc structures.
   TraitDescriptions TraitDescs;
};



#endif // __TRCACHE__H
