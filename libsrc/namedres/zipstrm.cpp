#include <stdio.h>
#include <algorithm>

#include <zipstrm.h>
#include <zlib.h>
#ifdef DARK_PLATFORM_PS2
#include <stdlib.h>
#include <platform_services.h>
#endif

extern "C"
{
#include <blast.h>
}

///////////////////////////////////////////////////////////////////////////////
//
// CLASS: cNamedZipStream
//

cNamedZipStream::cNamedZipStream(const char* pName, uint32 nCompressedSize,
	uint32 nUncompressedSize, uint32 nHeaderOffset, uint16 nCompressionMethod)
	: cNamedStream{ pName, TRUE },
	m_nCompressedSize{ nCompressedSize },
	m_nUncompressedSize{ nUncompressedSize },
	m_nHeaderOffset{ nHeaderOffset },
	m_nCompressionMethod{ nCompressionMethod },
	m_nDataOffset{ 0 }
{
}

///////////////////////////////////////////////////////////////////////////////
//
// CLASS: cZipStream
//

cZipStream::cZipStream(IStore* pStore, cZipStorage* pMaster, cNamedZipStream* pInfo)
	: m_pStorage{ pStore },
	m_pMaster{ pMaster },
	m_pInfo{ pInfo },
	m_pFileSpec{ nullptr },
	m_nLastPos{ 0 },
	m_pData{ 0 },
	m_nOpenCount{ 0 }
{
	if (!m_pStorage)
		CriticalMsg("Creating Zip stream without a storage.");

	if (!m_pMaster)
		CriticalMsg("Creating Zip stream without a master.");

	if (!m_pInfo)
		CriticalMsg("Creating Zip stream without info.");

	m_pStorage->AddRef();
	m_pMaster->AddRef();
}

///////////////////////////////////////

cZipStream::~cZipStream()
{
	if (m_nOpenCount > 0)
	{
		char* pName = nullptr;
		GetName(&pName);
		Warning(("cZipStream: %s deleted without being fully Closed!\n", pName));
		Free(pName);
		Free(m_pData);
		m_nOpenCount = 0;
		m_pData = nullptr;
	}

	if (m_pStorage)
	{
		m_pStorage->Release();
		m_pStorage = nullptr;
	}

	if (m_pMaster)
	{
		m_pMaster->Release();
		m_pMaster = nullptr;
	}

	if (m_pFileSpec)
	{
		delete m_pFileSpec;
		m_pFileSpec = nullptr;
	}
}

///////////////////////////////////////

void cZipStream::SetName(const char* pName)
{
	if (!pName)
		CriticalMsg("Setting Zip stream name to null");

	if (m_pFileSpec)
	{
		delete m_pFileSpec;
		m_pFileSpec = nullptr;
	}

	if (m_pStorage)
	{
		cFilePath storePath{ m_pStorage->GetFullPathName() };
		m_pFileSpec = new cFileSpec{ storePath, pName };
	}
	else
	{
		m_pFileSpec = new cFileSpec{ pName };
	}
}

///////////////////////////////////////

struct sPkExplodeInfo
{
	IStoreStream* pSourceStream;
	unsigned char readBuffer[0x2000];
	char* pDest;
	const char* pDestLimit;
	ulong skip;
	int fComplete;
};

///////////////////////////////////////

unsigned int PkExplodeReader(void* param, unsigned char** buffer)
{
	auto* pInfo = reinterpret_cast<sPkExplodeInfo*>(param);

	if (!param || pInfo->fComplete)
		return 0;

	const auto size = pInfo->pSourceStream->Read(
		static_cast<int>(sizeof(pInfo->readBuffer)),
		reinterpret_cast<char*>(pInfo->readBuffer));
	if (size <= 0)
		return 0;

	*buffer = pInfo->readBuffer;
	return static_cast<unsigned>(size);
}

///////////////////////////////////////

int PkExplodeWriter(void* param, unsigned char* buffer, unsigned size)
{
	auto* pInfo = reinterpret_cast<sPkExplodeInfo*>(param);

	if (pInfo->skip)
	{
		const auto skipped = std::min<unsigned>(pInfo->skip, size);
		pInfo->skip -= skipped;
		buffer += skipped;
		size -= skipped;
	}

	const auto available = static_cast<size_t>(pInfo->pDestLimit - pInfo->pDest);
	const auto copied = std::min<size_t>(available, size);
	if (copied)
	{
		memcpy(pInfo->pDest, buffer, copied);
		pInfo->pDest += copied;
	}
	if (copied != size || pInfo->pDest == pInfo->pDestLimit)
	{
		pInfo->fComplete = 1;
		return 1;
	}
	return 0;
}

///////////////////////////////////////

int PkExplodeStreamToMem(IStoreStream* pSourceStream, void* pDest, int skip, int destMax)
{
	if (!destMax)
		destMax = 134217728;

	sPkExplodeInfo explodeInfo{};
	explodeInfo.pSourceStream = pSourceStream;
	explodeInfo.pDest = static_cast<char*>(pDest);
	explodeInfo.pDestLimit = static_cast<char*>(pDest) + destMax;
	explodeInfo.skip = skip;
	explodeInfo.fComplete = 0;

	auto result = blast(PkExplodeReader, &explodeInfo,
		PkExplodeWriter, &explodeInfo, nullptr, nullptr);
	if ((result != 0 && (result != 1 || !explodeInfo.fComplete)) ||
		explodeInfo.pDest > explodeInfo.pDestLimit)
	{
		CriticalMsg1("Expansion failed (%d)!", result);
		return 0;
	}

	return static_cast<int>(explodeInfo.pDest - static_cast<char*>(pDest));
}

///////////////////////////////////////

#ifdef DARK_PLATFORM_PS2
extern "C" unsigned long Ps2PurgeResourceCache(unsigned long nBytes);

// The heap is nearly full in a mission. Unpacking a resource from a .crf
// (the in-game menu's 272 KB SIM.PCX, for one) needs two buffers; when one
// can't be had, release unused cached resources and try again.
static void* ZipMalloc(size_t nBytes)
{
	void* p = Malloc(nBytes);
	for (int round = 0; !p && round < 3; ++round)
	{
		if (!Ps2PurgeResourceCache((nBytes + 0x10000) << round))
			break;
		p = Malloc(nBytes);
	}
	return p;
}
#else
#define ZipMalloc Malloc
#endif

#ifdef DARK_PLATFORM_PS2
// Resources in a .crf are deflated. Unpacking one took three buffers: all
// of its compressed data, a whole unpacked copy in the stream, and the
// loader's buffer that copy was then copied into (a 600 KB motion needed
// ~1.7 MB), and the two temporaries left holes between long-lived blocks.
// Now the compressed data comes through a static buffer, zlib's state and
// window come from a static arena, and a read of a whole resource from its
// start unpacks straight into the caller's buffer (cZipStream::Read).
static const int kZipIn = 16384;
alignas(64) static unsigned char s_zipIn[kZipIn];
alignas(16) static unsigned char s_zipArena[64 * 1024];
static unsigned s_zipArenaUsed;
static sPlatformMutex s_zipLock;

static voidpf ZipArenaAlloc(voidpf, uInt items, uInt size)
{
	const unsigned n = (static_cast<unsigned>(items) * size + 15u) & ~15u;
	if (s_zipArenaUsed + n <= sizeof(s_zipArena))
	{
		void* p = s_zipArena + s_zipArenaUsed;
		s_zipArenaUsed += n;
		return p;
	}
	printf("[zip] arena full, %u bytes from the heap\n", n);   // TEMP
	return malloc(n);
}

static void ZipArenaFree(voidpf, voidpf p)
{
	// Arena space is given back as a whole at the next unpack.
	if (static_cast<unsigned char*>(p) < s_zipArena || static_cast<unsigned char*>(p) >= s_zipArena + sizeof(s_zipArena))
		free(p);
}

int ZInflateStreamToMem(IStoreStream* pStream, int nStreamSize, void* pData, int nSize)
{
	if (nStreamSize <= 0 || nSize < 0)
		return 0;

	if (!s_zipLock.implementation)
		PlatformMutexInit(&s_zipLock);
	PlatformMutexLock(&s_zipLock);
	s_zipArenaUsed = 0;

	int actualRead = -1;
	int result = Z_DATA_ERROR;
	int nLeft = nStreamSize;
	z_stream stream{};
	stream.zalloc = ZipArenaAlloc;
	stream.zfree = ZipArenaFree;
	stream.next_out = static_cast<Bytef*>(pData);
	stream.avail_out = static_cast<uInt>(nSize);
	if (inflateInit2(&stream, -15) == Z_OK)
	{
		result = Z_OK;
		while (result == Z_OK)
		{
			if (stream.avail_in == 0)
			{
				if (nLeft <= 0)
					break;   // the data ended before the deflate stream did
				const long nRead = pStream->Read(nLeft < kZipIn ? nLeft : kZipIn, reinterpret_cast<char*>(s_zipIn));
				if (nRead <= 0)
				{
					printf("[zip] read failed at %d of %d compressed bytes (pos %ld)\n", nStreamSize - nLeft,
					       nStreamSize, (long)pStream->GetPos());   // TEMP
					break;
				}
				nLeft -= static_cast<int>(nRead);
				stream.next_in = s_zipIn;
				stream.avail_in = static_cast<uInt>(nRead);
			}
			result = inflate(&stream, Z_NO_FLUSH);
		}
		if (result == Z_STREAM_END)
			actualRead = static_cast<int>(stream.total_out);
		else
			printf("[zip] inflate %d bytes: result %d, out %lu of %d\n", nStreamSize, result,
			       (unsigned long)stream.total_out, nSize);   // TEMP
		inflateEnd(&stream);
	}
	PlatformMutexUnlock(&s_zipLock);
	return actualRead;
}
#else
int ZInflateStreamToMem(IStoreStream* pStream, int nStreamSize, void* pData, int nSize)
{
	if (nStreamSize <= 0 || nSize < 0)
		return 0;

	auto* inputBuffer = static_cast<unsigned char*>(ZipMalloc(nStreamSize));
	if (!inputBuffer)
	{
		printf("[zip] no memory for %d compressed bytes\n", nStreamSize);   // TEMP
		return -1;
	}

	int totalReadSize = 0;
	while (totalReadSize < nStreamSize)
	{
		const auto readSize = pStream->Read(nStreamSize - totalReadSize,
			reinterpret_cast<char*>(inputBuffer + totalReadSize));
		if (readSize <= 0)
		{
			printf("[zip] read %d of %d bytes failed at %d (pos %ld)\n", nStreamSize - totalReadSize,
			       nStreamSize, totalReadSize, (long)pStream->GetPos());   // TEMP
			Free(inputBuffer);
			return -1;
		}
		totalReadSize += readSize;
	}

	int actualRead = -1;
	z_stream stream{};
	stream.next_in = inputBuffer;
	stream.avail_in = static_cast<uInt>(nStreamSize);
	stream.next_out = static_cast<Bytef*>(pData);
	stream.avail_out = static_cast<uInt>(nSize);
	if (inflateInit2(&stream, -15) == Z_OK)
	{
		const auto result = inflate(&stream, Z_FINISH);
		if (result == Z_STREAM_END)
			actualRead = static_cast<int>(stream.total_out);
		else
			printf("[zip] inflate %d of %d bytes: result %d, out %lu of %d\n", nStreamSize, nStreamSize,
			       result, (unsigned long)stream.total_out, nSize);   // TEMP
		inflateEnd(&stream);
	}
	Free(inputBuffer);
	return actualRead;
}
#endif

#ifdef DARK_PLATFORM_PS2
// Unpacks the whole resource into pDst (its uncompressed size).
long cZipStream::Ps2Unpack(char* pDst)
{
	IStoreStream* pRealStream = m_pMaster->ReadyStreamAtData(m_pInfo->m_nHeaderOffset,
		&m_pInfo->m_nDataOffset, 0);
	if (!pRealStream)
	{
		CriticalMsg("Opening zip stream with no real stream!");
		return -1;
	}

	long nRealSize = -1;
	if (m_pInfo->m_nCompressionMethod == 8)
		nRealSize = ZInflateStreamToMem(pRealStream, m_pInfo->m_nCompressedSize, pDst,
			m_pInfo->m_nUncompressedSize);
	else if (m_pInfo->m_nCompressionMethod == 10)
		nRealSize = PkExplodeStreamToMem(pRealStream, pDst, 0, m_pInfo->m_nUncompressedSize);
	pRealStream->Release();

	if (nRealSize != static_cast<long>(m_pInfo->m_nUncompressedSize))
		CriticalMsg2("Zip stream: expected size of %u, got %d", m_pInfo->m_nUncompressedSize, (int)nRealSize);
	return nRealSize;
}

// The stream's own unpacked copy, for reads of a part of the resource.
BOOL cZipStream::Ps2NeedData()
{
	if (m_pData)
		return TRUE;
	if (!m_nOpenCount)
		return FALSE;
	m_pData = static_cast<char*>(ZipMalloc(m_pInfo->m_nUncompressedSize ? m_pInfo->m_nUncompressedSize : 1));
	if (!m_pData)
		return FALSE;
	if (Ps2Unpack(m_pData) != static_cast<long>(m_pInfo->m_nUncompressedSize))
	{
		Free(m_pData);
		m_pData = nullptr;
		return FALSE;
	}
	return TRUE;
}
#endif

///////////////////////////////////////

BOOL cZipStream::Open()
{
	IStoreStream* pRealStream = nullptr;

	if (m_pInfo->m_nCompressionMethod)
	{
#ifdef DARK_PLATFORM_PS2
		// Unpacked when it is read (Read, Ps2NeedData).
		if (!m_nOpenCount)
			m_nLastPos = 0;
		++m_nOpenCount;
		return TRUE;
#endif
		if (m_pData)
		{
			++m_nOpenCount;
			return TRUE;
		}

		m_pData = static_cast<char*>(ZipMalloc(m_pInfo->m_nUncompressedSize));
		if (!m_pData)
			return FALSE;

		pRealStream = m_pMaster->ReadyStreamAtData(m_pInfo->m_nHeaderOffset,
			&m_pInfo->m_nDataOffset, 0);
		if (!pRealStream)
			CriticalMsg("Opening zip stream with no real stream!");

		auto nRealSize = 0;
		if (m_pInfo->m_nCompressionMethod == 8)
			nRealSize = ZInflateStreamToMem(
				pRealStream,
				m_pInfo->m_nCompressedSize,
				m_pData,
				m_pInfo->m_nUncompressedSize);
		else if (m_pInfo->m_nCompressionMethod == 10)
			nRealSize = PkExplodeStreamToMem(pRealStream, m_pData, 0, m_pInfo->m_nUncompressedSize);

		if (nRealSize != m_pInfo->m_nUncompressedSize)
			CriticalMsg2("Zip stream: expected size of %u, got %d", m_pInfo->m_nUncompressedSize, nRealSize);
	}
	else
	{
		if (m_nOpenCount > 0)
		{
			++m_nOpenCount;
			return TRUE;
		}

		pRealStream = m_pMaster->ReadyStreamAtData(m_pInfo->m_nHeaderOffset,
			&m_pInfo->m_nDataOffset, 0);
		if (!pRealStream)
			CriticalMsg("Opening zip stream with no real stream!");
	}

	pRealStream->Release();
	m_nLastPos = 0;
	++m_nOpenCount;

	return TRUE;
}

///////////////////////////////////////

void cZipStream::Close()
{
	if (!m_nOpenCount)
		CriticalMsg("cZipStream closed more than opened");

	if (m_pInfo->m_nCompressionMethod)
	{
		--m_nOpenCount;
		if (!m_nOpenCount && m_pData)
		{
			Free(m_pData);
			m_pData = nullptr;
		}
	}
	else
	{
		--m_nOpenCount;
	}
}

///////////////////////////////////////

void cZipStream::GetName(char** ppName)
{
	cStr name{};
	m_pFileSpec->GetNameString(name);
	*ppName = name.Detach();;
}

///////////////////////////////////////

BOOL cZipStream::SetPos(long nPos)
{
	if (!m_nOpenCount)
		return FALSE;

	if (nPos < 0 || static_cast<uint32>(nPos) >= m_pInfo->m_nUncompressedSize)
		return FALSE;

	m_nLastPos = nPos;
	return TRUE;
}

///////////////////////////////////////

long cZipStream::GetPos()
{
	if (m_nOpenCount)
		return m_nLastPos;
	else
		return -1;
}

///////////////////////////////////////

long cZipStream::ReadAbs(long nStartPos, long nEndPos, char* pBuf)
{
	if (m_nOpenCount && SetPos(nStartPos))
		return Read(nEndPos - nStartPos, pBuf);

	return -1;
}

///////////////////////////////////////

long cZipStream::GetSize()
{
	return static_cast<long>(m_pInfo->m_nUncompressedSize);
}

///////////////////////////////////////

long cZipStream::Read(long nNumBytes, char* pBuf)
{
	// A caller whose buffer allocation failed (out of memory) must not
	// make us write through a null pointer.
	if (!m_nOpenCount || !pBuf)
		return -1;

	if (nNumBytes < 1)
		return -1;

	auto nBytesLeft = static_cast<long>(m_pInfo->m_nUncompressedSize) - m_nLastPos;
	if (nBytesLeft <= 0)
		return -1;

	if (nNumBytes > nBytesLeft)
		nNumBytes = static_cast<long>(m_pInfo->m_nUncompressedSize) - m_nLastPos;

	if (m_pInfo->m_nCompressionMethod)
	{
#ifdef DARK_PLATFORM_PS2
		// The whole resource from its start (resources loaded by the
		// default loader): straight into the caller's buffer.
		if (!m_pData && m_nLastPos == 0 && nNumBytes == static_cast<long>(m_pInfo->m_nUncompressedSize))
		{
			if (Ps2Unpack(pBuf) != nNumBytes)
				return -1;
			m_nLastPos = nNumBytes;
			return nNumBytes;
		}
		if (!Ps2NeedData())
			return -1;
#endif
		if (!m_pData)
			return -1;

		memmove(pBuf, &m_pData[m_nLastPos], nNumBytes);
	}
	else
	{
		// Positioned at our read position in one seek (none when the
		// archive is already there, as for a sound streamed in parts).
		auto pRealStream = m_pMaster->ReadyStreamAtData(m_pInfo->m_nHeaderOffset,
			&m_pInfo->m_nDataOffset, m_nLastPos);
		if (!pRealStream)
			CriticalMsg("Opening zip stream with no real stream!");

		auto size = pRealStream->Read(nNumBytes, pBuf);

		pRealStream->Release();
		if (size != nNumBytes)
			CriticalMsg("Read failed to get the right number of bytes.");
	}

	m_nLastPos += nNumBytes;
	return nNumBytes;
}

///////////////////////////////////////

short cZipStream::Getc()
{
	if (m_pInfo->m_nCompressionMethod)
	{
#ifdef DARK_PLATFORM_PS2
		if (m_nOpenCount && !Ps2NeedData())
			return -1;
#endif
		if (m_pData && m_nOpenCount && m_nLastPos >= 0 &&
			static_cast<uint32>(m_nLastPos) < m_pInfo->m_nUncompressedSize)
			return static_cast<unsigned char>(m_pData[m_nLastPos++]);
		else
			return -1;
	}

	char c{};
	if (m_nOpenCount && Read(1, &c) == 1)
		return static_cast<unsigned char>(c);

	return -1;
}

///////////////////////////////////////

void cZipStream::ReadBlocks(void* pBuf, long nSize, tStoreStreamBlockCallback callback, void* pCallbackData)
{
	CriticalMsg("cZipStream::ReadBlocks Not implemented.");
#ifdef DARK_PLATFORM_PS2
	if (m_pInfo->m_nCompressionMethod && !Ps2NeedData())
		return;
#endif
	auto nBlockIx = 0;
	auto* p = &m_pData[m_nLastPos];
	auto* pEnd = &m_pData[m_pInfo->m_nUncompressedSize];

	if (!m_pData || !m_nOpenCount || !callback)
		return;

	while (p < pEnd)
	{
		auto nRead = (p + nSize) < pEnd ? nSize : pEnd - p;
		memmove(pBuf, p, nRead);
		p += nRead;

		nSize = callback(pBuf, static_cast<long>(nRead), nBlockIx, pCallbackData);
		if (nSize < 1)
			break;

		++nBlockIx;
	}

	m_nLastPos = static_cast<long>(p - m_pData);
}

///////////////////////////////////////

ulong cZipStream::LastModified()
{
	return m_pMaster->LastModified();
}

///////////////////////////////////////

