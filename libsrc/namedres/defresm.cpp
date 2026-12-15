#include "defresm.h"
#ifdef DARK_PLATFORM_PS2
#include <stdio.h>
#include <appagg.h>
#include <cacheapi.h>
#endif

#ifndef NO_DB_MEM
// Must be last header
#include <memall.h>
#include <dbmem.h>
#endif

#ifdef DARK_PLATFORM_PS2
// Drops least recently used cached resources (images, sounds, models that
// nothing has locked) for callers that allocate with plain malloc, such as
// the texture converter. Returns the number of bytes released.
extern "C" unsigned long Ps2PurgeResourceCache(unsigned long nBytes)
{
	ISharedCache* pCache = AppGetObj(ISharedCache);
	if (!pCache)
		return 0;
	const unsigned long freed = pCache->Purge(nBytes);
	pCache->Release();
	return freed;
}
#endif

void* cDefResMem::ResMalloc(ulong nNumBytes)
{
#ifdef DARK_PLATFORM_PS2
	// The PS2 has 32 MB and no paging. The engine's allocator cap, which
	// purges unused cached resources before the heap runs out, is not in
	// use (Malloc is plain malloc), so the cache grows until malloc fails.
	// On failure, purge least recently used resources and retry.
	void* p = Malloc(nNumBytes);
	if (p)
		return p;
	ISharedCache* pCache = AppGetObj(ISharedCache);
	if (!pCache)
		return nullptr;
	sCacheState state;
	pCache->GetState(&state);
	printf("[res] out of memory for %lu bytes, cache holds %lu bytes in %lu items\n",
	       nNumBytes, state.nBytes, state.nItems);
	for (ulong want = nNumBytes + 256 * 1024; !p; want *= 2)
	{
		const ulong freed = pCache->Purge(want);
		p = Malloc(nNumBytes);
		if (!freed)
			break;
	}
	pCache->Release();
	return p;
#else
	return Malloc(nNumBytes);
#endif
}

void cDefResMem::ResFree(void* pData)
{
	Free(pData);
}

ulong cDefResMem::GetSize(void* pData)
{
	return static_cast<ulong>(MSize(pData));
}
