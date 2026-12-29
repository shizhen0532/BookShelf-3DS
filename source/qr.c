/*
 * qr.c - QR Code Model 2 encoder for BookShelf 3DS v1.7 (see include/qr.h).
 *
 * Implementation notes:
 *   - byte mode, ECC level M, versions 1..10 (auto), fixed mask pattern 0;
 *   - GF(256) arithmetic with primitive polynomial 0x11D generated at runtime
 *     (256*2 bytes of tables instead of 1 KiB of constants);
 *   - Reed-Solomon generator polynomials are computed, not tabulated;
 *   - all working buffers are file-scope statics: no malloc, no big stack
 *     frames (the old 3DS main thread has little headroom);
 *   - qrEncode() is NOT reentrant (single-threaded app, called from the UI
 *     thread only).
 *
 * The exact same algorithm exists as a Python mirror inside
 * tools/wifi_transfer_test.py, where it is compared bit-for-bit with the
 * locally installed `qrcode` library (qrcode 8.2) for every version and many
 * payload sizes.  Keep both files in sync when changing this code.
 */
#include "qr.h"

#include <stdio.h>
#include <string.h>

#include "render.h"   /* rdRect() - qr.c and the UI live in the same app */

/* ------------------------------------------------------------------------- */
/* static tables (ISO/IEC 18004, ECC level M)                                */
/* ------------------------------------------------------------------------- */

/* data codewords per version, v1..v10 (index 0 unused) */
static const unsigned char s_qrDataCw[11] = {
    0, 16, 28, 44, 64, 86, 108, 124, 154, 182, 216
};

/* total codewords (data + EC) per version, v1..v10 */
static const unsigned short s_qrTotalCw[11] = {
    0, 26, 44, 70, 100, 134, 172, 196, 242, 292, 346
};

/* data codewords of each RS block per version, zero padded (v1..v10) */
static const unsigned char s_qrBlockData[11][5] = {
    { 0 },
    { 16 },
    { 28 },
    { 44 },
    { 32, 32 },
    { 43, 43 },
    { 27, 27, 27, 27 },
    { 31, 31, 31, 31 },
    { 38, 38, 39, 39 },
    { 36, 36, 36, 37, 37 },
    { 43, 43, 43, 43, 44 }
};

/* alignment pattern centre positions per version, zero padded (v1..v10) */
static const unsigned char s_qrAlign[11][4] = {
    { 0 },
    { 0 },
    { 6, 18 },
    { 6, 22 },
    { 6, 26 },
    { 6, 30 },
    { 6, 34 },
    { 6, 22, 38 },
    { 6, 24, 42 },
    { 6, 26, 46 },
    { 6, 28, 50 }
};

/* remainder bits after the codewords (ISO/IEC 18004 table), v1..v10 */
static const unsigned char s_qrRemainder[11] = {
    0, 0, 7, 7, 7, 7, 7, 0, 0, 0, 0
};

/* FNV-1a hashes of two reference matrices; generated and verified by
 * tools/wifi_transfer_test.py (which cross-checks the matrix against the
 * `qrcode` library).  If qrSelfTest() fails on the 3DS the runtime encoder
 * diverged from the verified reference. */
static const u32 s_qrSelfTestHash[2] = { 0x07AC1976u, 0x16840A34u };
static const char *const s_qrSelfTestShort = "http://192.168.1.116:8080/";
static const char *const s_qrSelfTestLongPrefix = "http://abc:8080/";
#define QR_SELFTEST_LONG_FILL 190

/* ------------------------------------------------------------------------- */
/* GF(256) / Reed-Solomon                                                    */
/* ------------------------------------------------------------------------- */

static unsigned char s_qrExp[512];
static unsigned char s_qrLog[256];
static bool s_qrGfReady;

static void qrGfInit(void)
{
    if (s_qrGfReady) return;
    int x = 1;
    for (int i = 0; i < 255; i++) {
        s_qrExp[i] = (unsigned char)x;
        s_qrLog[x] = (unsigned char)i;
        x <<= 1;
        if (x & 0x100) x ^= 0x11D;
    }
    for (int i = 255; i < 512; i++) s_qrExp[i] = s_qrExp[i - 255];
    s_qrGfReady = true;
}

static unsigned char qrGfMul(unsigned char a, unsigned char b)
{
    if (a == 0 || b == 0) return 0;
    return s_qrExp[s_qrLog[a] + s_qrLog[b]];
}

/* Generator polynomial for ecLen EC codewords:
 * gen[0] = 1 (leading), gen[ecLen] = constant term, descending powers. */
static void qrRsGenerator(unsigned char *gen, int ecLen)
{
    memset(gen, 0, (size_t)(ecLen + 1));
    gen[0] = 1;
    int deg = 0;
    for (int i = 0; i < ecLen; i++) {
        unsigned char e = s_qrExp[i];
        /* Q(x) = (x + e) * P(x), descending in place */
        gen[deg + 1] = qrGfMul(gen[deg], e);
        for (int j = deg; j >= 1; j--) {
            gen[j] = (unsigned char)(gen[j] ^ qrGfMul(gen[j - 1], e));
        }
        deg++;
    }
}

/* Remainder of data(x) * x^ecLen divided by the generator polynomial. */
static void qrRsEncode(const unsigned char *data, int dataLen, int ecLen,
                       unsigned char *ec)
{
    unsigned char gen[27];
    qrRsGenerator(gen, ecLen);
    memset(ec, 0, (size_t)ecLen);
    for (int i = 0; i < dataLen; i++) {
        unsigned char factor = (unsigned char)(data[i] ^ ec[0]);
        memmove(ec, ec + 1, (size_t)(ecLen - 1));
        ec[ecLen - 1] = 0;
        if (factor) {
            for (int j = 0; j < ecLen; j++) {
                ec[j] = (unsigned char)(ec[j] ^ qrGfMul(gen[j + 1], factor));
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* BCH (format / version information)                                        */
/* ------------------------------------------------------------------------- */

#define QR_G15      ((1u << 10) | (1u << 8) | (1u << 5) | (1u << 4) | \
                     (1u << 2) | (1u << 1) | (1u << 0))
#define QR_G18      ((1u << 12) | (1u << 11) | (1u << 10) | (1u << 9) | \
                     (1u << 8) | (1u << 5) | (1u << 2) | (1u << 0))
#define QR_G15_MASK ((1u << 14) | (1u << 12) | (1u << 10) | (1u << 4) | \
                     (1u << 1))

static unsigned qrBchDigit(unsigned data)
{
    unsigned digit = 0;
    while (data) {
        digit++;
        data >>= 1;
    }
    return digit;
}

static unsigned qrBchTypeInfo(unsigned data)
{
    unsigned d = data << 10;
    while ((int)qrBchDigit(d) - (int)qrBchDigit(QR_G15) >= 0) {
        d ^= QR_G15 << (qrBchDigit(d) - qrBchDigit(QR_G15));
    }
    return ((data << 10) | d) ^ QR_G15_MASK;
}

static unsigned qrBchTypeNumber(unsigned data)
{
    unsigned d = data << 12;
    while ((int)qrBchDigit(d) - (int)qrBchDigit(QR_G18) >= 0) {
        d ^= QR_G18 << (qrBchDigit(d) - qrBchDigit(QR_G18));
    }
    return (data << 12) | d;
}

/* ------------------------------------------------------------------------- */
/* bit buffer / module matrix                                                */
/* ------------------------------------------------------------------------- */

#define QR_MAX_BITS    (216 * 8 + 32)   /* data codewords * 8 + slack */
#define QR_MAX_CW      346

static unsigned char s_qrBits[QR_MAX_BITS];
static int           s_qrBitLen;
static unsigned char s_qrMod[64][64];
static unsigned char s_qrFn[64][64];    /* 1 = function module (not data) */

static void qrPutBits(unsigned value, int nbits)
{
    for (int i = nbits - 1; i >= 0; i--) {
        s_qrBits[s_qrBitLen++] = (unsigned char)((value >> i) & 1u);
    }
}

static void qrSetFn(int size, int row, int col, int dark)
{
    if (row < 0 || row >= size || col < 0 || col >= size) return;
    s_qrMod[row][col] = (unsigned char)(dark ? 1 : 0);
    s_qrFn[row][col] = 1;
}

/* Build the full module matrix.  Returns false if the data does not fit. */
static bool qrBuildMatrix(int version, const unsigned char *final, int totalCw)
{
    const int size = version * 4 + 17;
    memset(s_qrMod, 0, sizeof(s_qrMod));
    memset(s_qrFn, 0, sizeof(s_qrFn));

    /* ---- finder patterns + separators (clipped -1..7 loop) ---- */
    /* three corners: (0,0) top-left, (0,size-7) top-right, (size-7,0) bottom-left */
    for (int f = 0; f < 3; f++) {
        int br = (f == 2) ? size - 7 : 0;
        int bc = (f == 1) ? size - 7 : 0;
        for (int r = -1; r <= 7; r++) {
            int rr = br + r;
            if (rr < 0 || rr >= size) continue;
            for (int c = -1; c <= 7; c++) {
                int cc = bc + c;
                if (cc < 0 || cc >= size) continue;
                int dark = ((r >= 0 && r <= 6 && (c == 0 || c == 6)) ||
                            (c >= 0 && c <= 6 && (r == 0 || r == 6)) ||
                            (r >= 2 && r <= 4 && c >= 2 && c <= 4));
                qrSetFn(size, rr, cc, dark);
            }
        }
    }

    /* ---- alignment patterns ---- */
    for (int i = 0; i < 4; i++) {
        int row = s_qrAlign[version][i];
        if (!row) continue;
        for (int j = 0; j < 4; j++) {
            int col = s_qrAlign[version][j];
            if (!col) continue;
            if (s_qrFn[row][col]) continue;   /* overlaps a finder */
            for (int r = -2; r <= 2; r++) {
                for (int c = -2; c <= 2; c++) {
                    int dark = (r == -2 || r == 2 || c == -2 || c == 2 ||
                                (r == 0 && c == 0));
                    qrSetFn(size, row + r, col + c, dark);
                }
            }
        }
    }

    /* ---- timing patterns ---- */
    for (int r = 8; r < size - 8; r++) {
        if (!s_qrFn[r][6]) qrSetFn(size, r, 6, (r & 1) == 0);
    }
    for (int c = 8; c < size - 8; c++) {
        if (!s_qrFn[6][c]) qrSetFn(size, 6, c, (c & 1) == 0);
    }

    /* ---- format information (ECC M = 0b00, mask 0 = 0b000) ---- */
    {
        unsigned fmt = qrBchTypeInfo((0u << 3) | 0u);
        for (int i = 0; i < 15; i++) {
            int dark = (int)((fmt >> i) & 1u);
            if (i < 6) qrSetFn(size, i, 8, dark);
            else if (i < 8) qrSetFn(size, i + 1, 8, dark);
            else qrSetFn(size, size - 15 + i, 8, dark);
        }
        for (int i = 0; i < 15; i++) {
            int dark = (int)((fmt >> i) & 1u);
            if (i < 8) qrSetFn(size, 8, size - i - 1, dark);
            else if (i < 9) qrSetFn(size, 8, 15 - i - 1 + 1, dark);
            else qrSetFn(size, 8, 15 - i - 1, dark);
        }
        qrSetFn(size, size - 8, 8, 1);        /* fixed dark module */
    }

    /* ---- version information (v7+) ---- */
    if (version >= 7) {
        unsigned ver = qrBchTypeNumber((unsigned)version);
        for (int i = 0; i < 18; i++) {
            int dark = (int)((ver >> i) & 1u);
            qrSetFn(size, i / 3, i % 3 + size - 8 - 3, dark);
        }
        for (int i = 0; i < 18; i++) {
            int dark = (int)((ver >> i) & 1u);
            qrSetFn(size, i % 3 + size - 8 - 3, i / 3, dark);
        }
    }

    /* ---- sanity: the function-module map must have exactly the expected
       number of cells (size^2 - codeword bits - remainder bits).  This makes
       a placement bug (e.g. a wrong finder corner) fail loudly instead of
       silently producing an unscannable symbol. ---- */
    {
        int fnCount = 0;
        for (int r = 0; r < size; r++) {
            for (int c = 0; c < size; c++) {
                if (s_qrFn[r][c]) fnCount++;
            }
        }
        const int expectedFn = size * size - totalCw * 8 -
                               (int)s_qrRemainder[version];
        if (fnCount != expectedFn) return false;
    }

    /* ---- codeword placement: bottom-right zigzag, skip timing column 6 ---- */
    {
        int inc = -1;
        int row = size - 1;
        int bitIndex = 7;
        int byteIndex = 0;
        int placed = 0;
        for (int col = size - 1; col >= 1; col -= 2) {
            int cc = (col <= 6) ? col - 1 : col;
            for (;;) {
                int cs[2];
                cs[0] = cc;
                cs[1] = cc - 1;
                for (int k = 0; k < 2; k++) {
                    int c = cs[k];
                    if (s_qrFn[row][c]) continue;
                    int dark = 0;
                    if (byteIndex < totalCw) {
                        dark = (final[byteIndex] >> bitIndex) & 1;
                    }
                    if (((row + c) & 1) == 0) dark ^= 1;   /* mask pattern 0 */
                    s_qrMod[row][c] = (unsigned char)dark;
                    placed++;
                    bitIndex--;
                    if (bitIndex < 0) {
                        byteIndex++;
                        bitIndex = 7;
                    }
                }
                row += inc;
                if (row < 0 || row >= size) {
                    row -= inc;
                    inc = -inc;
                    break;
                }
            }
        }
        if (placed != totalCw * 8 + (int)s_qrRemainder[version]) {
            /* Not every codeword bit was placed: internal inconsistency. */
            return false;
        }
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* public API                                                                */
/* ------------------------------------------------------------------------- */

bool qrEncode(const char *text, QrCode *out)
{
    if (!text || !out) return false;
    const int len = (int)strlen(text);
    if (len <= 0 || len > 213) return false;
    qrGfInit();

    /* ---- version selection (byte mode: 4 mode bits + count + 8*len) ---- */
    int version = 0;
    for (int v = 1; v <= 10; v++) {
        int countBits = (v < 10) ? 8 : 16;
        if (4 + countBits + 8 * len <= (int)s_qrDataCw[v] * 8) {
            version = v;
            break;
        }
    }
    if (!version) return false;

    const int dataCw = s_qrDataCw[version];
    const int bitLimit = dataCw * 8;

    /* ---- 1. bit stream ---- */
    s_qrBitLen = 0;
    qrPutBits(0x4u, 4);                              /* byte mode */
    qrPutBits((unsigned)len, (version < 10) ? 8 : 16);
    for (int i = 0; i < len; i++) {
        qrPutBits((unsigned char)text[i], 8);
    }
    if (s_qrBitLen > bitLimit) return false;
    int term = bitLimit - s_qrBitLen;
    if (term > 4) term = 4;
    for (int i = 0; i < term; i++) s_qrBits[s_qrBitLen++] = 0;
    while (s_qrBitLen % 8) s_qrBits[s_qrBitLen++] = 0;

    unsigned char cw[216];
    int cwCount = s_qrBitLen / 8;
    for (int i = 0; i < cwCount; i++) {
        unsigned value = 0;
        for (int b = 0; b < 8; b++) {
            value = (value << 1) | s_qrBits[i * 8 + b];
        }
        cw[i] = (unsigned char)value;
    }
    int pad = 0;
    while (cwCount < dataCw) {
        cw[cwCount++] = (unsigned char)((pad % 2 == 0) ? 0xEC : 0x11);
        pad++;
    }

    /* ---- 2. split into RS blocks, compute EC ---- */
    int nblocks = 0;
    for (int k = 0; k < 5; k++) {
        if (s_qrBlockData[version][k]) nblocks++;
    }
    if (!nblocks) return false;
    const int ecLen = (s_qrTotalCw[version] - dataCw) / nblocks;
    if (ecLen <= 0 || ecLen > 26) return false;

    unsigned char dc[5][44];
    unsigned char ec[5][26];
    int maxDc = 0;
    int offset = 0;
    for (int b = 0; b < nblocks; b++) {
        int n = s_qrBlockData[version][b];
        if (n > 44 || offset + n > dataCw) return false;
        memcpy(dc[b], cw + offset, (size_t)n);
        offset += n;
        if (n > maxDc) maxDc = n;
        qrRsEncode(dc[b], n, ecLen, ec[b]);
    }
    if (offset != dataCw) return false;

    /* ---- 3. interleave ---- */
    unsigned char finalCw[QR_MAX_CW];
    int fi = 0;
    for (int i = 0; i < maxDc; i++) {
        for (int b = 0; b < nblocks; b++) {
            if (i < s_qrBlockData[version][b]) finalCw[fi++] = dc[b][i];
        }
    }
    for (int i = 0; i < ecLen; i++) {
        for (int b = 0; b < nblocks; b++) finalCw[fi++] = ec[b][i];
    }
    if (fi != (int)s_qrTotalCw[version]) return false;

    /* ---- 4. matrix ---- */
    if (!qrBuildMatrix(version, finalCw, fi)) return false;

    memset(out, 0, sizeof(*out));
    out->size = version * 4 + 17;
    for (int r = 0; r < out->size; r++) {
        for (int c = 0; c < out->size; c++) {
            out->modules[r][c] = s_qrMod[r][c];
        }
    }
    return true;
}

void qrDraw(const QrCode *qr, float x, float y, float module_px,
            uint32_t dark, uint32_t light)
{
    if (!qr || qr->size < 21 || qr->size > QR_MAX_MODULES) return;
    if (module_px <= 0.0f) return;
    const float ox = x + QR_QUIET_MODULES * module_px;
    const float oy = y + QR_QUIET_MODULES * module_px;

    /* quiet zone (also the light background of the code itself) */
    rdRect(x, y, (float)(qr->size + 2 * QR_QUIET_MODULES) * module_px,
           (float)(qr->size + 2 * QR_QUIET_MODULES) * module_px, light);

    for (int row = 0; row < qr->size; row++) {
        int col = 0;
        while (col < qr->size) {
            if (!qr->modules[row][col]) {
                col++;
                continue;
            }
            int start = col;
            while (col < qr->size && qr->modules[row][col]) col++;
            rdRect(ox + (float)start * module_px, oy + (float)row * module_px,
                   (float)(col - start) * module_px, module_px, dark);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* runtime self test                                                         */
/* ------------------------------------------------------------------------- */

static unsigned qrHash(const QrCode *qr)
{
    unsigned h = 0x811C9DC5u;
    h = (h ^ (unsigned)(qr->size & 0xFF)) * 0x01000193u;
    h = (h ^ (unsigned)((qr->size >> 8) & 0xFF)) * 0x01000193u;
    for (int r = 0; r < qr->size; r++) {
        for (int c = 0; c < qr->size; c++) {
            h = (h ^ (unsigned)(qr->modules[r][c] ? 1u : 0u)) * 0x01000193u;
        }
    }
    return h;
}

bool qrSelfTest(char *detail, size_t detailCap)
{
    QrCode qr;
    if (!qrEncode(s_qrSelfTestShort, &qr)) {
        if (detail && detailCap) snprintf(detail, detailCap, "encode short failed");
        return false;
    }
    unsigned h1 = qrHash(&qr);
    if (h1 != s_qrSelfTestHash[0]) {
        if (detail && detailCap) {
            snprintf(detail, detailCap, "short hash 0x%08lX want 0x%08lX size=%d",
                     (unsigned long)h1, (unsigned long)s_qrSelfTestHash[0], qr.size);
        }
        return false;
    }

    char text[32 + QR_SELFTEST_LONG_FILL + 1];
    size_t prefix = strlen(s_qrSelfTestLongPrefix);
    memcpy(text, s_qrSelfTestLongPrefix, prefix);
    for (int i = 0; i < QR_SELFTEST_LONG_FILL; i++) {
        text[prefix + (size_t)i] = 'x';
    }
    text[prefix + QR_SELFTEST_LONG_FILL] = 0;
    if (!qrEncode(text, &qr)) {
        if (detail && detailCap) snprintf(detail, detailCap, "encode long failed");
        return false;
    }
    unsigned h2 = qrHash(&qr);
    if (h2 != s_qrSelfTestHash[1]) {
        if (detail && detailCap) {
            snprintf(detail, detailCap, "long hash 0x%08lX want 0x%08lX size=%d",
                     (unsigned long)h2, (unsigned long)s_qrSelfTestHash[1], qr.size);
        }
        return false;
    }

    if (detail && detailCap) {
        snprintf(detail, detailCap, "v2=0x%08lX v10=0x%08lX (sizes %d/%d)",
                 (unsigned long)h1, (unsigned long)h2, 25, 57);
    }
    return true;
}
