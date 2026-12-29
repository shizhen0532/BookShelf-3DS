/*
 * doc_img.c - image books for BookShelf 3DS: .cbz, .zip of images and plain
 * directories of images. Page order is natural sort order (page2 before
 * page10); storage is "zip entry" or "sdmc file" as declared in doc.h.
 */
#include "doc_priv.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define DOC_IMG_MAX_FILES BOOK_MAX_IMAGES

/* ------------------------------------------------------------------------- */
/* natural sort                                                             */
/* ------------------------------------------------------------------------- */

static bool isDigitChar(char c)
{
    return c >= '0' && c <= '9';
}

/* Compares a digit run: numeric value first, then fewer leading zeros. */
static int compareDigitRuns(const char *a, size_t an, const char *b, size_t bn)
{
    size_t az = 0, bz = 0;
    while (az < an - 1 && a[az] == '0')
        az++;
    while (bz < bn - 1 && b[bz] == '0')
        bz++;
    size_t al = an - az, bl = bn - bz;
    if (al != bl)
        return al < bl ? -1 : 1;
    int cmp = memcmp(a + az, b + bz, al);
    if (cmp != 0)
        return cmp < 0 ? -1 : 1;
    if (az != bz)
        return az > bz ? -1 : 1; /* "1" before "01" */
    return 0;
}

static int naturalCompare(const char *a, const char *b)
{
    size_t i = 0, j = 0;
    while (a[i] && b[j]) {
        if (isDigitChar(a[i]) && isDigitChar(b[j])) {
            size_t ai = i, bj = j;
            while (isDigitChar(a[i]))
                i++;
            while (isDigitChar(b[j]))
                j++;
            int cmp = compareDigitRuns(a + ai, i - ai, b + bj, j - bj);
            if (cmp != 0)
                return cmp;
            continue;
        }
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[j];
        if (ca != cb)
            return ca < cb ? -1 : 1;
        i++;
        j++;
    }
    if (a[i])
        return 1;
    if (b[j])
        return -1;
    return 0;
}

static int compareNames(const void *pa, const void *pb)
{
    const char *a = *(const char *const *)pa;
    const char *b = *(const char *const *)pb;
    return naturalCompare(a, b);
}

/* ------------------------------------------------------------------------- */
/* collection                                                               */
/* ------------------------------------------------------------------------- */

typedef struct {
    char **names;
    int    count;
    int    cap;
} NameList;

static void nameListFree(NameList *l)
{
    if (!l)
        return;
    for (int i = 0; i < l->count; i++)
        free(l->names[i]);
    free(l->names);
    l->names = NULL;
    l->count = l->cap = 0;
}

static bool nameListAdd(NameList *l, const char *name)
{
    if (l->count >= DOC_IMG_MAX_FILES)
        return true;
    if (l->count >= l->cap) {
        int cap = l->cap ? l->cap * 2 : 32;
        if (cap > DOC_IMG_MAX_FILES)
            cap = DOC_IMG_MAX_FILES;
        char **n = (char **)realloc(l->names, (size_t)cap * sizeof(char *));
        if (!n)
            return false;
        l->names = n;
        l->cap = cap;
    }
    size_t len = strlen(name);
    char *copy = (char *)malloc(len + 1);
    if (!copy)
        return false;
    memcpy(copy, name, len + 1);
    l->names[l->count++] = copy;
    return true;
}

static bool isTopLevelName(const char *name)
{
    if (!name || !name[0] || name[0] == '.')
        return false;
    return true;
}

static bool collectFromZip(ZipZip *z, NameList *out)
{
    int count = zipCount(z);
    for (int i = 0; i < count; i++) {
        const char *name = zipName(z, i);
        if (!name || !isTopLevelName(name))
            continue;
        size_t len = strlen(name);
        if (name[len - 1] == '/')
            continue; /* directory entry */
        if (strncmp(name, "__MACOSX/", 9) == 0)
            continue;
        const char *base = docPathBase(name);
        if (!isTopLevelName(base))
            continue;
        if (!docIsImageName(name))
            continue;
        if (!nameListAdd(out, name))
            return false;
    }
    qsort(out->names, (size_t)out->count, sizeof(char *), compareNames);
    return true;
}

static bool collectFromDir(const char *dir, NameList *out)
{
    DIR *d = opendir(dir);
    if (!d)
        return false;
    struct dirent *ent;
    char full[BOOK_PATH_MAX];
    while ((ent = readdir(d)) != NULL) {
        const char *name = ent->d_name;
        if (!isTopLevelName(name))
            continue;
        if (!docIsImageName(name))
            continue;
        int n = snprintf(full, sizeof(full), "%s/%s", dir, name);
        if (n < 0 || (size_t)n >= sizeof(full))
            continue;
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode))
            continue;
        if (!nameListAdd(out, full))
            break;
    }
    closedir(d);
    qsort(out->names, (size_t)out->count, sizeof(char *), compareNames);
    return true;
}

int docCountImagesInDir(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    int count = 0;
    struct dirent *ent;
    char full[BOOK_PATH_MAX];
    while ((ent = readdir(d)) != NULL && count < DOC_IMG_MAX_FILES) {
        const char *name = ent->d_name;
        if (!isTopLevelName(name) || !docIsImageName(name))
            continue;
        int n = snprintf(full, sizeof(full), "%s/%s", dir, name);
        if (n < 0 || (size_t)n >= sizeof(full))
            continue;
        struct stat st;
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode))
            count++;
    }
    closedir(d);
    return count;
}

/* ------------------------------------------------------------------------- */
/* module entry points                                                      */
/* ------------------------------------------------------------------------- */

bool docImagesOpen(Book *b)
{
    NameList list;
    memset(&list, 0, sizeof(list));

    struct stat st;
    if (stat(b->meta.path, &st) != 0) {
        docSetError("无法打开文件");
        return false;
    }

    if (S_ISDIR(st.st_mode)) {
        if (!collectFromDir(b->meta.path, &list) || list.count == 0) {
            docSetError("文件夹内没有图片");
            nameListFree(&list);
            return false;
        }
    } else if (docHasExt(b->meta.path, "cbz") ||
               docHasExt(b->meta.path, "zip")) {
        b->zip = zipOpen(b->meta.path);
        if (!b->zip) {
            docSetError("压缩包损坏");
            nameListFree(&list);
            return false;
        }
        if (!collectFromZip(b->zip, &list) || list.count == 0) {
            docSetError("压缩包内没有图片");
            nameListFree(&list);
            return false;
        }
    } else {
        docSetError("格式不支持");
        nameListFree(&list);
        return false;
    }

    int count = list.count;
    if (count > BOOK_MAX_IMAGES)
        count = BOOK_MAX_IMAGES;
    b->images = (BookImageRef *)calloc((size_t)count, sizeof(BookImageRef));
    if (!b->images) {
        docSetError("内存不足");
        nameListFree(&list);
        return false;
    }
    bool isDir = S_ISDIR(st.st_mode);
    for (int i = 0; i < count; i++) {
        BookImageRef *r = &b->images[i];
        r->storage = isDir ? DOC_IMAGE_STORAGE_SD : DOC_IMAGE_STORAGE_ZIP;
        snprintf(r->ref, sizeof(r->ref), "%s", list.names[i]);
    }
    b->image_count = count;
    nameListFree(&list);
    printf("[doc] images loaded: %d pages (%s)\n", b->image_count,
           isDir ? "folder" : "zip");
    return true;
}

uint8_t *docImagesReadCoverFile(const char *path, size_t *out_size)
{
    if (out_size)
        *out_size = 0;
    if (!path || !path[0])
        return NULL;

    struct stat st;
    if (stat(path, &st) != 0)
        return NULL;

    NameList list;
    memset(&list, 0, sizeof(list));
    uint8_t *data = NULL;

    if (S_ISDIR(st.st_mode)) {
        if (collectFromDir(path, &list) && list.count > 0)
            data = docReadWholeFile(list.names[0], out_size,
                                    DOC_MAX_IMAGE_BYTES);
        nameListFree(&list);
        return data;
    }

    ZipZip *z = zipOpen(path);
    if (!z)
        return NULL;
    if (collectFromZip(z, &list) && list.count > 0)
        data = zipRead(z, list.names[0], out_size);
    nameListFree(&list);
    zipClose(z);
    return data;
}
