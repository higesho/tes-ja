/* 絵（IMG / MNU）の日本語化: 原作の絵を解読して pics.bin の差分（四角い部分）を当て、無圧縮の絵にする
   pics.bin: "ARJX" u32 件数, {char 名前[13], u16 x, u16 y, u16 w, u16 h, 画素（元との XOR） w*h}*
   圧縮の解読は OpenTESArena（Compression.h）を C に写したもの */
#include "arenajp.h"
#include <stdlib.h>

static uint8_t *g_pics;
static uint32_t g_picsize;

static const struct { const char *n; int w, h; } RAWIMG[] = {
    {"ARENARW.IMG",16,16},{"CITY.IMG",16,11},{"DITHER.IMG",8,100},{"DITHER2.IMG",8,100},{"DUNGEON.IMG",14,8},
    {"DZTTAV.IMG",32,34},{"NOCAMP.IMG",25,19},{"NOSPELL.IMG",25,19},{"P1.IMG",320,53},{"POPTALK.IMG",320,77},
    {"S2.IMG",320,36},{"SLIDER.IMG",289,7},{"TOWN.IMG",9,10},{"UPDOWN.IMG",8,16},{"VILLAGE.IMG",8,8}};

static void Type04(const uint8_t *s, const uint8_t *e, uint8_t *out, int n)
{
    uint8_t hist[4096];
    int hp = 0, o = 0, bits = 0, mask = 0;
    memset(hist, 0x20, sizeof hist);
    while (s < e && o < n) {
        if (!bits) { bits = 8; mask = *s++; } else mask >>= 1;
        if (mask & 1) {
            if (s >= e) break;
            hist[hp++ & 0xFFF] = *s; out[o++] = *s++;
        } else {
            int b1, b2, cnt, cp, i;
            if (e - s < 2) break;
            b1 = *s++; b2 = *s++;
            cnt = (b2 & 0x0F) + 3; cp = (((b2 & 0xF0) << 4) | b1) + 18;
            for (i = 0; i < cnt && o < n; i++) { uint8_t v = hist[cp++ & 0xFFF]; hist[hp++ & 0xFFF] = v; out[o++] = v; }
        }
        bits--;
    }
    while (o < n) out[o++] = 0;
}

/* Type04 の逆。窓 4096・長さ 3〜18 の LZSS。書いた長さを返す（cap に収まらなければ 0） */
static uint32_t Pack04(const uint8_t *in, int n, uint8_t *out, uint32_t cap)
{
    int *head = (int *)malloc(4096 * sizeof(int)), *prev = (int *)malloc(n * sizeof(int));
    int i = 0, k, bits = 8;
    uint32_t o = 0, mp = 0;
    if (!head || !prev) { free(head); free(prev); return 0; }
    for (k = 0; k < 4096; k++) head[k] = -1;
#define HASH(q) (((in[q] << 4) ^ (in[(q) + 1] << 2) ^ in[(q) + 2]) & 0xFFF)
    while (i < n) {
        int best = 0, at = 0, tries = 256, c, step;
        if (o + 3 > cap) { o = 0; break; }
        if (bits == 8) { mp = o++; out[mp] = 0; bits = 0; }
        if (i + 3 <= n)
            for (c = head[HASH(i)]; c >= 0 && i - c < 4096 && tries--; c = prev[c]) {
                int l = 0;
                while (l < 18 && i + l < n && in[c + l] == in[i + l]) l++;
                if (l > best) { best = l; at = c; if (l == 18) break; }
            }
        if (best >= 3) {
            int pos = (at - 18) & 0xFFF;
            out[o++] = (uint8_t)pos;
            out[o++] = (uint8_t)(((pos >> 4) & 0xF0) | (best - 3));
            step = best;
        } else { out[mp] |= (uint8_t)(1 << bits); out[o++] = in[i]; step = 1; }
        bits++;
        while (step--) {
            if (i + 3 <= n) { int h = HASH(i); prev[i] = head[h]; head[h] = i; }
            i++;
        }
    }
#undef HASH
    free(head); free(prev);
    return o;
}

static uint8_t HIGH[256], LOWC[256];
static void InitTables(void)
{
    int i = 0, v, c;
    static const int hb[][2] = { {0,32},{1,16},{2,16},{3,16} };
    if (LOWC[0]) return;
    for (v = 0; v < 4; v++) for (c = 0; c < hb[v][1]; c++) HIGH[i++] = (uint8_t)hb[v][0];
    for (v = 4; v < 12; v++) for (c = 0; c < 8; c++) HIGH[i++] = (uint8_t)v;
    for (v = 12; v < 24; v++) for (c = 0; c < 4; c++) HIGH[i++] = (uint8_t)v;
    for (v = 24; v < 48; v++) for (c = 0; c < 2; c++) HIGH[i++] = (uint8_t)v;
    for (v = 48; v < 64; v++) HIGH[i++] = (uint8_t)v;
    i = 0;
    for (c = 0; c < 32; c++) LOWC[i++] = 3;
    for (c = 0; c < 48; c++) LOWC[i++] = 4;
    for (c = 0; c < 64; c++) LOWC[i++] = 5;
    for (c = 0; c < 48; c++) LOWC[i++] = 6;
    for (c = 0; c < 48; c++) LOWC[i++] = 7;
    for (c = 0; c < 16; c++) LOWC[i++] = 8;
}

static void Type08(const uint8_t *s, const uint8_t *e, uint8_t *out, int n)
{
    static uint8_t hist[4096];
    static uint16_t idxmap[941], tree[627], freq[627];
    uint16_t bm = 0;
    int vb = 0, hp = 0, o = 0, i, k;
    InitTables();
    memset(hist, 0x20, sizeof hist);
    for (i = 0; i < 626; i++) idxmap[i] = (uint16_t)((i >> 1) + 314);
    idxmap[626] = 0;
    for (i = 627; i < 941; i++) idxmap[i] = (uint16_t)(i - 627);
    for (i = 0; i < 314; i++) tree[i] = (uint16_t)(627 + i);
    for (i = 314; i < 627; i++) tree[i] = (uint16_t)((i - 314) * 2);
    for (i = 0; i < 314; i++) freq[i] = 1;
    for (i = 314, k = 0; i < 627; i++, k += 2) freq[i] = (uint16_t)(freq[k] + freq[k + 1]);
#define FILL() while (vb < 9) { if (s < e) bm |= (uint16_t)(*s++ << (8 - vb)); vb += 8; }
    while (o < n) {
        uint16_t node = tree[626], fi, cw;
        while (node < 627) {
            FILL();
            node = tree[node + ((bm >> 15) & 1)];
            bm <<= 1; vb--;
        }
        fi = idxmap[node];
        do {
            uint16_t f, ni;
            freq[fi]++;
            f = freq[fi]; ni = (uint16_t)(fi + 1);
            if (ni < 627 && freq[ni] < f) {
                uint16_t t, m;
                while (ni < 627 && freq[ni] < f) ni++;
                ni--;
                freq[fi] = freq[ni]; freq[ni] = f;
                t = tree[fi]; tree[fi] = tree[ni]; tree[ni] = t;
                m = tree[ni]; idxmap[m] = ni; if (m < 627) idxmap[m + 1] = ni;
                m = tree[fi]; idxmap[m] = fi; if (m < 627) idxmap[m + 1] = fi;
                fi = ni;
            }
            fi = idxmap[fi];
        } while (fi != 0);
        cw = (uint16_t)(node - 627);
        if (cw < 256) { hist[hp++ & 0xFFF] = (uint8_t)cw; out[o++] = (uint8_t)cw; }
        else {
            uint8_t ti; uint16_t oh, bc, ol, cp, cnt, j;
            FILL();
            ti = (uint8_t)(bm >> 8); bm <<= 8; vb -= 8;
            oh = (uint16_t)(HIGH[ti] << 6); bc = (uint16_t)(LOWC[ti] - 2); ol = ti;
            for (j = 0; j < bc; j++) { FILL(); ol = (uint16_t)((ol << 1) | ((bm >> 15) & 1)); bm <<= 1; vb--; }
            cp = (uint16_t)(hp - (oh | (ol & 0x3F)) - 1);
            cnt = (uint16_t)(cw - 256 + 3);
            for (j = 0; j < cnt && o < n; j++) { uint8_t v = hist[cp++ & 0xFFF]; hist[hp++ & 0xFFF] = v; out[o++] = v; }
        }
    }
#undef FILL
}

/* pics.bin の名前の欄は 13 バイト。13 字の名前（「_SCROLL03.IMG」など）は終わりの 0 が無いので、欄の長さで切って比べる */
static int NameEq(const uint8_t *field, const char *name)
{
    char b[14];
    memcpy(b, field, 13); b[13] = 0;
    return !lstrcmpiA(b, name);
}

/* 名前の欄が「name#枠番号」（CIF の枠を丸ごと描き直したもの）なら枠番号、違えば -1 */
static int CifFrame(const uint8_t *field, const char *name)
{
    char b[14];
    int l = lstrlenA(name);
    memcpy(b, field, 13); b[13] = 0;
    if (l > 11 || b[l] != '#' || b[l + 1] < '0' || b[l + 1] > '9') return -1;
    b[l] = 0;
    if (lstrcmpiA(b, name)) return -1;
    return b[l + 1] - '0';
}

/* 描き直した枠の (x, y, w, h, 画素) を探す。画素は 0 が透明 */
static const uint8_t *CifFind(const char *name, int frame)
{
    uint32_t cnt = *(uint32_t *)(g_pics + 4), p = 8, k;
    for (k = 0; k < cnt && p + 21 <= g_picsize; k++) {
        uint16_t pw = *(uint16_t *)(g_pics + p + 17), ph = *(uint16_t *)(g_pics + p + 19);
        if (CifFrame(g_pics + p, name) == frame) return g_pics + p + 13;
        p += 21 + pw * ph;
    }
    return NULL;
}

/* CIF（12 バイトの頭＋中身の枠が続く）の枠を、描き直したものは無圧縮の枠に差し替える。
   ゲームは枠を頭の長さでたどり、頭の位置・大きさで描くので、大きさが変わってもよい */
static uint8_t *CifPatch(const char *name, const uint8_t *d, uint32_t n, uint32_t *outn)
{
    uint32_t p = 0, o = 0, cap = n + 16384;
    uint8_t *out = (uint8_t *)malloc(cap);
    int k = 0;
    while (p + 12 <= n) {
        uint16_t ln = *(uint16_t *)(d + p + 10), fl = *(uint16_t *)(d + p + 8);
        const uint8_t *f = CifFind(name, k);
        uint32_t need = f ? 12u + *(uint16_t *)(f + 4) * *(uint16_t *)(f + 6) : 12u + ln;
        if (p + 12 + ln > n) break;
        if (o + need > cap) { cap = o + need + 16384; out = (uint8_t *)realloc(out, cap); }
        if (f) {
            uint16_t fw = *(uint16_t *)(f + 4), fh = *(uint16_t *)(f + 6);
            memcpy(out + o, f, 8);
            *(uint16_t *)(out + o + 8) = (uint16_t)(fl & 0xFF00);
            *(uint16_t *)(out + o + 10) = (uint16_t)(fw * fh);
            memcpy(out + o + 12, f + 8, fw * fh);
        } else memcpy(out + o, d + p, need);
        o += need; p += 12 + ln; k++;
    }
    if (p < n) { /* 余りはそのまま */
        if (o + (n - p) > cap) out = (uint8_t *)realloc(out, o + (n - p));
        memcpy(out + o, d + p, n - p); o += n - p;
    }
    *outn = o;
    return out;
}

/* 名前の差分があれば、新しい中身（malloc）を返す。なければ NULL */
uint8_t *Img_Patch(const char *name, const uint8_t *d, uint32_t n, uint32_t *outn)
{
    uint32_t cnt, p = 8, k, rawsz = 0;
    int w = 0, h = 0, raw = -1, i, hit = 0;
    uint16_t flags = 0, len = 0;
    uint8_t *pix = NULL, *out;
    if (!g_pics) return NULL;
    for (k = 0; k < 10; k++)
        if (CifFind(name, (int)k)) return CifPatch(name, d, n, outn);
    cnt = *(uint32_t *)(g_pics + 4);
    for (k = 0; k < cnt && p + 21 <= g_picsize; k++) {
        uint16_t pw = *(uint16_t *)(g_pics + p + 17), ph = *(uint16_t *)(g_pics + p + 19);
        if (NameEq(g_pics + p, name)) { hit = 1; break; }
        p += 21 + pw * ph;
    }
    if (!hit) return NULL;
    for (i = 0; i < (int)(sizeof RAWIMG / sizeof RAWIMG[0]); i++)
        if (!lstrcmpiA(name + (name[0] == '_'), RAWIMG[i].n)) { raw = i; w = RAWIMG[i].w; h = RAWIMG[i].h; }
    if (raw >= 0) {
        rawsz = w * h;
        if (n < rawsz) return NULL;
        pix = (uint8_t *)malloc(rawsz); memcpy(pix, d, rawsz);
    } else {
        if (n < 12) return NULL;
        w = *(uint16_t *)(d + 4); h = *(uint16_t *)(d + 6);
        flags = *(uint16_t *)(d + 8); len = *(uint16_t *)(d + 10);
        if (w <= 0 || h <= 0 || w * h > 64000 || 12u + len > n) return NULL;
        pix = (uint8_t *)malloc(w * h);
        if ((flags & 0xFF) == 0) { if (12u + w * h > n) { free(pix); return NULL; } memcpy(pix, d + 12, w * h); }
        else if ((flags & 0xFF) == 4) Type04(d + 12, d + 12 + len, pix, w * h);
        else if ((flags & 0xFF) == 8) Type08(d + 14, d + 12 + len, pix, w * h);
        else { free(pix); return NULL; }
    }
    /* 差分を当てる（同じ名前の四角が続けて並んでいる） */
    p = 8;
    for (k = 0; k < cnt && p + 21 <= g_picsize; k++) {
        const char *nm = (const char *)g_pics + p;
        int x = *(uint16_t *)(g_pics + p + 13), y = *(uint16_t *)(g_pics + p + 15);
        int pw = *(uint16_t *)(g_pics + p + 17), ph = *(uint16_t *)(g_pics + p + 19), r;
        const uint8_t *s = g_pics + p + 21;
        p += 21 + pw * ph;
        if (!NameEq((const uint8_t *)nm, name)) continue;
        /* 画素は元の絵との XOR（原作の画素そのものは持たない） */
        for (r = 0; r < ph; r++)
            if (y + r < h && x + pw <= w) {
                uint8_t *q = pix + (y + r) * w + x; const uint8_t *t = s + r * pw; int i;
                for (i = 0; i < pw; i++) q[i] ^= t[i];
            }
    }
    if (raw >= 0) { *outn = rawsz; return pix; }
    {
        /* 色の表の後ろの残り（TAMRIEL.MNU の州ごとのクリック判定の型など）もそのまま付ける。
           落とすと、旅の地図で州を押しても反応しない所ができる */
        uint32_t tail = n - (12 + len);
        /* ゲームは 64KB を超える絵を読めない（キャラ作成の地図が真っ黒になり、旅の移動も乱れる）。
           超えるときは 0x04 形式で圧縮する。元に戻せることを確かめてから使う */
        if (12u + w * h + tail > 0xFFFF) {
            uint32_t pn;
            uint8_t *chk = (uint8_t *)malloc(w * h);
            out = (uint8_t *)malloc(0x10000);
            pn = Pack04(pix, w * h, out + 12, 0xFFFF - 12 - (tail < 0xF000 ? tail : 0xF000));
            if (pn) Type04(out + 12, out + 12 + pn, chk, w * h);
            if (pn && 12 + pn + tail <= 0xFFFF && !memcmp(chk, pix, w * h)) {
                memcpy(out, d, 12);
                *(uint16_t *)(out + 8) = (uint16_t)((flags & 0xFF00) | 4);
                *(uint16_t *)(out + 10) = (uint16_t)pn;
                if (tail) memcpy(out + 12 + pn, d + 12 + len, tail);
                *outn = 12 + pn + tail;
                free(chk); free(pix);
                return out;
            }
            free(chk); free(out);
        }
        out = (uint8_t *)malloc(12 + w * h + tail);
        memcpy(out, d, 12);
        *(uint16_t *)(out + 8) = (uint16_t)(flags & 0xFF00);
        *(uint16_t *)(out + 10) = (uint16_t)(w * h);
        memcpy(out + 12, pix, w * h);
        if (tail) memcpy(out + 12 + w * h, d + 12 + len, tail);
        *outn = 12 + w * h + tail;
        free(pix);
        return out;
    }
}

int Img_Has(const char *name)
{
    uint32_t cnt, p = 8, k;
    if (!g_pics) return 0;
    cnt = *(uint32_t *)(g_pics + 4);
    for (k = 0; k < cnt && p + 21 <= g_picsize; k++) {
        uint16_t pw = *(uint16_t *)(g_pics + p + 17), ph = *(uint16_t *)(g_pics + p + 19);
        if (NameEq(g_pics + p, name) || CifFrame(g_pics + p, name) >= 0) return 1;
        p += 21 + pw * ph;
    }
    return 0;
}

void Img_Load(const char *path)
{
    g_pics = ReadAll(path, &g_picsize);
    if (g_pics && (g_picsize < 8 || memcmp(g_pics, "ARJX", 4))) { free(g_pics); g_pics = NULL; }
    LogF("絵の差分 %s", g_pics ? "あり" : "なし");
}

int Img_Any(void) { return g_pics != NULL; }
