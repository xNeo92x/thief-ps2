#include <filestrm.h>
#include <filepath.h>
#include <lgassert.h>
#include <str.h>

#include <platform_io.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifdef DARK_PLATFORM_PS2
#include <malloc.h>
#include <platform_services.h>
#endif
#include <ps2zone.h>   // TEMP

#ifndef NO_DB_MEM
// Must be last header
#include <memall.h>
#include <dbmem.h>
#endif

///////////////////////////////////////////////////////////////////////////////
//
// CLASS: cFileStream
//

cFileStream::cFileStream(IStore* pStore)
	: m_pStorage{ pStore },
	m_pFile{ 0 },
	m_pFileSpec{ 0 },
	m_nLastPos{ 0 },
	m_nOpenCount{ 0 }
#ifdef DARK_PLATFORM_PS2
	, m_fd{ -1 },
	m_pBuf{ nullptr },
	m_nBufPos{ 0 },
	m_nBufLen{ 0 },
	m_nFdPos{ -1 },
	m_nSize{ -1 }
#endif
{
	if (m_pStorage)
		m_pStorage->AddRef();
}

///////////////////////////////////////

cFileStream::~cFileStream()
{
#ifdef DARK_PLATFORM_PS2
	if (m_fd >= 0)
	{
		char* pName;
		GetName(&pName);

		CriticalMsg1("Destroying stream %s that was not fully closed!", pName);
		Free(pName);

		close(m_fd);
		m_fd = -1;
	}
	free(m_pBuf);
	m_pBuf = nullptr;
#endif
	if (m_pFile)
	{
		char* pName;
		GetName(&pName);

		CriticalMsg1("Destroying stream %s that was not fully closed!", pName);
		Free(pName);

		fclose(m_pFile);
		m_pFile = nullptr;
	}

	if (m_pStorage)
	{
		m_pStorage->Release();
		m_pStorage = nullptr;
	}

	if (m_pFileSpec)
	{
		delete m_pFileSpec;
		m_pFileSpec = nullptr;
	}
}

///////////////////////////////////////

void cFileStream::SetName(const char* pName)
{
	if (!pName)
		return;

	if (m_pFileSpec)
	{
		delete m_pFileSpec;
		m_pFileSpec = nullptr;
	}

	if (m_pStorage)
		m_pFileSpec = new cFileSpec{ cFilePath{ m_pStorage->GetFullPathName() }, pName };
	else
		m_pFileSpec = new cFileSpec{ pName };
}

///////////////////////////////////////

#ifndef DARK_PLATFORM_PS2

BOOL cFileStream::Open()
{
	if (m_pFile)
	{
		++m_nOpenCount;
		return TRUE;
	}

	if (!m_pFileSpec)
		return FALSE;

	char* pFileName;
	GetName(&pFileName);

	PS2_ZONE_BEGIN(zo);   // TEMP
	m_pFile = PlatformFopen(pFileName, "rb");
	PS2_ZONE_END(zo, "fs:open");   // TEMP

	Free(pFileName);

	if (!m_pFile)
		return FALSE;

	m_nLastPos = 0;
	++m_nOpenCount;

	return TRUE;
}

///////////////////////////////////////

void cFileStream::Close()
{
	if (!m_pFile)
		return;

	--m_nOpenCount;

	if (m_nOpenCount == 0)
	{
		fclose(m_pFile);
		m_pFile = nullptr;
	}
}

///////////////////////////////////////

void cFileStream::GetName(char** ppName)
{
	cStr name{};

	m_pFileSpec->GetNameString(name, 0);
	*ppName = name.Detach();
}

///////////////////////////////////////

BOOL cFileStream::SetPos(long nPos)
{
	if (m_pFile)
	{
		// A seek costs an lseek through the IOP on the PS2 and drops
		// stdio's buffer; zip entries read in parts land where the file
		// already is. m_nLastPos follows every read.
		if (nPos == m_nLastPos)
			return TRUE;
		m_nLastPos = nPos;
		PS2_ZONE_BEGIN(zs);   // TEMP
		const BOOL ok = fseek(m_pFile, nPos, 0) == 0;
		PS2_ZONE_END(zs, "fs:seek");   // TEMP
		return ok;
	}

	return FALSE;
}

///////////////////////////////////////

long cFileStream::GetPos()
{
	if (m_pFile)
		return m_nLastPos;

	return 0;
}

///////////////////////////////////////

long cFileStream::ReadAbs(long nStartPos, long nEndPos, char* pBuf)
{
	if (!m_pFile)
		return -1;

	if (m_nLastPos != nStartPos && fseek(m_pFile, nStartPos, 0))
		return -1;

	auto pos = fread(pBuf, 1u, nEndPos - nStartPos + 1, m_pFile);
	m_nLastPos = static_cast<long>(pos) + nStartPos;

	return static_cast<long>(pos);
}

///////////////////////////////////////

long cFileStream::GetSize()
{
	if (m_pFile)
		return filelength(fileno(m_pFile));

	if (!m_pFileSpec)
		return -1;

	char* pFileName;
	GetName(&pFileName);

	// A file of our own: m_pFile must stay NULL here, or Open() would take
	// the closed FILE for an open one.
	FILE* pFile = PlatformFopen(pFileName, "rb");

	Free(pFileName);

	if (!pFile)
		return -1;

	auto nSize = filelength(fileno(pFile));
	fclose(pFile);

	return nSize;
}

///////////////////////////////////////

long cFileStream::Read(long nNumBytes, char* pBuf)
{
	if (!m_pFile || nNumBytes < 1)
		return -1;

	PS2_ZONE_BEGIN(zr);   // TEMP
	auto pos = fread(pBuf, 1, nNumBytes, m_pFile);
	PS2_ZONE_END(zr, "fs:read");   // TEMP
	m_nLastPos += static_cast<long>(pos);

	return static_cast<long>(pos);
}

///////////////////////////////////////

int16 cFileStream::Getc()
{
	if (!m_pFile)
		return -1;

	const int c = fgetc(m_pFile);
	if (c != EOF)
		++m_nLastPos;

	return c;
}

///////////////////////////////////////

void cFileStream::ReadBlocks(void* pBuf, long nSize, tStoreStreamBlockCallback callback, void* pCallbackData)
{
	if (!m_pFile)
		return;

	auto bDone = false;
	size_t nRead = 0;
	auto nBlockIx = 0;

	while (!bDone)
	{
		nRead = fread(pBuf, 1u, nSize, m_pFile);
		m_nLastPos += static_cast<long>(nRead);
		if (nRead < static_cast<size_t>(nSize))
			bDone = true;

		if (callback)
		{
			nSize = callback(pBuf, static_cast<long>(nRead), nBlockIx, pCallbackData);
			if (nSize < 1)
				bDone = true;
		}

		++nBlockIx;
	}
}

#else // DARK_PLATFORM_PS2

// Resource files (the .crf zip archives, sound alone ~170 MB) are read
// through a plain descriptor and own buffers instead of stdio. newlib's
// stdio used a 1 KB buffer (fileXio reports no st_blksize), so a 9 KB read
// became nine IOP calls, and every fseek asked fstat whether the file was a
// regular one: one more getstat through the IOP (~3 ms on the SSD) per
// seek. In the outdoor fight that was ~200 ms of waiting per second on the
// game thread. A seek now only moves the position, and the size is asked
// once.
//
// Every read the IOP gets starts at a multiple of kPs2Block in the file,
// asks for whole blocks and lands in 64-byte aligned memory. Build 367 read
// at any file offset straight into the caller's memory, and the data came
// back wrong (the main menu picture failed to inflate). With an unaligned
// EE buffer fileXio reads a head and a tail piece apart from the middle,
// and FatFs reads whole sectors straight into fileXio's buffer, behind the
// first partial sector; which of these broke was not isolated.
// Reads within one block come from the stream's own block buffer, longer
// ones through one shared bounce buffer, up to kPs2Bounce bytes per call.
static const long kPs2Block = 4096;
static const long kPs2Bounce = 32768;

alignas(64) static char s_ps2Bounce[kPs2Bounce];
static sPlatformMutex s_ps2BounceLock;

static void Ps2BounceLock()
{
	if (!s_ps2BounceLock.implementation)
		PlatformMutexInit(&s_ps2BounceLock);
	PlatformMutexLock(&s_ps2BounceLock);
}

BOOL cFileStream::Open()
{
	if (m_fd >= 0)
	{
		++m_nOpenCount;
		return TRUE;
	}

	if (!m_pFileSpec)
		return FALSE;

	char* pFileName;
	GetName(&pFileName);

	PS2_ZONE_BEGIN(zo);   // TEMP
	m_fd = PlatformOpen(pFileName, O_RDONLY);
	PS2_ZONE_END(zo, "fs:open");   // TEMP

	Free(pFileName);

	if (m_fd < 0)
		return FALSE;

	// Without a block buffer (out of memory) every read takes the bounce
	// buffer.
	if (!m_pBuf)
		m_pBuf = static_cast<char*>(memalign(64, kPs2Block));
	m_nBufPos = 0;
	m_nBufLen = 0;
	m_nFdPos = 0;
	m_nSize = -1;
	m_nLastPos = 0;
	++m_nOpenCount;

	return TRUE;
}

///////////////////////////////////////

void cFileStream::Close()
{
	if (m_fd < 0)
		return;

	--m_nOpenCount;

	if (m_nOpenCount == 0)
	{
		close(m_fd);
		m_fd = -1;
		free(m_pBuf);
		m_pBuf = nullptr;
		m_nBufLen = 0;
	}
}

///////////////////////////////////////

void cFileStream::GetName(char** ppName)
{
	cStr name{};

	m_pFileSpec->GetNameString(name, 0);
	*ppName = name.Detach();
}

///////////////////////////////////////

// nBytes at file offset nAt (a multiple of kPs2Block) into pDst (64-byte
// aligned). Returns the bytes read: fewer at the end of the file, -1 on
// an error.
long cFileStream::Ps2ReadAt(long nAt, char* pDst, long nBytes)
{
	if (m_nFdPos != nAt)
	{
		PS2_ZONE_BEGIN(zs);   // TEMP
		const off_t nPos = lseek(m_fd, nAt, SEEK_SET);
		PS2_ZONE_END(zs, "fs:seek");   // TEMP
		if (nPos != nAt)
		{
			m_nFdPos = -1;
			return -1;
		}
		m_nFdPos = nAt;
	}

	PS2_ZONE_BEGIN(zr);   // TEMP
	const int nRead = read(m_fd, pDst, nBytes);
	PS2_ZONE_END(zr, "fs:read");   // TEMP
	if (nRead < 0)
	{
		m_nFdPos = -1;
		return -1;
	}
	m_nFdPos += nRead;
	return nRead;
}

///////////////////////////////////////

long cFileStream::Ps2Read(char* pDst, long nBytes)
{
	long nDone = 0;
	while (nBytes > 0)
	{
		const long nOff = m_nLastPos - m_nBufPos;
		if (nOff >= 0 && nOff < m_nBufLen)
		{
			const long n = nBytes < m_nBufLen - nOff ? nBytes : m_nBufLen - nOff;
			memcpy(pDst, m_pBuf + nOff, n);
			pDst += n;
			nBytes -= n;
			nDone += n;
			m_nLastPos += n;
			continue;
		}

		const long nBlock = m_nLastPos & ~(kPs2Block - 1);
		const long nSkip = m_nLastPos - nBlock;

		if (m_pBuf && nSkip + nBytes <= kPs2Block)
		{
			m_nBufLen = 0;
			const long nRead = Ps2ReadAt(nBlock, m_pBuf, kPs2Block);
			if (nRead <= nSkip)
				break;
			m_nBufPos = nBlock;
			m_nBufLen = nRead;
			continue;
		}

		long nLen = (nSkip + nBytes + kPs2Block - 1) & ~(kPs2Block - 1);
		if (nLen > kPs2Bounce)
			nLen = kPs2Bounce;

		Ps2BounceLock();
		const long nRead = Ps2ReadAt(nBlock, s_ps2Bounce, nLen);
		long n = 0;
		if (nRead > nSkip)
		{
			n = nRead - nSkip < nBytes ? nRead - nSkip : nBytes;
			memcpy(pDst, s_ps2Bounce + nSkip, n);

			// Keep the block the next read starts in, so that reading on
			// costs no second IOP call for it.
			const long nNext = (nSkip + n) & ~(kPs2Block - 1);
			if (m_pBuf && nNext < nRead)
			{
				m_nBufLen = nRead - nNext < kPs2Block ? nRead - nNext : kPs2Block;
				memcpy(m_pBuf, s_ps2Bounce + nNext, m_nBufLen);
				m_nBufPos = nBlock + nNext;
			}
		}
		PlatformMutexUnlock(&s_ps2BounceLock);

		if (n <= 0)
			break;
		pDst += n;
		nBytes -= n;
		nDone += n;
		m_nLastPos += n;
	}
	return nDone;
}

///////////////////////////////////////

BOOL cFileStream::SetPos(long nPos)
{
	if (m_fd < 0 || nPos < 0)
		return FALSE;

	// The descriptor follows at the next read, and only if it must.
	m_nLastPos = nPos;
	return TRUE;
}

///////////////////////////////////////

long cFileStream::GetPos()
{
	return m_fd >= 0 ? m_nLastPos : 0;
}

///////////////////////////////////////

long cFileStream::ReadAbs(long nStartPos, long nEndPos, char* pBuf)
{
	if (m_fd < 0 || nStartPos < 0)
		return -1;

	m_nLastPos = nStartPos;
	return Ps2Read(pBuf, nEndPos - nStartPos + 1);
}

///////////////////////////////////////

long cFileStream::GetSize()
{
	if (m_fd >= 0)
	{
		if (m_nSize < 0)
		{
			const off_t nEnd = lseek(m_fd, 0, SEEK_END);
			m_nFdPos = nEnd >= 0 ? static_cast<long>(nEnd) : -1;
			m_nSize = nEnd >= 0 ? static_cast<long>(nEnd) : -1;
		}
		return m_nSize;
	}

	if (!m_pFileSpec)
		return -1;

	char* pFileName;
	GetName(&pFileName);
	const int fd = PlatformOpen(pFileName, O_RDONLY);
	Free(pFileName);

	if (fd < 0)
		return -1;

	const off_t nSize = lseek(fd, 0, SEEK_END);
	close(fd);
	return static_cast<long>(nSize);
}

///////////////////////////////////////

long cFileStream::Read(long nNumBytes, char* pBuf)
{
	if (m_fd < 0 || nNumBytes < 1)
		return -1;

	return Ps2Read(pBuf, nNumBytes);
}

///////////////////////////////////////

int16 cFileStream::Getc()
{
	unsigned char c;
	if (m_fd < 0 || Ps2Read(reinterpret_cast<char*>(&c), 1) != 1)
		return -1;
	return c;
}

///////////////////////////////////////

void cFileStream::ReadBlocks(void* pBuf, long nSize, tStoreStreamBlockCallback callback, void* pCallbackData)
{
	if (m_fd < 0)
		return;

	auto bDone = false;
	auto nBlockIx = 0;

	while (!bDone)
	{
		const long nRead = Ps2Read(static_cast<char*>(pBuf), nSize);
		if (nRead < nSize)
			bDone = true;

		if (callback)
		{
			nSize = callback(pBuf, nRead, nBlockIx, pCallbackData);
			if (nSize < 1)
				bDone = true;
		}

		++nBlockIx;
	}
}

#endif // DARK_PLATFORM_PS2

///////////////////////////////////////

ulong cFileStream::LastModified()
{
	return m_pFileSpec->GetModificationTime();
}
