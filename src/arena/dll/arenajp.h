/* The Elder Scrolls: Arena 日本語化 DLL（DOSBox に winmm.dll として読ませる。GOG 版・Steam 版） */
#pragma once
#include <windows.h>
#include <stdint.h>
#include <string.h>

/* ---- DOSBox の内部の番地。版ごとの表は main.c（CheckHost が合う版を選ぶ） ---- */
typedef struct DbxAddr {
    const char *name;
    uint32_t cbtable;       /* CallBack_Handlers[128] */
    uint32_t regs;          /* cpu_regs: eax ecx edx ebx esp ebp esi edi, eip, flags */
    uint32_t segval;        /* Segs.val[] */
    uint32_t segstep;       /* Segs.val の 1 つの大きさ（0.74-2 は Bit16u、0.74 は Bitu） */
    uint32_t segphys;       /* Segs.phys[] */
    uint32_t membase;       /* HostPt MemBase */
    uint32_t int21;         /* DOS_21Handler */
    uint32_t loopcall;      /* Normal_Loop: call [eax*4+CallBack_Handlers] */
    uint32_t memwriteb;     /* void mem_writeb(PhysPt, Bit8u) */
    uint32_t memreadb;      /* Bit8u mem_readb(PhysPt) */
    uint32_t iat_fopen;     /* msvcrt!fopen の IAT */
    uint32_t memalloc;      /* MEM_Init: mov [MemBase], eax */
    /* render（render.h の Render_t）と関数。hires.c が使う */
    uint32_t r_srcw, r_srch, r_outmode, r_cachepitch, r_cacheread, r_lut;
    uint32_t aspect;        /* scalerAspect[] */
    uint32_t gstart;        /* GFX_StartUpdate */
    uint32_t gstart_flag;   /* GFX_StartUpdate の最初の cmp byte [..],0 の番地 */
    uint32_t callend;       /* RENDER_EndUpdate の call GFX_EndUpdate */
    uint32_t gend;          /* GFX_EndUpdate */
} DbxAddr;
extern const DbxAddr *g_dbx;

typedef uint32_t (*CB_Handler)(void);
#define DBX_CBTABLE     ((CB_Handler *)g_dbx->cbtable)
#define DBX_CBMAX       128
#define DBX_REGS        ((volatile uint32_t *)g_dbx->regs)
#define DBX_EIP         (DBX_REGS[8])
#define DBX_FLAGS       (DBX_REGS[9])
#define DBX_SEGVAL(i)   (*(volatile uint16_t *)(g_dbx->segval + (i) * g_dbx->segstep))
#define DBX_SEGPHYS(i)  (((volatile uint32_t *)g_dbx->segphys)[i])
#define DBX_MEMBASE     (*(uint8_t **)g_dbx->membase)
#define DBX_INT21       (g_dbx->int21)
#define DBX_LOOPCALL    (g_dbx->loopcall)
#define DBX_MEMWRITEB   (g_dbx->memwriteb)
#define DBX_IAT_FOPEN   (g_dbx->iat_fopen)
#define DBX_MEMREADB    (g_dbx->memreadb)
typedef void (__cdecl *MemWriteB)(uint32_t, uint32_t);
typedef uint32_t (__cdecl *MemReadB)(uint32_t);
#define vwr8(a, v) (((MemWriteB)DBX_MEMWRITEB)((a), (v)))
#define vrd8(a) ((uint8_t)((MemReadB)DBX_MEMREADB)(a))

enum { R_AX, R_CX, R_DX, R_BX, R_SP, R_BP, R_SI, R_DI };
enum { S_ES, S_CS, S_SS, S_DS };
#define FLAG_CF 0x0001

static __inline uint16_t reg16(int r) { return (uint16_t)DBX_REGS[r]; }
static __inline void set16(int r, uint16_t v) { DBX_REGS[r] = (DBX_REGS[r] & 0xFFFF0000u) | v; }
static __inline uint8_t *lin(uint32_t a) { return DBX_MEMBASE + a; }
/* 0xA0000 以上（VGA・EMS のページ枠など）は DOSBox の処理を通す */
static __inline uint8_t rd8(uint32_t a) { return a < 0xA0000 ? DBX_MEMBASE[a] : vrd8(a); }
static __inline uint16_t rd16(uint32_t a) { return (uint16_t)(rd8(a) | (rd8(a + 1) << 8)); }
static __inline void wr8(uint32_t a, uint8_t v) { if (a < 0xA0000) DBX_MEMBASE[a] = v; else vwr8(a, v); }
static __inline void wr16(uint32_t a, uint16_t v) { wr8(a, (uint8_t)v); wr8(a + 1, (uint8_t)(v >> 8)); }
static __inline uint32_t farptr(uint32_t a) { return ((uint32_t)rd16(a + 2) << 4) + rd16(a); }
static __inline uint32_t segbase(int s) { return DBX_SEGVAL(s) << 4; }

/* main.c */
extern char g_dir[MAX_PATH];
extern int g_trace;
extern int g_nopatch;
extern int g_nostr, g_nohook;
void LogF(const char *fmt, ...);
int  AllocCallback(CB_Handler h);

/* game.c */
void Game_Init(void);
void Game_Tick(void);
uint32_t Game_DG(void);

/* hires.c */
int  Hires_Install(const char *fontpath);
void Hires_Note(int sx, int sy, uint8_t c1, uint8_t c2, uint8_t col, uint16_t seg);

/* img.c */
void Img_Load(const char *path);
int  Img_Has(const char *name);
int  Img_Any(void);
uint8_t *Img_Patch(const char *name, const uint8_t *d, uint32_t n, uint32_t *outn);

/* files.c */
void Files_Install(void);

/* testctl.c（試験版 build.bat test だけ） */
#ifdef ARJP_TEST
void TestCtl_Start(void);
void TestCtl_Before(uint32_t cb, uint16_t *ax);
void TestCtl_After(uint16_t ax);
extern int g_test;
#endif

/* text.c */
uint8_t *ReadAll(const char *path, uint32_t *size);
int  Font_Load(const char *path);
const uint8_t *Font_Glyph(uint8_t c1, uint8_t c2);
