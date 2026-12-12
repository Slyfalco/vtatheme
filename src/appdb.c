/*
 * Reads the home page rows straight from ur0:shell/db/app.db (read-only), with a minimal
 * SQLite file-format reader: sqlite_master -> tbl_appinfo_page's b-tree -> (pageNo, themeFile,
 * bgColor) for home pages 0-9. No system library, no hook.
 *
 * The Vita keeps app.db in rollback-journal mode. A read is only trusted when no journal
 * exists (no write in progress) and the file change counter is the same before and after;
 * otherwise the caller keeps its last rows and tries again on the next switch.
 * Rows that spill into overflow pages are skipped (page rows are ~100 bytes).
 */

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>

#include "vta.h"
#include "vmath.h"

#define DB_PATH      "ur0:shell/db/app.db"
#define JOURNAL_PATH "ur0:shell/db/app.db-journal"
#define MAX_VISITS   64
#define MAX_DEPTH    6

typedef struct {
	SceUID fd;
	unsigned int page_size, usable, page_count;
	unsigned char *buf; /* one page */
	int visits;
} db;


static int varint(const unsigned char *p, const unsigned char *end, unsigned long long *out) {
	unsigned long long v = 0;
	for (int i = 0; i < 9; i++) {
		if (p + i >= end)
			return 0;
		if (i == 8) {
			*out = (v << 8) | p[i];
			return 9;
		}
		v = (v << 7) | (p[i] & 0x7F);
		if (!(p[i] & 0x80)) {
			*out = v;
			return i + 1;
		}
	}
	return 0;
}

static int read_page(db *d, unsigned int no) {
	if (no < 1 || no > d->page_count || ++d->visits > MAX_VISITS)
		return -1;
	if (sceIoLseek(d->fd, (SceOff)(no - 1) * d->page_size, SCE_SEEK_SET) < 0)
		return -1;
	unsigned int got = 0;
	int n;
	while (got < d->page_size && (n = sceIoRead(d->fd, d->buf + got, d->page_size - got)) > 0)
		got += n;
	return got == d->page_size ? 0 : -1;
}

/* One value of a record: integer or text (pointer into the page). */
typedef struct {
	int is_text;
	long long i;
	const unsigned char *s;
	unsigned int len;
} value;

/* Reads up to max columns of a record. Returns the number read, -1 if malformed. */
static int record(const unsigned char *p, const unsigned char *end, value *cols, int max) {
	unsigned long long hsize, type;
	int n = varint(p, end, &hsize);
	if (!n || hsize > (unsigned long long)(end - p))
		return -1;
	const unsigned char *h = p + n, *hend = p + hsize, *body = hend;
	int count = 0;
	while (h < hend && count < max) {
		int k = varint(h, hend, &type);
		if (!k)
			return -1;
		h += k;
		value *v = &cols[count++];
		sceClibMemset(v, 0, sizeof(*v));
		unsigned int size;
		static const unsigned char INT_SIZE[7] = {0, 1, 2, 3, 4, 6, 8};
		if (type <= 6) {
			size = INT_SIZE[type];
			if (body + size > end)
				return -1;
			unsigned long long x = 0;
			for (unsigned int b = 0; b < size; b++)
				x = (x << 8) | body[b];
			if (size && size < 8 && (body[0] & 0x80))
				x |= ~0ULL << (8 * size); /* sign-extend */
			v->i = (long long)x;
		} else if (type == 7) {
			size = 8;
		} else if (type == 8 || type == 9) {
			size = 0;
			v->i = type - 8;
		} else if (type >= 12) {
			size = (type - (type & 1 ? 13 : 12)) / 2;
			if (body + size > end)
				return -1;
			if (type & 1) {
				v->is_text = 1;
				v->s = body;
				v->len = size;
			}
		} else {
			return -1;
		}
		body += size;
	}
	return count;
}

typedef int (*row_fn)(void *ctx, long long rowid, const unsigned char *payload, const unsigned char *end);

/* Walks a table b-tree, calling fn for every row stored on its own page. */
static int walk(db *d, unsigned int page, int depth, row_fn fn, void *ctx) {
	if (depth > MAX_DEPTH || read_page(d, page) < 0)
		return -1;
	unsigned int hdr = page == 1 ? 100 : 0;
	const unsigned char *b = d->buf;
	unsigned char kind = b[hdr];
	unsigned int cells = be16(b + hdr + 3);
	if (kind == 0x0D) { /* table leaf */
		const unsigned char *ptrs = b + hdr + 8;
		for (unsigned int i = 0; i < cells; i++) {
			unsigned int off = be16(ptrs + 2 * i);
			if (off >= d->usable)
				return -1;
			const unsigned char *c = b + off, *pend = b + d->usable;
			unsigned long long psize, rowid;
			int n = varint(c, pend, &psize);
			if (!n)
				return -1;
			int m = varint(c + n, pend, &rowid);
			if (!m)
				return -1;
			const unsigned char *payload = c + n + m;
			if (psize > d->usable - 35 || payload + psize > pend)
				continue; /* overflow pages: not needed for these tables */
			if (fn(ctx, (long long)rowid, payload, payload + psize) < 0)
				return -1;
		}
		return 0;
	}
	if (kind == 0x05) { /* table interior: copy the child list first, the page buffer is reused */
		unsigned int children[64];
		unsigned int count = 0;
		const unsigned char *ptrs = b + hdr + 12;
		for (unsigned int i = 0; i < cells && count < 63; i++) {
			unsigned int off = be16(ptrs + 2 * i);
			if (off + 4 > d->usable)
				return -1;
			children[count++] = be32(b + off);
		}
		children[count++] = be32(b + hdr + 8);
		for (unsigned int i = 0; i < count; i++)
			if (walk(d, children[i], depth + 1, fn, ctx) < 0)
				return -1;
		return 0;
	}
	return -1;
}

/* sqlite_master: find tbl_appinfo_page's root page and check its column order. */
typedef struct {
	unsigned int root;
	int columns_ok;
} master_ctx;

static int text_is(const value *v, const char *s) {
	unsigned int n = sceClibStrnlen(s, 64);
	return v->is_text && v->len == n && sceClibMemcmp(v->s, s, n) == 0;
}

static const unsigned char *find_in(const unsigned char *p, unsigned int len, const char *s) {
	unsigned int n = sceClibStrnlen(s, 64);
	for (unsigned int i = 0; i + n <= len; i++)
		if (sceClibMemcmp(p + i, s, n) == 0)
			return p + i;
	return NULL;
}

static int on_master(void *ctx, long long rowid, const unsigned char *p, const unsigned char *end) {
	(void)rowid;
	master_ctx *m = ctx;
	value v[5];
	if (record(p, end, v, 5) < 5 || !text_is(&v[0], "table"))
		return 0;
	if (!text_is(&v[1], "tbl_appinfo_page"))
		return 0;
	m->root = (unsigned int)v[3].i;
	/* Expected: pageId (rowid alias), pageNo, themeFile, bgColor, ... */
	if (v[4].is_text) {
		const unsigned char *a = find_in(v[4].s, v[4].len, "pageId");
		const unsigned char *b = find_in(v[4].s, v[4].len, "pageNo");
		const unsigned char *c = find_in(v[4].s, v[4].len, "themeFile");
		const unsigned char *e = find_in(v[4].s, v[4].len, "bgColor");
		m->columns_ok = a && b && c && e && a < b && b < c && c < e;
	}
	return 0;
}

typedef struct {
	page_row *rows;
	int count;
} rows_ctx;

static int on_page_row(void *ctx, long long rowid, const unsigned char *p, const unsigned char *end) {
	(void)rowid;
	rows_ctx *r = ctx;
	value v[4];
	if (record(p, end, v, 4) < 4 || v[1].is_text || v[3].is_text)
		return 0;
	long long page = v[1].i;
	if (page < 0 || page >= MAX_PAGES)
		return 0;
	page_row *row = &r->rows[page];
	row->valid = 1;
	row->wave = (int)v[3].i;
	row->file[0] = 0;
	if (v[2].is_text && v[2].len < PATH_LEN) {
		sceClibMemcpy(row->file, v[2].s, v[2].len);
		row->file[v[2].len] = 0;
	}
	r->count++;
	return 0;
}

static int change_counter(SceUID fd, unsigned int *out) {
	unsigned char h[100];
	if (sceIoLseek(fd, 0, SCE_SEEK_SET) < 0 || sceIoRead(fd, h, sizeof(h)) != (int)sizeof(h))
		return -1;
	if (sceClibMemcmp(h, "SQLite format 3", 16) != 0)
		return -1;
	*out = be32(h + 24);
	return 0;
}

int appdb_read_rows(page_row out[MAX_PAGES]) {
	SceIoStat st;
	if (sceIoGetstat(JOURNAL_PATH, &st) >= 0)
		return -2; /* a write is in progress */
	SceUID fd = sceIoOpen(DB_PATH, SCE_O_RDONLY, 0);
	if (fd < 0)
		return -1;
	int ret = -1;
	SceUID blk = -1;
	unsigned char h[100];
	db d;
	sceClibMemset(&d, 0, sizeof(d));
	d.fd = fd;
	unsigned int counter0, counter1;
	if (sceIoRead(fd, h, sizeof(h)) != (int)sizeof(h) || sceClibMemcmp(h, "SQLite format 3", 16) != 0)
		goto out;
	counter0 = be32(h + 24);
	d.page_size = be16(h + 16) == 1 ? 65536 : be16(h + 16);
	if (d.page_size < 512 || d.page_size > 65536 || (d.page_size & (d.page_size - 1)) || h[56 + 3] != 1)
		goto out; /* odd page size or not UTF-8 */
	d.usable = d.page_size - h[20];
	d.page_count = be32(h + 28);
	/* One page buffer plus the rows (kept off the stack: up to 32 rows of ~260 bytes). */
	blk = sceKernelAllocMemBlock("vtatheme_db", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
	                             (d.page_size + sizeof(page_row) * MAX_PAGES + 0xFFF) & ~0xFFF, NULL);
	if (blk < 0 || sceKernelGetMemBlockBase(blk, (void **)&d.buf) < 0)
		goto out;
	page_row *rows = (page_row *)(d.buf + d.page_size);

	master_ctx m = {0, 0};
	if (walk(&d, 1, 0, on_master, &m) < 0 || !m.root) {
		goto out;
	}
	if (!m.columns_ok) {
		goto out;
	}
	sceClibMemset(rows, 0, sizeof(page_row) * MAX_PAGES);
	rows_ctx r = {rows, 0};
	d.visits = 0;
	if (walk(&d, m.root, 0, on_page_row, &r) < 0)
		goto out;
	if (change_counter(fd, &counter1) < 0 || counter1 != counter0 || sceIoGetstat(JOURNAL_PATH, &st) >= 0) {
		ret = -2; /* changed while reading */
		goto out;
	}
	sceClibMemcpy(out, rows, sizeof(page_row) * MAX_PAGES);
	ret = r.count;
out:
	if (blk >= 0)
		sceKernelFreeMemBlock(blk);
	sceIoClose(fd);
	return ret;
}
