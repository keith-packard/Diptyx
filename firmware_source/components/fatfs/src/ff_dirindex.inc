/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
 * to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
 * PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

/*
 * Diptyx: an index of each folder's names, so dir_find need not read a folder from its
 * start for every name it looks up (an open in an 860-entry folder took 58 ms).
 *
 * Included into ff.c, after the static functions it uses. A folder's index is made by
 * reading the folder once, the cost of one lookup without it. It holds, for each entry
 * set, a hash of its short name's eleven bytes (which dir_find compares with memcmp) and,
 * when the set has a long name, a hash of that name case-folded unit by unit as cmp_lfn
 * folds it. A lookup probes both hashes and checks each candidate, earliest first, by
 * running dir_find's own comparison over that entry set alone, so a hash collision cannot
 * return the wrong entry, and the entry found, its attributes, and blk_ofs are exactly
 * what the scan would have given. When no candidate matches, the name is absent: every
 * entry set's names are in the index, and equal names hash alike.
 *
 * A folder with a damaged long-name chain (an orphan or broken part, a checksum that
 * does not match its short entry, a deleted entry inside a chain) is left to the scan,
 * as dir_find's results there depend on what precedes each entry set.
 *
 * dir_register and dir_remove keep a folder's index current; a removed folder's own index
 * is dropped, as is any index of a cluster f_mkdir gives a new folder; mounting and
 * unmounting drop a volume's indexes. Nothing else writes folders while FatFs has the
 * volume mounted (drive mode unmounts it, and the card check writes only the FAT).
 *
 * Each volume keeps at most DI_BUDGET bytes of indexes, each folder's header and the room
 * its keys take (12 bytes each), the least recently used folders giving way, those left to
 * the scan too; a folder larger than half of it is left to the scan. A finished index is
 * trimmed to its keys, as most folders hold a few. Everything runs under the volume's lock,
 * as the functions calling it do.
 */

#include <stdlib.h>

#ifndef DI_BUDGET				/* tools/fatfs-check sets a small one */
#if CONFIG_SPIRAM
#define DI_BUDGET	196608		/* bytes a volume keeps: the fonts folder's 860 names fit */
#else
#define DI_BUDGET	4096		/* without PSRAM, the whole heap is a quarter megabyte */
#endif
#endif
#define DI_UNKNOWN	(-1)		/* di_find: the scan must answer */
#define DI_CANDIDATES	16		/* more candidates than this: left to the scan */

int ff_dirindex_enabled = 1;
FF_DIRINDEX_STATS ff_dirindex_stats;

typedef struct {
	DWORD hash;		/* bit 0 set: a long name's; clear: a short name's */
	DWORD sfn;		/* offset of the set's short entry */
	DWORD start;	/* offset of the set's first entry */
} DIKey;

typedef struct DIDir {
	struct DIDir *next;
	DWORD sclust;	/* the folder's first cluster (0: the root) */
	DWORD end;		/* offset of the entry ending it, as the scan sees it (0xFFFFFFFF: none) */
	DWORD used;		/* when last used, for giving way */
	UINT count, room;
	BYTE scan;		/* damaged or too large: dir_find scans it */
	DIKey *keys;
} DIDir;

typedef struct {
	DIDir *dirs;
	size_t bytes;	/* held, against DI_BUDGET */
	DWORD clock;
} DIVol;

static size_t di_held (const DIDir *d)
{
	return sizeof *d + d->room * sizeof(DIKey);
}

static DWORD di_lfn_hash (const WCHAR *name)
{
	DWORD h = 2166136261u;
	for (; *name; name++) {
		h ^= ff_wtoupper(*name);
		h *= 16777619u;
	}
	return h | 1;
}

static DWORD di_sfn_hash (const BYTE *sfn)
{
	DWORD h = 2166136261u;
	UINT i;
	for (i = 0; i < 11; i++) {
		h ^= sfn[i];
		h *= 16777619u;
	}
	return h & ~(DWORD)1;
}

static void di_free_dir (DIVol *v, DIDir *d)
{
	v->bytes -= di_held(d);
	free(d->keys);
	free(d);
}

/* Drop every index of the volume (at mount and unmount). */
static void di_clear (FATFS *fs)
{
	DIVol *v = (DIVol *)fs->dindex;
	if (!v) return;
	while (v->dirs) {
		DIDir *d = v->dirs;
		v->dirs = d->next;
		di_free_dir(v, d);
	}
	free(v);
	fs->dindex = 0;
}

static DIDir *di_lookup (FATFS *fs, DWORD sclust)
{
	DIVol *v = (DIVol *)fs->dindex;
	DIDir *d;
	if (!v) return 0;
	for (d = v->dirs; d; d = d->next) {
		if (d->sclust == sclust) {
			d->used = ++v->clock;
			return d;
		}
	}
	return 0;
}

/* Drop one folder's index (a folder removed, or a cluster given to a new folder). */
static void di_forget (FATFS *fs, DWORD sclust)
{
	DIVol *v = (DIVol *)fs->dindex;
	DIDir **p;
	if (!v) return;
	for (p = &v->dirs; *p; p = &(*p)->next) {
		if ((*p)->sclust == sclust) {
			DIDir *d = *p;
			*p = d->next;
			di_free_dir(v, d);
			return;
		}
	}
}

/* Make room for want more bytes, dropping the least recently used folders but keep. */
static int di_room (DIVol *v, size_t want, const DIDir *keep)
{
	while (v->bytes + want > DI_BUDGET) {
		DIDir **p, **oldest = 0;
		for (p = &v->dirs; *p; p = &(*p)->next) {
			if (*p != keep && (!oldest || (*p)->used < (*oldest)->used)) oldest = p;
		}
		if (!oldest) return 0;
		{
			DIDir *d = *oldest;
			*oldest = d->next;
			di_free_dir(v, d);
		}
	}
	return 1;
}

static int di_add (DIVol *v, DIDir *d, DWORD hash, DWORD sfn, DWORD start)
{
	if (d->count == d->room) {
		UINT room = d->room ? d->room * 2 : 8;
		DIKey *keys = (DIKey *)realloc(d->keys, room * sizeof *keys);
		if (!keys) return 0;
		v->bytes += (room - d->room) * sizeof *keys;
		d->keys = keys;
		d->room = room;
	}
	d->keys[d->count].hash = hash;
	d->keys[d->count].sfn = sfn;
	d->keys[d->count].start = start;
	d->count++;
	return 1;
}

/* The bytes adding n keys to d would take. */
static size_t di_growth (const DIDir *d, UINT n)
{
	UINT room = d->room;
	while (d->count + n > room) room = room ? room * 2 : 8;
	return (room - d->room) * sizeof(DIKey);
}

/* Read the folder dp names, from its start, into a new index. Null on a disk error or
   when memory runs out; a damaged or too large folder gets an index marked for the scan. */
static DIDir *di_build (FF_DIR *dp, DIVol *v)
{
	FATFS *fs = dp->obj.fs;
	DIDir *d = (DIDir *)calloc(1, sizeof *d);
	WCHAR *name = (WCHAR *)malloc((FF_MAX_LFN + 1) * sizeof(WCHAR));
	BYTE ord = 0xFF, sum = 0xFF, et, attr;
	DWORD start = 0;
	FRESULT res;
	int ok = d && name;

	if (d) v->bytes += sizeof *d;
	if (ok) {
		d->sclust = dp->obj.sclust;
		d->end = 0xFFFFFFFF;
		res = dir_sdi(dp, 0);
		while (res == FR_OK) {
			res = move_window(fs, dp->sect);
			if (res != FR_OK) break;
			et = dp->dir[DIR_Name];
			if (et == 0) {					/* the folder's end, for the scan */
				d->end = dp->dptr;
				break;
			}
			attr = dp->dir[DIR_Attr] & AM_MASK;
			if (et == DDEM || ((attr & AM_VOL) && attr != AM_LFN)) {
				if (ord != 0xFF) d->scan = 1;	/* a chain broken by it */
				ord = 0xFF;
			} else if (attr == AM_LFN) {
				if (et & LLEF) {
					if (ord != 0xFF) d->scan = 1;	/* a chain left unfinished */
					et &= (BYTE)~LLEF;
					ord = et;
					start = dp->dptr;
					sum = dp->dir[LDIR_Chksum];
				}
				ord = (et == ord && sum == dp->dir[LDIR_Chksum] && pick_lfn(name, dp->dir)) ? ord - 1 : 0xFF;
				if (ord == 0xFF) d->scan = 1;
			} else {						/* a short entry, ending its set */
				DWORD first = dp->dptr;
				if (ord != 0xFF) {
					if (ord == 0 && sum == sum_sfn(dp->dir)) {
						first = start;
						ok = di_add(v, d, di_lfn_hash(name), dp->dptr, first);
					} else {
						d->scan = 1;
					}
				}
				if (ok) ok = di_add(v, d, di_sfn_hash(dp->dir), dp->dptr, first);
				ord = 0xFF;
			}
			if (!ok || d->scan) break;
			if (di_held(d) > DI_BUDGET / 2) {	/* too large to keep */
				d->scan = 1;
				break;
			}
			res = dir_next(dp, 0);
		}
		if (res != FR_OK && res != FR_NO_FILE) ok = 0;
	}
	free(name);
	if (d && (!ok || d->scan)) {			/* keep only the mark */
		v->bytes -= d->room * sizeof(DIKey);
		free(d->keys);
		d->keys = 0;
		d->count = d->room = 0;
	} else if (d && !d->count) {			/* no names: no keys */
		v->bytes -= d->room * sizeof(DIKey);
		free(d->keys);
		d->keys = 0;
		d->room = 0;
	} else if (d && d->count < d->room) {	/* trimmed to its keys */
		DIKey *keys = (DIKey *)realloc(d->keys, d->count * sizeof *keys);
		if (keys) {
			v->bytes -= (d->room - d->count) * sizeof *keys;
			d->keys = keys;
			d->room = d->count;
		}
	}
	if (!ok) {
		if (d) di_free_dir(v, d);
		return 0;
	}
	return d;
}

/* dir_find's comparison over one entry set, from its first entry to its short entry. */
static FRESULT di_try (FF_DIR *dp, const DIKey *key)
{
	FATFS *fs = dp->obj.fs;
	BYTE et, attr, ord = 0xFF, sum = 0xFF;
	FRESULT res = dir_sdi(dp, key->start);

	dp->blk_ofs = 0xFFFFFFFF;
	while (res == FR_OK) {
		res = move_window(fs, dp->sect);
		if (res != FR_OK) break;
		et = dp->dir[DIR_Name];
		if (et == 0) return FR_NO_FILE;
		dp->obj.attr = attr = dp->dir[DIR_Attr] & AM_MASK;
		if (et == DDEM || ((attr & AM_VOL) && attr != AM_LFN)) {
			ord = 0xFF; dp->blk_ofs = 0xFFFFFFFF;
		} else {
			if (attr == AM_LFN) {
				if (!(dp->fn[NSFLAG] & NS_NOLFN)) {
					if (et & LLEF) {
						et &= (BYTE)~LLEF;
						ord = et;
						dp->blk_ofs = dp->dptr;
						sum = dp->dir[LDIR_Chksum];
					}
					ord = (et == ord && sum == dp->dir[LDIR_Chksum] && cmp_lfn(fs->lfnbuf, dp->dir)) ? ord - 1 : 0xFF;
				}
			} else {
				if (ord == 0 && sum == sum_sfn(dp->dir)) return FR_OK;
				if (!(dp->fn[NSFLAG] & NS_LOSS) && !memcmp(dp->dir, dp->fn, 11)) return FR_OK;
				ord = 0xFF; dp->blk_ofs = 0xFFFFFFFF;
			}
		}
		if (dp->dptr >= key->sfn) return FR_NO_FILE;
		res = dir_next(dp, 0);
	}
	return res;
}

/* Look dp's name up in its folder's index: FR_OK with dp at the entry, as dir_find leaves
   it; FR_NO_FILE; a disk error; or DI_UNKNOWN when the scan must answer. */
static int di_find (FF_DIR *dp)
{
	FATFS *fs = dp->obj.fs;
	DIVol *v;
	DIDir *d;
	DIKey *cand[DI_CANDIDATES];
	UINT n = 0, i, j;
	DWORD hl, hs;
	BYTE ns = dp->fn[NSFLAG];

	if (!ff_dirindex_enabled || fs->fs_type == FS_EXFAT) return DI_UNKNOWN;
	ff_dirindex_stats.lookups++;
	if (!fs->dindex) fs->dindex = calloc(1, sizeof(DIVol));
	v = (DIVol *)fs->dindex;
	if (!v) return DI_UNKNOWN;
	d = di_lookup(fs, dp->obj.sclust);
	if (!d) {
		d = di_build(dp, v);
		if (!d) return DI_UNKNOWN;
		ff_dirindex_stats.built++;
		if (!di_room(v, 0, d)) {			/* over budget with no other folder to drop */
			di_free_dir(v, d);
			return DI_UNKNOWN;
		}
		d->next = v->dirs;
		v->dirs = d;
		d->used = ++v->clock;
	}
	if (d->scan) return DI_UNKNOWN;

	hl = (ns & NS_NOLFN) ? 0 : di_lfn_hash(fs->lfnbuf);	/* 0: no long name is sought */
	hs = (ns & NS_LOSS) ? 1 : di_sfn_hash(dp->fn);		/* 1: no short name is sought */
	for (i = 0; i < d->count; i++) {
		if (d->keys[i].hash == hl || d->keys[i].hash == hs) {
			if (n == DI_CANDIDATES) return DI_UNKNOWN;
			cand[n++] = &d->keys[i];
		}
	}
	for (i = 1; i < n; i++) {					/* the earliest set first, as the scan finds it */
		DIKey *k = cand[i];
		for (j = i; j > 0 && cand[j - 1]->sfn > k->sfn; j--) cand[j] = cand[j - 1];
		cand[j] = k;
	}
	for (i = 0; i < n; i++) {
		FRESULT res = di_try(dp, cand[i]);
		if (res == FR_OK) {
			ff_dirindex_stats.found++;
			return FR_OK;
		}
		if (res != FR_NO_FILE) return res;
	}
	ff_dirindex_stats.absent++;
	return FR_NO_FILE;
}

/* dir_register made an entry set at dp: add its names to the folder's index. */
static void di_added (FF_DIR *dp)
{
	FATFS *fs = dp->obj.fs;
	DIVol *v = (DIVol *)fs->dindex;
	DIDir *d;
	UINT len, nlfn = 0;
	DWORD start;

	if (fs->fs_type == FS_EXFAT || !(d = di_lookup(fs, dp->obj.sclust)) || d->scan) return;
	if (dp->fn[NSFLAG] & NS_LFN) {
		for (len = 0; fs->lfnbuf[len]; len++) ;
		nlfn = (len + 12) / 13;
	}
	start = dp->dptr - nlfn * SZDIRE;
	/* dir_alloc takes an entry the scan reads as the folder's end for a free one, and
	   may place the set at or past it. At it, the set moves the end to the entry after
	   it, if that entry ends the folder too, as it does but in a damaged folder; past it,
	   the scan cannot see the set. Otherwise the folder is read again when next needed. */
	if (start > d->end) {
		di_forget(fs, d->sclust);
		return;
	}
	if (start == d->end) {
		FF_DIR next = *dp;
		FRESULT res = dir_next(&next, 0);
		int known = 1;
		if (res == FR_NO_FILE) {
			d->end = 0xFFFFFFFF;			/* nothing past it */
		} else if (res == FR_OK && move_window(fs, next.sect) == FR_OK && next.dir[DIR_Name] == 0) {
			d->end = next.dptr;
		} else {
			known = 0;
		}
		if (move_window(fs, dp->sect) != FR_OK || !known) {	/* dp->dir is the caller's again */
			di_forget(fs, d->sclust);
			return;
		}
	}
	if (!di_room(v, di_growth(d, 2), d)
		|| !di_add(v, d, di_sfn_hash(dp->fn), dp->dptr, start)
		|| (nlfn && !di_add(v, d, di_lfn_hash(fs->lfnbuf), dp->dptr, start))) {
		di_forget(fs, d->sclust);			/* incomplete: read the folder again when next needed */
	}
}

/* dir_remove is about to remove the entry set at dp: take its names out of the folder's
   index, and drop the removed folder's own. */
static void di_removed (FF_DIR *dp)
{
	FATFS *fs = dp->obj.fs;
	DIVol *v = (DIVol *)fs->dindex;
	DIDir *d;
	UINT i;

	if (!v || fs->fs_type == FS_EXFAT) return;
	if (move_window(fs, dp->sect) != FR_OK) {	/* not readable: forget the folder */
		di_forget(fs, dp->obj.sclust);
		return;
	}
	if (dp->dir[DIR_Attr] & AM_DIR) di_forget(fs, ld_clust(fs, dp->dir));
	d = di_lookup(fs, dp->obj.sclust);
	if (!d) return;
	for (i = 0; i < d->count; ) {
		if (d->keys[i].sfn == dp->dptr) {
			d->keys[i] = d->keys[--d->count];
		} else {
			i++;
		}
	}
}
