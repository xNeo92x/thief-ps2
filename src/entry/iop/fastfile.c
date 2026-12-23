/*
 * fastfile: read-only access to big files without FAT seeks (IOP module).
 *
 * FatFs finds a position in a file by following the file's cluster chain,
 * from its first cluster when going back. On the SSD that costs ~22 ms per
 * 100 MB, and the game thread waited for it on nearly every new sound
 * (snd.crf has ~170 MB).
 *
 * This module adds the iomanX device "fast:". Opening
 * "fast:mass0:/THIEF/RES/SND.CRF" asks the file system driver once where the
 * file's pieces lie on the drive; from then on the sectors are read from the
 * block device directly, and a seek only sets a number.
 *
 * Nothing is ever written. All calls come from the fileXio server's thread,
 * as those of the file system driver do, so the drive never gets two
 * requests at once (ata_bd has no lock of its own).
 */

#ifndef FASTFILE_TEST   // the PC test brings its own versions of these
#include <bdm.h>
#include <errno.h>
#include <iomanX.h>
#include <irx.h>
#include <loadcore.h>
#include <stdio.h>
#include <sysclib.h>
#include <sysmem.h>
#include <usbhdfsd-common.h>

IRX_ID("fastfile", 1, 1);
#endif

#define FF_FILES      8       // different files at a time
#define FF_OPENS      32      // descriptors at a time (iomanX's own limit)
#define FF_NAME       128
#define FF_MAX_FRAGS  2048
#define FF_MAX_SECTOR 4096
#define FF_DEVICES    20      // as many as bdm knows
#define FF_TRIES      3

typedef struct
{
	int users;                  // descriptors on it, 0: slot is free
	u32 size;                   // bytes
	u32 shift;                  // the sector size is 1 << shift
	struct block_device *bd;    // the drive itself, not the partition
	int nfrags;
	// The pieces in file order. "count" is changed to the sector of the
	// file at which the piece ends.
	bd_fragment_t *frags;
	char name[FF_NAME];
} ff_file;

typedef struct
{
	ff_file *file;              // NULL: free
	u32 pos;
} ff_open_file;

static ff_file g_files[FF_FILES];
static ff_open_file g_opens[FF_OPENS];

// For the parts of a sector; a word array, for the drive's DMA.
static u32 g_sector[FF_MAX_SECTOR / 4];
static int g_sectorValid;       // it holds sector g_sectorAt of g_sectorFile
static ff_file *g_sectorFile;
static u32 g_sectorAt;

static struct block_device *find_drive(const char *name, unsigned int nr)
{
	struct block_device *list[FF_DEVICES];
	int i;

	memset(list, 0, sizeof(list));
	bdm_get_bd(list, FF_DEVICES);
	for (i = 0; i < FF_DEVICES; i++)
		if (list[i] && list[i]->parNr == 0 && list[i]->devNr == nr &&
			list[i]->name && strcmp(list[i]->name, name) == 0)
			return list[i];
	return NULL;
}

// A USB stick can be pulled out; its device is gone then.
static int drive_is_there(struct block_device *bd)
{
	struct block_device *list[FF_DEVICES];
	int i;

	memset(list, 0, sizeof(list));
	bdm_get_bd(list, FF_DEVICES);
	for (i = 0; i < FF_DEVICES; i++)
		if (list[i] == bd)
			return 1;
	return 0;
}

// "count" sectors of the file from its sector "at" on. 0 or an error.
static int read_sectors(const ff_file *f, u32 at, u8 *dst, u32 count)
{
	while (count > 0)
	{
		int lo = 0, hi = f->nfrags;     // the piece with sector "at"
		u32 first, n;
		u64 where;
		int tries;

		while (lo < hi)
		{
			const int mid = (lo + hi) >> 1;
			if (f->frags[mid].count <= at)
				lo = mid + 1;
			else
				hi = mid;
		}
		if (lo == f->nfrags)
			return -EIO;

		first = lo ? f->frags[lo - 1].count : 0;
		n = f->frags[lo].count - at;
		if (n > count)
			n = count;
		if (n > 0x7fff)
			n = 0x7fff;
		where = f->frags[lo].sector + (at - first);

		for (tries = 0; f->bd->read(f->bd, where, dst, (u16)n) != (int)n;)
			if (++tries == FF_TRIES)
				return -EIO;

		at += n;
		dst += n << f->shift;
		count -= n;
	}
	return 0;
}

static void drop_file(ff_file *f)
{
	if (f->frags)
		FreeSysMemory(f->frags);
	if (g_sectorFile == f)
		g_sectorValid = 0;
	memset(f, 0, sizeof(*f));
}

// Compares one sector as the file system driver reads it with ours.
static int check_sector(const ff_file *f, int fd, u32 at, u8 *theirs, u8 *ours)
{
	const u32 pos = at << f->shift;
	u32 n = 1u << f->shift;

	if (n > f->size - pos)
		n = f->size - pos;
	if (iomanX_lseek(fd, pos, 0) != (int)pos || iomanX_read(fd, theirs, n) != (int)n)
		return -EIO;
	if (read_sectors(f, at, ours, 1) != 0)
		return -EIO;
	return memcmp(theirs, ours, n) == 0 ? 0 : -EIO;
}

// Asks the file system driver for the file's pieces.
static int map_file(ff_file *f, int fd)
{
	char drive[16];
	unsigned int nr = 0;
	int bytes, i, res;
	u32 sum, sectors, last;
	u8 *buf;

	res = iomanX_lseek(fd, 0, 2);
	if (res <= 0)
		return -EIO;
	f->size = res;

	memset(drive, 0, sizeof(drive));
	if (iomanX_ioctl2(fd, USBMASS_IOCTL_GET_DRIVERNAME, NULL, 0, drive, sizeof(drive) - 1) < 0 ||
		iomanX_ioctl2(fd, USBMASS_IOCTL_GET_DEVICE_NUMBER, NULL, 0, &nr, sizeof(nr)) < 0)
		return -ENODEV;
	f->bd = find_drive(drive, nr);
	if (!f->bd)
		return -ENODEV;
	for (f->shift = 9; (1u << f->shift) < f->bd->sectorSize; f->shift++)
		;
	if ((1u << f->shift) != f->bd->sectorSize || f->bd->sectorSize > FF_MAX_SECTOR)
		return -ENODEV;

	f->nfrags = iomanX_ioctl2(fd, USBMASS_IOCTL_GET_FRAGLIST, NULL, 0, NULL, 0);
	if (f->nfrags < 1 || f->nfrags > FF_MAX_FRAGS)
		return -EIO;
	bytes = f->nfrags * sizeof(bd_fragment_t);
	f->frags = AllocSysMemory(ALLOC_FIRST, bytes, NULL);
	if (!f->frags)
		return -ENOMEM;
	if (iomanX_ioctl2(fd, USBMASS_IOCTL_GET_FRAGLIST, NULL, 0, f->frags, bytes) != f->nfrags)
		return -EIO;

	for (sum = 0, i = 0; i < f->nfrags; i++)
	{
		sum += f->frags[i].count;
		f->frags[i].count = sum;
	}
	sectors = ((f->size - 1) >> f->shift) + 1;
	if (sum < sectors)
		return -EIO;

	// Trust the list only if it leads to the same bytes: at both ends of the
	// file, in its middle, and where its second and its last piece begin.
	buf = AllocSysMemory(ALLOC_FIRST, 2 * FF_MAX_SECTOR, NULL);
	if (!buf)
		return -ENOMEM;
	last = f->nfrags > 1 ? f->frags[f->nfrags - 2].count : 0;
	res = check_sector(f, fd, 0, buf, buf + FF_MAX_SECTOR);
	if (res == 0)
		res = check_sector(f, fd, sectors / 2, buf, buf + FF_MAX_SECTOR);
	if (res == 0 && f->nfrags > 1 && f->frags[0].count < sectors)
		res = check_sector(f, fd, f->frags[0].count, buf, buf + FF_MAX_SECTOR);
	if (res == 0 && last < sectors)
		res = check_sector(f, fd, last, buf, buf + FF_MAX_SECTOR);
	if (res == 0)
		res = check_sector(f, fd, sectors - 1, buf, buf + FF_MAX_SECTOR);
	FreeSysMemory(buf);
	return res;
}

static int ff_open(iomanX_iop_file_t *iof, const char *name, int flags, int mode)
{
	ff_open_file *o = NULL;
	ff_file *f = NULL;
	int i, fd, res;

	(void)mode;
	if ((flags & 3) != FIO_O_RDONLY)
		return -EACCES;
	if (strlen(name) >= FF_NAME)
		return -EINVAL;

	for (i = 0; i < FF_OPENS && !o; i++)
		if (!g_opens[i].file)
			o = &g_opens[i];
	if (!o)
		return -EMFILE;

	for (i = 0; i < FF_FILES && !f; i++)
		if (g_files[i].users && strcmp(g_files[i].name, name) == 0)
			f = &g_files[i];

	if (!f)
	{
		for (i = 0; i < FF_FILES && !f; i++)
			if (!g_files[i].users)
				f = &g_files[i];
		if (!f)
			return -EMFILE;

		fd = iomanX_open(name, FIO_O_RDONLY, 0);
		if (fd < 0)
			return fd;
		res = map_file(f, fd);
		iomanX_close(fd);
		if (res < 0)
		{
			printf("fastfile: %s: not used (%d)\n", name, res);
			drop_file(f);
			return res;
		}
		strcpy(f->name, name);
		printf("fastfile: %s: %u bytes in %d pieces on %s%d\n", name, (unsigned int)f->size,
			f->nfrags, f->bd->name, f->bd->devNr);
	}

	f->users++;
	o->file = f;
	o->pos = 0;
	iof->privdata = o;
	return 0;
}

static int ff_close(iomanX_iop_file_t *iof)
{
	ff_open_file *o = iof->privdata;

	if (!o || !o->file)
		return -EBADF;
	if (--o->file->users == 0)
		drop_file(o->file);
	o->file = NULL;
	iof->privdata = NULL;
	return 0;
}

static int ff_read(iomanX_iop_file_t *iof, void *ptr, int size)
{
	ff_open_file *o = iof->privdata;
	ff_file *f;
	u8 *dst = ptr;
	u32 left, mask;

	if (!o || !o->file)
		return -EBADF;
	f = o->file;
	if (size < 0)
		return -EINVAL;
	if (o->pos >= f->size || size == 0)
		return 0;
	left = f->size - o->pos;
	if (left > (u32)size)
		left = size;
	size = left;

	if (!drive_is_there(f->bd))
		return -EIO;

	mask = (1u << f->shift) - 1;
	while (left > 0)
	{
		const u32 at = o->pos >> f->shift;
		const u32 off = o->pos & mask;
		u32 n;

		if (off == 0 && left > mask && ((u32)dst & 3) == 0)
		{
			n = left & ~mask;
			if (read_sectors(f, at, dst, n >> f->shift) != 0)
				return -EIO;
		}
		else
		{
			if (!g_sectorValid || g_sectorFile != f || g_sectorAt != at)
			{
				g_sectorValid = 0;
				if (read_sectors(f, at, (u8 *)g_sector, 1) != 0)
					return -EIO;
				g_sectorFile = f;
				g_sectorAt = at;
				g_sectorValid = 1;
			}
			n = mask + 1 - off;
			if (n > left)
				n = left;
			memcpy(dst, (u8 *)g_sector + off, n);
		}
		dst += n;
		o->pos += n;
		left -= n;
	}
	return size;
}

static int ff_lseek(iomanX_iop_file_t *iof, int offset, int whence)
{
	ff_open_file *o = iof->privdata;
	int pos;

	if (!o || !o->file)
		return -EBADF;
	pos = whence == 0 ? offset
		: whence == 1 ? (int)o->pos + offset
		: whence == 2 ? (int)o->file->size + offset : -1;
	if (pos < 0)
		return -EINVAL;
	o->pos = pos;
	return pos;
}

static int ff_init(iomanX_iop_device_t *dev)
{
	(void)dev;
	return 0;
}

IOMANX_RETURN_VALUE_IMPL(EIO);

static iomanX_iop_device_ops_t g_ops = {
	ff_init,
	ff_init,
	IOMANX_RETURN_VALUE(EIO),       // format
	ff_open,
	ff_close,
	ff_read,
	IOMANX_RETURN_VALUE(EIO),       // write
	ff_lseek,
	IOMANX_RETURN_VALUE(EIO),       // ioctl
	IOMANX_RETURN_VALUE(EIO),       // remove
	IOMANX_RETURN_VALUE(EIO),       // mkdir
	IOMANX_RETURN_VALUE(EIO),       // rmdir
	IOMANX_RETURN_VALUE(EIO),       // dopen
	IOMANX_RETURN_VALUE(EIO),       // dclose
	IOMANX_RETURN_VALUE(EIO),       // dread
	IOMANX_RETURN_VALUE(EIO),       // getstat
	IOMANX_RETURN_VALUE(EIO),       // chstat
	IOMANX_RETURN_VALUE(EIO),       // rename
	IOMANX_RETURN_VALUE(EIO),       // chdir
	IOMANX_RETURN_VALUE(EIO),       // sync
	IOMANX_RETURN_VALUE(EIO),       // mount
	IOMANX_RETURN_VALUE(EIO),       // umount
	IOMANX_RETURN_VALUE_S64(EIO),   // lseek64
	IOMANX_RETURN_VALUE(EIO),       // devctl
	IOMANX_RETURN_VALUE(EIO),       // symlink
	IOMANX_RETURN_VALUE(EIO),       // readlink
	IOMANX_RETURN_VALUE(EIO),       // ioctl2
};

static iomanX_iop_device_t g_device = {
	"fast",
	IOP_DT_FS | IOP_DT_FSEXT,
	1,
	"big files, read only",
	&g_ops,
};

int _start(int argc, char *argv[])
{
	(void)argc;
	(void)argv;
	iomanX_DelDrv(g_device.name);
	return iomanX_AddDrv(&g_device) == 0 ? MODULE_RESIDENT_END : MODULE_NO_RESIDENT_END;
}
