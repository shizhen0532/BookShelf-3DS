#pragma once
/*
 * zipwrap.h - tiny read-only wrapper over portlibs libminizip for BookShelf 3DS.
 * Ownership: formats teammate. Used by doc_epub.c / doc_img.c / scan.c.
 *
 * Entry names are normalised: '\\' -> '/', leading '/' and "./" removed, but
 * otherwise case sensitive. All returned buffers are malloc'd (free() them).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZipZip ZipZip;

/* Opens a zip by sdmc path and reads the central directory. NULL on failure. */
ZipZip *zipOpen(const char *path);
void    zipClose(ZipZip *z);

int         zipCount(const ZipZip *z);
/* Entry name for index 0..count-1 (normalised), NULL when out of range. */
const char *zipName(const ZipZip *z, int index);
/* Case-sensitive lookup by normalised name. */
bool zipHas(const ZipZip *z, const char *name);

/* Reads one entry into a malloc'd NUL-terminated buffer. NULL on failure or
 * when the entry is larger than the internal cap (64 MiB). */
uint8_t *zipRead(ZipZip *z, const char *name, size_t *out_size);

#ifdef __cplusplus
}
#endif
