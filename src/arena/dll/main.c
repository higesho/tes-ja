/* winmm.dll の代理と DOSBox への差し込み */
#include "arenajp.h"
#include <stdio.h>
#include <stdarg.h>

char g_dir[MAX_PATH];
int g_trace;
int g_nopatch;
int g_nostr, g_nohook;
static HMODULE g_winmm;
#ifdef ARJP_TEST
int g_test;
static int g_log;
#endif

/* ---------- winmm の転送 ---------- */
#include "winmm_exports.h"

#define DECL(n) FARPROC p_##n;
WINMM_FUNCS(DECL)

static void LoadWinmm(void)
{
    char path[MAX_PATH];
    GetSystemDirectoryA(path, MAX_PATH);
    lstrcatA(path, "\\winmm.dll");
    g_winmm = LoadLibraryA(path);
#define GETP(n) p_##n = GetProcAddress(g_winmm, #n);
    WINMM_FUNCS(GETP)
}

#define THUNK(n) __declspec(naked) void ex_##n(void) { __asm { jmp dword ptr [p_##n] } }
WINMM_FUNCS(THUNK)

/* ---------- 記録（試験版 build.bat test だけ。配布版では何もしない） ---------- */
void LogF(const char *fmt, ...)
{
#ifdef ARJP_TEST
    char buf[1024], path[MAX_PATH];
    va_list ap;
    FILE *f;
    if (!g_log) return;
    va_start(ap, fmt);
    _vsnprintf(buf, sizeof buf - 1, fmt, ap);
    buf[sizeof buf - 1] = 0;
    va_end(ap);
    wsprintfA(path, "%s\\arenajp.log", g_dir);
    f = fopen(path, "a");
    if (f) { fputs(buf, f); fputc('\n', f); fclose(f); }
#else
    (void)fmt;
#endif
}

/* ---------- コールバックの割り当て ---------- */
static CB_Handler g_illegal;

static void FindIllegal(void)
{
    int i, j, best = 0;
    for (i = 0; i < DBX_CBMAX; i++) {
        int n = 0;
        for (j = 0; j < DBX_CBMAX; j++) if (DBX_CBTABLE[j] == DBX_CBTABLE[i]) n++;
        if (n > best) { best = n; g_illegal = DBX_CBTABLE[i]; }
    }
}

int AllocCallback(CB_Handler h)
{
    int i;
    if (!g_illegal) FindIllegal();
    for (i = DBX_CBMAX - 1; i > 0; i--) {
        if (DBX_CBTABLE[i] == g_illegal) { DBX_CBTABLE[i] = h; return i; }
    }
    return -1;
}

/* ---------- Normal_Loop の呼び出しを横取り ---------- */
static int g_inited;

static uint32_t __cdecl Dispatch(uint32_t cb)
{
    CB_Handler h = DBX_CBTABLE[cb];
    uint32_t r;
#ifdef ARJP_TEST
    uint16_t ax = 0xFFFF;
#endif
    if (!g_inited) { g_inited = 1; Game_Init(); }
    Game_Tick();
#ifdef ARJP_TEST
    if (g_test) TestCtl_Before(cb, &ax);
#endif
    r = h();
#ifdef ARJP_TEST
    if (g_test && ax != 0xFFFF) TestCtl_After(ax);
#endif
    return r;
}

static __declspec(naked) void DispatchStub(void)
{
    __asm {
        push eax
        call Dispatch
        add esp, 4
        ret
    }
}

/* 対応する DOSBox の版 */
static const DbxAddr g_builds[] = {
    /* GOG 版: DOSBox 0.74-2.1（md5 2318a4462513382c45298be63ec007d8） */
    { "GOG DOSBox 0.74-2.1",
      0x75B460, 0x75B1E0, 0x75B100, 2, 0x75B110, 0x1D4A380, 0x4B2350, 0x4017EA, 0x4F67A0, 0x4F64B0, 0x243198C, 0x4F7C9C,
      0x1EF1670, 0x1EF1678, 0x1EF16BC, 0x1EF16E4, 0x1EF16E8, 0x1EF1AF8, 0x23FC1C0, 0x51FEE0, 0x1EF2331, 0x5164C4, 0x520390 },
    /* Steam 版: DOSBox 0.74（md5 33294e0a8b970b8de45ce446e2add783） */
    { "Steam DOSBox 0.74",
      0x74B440, 0x74B1C0, 0x74B0E0, 4, 0x74B100, 0x1D3A1A0, 0x4AF970, 0x4012A9, 0x4EC7D0, 0x4EC4E0, 0x2421984, 0x4EDD0C,
      0x1EE1C20, 0x1EE1C28, 0x1EE1C6C, 0x1EE1C94, 0x1EE1C98, 0x1EE20A8, 0x23EC710, 0x516F60, 0x1EE28C1, 0x50D294, 0x517430 },
};
const DbxAddr *g_dbx = &g_builds[0];

/* 命令の中の番地も含めて、その版の DOSBox かどうかを確かめる */
static int MatchBuild(const DbxAddr *a)
{
    static const uint8_t memwb[] = { 0x53, 0x83, 0xEC, 0x18, 0x8B, 0x5C, 0x24, 0x20, 0x8B, 0x54, 0x24, 0x24 };
    uint8_t loopcall[7] = { 0xFF, 0x14, 0x85 };
    uint8_t int21[13] = { 0x81, 0xEC, 0xCC, 0x06, 0x00, 0x00, 0x0F, 0xB6, 0x0D };
    uint8_t memalloc[5] = { 0xA3 };
    HMODULE crt = GetModuleHandleA("msvcrt.dll");
    *(uint32_t *)(loopcall + 3) = a->cbtable;
    *(uint32_t *)(int21 + 9) = a->regs + 1;    /* movzx ecx, byte [AH] */
    *(uint32_t *)(memalloc + 1) = a->membase;
    __try {
        if (memcmp((void *)a->loopcall, loopcall, sizeof loopcall)) return 0;
        if (memcmp((void *)a->int21, int21, sizeof int21)) return 0;
        if (memcmp((void *)a->memalloc, memalloc, sizeof memalloc)) return 0;
        if (memcmp((void *)a->memwriteb, memwb, sizeof memwb)) return 0;
        if (!crt || *(void **)a->iat_fopen != (void *)GetProcAddress(crt, "fopen")) return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return 1;
}

static int CheckHost(void)
{
    int i;
    HMODULE hexe = GetModuleHandleA(NULL);
    if ((uintptr_t)hexe != 0x400000) return 0;
    for (i = 0; i < (int)(sizeof g_builds / sizeof g_builds[0]); i++) {
        if (MatchBuild(&g_builds[i])) { g_dbx = &g_builds[i]; LogF("%s", g_dbx->name); return 1; }
    }
    return 0;
}

static void InstallHook(void)
{
    DWORD old;
    uint8_t *p = (uint8_t *)DBX_LOOPCALL;
    VirtualProtect(p, 8, PAGE_EXECUTE_READWRITE, &old);
    p[0] = 0xE8;
    *(int32_t *)(p + 1) = (int32_t)((uint8_t *)DispatchStub - (p + 5));
    p[5] = 0x90; p[6] = 0x90;
    VirtualProtect(p, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 8);
}

static void Init(HMODULE self)
{
    char ini[MAX_PATH], *s;
    GetModuleFileNameA(self, g_dir, MAX_PATH);
    s = strrchr(g_dir, '\\'); if (s) *s = 0;
    lstrcatA(g_dir, "\\ARENAJP");
    wsprintfA(ini, "%s\\arenajp.ini", g_dir);
#ifdef ARJP_TEST
    /* 試験用の切り替え（arenajp.ini の [Debug]）。配布版では読まず、どれも 0 のまま */
    g_log = GetPrivateProfileIntA("Debug", "Log", 0, ini);
    g_trace = GetPrivateProfileIntA("Debug", "TraceText", 0, ini);
    g_nopatch = GetPrivateProfileIntA("Debug", "NoPatch", 0, ini);
    g_nostr = GetPrivateProfileIntA("Debug", "NoStrings", 0, ini);
    g_nohook = GetPrivateProfileIntA("Debug", "NoHooks", 0, ini);
#endif
    if (GetPrivateProfileIntA("Main", "Enable", 1, ini) == 0) return;
    if (!CheckHost()) { LogF("DOSBox が想定と違うので何もしない"); return; }
    {
        char p[MAX_PATH];
        wsprintfA(p, "%s\\jpfont8.bin", g_dir);
        if (!Font_Load(p)) { LogF("フォントが読めない: %s", p); return; }
    }
    Files_Install();
    if (GetPrivateProfileIntA("Main", "Hires", 1, ini)) {
        char p[MAX_PATH];
        wsprintfA(p, "%s\\jpfont16.bin", g_dir);
        if (!Hires_Install(p)) LogF("16 ドットの描き直しは使わない");
    }
    InstallHook();
#ifdef ARJP_TEST
    g_test = GetPrivateProfileIntA("Debug", "Test", 0, ini);
    if (g_test) TestCtl_Start();
#endif
    LogF("arenajp: 差し込み完了");
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        LoadWinmm();
        Init(h);
    }
    return TRUE;
}
