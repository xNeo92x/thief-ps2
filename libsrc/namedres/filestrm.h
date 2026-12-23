#pragma once

#include <storeapi.h>
#include <filespec.h>
#include <cstdio>

#ifdef DARK_PLATFORM_PS2
// One descriptor of a file with its own position and read buffer.
struct sPs2Cursor
{
	int fd;
	char* pBuf;      // read buffer (nullptr: out of memory)
	long nBufPos;    // file offset of pBuf[0]
	long nBufLen;    // valid bytes in pBuf
	long nFdPos;     // where the descriptor's next read lands (-1: unknown)
	uint32 nSince;   // PlatformMilliseconds() when it came to this place
	uint32 nUsed;    // and of the last read
};
#endif

class cFileStream : public cCTUnaggregated<IStoreStream, &IID_IStoreStream, kCTU_Default>
{
public:
	cFileStream(IStore* pStore);
	~cFileStream();

	// OnFinalRelease

	void STDMETHODCALLTYPE SetName(const char* pName) override;
	BOOL STDMETHODCALLTYPE Open() override;
	void STDMETHODCALLTYPE Close() override;
	void STDMETHODCALLTYPE GetName(char** ppName) override;
	BOOL STDMETHODCALLTYPE SetPos(long nPos) override;
	long STDMETHODCALLTYPE GetPos() override;
	long STDMETHODCALLTYPE ReadAbs(long nStartPos, long nEndPos, char* pBuf) override;
	long STDMETHODCALLTYPE GetSize() override;
	long STDMETHODCALLTYPE Read(long nNumBytes, char* pBuf) override;
	int16 STDMETHODCALLTYPE Getc() override;
	void STDMETHODCALLTYPE ReadBlocks(void* pBuf, long nSize, tStoreStreamBlockCallback callback, void* pData) override;
	ulong STDMETHODCALLTYPE LastModified() override;

private:
	IStore* m_pStorage;
	FILE* m_pFile;
	cFileSpec* m_pFileSpec;
	long m_nLastPos;
	int m_nOpenCount;
#ifdef DARK_PLATFORM_PS2
	// PS2: descriptors and own read buffers instead of stdio (see
	// filestrm.cpp); m_pFile stays NULL. Every file has one cursor, the
	// sound archive gets more of them.
	enum { kPs2Cursors = 10 };
	BOOL Ps2IsOpen() const { return m_Cursors[0].fd >= 0; }
	long Ps2Read(char* pDst, long nBytes);
	long Ps2ReadAt(sPs2Cursor& c, long nAt, char* pDst, long nBytes);
	sPs2Cursor& Ps2PickCursor(long nPos);
	void Ps2AddCursors();
	sPs2Cursor m_Cursors[kPs2Cursors];
	bool m_bFast;       // the descriptors are Ps2FastOpen's
	int m_nCursors;     // cursors in use, 0 while closed
	long m_nBufSize;    // size of a cursor's buffer
	int m_nFarSeeks;    // of a big file, until its cursors were added
	long m_nSize;       // file size (-1: not asked yet)
#endif
};