/*
@Copyright Looking Glass Studios, Inc.
1996,1997,1998,1999,2000 Unpublished Work.
*/

// $Header: r:/t2repos/thief2/src/object/trcache.cpp,v 1.11 1999/05/19 16:06:33 mahk Exp $
#include <appagg.h>

#include <osystype.h>
#include <trcache_.h>
#include <objquery.h>
#include <osysbase.h>

#include <traitman.h>
#include <traitbas.h>

#include <stdint.h>
#include <string.h>
#include <mprintf.h>
#include <config.h>
#include <ps2zone.h>   // TEMP
#include <dynarray.h>

//
// INCLUDE THESE ABSOLUTLY LAST
//
#include <initguid.h>
#include <tcachiid.h>

// Must be last header
#include <dbmem.h>

////////////////////////////////////////////////////////////
// cDonorCache Implementation
//
//
//  clear_status clears the zeroth element of TraitDescriptions and DonorStats dynamic arrays.
//  A new element is appended to these arrays which start at element one in this application.
//
static void clear_stats(TraitDescriptions* Descriptions,
						DonorStats* IDStats)
{
   // Clear the trait descriptions status array.
   Descriptions->Append(NULL);  // Append a NULL pointer to the Descriptions array.
   Descriptions->SetSize(1);    // Set the Descriptions array size to one.
   // Clear the ID status array.
   sDonorCacheStats NullEntry;  // Create a dummy array entry into IDStats.
   memset(&NullEntry,0,sizeof(sDonorCacheStats));  // Clear the dummy entry.
   IDStats->Append(NullEntry); // Append the cleared entry to the IDStats array.
   IDStats->SetSize(1);        // Set the array size to one.
};

static sDonorCacheParams default_params =
{
   1024,    // max_entries
   0,       // flags
};

#ifdef DBG_ON
#define trSpew(x) do { if (Params.flags & kDonorCacheSpew) mprintf x; } while(0)
#else
#define trSpew(x)
#endif 


//------------------------------------------------------------
// Construction and Deconstruction
//

static sRelativeConstraint Constraints[] = 
{
   { kNullConstraint}
};


IMPLEMENT_AGGREGATION_SELF_DELETE(cDonorCache);


cDonorCache::cDonorCache(IUnknown* pOuter)
   : Table(NULL), 
     Memory(NULL), 
     SetMask(0), 
     Params(default_params)
{
   memset(Flags,0,sizeof(Flags)); 
   clear_stats(&TraitDescs, &StatsByID); // Clear the Trait description and ID stats arrays.
   Resize(Params.max_entries); 
   INIT_AGGREGATION_1(pOuter,IID_IDonorCache,this,kPriorityNormal,Constraints);
	
};

cDonorCache::~cDonorCache()
{
   delete [] Memory; 
}

//------------------------------------------------------------
// IDonorCache methods
//

//
// This method takes the trait description structure input 
// and attaches it to the new Trait ID. 
//
STDMETHODIMP_(TraitID) cDonorCache::NewTrait(const sTraitDesc* tDesc)
{
    StatsByID.Grow(1);  // Increase the statistics dynamic array by a cleared element
	ulong NextID = TraitDescs.Append(tDesc);  // Add the trait description to trait array
 	Assert_(TraitDescs.Size() == StatsByID.Size());  // Check for equivalent sizes
	Assert_(NextID <= 0xffff);  // It has to fit into the key of an entry
	return NextID;
}


////////////////////////////////////////

//
// May this object have entries at the moment?
//
inline BOOL cDonorCache::Usable(ObjID obj) const
{
   if (Table == NULL || (Params.flags & kDonorCacheLoading))
      return FALSE; 

   return OBJ_IS_ABSTRACT(obj) || (Params.flags & kDonorCachePermitConcrete); 
}

////////////////////////////////////////

STDMETHODIMP cDonorCache::SetDonor(ObjID obj, TraitID id, ObjID donor, ObjID thru)
{
   if (!Usable(obj))
      return S_FALSE; 

   Assert_(id < (TraitID)StatsByID.Size());  // Check for valid id

   sDonorEntry* set = Set(obj,id); 
   const uint key = Key(obj,id); 

   int i = 0; 
   while (i < kWays - 1 && set[i].key != key && set[i].key != 0)
      i++; 

   if (set[i].key == key)
      StatsByID[id].overwrites++;  // Add overwrites count to the particular ID
   else
   {
      StatsByID[id].adds++;
      if (set[i].key != 0)
         StatsByID[set[i].key & 0xffff].drops++; 
   }

   // The ones in front move back by one, over the old or the last entry
   for (; i > 0; i--)
      set[i] = set[i-1]; 

   set->key = key; 
   set->donor = (short)donor; 
   set->through = (short)thru; 

   if (HasFlag(obj))
      FlagWord(obj) |= FlagBit(obj); 

   trSpew(("Donor Cache Add: %d gets %d from  %d through %d\n",obj,id,donor,thru));
   return S_OK;
}

////////////////////////////////////////

STDMETHODIMP_(BOOL) cDonorCache::GetDonor(ObjID obj, TraitID trait, ObjID* donor, ObjID* thru)
{
   if (!Usable(obj))
      return FALSE; 

   Assert_(trait < (TraitID)StatsByID.Size());  // Check for valid id

   sDonorEntry* set = Set(obj,trait); 
   const uint key = Key(obj,trait); 

   for (int i = 0; i < kWays; i++)
   {
      if (set[i].key != key)
         continue; 

      const sDonorEntry found = set[i]; 
      for (; i > 0; i--)
         set[i] = set[i-1]; 
      *set = found; 

      *donor = found.donor;
      *thru = found.through;
      StatsByID[trait].hits++;  // Add hit count to the particular ID
      return TRUE;
   }

   trSpew(("Trait cached missed obj %d trait %d\n",obj,trait));
   StatsByID[trait].misses++;
   PS2_ZONE_COUNT("tc:miss", 1);   // TEMP
   return FALSE;
}

////////////////////////////////////////

STDMETHODIMP cDonorCache::Clear()
{
   trSpew(("Clearing Donor Cache\n"));
   DropAll(); 

   // Do we really want to clear this?  
   sDonorCacheStats zeroes; 
   memset(&zeroes,0,sizeof(zeroes)); 
   for (int i = 0; i < StatsByID.Size(); i++)
	   StatsByID[i] = zeroes; 

   return S_OK;
}

////////////////////////////////////////


STDMETHODIMP cDonorCache::Flush(ObjID obj, TraitID trait)
{
   if (obj == FLUSH_ALL_OBJS && trait == FLUSH_ALL_TRAITS)
   {
      DropAll(); 
      return S_OK; 
   }

   if (obj != FLUSH_ALL_OBJS && HasFlag(obj) && !(FlagWord(obj) & FlagBit(obj)))
      return S_OK; 

   if (trait != FLUSH_ALL_TRAITS)
   {
      Assert_(trait < (TraitID)StatsByID.Size());  // Check for valid id
      StatsByID[trait].flushes++;
   }

   // The sets in question: one for a single entry, one per trait for an 
   // object, all of them for a trait 
   uint first = 0; 
   uint count = NumSets(); 
   if (obj != FLUSH_ALL_OBJS && count > 0)
   {
      first = (uint)obj * 97; 
      if (trait != FLUSH_ALL_TRAITS)
      {
         first += (uint)trait; 
         count = 1; 
      }
      else if (count > (uint)TraitDescs.Size())
         count = TraitDescs.Size(); 
   }

   uint mask = 0;             // the parts of the key that have to match
   if (obj != FLUSH_ALL_OBJS)
      mask |= 0xffff0000; 
   if (trait != FLUSH_ALL_TRAITS)
      mask |= 0xffff; 
   const uint key = Key(obj,trait) & mask; 

   for (uint s = 0; s < count; s++)
   {
      sDonorEntry* set = Set(first + s); 
      for (int i = kWays - 1; i >= 0; i--)
         if ((set[i].key & mask) == key && set[i].key != 0)
            Drop(set,i); 
   }

   if (obj != FLUSH_ALL_OBJS && trait == FLUSH_ALL_TRAITS && HasFlag(obj))
      FlagWord(obj) &= ~FlagBit(obj); 

   return S_OK;
}

////////////////////////////////////////

STDMETHODIMP cDonorCache::FlushObjSet(IObjectQuery* q, TraitID trait)
{
   for (; !q->Done(); q->Next())
      Flush(q->Object(),trait);

   return S_OK;
}

////////////////////////////////////////

STDMETHODIMP cDonorCache::SetParams(const sDonorCacheParams* params)
{
   BOOL was_loading = Params.flags & kDonorCacheLoading; 
   BOOL resize = Params.max_entries != params->max_entries; 
   Params = *params;

   if (resize)
      Resize(Params.max_entries); 

   if (!was_loading && (Params.flags & kDonorCacheLoading))
      Flush(FLUSH_ALL_OBJS,FLUSH_ALL_TRAITS); 

   return S_OK;
}

STDMETHODIMP cDonorCache::GetParams(sDonorCacheParams* params)
{
   *params = Params;
   return S_OK;
}

//////////////////////////////////////////////////////////
//  This method sums all statstics that have been accumulated
//  separately into the trait statistics array and returns the total.
//////////////////////////////////////////////////////////
STDMETHODIMP cDonorCache::GetTotalStats(sDonorCacheStats* stats)
{
   int StatsSize = StatsByID.Size()-1;  // Get the ID status array size
   // Clear the stats output structure.
   memset(stats,0,sizeof(sDonorCacheStats));

   if (StatsSize)  // Get totals only if there are totals to get.
   {
	   for (int StatsIndex = 1; StatsIndex <= StatsSize; StatsIndex++)
	   {
			stats->adds+=StatsByID[StatsIndex].adds;
			stats->drops+=StatsByID[StatsIndex].drops;
			stats->hits+=StatsByID[StatsIndex].hits;
			stats->misses+=StatsByID[StatsIndex].misses;
			stats->overwrites+=StatsByID[StatsIndex].overwrites;
			stats->flushes+=StatsByID[StatsIndex].flushes;
	   }
   }

   return S_OK;
}

///////////////////////////////////////////////////////////
//  This method GetStatusByTrait uses the trait ID to index
//  into the DonorStats array. If the ID is valid, cache
//  statistics are copied into the stats location and S_OK
//  is returned.  S_FALSE is returned if the trait ID is invalid.
///////////////////////////////////////////////////////////

STDMETHODIMP cDonorCache::GetStatsByTrait(TraitID trait, sDonorCacheStats* stats)
{
   // Return a valid sDonorCacheStats value if the trait ID is valid.
   if (trait < (TraitID)StatsByID.Size()) // Check for an out of bounds trait ID.
   {
       memcpy(stats,&StatsByID[trait],sizeof(sDonorCacheStats));  // Save the match.
       return S_OK;
   }
   else
	   return S_FALSE;
}

////////////////////////////////////////////////////////////
//   This method GetByTraitName uses the name input parameter
//   as a search key into the TraitDescription dynamic array.
//   Once a match is found between the key and a name in the
//   array, the resulting array position is used as an index
//   into the DonorStats array where a valid stats item is
//   copied into the stats location.
////////////////////////////////////////////////////////////
STDMETHODIMP cDonorCache::GetByTraitName(const char* name, sDonorCacheStats* stats)
{
    // Get the size of the TraitDescriptions array.
    int DescSize = TraitDescs.Size()-1;
	if (DescSize)  // Search only if there are elements to be found.
	{
	    // Search for a name match between the key and TraitDescriptions array item.
	    for (int DynarrayIndex = 1; DynarrayIndex <= DescSize; DynarrayIndex++)
		{
		    if (!(strcmp(name, TraitDescs[DynarrayIndex]->name))) {
                memcpy(stats,&StatsByID[DynarrayIndex],sizeof(sDonorCacheStats));  // save the match.
			    return S_OK;
			}
		}
	}
   return S_FALSE;
}

////////////////////////////////////////////////////////////////////////////
// This method GetMaxID retrieves the current size of the trait status array.
// Assume that a zero size can be returned.
////////////////////////////////////////////////////////////////////////////
STDMETHODIMP cDonorCache::GetMaxID()
{
    ulong MaxID = StatsByID.Size()-1;  // get the size of the status array
	mprintf( "Largest ID is: %d\n",MaxID);
	return S_OK;
}

////////////////////////////////////////////////////////////////////////////
// This method GetStatEntries prints the current entry count in the cache.
////////////////////////////////////////////////////////////////////////////
STDMETHODIMP cDonorCache::GetCacheEntries()
{
   uint used = 0; 
   for (uint i = 0; i < NumSets() * kWays; i++)
      if (Table[i].key != 0)
         used++; 

	mprintf( "Current cache entries: %d of %d\n",used,NumSets() * kWays);
    return S_OK;
};


//------------------------------------------------------------
// Internals
//

//
// Make an empty table for up to this many entries
//
void cDonorCache::Resize(ulong entries)
{
   delete [] Memory; 
   Memory = NULL; 
   Table = NULL; 
   SetMask = 0; 

   if (entries >= kWays)
   {
      uint sets = 1; 
      while (sets * 2 * kWays <= entries)
         sets *= 2; 

      const uint line = kWays * sizeof(sDonorEntry); 
      Memory = new char[(sets + 1) * line]; 
      Table = (sDonorEntry*)(((uintptr_t)Memory + line - 1) & ~(uintptr_t)(line - 1)); 
      SetMask = sets - 1; 
   }

   DropAll(); 
}

//
// Drop entry i of a set
//
inline void cDonorCache::Drop(sDonorEntry* set, int i)
{
   StatsByID[set[i].key & 0xffff].drops++;
   for (; i < kWays - 1; i++)
      set[i] = set[i+1]; 
   set[i].key = 0; 
}

void cDonorCache::DropAll()
{
   if (Table)
      memset(Table,0,NumSets() * kWays * sizeof(sDonorEntry)); 
   memset(Flags,0,sizeof(Flags)); 
}


//------------------------------------------------------------
// Aggregate protocol
//

HRESULT cDonorCache::Init()
{
   // use config to initialize params
   sDonorCacheParams params;
   GetParams(&params);
   config_get_int("trait_cache_size",&params.max_entries);
   config_get_int("trait_cache_flags",&params.flags);
   SetParams(&params);

   return S_OK;
}

HRESULT cDonorCache::End()
{
   return S_OK;
}

////////////////////////////////////////////////////////////

void DonorCacheCreate(void)
{
   AutoAppIPtr_(Unknown,pAgg);
   new cDonorCache(pAgg); 
}
