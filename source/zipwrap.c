/*
 * zipwrap.c - read-only zip access for BookShelf 3DS (portlibs libminizip).
 *
 * Deliberately small: open + central-directory cache (name list), exact-name
 * lookup and whole-entry read into malloc'd memory. EPUB and CBZ both use it.
 */
#include "zipwrap.h"

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <minizip/unzip.h>

#define ZIP_MAX_ENTRY_BYTES (64u * 1024u * 1024u)
#define ZIP_MAX_ENTRIES     16384

typedef struct {
    char          *name;   /* normalised, malloc'd */
    unz64_file_pos pos;
} ZipEntry;

struct ZipZip {
    unzFile  uf;
    int      count;
    ZipEntry *entries;
};

/* Normalise a zip entry name / lookup path in place:
 *  - '\\' -> '/'
 *  - strip leading '/'
 *  - collapse "." segments, resolve ".." segments
 *  - trailing '/' kept (directory marker) */
static void normalizePath(char *s)
{
    char *w = s;
    char *r = s;
    /* skip leading slashes */
    while (*r == '/' || *r == '\\')
        r++;
    while (*r) {
        if (*r == '\\')
            *r = '/';
        if (r[0] == '.' && (r[1] == '/' || r[1] == 0) && (w == s || w[-1] == '/')) {
            r += (r[1] == '/') ? 2 : 1;
            continue;
        }
        if (r[0] == '.' && r[1] == '.' &&
            (r[2] == '/' || r[2] == 0 || r[2] == '\\') && (w == s || w[-1] == '/')) {
            if (w != s) {
                w--; /* drop the previous '/' */
                while (w > s && w[-1] != '/')
                    w--;
            }
            r += (r[2] == 0) ? 2 : 3;
            continue;
        }
        *w++ = *r++;
    }
    *w = 0;
}

static char *dupName(const char *src)
{
    size_t n = strlen(src);
    char *copy = (char *)malloc(n + 1);
    if (!copy)
        return NULL;
    memcpy(copy, src, n + 1);
    normalizePath(copy);
    return copy;
}

ZipZip *zipOpen(const char *path)
{
    if (!path || !path[0])
        return NULL;
    unzFile uf = unzOpen(path);
    if (!uf)
        return NULL;

    unz_global_info64 gi;
    memset(&gi, 0, sizeof(gi));
    if (unzGetGlobalInfo64(uf, &gi) != UNZ_OK || gi.number_entry > ZIP_MAX_ENTRIES) {
        unzClose(uf);
        return NULL;
    }

    ZipZip *z = (ZipZip *)calloc(1, sizeof(ZipZip));
    if (!z) {
        unzClose(uf);
        return NULL;
    }
    z->uf = uf;
    z->entries = (ZipEntry *)calloc((size_t)gi.number_entry + 1, sizeof(ZipEntry));
    if (!z->entries) {
        unzClose(uf);
        free(z);
        return NULL;
    }

    int rc = unzGoToFirstFile(uf);
    while (rc == UNZ_OK && z->count < (int)gi.number_entry) {
        char nameBuf[1024];
        unz_file_info64 info;
        memset(&info, 0, sizeof(info));
        if (unzGetCurrentFileInfo64(uf, &info, nameBuf, sizeof(nameBuf),
                                    NULL, 0, NULL, 0) == UNZ_OK &&
            info.size_filename > 0) {
            char *name = dupName(nameBuf);
            if (name) {
                ZipEntry *e = &z->entries[z->count];
                e->name = name;
                if (unzGetFilePos64(uf, &e->pos) != UNZ_OK)
                    memset(&e->pos, 0, sizeof(e->pos));
                z->count++;
            }
        }
        rc = unzGoToNextFile(uf);
    }

    if (z->count <= 0) {
        zipClose(z);
        return NULL;
    }
    return z;
}

void zipClose(ZipZip *z)
{
    if (!z)
        return;
    if (z->entries) {
        for (int i = 0; i < z->count; i++)
            free(z->entries[i].name);
        free(z->entries);
    }
    if (z->uf)
        unzClose(z->uf);
    free(z);
}

int zipCount(const ZipZip *z)
{
    return z ? z->count : 0;
}

const char *zipName(const ZipZip *z, int index)
{
    if (!z || index < 0 || index >= z->count)
        return NULL;
    return z->entries[index].name;
}

static int findEntry(const ZipZip *z, const char *name)
{
    if (!z || !name || !name[0])
        return -1;
    char norm[1024];
    size_t n = strlen(name);
    if (n >= sizeof(norm))
        return -1;
    memcpy(norm, name, n + 1);
    normalizePath(norm);
    for (int i = 0; i < z->count; i++) {
        if (strcmp(z->entries[i].name, norm) == 0)
            return i;
    }
    return -1;
}

bool zipHas(const ZipZip *z, const char *name)
{
    return findEntry(z, name) >= 0;
}

uint8_t *zipRead(ZipZip *z, const char *name, size_t *out_size)
{
    if (out_size)
        *out_size = 0;
    if (!z)
        return NULL;
    int idx = findEntry(z, name);
    if (idx < 0)
        return NULL;

    if (unzGoToFilePos64(z->uf, &z->entries[idx].pos) != UNZ_OK)
        return NULL;

    unz_file_info64 info;
    memset(&info, 0, sizeof(info));
    if (unzGetCurrentFileInfo64(z->uf, &info, NULL, 0, NULL, 0, NULL, 0) != UNZ_OK)
        return NULL;
    if (info.uncompressed_size > ZIP_MAX_ENTRY_BYTES)
        return NULL;

    size_t cap = (size_t)info.uncompressed_size + 1;
    if (cap < 64)
        cap = 64;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf)
        return NULL;

    if (unzOpenCurrentFile(z->uf) != UNZ_OK) {
        free(buf);
        return NULL;
    }

    size_t got = 0;
    for (;;) {
        if (got + 1 >= cap) {
            size_t ncap = cap * 2;
            if (ncap > ZIP_MAX_ENTRY_BYTES + 1)
                ncap = ZIP_MAX_ENTRY_BYTES + 1;
            if (ncap <= cap) {
                free(buf);
                unzCloseCurrentFile(z->uf);
                return NULL;
            }
            uint8_t *nbuf = (uint8_t *)realloc(buf, ncap);
            if (!nbuf) {
                free(buf);
                unzCloseCurrentFile(z->uf);
                return NULL;
            }
            buf = nbuf;
            cap = ncap;
        }
        unsigned want = (unsigned)(cap - 1 - got);
        if (want == 0)
            break;
        int n = unzReadCurrentFile(z->uf, buf + got, want);
        if (n < 0) {
            free(buf);
            unzCloseCurrentFile(z->uf);
            return NULL;
        }
        if (n == 0)
            break;
        got += (size_t)n;
    }
    unzCloseCurrentFile(z->uf);

    buf[got] = 0;
    if (out_size)
        *out_size = got;
    return buf;
}
