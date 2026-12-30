/* 日本語の字を、DOSBox が拡大して窓へ送る直前に 16 ドットの字形で描き直す
   ・CB_Draw が 8 ドットの字を描くたびに、画面上の位置・字・色を記録する（Hires_Note）
   ・RENDER_EndUpdate が GFX_EndUpdate を呼ぶところで、拡大前の画面（scalerSourceCache）に
     その 8 ドットの字が本当にあるかを確かめ、あれば拡大後の出力に 16 ドットの字を描く
   ・ゲーム側の画面は 8 ドットのままなので、箱の大きさや折り返しは変わらない */
#include "arenajp.h"
#include <stdlib.h>

/* ---- DOSBox の render（render.h の Render_t）と関数。番地は版ごとの表（arenajp.h の DbxAddr） ---- */
#define R_SRC_WIDTH     (*(volatile uint32_t *)g_dbx->r_srcw)
#define R_SRC_HEIGHT    (*(volatile uint32_t *)g_dbx->r_srch)
#define R_OUTMODE       (*(volatile uint32_t *)g_dbx->r_outmode)   /* 0=8 1=15 2=16 3=32 */
#define R_CACHEPITCH    (*(volatile uint32_t *)g_dbx->r_cachepitch)
#define R_CACHEREAD     (*(uint8_t * volatile *)g_dbx->r_cacheread)
#define R_LUT16         ((volatile uint16_t *)g_dbx->r_lut)
#define R_LUT32         ((volatile uint32_t *)g_dbx->r_lut)
#define SCALER_ASPECT   ((volatile uint8_t *)g_dbx->aspect)
#define GFX_STARTUPDATE (g_dbx->gstart)
#define CALL_ENDUPDATE  (g_dbx->callend)                            /* call GFX_EndUpdate（RENDER_EndUpdate の中） */
#define GFX_ENDUPDATE   (g_dbx->gend)

typedef int (__cdecl *StartFn)(uint8_t **, uint32_t *);
typedef void (__cdecl *EndFn)(const uint16_t *);
static StartFn g_start;          /* GFX_StartUpdate の元（入口を写した踏み台） */
static uint8_t *g_out;           /* この画面の出力の先頭 */
static uint32_t g_outpitch;
static int g_xscale;             /* 横の倍率（CalcXScale） */
static uint8_t *g_font16;

/* ---- 字の記録 ---- */
typedef struct { int16_t x, y; uint8_t c1, c2, col, used; uint32_t last; uint16_t seg; uint8_t painted;
                 uint8_t was, now; int16_t px, py, npx, npy; int sfail; uint8_t moved; int srcf; } Glyph;   /* srcf: 描き先にこの字があった最後の画面の番号 */   /* was/px,py: 前の画面で 16 ドットを描いた所、now/npx,npy: この画面 */
/* 描き先（セグメント）ごとの、画面に写されたときのずれ */
typedef struct { uint16_t seg; int16_t dx, dy; uint8_t ok; int frame; } Disp;
#define MAXD 8
static Disp g_disp[MAXD];
#define MAXG 2048
static Glyph g_gl[MAXG];
static int16_t *g_at;            /* 320x200 の位置 → 記録の番号+1 */
static int g_next;
static int g_frame;

/* 職業の問いの巻物の行の覚え書き（使い方は QScan） */
#define D_QBUF  0x40F2
#define Q_TOP 136
#define Q_BOT 184
typedef struct { uint32_t h; int n; uint16_t seg; int16_t y; struct { int16_t x; uint8_t c1, c2, col; } g[40]; } QLine;
#define QLIB 256
static QLine g_ql[QLIB];
static int g_qln;
static QLine g_qacc;             /* いま描かれている行（字が右へ続くあいだためる） */

static void QFlush(void)
{
    int i, j;
    uint32_t h = 2166136261u;
    if (!g_qacc.n) return;
    for (j = 0; j < g_qacc.n; j++) {
        h = (h ^ (uint32_t)g_qacc.g[j].x) * 16777619u; h = (h ^ g_qacc.g[j].c1) * 16777619u;
        h = (h ^ g_qacc.g[j].c2) * 16777619u; h = (h ^ g_qacc.g[j].col) * 16777619u;
    }
    g_qacc.h = h;
    for (i = 0; i < QLIB; i++) if (g_ql[i].n == g_qacc.n && g_ql[i].h == h && g_ql[i].seg == g_qacc.seg) break;
    if (i == QLIB) {
        g_ql[g_qln] = g_qacc; g_qln = (g_qln + 1) % QLIB;
        if (g_trace) LogF("巻物の行を覚えた %d 字（描き先の %d 行目）", g_qacc.n, g_qacc.y);
    }
    g_qacc.n = 0;
}

static void QNote(int sx, int sy, uint8_t c1, uint8_t c2, uint8_t col, uint16_t seg)
{
    if (g_qacc.n && (g_qacc.seg != seg || g_qacc.y != sy || sx <= g_qacc.g[g_qacc.n - 1].x || g_qacc.n >= 40)) QFlush();
    if (!g_qacc.n) { g_qacc.seg = seg; g_qacc.y = (int16_t)sy; }
    g_qacc.g[g_qacc.n].x = (int16_t)sx; g_qacc.g[g_qacc.n].c1 = c1; g_qacc.g[g_qacc.n].c2 = c2; g_qacc.g[g_qacc.n].col = col;
    g_qacc.n++;
}

/* 新しい記録を作る（古い記録を順に使い回す）。番号を返す */
static int NewRec(int sx, int sy, uint8_t c1, uint8_t c2, uint8_t col, uint16_t seg)
{
    int i = g_next;
    g_next = (g_next + 1) % MAXG;
    if (g_gl[i].used && g_at[g_gl[i].y * 320 + g_gl[i].x] == i + 1) g_at[g_gl[i].y * 320 + g_gl[i].x] = 0;
    g_at[sy * 320 + sx] = (int16_t)(i + 1);
    g_gl[i].x = (int16_t)sx; g_gl[i].y = (int16_t)sy;
    g_gl[i].c1 = c1; g_gl[i].c2 = c2; g_gl[i].col = col; g_gl[i].used = 1;
    g_gl[i].last = GetTickCount(); g_gl[i].seg = seg; g_gl[i].sfail = -1000; g_gl[i].srcf = g_frame;
    g_gl[i].moved = 0;   /* was・px・py は残す（前に 16 ドットを描いた所を次の画面で描き直させるため） */
    return i;
}

void Hires_Note(int sx, int sy, uint8_t c1, uint8_t c2, uint8_t col, uint16_t seg)
{
    int i;
    if (!g_font16 || !g_at || sx < 0 || sy < 0 || sx + 8 > 320 || sy + 8 > 200) return;
    {   uint32_t dg = Game_DG();
        if (dg && seg && rd16(dg + D_QBUF) == seg) QNote(sx, sy, c1, c2, col, seg);
    }
    i = g_at[sy * 320 + sx] - 1;
    /* 同じ所に別の字を描くときは、前の字の記録を残して新しい記録を作る。
       巻物のように描き先を 1 行ずらしてから新しい行を描く所では、前の字は上か下の行へ動いただけなので、
       DrawAll が描き先の中で探して付け替える */
    if (i >= 0 && (g_gl[i].c1 != c1 || g_gl[i].c2 != c2 || g_gl[i].seg != seg)) { g_at[sy * 320 + sx] = 0; i = -1; }
    if (i < 0) { NewRec(sx, sy, c1, c2, col, seg); return; }
    g_gl[i].x = (int16_t)sx; g_gl[i].y = (int16_t)sy;
    g_gl[i].c1 = c1; g_gl[i].c2 = c2; g_gl[i].col = col; g_gl[i].used = 1;
    g_gl[i].last = GetTickCount(); g_gl[i].seg = seg; g_gl[i].sfail = -1000; g_gl[i].srcf = g_frame;
}

/* ---- 出力へ書く ---- */
static __inline uint32_t LutOf(uint8_t c) { return R_OUTMODE == 3 ? R_LUT32[c] : R_LUT16[c]; }
/* 走査線や蛍光体をまねる拡大（tv2x・scan2x・rgb2x など）は、元の 1 点から作る点を、行と列ごとに決まった割合で暗くする。
   その割合を出力から測っておき、描く字にも同じ割合を掛ける（256 = そのまま） */
static uint16_t g_sh[8][4][3];
static uint8_t g_rowj[4096];         /* 出力の行が、元の 1 行から作った行の何行目か */
static int g_shon;                   /* 1 = 掛ける、2 = 16 ドットの字を描かない（黒い行に横の線が落ちて字が欠けるため） */
static int g_shok;                   /* 測り終えたか */
static __inline void PutOut(int x, int y, uint32_t v)
{
    if (g_shon) {
        const uint16_t *s = g_sh[g_rowj[y]][x % g_xscale];
        v = (v & 0xFF000000) | ((v & 0xFF) * s[0] >> 8) | (((v >> 8 & 0xFF) * s[1] >> 8) << 8) | (((v >> 16 & 0xFF) * s[2] >> 8) << 16);
    }
    uint8_t *p = g_out + y * g_outpitch;
    if (R_OUTMODE == 3) ((uint32_t *)p)[x] = v; else ((uint16_t *)p)[x] = (uint16_t)v;
}
static __inline uint32_t GetOut(int x, int y)
{
    uint8_t *p = g_out + y * g_outpitch;
    return R_OUTMODE == 3 ? ((uint32_t *)p)[x] : ((uint16_t *)p)[x];
}

/* 横の倍率を決める。DOSBox の拡大はどれも縦横同じ倍率なので、1 行が何行に広がるかの最小の数（aspect=true で
   足される行を除いた数）から求める。元の画面が横だけ・縦だけ倍に作られている画面のぶんは、縦横の比で直す。
   色を見比べて決めると、hq2x や super2xsai のように周りの点と色を混ぜる拡大で取り違える */
static int CalcXScale(int w, int h, int skip)
{
    int y, m = 0, k, bpp = R_OUTMODE == 3 ? 4 : 2;
    for (y = skip; y < h + skip; y++) { int n = SCALER_ASPECT[y]; if (n && (!m || n < m)) m = n; }
    k = m * h * 320 / (200 * w);
    return k > 0 && (uint32_t)(k * w * bpp) <= g_outpitch ? k : 0;
}

static const uint8_t *g_src;
static int g_clip0 = 0, g_clip1 = 200;      /* Paint で描く元の行の範囲（巻物の端で切れた行のため） */
static uint32_t g_cp;
static int g_sxm, g_sym, g_h;
static int g_rowstart[1024 + 1];

/* ---- マウスの矢印（ゲームが自分で描く） ----
   DGROUP の [8F7C],[8F7E] = 描いた左上、[8F8E],[8F90] = 切り取った大きさ、
   [8F88] = 切り取った絵（幅 w の詰めた行、色 0 は透明）。矢印の点を 320x200 の印にする */
#define D_CUR_SHOWN 0xA902
#define D_CUR_X     0x8F7C
#define D_CUR_Y     0x8F7E
#define D_CUR_W     0x8F8E
#define D_CUR_H     0x8F90
#define D_CUR_IMG   0x8F88
static uint8_t g_cur[320 * 200];          /* bit0/bit1 = 偶数・奇数の画面で付けた印（直前 2 画面ぶんを合わせて使う） */
static int g_cx0, g_cy0, g_cx1, g_cy1;     /* この画面の矢印の範囲（記録用） */
static int g_rc[2][4];                     /* 印ごとの範囲 */

/* [A902] bit0 は「作業用の画面に矢印を描いてある」印で、画面へ写した後は下ろされるため、
   矢印が見えていても 0 のことが多い。印は見ず、描いた位置を直前の画面の分と合わせて使う。
   （本当に隠れているときに印を付けても、Match・Paint は字の点が見えていればそのまま扱う） */
static void CursorMask(void)
{
    uint32_t dg = Game_DG(), img;
    int x, y, cx, cy, w, h, iw, s = g_frame & 1;
    uint8_t bit = (uint8_t)(1 << s);
    int *rc = g_rc[s];
    g_frame++;
    for (y = rc[1]; y < rc[3]; y++) for (x = rc[0]; x < rc[2]; x++) g_cur[y * 320 + x] &= (uint8_t)~bit;
    rc[0] = rc[1] = rc[2] = rc[3] = 0;
    g_cx0 = g_cy0 = g_cx1 = g_cy1 = 0;
    if (!dg) return;
    cx = rd16(dg + D_CUR_X); cy = rd16(dg + D_CUR_Y);
    w = iw = rd16(dg + D_CUR_W); h = rd16(dg + D_CUR_H);
    if (w <= 0 || h <= 0 || w > 16 || h > 16 || cx >= 320 || cy >= 200) return;
    if (cx + w > 320) w = 320 - cx;
    if (cy + h > 200) h = 200 - cy;
    img = farptr(dg + D_CUR_IMG);
    if (!img || img + 256 > 0xA0000) return;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            if (rd8(img + y * iw + x)) g_cur[(cy + y) * 320 + cx + x] |= bit;
    rc[0] = g_cx0 = cx; rc[1] = g_cy0 = cy; rc[2] = g_cx1 = cx + w; rc[3] = g_cy1 = cy + h;
}

/* 拡大前の画面の (x,y) に、この字の 8 ドットの形がそのままあるか（矢印の点は数えない） */
static int Match(const Glyph *g, const uint8_t *m, int x, int y)
{
    int r, k, on = 0, hid = 0;
    if (x < 0 || y < 0 || x + 8 > 320 || y + 8 > 200) return 0;
    for (r = 0; r < 8; r++) {
        const uint8_t *row = g_src + (y + r) * g_sym * g_cp + x * g_sxm;
        const uint8_t *cur = g_cur + (y + r) * 320 + x;
        for (k = 0; k < 8; k++)
            if (m[r] & (0x80 >> k)) {
                if (row[k * g_sxm] == g->col) on++;
                else if (cur[k]) hid++;
                else return 0;
            }
    }
    /* 1 = ある、2 = 点が全部矢印の下で分からない（記録は残す）、0 = ない */
    return on > 0 ? 1 : hid > 0 ? 2 : 0;
}

static Disp *DispOf(uint16_t seg, int make)
{
    int i;
    for (i = 0; i < MAXD; i++) if (g_disp[i].seg == seg) return &g_disp[i];
    if (!make) return NULL;
    for (i = 0; i < MAXD; i++) if (!g_disp[i].seg) { g_disp[i].seg = seg; g_disp[i].ok = 0; return &g_disp[i]; }
    g_disp[0].seg = seg; g_disp[0].ok = 0; return &g_disp[0];
}

/* ---- 職業の問いの巻物 ----
   ゲームは問いを描き先 [40F2] に 8 ドットおきの行で描き、そこから 48 行を、0 の点を透かして画面の 136〜183 行へ写す
   （ACD 0x226A9）。巻物を送ると、描き先をずらしたり、途中で別のことに使ったりするので、描き先は追わない。
   描き先へ 1 行描くたびに字の並び（位置・字・色）を覚えておき、毎画面、巻物の窓の中でその並びがそのまま見えている所を
   探して 16 ドットで描く。窓の上下の端で一部だけ見えている行も、見えている所だけ描く */
static void Paint(const Glyph *g, const uint8_t *m, int x, int y);
static int SrcAt(const Glyph *g, const uint8_t *m, int x, int y, int tol);
static void ForceRedraw(int x, int y);
static int g_qlive = -1000;      /* 巻物の行が最後に見つかった画面の番号 */
static uint16_t g_qlseg;         /* そのときの描き先 */
#define QLIVE(sg) ((sg) == g_qlseg && g_frame - g_qlive <= 60)
typedef struct { int16_t x, y, c0, c1; uint8_t c1c, c2, col; } QCell;
static QCell g_qp[2][512];       /* 前の画面とこの画面で 16 ドットを描いた字 */
static int g_qpn[2], g_qpc;

/* 字の並びが画面の y 行目から見えているか。見えていれば合った字の点の数を返し、*c0..*c1 に描いてよい行を入れる。
   合わない行が窓の上端か下端の近く（8 行以内）にあるときは、そこから外は巻き軸に隠れているとみなす。合わなければ -1 */
static int QLineAt(const QLine *L, int y, int *c0, int *c1)
{
    int j, r, k, on[8], bad[8], any = 0, lo = 8, hi = -1, rb = -1, rt = -1, n = 0;
    memset(on, 0, sizeof on); memset(bad, 0, sizeof bad);
    for (j = 0; j < L->n; j++) {
        const uint8_t *m = Font_Glyph(L->g[j].c1, L->g[j].c2);
        int x = L->g[j].x;
        uint8_t col = L->g[j].col;
        if (!m) return -1;
        for (r = 0; r < 8; r++) {
            const uint8_t *row, *cur;
            int sy = y + r;
            if (sy < Q_TOP || sy >= Q_BOT || !m[r]) continue;
            row = g_src + sy * g_sym * g_cp + x * g_sxm;
            cur = g_cur + sy * 320 + x;
            for (k = 0; k < 8; k++)
                if (m[r] & (0x80 >> k)) {
                    if (row[k * g_sxm] == col) on[r]++;
                    else if (!cur[k]) bad[r]++;
                }
        }
    }
    for (r = 0; r < 8; r++) if (y + r >= Q_TOP && y + r < Q_BOT) { if (r < lo) lo = r; hi = r; }
    if (hi < 0) return -1;
    for (r = lo; r <= hi; r++) if (bad[r]) { any = 1; if (rb < 0) rb = r; rt = r; }
    if (any) {
        if (y + rb >= Q_BOT - 8) { if (rb - lo < 2) return -1; hi = rb - 1; }              /* 下の巻き軸に隠れている */
        else if (y + rt < Q_TOP + 8) { if (hi - rt < 2) return -1; lo = rt + 1; }          /* 上の巻き軸に隠れている */
        else return -1;
        for (r = lo; r <= hi; r++) if (bad[r]) return -1;
    }
    for (r = lo; r <= hi; r++) n += on[r];
    *c0 = y + lo; *c1 = y + hi + 1;
    return n;
}

/* 巻物の窓の中に見えている行を探して、この画面で描く字の表を作る */
static void QScan(uint16_t seg)
{
    static struct { int16_t l, y, c0, c1; int on; } hit[1024];
    int nh = 0, i, j, y, cur = g_qpc ^ 1;
    uint8_t used[Q_BOT + 8];
    g_qpn[cur] = 0;
    for (i = 0; i < QLIB; i++) {
        const QLine *L = &g_ql[i];
        if (!L->n || L->seg != seg) continue;
        /* 同じ並びの行（「るか？」など）が何か所にも見えることがあるので、合う所は全部挙げる */
        for (y = Q_TOP - 7; y < Q_BOT; y++) {
            int c0, c1, on = QLineAt(L, y, &c0, &c1), full;
            if (on < 0) continue;
            full = c0 == y && c1 == y + 8;
            /* 全部見えている行は字の点が全部合うこと。一部だけ見えている行は、たまたま合わないよう点が 8 つ以上合うこと */
            if (on < (full ? 1 : 8)) continue;
            if (full) on += 10000;           /* 全部見えている所を優先 */
            if (nh < 1024) { hit[nh].l = (int16_t)i; hit[nh].y = (int16_t)y; hit[nh].c0 = (int16_t)c0; hit[nh].c1 = (int16_t)c1; hit[nh].on = on; nh++; }
        }
    }
    /* 重なる所に見つかった行は、合った点の多いほうを採る */
    memset(used, 0, sizeof used);
    for (;;) {
        int bi = -1;
        for (i = 0; i < nh; i++) if (hit[i].on >= 0 && (bi < 0 || hit[i].on > hit[bi].on)) bi = i;
        if (bi < 0) break;
        y = hit[bi].y; hit[bi].on = -1;
        for (j = 0; j < 8; j++) if (y + j >= 0 && y + j < Q_BOT + 8 && used[y + j]) break;
        if (j < 8) continue;
        for (j = 0; j < 8; j++) if (y + j >= 0 && y + j < Q_BOT + 8) used[y + j] = 1;
        {   const QLine *L = &g_ql[hit[bi].l];
            for (j = 0; j < L->n && g_qpn[cur] < 512; j++) {
                QCell *c = &g_qp[cur][g_qpn[cur]++];
                c->x = L->g[j].x; c->y = (int16_t)y; c->c0 = hit[bi].c0; c->c1 = hit[bi].c1; c->c1c = L->g[j].c1; c->c2 = L->g[j].c2; c->col = L->g[j].col;
            }
        }
    }
    if (g_qpn[cur]) { g_qlive = g_frame; g_qlseg = seg; }
    if (g_trace && g_frame - g_qlive < 200) LogF("巻物 画面 %d 候補 %d 描く字 %d", g_frame, nh, g_qpn[cur]);
    g_qpc = cur;
}

/* 巻物の窓（元の画面の 136〜183 行）を、毎画面まるごと元の画面の点で塗り直してから、この画面の字を描く。
   字が動いた跡を 1 つずつ戻すと、行の足し方の加減で 16 ドットの字の切れ端が残ることがある */
static void QPaint(void)
{
    int prev = g_qpc ^ 1, i, sr, oy, k;
    if (g_qpn[prev] || g_qpn[g_qpc]) {
        int cx = 8 * g_sxm * g_xscale, cw = 304 * g_sxm * g_xscale;
        for (sr = Q_TOP * g_sym; sr < Q_BOT * g_sym && sr < g_h; sr++) {
            int t, o0 = g_rowstart[sr], o1;
            const uint8_t *src = g_src + sr * g_cp + 8 * g_sxm;
            if (o0 < 0) continue;
            for (t = sr + 1; t < g_h && g_rowstart[t] < 0; t++) ;
            o1 = g_rowstart[t];
            for (oy = o0; oy < o1; oy++)
                for (k = 0; k < cw; k++) PutOut(cx + k, oy, LutOf(src[k / g_xscale]));
        }
    }
    for (i = 0; i < g_qpn[g_qpc]; i++) {
        const QCell *c = &g_qp[g_qpc][i]; Glyph t; const uint8_t *m;
        memset(&t, 0, sizeof t); t.c1 = c->c1c; t.c2 = c->c2; t.col = c->col;
        g_clip0 = c->c0; g_clip1 = c->c1;
        if ((m = Font_Glyph(t.c1, t.c2)) != NULL) Paint(&t, m, c->x, c->y);
    }
    g_clip0 = 0; g_clip1 = 200;
}

/* 画面全体からこの字を探す。見つかった位置のずれが、同じ描き先のほかの字にも当てはまるときだけ採る。
   確かめに使うのは同じ行と近くの行の字だけ（巻物のように描き先の一部しか見えない所では、遠くの行は画面の外にある）。
   同じ行の字は全部合うこと、合う字が 1 つ以上あること */
static int Search(const Glyph *g, const uint8_t *m, int *dx, int *dy)
{
    int x, y, i, r0 = -1, k0 = 0;
    for (i = 0; i < 8 && r0 < 0; i++) for (k0 = 0; k0 < 8; k0++) if (m[i] & (0x80 >> k0)) { r0 = i; break; }
    if (r0 < 0) return 0;
    for (y = 0; y + 8 <= 200; y++) {
        const uint8_t *row = g_src + (y + r0) * g_sym * g_cp;
        for (x = 0; x + 8 <= 320; x++) {
            int ddx, ddy, ns = 0, bads = 0, no = 0;
            if (row[(x + k0) * g_sxm] != g->col) continue;
            if (Match(g, m, x, y) != 1) continue;
            ddx = x - g->x; ddy = y - g->y;
            if (!ddx && !ddy) continue;
            for (i = 0; i < MAXG && ns + bads < 4 && !bads; i++) {
                const Glyph *o = &g_gl[i];
                const uint8_t *om;
                if (!o->used || o == g || o->seg != g->seg || o->y != g->y) continue;
                om = Font_Glyph(o->c1, o->c2);
                if (om && Match(o, om, o->x + ddx, o->y + ddy) == 1) ns++; else bads++;
            }
            if (bads) continue;
            {   int bado = 0;
                for (i = 0; i < MAXG && ns + no < 2 && no + bado < 4; i++) {
                    const Glyph *o = &g_gl[i];
                    const uint8_t *om;
                    if (!o->used || o == g || o->seg != g->seg || o->y == g->y || abs(o->y - g->y) > 16) continue;
                    om = Font_Glyph(o->c1, o->c2);
                    if (om && Match(o, om, o->x + ddx, o->y + ddy) == 1) no++; else bado++;
                }
                if (ns + no >= 2 && no >= bado) { *dx = ddx; *dy = ddy; return 1; }
            }
        }
    }
    return 0;
}

/* 描き先（ゲームの作業用の画面）の (x,y) にこの字があるか。tol = 合わなくてよい点の数（矢印が重なることがある） */
static int SrcAt(const Glyph *g, const uint8_t *m, int x, int y, int tol)
{
    uint32_t base = (uint32_t)g->seg << 4;
    int r, k, bad = 0, on = 0;
    if (x < 0 || y < 0 || x + 8 > 320 || y + 8 > 200) return 0;
    for (r = 0; r < 8; r++)
        for (k = 0; k < 8; k++)
            if (m[r] & (0x80 >> k)) {
                on++;
                if (rd8(base + (uint32_t)(y + r) * 320 + x + k) != g->col && ++bad > tol) return 0;
            }
    return on > 0;
}

/* 描き先に、この字がまだ（ほぼ）描かれたまま残っているか */
static int SrcStill(const Glyph *g, const uint8_t *m) { return SrcAt(g, m, g->x, g->y, 4); }

/* 描き先の中で字がまとめて上下にずれていたら（巻物を送ると、ゲームは描き先を 8 ドット単位でずらして新しい行を描く）、
   その描き先の記録をまとめて付け替える。ずれの量は、元の所に無い字のうち、いちばん多くが見つかる量 */
#define QLIVE(sg) ((sg) == g_qlseg && g_frame - g_qlive <= 60)
static void TrackShifts(void)
{
    uint16_t segs[8];
    int ns = 0, i, a;
    for (i = 0; i < MAXG && ns < 8; i++) {
        int k;
        if (!g_gl[i].used) continue;
        for (k = 0; k < ns && segs[k] != g_gl[i].seg; k++) ;
        if (k == ns) segs[ns++] = g_gl[i].seg;
    }
    for (a = 0; a < ns; a++) {
        int miss = 0, best = 0, bestn = 0, k;
        if (QLIVE(segs[a])) continue;          /* 巻物の描き先は行の覚え書きで描く */
        /* 少し前（30 画面以内）まで描き先にあったのに、いま無くなった字だけを数える（前から無い古い記録は動かさない） */
        for (i = 0; i < MAXG; i++) {
            Glyph *g = &g_gl[i]; const uint8_t *m;
            g->moved = 0;
            if (!g->used || g->seg != segs[a] || g_frame - g->srcf > 30 || !(m = Font_Glyph(g->c1, g->c2))) continue;
            if (!SrcAt(g, m, g->x, g->y, 0)) { miss++; g->moved = 2; }
        }
        if (!miss) continue;
        for (k = 1; k <= 16; k++) {
            int sh = (k & 1) ? -8 * ((k + 1) / 2) : 8 * (k / 2), n = 0;
            for (i = 0; i < MAXG; i++) {
                const Glyph *g = &g_gl[i];
                if (g->moved == 2 && SrcAt(g, Font_Glyph(g->c1, g->c2), g->x, g->y + sh, 0)) n++;
            }
            if (n > bestn) { bestn = n; best = sh; }
        }
        if (!best || bestn < 2 || bestn * 2 < miss) { for (i = 0; i < MAXG; i++) g_gl[i].moved = 0; continue; }
        if (g_trace) LogF("描き先 %04X が %d ずれた（%d / %d 字）", segs[a], best, bestn, miss);
        /* 動かす字の元の所の結び付きを外し、それから新しい所に結ぶ */
        for (i = 0; i < MAXG; i++) {
            Glyph *g = &g_gl[i];
            if (g->moved != 2) continue;
            g->moved = 0;
            if (!SrcAt(g, Font_Glyph(g->c1, g->c2), g->x, g->y + best, 0)) continue;
            if (g_at[g->y * 320 + g->x] == i + 1) g_at[g->y * 320 + g->x] = 0;
            g->y = (int16_t)(g->y + best); g->moved = 1;
        }
        for (i = 0; i < MAXG; i++) {
            Glyph *g = &g_gl[i];
            int p, j;
            if (!g->used || g->moved != 1) continue;
            p = g->y * 320 + g->x; j = g_at[p] - 1;
            if (j >= 0 && j != i && g_gl[j].used && g_gl[j].moved != 1 &&
                g_gl[j].c1 == g->c1 && g_gl[j].c2 == g->c2 && g_gl[j].seg == g->seg) { g->used = 0; continue; }  /* 同じ字の記録がもうある */
            g_at[p] = (int16_t)(i + 1);
        }
        /* 動いた行と同じ所に同じ字がたまたまあった記録は、新しく描いた字に取られて動かない。
           ずれた先にも同じ字があって記録が無ければ、そこにも記録を作る */
        for (i = 0; i < MAXG; i++) {
            Glyph *g = &g_gl[i]; const uint8_t *m;
            int ny = g->y + best, j;
            if (!g->used || g->moved || g->seg != segs[a] || !(m = Font_Glyph(g->c1, g->c2))) continue;
            if (ny < 0 || ny + 8 > 200 || !SrcAt(g, m, g->x, g->y, 0) || !SrcAt(g, m, g->x, ny, 0)) continue;
            j = g_at[ny * 320 + g->x] - 1;
            if (j >= 0 && g_gl[j].used && g_gl[j].c1 == g->c1 && g_gl[j].c2 == g->c2 && g_gl[j].seg == g->seg) continue;
            j = NewRec(g->x, ny, g->c1, g->c2, g->col, g->seg);
            if (j >= 0) g_gl[j].moved = 1;      /* この回のうちに同じ所でもう一度作らない */
        }
        for (i = 0; i < MAXG; i++) g_gl[i].moved = 0;
    }
    /* いま描き先にある字に、この画面の番号を付ける */
    for (i = 0; i < MAXG; i++) {
        Glyph *g = &g_gl[i]; const uint8_t *m;
        if (g->used && (m = Font_Glyph(g->c1, g->c2)) != NULL && SrcStill(g, m)) g->srcf = g_frame;
    }
}

/* (x,y) の 8 ドットの字を、拡大後の出力に 16 ドットの字で描く */
#ifdef ARJP_TEST
static struct { int f; int16_t x, y, c0, c1; uint8_t a, b; } g_plog[8192];
static int g_plp;
#endif
static void Paint(const Glyph *g, const uint8_t *m, int x, int y)
{
#ifdef ARJP_TEST
    { int i = g_plp++ & 8191; g_plog[i].f = g_frame; g_plog[i].x = (int16_t)x; g_plog[i].y = (int16_t)y; g_plog[i].c0 = (int16_t)g_clip0; g_plog[i].c1 = (int16_t)g_clip1; g_plog[i].a = g->c1; g_plog[i].b = g->c2; }
#endif
    int cx, cy, cw, ch, oy0, oy1, k, t;
    const uint8_t *f16;
    cx = x * g_sxm * g_xscale; cw = 8 * g_sxm * g_xscale;
    t = y * g_sym; while (t < g_h && g_rowstart[t] < 0) t++; oy0 = g_rowstart[t];
    t = (y + 8) * g_sym; while (t < g_h && g_rowstart[t] < 0) t++; oy1 = g_rowstart[t];
    ch = oy1 - oy0;
    if (ch <= 0 || cw <= 0) return;
    f16 = g_font16 + (((g->c1 - 0xA1) * 94) + (g->c2 - 0xA1)) * 32;
    for (cy = 0; cy < ch; cy++) {
        int fr = cy * 16 / ch;                   /* 16 ドットの行 */
        int lr = cy * 8 / ch;                    /* 8 ドットの行 */
        uint16_t bits = (uint16_t)((f16[fr * 2] << 8) | f16[fr * 2 + 1]);
        if (y + lr < g_clip0 || y + lr >= g_clip1) continue;
        const uint8_t *srow = g_src + (y + lr) * g_sym * g_cp + x * g_sxm;
        const uint8_t *cur = g_cur + (y + lr) * 320 + x;
        for (k = 0; k < cw; k++) {
            int fc = k * 16 / cw, lc = k * 8 / cw;
            uint32_t v;
            if (cur[lc]) {                       /* 矢印かもしれない点は、字の点が見えているときだけ描く */
                if (!(m[lr] & (0x80 >> lc)) || srow[lc * g_sxm] != g->col) continue;
            }
            if (bits & (0x8000 >> fc)) v = LutOf(g->col);
            else if (m[lr] & (0x80 >> lc)) {
                /* 8 ドットの字の点だった所は、同じ行の字でない隣の色で埋める */
                int d, c = -1;
                for (d = 1; d < 8 && c < 0; d++) {
                    if (lc - d >= 0 && !(m[lr] & (0x80 >> (lc - d)))) c = srow[(lc - d) * g_sxm];
                    else if (lc + d < 8 && !(m[lr] & (0x80 >> (lc + d)))) c = srow[(lc + d) * g_sxm];
                }
                if (c < 0) c = srow[7 * g_sxm];
                v = LutOf((uint8_t)c);
            } else v = LutOf(srow[lc * g_sxm]);
            PutOut(cx + k, oy0 + cy, v);
        }
    }
}

/* 周りの点と色を混ぜる拡大（2xsai など）では、8 ドットの字の色が升の外へ 1 ドットにじみ、16 ドットの字を描いても残る。
   字を描いた後、升の周り 1 ドットのうち、どの字の升にも入らない点を元の画面の色に戻す */
static uint8_t g_cell[200][320];     /* 1 = 字の升 */
static void CellMark(int x, int y)
{
    int r, k;
    for (r = y; r < y + 8; r++) for (k = x; k < x + 8; k++) if (r >= 0 && r < 200 && k >= 0 && k < 320) g_cell[r][k] = 1;
}
static void RingClear(int x, int y)
{
    int r, k, i, t, oy, o1, xm = g_sxm * g_xscale;
    for (r = y - 1; r <= y + 8; r++) for (k = x - 1; k <= x + 8; k++) {
        if (r < 0 || r >= 200 || k < 0 || k >= 320 || g_cell[r][k] || g_cur[r * 320 + k]) continue;
        for (t = r * g_sym; t < g_h && g_rowstart[t] < 0; t++) ;
        oy = g_rowstart[t];
        for (t = (r + 1) * g_sym; t < g_h && g_rowstart[t] < 0; t++) ;
        o1 = g_rowstart[t];
        for (; oy < o1; oy++) for (i = 0; i < xm; i++) PutOut(k * xm + i, oy, LutOf(g_src[r * g_sym * g_cp + k * g_sxm]));
    }
}

/* 拡大の行と列ごとの割合を測る。前の画面で字を描いた升は見ない。どの割合も 98% 以上の点で合ったときだけ使う */
static void MeasureShade(int w, int h)
{
    static uint32_t so[8][4][3], ss[8][4][3], n[8][4][3];
    int y, x, i, c, j, pass, used = 0, off = 0;
    uint32_t good = 0, all = 0;
    if (R_OUTMODE != 3 || g_xscale > 4) { g_shok = 1; return; }
    memset(so, 0, sizeof so); memset(ss, 0, sizeof ss); memset(n, 0, sizeof n);
    for (pass = 0; pass < 2; pass++) {
        for (y = 0; y < h; y++) {
            int t, o0 = g_rowstart[y], o1;
            if (o0 < 0) continue;
            for (t = y + 1; t < h && g_rowstart[t] < 0; t++) ;
            o1 = g_rowstart[t];
            if (o1 - o0 > 8) { g_shok = 1; return; }
            for (x = 0; x < w; x++) {
                uint32_t v;
                if (g_cell[y * 200 / h][x * 320 / w]) continue;
                v = LutOf(g_src[y * g_cp + x]);
                if (!(v & 0xE0E0E0)) continue;
                for (j = 0; j < o1 - o0; j++) for (i = 0; i < g_xscale; i++) {
                    uint32_t o = GetOut(x * g_xscale + i, o0 + j);
                    for (c = 0; c < 3; c++) {
                        int a = v >> (c * 8) & 0xFF, b = o >> (c * 8) & 0xFF;
                        if (a < 48) continue;
                        if (!pass) { ss[j][i][c] += a; so[j][i][c] += b; n[j][i][c]++; }
                        else { int d = (a * g_sh[j][i][c] >> 8) - b; all++; if (d >= -6 && d <= 6) good++; }
                    }
                }
            }
        }
        if (pass) break;
        for (j = 0; j < 8; j++) for (i = 0; i < g_xscale; i++) for (c = 0; c < 3; c++) {
            if (!n[j][i][c]) { g_sh[j][i][c] = 256; continue; }
            if (n[j][i][c] < 200) return;                  /* 明るい点が足りない。次の画面で測る */
            used++;
            g_sh[j][i][c] = (uint16_t)((so[j][i][c] * 256.0) / ss[j][i][c] + 0.5);
            if (g_sh[j][i][c] < 100) off = 2;                  /* ほとんど黒い行や色がある */
            else if (g_sh[j][i][c] < 250 || g_sh[j][i][c] > 262) { if (!off) off = 1; }
            else g_sh[j][i][c] = 256;
        }
        if (used < g_xscale * 3) return;
    }
    if (good < all / 100 * 98) return;
    g_shok = 1; g_shon = off;
    if (off) LogF("暗くする割合 行0 %d,%d,%d 行1 %d,%d,%d", g_sh[0][0][0], g_sh[0][0][1], g_sh[0][0][2], g_sh[1][0][0], g_sh[1][0][1], g_sh[1][0][2]);
}

static void PaintAt(Glyph *g, const uint8_t *m, int x, int y)
{
    CellMark(x, y);
    g->now = 1; g->npx = (int16_t)x; g->npy = (int16_t)y;
    Paint(g, m, x, y);
}

/* 16 ドットの字は 8 ドットの字に点の無い所にも描く。字が消えても、その行の元の画面が変わらない所は
   DOSBox が描き直さず、16 ドットの点が残る。前の画面で描いた所の写し（scalerSourceCache）を崩して、
   次の画面で描き直させる */
static struct { int16_t x, y; } g_fr[4096];
static int g_nfr;
static void ForceRedraw(int x, int y)
{
    if (x < 0 || y < 0 || x + 8 > 320 || y + 8 > 200) return;
    if (g_nfr < 4096) { g_fr[g_nfr].x = (int16_t)x; g_fr[g_nfr].y = (int16_t)y; g_nfr++; }
}
/* 画面の最後に、まとめて崩す（崩した行を同じ画面のうちに読まないように） */
static void ForceRedrawFlush(void)
{
    int n, r, k;
    static uint8_t mark[200][40];      /* 8 ドットの升ごとに 1 回だけ崩す（2 回崩すと元に戻る） */
    memset(mark, 0, sizeof mark);
    for (n = 0; n < g_nfr; n++) {
        int x = g_fr[n].x, y = g_fr[n].y, y0 = y > 0 ? y - 1 : 0, y1 = y + 9 < 200 ? y + 9 : 200, yy;
        for (yy = y0; yy < y1; yy++) {
            int c0 = x / 8, c1 = (x + 7) / 8, c;
            for (c = c0; c <= c1 && c < 40; c++) {
                if (mark[yy][c]) continue;
                mark[yy][c] = 1;
                for (r = yy * g_sym; r < (yy + 1) * g_sym && r < g_h; r++) {
                    uint8_t *p = (uint8_t *)g_src + r * g_cp + c * 8 * g_sxm;
                    for (k = 0; k < 8 * g_sxm; k++) p[k] ^= 0xFF;
                }
            }
        }
    }
    g_nfr = 0;
}

static void DrawAll(void)
{
    uint32_t h = R_SRC_HEIGHT, w = R_SRC_WIDTH, cp = R_CACHEPITCH;
    int y, oy = 0, i, searched = 0, skip;
    DWORD now = GetTickCount();
    if (!g_out || h == 0 || h > 1024 || w < 320 || R_OUTMODE == 0) return;
    g_src = R_CACHEREAD - cp * h; g_cp = cp; g_h = (int)h;
    /* 周りの行を見る拡大（advmame・hq・sai など）では、DOSBox の表の先頭に 0 が 1 つ入り、行が 1 つずれる */
    skip = SCALER_ASPECT[0] ? 0 : 1;
    for (y = 0; y < (int)h; y++) { int n = SCALER_ASPECT[y + skip], j; g_rowstart[y] = n ? oy : -1; for (j = 0; j < n && oy + j < 4096; j++) g_rowj[oy + j] = (uint8_t)(j < 8 ? j : 7); oy += n; }
    g_rowstart[h] = oy;
    {   static uint32_t lw, lh, lp;
        if (w != lw || h != lh || g_outpitch != lp) { g_xscale = 0; g_shon = g_shok = 0; lw = w; lh = h; lp = g_outpitch; }
    }
    if (g_xscale < 0) return;            /* 描き直しで例外が起きた。画面の形が変わるまで休む */
    {   int k = CalcXScale((int)w, (int)h, skip);
        if (k != g_xscale) LogF("倍率 %d ずれ %d src %ux%u 出力の行数 %d", k, skip, w, h, oy);
        if (k != g_xscale) g_shon = g_shok = 0;
        g_xscale = k;
    }
    if (!g_xscale) return;
    g_sxm = w / 320; if (g_sxm < 1) g_sxm = 1;
    g_sym = h / 200; if (g_sym < 1) g_sym = 1;
    /* 拡大しない設定（scaler=none）では 8 ドットの升に 16 ドットの字は入らず、間引くと字が崩れる。
       ゲームが描いた 8 ドットの字のままにする */
    if (g_sxm * g_xscale < 2 || oy < 400 || oy > 4096) return;
    if (!g_shok && !skip && !(g_frame & 7)) {
        MeasureShade((int)w, (int)h);
        if (g_shon == 2) {               /* 測る前に描いた字があれば、DOSBox に描き直させる */
            for (i = 0; i < MAXG; i++) if (g_gl[i].was) { ForceRedraw(g_gl[i].px, g_gl[i].py); g_gl[i].was = 0; }
            ForceRedrawFlush();
        }
    }
    if (g_shon == 2) return;
    CursorMask();
    QFlush();
    {   uint32_t dg = Game_DG(); uint16_t qs = dg ? rd16(dg + D_QBUF) : 0;
        if (qs) QScan(qs); else { g_qpc ^= 1; g_qpn[g_qpc] = 0; }
    }
    TrackShifts();
    for (i = 0; i < MAXG; i++) g_gl[i].now = 0;
    memset(g_cell, 0, sizeof g_cell);
    for (i = 0; i < MAXG; i++) {
        Glyph *g = &g_gl[i];
        const uint8_t *m;
        Disp *d;
        int r;
        if (!g->used) continue;
        m = Font_Glyph(g->c1, g->c2);
        if (!m) { g->used = 0; continue; }
        if (QLIVE(g->seg)) {                   /* 巻物の描き先: 描くのは QScan と QPaint */
            if (now - g->last > 10000 && !SrcStill(g, m)) { if (g_at[g->y * 320 + g->x] == i + 1) g_at[g->y * 320 + g->x] = 0; g->used = 0; }
            continue;
        }
        r = Match(g, m, g->x, g->y);
        if (g_trace && r == 0 && g->painted) {
            int rr, kk, bad = 0, badin = 0, ok = 0;
            for (rr = 0; rr < 8; rr++) for (kk = 0; kk < 8; kk++) if (m[rr] & (0x80 >> kk)) {
                int px = g->x + kk, py = g->y + rr;
                if (g_src[py * g_sym * g_cp + px * g_sxm] == g->col) ok++;
                else if (px >= g_cx0 - 16 && px < g_cx1 + 16 && py >= g_cy0 - 16 && py < g_cy1 + 16) badin++; else bad++;
            }
            { uint32_t dg = Game_DG();
              LogF("消えた %d,%d ok %d 近く %d 遠く %d 矢印 %d,%d-%d,%d dg %X 表示 %X 位置 %d,%d 大きさ %d,%d 絵 %X", g->x, g->y, ok, badin, bad, g_cx0, g_cy0, g_cx1, g_cy1,
                   dg, dg ? rd16(dg + D_CUR_SHOWN) : 0, dg ? rd16(dg + D_CUR_X) : 0, dg ? rd16(dg + D_CUR_Y) : 0,
                   dg ? rd16(dg + D_CUR_W) : 0, dg ? rd16(dg + D_CUR_H) : 0, dg ? farptr(dg + D_CUR_IMG) : 0); }
        }
        g->painted = (uint8_t)(r == 1);
        if (r == 1) { g->last = now; PaintAt(g, m, g->x, g->y); continue; }
        if (r == 2) { g->last = now; CellMark(g->x, g->y); continue; }
        /* 別の所へ写されているかもしれない */
        d = DispOf(g->seg, 0);
        if (d && d->ok) {
            r = Match(g, m, g->x + d->dx, g->y + d->dy);
            if (r == 1) { g->last = now; PaintAt(g, m, g->x + d->dx, g->y + d->dy); continue; }
            if (r == 2) { g->last = now; CellMark(g->x + d->dx, g->y + d->dy); continue; }
        }
        /* 探すのは 1 画面に 8 回まで。この画面でずれを決め直した描き先の字と、少し前に探して見つからなかった字は探さない。
           探すのは、10 秒以内に描けた字か、いま描き先にある字（巻物を戻して、しばらく見えなかった行がまた見えたときのため） */
        if (searched < 8 && (now - g->last < 10000 || g_frame - g->srcf <= 30) && !(d && d->ok && d->frame == g_frame) && g_frame - g->sfail > 30) {
            int dx, dy;
            searched++;
            if (Search(g, m, &dx, &dy)) {
                d = DispOf(g->seg, 1); d->dx = (int16_t)dx; d->dy = (int16_t)dy; d->ok = 1; d->frame = g_frame;
                if (g_trace) LogF("ずれ seg %04X: %d,%d", g->seg, dx, dy);
                g->last = now; PaintAt(g, m, g->x + dx, g->y + dy);
                continue;
            }
            g->sfail = g_frame;
            if (g_trace) LogF("見つからない %d,%d seg %04X", g->x, g->y, g->seg);
        }
        /* 見えなくなって 10 秒たった字は捨てる。ただし描き先にまだ残っている字（巻物の見えていない行など）は、
           送られてまた見えたときのために残す（探しはしないが、同じ描き先のずれが決まれば描く） */
        if (now - g->last > 10000 && !SrcStill(g, m)) { if (g_trace) LogF("捨てる %d,%d seg %04X", g->x, g->y, g->seg); if (g_at[g->y * 320 + g->x] == i + 1) g_at[g->y * 320 + g->x] = 0; g->used = 0; }
    }
    if (skip) for (i = 0; i < MAXG; i++) if (g_gl[i].now) RingClear(g_gl[i].npx, g_gl[i].npy);
    QPaint();
#ifdef ARJP_TEST
    if (1) {   /* 試験: dump.req があれば記録を全部書き出す */
        extern char g_dir[];
        char p[MAX_PATH]; wsprintfA(p, "%s\\dump.req", g_dir);
        if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) {
            Disp *d = DispOf(0xE000, 0);
            DeleteFileA(p);
            LogF("記録の書き出し disp %d,%d ok %d frame %d/%d", d ? d->dx : 0, d ? d->dy : 0, d ? d->ok : 0, d ? d->frame : 0, g_frame);
            LogF("巻物 描いた %d 最後に見つけた画面 %d 前", g_qpn[g_qpc], g_frame - g_qlive);
            {   int li, yy;
                uint32_t dg = Game_DG(); uint16_t qs = dg ? rd16(dg + D_QBUF) : 0;
                for (li = 0; li < QLIB; li++) {
                    const QLine *L = &g_ql[li];
                    if (!L->n || L->seg != qs) continue;
                    for (yy = Q_BOT - 7; yy < Q_BOT; yy++) {
                        int j, r, k, on[8] = {0}, bad[8] = {0}, tot = 0; char b[80]; int q = 0;
                        for (j = 0; j < L->n; j++) { const uint8_t *m = Font_Glyph(L->g[j].c1, L->g[j].c2); int x = L->g[j].x; if (!m) continue;
                            for (r = 0; r < 8; r++) { int sy = yy + r; if (sy >= Q_BOT) continue;
                                for (k = 0; k < 8; k++) if (m[r] & (0x80 >> k)) { if (g_src[sy * g_sym * g_cp + (x + k) * g_sxm] == L->g[j].col) on[r]++; else if (!g_cur[sy * 320 + x + k]) bad[r]++; } } }
                        for (r = 0; r < 8 && yy + r < Q_BOT; r++) { tot += on[r]; q += wsprintfA(b + q, " %d/%d", on[r], bad[r]); }
                        if (tot >= 20 && on[0] + on[1] + on[2] > 3 * (bad[0] + bad[1] + bad[2])) {
                            int c0, c1, rr = QLineAt(L, yy, &c0, &c1);
                            LogF(" 下端の候補 行%d(%d字 %02X%02X..) y=%d 合う/合わない:%s → %d (%d-%d)", li, L->n, L->g[0].c1, L->g[0].c2, yy, b, rr, c0, c1);
                        }
                    }
                }
            }
            {   int sy, sx, ns = 0;
                for (sy = 136; sy < 184 && ns < 40; sy++) for (sx = 16; sx < 304 && ns < 40; sx++) {
                    int t, o0 = g_rowstart[sy], o1, oy, k, bad = 0, inpaint = 0, j;
                    uint32_t want = LutOf(g_src[sy * g_cp + sx * g_sxm]);
                    if (o0 < 0) continue;
                    for (t = sy + 1; t < g_h && g_rowstart[t] < 0; t++) ;
                    o1 = g_rowstart[t];
                    for (oy = o0; oy < o1; oy++) for (k = 0; k < g_sxm * g_xscale; k++) if (GetOut(sx * g_sxm * g_xscale + k, oy) != want) bad++;
                    if (!bad) continue;
                    for (j = 0; j < 8192; j++) if (g_plog[j].f == g_frame && sx >= g_plog[j].x && sx < g_plog[j].x + 8 && sy >= g_plog[j].y && sy < g_plog[j].y + 8) { inpaint = 1; break; }
                    if (inpaint) continue;
                    ns++;
                    {   char b[400]; int q = 0, n = 0;
                        for (j = 0; j < 8192 && n < 6; j++) {
                            int jj = (g_plp - 1 - j) & 8191;
                            if (g_plog[jj].f && sx >= g_plog[jj].x && sx < g_plog[jj].x + 8 && sy >= g_plog[jj].y && sy < g_plog[jj].y + 8) {
                                q += wsprintfA(b + q, " [f%d %d,%d %02X%02X clip %d-%d]", g_plog[jj].f, g_plog[jj].x, g_plog[jj].y, g_plog[jj].a, g_plog[jj].b, g_plog[jj].c0, g_plog[jj].c1); n++;
                            }
                        }
                        b[q] = 0;
                        LogF("はぐれ点 %d,%d（%d 点）%s", sx, sy, bad, b);
                    }
                }
            }
            for (i = 0; i < g_qpn[g_qpc]; i++) LogF(" Q %d,%d %02X%02X 行 %d-%d", g_qp[g_qpc][i].x, g_qp[g_qpc][i].y, g_qp[g_qpc][i].c1c, g_qp[g_qpc][i].c2, g_qp[g_qpc][i].c0, g_qp[g_qpc][i].c1);
            for (i = 0; i < MAXG; i++) { Glyph *g = &g_gl[i];
                if (g->used || g->was) LogF(" [%d] %d,%d seg %04X %02X%02X used %d now %d at %d,%d was %d srcf %d", i, g->x, g->y, g->seg, g->c1, g->c2, g->used, g->now, g->npx, g->npy, g->was, g_frame - g->srcf); }
        }
    }
#endif
    for (i = 0; i < MAXG; i++) {
        Glyph *g = &g_gl[i];
        if (g->was && (!g->now || g->npx != g->px || g->npy != g->py)) ForceRedraw(g->px, g->py);
        g->was = g->now; g->px = g->npx; g->py = g->npy;
    }
    ForceRedrawFlush();
}

/* ---- 横取り ---- */
static int __cdecl MyStart(uint8_t **pix, uint32_t *pitch)
{
    int r = g_start(pix, pitch);
    if (r & 0xFF) { g_out = *pix; g_outpitch = *pitch; }
    return r;
}

static void __cdecl MyEnd(const uint16_t *changed)
{
    if (changed && g_out) {
        __try { DrawAll(); } __except (EXCEPTION_EXECUTE_HANDLER) { g_xscale = -1; }
    }
    g_out = NULL;
    ((EndFn)GFX_ENDUPDATE)(changed);
}

int Hires_Install(const char *fontpath)
{
    uint8_t s0[10] = { 0x83, 0xEC, 0x1C, 0x80, 0x3D, 0, 0, 0, 0, 0x00 };
    uint8_t *p = (uint8_t *)GFX_STARTUPDATE, *q = (uint8_t *)CALL_ENDUPDATE, *t;
    uint32_t size;
    DWORD old;
    *(uint32_t *)(s0 + 5) = g_dbx->gstart_flag;
    if (memcmp(p, s0, sizeof s0) || q[0] != 0xE8 ||
        (uint32_t)(q + 5 + *(int32_t *)(q + 1)) != GFX_ENDUPDATE) return 0;
    g_font16 = ReadAll(fontpath, &size);
    if (!g_font16 || size < 94 * 94 * 32) { free(g_font16); g_font16 = NULL; return 0; }
    g_at = (int16_t *)calloc(320 * 200, sizeof(int16_t));
    /* GFX_StartUpdate の入口 10 バイトを踏み台に写して、入口を MyStart への jmp にする */
    t = (uint8_t *)VirtualAlloc(NULL, 32, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    memcpy(t, s0, 10);
    t[10] = 0xE9; *(int32_t *)(t + 11) = (int32_t)((p + 10) - (t + 15));
    g_start = (StartFn)t;
    VirtualProtect(p, 10, PAGE_EXECUTE_READWRITE, &old);
    p[0] = 0xE9; *(int32_t *)(p + 1) = (int32_t)((uint8_t *)MyStart - (p + 5));
    memset(p + 5, 0x90, 5);
    VirtualProtect(p, 10, old, &old);
    /* RENDER_EndUpdate の call GFX_EndUpdate を MyEnd へ */
    VirtualProtect(q, 5, PAGE_EXECUTE_READWRITE, &old);
    *(int32_t *)(q + 1) = (int32_t)((uint8_t *)MyEnd - (q + 5));
    VirtualProtect(q, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), NULL, 0);
    LogF("16 ドットの描き直しを差し込んだ");
    return 1;
}
