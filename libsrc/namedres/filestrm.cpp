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
	, m_bFast{ false },
	m_nCursors{ 0 },
	m_nBufSize{ 0 },
	m_nFarSeeks{ 0 },
	m_nSize{ -1 }
#endif
{
#ifdef DARK_PLATFORM_PS2
	for (auto& c : m_Cursors)
		c = sPs2Cursor{ -1, nullptr, 0, 0, -1, 0, 0 };
#endif
	if (m_pStorage)
		m_pStorage->AddRef();
}

///////////////////////////////////////

cFileStream::~cFileStream()
{
#ifdef DARK_PLATFORM_PS2
	if (Ps2IsOpen())
	{
		char* pName;
		GetName(&pName);

		CriticalMsg1("Destroying stream %s that was not fully closed!", pName);
		Free(pName);

		m_nOpenCount = 1;
		Close();
	}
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
// Reads within one block come from the cursor's own buffer, longer ones
// through one shared bounce buffer, up to kPs2Bounce bytes per call.
static const long kPs2Block = 4096;
static const long kPs2Bounce = 32768;

alignas(64) static char s_ps2Bounce[kPs2Bounce];
static sPlatformMutex s_ps2BounceLock;

// The sound archive (snd.crf, ~170 MB) is read at several places at once:
// each streamed sound continues where it was, and other sounds are loaded
// in between. FatFs follows the file's cluster chain on a seek, from the
// current cluster when going forward and from the first one when going
// back, so with a single descriptor nearly every read cost 5-16 ms (run
// 328: 64-283 ms of seeks per second outdoors). Such a file gets several
// descriptors ("cursors"): a sound that reads on finds one standing at its
// place, and a new position takes the unused one with the shortest way.
static const long kPs2BigFile = 64L << 20;     // files that get more cursors
static const long kPs2FarSeek = 1L << 20;
static const int kPs2FarSeeks = 8;             // so many seeks first (mounting takes 2)
static const int kPs2SpareFiles = 3;           // descriptors left for other files
static const uint32 kPs2StreamMs = 700;        // a stream comes back sooner than this
static const uint32 kPs2NewMs = 150;           // and to a new cursor within this
static const long kPs2CursorBuf = 8192;

alignas(64) static char s_ps2CursorBufs[10][kPs2CursorBuf];
static cFileStream* s_pPs2CursorOwner;         // the one big file

// Archives of this size and more are opened through the IOP module fastfile
// (platform_ps2.cpp), where a seek costs one short IOP call however far it
// goes. Without the module they stay with the file system driver.
static const long kPs2FastFile = 1L << 20;

extern "C" int Ps2FastOpen(const char* path);
extern "C" int Ps2FastRead(int fd, void* buffer, int size);
extern "C" int Ps2FastSeek(int fd, int offset, int whence);
extern "C" int Ps2FastClose(int fd);

static int Ps2FdOpen(bool bFast, const char* pName)
{
	return bFast ? Ps2FastOpen(pName) : PlatformOpen(pName, O_RDONLY);
}

static long Ps2FdSeek(bool bFast, int fd, long nAt, int whence)
{
	return bFast ? Ps2FastSeek(fd, nAt, whence) : static_cast<long>(lseek(fd, nAt, whence));
}

static int Ps2FdRead(bool bFast, int fd, char* pDst, long nBytes)
{
	return bFast ? Ps2FastRead(fd, pDst, nBytes) : read(fd, pDst, nBytes);
}

static void Ps2FdClose(bool bFast, int fd)
{
	if (bFast)
		Ps2FastClose(fd);
	else
		close(fd);
}

// TEMP: seek statistics, printed by the [mem] census.
static unsigned s_fsSeeks, s_fsReads, s_fsBufHits, s_fsWalkMB, s_fsBytes;
static long long s_fsWalk;

extern "C" void Ps2FsReport(void)
{
	s_fsWalkMB = static_cast<unsigned>(s_fsWalk >> 20);
	printf("[fs] reads=%u bytes=%uK bufhits=%u seeks=%u walked=%uMB\n", s_fsReads, s_fsBytes >> 10,
	       s_fsBufHits, s_fsSeeks, s_fsWalkMB);
	s_fsSeeks = s_fsReads = s_fsBufHits = s_fsBytes = 0;
	s_fsWalk = 0;
}

// 0: free, 1: just read, a new stream may come back, 2: a stream reads on.
static int Ps2CursorUse(const sPs2Cursor& c, uint32 nNow)
{
	const uint32 nAge = nNow - c.nUsed;
	if (c.nUsed - c.nSince >= 20 && nAge < kPs2StreamMs)
		return 2;
	return nAge < kPs2NewMs ? 1 : 0;
}

// What a seek costs, in bytes whose clusters are followed.
static long Ps2SeekWay(const sPs2Cursor& c, long nAt)
{
	return c.nFdPos >= 0 && nAt >= c.nFdPos ? nAt - c.nFdPos : nAt;
}

static void Ps2BounceLock()
{
	if (!s_ps2BounceLock.implementation)
		PlatformMutexInit(&s_ps2BounceLock);
	PlatformMutexLock(&s_ps2BounceLock);
}

BOOL cFileStream::Open()
{
	if (Ps2IsOpen())
	{
		++m_nOpenCount;
		return TRUE;
	}

	if (!m_pFileSpec)
		return FALSE;

	char* pFileName;
	GetName(&pFileName);

	PS2_ZONE_BEGIN(zo);   // TEMP
	int fd = PlatformOpen(pFileName, O_RDONLY);
	long nSize = -1;
	m_bFast = false;
	if (fd >= 0)
	{
		nSize = Ps2FdSeek(false, fd, 0, SEEK_END);
		const int fast = nSize >= kPs2FastFile ? Ps2FastOpen(pFileName) : -1;
		if (fast >= 0)
		{
			close(fd);
			fd = fast;
			m_bFast = true;
		}
	}
	PS2_ZONE_END(zo, "fs:open");   // TEMP

	Free(pFileName);

	if (fd < 0)
		return FALSE;

	// Without a block buffer (out of memory) every read takes the bounce
	// buffer.
	m_Cursors[0] = sPs2Cursor{ fd, static_cast<char*>(memalign(64, kPs2Block)), 0, 0,
	                           m_bFast ? 0 : nSize >= 0 ? nSize : -1, 0, 0 };
	m_nCursors = 1;
	m_nBufSize = kPs2Block;
	m_nFarSeeks = 0;
	m_nSize = nSize;
	m_nLastPos = 0;
	++m_nOpenCount;

	return TRUE;
}

///////////////////////////////////////

// Opens the further cursors of a big file. How many files the driver can
// hold open is not documented, so spare ones are opened first and closed
// again at the end: that many stay free for other files.
void cFileStream::Ps2AddCursors()
{
	if (s_pPs2CursorOwner)
		return;
	s_pPs2CursorOwner = this;

	char* pFileName;
	GetName(&pFileName);

	int spare[kPs2SpareFiles];
	int nSpare = 0;
	while (nSpare < kPs2SpareFiles && (spare[nSpare] = Ps2FdOpen(m_bFast, pFileName)) >= 0)
		++nSpare;

	free(m_Cursors[0].pBuf);
	m_Cursors[0].pBuf = s_ps2CursorBufs[0];
	m_Cursors[0].nBufLen = 0;
	m_nBufSize = kPs2CursorBuf;

	while (nSpare == kPs2SpareFiles && m_nCursors < kPs2Cursors)
	{
		const int fd = Ps2FdOpen(m_bFast, pFileName);
		if (fd < 0)
			break;
		m_Cursors[m_nCursors] = sPs2Cursor{ fd, s_ps2CursorBufs[m_nCursors], 0, 0, 0, 0, 0 };
		++m_nCursors;
	}

	printf("[fs] %s: %d cursors, %d spare descriptors%s\n", pFileName, m_nCursors, nSpare,
	       m_bFast ? ", fast" : "");   // TEMP
	while (nSpare > 0)
		Ps2FdClose(m_bFast, spare[--nSpare]);
	Free(pFileName);
}

///////////////////////////////////////

// The cursor to read nPos with.
sPs2Cursor& cFileStream::Ps2PickCursor(long nPos)
{
	if (m_nCursors < 2)
		return m_Cursors[0];

	const uint32 nNow = PlatformMilliseconds();
	const long nBlock = nPos & ~(kPs2Block - 1);
	sPs2Cursor* pBest = nullptr;

	// One that has the bytes, or whose next read lands there.
	for (int i = 0; i < m_nCursors && !pBest; ++i)
		if (nPos >= m_Cursors[i].nBufPos && nPos - m_Cursors[i].nBufPos < m_Cursors[i].nBufLen)
			pBest = &m_Cursors[i];
	for (int i = 0; i < m_nCursors && !pBest; ++i)
		if (m_Cursors[i].nFdPos == nBlock)
			pBest = &m_Cursors[i];

	// Else the shortest way among those no stream is using. If streams use
	// all of them, the one read last: they read in turn, so taking the
	// oldest would make every one of them seek.
	if (!pBest)
	{
		int nBestUse = 0;
		long nBestWay = 0;
		for (int i = 0; i < m_nCursors; ++i)
		{
			sPs2Cursor& c = m_Cursors[i];
			const int nUse = Ps2CursorUse(c, nNow);
			const long nWay = nUse == 2 ? static_cast<long>(nNow - c.nUsed) : Ps2SeekWay(c, nBlock);
			if (!pBest || nUse < nBestUse || (nUse == nBestUse && nWay < nBestWay))
			{
				pBest = &c;
				nBestUse = nUse;
				nBestWay = nWay;
			}
		}
		pBest->nSince = nNow;
	}

	pBest->nUsed = nNow;
	return *pBest;
}

///////////////////////////////////////

void cFileStream::Close()
{
	if (!Ps2IsOpen())
		return;

	--m_nOpenCount;

	if (m_nOpenCount == 0)
	{
		if (s_pPs2CursorOwner == this)
			s_pPs2CursorOwner = nullptr;   // its buffers are the static ones
		else
			free(m_Cursors[0].pBuf);
		for (int i = 0; i < m_nCursors; ++i)
		{
			Ps2FdClose(m_bFast, m_Cursors[i].fd);
			m_Cursors[i] = sPs2Cursor{ -1, nullptr, 0, 0, -1, 0, 0 };
		}
		m_nCursors = 0;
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
// aligned) with cursor c. Returns the bytes read: fewer at the end of the
// file, -1 on an error.
long cFileStream::Ps2ReadAt(sPs2Cursor& c, long nAt, char* pDst, long nBytes)
{
	if (c.nFdPos != nAt)
	{
		s_fsSeeks++;   // TEMP
		if (!m_bFast)
			s_fsWalk += Ps2SeekWay(c, nAt);   // TEMP
		PS2_ZONE_BEGIN(zs);   // TEMP
		const long nPos = Ps2FdSeek(m_bFast, c.fd, nAt, SEEK_SET);
		PS2_ZONE_END(zs, "fs:seek");   // TEMP
		if (nPos != nAt)
		{
			c.nFdPos = -1;
			return -1;
		}
		c.nFdPos = nAt;
	}

	PS2_ZONE_BEGIN(zr);   // TEMP
	const int nRead = Ps2FdRead(m_bFast, c.fd, pDst, nBytes);
	PS2_ZONE_END(zr, "fs:read");   // TEMP
	s_fsReads++;   // TEMP
	if (nRead < 0)
	{
		c.nFdPos = -1;
		return -1;
	}
	s_fsBytes += nRead;   // TEMP
	c.nFdPos += nRead;
	return nRead;
}

///////////////////////////////////////

long cFileStream::Ps2Read(char* pDst, long nBytes)
{
	long nDone = 0;
	while (nBytes > 0)
	{
		sPs2Cursor* pCur = &Ps2PickCursor(m_nLastPos);
		const long nOff = m_nLastPos - pCur->nBufPos;
		if (nOff >= 0 && nOff < pCur->nBufLen)
		{
			const long n = nBytes < pCur->nBufLen - nOff ? nBytes : pCur->nBufLen - nOff;
			memcpy(pDst, pCur->pBuf + nOff, n);
			s_fsBufHits++;   // TEMP
			pDst += n;
			nBytes -= n;
			nDone += n;
			m_nLastPos += n;
			continue;
		}

		const long nBlock = m_nLastPos & ~(kPs2Block - 1);
		const long nSkip = m_nLastPos - nBlock;

		// All archives are mounted by the time a big one was read in this
		// many places.
		if (m_nCursors == 1 && m_nSize >= kPs2BigFile && m_nFarSeeks < kPs2FarSeeks &&
			(nBlock < pCur->nFdPos || nBlock - pCur->nFdPos >= kPs2FarSeek) &&
			++m_nFarSeeks == kPs2FarSeeks)
		{
			Ps2AddCursors();
			continue;
		}
		sPs2Cursor& c = *pCur;

		if (c.pBuf && nSkip + nBytes <= m_nBufSize)
		{
			c.nBufLen = 0;
			const long nRead = Ps2ReadAt(c, nBlock, c.pBuf, m_nBufSize);
			if (nRead <= nSkip)
				break;
			c.nBufPos = nBlock;
			c.nBufLen = nRead;
			continue;
		}

		long nLen = (nSkip + nBytes + kPs2Block - 1) & ~(kPs2Block - 1);
		if (nLen > kPs2Bounce)
			nLen = kPs2Bounce;

		Ps2BounceLock();
		const long nRead = Ps2ReadAt(c, nBlock, s_ps2Bounce, nLen);
		long n = 0;
		if (nRead > nSkip)
		{
			n = nRead - nSkip < nBytes ? nRead - nSkip : nBytes;
			memcpy(pDst, s_ps2Bounce + nSkip, n);

			// Keep the block the next read starts in, so that reading on
			// costs no second IOP call for it.
			const long nNext = (nSkip + n) & ~(kPs2Block - 1);
			if (c.pBuf && nNext < nRead)
			{
				c.nBufLen = nRead - nNext < m_nBufSize ? nRead - nNext : m_nBufSize;
				memcpy(c.pBuf, s_ps2Bounce + nNext, c.nBufLen);
				c.nBufPos = nBlock + nNext;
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
	if (!Ps2IsOpen() || nPos < 0)
		return FALSE;

	// The descriptor follows at the next read, and only if it must.
	m_nLastPos = nPos;
	return TRUE;
}

///////////////////////////////////////

long cFileStream::GetPos()
{
	return Ps2IsOpen() ? m_nLastPos : 0;
}

///////////////////////////////////////

long cFileStream::ReadAbs(long nStartPos, long nEndPos, char* pBuf)
{
	if (!Ps2IsOpen() || nStartPos < 0)
		return -1;

	m_nLastPos = nStartPos;
	return Ps2Read(pBuf, nEndPos - nStartPos + 1);
}

///////////////////////////////////////

long cFileStream::GetSize()
{
	if (Ps2IsOpen())
	{
		if (m_nSize < 0)
		{
			const long nEnd = Ps2FdSeek(m_bFast, m_Cursors[0].fd, 0, SEEK_END);
			m_Cursors[0].nFdPos = nEnd >= 0 ? nEnd : -1;
			m_nSize = nEnd >= 0 ? nEnd : -1;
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
	if (!Ps2IsOpen() || nNumBytes < 1)
		return -1;

	return Ps2Read(pBuf, nNumBytes);
}

///////////////////////////////////////

int16 cFileStream::Getc()
{
	unsigned char c;
	if (!Ps2IsOpen() || Ps2Read(reinterpret_cast<char*>(&c), 1) != 1)
		return -1;
	return c;
}

///////////////////////////////////////

void cFileStream::ReadBlocks(void* pBuf, long nSize, tStoreStreamBlockCallback callback, void* pCallbackData)
{
	if (!Ps2IsOpen())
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
