#pragma once
/*
 * doc_mobi.h - MOBI (.mobi/.prc/.azw) module API for BookShelf 3DS v1.7.1.
 *
 * Internal format-layer header (not part of the frozen include/doc.h contract,
 * but it does document two *appended* contract extensions):
 *
 *   1. BookKind gains BOOK_MOBI (appended at the end, value 3).
 *   2. BookImageRef.storage may be DOC_IMAGE_STORAGE_MOBI (2); in that case
 *      .ref holds the decimal PalmDB record number of the image inside the
 *      .mobi file (e.g. "17"). bookReadImage() resolves it through
 *      docMobiReadImage() on demand - MOBI images are never copied into RAM
 *      during bookOpen().
 *
 * Parsing/decoding rules live in source/doc_mobi.c and docs/FORMATS.md.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "doc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* BookImageRef.storage value for an image stored in the MOBI PalmDB. */
#define DOC_IMAGE_STORAGE_MOBI 2u

/* Loads the MOBI6 text stream of an unencrypted .mobi/.prc/.azw file.
 * Fills b->text (0x01 headings / 0x02 image markers / '\n' paragraphs),
 * b->chapters, b->images, b->cover_ref/cover_storage and b->meta title/author.
 * Sets bookLastError() to a Chinese message on failure. */
bool docMobiOpen(Book *b);

/* Cheap metadata probe for the SD scan: PalmDB table + record 0 + EXTH only
 * (no text record decompression, no image decode). Returns true when the
 * header parsed; title/author are only overwritten when non-empty. */
bool docMobiPeekMeta(const char *path, BookMeta *meta);

/* Cover bytes (JPEG/PNG) from EXTH 201 (else 202, else first image record),
 * without opening the book / decoding the text. Used by the shelf thumbnail
 * generator; returns NULL when the file has no usable cover. */
uint8_t *docMobiReadCoverFile(const char *path, size_t *out_size);

/* Raw bytes of one PalmDB record (image), malloc'd; caller frees.
 * record is the absolute PDB record index stored in BookImageRef.ref. */
uint8_t *docMobiReadImage(const char *path, int record, size_t *out_size);

#ifdef __cplusplus
}
#endif
