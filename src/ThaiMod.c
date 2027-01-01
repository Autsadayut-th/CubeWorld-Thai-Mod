#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define MOD_MAJOR_VERSION 7
#define MOD_MINOR_VERSION 1

static int StubZero(void* self, ...) { (void)self; return 0; }

// Padded vtable covering all CWModLoader / CubeWorldRetouch slots (0x00..0xE8) with ample headroom (64 slots).
typedef struct {
    void* slots[64];
} GenericModVtable;

typedef struct {
    GenericModVtable* vtbl;
    uint8_t priorities[64]; // All Priority uint8_t fields = 2 (NormalPriority)
} ThaiModObj;

typedef struct {
    uint32_t rva;
    wchar_t* orig_check;
    wchar_t* thai_ptr;
    size_t thai_len;
    int hits;
} UiEntry;

// Exact MSVC x64 std::wstring layout (32 bytes)
typedef struct {
    union {
        wchar_t buf[8];
        wchar_t* ptr;
    } u;
    size_t size;
    size_t res;
} MsvcWStr;

typedef struct {
    wchar_t* en;
    size_t en_len;
    wchar_t* th;
    size_t th_len;
    int is_prefix; // 0 = exact, 1 = prefix
} DynEntry;

static uint8_t* g_base = NULL;
static wchar_t g_fontPath[MAX_PATH]    = L"Mods\\ThaiMod\\font.ttf";
static wchar_t g_logPath[MAX_PATH]     = L"Mods\\ThaiMod\\thai_log.txt";
static wchar_t g_uiPath[MAX_PATH]      = L"Mods\\ThaiMod\\ui_th.txt";
static wchar_t g_retouchPath[MAX_PATH] = L"Mods\\ThaiMod\\retouch_th.txt";
static wchar_t g_untransPath[MAX_PATH] = L"Mods\\ThaiMod\\untranslated_log.txt";
static char g_fontPathA[MAX_PATH]      = "Mods\\ThaiMod\\font.ttf";

static HANDLE (WINAPI *g_origCreateFileW)(
    LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) = NULL;
static HANDLE (WINAPI *g_origCreateFileA)(
    LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE) = NULL;
static DWORD (WINAPI *g_origGetFileAttributesW)(LPCWSTR) = NULL;
static FILE* (__cdecl *g_origFopen)(const char*, const char*) = NULL;
static FILE* (__cdecl *g_origWFopen)(const wchar_t*, const wchar_t*) = NULL;

// DrawString hook state
typedef float* (*DrawStringFn)(void* self, void* vec, MsvcWStr* text, float x, float y);
static DrawStringFn g_origDrawString = NULL;
static uint8_t* g_drawTrampoline = NULL;

// ChatWidget::PrintMessage hook state (CWOffset(0x26BF10))
typedef void (*ChatPrintFn)(void* self, MsvcWStr* message, void* color);
static ChatPrintFn g_origChatPrint = NULL;
static uint8_t* g_chatTrampoline = NULL;

// CubeWorldRetouch ImGui font hook state (ImFontAtlas::AddFontFromMemoryTTF at fip+0xF8980)
typedef void* (*AddFontFromMemoryTTFFn)(
    void* atlas, void* font_data, int font_data_size,
    float size_pixels, void* font_cfg, const uint16_t* glyph_ranges);
static AddFontFromMemoryTTFFn g_origAddFontMem = NULL;
static uint8_t* g_fontTrampoline = NULL;
static uint8_t* g_imguiThaiFontBuf = NULL;
static int g_imguiThaiFontSize = 0;
static int g_imguiFontCalls = 0;
static const uint16_t g_thaiGlyphRanges[] = {
    0x0020, 0x00FF, // Basic Latin + Latin Supplement
    0x0E00, 0x0E7F, // Thai
    0x2000, 0x206F, // General Punctuation
    0
};

// Dynamic translation tables for DrawString hook
static DynEntry* g_exactEntries = NULL;
static size_t g_exactCount = 0;
static DynEntry* g_prefixEntries = NULL;
static size_t g_prefixCount = 0;
static uint8_t* g_dynPool = NULL;

// Deduplicated untranslated logger
#define MAX_SEEN 300
static uint64_t g_seenHashes[MAX_SEEN];
static int g_seenCount = 0;
static CRITICAL_SECTION g_logCS;
static int g_logCSInit = 0;

static void LogLine(const char* fmt, ...) {
    if (g_logCSInit) EnterCriticalSection(&g_logCS);
    FILE* f = _wfopen(g_logPath, L"ab");
    if (f) {
        va_list ap;
        va_start(ap, fmt);
        vfprintf(f, fmt, ap);
        va_end(ap);
        fputs("\r\n", f);
        fclose(f);
    }
    if (g_logCSInit) LeaveCriticalSection(&g_logCS);
}

static void LogLineW(const wchar_t* prefix, const wchar_t* val) {
    char buf[1024];
    int n = WideCharToMultiByte(CP_UTF8, 0, val, -1, buf, sizeof(buf) - 1, NULL, NULL);
    buf[(n > 0 && n < (int)sizeof(buf)) ? n : (sizeof(buf) - 1)] = '\0';
    LogLine("%S%s", prefix, buf);
}

static uint64_t HashWStr(const wchar_t* s, size_t len) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void LogUntranslated(const wchar_t* s, size_t len) {
    if (!g_logCSInit || len < 2 || len > 180) return;
    int hasAscii = 0, hasThai = 0;
    for (size_t i = 0; i < len; i++) {
        wchar_t c = s[i];
        if ((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z')) hasAscii = 1;
        else if (c >= 0x0E00 && c <= 0x0E7F) hasThai = 1;
    }
    if (!hasAscii || hasThai) return;

    uint64_t h = HashWStr(s, len);
    EnterCriticalSection(&g_logCS);
    for (int i = 0; i < g_seenCount; i++) {
        if (g_seenHashes[i] == h) {
            LeaveCriticalSection(&g_logCS);
            return;
        }
    }
    if (g_seenCount < MAX_SEEN) {
        g_seenHashes[g_seenCount++] = h;
        FILE* f = _wfopen(g_untransPath, L"ab");
        if (f) {
            char utf8[768];
            int n = WideCharToMultiByte(CP_UTF8, 0, s, (int)len, utf8, sizeof(utf8) - 1, NULL, NULL);
            if (n > 0) {
                utf8[n] = '\0';
                // Flatten CR/LF
                for (int k = 0; k < n; k++) {
                    if (utf8[k] == '\r' || utf8[k] == '\n') utf8[k] = ' ';
                }
                fprintf(f, "%s\r\n", utf8);
            }
            fclose(f);
        }
    }
    LeaveCriticalSection(&g_logCS);
}

static int EndsWithI_W(const wchar_t* s, const wchar_t* suffix) {
    if (!s || !suffix) return 0;
    size_t sl = wcslen(s), xl = wcslen(suffix);
    if (sl < xl) return 0;
    return _wcsicmp(s + (sl - xl), suffix) == 0;
}

static int EndsWithI_A(const char* s, const char* suffix) {
    if (!s || !suffix) return 0;
    size_t sl = strlen(s), xl = strlen(suffix);
    if (sl < xl) return 0;
    return _stricmp(s + (sl - xl), suffix) == 0;
}

static int ShouldRedirectFontW(const wchar_t* p) {
    return EndsWithI_W(p, L"resource1.dat") ||
           EndsWithI_W(p, L"resource2.dat") ||
           EndsWithI_W(p, L"arial.ttf")     ||
           EndsWithI_W(p, L"arialbd.ttf");
}

static int ShouldRedirectFontA(const char* p) {
    return EndsWithI_A(p, "resource1.dat") ||
           EndsWithI_A(p, "resource2.dat") ||
           EndsWithI_A(p, "arial.ttf")     ||
           EndsWithI_A(p, "arialbd.ttf");
}

static HANDLE WINAPI HookCreateFileW(
    LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile)
{
    if (lpFileName && ShouldRedirectFontW(lpFileName)) {
        LogLineW(L"[CreateFileW->FONT] ", lpFileName);
        return g_origCreateFileW(g_fontPath, dwDesiredAccess, dwShareMode,
                                 lpSecurityAttributes, dwCreationDisposition,
                                 dwFlagsAndAttributes, hTemplateFile);
    }
    return g_origCreateFileW(lpFileName, dwDesiredAccess, dwShareMode,
                             lpSecurityAttributes, dwCreationDisposition,
                             dwFlagsAndAttributes, hTemplateFile);
}

static HANDLE WINAPI HookCreateFileA(
    LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile)
{
    if (lpFileName && ShouldRedirectFontA(lpFileName)) {
        LogLine("[CreateFileA->FONT] %s", lpFileName);
        return g_origCreateFileA(g_fontPathA, dwDesiredAccess, dwShareMode,
                                 lpSecurityAttributes, dwCreationDisposition,
                                 dwFlagsAndAttributes, hTemplateFile);
    }
    return g_origCreateFileA(lpFileName, dwDesiredAccess, dwShareMode,
                             lpSecurityAttributes, dwCreationDisposition,
                             dwFlagsAndAttributes, hTemplateFile);
}

static DWORD WINAPI HookGetFileAttributesW(LPCWSTR lpFileName) {
    if (lpFileName && ShouldRedirectFontW(lpFileName)) {
        return g_origGetFileAttributesW(g_fontPath);
    }
    return g_origGetFileAttributesW(lpFileName);
}

static FILE* __cdecl HookFopen(const char* filename, const char* mode) {
    if (filename) {
        if (EndsWithI_A(filename, ".ttf") || EndsWithI_A(filename, ".otf") ||
            EndsWithI_A(filename, ".dat") || EndsWithI_A(filename, ".fon")) {
            LogLine("[fopen] %s", filename);
        }
        if (ShouldRedirectFontA(filename)) {
            LogLine("  -> REDIRECT TO: %s", g_fontPathA);
            return g_origFopen(g_fontPathA, mode);
        }
    }
    return g_origFopen(filename, mode);
}

static FILE* __cdecl HookWFopen(const wchar_t* filename, const wchar_t* mode) {
    if (filename) {
        if (ShouldRedirectFontW(filename)) {
            LogLineW(L"[_wfopen->FONT] ", filename);
            return g_origWFopen(g_fontPath, mode);
        }
    }
    return g_origWFopen(filename, mode);
}

static int PatchIATEntry(const char* dllName, const char* funcName, void* newFunc, void** outOrig) {
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)g_base;
    IMAGE_NT_HEADERS64* nt = (IMAGE_NT_HEADERS64*)(g_base + dos->e_lfanew);
    IMAGE_DATA_DIRECTORY impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!impDir.VirtualAddress) return 0;

    IMAGE_IMPORT_DESCRIPTOR* imp = (IMAGE_IMPORT_DESCRIPTOR*)(g_base + impDir.VirtualAddress);
    for (; imp->Name; imp++) {
        const char* curDll = (const char*)(g_base + imp->Name);
        if (_stricmp(curDll, dllName) != 0) continue;

        if (!imp->OriginalFirstThunk) continue;
        IMAGE_THUNK_DATA64* oft = (IMAGE_THUNK_DATA64*)(g_base + imp->OriginalFirstThunk);
        IMAGE_THUNK_DATA64* ft  = (IMAGE_THUNK_DATA64*)(g_base + imp->FirstThunk);
        for (; oft->u1.AddressOfData; oft++, ft++) {
            if (IMAGE_SNAP_BY_ORDINAL64(oft->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME* ibn = (IMAGE_IMPORT_BY_NAME*)(g_base + oft->u1.AddressOfData);
            if (strcmp((const char*)ibn->Name, funcName) == 0) {
                DWORD oldProt;
                VirtualProtect(&ft->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProt);
                if (outOrig && !*outOrig) *outOrig = (void*)ft->u1.Function;
                ft->u1.Function = (ULONGLONG)newFunc;
                VirtualProtect(&ft->u1.Function, sizeof(void*), oldProt, &oldProt);
                return 1;
            }
        }
    }
    return 0;
}

static void* AllocNearBase(uint8_t* base, size_t size, DWORD prot) {
    const uintptr_t step = 0x10000;
    const uintptr_t maxDelta = 0x60000000ULL;
    uintptr_t b = (uintptr_t)base & ~(step - 1);
    for (uintptr_t off = 0x01000000ULL; off < maxDelta; off += step) {
        void* p = VirtualAlloc((void*)(b + off), size, MEM_COMMIT | MEM_RESERVE, prot);
        if (p) return p;
    }
    for (uintptr_t off = 0x01000000ULL; off < maxDelta; off += step) {
        if (b <= off) break;
        void* p = VirtualAlloc((void*)(b - off), size, MEM_COMMIT | MEM_RESERVE, prot);
        if (p) return p;
    }
    return NULL;
}

static wchar_t* Utf8ToWidePool(const char* s, uint8_t** cursor, uint8_t* end, size_t* outLen) {
    int need = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (need <= 0) return NULL;
    size_t bytes = (size_t)need * sizeof(wchar_t);
    uintptr_t aligned = ((uintptr_t)(*cursor) + 1) & ~1ULL;
    if (aligned + bytes > (uintptr_t)end) return NULL;
    wchar_t* dst = (wchar_t*)aligned;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, dst, need);
    *cursor = (uint8_t*)(aligned + bytes);
    if (outLen) *outLen = (size_t)(need - 1);
    return dst;
}

// ============================================================
// Dynamic DrawString Translation Table (retouch_th.txt)
// ============================================================
static int CompareExactLen(const void* a, const void* b) {
    const DynEntry* da = (const DynEntry*)a;
    const DynEntry* db = (const DynEntry*)b;
    if (da->en_len != db->en_len) return (da->en_len < db->en_len) ? -1 : 1;
    return wcscmp(da->en, db->en);
}

static int ComparePrefixDesc(const void* a, const void* b) {
    const DynEntry* da = (const DynEntry*)a;
    const DynEntry* db = (const DynEntry*)b;
    if (da->en_len != db->en_len) return (da->en_len > db->en_len) ? -1 : 1;
    return wcscmp(da->en, db->en);
}

static const DynEntry *g_formats[256];
static size_t g_formatCount;
// Consume one complete record. Never parse the tail of a truncated line.
static int ReadTranslationLine(FILE *f, char *line, size_t cap) {
    for (;;) {
        size_t n = 0;
        int ch, invalid = 0;
        while ((ch = fgetc(f)) != EOF && ch != '\n') {
            if (!ch || n + 1 >= cap) invalid = 1;
            else line[n++] = (char)ch;
        }
        if (ferror(f) || (ch == EOF && !n)) return 0;
        if (invalid) continue;
        line[n] = 0;
        return 1;
    }
}

static void LoadRetouchTable(void) {
    FILE* f = _wfopen(g_retouchPath, L"rb");
    if (!f) {
        LogLine("[DRAW] retouch_th.txt not found.");
        return;
    }

    size_t poolSize = 512 * 1024;
    g_dynPool = (uint8_t*)malloc(poolSize);
    if (!g_dynPool) { fclose(f); return; }
    uint8_t* cursor = g_dynPool;
    uint8_t* end = g_dynPool + poolSize;

    size_t eCap = 256, pCap = 64;
    g_exactEntries  = (DynEntry*)calloc(eCap, sizeof(DynEntry));
    g_prefixEntries = (DynEntry*)calloc(pCap, sizeof(DynEntry));
    if (!g_exactEntries || !g_prefixEntries) {
        free(g_exactEntries); g_exactEntries = NULL;
        free(g_prefixEntries); g_prefixEntries = NULL;
        free(g_dynPool); g_dynPool = NULL;
        fclose(f);
        return;
    }

    char line[2048];
    int first = 1;
    while (ReadTranslationLine(f, line, sizeof line)) {
        char* p = line;
        if (first && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
        first = 0;
        size_t l = strlen(p);
        while (l > 0 && (p[l-1] == '\r' || p[l-1] == '\n')) p[--l] = '\0';
        if (l == 0 || p[0] == '#') continue;

        char* sep1 = strchr(p, '|');
        if (!sep1) continue;
        *sep1 = '\0';
        char* sep2 = strchr(sep1 + 1, '|');
        if (!sep2) continue;
        *sep2 = '\0';

        int isPrefix = (strcmp(p, "PF") == 0);
        if (!isPrefix && strcmp(p, "EX") != 0) continue;

        size_t enLen = 0, thLen = 0;
        wchar_t* enW = Utf8ToWidePool(sep1 + 1, &cursor, end, &enLen);
        wchar_t* thW = Utf8ToWidePool(sep2 + 1, &cursor, end, &thLen);
        if (!enW || !thW || enLen == 0) continue;

        if (isPrefix) {
            if (g_prefixCount == pCap) {
                DynEntry *next = realloc(g_prefixEntries, 2 * pCap * sizeof *next);
                if (!next) { LogLine("[DRAW] Prefix allocation failed"); break; }
                g_prefixEntries = next;
                pCap *= 2;
            }
            g_prefixEntries[g_prefixCount].en = enW;
            g_prefixEntries[g_prefixCount].en_len = enLen;
            g_prefixEntries[g_prefixCount].th = thW;
            g_prefixEntries[g_prefixCount].th_len = thLen;
            g_prefixEntries[g_prefixCount].is_prefix = 1;
            g_prefixCount++;
        } else {
            if (g_exactCount == eCap) {
                DynEntry *next = realloc(g_exactEntries, 2 * eCap * sizeof *next);
                if (!next) { LogLine("[DRAW] Entry allocation failed"); break; }
                g_exactEntries = next;
                eCap *= 2;
            }
            g_exactEntries[g_exactCount].en = enW;
            g_exactEntries[g_exactCount].en_len = enLen;
            g_exactEntries[g_exactCount].th = thW;
            g_exactEntries[g_exactCount].th_len = thLen;
            g_exactEntries[g_exactCount].is_prefix = 0;
            g_exactCount++;
        }
    }
    fclose(f);

    if (g_exactCount > 1)  qsort(g_exactEntries,  g_exactCount,  sizeof(DynEntry), CompareExactLen);
    if (g_prefixCount > 1) qsort(g_prefixEntries, g_prefixCount, sizeof(DynEntry), ComparePrefixDesc);
    for(size_t i=0;i<g_exactCount && g_formatCount<_countof(g_formats);i++) {
        const wchar_t *p=g_exactEntries[i].en;
        if(wcsstr(p,L"%d")||wcsstr(p,L"%.0f"))g_formats[g_formatCount++]=g_exactEntries+i;
    }
    LogLine("[DRAW] Loaded retouch_th.txt: %zu exact, %zu prefix entries.", g_exactCount, g_prefixCount);
}

static const DynEntry* FindExact(const wchar_t* s, size_t len) {
    size_t lo = 0, hi = g_exactCount;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (g_exactEntries[mid].en_len < len) lo = mid + 1;
        else if (g_exactEntries[mid].en_len > len) hi = mid;
        else {
            int cmp = wcsncmp(g_exactEntries[mid].en, s, len);
            if (cmp == 0) return &g_exactEntries[mid];
            if (cmp < 0) lo = mid + 1;
            else hi = mid;
        }
    }
    return NULL;
}

// Retouch names its character sections [name#class]. Read only section headers.
// Keep exact spelling and case. Never rewrite the save or the progress file.
static SRWLOCK nameLock=SRWLOCK_INIT;
static wchar_t playerNames[256][65];
static size_t playerCount;
static FILETIME nameStamp;
static ULONGLONG nextNameCheck;
static void RefreshNames(void){
    const wchar_t *path=L"Mods\\CubeWorldRetouch\\progress.ini";
    WIN32_FILE_ATTRIBUTE_DATA info;
    if(!GetFileAttributesExW(path,GetFileExInfoStandard,&info) ||
       CompareFileTime(&info.ftLastWriteTime,&nameStamp)==0)return;
    HANDLE h=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                         NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    if(h==INVALID_HANDLE_VALUE)return;
    char line[512],chunk[4096];
    DWORD got;
    size_t used=0;
    BOOL ok;
    while((ok=ReadFile(h,chunk,sizeof chunk,&got,NULL)) && got){
        for(DWORD i=0;i<got;i++){
            char ch=chunk[i];
            if(ch!='\n' && ch!='\r'){
                if(used<sizeof(line)-1)line[used++]=ch;
                continue;
            }
            line[used]=0;
            if(used>=5 && line[0]=='[' && line[used-1]==']' && playerCount<256){
                char *hash=strrchr(line,'#');
                if(hash && hash>line+1 && hash+2==line+used-1 && hash[1]>='0' && hash[1]<='9'){
                    wchar_t name[65];
                    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,line+1,(int)(hash-line-1),name,64);
                    if(n>0){
                        name[n]=0;
                        size_t j=0;
                        while(j<playerCount && wcscmp(playerNames[j],name))j++;
                        if(j==playerCount)wcscpy(playerNames[playerCount++],name);
                    }
                }
            }
            used=0;
        }
    }
    CloseHandle(h);
    if(ok)nameStamp=info.ftLastWriteTime;
}
static int PlayerLabel(const wchar_t *s,size_t n){
    if(!s || !n)return 0;
    ULONGLONG now=GetTickCount64();
    AcquireSRWLockShared(&nameLock);
    if(now>=nextNameCheck){
        ReleaseSRWLockShared(&nameLock);
        AcquireSRWLockExclusive(&nameLock);
        if(now>=nextNameCheck){nextNameCheck=now+3000;RefreshNames();}
        ReleaseSRWLockExclusive(&nameLock);
        AcquireSRWLockShared(&nameLock);
    }
    int found=0;
    for(size_t i=0;i<playerCount;i++){
        size_t len=wcslen(playerNames[i]);
        if(len<=n && (len==n || s[len]==L':') && !wmemcmp(s,playerNames[i],len)){
            found=1;break;
        }
    }
    ReleaseSRWLockShared(&nameLock);
    return found;
}

// Keep creature names scoped to hunts so player names are never rewritten.
static const DynEntry *HuntTarget(const wchar_t *s,size_t len) {
    if(!len || len>96)return NULL;
    wchar_t key[104]=L"HUNT: ";
    for(size_t i=0;i<len;i++)key[6+i]=(s[i]>=L'a'&&s[i]<=L'z')?s[i]-32:s[i];
    return FindExact(key,len+6);
}
// Match Retouch quest descriptions before the generic prefix translations.
static int QuestThai(const wchar_t *src,size_t len,wchar_t *out,size_t cap){
    if (!len || len>256 || cap<512) return 0;
    wchar_t s[257]; wmemcpy(s,src,len); s[len]=0;
    while(len && (s[len-1]==L' ' || s[len-1]==L'\n'||s[len-1]==L'\r'))s[--len]=0;
    wchar_t *p=s; while(*p==L' ')p++;
    wchar_t *end=NULL; unsigned long a,b;
    if(!_wcsnicmp(p,L"Hunt ",5) && p[5] && p[5]!=L'('){
        const wchar_t *obj=p+5;
        while(*obj==L' ')obj++;
        const DynEntry *hit=HuntTarget(obj,wcslen(obj));
        if(hit && !wcsncmp(hit->th,L"ล่า ",4))obj=hit->th+4;
        else if(hit)return swprintf(out,cap,L"%ls",hit->th);
        if(*obj)return swprintf(out,cap,L"ล่า%ls",obj);
    }
    if(!_wcsnicmp(p,L"Hunt: ",6)){
        const DynEntry *target=HuntTarget(p+6,wcslen(p+6));
        if(target)return swprintf(out,cap,L"%ls",target->th);
    }
    if (!_wcsnicmp(p,L"Fortune: earn ",14))return swprintf(out,cap,L"โชคลาภ: สะสมทอง");
    if (!_wcsnicmp(p,L"Clear ",6)){
        wchar_t *colon=wcsstr(p+6,L": ");
        if(!colon)return 0;
        *colon=0;
        const wchar_t *place=!_wcsicmp(p+6,L"camp")?L"ค่าย":p+6;
        if(!_wcsicmp(colon+2,L"defeat the boss that guards it."))return swprintf(out,cap,L"พิชิต%lsโดยกำจัดบอสที่เฝ้าอยู่",place);
        if(!_wcsnicmp(colon+2,L"destroy all ",12)){
            a=wcstoul(colon+14,&end,10);
            if(a && !_wcsicmp(end,L" of its stations."))return swprintf(out,cap,L"พิชิต%lsโดยทำลายสถานีทั้ง %lu แห่ง",place,a);
        }
        return 0;
    }
    if(!_wcsnicmp(p,L"Earn ",5)){
        a=wcstoul(p+5,&end,10);
        if(a && (!_wcsicmp(end,L" gold, any way you like: loot, gold bags, selling.")||!_wcsicmp(end,L" ทอง, any way you like: loot, gold bags, selling.")))
            return swprintf(out,cap,L"สะสม %lu ทองจากการเก็บของ ถุงทอง หรือขายสินค้า",a);
    }
    if(_wcsnicmp(p,L"Defeat ",7))return 0;
    a=wcstoul(p+7,&end,10); if(!a)return 0;
    if(*end==L' ' && end[1]){
        const wchar_t *name=end+1;
        size_t size=wcslen(name);
        if(name[size-1]==L'.')size--;
        const DynEntry *target=HuntTarget(name,size);
        if(target && !wcsncmp(target->th,L"ล่า ",4))
            return swprintf(out,cap,L"กำจัด%ls %lu ตัว",target->th+4,a);
    }
    if(!_wcsicmp(end,L" bosses or mini-bosses in this region."))return swprintf(out,cap,L"กำจัดบอสหรือมินิบอส %lu ตัวในเขตนี้",a);
    if(!_wcsicmp(end,L" enemies in this region at night."))return swprintf(out,cap,L"กำจัดศัตรู %lu ตัวในเขตนี้ตอนกลางคืน",a);
    if(!_wcsnicmp(end,L" enemies of level ",18)){
        b=wcstoul(end+18,&end,10);
        if(b && (!_wcsicmp(end,L" or higher in this region (above your party's best).")||!_wcsicmp(end,L" or higher in this region.")))
            return swprintf(out,cap,L"กำจัดศัตรูเลเวล %lu ขึ้นไป %lu ตัวในเขตนี้%ls",b,a,wcschr(end,L'(')?L" (สูงกว่าคนเลเวลสูงสุดในปาร์ตี้)":L"");
    }
    return 0;
}

// Cube World stores only the low byte of each UTF-16 character in some names.
// Use opt-in spellings only, since those bytes alone are ambiguous.
static wchar_t spellings[64][65];
static size_t spellingCount;
static void LoadSpellings(void){
    FILE *f=_wfopen(L"Mods\\ThaiMod\\player_names.txt",L"rb");
    if(!f)return;
    char line[512];
    while(spellingCount<64 && ReadTranslationLine(f,line,sizeof line)){
        line[strcspn(line,"\r\n")]=0;
        wchar_t *dst=spellings[spellingCount];
        const char *p=!strncmp(line,"\xef\xbb\xbf",3)?line+3:line;
        if(!*p || *p=='#' || !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,p,-1,dst,65))continue;
        for(size_t j=0;dst[j];j++)if(dst[j]>=0xe01 && dst[j]<=0xe5b){spellingCount++;break;}
    }
    fclose(f);
}
static const wchar_t *OriginalSpelling(const wchar_t *s,size_t len){
    if(!len || len>64)return NULL;
    for(size_t i=0;i<spellingCount;i++){
        const wchar_t *name=spellings[i];
        if(wcslen(name)!=len)continue;
        size_t j=0;
        for(;j<len;j++)if(s[j]!=name[j] && s[j]!=(name[j]&255))break;
        if(j==len)return name;
    }
    return NULL;
}


// Cube World Steam 1.0.0-1 only. Read the SDK's character name field,
// never keyboard messages. Copy values while the game owns the widgets.
static int NameLayout(void){
    if(!g_base)return 0;
    IMAGE_NT_HEADERS *nt=(void*)(g_base+((IMAGE_DOS_HEADER*)g_base)->e_lfanew);
    return nt->FileHeader.TimeDateStamp==0x5D93AB0D && nt->OptionalHeader.SizeOfImage==0x5B7000;
}
static int nameReadable(const void *p,size_t n){
    MEMORY_BASIC_INFORMATION m;
    return p && VirtualQuery(p,&m,sizeof m)==sizeof m && m.State==MEM_COMMIT &&
      !(m.Protect&(PAGE_GUARD|PAGE_NOACCESS)) && (uintptr_t)p-(uintptr_t)m.BaseAddress<=m.RegionSize &&
      n<=m.RegionSize-((uintptr_t)p-(uintptr_t)m.BaseAddress);
}
static unsigned char *nameField(void *base,size_t at){
    if(!base||!nameReadable(base,at+8))return NULL;
    unsigned char *p;memcpy(&p,(unsigned char*)base+at,8);return p;
}
static size_t ReadCreationName(void *game,wchar_t dest[65]){
    // Game.gui.charactername_node -> Node.text_shape -> TextShape.string.data
    unsigned char *node=nameField(game,0x118+0x78);
    unsigned char *shape=nameField(node,0x58);
    if(!nameReadable(shape,0x120))return 0;
    MsvcWStr *v=(void*)nameField(shape,0x108);
    uintptr_t end=(uintptr_t)nameField(shape,0x110);
    if(!v || end<=(uintptr_t)v || end-(uintptr_t)v<sizeof(*v))return 0;
    if(!nameReadable(v,sizeof *v) || !v->size || v->size>64 || v->res<v->size)return 0;
    const wchar_t *s=v->res>=8?v->u.ptr:v->u.buf;
    if((v->res<8 && v->size>=8)||!nameReadable(s,2*v->size))return 0;
    wmemcpy(dest,s,v->size);dest[v->size]=0;
    return v->size;
}

// Only observe the character creation widget while the style panel is visible.
// Bind a spelling to the saved name bytes and class, not to a screen position.
static volatile LONG64 styleSeen;
static wchar_t pendingThai[65],activeThai[17],activeRaw[17];
static unsigned activeClass;
static SRWLOCK spellingLock=SRWLOCK_INIT;
static wchar_t aliasPath[MAX_PATH];
static int ThaiChar(wchar_t c){
    return (c>=0xe01&&c<=0xe3a)||(c>=0xe3f&&c<=0xe5b);
}
static int NameFits(const wchar_t *name,const wchar_t *raw,size_t n){
    if(!n||n>16||wcslen(name)!=n)return 0;
    int thai=0;
    for(size_t i=0;i<n;i++){
        if(ThaiChar(name[i]))thai=1;
        else if(name[i]<32||name[i]>126)return 0;
        if(raw[i]!=(name[i]&255))return 0;
    }
    return thai;
}
static void ReadAliases(const wchar_t *raw,unsigned job,wchar_t *out){
    FILE *fp=_wfopen(aliasPath,L"rb");
    if(!fp)return;
    char line[256]; wchar_t name[65];
    while(ReadTranslationLine(fp,line,sizeof line)){
        line[strcspn(line,"\r\n")]=0;
        char *end;
        if(strtoul(line,&end,10)!=job||end==line||*end!='\t')continue;
        if(MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,end+1,-1,name,65)
           &&NameFits(name,raw,wcslen(raw)))wcscpy(out,name);
    }
    fclose(fp);
}
static void SaveAlias(unsigned job,const wchar_t *name){
    char bytes[100];
    if(!WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,name,-1,bytes,sizeof bytes,NULL,NULL))return;
    FILE *fp=_wfopen(aliasPath,L"ab");
    if(!fp){LogLine("[Names] Cannot persist Thai display name");return;}
    fprintf(fp,"%u\t%s\n",job,bytes);fclose(fp);
}
static void NameTick(void *self,void *game){
    (void)self;
    static ULONGLONG nextTick,expiry;
    ULONGLONG now=GetTickCount64();
    if(!game||now<nextTick)return;
    nextTick=now+50;
    ULONGLONG seen=InterlockedCompareExchange64(&styleSeen,0,0);
    if(seen && now-seen<200){
        wchar_t label[65]={0};
        size_t n=ReadCreationName(game,label);
        if(n && n<=16){
            wcscpy(pendingThai,label);expiry=now+60000;
        }
        return;
    }
    if(now>expiry)pendingThai[0]=0;
    unsigned char *player=nameField(nameField(game,8),0x448);
    if(!nameReadable(player,0x968))return;
    unsigned job=player[0x14c];
    wchar_t raw[17]={0},display[17]={0};
    size_t n=0;
    while(n<16 && player[0x958+n]){raw[n]=player[0x958+n];n++;}
    if(!n || !job)return;
    int confirmed=NameFits(pendingThai,raw,n);
    if(!confirmed && activeClass==job&&!wcscmp(raw,activeRaw))return;
    ReadAliases(raw,job,display);
    if(confirmed){
        if(wcscmp(display,pendingThai))SaveAlias(job,pendingThai);
        wcscpy(display,pendingThai);pendingThai[0]=0;
    }
    AcquireSRWLockExclusive(&spellingLock);
    activeClass=job;wcscpy(activeRaw,raw);wcscpy(activeThai,display);
    ReleaseSRWLockExclusive(&spellingLock);
}
// Old saves store only low bytes. Never guess from printable Latin text,
// question marks, underscores or Retouch's sanitized progress keys.
static const wchar_t *DisplayName(const wchar_t *s,size_t n,int hud){
    static _Thread_local wchar_t copy[17];
    if(!s||!n||n>16)return NULL;
    int control=0;
    for(size_t i=0;i<n;i++)if(s[i]<32)control=1;
    int local=0;
    if(hud||control){
        AcquireSRWLockShared(&spellingLock);
        local=wcslen(activeRaw)==n && !wmemcmp(s,activeRaw,n);
        int match=activeThai[0] && local;
        if(match)wcscpy(copy,activeThai);
        ReleaseSRWLockShared(&spellingLock);
        if(match)return copy;
    }
    const wchar_t *manual=OriginalSpelling(s,n);
    if(manual && (control || hud || !wmemcmp(manual,s,n)))return manual;
    if(!control || (!hud && !local))return NULL;
    for(size_t i=0;i<n;i++){
        if(s[i]>0x5b||!ThaiChar(0xe00+s[i]))return NULL;
        copy[i]=0xe00+s[i];
    }
    copy[n]=0;return copy;
}

// The character list may already contain a localized level prefix.
// Match the complete race/class pair so unrelated names stay untouched.
static int CharacterRowThai(const wchar_t *s, size_t len, wchar_t out[512]) {
    if (!len || len>256 || !wmemchr(s,L' ',len)) return 0;
    size_t pos=0;
    const wchar_t *prefixes[]={L"เลเวล ",L"Level ",L"LVL ",L"LV ",L"Lv. "};
    for(size_t i=0;i<sizeof(prefixes)/sizeof(*prefixes);i++) {
        size_t n=wcslen(prefixes[i]);
        if(len>n && !_wcsnicmp(s,prefixes[i],n)){pos=n;break;}
    }
    if(!pos)return 0;
    while(pos<len && s[pos]==L' ')pos++;
    size_t start=pos;
    while(pos<len && s[pos]>=L'0' && s[pos]<=L'9')pos++;
    size_t digits=pos-start;
    if(!digits || (pos<len && s[pos]!=L' '))return 0;
    while(pos<len && s[pos]==L' ')pos++;
    if(pos==len)return swprintf(out,512,L"เลเวล %.*ls",(int)digits,s+start);
    while(len>pos && s[len-1]==L' ')len--;
    if(pos>=len || !wmemchr(s+pos,L' ',len-pos))return 0;
    const DynEntry *pair=FindExact(s+pos,len-pos);
    if(!pair || digits+pair->th_len+8>=512)return 0;
    return swprintf(out,512,L"เลเวล %.*ls %ls",(int)digits,s+start,pair->th);
}

static int TooltipThai(const wchar_t*,size_t,wchar_t*);
static float* HookDrawString(void* self, void* vec, MsvcWStr* text, float x, float y) {
    if (text && text->size > 0 && text->size <= 511) {
        const wchar_t* s = (text->res >= 8) ? text->u.ptr : text->u.buf;
        size_t len = text->size;
        if (s) {
            if((len==4&&!wmemcmp(s,L"สีผม",4))||(len==10&&!wmemcmp(s,L"Hair color",10)))
                InterlockedExchange64(&styleSeen,GetTickCount64());
            const wchar_t *original=DisplayName(s,len,0);
            if(original || PlayerLabel(s,len)){
                // The compact HUD name is drawn beside the level, unlike the character list.
                if(x>=40 && x<128 && y>=0 && y<60) x=128.0f;
                if(original){
                    MsvcWStr label={0};label.u.ptr=(wchar_t*)original;label.size=len;label.res=64;
                    return g_origDrawString(self,vec,&label,x,y);
                }
                return g_origDrawString(self,vec,text,x,y);
            }
            // Optional ItemDetails companion receives the visible label, never the save data.
            typedef void (*DetailText)(const void*,const wchar_t*,size_t,float,float);
            static DetailText observer;
            static ULONGLONG retry;
            if(!observer && GetTickCount64()>=retry){
                HMODULE module=GetModuleHandleW(L"ItemDetails.dll");
                if(module)observer=(DetailText)GetProcAddress(module,"ItemDetailsText");
                retry=GetTickCount64()+2000;
            }
            if(observer)observer(self,s,len,x,y);
            // Optional LevelPoints formatter only handles the local character sheet.
            typedef int (*SheetText)(const void*,const wchar_t*,size_t,wchar_t*,size_t);
            static SheetText sheet;
            static ULONGLONG retrySheet;
            if(!sheet && GetTickCount64()>=retrySheet){
                HMODULE module=GetModuleHandleW(L"LevelPoints.dll");
                if(module)sheet=(SheetText)GetProcAddress(module,"LevelPointsCharacterText");
                retrySheet=GetTickCount64()+2000;
            }
            if(sheet){
                wchar_t label[96];
                int size=sheet(self,s,len,label,96);
                if(size>0 && size<96){
                    MsvcWStr tmp={0};tmp.u.ptr=label;tmp.size=size;tmp.res=95;
                    return g_origDrawString(self,vec,&tmp,x,y);
                }
            }
            wchar_t quest[512];
            int qlen=CharacterRowThai(s,len,quest);
            if(!qlen)qlen=QuestThai(s,len,quest,512);
            if(!qlen)qlen=TooltipThai(s,len,quest);
            if(qlen>0){
                MsvcWStr tmp={0}; tmp.u.ptr=quest; tmp.size=qlen; tmp.res=511;
                return g_origDrawString(self,vec,&tmp,x,y);
            }
            // 1. Exact match
            const DynEntry* ex = FindExact(s, len);
            if (ex) {
                MsvcWStr tmp;
                tmp.u.ptr = ex->th;
                tmp.size = ex->th_len;
                tmp.res = (ex->th_len < 16) ? 16 : ex->th_len;
                return g_origDrawString(self, vec, &tmp, x, y);
            }

            // 2. Prefix match (longest first)
            for (size_t i = 0; i < g_prefixCount; i++) {
                const DynEntry* pf = &g_prefixEntries[i];
                if (len > pf->en_len && wcsncmp(s, pf->en, pf->en_len) == 0) {
                    size_t restLen = len - pf->en_len;
                    size_t totalLen = pf->th_len + restLen;
                    if (totalLen < 512) {
                        wchar_t buf[512];
                        wmemcpy(buf, pf->th, pf->th_len);
                        wmemcpy(buf + pf->th_len, s + pf->en_len, restLen);
                        buf[totalLen] = L'\0';
                        MsvcWStr tmp;
                        tmp.u.ptr = buf;
                        tmp.size = totalLen;
                        tmp.res = (totalLen < 16) ? 16 : totalLen;
                        return g_origDrawString(self, vec, &tmp, x, y);
                    }
                }
            }

            // 2b. Inline "Requires level " inside multi-line item tooltips
            static const wchar_t kReqEn[] = L"Requires level ";
            static const wchar_t kReqTh[] = { 0x0E15,0x0E49,0x0E2D,0x0E07,0x0E01,0x0E32,0x0E23,0x0E40,0x0E25,0x0E40,0x0E27,0x0E25,0x0020,0 }; // ต้องการเลเวล 
            const size_t kReqEnLen = 15, kReqThLen = 13;
            const wchar_t* found = (len >= kReqEnLen && len < 480) ? wcsstr(s, kReqEn) : NULL;
            if (found) {
                size_t head = (size_t)(found - s);
                size_t tail = len - head - kReqEnLen;
                size_t totalLen = head + kReqThLen + tail;
                if (totalLen < 512) {
                    wchar_t buf[512];
                    if (head > 0) wmemcpy(buf, s, head);
                    wmemcpy(buf + head, kReqTh, kReqThLen);
                    if (tail > 0) wmemcpy(buf + head + kReqThLen, found + kReqEnLen, tail);
                    buf[totalLen] = L'\0';
                    MsvcWStr tmp;
                    tmp.u.ptr = buf;
                    tmp.size = totalLen;
                    tmp.res = (totalLen < 16) ? 16 : totalLen;
                    return g_origDrawString(self, vec, &tmp, x, y);
                }
            }

            // 2c. Numeric "<N> GOLD" (with optional trailing space)
            {
                size_t trimmed = len;
                while (trimmed > 0 && s[trimmed - 1] == L' ') trimmed--;
                if (trimmed > 5 && wcsncmp(s + trimmed - 5, L" GOLD", 5) == 0) {
                    size_t numLen = trimmed - 5;
                    int allDigits = (numLen > 0 && numLen <= 16);
                    for (size_t k = 0; k < numLen && allDigits; k++) {
                        if (s[k] < L'0' || s[k] > L'9') allDigits = 0;
                    }
                    if (allDigits) {
                        static const wchar_t kGoldTh[] = { L' ', 0x0E17, 0x0E2D, 0x0E07, 0 }; //  ทอง
                        wchar_t buf[64];
                        wmemcpy(buf, s, numLen);
                        wmemcpy(buf + numLen, kGoldTh, 5);
                        MsvcWStr tmp;
                        tmp.u.ptr = buf;
                        tmp.size = numLen + 4;
                        tmp.res = 63;
                        return g_origDrawString(self, vec, &tmp, x, y);
                    }
                }
            }

            // 3. Log untranslated ASCII-bearing strings once for future coverage
            LogUntranslated(s, len);
        }
    }
    return g_origDrawString(self, vec, text, x, y);
}

// Minimal safe x64 prologue instruction-length decoder (handles standard non-RIP-relative MSVC prologues)
static size_t DecodeSafePrologueLen(const uint8_t* code, size_t minBytes) {
    size_t pos = 0;
    while (pos < minBytes && pos < 32) {
        uint8_t b0 = code[pos];
        uint8_t b1 = code[pos + 1];
        // Retouch 1.1 outline loads its stack size before calling __chkstk.
        if (b0==0xB8 && !memcmp(code+pos,"\xB8\x68\x14\x00\x00",5)) { pos+=5; continue; }
        // push rbx/rbp/rsi/rdi (53, 55, 56, 57) or push r12-r15 (41 54..57)
        if (b0 >= 0x50 && b0 <= 0x57) { pos += 1; continue; }
        if (b0 == 0x41 && b1 >= 0x50 && b1 <= 0x57) { pos += 2; continue; }
        // REX.W + push (40 53..57)
        if (b0 == 0x40 && b1 >= 0x50 && b1 <= 0x57) { pos += 2; continue; }
        // mov [rsp+disp8], reg (48 89 4C/54/5C/64/6C/74/7C 24 disp8) or 4C 89 44/4C 24 disp8
        if ((b0 == 0x48 || b0 == 0x4C) && b1 == 0x89 && code[pos + 3] == 0x24 && (code[pos + 2] & 0xC7) == 0x44) {
            pos += 5; continue;
        }
        // sub rsp, imm8 (48 83 EC imm8)
        if (b0 == 0x48 && b1 == 0x83 && code[pos + 2] == 0xEC) { pos += 4; continue; }
        // sub rsp, imm32 (48 81 EC imm32)
        if (b0 == 0x48 && b1 == 0x81 && code[pos + 2] == 0xEC) { pos += 7; continue; }
        // mov rbp, rsp (48 8B EC) or mov reg, reg (48/49/4C 8B C0..FF)
        if ((b0 == 0x48 || b0 == 0x49 || b0 == 0x4C) && b1 == 0x8B && code[pos + 2] >= 0xC0) { pos += 3; continue; }
        // mov reg, reg (48 89 C0..FF)
        if (b0 == 0x48 && b1 == 0x89 && code[pos + 2] >= 0xC0) { pos += 3; continue; }
        // movaps [r11+disp8], xmm8..xmm15 (45 0F 29 xx disp8) - used by BaseWidget::DrawString prologue
        if (b0 == 0x45 && b1 == 0x0F && code[pos + 2] == 0x29 && (code[pos + 3] & 0xC0) == 0x40) { pos += 5; continue; }
        // movaps [r11+disp8], xmm0..xmm7 (41 0F 29 xx disp8)
        if (b0 == 0x41 && b1 == 0x0F && code[pos + 2] == 0x29 && (code[pos + 3] & 0xC0) == 0x40) { pos += 5; continue; }
        // movaps [rsp+disp32], xmm0..xmm7 (0F 29 xx 24 disp32) - used by Retouch AddFontFromMemoryTTF
        if (b0 == 0x0F && b1 == 0x29 && code[pos + 3] == 0x24 && (code[pos + 2] & 0xC7) == 0x84) { pos += 8; continue; }
        // movaps [rsp+disp8], xmm0..xmm7 (0F 29 xx 24 disp8)
        if (b0 == 0x0F && b1 == 0x29 && code[pos + 3] == 0x24 && (code[pos + 2] & 0xC7) == 0x44) { pos += 5; continue; }
        // lea rbp, [rsp+disp8] (48 8D 6C 24 imm8)
        if (b0 == 0x48 && b1 == 0x8D && code[pos + 2] == 0x6C && code[pos + 3] == 0x24) { pos += 5; continue; }
        // Unknown or RIP-relative -> stop safely
        break;
    }
    return pos;
}

static void WriteAbsJmp14(uint8_t* dst, void* target) {
    dst[0] = 0xFF; dst[1] = 0x25;
    dst[2] = 0x00; dst[3] = 0x00; dst[4] = 0x00; dst[5] = 0x00;
    *(uint64_t*)(dst + 6) = (uint64_t)target;
}

static void* HookAddFontFromMemoryTTF(
    void* atlas, void* font_data, int font_data_size,
    float size_pixels, void* font_cfg, const uint16_t* glyph_ranges)
{
    g_imguiFontCalls++;
    if (g_imguiThaiFontBuf && g_imguiThaiFontSize > 0) {
        if (g_imguiFontCalls <= 2) {
            LogLine("[RETOUCH-FONT] Call #%d size=%.1f origSize=%d -> THAI FONT (%d bytes) + U+0E00..0E7F",
                    g_imguiFontCalls, size_pixels, font_data_size, g_imguiThaiFontSize);
        }
        return g_origAddFontMem(atlas, g_imguiThaiFontBuf, g_imguiThaiFontSize,
                                size_pixels, font_cfg, g_thaiGlyphRanges);
    }
    return g_origAddFontMem(atlas, font_data, font_data_size, size_pixels, font_cfg, glyph_ranges);
}

// Exact MSVC x64 std::string layout (32 bytes, UTF-8)
typedef struct {
    union {
        char buf[16];
        char* ptr;
    } u;
    size_t size;
    size_t res;
} MsvcStr;

// CubeWorldRetouch ImGui text helper hooks:
//   fip+0x52280 : DrawCenteredText(dl, font, pos, col, std::string* text)
//   fip+0x52F60 : DrawOutlinedText(dl, font, pos, col, borderCol, std::string* text)
//   fip+0x136D90: ImGui::TextEx(const char* text, const char* text_end, int flags)  <-- tooltips & quest descriptions!
typedef void (*RetouchCenteredFn)(void* dl, void* font, uint64_t pos, uint32_t col, MsvcStr* text);
typedef void (*RetouchOutlinedFn)(void* dl, void* font, uint64_t pos, uint32_t col, uint32_t borderCol, MsvcStr* text);
typedef void (*ImGuiTextExFn)(const char* text, const char* text_end, int flags);
static RetouchCenteredFn g_origRetouchCentered = NULL;
static RetouchOutlinedFn g_origRetouchOutlined = NULL;
static ImGuiTextExFn     g_origImGuiTextEx     = NULL;
static uint8_t* g_centeredTrampoline = NULL;
static uint8_t* g_outlinedTrampoline = NULL;
static uint8_t* g_textExTrampoline   = NULL;
static wchar_t g_imguiUntransPath[MAX_PATH] = L"Mods\\ThaiMod\\untranslated_imgui.txt";
#define MAX_SEEN_IMGUI 300
static uint64_t g_seenImguiHashes[MAX_SEEN_IMGUI];
static int g_seenImguiCount = 0;

static uint64_t HashCStr(const char* s, size_t len) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint8_t)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void LogUntranslatedUtf8(const char* s, size_t len) {
    if (!g_logCSInit || len < 2 || len > 180) return;
    int hasAscii = 0, hasNonAscii = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) hasAscii = 1;
        else if (c >= 0x80) hasNonAscii = 1;
    }
    if (!hasAscii || hasNonAscii) return;
    // Skip ImGui internal IDs
    for (size_t i = 0; i + 1 < len; i++) {
        if (s[i] == '#' && s[i + 1] == '#') return;
    }
    uint64_t h = HashCStr(s, len);
    EnterCriticalSection(&g_logCS);
    for (int i = 0; i < g_seenImguiCount; i++) {
        if (g_seenImguiHashes[i] == h) { LeaveCriticalSection(&g_logCS); return; }
    }
    if (g_seenImguiCount < MAX_SEEN_IMGUI) {
        g_seenImguiHashes[g_seenImguiCount++] = h;
        FILE* f = _wfopen(g_imguiUntransPath, L"ab");
        if (f) {
            fwrite(s, 1, len, f);
            fputs("\r\n", f);
            fclose(f);
        }
    }
    LeaveCriticalSection(&g_logCS);
}


// Match the limited Retouch placeholders as data. Never run table text as printf.
static const wchar_t* FormatToken(const wchar_t *p) {
    if (!wcsncmp(p,L"%.0f",4)) return p+4;
    if (*p==L'%' && (p[1]==L'd'||p[1]==L's')) return p+2;
    return NULL;
}
static int FormatThai(const wchar_t *text, wchar_t out[512]) {
    if (!wcspbrk(text,L"0123456789")) return 0;
    for (size_t i=0;i<g_formatCount;i++) {
        // Longer, specific quests precede the generic monster name pattern.
        const DynEntry *e=g_formats[g_formatCount-1-i];
        const wchar_t *p=e->en,*s=text,*part[4],*token[4];
        size_t length[4],count=0;
        while (*p) {
            const wchar_t *next=FormatToken(p);
            if (!next) {
                if (*p==L'%' && p[1]==L'%') p++;
                if (*s!=*p && _wcsnicmp(s,p,1)) break;
                s++;p++;continue;
            }
            if (count==4) break;
            const wchar_t *start=s;
            if (p[1]==L's') {
                // Only the two known name formats end in these delimiters.
                const wchar_t *end=next[0]==L'.' ? wcsrchr(s,L'.') : wcsstr(s,L" reached level ");
                if (!end) break;
                s=end;
             } else {
                while (*s>=L'0' && *s<=L'9')s++;
                if(s>start && *next!='.' && *s=='.' && s[1]>=L'0' && s[1]<=L'9'){
                    s++;
                    while(*s>=L'0' && *s<=L'9')s++;
                }
            }
            if (start==s) break;
            token[count]=p;part[count]=start;length[count++]=(size_t)(s-start);
            p=next;
        }
        if (*p || *s || !count) continue;
        size_t k=0,n=0;
        for (p=e->th;*p;) {
            const wchar_t *next=FormatToken(p);
            if (next) {
                if(k>=count||wcsncmp(p,token[k],next-p)||n+length[k]>=512)return 0;
                wmemcpy(out+n,part[k],length[k]);n+=length[k++];p=next;
            } else {
                if(n>=511)return 0;
                if(*p==L'%' && p[1]==L'%')p++;
                out[n++]=*p++;
            }
        }
        if(k!=count)return 0;
        out[n]=0;return (int)n;
    }
    return 0;
}
static const DynEntry *SkillPhrase(const wchar_t *s,size_t n){
    if(!n)return NULL;
    const DynEntry *e=FindExact(s,n);
    if(e)return e;
    size_t lo=0,hi=g_exactCount;
    while(lo<hi){
        size_t mid=lo+(hi-lo)/2;
        if(g_exactEntries[mid].en_len<n)lo=mid+1;else hi=mid;
    }
    for(;lo<g_exactCount && g_exactEntries[lo].en_len==n;lo++)
        if(!_wcsnicmp(g_exactEntries[lo].en,s,n))return g_exactEntries+lo;
    return NULL;
}

static int StatusLine(const wchar_t *line,size_t n,wchar_t *out){
    // Retouch joins the name and class into one string on death.
    const wchar_t *sep=wcsstr(line,L" - ");
    if(sep && sep>line && sep-line<=64 && !_wcsnicmp(sep+3,L"level ",6)){
        const wchar_t *num=sep+9,*job=num+wcsspn(num,L"0123456789");
        const wchar_t *spec=wcsstr(job,L" (");
        if(job>num && job-num<10 && *job==' ' && spec && spec>job+1 && line[n-1]==')' && spec+3<line+n){
            const DynEntry *a=SkillPhrase(job+1,spec-job-1),*b=SkillPhrase(spec+2,line+n-spec-3);
            const wchar_t *name=DisplayName(line,sep-line,0);
            if(a && b && a->th_len+b->th_len<400)
                return swprintf(out,512,L"%.*ls  -  เลเวล %.*ls %ls (%ls)",(int)(sep-line),name?name:line,(int)(job-num),num,a->th,b->th);
        }
    }
    static const struct {const wchar_t *en,*th;} stats[]={
        {L"HEALTH REGENERATION BY DAY",L"การฟื้นฟูพลังชีวิตตอนกลางวัน"},
        {L"ARMOR, RESISTANCE BY DAY",L"เกราะและความต้านทานตอนกลางวัน"},
        {L"DAMAGE AT NIGHT",L"ความเสียหายตอนกลางคืน"},
        {L"XP FROM KILLS",L"ค่าประสบการณ์จากการสังหาร"},
        {L"MANA/S",L"มานาต่อวินาที"},{L"SPELL POWER",L"พลังเวท"},
        {L"ATTACK POWER",L"พลังโจมตี"},{L"ATTACK SPEED",L"ความเร็วโจมตี"},
        {L"SWIMMING SPEED",L"ความเร็วว่ายน้ำ"},{L"CRITICAL CHANCE",L"โอกาสคริติคอล"},
        {L"HEALTH REGENERATION",L"การฟื้นฟูพลังชีวิต"},{L"MANA REGENERATION",L"การฟื้นฟูมานา"},
        {L"MAXIMUM HEALTH",L"พลังชีวิตสูงสุด"},{L"RESISTANCE",L"ความต้านทาน"},
        {L"ARMOR",L"เกราะ"},{L"DAMAGE",L"ความเสียหาย"},{L"FALL DAMAGE",L"ความเสียหายจากการตกที่สูง"},
        {L"LESS STAMINA USE",L"ใช้ความอึดลดลง"},{L"MORE STAMINA USE",L"ใช้ความอึดเพิ่มขึ้น"},
        {L"LESS FALL DAMAGE",L"ความเสียหายจากการตกที่สูงลดลง"},{L"MORE FALL DAMAGE",L"ความเสียหายจากการตกที่สูงเพิ่มขึ้น"}
    };
    size_t k=wcsspn(line,L"+-0123456789.%");
    if(k>18 || (k && line[k]!=' '))return 0;
    const wchar_t *stat=line+k+(k?1:0);
    for(size_t i=0;i<_countof(stats);i++){
        size_t z=wcslen(stats[i].en);
        if(_wcsnicmp(stat,stats[i].en,z))continue;
        const wchar_t *p=stat+z;
        if(k && !_wcsicmp(p,L" in water"))return swprintf(out,512,L"%ls %.*ls ในน้ำ",stats[i].th,(int)k,line);
        if(!*p && k)return swprintf(out,512,L"%ls %.*ls",stats[i].th,(int)k,line);
        if(*p!=' ')continue;
        p++;
        if(*p=='(' && line[n-1]==')')p++;
        size_t l=line+n-p;
        if(l && p[l-1]==')')l--;
        if(!_wcsnicmp(p,L"while ",6)||!_wcsnicmp(p,L"with ",5)||!_wcsnicmp(p,L"in water",8)||!_wcsnicmp(p,L"at night",8)){
            const DynEntry *cond=SkillPhrase(p,l);
            if(cond && cond->th_len<400)return swprintf(out,512,L"%ls %.*ls %ls",stats[i].th,(int)k,line,cond->th);
        }
    }
    return 0;
}

// Normalize wrapped tooltips before matching variable keys and numeric values.
static int TooltipThai(const wchar_t *src,size_t len,wchar_t *out){
    if(!len || len>511)return 0;
    wchar_t line[512];size_t n=0;int gap=0;
    for(size_t i=0;i<len;i++){
        wchar_t ch=src[i];
        if(ch==' '||ch=='\t'||ch=='\n'||ch=='\r'){gap=n>0;continue;}
        if(gap)line[n++]=' ';
        gap=0;line[n++]=ch;
    }
    line[n]=0;
    static const wchar_t start[]=L"Move in any direction and press ";
    static const wchar_t tail[]=L"to roll clear of attacks";
    const wchar_t *key=line;
    if(!_wcsnicmp(line,start,_countof(start)-1))key+=_countof(start)-1;
    if(key!=line || !_wcsnicmp(line,tail,_countof(tail)-1)){
        const wchar_t *p=key;
        while(*p && p-key<64 && _wcsnicmp(p,tail,_countof(tail)-1))p++;
        if(*p && !_wcsnicmp(p,tail,_countof(tail)-1)){
            size_t k=p-key;
            while(k && key[k-1]==' ')k--;
            wchar_t button[65]={0};wmemcpy(button,key,k);
            const DynEntry *bind=k?FindExact(button,k):NULL;
            const wchar_t *label=bind?bind->th:button;
            if(!_wcsicmp(button,L"mouse 3"))label=L"เมาส์กลาง";
            return swprintf(out,512,L"%ls%ls%lsกลิ้งหลบการโจมตี ระหว่างกลิ้งจะไม่ถูกโจมตี%ls",
                k?L"เคลื่อนที่ไปทิศใดก็ได้แล้วกด":L"",label,k?L" เพื่อ":L"",
                wcschr(p,L'%')?L" กลิ้งได้ไกลขึ้นเล็กน้อย เมื่อกลิ้งเสร็จจะวิ่งเร็วขึ้น 30% แล้วค่อย ๆ กลับสู่ความเร็วปกติภายใน 1 วินาที ช่วยให้พ้นระยะโจมตี กายกรรมและกระโจนว่องไวของมนุษย์กบช่วยเพิ่มผลนี้":L"");
        }
    }
    wchar_t raw[512];wmemcpy(raw,src,len);raw[len]=0;
    int size=FormatThai(raw,out);
    if(!size && wcscmp(raw,line))size=FormatThai(line,out);
    if(size)return size;
    if(n && (size=StatusLine(line,n,out))>0)return size;
    const DynEntry *match=SkillPhrase(line,n);
    if(match && match->th_len<512){
        wmemcpy(out,match->th,match->th_len+1);return (int)match->th_len;
    }
    if(n>15 && !_wcsnicmp(line,L"Racial ability: ",16)){
        const DynEntry *ability=SkillPhrase(line+16,n-16);
        if(ability && ability->th_len<460)return swprintf(out,512,L"สกิลประจำเผ่า %ls",ability->th);
    }
    const wchar_t *tap=wcsstr(line,L"Tapping ");
    if(!tap)tap=wcsstr(line,L"TAPPING ");
    if(tap && !_wcsnicmp(line,L"Launches you forward",20)){
        const wchar_t *key=tap+8,*end=wcschr(key,' ');
        if(end && !_wcsnicmp(key,L"mouse ",6))end=wcschr(end+1,' ');
        if(end && end-key<40 && !_wcsicmp(end,L" while standing still does it too.")){
            const DynEntry *button=SkillPhrase(key,end-key);
            return swprintf(out,512,L"พุ่งไปข้างหน้าแล้วทุบพื้นเมื่อถึงจุดลง โจมตีศัตรูรอบตัว กด %.*ls ขณะยืนนิ่งเพื่อใช้ท่านี้ได้เช่นกัน",button?(int)button->th_len:(int)(end-key),button?button->th:key);
        }
    }
    return 0;
}

static int TranslateRawUtf8(const char* s, size_t len, char* outBuf, size_t outCap, size_t* outLen) {
    if (!s || len == 0 || len > 511) return 0;
    for (size_t i = 0; i + 1 < len; i++) {
        if (s[i] == '#' && s[i + 1] == '#') return 0;
    }
    int hasNonAscii = 0;
    for (size_t i = 0; i < len; i++) {
        if ((unsigned char)s[i] >= 0x80) { hasNonAscii = 1; break; }
    }

    wchar_t wbuf[512];
    int wn = MultiByteToWideChar(CP_UTF8, 0, s, (int)len, wbuf, 511);
    if (wn <= 0) return 0;
    wbuf[wn] = L'\0';
    const wchar_t *original=DisplayName(wbuf,wn,0);
    if(original){
        int count=WideCharToMultiByte(CP_UTF8,0,original,wn,outBuf,(int)outCap-1,NULL,NULL);
        if(count<=0)return 0;
        outBuf[count]=0;*outLen=count;return 1;
    }
    if(PlayerLabel(wbuf,wn))return 0;

    wchar_t quest[512];
    int qlen=CharacterRowThai(wbuf,wn,quest);
    if(!qlen)qlen=QuestThai(wbuf,wn,quest,512);
    // A vertical bar is the dictionary separator, so handle the combined cost here.
    if (!qlen && !wcsncmp(wbuf,L"FREE   |   ",11)) {
        wchar_t cooldown[512];
        int size=FormatThai(wbuf+11,cooldown);
        if(size>0 && size<470)qlen=swprintf(quest,512,L"ไม่ใช้พลัง   |   %ls",cooldown);
    }
    if(!qlen) {
        wchar_t *bar=wcsstr(wbuf,L"   |   ");
        if(bar && bar!=wbuf && bar[7]) {
            wchar_t left[512],right[512];
            *bar=0;
            int l=FormatThai(wbuf,left),r=FormatThai(bar+7,right);
            if (!l) {
                const DynEntry *cost=FindExact(wbuf,(size_t)(bar-wbuf));
                if(cost && cost->th_len<512) {
                    l=(int)cost->th_len;
                    wmemcpy(left,cost->th,l+1);
                }
            }
            *bar=L' ';
            if(l>0 && r>0 && l+r+7<512)qlen=swprintf(quest,512,L"%ls   |   %ls",left,right);
        }
    }
    if(!qlen)qlen=TooltipThai(wbuf,wn,quest);
    if(qlen>0){
        int n=WideCharToMultiByte(CP_UTF8,0,quest,qlen,outBuf,(int)outCap-1,NULL,NULL);
        if(n>0){outBuf[n]=0;*outLen=n;return 1;}
    }
    if (!hasNonAscii) {
        // Fix duplicate "ของ ของคุณ" from OF + YOUR concatenation
        const DynEntry* ex = FindExact(wbuf, (size_t)wn);
        if (!ex) {
            // Wrapped character tooltips may contain line breaks or padding.
            wchar_t flat[512];
            size_t n=0;
            int space=0;
            for(int i=0;i<wn;i++) {
                wchar_t ch=wbuf[i];
                if(ch==' '||ch=='\r'||ch=='\n'||ch=='\t'){space=n>0;continue;}
                if(space)flat[n++]=' ';
                space=0;
                flat[n++]=ch;
            }
            flat[n]=0;
            if(n)ex=FindExact(flat,n);
        }
        if (ex) {
            int un = WideCharToMultiByte(CP_UTF8, 0, ex->th, (int)ex->th_len, outBuf, (int)(outCap - 1), NULL, NULL);
            if (un > 0) {
                outBuf[un] = '\0';
                *outLen = (size_t)un;
                return 1;
            }
        }
    }
    for (size_t i = 0; i < g_prefixCount; i++) {
        const DynEntry* pf = &g_prefixEntries[i];
        if ((size_t)wn > pf->en_len && wcsncmp(wbuf, pf->en, pf->en_len) == 0) {
            size_t restLen = (size_t)wn - pf->en_len;
            size_t totalW = pf->th_len + restLen;
            if (totalW < 512) {
                wchar_t wout[512];
                wmemcpy(wout, pf->th, pf->th_len);
                wmemcpy(wout + pf->th_len, wbuf + pf->en_len, restLen);
                int un = WideCharToMultiByte(CP_UTF8, 0, wout, (int)totalW, outBuf, (int)(outCap - 1), NULL, NULL);
                if (un > 0) {
                    outBuf[un] = '\0';
                    *outLen = (size_t)un;
                    return 1;
                }
            }
        }
    }
    // Common dynamic suffixes (distance directions, PTS, GOLD)
    static const struct { const char* en; const char* th; } kSuffixes[] = {
        { " BLOCKS NORTHWEST", " \xE0\xB8\x9A\xE0\xB8\xA5\xE0\xB9\x87\xE0\xB8\xAD\xE0\xB8\x81 \xE0\xB8\x95\xE0\xB8\xB0\xE0\xB8\xA7\xE0\xB8\xB1\xE0\xB8\x99\xE0\xB8\x95\xE0\xB8\x81\xE0\xB9\x80\xE0\xB8\x89\xE0\xB8\xB5\xE0\xB8\xA2\xE0\xB8\x87\xE0\xB9\x80\xE0\xB8\xAB\xE0\xB8\x99\xE0\xB8\xB7\xE0\xB8\xAD" },
        { " BLOCKS NORTHEAST", " \xE0\xB8\x9A\xE0\xB8\xA5\xE0\xB9\x87\xE0\xB8\xAD\xE0\xB8\x81 \xE0\xB8\x95\xE0\xB8\xB0\xE0\xB8\xA7\xE0\xB8\xB1\xE0\xB8\x99\xE0\xB8\xAD\xE0\xB8\xAD\xE0\xB8\x81\xE0\xB9\x80\xE0\xB8\x89\xE0\xB8\xB5\xE0\xB8\xA2\xE0\xB8\x87\xE0\xB9\x80\xE0\xB8\xAB\xE0\xB8\x99\xE0\xB8\xB7\xE0\xB8\xAD" },
        { " BLOCKS SOUTHWEST", " \xE0\xB8\x9A\xE0\xB8\xA5\xE0\xB9\x87\xE0\xB8\xAD\xE0\xB8\x81 \xE0\xB8\x95\xE0\xB8\xB0\xE0\xB8\xA7\xE0\xB8\xB1\xE0\xB8\x99\xE0\xB8\x95\xE0\xB8\x81\xE0\xB9\x80\xE0\xB8\x89\xE0\xB8\xB5\xE0\xB8\xA2\xE0\xB8\x87\xE0\xB9\x83\xE0\xB8\x95\xE0\xB9\x89" },
        { " BLOCKS SOUTHEAST", " \xE0\xB8\x9A\xE0\xB8\xA5\xE0\xB9\x87\xE0\xB8\xAD\xE0\xB8\x81 \xE0\xB8\x95\xE0\xB8\xB0\xE0\xB8\xA7\xE0\xB8\xB1\xE0\xB8\x99\xE0\xB8\xAD\xE0\xB8\xAD\xE0\xB8\x81\xE0\xB9\x80\xE0\xB8\x89\xE0\xB8\xB5\xE0\xB8\xA2\xE0\xB8\x87\xE0\xB9\x83\xE0\xB8\x95\xE0\xB9\x89" },
        { " BLOCKS NORTH",     " \xE0\xB8\x9A\xE0\xB8\xA5\xE0\xB9\x87\xE0\xB8\xAD\xE0\xB8\x81 \xE0\xB9\x80\xE0\xB8\xAB\xE0\xB8\x99\xE0\xB8\xB7\xE0\xB8\xAD" },
        { " BLOCKS SOUTH",     " \xE0\xB8\x9A\xE0\xB8\xA5\xE0\xB9\x87\xE0\xB8\xAD\xE0\xB8\x81 \xE0\xB9\x83\xE0\xB8\x95\xE0\xB9\x89" },
        { " BLOCKS WEST",      " \xE0\xB8\x9A\xE0\xB8\xA5\xE0\xB9\x87\xE0\xB8\xAD\xE0\xB8\x81 \xE0\xB8\x95\xE0\xB8\xB0\xE0\xB8\xA7\xE0\xB8\xB1\xE0\xB8\x99\xE0\xB8\x95\xE0\xB8\x81" },
        { " BLOCKS EAST",      " \xE0\xB8\x9A\xE0\xB8\xA5\xE0\xB9\x87\xE0\xB8\xAD\xE0\xB8\x81 \xE0\xB8\x95\xE0\xB8\xB0\xE0\xB8\xA7\xE0\xB8\xB1\xE0\xB8\x99\xE0\xB8\xAD\xE0\xB8\xAD\xE0\xB8\x81" },
        { " PTS",              " \xE0\xB9\x81\xE0\xB8\x95\xE0\xB9\x89\xE0\xB8\xA1" },
        { " GOLD",             " \xE0\xB8\x97\xE0\xB8\xAD\xE0\xB8\x87" },
        // Retouch Race Trait suffixes (Character Creation screen — all 10 races!)
        { " ARMOR AND RESISTANCE BY DAY", " \xE0\xB9\x80\xE0\xB8\x81\xE0\xB8\xA3\xE0\xB8\xB2\xE0\xB8\xB0\xE0\xB9\x81\xE0\xB8\xA5\xE0\xB8\xB0\xE0\xB8\x95\xE0\xB9\x89\xE0\xB8\xB2\xE0\xB8\x99\xE0\xB8\x97\xE0\xB8\xB2\xE0\xB8\x99\xE0\xB8\x81\xE0\xB8\xA5\xE0\xB8\xB2\xE0\xB8\x87\xE0\xB8\xA7\xE0\xB8\xB1\xE0\xB8\x99" },
        { " HEALTH REGENERATION BY DAY",  " \xE0\xB8\x9F\xE0\xB8\xB7\xE0\xB9\x89\xE0\xB8\x99\xE0\xB8\x9F\xE0\xB8\xB9\xE0\xB9\x80\xE0\xB8\xA5\xE0\xB8\xB7\xE0\xB8\xAD\xE0\xB8\x94\xE0\xB8\x81\xE0\xB8\xA5\xE0\xB8\xB2\xE0\xB8\x87\xE0\xB8\xA7\xE0\xB8\xB1\xE0\xB8\x99" },
        { " HEALTH REGENERATION",         " \xE0\xB8\x9F\xE0\xB8\xB7\xE0\xB9\x89\xE0\xB8\x99\xE0\xB8\x9F\xE0\xB8\xB9\xE0\xB9\x80\xE0\xB8\xA5\xE0\xB8\xB7\xE0\xB8\xAD\xE0\xB8\x94" },
        { " LESS STAMINA USE",            " \xE0\xB8\xA5\xE0\xB8\x94\xE0\xB8\x81\xE0\xB8\xB2\xE0\xB8\xA3\xE0\xB9\x83\xE0\xB8\x8A\xE0\xB9\x89\xE0\xB8\x9E\xE0\xB8\xA5\xE0\xB8\xB1\xE0\xB8\x87\xE0\xB8\x81\xE0\xB8\xB2\xE0\xB8\xA2" },
        { " MORE STAMINA USE",            " \xE0\xB9\x83\xE0\xB8\x8A\xE0\xB9\x89\xE0\xB8\x9E\xE0\xB8\xA5\xE0\xB8\xB1\xE0\xB8\x87\xE0\xB8\x81\xE0\xB8\xB2\xE0\xB8\xA2\xE0\xB8\xA1\xE0\xB8\xB2\xE0\xB8\x81\xE0\xB8\x82\xE0\xB8\xB6\xE0\xB9\x89\xE0\xB8\x99" },
        { " LESS FALL DAMAGE",            " \xE0\xB8\xA5\xE0\xB8\x94\xE0\xB8\x84\xE0\xB8\xA7\xE0\xB8\xB2\xE0\xB8\xA1\xE0\xB9\x80\xE0\xB8\xAA\xE0\xB8\xB5\xE0\xB8\xA2\xE0\xB8\xAB\xE0\xB8\xB2\xE0\xB8\xA2\xE0\xB8\x81\xE0\xB8\xB2\xE0\xB8\xA3\xE0\xB8\x95\xE0\xB8\x81" },
        { " MORE FALL DAMAGE",            " \xE0\xB8\x84\xE0\xB8\xA7\xE0\xB8\xB2\xE0\xB8\xA1\xE0\xB9\x80\xE0\xB8\xAA\xE0\xB8\xB5\xE0\xB8\xA2\xE0\xB8\xAB\xE0\xB8\xB2\xE0\xB8\xA2\xE0\xB8\x81\xE0\xB8\xB2\xE0\xB8\xA3\xE0\xB8\x95\xE0\xB8\x81\xE0\xB8\xA1\xE0\xB8\xB2\xE0\xB8\x81\xE0\xB8\x82\xE0\xB8\xB6\xE0\xB9\x89\xE0\xB8\x99" },
        { " DAMAGE AT NIGHT",             " \xE0\xB8\x84\xE0\xB8\xA7\xE0\xB8\xB2\xE0\xB8\xA1\xE0\xB9\x80\xE0\xB8\xAA\xE0\xB8\xB5\xE0\xB8\xA2\xE0\xB8\xAB\xE0\xB8\xB2\xE0\xB8\xA2\xE0\xB8\x81\xE0\xB8\xA5\xE0\xB8\xB2\xE0\xB8\x87\xE0\xB8\x84\xE0\xB8\xB7\xE0\xB8\x99" },
        { " XP FROM KILLS",               " XP \xE0\xB8\x88\xE0\xB8\xB2\xE0\xB8\x81\xE0\xB8\x81\xE0\xB8\xB2\xE0\xB8\xA3\xE0\xB8\x86\xE0\xB9\x88\xE0\xB8\xB2" },
        { " CRITICAL CHANCE",             " \xE0\xB9\x82\xE0\xB8\xAD\xE0\xB8\x81\xE0\xB8\xB2\xE0\xB8\xAA\xE0\xB8\x84\xE0\xB8\xA3\xE0\xB8\xB4\xE0\xB8\x95\xE0\xB8\xB4\xE0\xB8\x84\xE0\xB8\xAD\xE0\xB8\xA5" },
        { " SWIMMING SPEED",              " \xE0\xB8\x84\xE0\xB8\xA7\xE0\xB8\xB2\xE0\xB8\xA1\xE0\xB9\x80\xE0\xB8\xA3\xE0\xB9\x87\xE0\xB8\xA7\xE0\xB8\xA7\xE0\xB9\x88\xE0\xB8\xB2\xE0\xB8\xA2\xE0\xB8\x99\xE0\xB9\x89\xE0\xB8\xB3" },
        { " OF YOUR HEALTH",              " \xE0\xB8\x82\xE0\xB8\xAD\xE0\xB8\x87\xE0\xB8\x9E\xE0\xB8\xA5\xE0\xB8\xB1\xE0\xB8\x87\xE0\xB8\x8A\xE0\xB8\xB5\xE0\xB8\xA7\xE0\xB8\xB4\xE0\xB8\x95" },
        { " ATTACK POWER",                " \xE0\xB8\x9E\xE0\xB8\xA5\xE0\xB8\xB1\xE0\xB8\x87\xE0\xB9\x82\xE0\xB8\x88\xE0\xB8\xA1\xE0\xB8\x95\xE0\xB8\xB5" },
        { " ATTACK SPEED",                " \xE0\xB8\x84\xE0\xB8\xA7\xE0\xB8\xB2\xE0\xB8\xA1\xE0\xB9\x80\xE0\xB8\xA3\xE0\xB9\x87\xE0\xB8\xA7\xE0\xB9\x82\xE0\xB8\x88\xE0\xB8\xA1\xE0\xB8\x95\xE0\xB8\xB5" },
        { " SPELL POWER",                 " \xE0\xB8\x9E\xE0\xB8\xA5\xE0\xB8\xB1\xE0\xB8\x87\xE0\xB9\x80\xE0\xB8\xA7\xE0\xB8\x97" },
        { " RESISTANCE",                  " \xE0\xB8\x95\xE0\xB9\x89\xE0\xB8\xB2\xE0\xB8\x99\xE0\xB8\x97\xE0\xB8\xB2\xE0\xB8\x99" },
        { " IN WATER",                    " \xE0\xB9\x83\xE0\xB8\x99\xE0\xB8\x99\xE0\xB9\x89\xE0\xB8\xB3" },
        { " ARMOR",                       " \xE0\xB9\x80\xE0\xB8\x81\xE0\xB8\xA3\xE0\xB8\xB2\xE0\xB8\xB0" },
    };
    for (size_t k = 0; k < sizeof(kSuffixes) / sizeof(kSuffixes[0]); k++) {
        size_t sl = strlen(kSuffixes[k].en);
        if (len > sl && memcmp(s + (len - sl), kSuffixes[k].en, sl) == 0) {
            size_t head = len - sl;
            size_t tl = strlen(kSuffixes[k].th);
            if (head + tl < outCap) {
                memcpy(outBuf, s, head);
                memcpy(outBuf + head, kSuffixes[k].th, tl);
                outBuf[head + tl] = '\0';
                *outLen = head + tl;
                return 1;
            }
        }
    }
    LogUntranslatedUtf8(s, len);
    return 0;
}

static int TranslateUtf8Str(const MsvcStr* in, char* outBuf, size_t outCap, size_t* outLen) {
    if (!in || in->size == 0 || in->size > 256) return 0;
    const char* s = (in->res >= 16) ? in->u.ptr : in->u.buf;
    return TranslateRawUtf8(s, in->size, outBuf, outCap, outLen);
}

static void HookImGuiTextEx(const char* text, const char* text_end, int flags) {
    if (text) {
        size_t len = text_end ? (size_t)(text_end - text) : strlen(text);
        char utf8[1024];
        size_t outLen = 0;
        if (TranslateRawUtf8(text, len, utf8, sizeof(utf8), &outLen)) {
            g_origImGuiTextEx(utf8, utf8 + outLen, flags);
            return;
        }
    }
    g_origImGuiTextEx(text, text_end, flags);
}

static void HookRetouchCenteredText(void* dl, void* font, uint64_t pos, uint32_t col, MsvcStr* text) {
    char utf8[1024];
    size_t outLen = 0;
    if (TranslateUtf8Str(text, utf8, sizeof(utf8), &outLen)) {
        MsvcStr tmp;
        tmp.u.ptr = utf8;
        tmp.size = outLen;
        tmp.res = (outLen < 32) ? 32 : outLen;
        g_origRetouchCentered(dl, font, pos, col, &tmp);
        return;
    }
    g_origRetouchCentered(dl, font, pos, col, text);
}

static void HookRetouchOutlinedText(void* dl, void* font, uint64_t pos, uint32_t col, uint32_t borderCol, MsvcStr* text) {
    char utf8[1024];
    size_t outLen = 0;
    if (TranslateUtf8Str(text, utf8, sizeof(utf8), &outLen)) {
        MsvcStr tmp;
        tmp.u.ptr = utf8;
        tmp.size = outLen;
        tmp.res = (outLen < 32) ? 32 : outLen;
        g_origRetouchOutlined(dl, font, pos, col, borderCol, &tmp);
        return;
    }
    g_origRetouchOutlined(dl, font, pos, col, borderCol, text);
}

static void InstallSimpleHook(uint8_t* target, void* detour, uint8_t** outTramp, void** outOrig, const char* name) {
    size_t stolen = DecodeSafePrologueLen(target, 14);
    if (stolen < 14) {
        char hex[96]; int pos = 0;
        for (int i = 0; i < 20 && pos < 90; i++) pos += snprintf(hex + pos, sizeof(hex) - pos, "%02X ", target[i]);
        LogLine("[HOOK] SKIP %s (stolen=%zu < 14). Prologue=[%s]", name, stolen, hex);
        return;
    }
    uint8_t* tramp = (uint8_t*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return;
    memcpy(tramp, target, stolen);
    WriteAbsJmp14(tramp + stolen, target + stolen);
    *outTramp = tramp;
    *outOrig = (void*)tramp;

    DWORD oldProt = 0;
    VirtualProtect(target, stolen, PAGE_EXECUTE_READWRITE, &oldProt);
    WriteAbsJmp14(target, detour);
    for (size_t i = 14; i < stolen; i++) target[i] = 0x90;
    VirtualProtect(target, stolen, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), target, stolen);
    FlushInstructionCache(GetCurrentProcess(), tramp, stolen + 14);
    LogLine("[HOOK] Installed %s (stolen=%zu bytes)!", name, stolen);
}

static size_t ModuleImageSize(const uint8_t* base) {
    if (!base) return 0;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt->OptionalHeader.SizeOfImage;
}


// Retouch 1.1 uses a C string for centered labels and a UTF-8 span for outlines.
static void (*center11)(void*,void*,uint64_t,uint32_t,const char*);
static void (*outline11)(void*,void*,uint64_t,uint32_t,uint32_t,const char*,const char*);
// Retouch 1.1 places short names at x=68 and longer names at other offsets.
static int HudPlayer(uint64_t *pos,const char *str,size_t len,char *buf,size_t cap,size_t *size){
    float xy[2];
    memcpy(xy,pos,sizeof xy);
    if(!(xy[0]>=48 && xy[0]<128 && xy[1]>=17 && xy[1]<=19) || !len || len>64)return 0;
    xy[0]=128.0f;
    memcpy(pos,xy,sizeof xy);
    wchar_t w[257];
    int k=MultiByteToWideChar(CP_UTF8,0,str,(int)len,w,256);
    const wchar_t *name=k?DisplayName(w,k,1):NULL;
    int bytes=name?WideCharToMultiByte(CP_UTF8,0,name,k,buf,(int)cap-1,NULL,NULL):0;
    if(bytes>0){buf[bytes]=0;*size=bytes;}
    return 1;
}
static void Center11(void *dl,void *font,uint64_t pos,uint32_t color,const char *str) {
    char buf[2048]; size_t n=0;
    if(str){
        size_t len=strlen(str);
        if(!HudPlayer(&pos,str,len,buf,sizeof buf,&n))
            TranslateRawUtf8(str,len,buf,sizeof buf,&n);
        if(n)str=buf;
    }
    center11(dl,font,pos,color,str);
}
static void Outline11(void *dl,void *font,uint64_t pos,uint32_t color,uint32_t edge,const char *str,const char *end) {
    char buf[2048]; size_t n=0;
    if(str && end && (uintptr_t)end>(uintptr_t)str){
        size_t len=(uintptr_t)end-(uintptr_t)str;
        if(!HudPlayer(&pos,str,len,buf,sizeof buf,&n))
            TranslateRawUtf8(str,len,buf,sizeof buf,&n);
        if(n){str=buf;end=buf+n;}
    }
    outline11(dl,font,pos,color,edge,str,end);
}
static int Retouch11(uint8_t *base,size_t size) {
    if (!base || size!=0x703000) return 0;
    const IMAGE_NT_HEADERS *nt=(const IMAGE_NT_HEADERS*)(base+((IMAGE_DOS_HEADER*)base)->e_lfanew);
    return nt->FileHeader.TimeDateStamp==0x6b35852b &&
        !memcmp(base+0x78f90,"\x41\x57\x41\x56\x41\x55\x41\x54\x56\x57\x55\x53\x48\x81\xec\x98\x00\x00\x00\x44\x0f\x29\x8c\x24",24) &&
        !memcmp(base+0x76a50,"\x41\x57\x41\x56\x41\x55\x41\x54\x56\x57\x55\x53\xb8\x68\x14\x00\x00\xe8\x4a\x03\x17\x00\x48\x29",24) &&
        !memcmp(base+0x1d9a70,"\x41\x57\x41\x56\x41\x55\x41\x54\x56\x57\x55\x53\x48\x81\xec\xa8\x00\x00\x00\x44\x0f\x29\x94\x24",24) &&
        !memcmp(base+0x19b450,"\x41\x56\x56\x57\x53\x48\x81\xec\xd8\x00\x00\x00\x0f\x29\xb4\x24\xc0\x00\x00\x00\x0f\x28\xf3\x44",24);
}

static void InstallRetouchTextHooks(int modern) {
    uint8_t* fip = (uint8_t*)GetModuleHandleA("CubeWorldRetouch.fip");
    size_t imgSize = ModuleImageSize(fip);
    if (modern) {
        InstallSimpleHook(fip+0x78f90,Center11,&g_centeredTrampoline,(void**)&center11,"Retouch 1.1 centered");
        InstallSimpleHook(fip+0x76a50,Outline11,&g_outlinedTrampoline,(void**)&outline11,"Retouch 1.1 outlined");
        InstallSimpleHook(fip+0x1d9a70,HookImGuiTextEx,&g_textExTrampoline,(void**)&g_origImGuiTextEx,"Retouch 1.1 TextEx");
        return;
    }
    if (!fip || imgSize!=0x215000) return;
    InstallSimpleHook(fip + 0x52280,  (void*)HookRetouchCenteredText, &g_centeredTrampoline, (void**)&g_origRetouchCentered, "Retouch DrawCenteredText (0x52280)");
    InstallSimpleHook(fip + 0x52F60,  (void*)HookRetouchOutlinedText, &g_outlinedTrampoline, (void**)&g_origRetouchOutlined, "Retouch DrawOutlinedText (0x52F60)");
    InstallSimpleHook(fip + 0x136D90, (void*)HookImGuiTextEx,         &g_textExTrampoline,   (void**)&g_origImGuiTextEx,     "Retouch ImGui::TextEx (0x136D90)");
}

static void InstallRetouchImGuiFontHook(int modern) {
    uint8_t* fip = (uint8_t*)GetModuleHandleA("CubeWorldRetouch.fip");
    size_t imgSize = ModuleImageSize(fip);
    if (!fip || (!modern && imgSize!=0x215000)) return;

    // Load Mods\ThaiMod\font.ttf once into static memory (Retouch sets FontDataOwnedByAtlas=false)
    FILE* f = _wfopen(g_fontPath, L"rb");
    if (!f) {
        LogLine("[RETOUCH-FONT] Could not open Mods\\ThaiMod\\font.ttf");
        return;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 16 * 1024 * 1024) {
        fclose(f);
        LogLine("[RETOUCH-FONT] Invalid font file size: %ld", sz);
        return;
    }
    g_imguiThaiFontBuf = (uint8_t*)malloc((size_t)sz);
    if (!g_imguiThaiFontBuf || (long)fread(g_imguiThaiFontBuf, 1, (size_t)sz, f) != sz) {
        fclose(f);
        LogLine("[RETOUCH-FONT] Failed reading font file.");
        return;
    }
    fclose(f);
    g_imguiThaiFontSize = (int)sz;

    // Use the verified build-specific font entry point.
    uint8_t* target = fip + (modern ? 0x19b450 : 0xF8980);
    size_t stolen = DecodeSafePrologueLen(target, 14);
    if (stolen < 14) {
        char hex[96]; int pos = 0;
        for (int i = 0; i < 20 && pos < 90; i++) pos += snprintf(hex + pos, sizeof(hex) - pos, "%02X ", target[i]);
        LogLine("[RETOUCH-FONT] SKIP hook (stolen=%zu < 14). Prologue=[%s]", stolen, hex);
        return;
    }

    g_fontTrampoline = (uint8_t*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_fontTrampoline) return;
    memcpy(g_fontTrampoline, target, stolen);
    WriteAbsJmp14(g_fontTrampoline + stolen, target + stolen);
    g_origAddFontMem = (AddFontFromMemoryTTFFn)g_fontTrampoline;

    DWORD oldProt = 0;
    VirtualProtect(target, stolen, PAGE_EXECUTE_READWRITE, &oldProt);
    WriteAbsJmp14(target, (void*)HookAddFontFromMemoryTTF);
    for (size_t i = 14; i < stolen; i++) target[i] = 0x90;
    VirtualProtect(target, stolen, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), target, stolen);
    FlushInstructionCache(GetCurrentProcess(), g_fontTrampoline, stolen + 14);
    LogLine("[RETOUCH-FONT] Hooked AddFontFromMemoryTTF (stolen=%zu bytes, font=%d bytes)!",
            stolen, g_imguiThaiFontSize);
}

// Handle complete system lines before the game wraps them into individual words.
// The Retouch log uses UTF-8, but the game's %hs notification can widen
// each byte separately. Decode only a quest title, never arbitrary chat.
static void FixQuestName(wchar_t *name){
    if(!wcschr(name,0xe0) && !wcschr(name,0xc3) && !wcschr(name,0x0e40))return;
    const UINT pages[]={28591,1252,874};
    for(unsigned i=0;i<3;i++){
        BOOL lost=FALSE;char raw[1024];wchar_t decoded[257];
        int n=WideCharToMultiByte(pages[i],WC_NO_BEST_FIT_CHARS,name,-1,raw,sizeof raw,NULL,&lost);
        if(!n || lost || !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,raw,n,decoded,257))continue;
        for(wchar_t *p=decoded;*p;p++)if(*p>=0xe01 && *p<=0xe5b){wcscpy(name,decoded);return;}
    }
}
static int RewardThai(wchar_t *line,wchar_t *out){
    const wchar_t *complete=L"เควสสำเร็จ: ";
    wchar_t *name=line,*tail=NULL;
    int done=0;
    if(!wcsncmp(line,complete,wcslen(complete))){name+=wcslen(complete);done=1;}
    else if(!wcsncmp(line,L"QUEST COMPLETE: ",16)){name+=16;done=1;}
    if(done){
        tail=wcsstr(name,L". +");
        if(!tail||!wcsstr(tail,L" XP"))return 0;
    }else{
        tail=wcsrchr(name,L':');
        if(!tail||tail[1]!=L' '||!wcschr(tail,L'/'))return 0;
        wchar_t *finish;wcstoul(tail+2,&finish,10);
        if(*finish!=L'/'||!finish[1])return 0;
        wcstoul(finish+1,&finish,10);if(*finish)return 0;
    }
    wchar_t end[257];wcscpy(end,tail+(done?1:0));*tail=0;
    wchar_t *gold=wcsstr(end,L" gold");if(gold&&!gold[5])wcscpy(gold,L" ทอง");
    wchar_t original[257];wcscpy(original,name);
    FixQuestName(name);
    int isHuntColon = (_wcsnicmp(name,L"Hunt: ",6) == 0);
    if(isHuntColon||!_wcsnicmp(name,L"Hunt ",5)){
        wchar_t *target=name+(isHuntColon?6:5);
        while(*target==L' ')target++;
        if(*target){
            FixQuestName(target);
            if(wcschr(target,0xfffd)||wcschr(target,0xe0))target=L"เป้าหมาย";
            return swprintf(out,509,L"%lsล่า%ls%ls",done?complete:L"",target,end);
        }
    }
    static const struct {const wchar_t *en,*th; int prefix;} titles[]={
        {L"Champions: bosses",L"ปราบบอส",0},{L"Dungeon crawl",L"ตะลุยดันเจี้ยน",0},
        {L"Daily: ",L"ภารกิจประจำวัน: ",1},{L"Elite: level ",L"ศัตรูชั้นยอด: เลเวล ",1},
        {L"Night hunt",L"ล่ากลางคืน",0},{L"Gather materials",L"เก็บวัตถุดิบ",0},
        {L"Fortune: earn gold",L"สะสมทอง",0},{L"Dungeon: ",L"ดันเจี้ยน: ",1}
    };
    for(size_t i=0;i<sizeof titles/sizeof titles[0];i++){
        size_t length=wcslen(titles[i].en);
        if(!_wcsnicmp(name,titles[i].en,length) && (titles[i].prefix||!name[length]))
            return swprintf(out,509,L"%ls%ls%ls%ls",done?complete:L"",titles[i].th,name+length,end);
    }
    if(!done && wcscmp(original,name))return swprintf(out,509,L"%ls%ls",name,end);
    return done?swprintf(out,509,L"%ls%ls%ls",complete,name,end):0;
}

static int NotificationThai(const wchar_t *s, size_t len, wchar_t out[512]) {
    if(!s || !len || len>256)return 0;
    size_t n=len;
    while(n && (s[n-1]==L'\n'||s[n-1]==L'\r'))--n;
    if(!n || len-n>2)return 0;
    wchar_t line[257];wmemcpy(line,s,n);line[n]=0;
    if(PlayerLabel(line,n))return 0;
    int count=0;
    wchar_t title[257];wcscpy(title,line);
    int reward=RewardThai(title,out);
    if(!reward && n==len) reward=FormatThai(line,out);
    if(reward>0){wmemcpy(out+reward,s+n,len-n);out[reward+len-n]=0;return reward+(int)(len-n);}
    // Retouch appends the requirement to the pickup message after a newline.
    const wchar_t *req=wcsstr(line,L"Requires level ");
    if(req && (req==line || req[-1]==L'\n') && req[15]>=L'0' && req[15]<=L'9'){
        size_t before=(size_t)(req-line);
        wmemcpy(out,line,before);
        int written=swprintf(out+before,512-before,L"ต้องการเลเวล %ls",req+15);
        if(written<0)return 0;
        size_t used=before+written;
        wmemcpy(out+used,s+n,len-n);out[used+len-n]=0;
        return (int)(used+len-n);
    }
    const DynEntry *ex=FindExact(line,n);
    if(ex && ex->th_len<509){
        count=(int)ex->th_len;wmemcpy(out,ex->th,count);
    }else if(!wcsncmp(line,L"You have ",9) && line[9]>=L'0' && line[9]<=L'9'){
        wchar_t *end;
        wcstoul(line+9,&end,10);
        if(!wcscmp(end,L" skill points to spend. Type /skills or press the skills key.")||
           !wcscmp(end,L" skill point to spend. Type /skills or press the skills key.")){
            *end=0;
            count=swprintf(out,509,L"คุณมีแต้มสกิล %ls แต้ม พิมพ์ /skills หรือกดปุ่มสกิลเพื่อใช้แต้ม",line+9);
        }
    }else{
        for(size_t i=0;i<g_prefixCount;i++){
            const DynEntry *pf=&g_prefixEntries[i];
            if(n>pf->en_len && !wcsncmp(line,pf->en,pf->en_len)){
                size_t tail=n-pf->en_len;
                if(pf->th_len+tail>=509)return 0;
                wmemcpy(out,pf->th,pf->th_len);
                wmemcpy(out+pf->th_len,line+pf->en_len,tail);
                count=(int)(pf->th_len+tail);
                break;
            }
        }
    }
    if(count<=0||count>=509)return 0;
    wmemcpy(out+count,s+n,len-n);
    count+=(int)(len-n);out[count]=0;return count;
}

static void HookChatPrint(void* self, MsvcWStr* message, void* color) {
    if(message && message->size && message->size<=256){
        const wchar_t *s=message->res>=8?message->u.ptr:message->u.buf;
        wchar_t buf[512];
        int size=NotificationThai(s,message->size,buf);
        if(size>0){
            MsvcWStr tmp={0};tmp.u.ptr=buf;tmp.size=size;tmp.res=511;
            g_origChatPrint(self,&tmp,color);
            return;
        }
    }
    g_origChatPrint(self,message,color);
}

// Localize the game's own Retouch notification formats at load time.
// Only replace complete, NUL-terminated strings. Keep argument order and newline.
static const struct {const wchar_t *from,*to;} notices[]={
    {L"QUEST COMPLETE: %hs. +%lld XP, +%d gold\n",L"เควสสำเร็จ: %hs. +%lld XP, +%d ทอง\n"},
    {L"Every quest in %hs is done! Bonus: +%lld XP, +%d gold\n",L"ครบทุกเควสใน %hs! โบนัส +%lld XP, +%d ทอง\n"},
    {L"You need level %d to equip that. You are level %d.\n",L"ต้องมีเลเวล %d จึงจะสวมใส่ได้ ตอนนี้คุณเลเวล %d\n"},
    {L"\nRequires level %d",L"\nต้องการเลเวล %d"},
    {L"LEVEL UP! You are now level %d.\n",L"เลเวลอัป! ตอนนี้คุณเลเวล %d\n"},
    {L"You have %d skill point%ls to spend. Type /skills or press the skills key.\n",L"คุณมีแต้มสกิล %d แต้ม%.0ls พิมพ์ /skills หรือกดปุ่มสกิลเพื่อใช้แต้ม\n"},
    {L"No enemy in reach.\n",L"ไม่มีศัตรูในระยะ\n"},
    {L"The moon calls, and you answer. You are a werewolf.\n",L"จันทร์เรียกหา คุณกลายเป็นมนุษย์หมาป่าแล้ว\n"},
    {L"No ally in reach to aim it at.\n",L"ไม่มีพันธมิตรในระยะ\n"},
    {L"Night falls. Your vampire strength awakens.\n",L"ราตรีมาเยือน พลังแวมไพร์ตื่นขึ้น\n"},
    {L"The moon rises. Your werewolf strength awakens.\n",L"จันทร์ขึ้นแล้ว พลังมนุษย์หมาป่าตื่นขึ้น\n"},
    {L"Dawn breaks. Your strength sleeps until nightfall.\n",L"รุ่งเช้าแล้ว พลังของคุณจะพักจนถึงพลบค่ำ\n"},
    {L"Nothing in reach for the hook.\n",L"ไม่มีเป้าหมายในระยะตะขอ\n"},
    {L"Too close for the hook.\n",L"ใกล้เกินกว่าจะใช้ตะขอ\n"},
    {L"You fell into the depths.\n",L"คุณตกลงไปในห้วงลึก\n"},
    {L"Quest tracker shown.\n",L"แสดงตัวติดตามเควส\n"}
};
static int LocalizeNotices(wchar_t *data,size_t units){
    int hits=0;
    for(size_t n=0;n<sizeof notices/sizeof notices[0];n++){
        const wchar_t *en=notices[n].from,*th=notices[n].to;
        size_t old=wcslen(en)+1,len=wcslen(th)+1;
        if(len>old)continue;
        for(size_t k=0;k+old<=units;k++){
            if(data[k]!=*en || memcmp(data+k,en,old*sizeof *en))continue;
            DWORD prev,unused;
            if(!VirtualProtect(data+k,len*sizeof *th,PAGE_READWRITE,&prev))continue;
            memcpy(data+k,th,len*sizeof *th);
            VirtualProtect(data+k,len*sizeof *th,prev,&unused);
            hits++;break;
        }
    }
    return hits;
}
static void LoadRetouchNotices(void){
    BYTE *base=(BYTE*)GetModuleHandleW(L"CubeWorldRetouch.fip");
    if(!base)return;
    IMAGE_NT_HEADERS *nt=(IMAGE_NT_HEADERS*)(base+((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec=IMAGE_FIRST_SECTION(nt);
    for(int i=0;i<nt->FileHeader.NumberOfSections;i++,sec++){
        if(memcmp(sec->Name,".rdata\0",7))continue;
        int count=LocalizeNotices((wchar_t*)(base+sec->VirtualAddress),sec->Misc.VirtualSize/sizeof(wchar_t));
        LogLine("[CHAT] Retouch Thai notification templates: %d/%zu",count,sizeof notices/sizeof notices[0]);
        break;
    }
}

static void InstallChatPrintHook(void) {
    // Only the verified CWSDK 1.0.0-1 ChatWidget::PrintMessage entry.
    static const unsigned char expected[17]={0x48,0x83,0xec,0x28,0xf3,0x41,0x0f,0x10,0x00,0xf3,0x0f,0x10,0x15,0xb7,0x28,0x1c,0x00};
    uint8_t *entry=g_base+0x26BF10;
    if(memcmp(entry,expected,sizeof expected)){LogLine("[CHAT] Unsupported game build, skipped");return;}
    uint8_t *copy=AllocNearBase(g_base,64,PAGE_READWRITE);
    if(!copy){LogLine("[CHAT] Allocation failed");return;}
    // The last instruction loads a constant relative to the original next instruction.
    int32_t displacement;memcpy(&displacement,entry+13,4);
    intptr_t adjusted=(intptr_t)entry+displacement-(intptr_t)copy;
    DWORD old,ignored;
    if(adjusted<INT32_MIN||adjusted>INT32_MAX)goto fail;
    displacement=(int32_t)adjusted;
    memcpy(copy,entry,17);memcpy(copy+13,&displacement,4);
    WriteAbsJmp14(copy+17,entry+17);
    if(!VirtualProtect(copy,64,PAGE_EXECUTE_READ,&old))goto fail;
    FlushInstructionCache(GetCurrentProcess(),copy,31);
    if(!VirtualProtect(entry,17,PAGE_EXECUTE_READWRITE,&old))goto fail;
    g_chatTrampoline=copy;g_origChatPrint=(ChatPrintFn)copy;
    WriteAbsJmp14(entry,(void*)HookChatPrint);
    entry[14]=entry[15]=entry[16]=0x90;
    VirtualProtect(entry,17,old,&ignored);
    FlushInstructionCache(GetCurrentProcess(),entry,17);
    LogLine("[CHAT] Thai system notifications enabled");
    return;
fail:
    VirtualFree(copy,0,MEM_RELEASE);LogLine("[CHAT] Unable to enable notifications");
}

static void InstallDrawStringHook(void) {
    if (ModuleImageSize(g_base) < 0x269210 + 32) {
        LogLine("[DRAW] SKIP hook: image too small.");
        return;
    }
    uint8_t* target = g_base + 0x269210; // cube::BaseWidget::DrawString
    size_t stolen = DecodeSafePrologueLen(target, 14);
    if (stolen < 14) {
        char hex[96]; int pos = 0;
        for (int i = 0; i < 20 && pos < 90; i++) pos += snprintf(hex + pos, sizeof(hex) - pos, "%02X ", target[i]);
        LogLine("[DRAW] SKIP hook (stolen=%zu < 14). Prologue=[%s]", stolen, hex);
        return;
    }

    g_drawTrampoline = (uint8_t*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!g_drawTrampoline) {
        LogLine("[DRAW] VirtualAlloc trampoline failed.");
        return;
    }

    memcpy(g_drawTrampoline, target, stolen);
    WriteAbsJmp14(g_drawTrampoline + stolen, target + stolen);
    g_origDrawString = (DrawStringFn)g_drawTrampoline;

    DWORD oldProt = 0;
    VirtualProtect(target, stolen, PAGE_EXECUTE_READWRITE, &oldProt);
    WriteAbsJmp14(target, (void*)HookDrawString);
    for (size_t i = 14; i < stolen; i++) target[i] = 0x90;
    VirtualProtect(target, stolen, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), target, stolen);
    FlushInstructionCache(GetCurrentProcess(), g_drawTrampoline, stolen + 14);

    LogLine("[DRAW] Hooked BaseWidget::DrawString at 0x269210 (stolen=%zu bytes)!", stolen);
}

// ============================================================
// Static cubeworld.exe .rdata LEA Redirection (ui_th.txt)
// ============================================================
static UiEntry* LoadUiTable(size_t* outCount, uint8_t* pool, size_t poolSize) {
    FILE* f = _wfopen(g_uiPath, L"rb");
    if (!f) {
        LogLine("[UI] Could not open ui_th.txt");
        *outCount = 0;
        return NULL;
    }

    size_t cap = 512, cnt = 0;
    UiEntry* arr = (UiEntry*)calloc(cap, sizeof(UiEntry));
    if (!arr) { fclose(f); return NULL; }
    uint8_t* cursor = pool;
    uint8_t* end = pool + poolSize;

    char line[2048];
    int first = 1;
    while (ReadTranslationLine(f, line, sizeof line)) {
        char* p = line;
        if (first && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
        first = 0;
        size_t l = strlen(p);
        while (l > 0 && (p[l-1] == '\r' || p[l-1] == '\n')) p[--l] = '\0';
        if (l == 0 || p[0] == '#') continue;

        char* sep1 = strchr(p, '|');
        if (!sep1) continue;
        *sep1 = '\0';
        char* sep2 = strchr(sep1 + 1, '|');
        if (!sep2) continue;
        *sep2 = '\0';

        uint32_t rva = (uint32_t)strtoul(p, NULL, 0);
        if (rva == 0) continue;
        const char* origStr = sep1 + 1;
        const char* thaiStr = sep2 + 1;

        wchar_t* origW = Utf8ToWidePool(origStr, &cursor, end, NULL);
        wchar_t* thaiW = Utf8ToWidePool(thaiStr, &cursor, end, NULL);
        if (!origW || !thaiW) break;

        size_t imgSize = ModuleImageSize(g_base);
        size_t origLen = wcslen(origW);
        if (imgSize < (size_t)rva + (origLen + 1) * sizeof(wchar_t)) {
            LogLine("[UI] OOB SKIP RVA 0x%X", rva);
            continue;
        }
        const wchar_t* memStr = (const wchar_t*)(g_base + rva);
        if (wcsncmp(memStr, origW, origLen) != 0 || memStr[origLen] != L'\0') {
            LogLine("[UI] MISMATCH SKIP RVA 0x%X expected=\"%s\"", rva, origStr);
            continue;
        }

        if (cnt == cap) {
            UiEntry *next = realloc(arr, 2 * cap * sizeof *next);
            if (!next) { LogLine("[UI] Entry allocation failed"); break; }
            arr = next;
            cap *= 2;
        }
        arr[cnt].rva = rva;
        arr[cnt].orig_check = origW;
        arr[cnt].thai_ptr = thaiW;
        arr[cnt].thai_len = wcslen(thaiW);
        arr[cnt].hits = 0;
        cnt++;
    }
    fclose(f);
    *outCount = cnt;
    return arr;
}

static int CompareUiEntry(const void* a, const void* b) {
    uint32_t ra = ((const UiEntry*)a)->rva;
    uint32_t rb = ((const UiEntry*)b)->rva;
    return (ra < rb) ? -1 : (ra > rb) ? 1 : 0;
}

static UiEntry* FindByRva(UiEntry* arr, size_t cnt, uint32_t rva) {
    size_t lo = 0, hi = cnt;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (arr[mid].rva == rva) return &arr[mid];
        if (arr[mid].rva < rva) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

static void TranslateInventoryWarning(void) {
    static const wchar_t original[] = L"You can't carry more of these items.\n";
    static const wchar_t translated[] = L"คุณเก็บไอเทมประเภทนี้เพิ่มไม่ได้แล้ว\n";
    _Static_assert(sizeof original == sizeof translated, "Preserve chat length");
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)g_base;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(g_base + dos->e_lfanew);
    const DWORD offset = 0x4362F0;
    DWORD previous, ignored;
    if (nt->OptionalHeader.SizeOfImage < offset + sizeof original ||
        memcmp(g_base + offset, original, sizeof original) != 0) {
        LogLine("[UI] Inventory warning skipped: unexpected text");
        return;
    }
    if (!VirtualProtect(g_base + offset, sizeof original, PAGE_READWRITE, &previous)) {
        LogLine("[UI] Inventory warning not writable");
        return;
    }
    memcpy(g_base + offset, translated, sizeof translated);
    VirtualProtect(g_base + offset, sizeof original, previous, &ignored);
    LogLine("[UI] Inventory warning translated");
}
static void ApplyUiRedirects(void) {
    size_t poolSize = 256 * 1024;
    uint8_t* pool = (uint8_t*)AllocNearBase(g_base, poolSize, PAGE_READWRITE);
    if (!pool) {
        LogLine("[UI] AllocNearBase failed!");
        return;
    }

    size_t count = 0;
    UiEntry* entries = LoadUiTable(&count, pool, poolSize);
    if (!entries || count == 0) return;
    qsort(entries, count, sizeof(UiEntry), CompareUiEntry);

    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)g_base;
    IMAGE_NT_HEADERS64* nt = (IMAGE_NT_HEADERS64*)(g_base + dos->e_lfanew);
    IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    uint8_t* textStart = NULL;
    size_t textSize = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (memcmp(sec[i].Name, ".text", 5) == 0) {
            textStart = g_base + sec[i].VirtualAddress;
            textSize = sec[i].Misc.VirtualSize;
            break;
        }
    }
    if (!textStart || textSize < 8) return;

    uint32_t minRva = entries[0].rva;
    uint32_t maxRva = entries[count - 1].rva;

    DWORD oldProt = 0;
    VirtualProtect(textStart, textSize, PAGE_EXECUTE_READWRITE, &oldProt);

    int totalPatched = 0, lenFixed = 0;
    for (size_t i = 0; i + 7 <= textSize; i++) {
        uint8_t rex = textStart[i];
        if (rex != 0x48 && rex != 0x4C) continue;
        if (textStart[i + 1] != 0x8D) continue;
        uint8_t modrm = textStart[i + 2];
        if ((modrm & 0xC7) != 0x05) continue;

        int32_t disp = *(int32_t*)(textStart + i + 3);
        uint8_t* nextIp = textStart + i + 7;
        intptr_t targetAddr = (intptr_t)nextIp + (intptr_t)disp;
        intptr_t targetRva = targetAddr - (intptr_t)g_base;
        if (targetRva < (intptr_t)minRva || targetRva > (intptr_t)maxRva) continue;

        UiEntry* e = FindByRva(entries, count, (uint32_t)targetRva);
        if (!e) continue;

        intptr_t newDisp = (intptr_t)e->thai_ptr - (intptr_t)nextIp;
        if (newDisp < (intptr_t)INT32_MIN || newDisp > (intptr_t)INT32_MAX) continue;
        *(int32_t*)(textStart + i + 3) = (int32_t)newDisp;

        // Patch hardcoded string length immediates right next to LEA:
        //   1) 41 B8/B9 imm32        -> mov r8d/r9d, origLen
        //   2) 49 C7 C0 imm32        -> mov r8, origLen
        //   3) 45 8D 40..47 disp8    -> lea r8d, [r8..r15 + origLen] (skip 0x44 SIB)  <-- fixes □ in "คุณได้รับ □ 1 X"!
        uint32_t origLen = (uint32_t)wcslen(e->orig_check);
        uint32_t thaiLen = (uint32_t)e->thai_len;
        if (origLen != thaiLen) {
            int patched = 0;
            size_t winStart = (i >= 24) ? i - 24 : 0;
            size_t winEnd   = (i + 32 <= textSize) ? i + 32 : textSize;
            // First priority: check 45 8D 4? disp8 right before LEA (i-4)
            if (i >= 4 && textStart[i - 4] == 0x45 && textStart[i - 3] == 0x8D) {
                uint8_t rm = textStart[i - 2];
                if (rm >= 0x40 && rm <= 0x47 && rm != 0x44 && textStart[i - 1] == (uint8_t)origLen && thaiLen <= 127) {
                    textStart[i - 1] = (uint8_t)thaiLen;
                    patched = 1;
                }
            }
            // Next: scan window for mov r8d/r9d, mov r8, or lea r8d [r8..r15+origLen]
            if (!patched) {
                for (size_t k = winStart; k + 4 <= winEnd; k++) {
                    if (k + 6 <= winEnd && textStart[k] == 0x41 && (textStart[k + 1] == 0xB8 || textStart[k + 1] == 0xB9)) {
                        if (*(uint32_t*)(textStart + k + 2) == origLen) {
                            *(uint32_t*)(textStart + k + 2) = thaiLen;
                            patched = 1;
                            break;
                        }
                    }
                    if (k + 7 <= winEnd && textStart[k] == 0x49 && textStart[k + 1] == 0xC7 && textStart[k + 2] == 0xC0) {
                        if (*(uint32_t*)(textStart + k + 3) == origLen) {
                            *(uint32_t*)(textStart + k + 3) = thaiLen;
                            patched = 1;
                            break;
                        }
                    }
                    if (textStart[k] == 0x45 && textStart[k + 1] == 0x8D) {
                        uint8_t rm = textStart[k + 2];
                        if (rm >= 0x40 && rm <= 0x47 && rm != 0x44 && textStart[k + 3] == (uint8_t)origLen && thaiLen <= 127) {
                            textStart[k + 3] = (uint8_t)thaiLen;
                            patched = 1;
                            break;
                        }
                    }
                }
            }
            if (patched) lenFixed++;
        }

        e->hits++;
        totalPatched++;
    }

    VirtualProtect(textStart, textSize, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), textStart, textSize);
    LogLine("[UI] Redirected %d LEA instructions (%zu entries), length-patched %d sites!", totalPatched, count, lenFixed);
    free(entries);
}

static void PatchCubeModLoaderStartMenu(void) {
    uint8_t* fip = (uint8_t*)GetModuleHandleA("CubeModLoader.fip");
    if (!fip) return; // Retouch uses BaseWidget::DrawString hook instead!

    uint8_t* pMods = fip + 0x4D35;
    if (pMods[0] == 0x48 && pMods[1] == 0xB8 && *(uint64_t*)(pMods + 2) == 0x00730064006F004DULL) {
        DWORD oldP = 0;
        VirtualProtect(pMods, 10, PAGE_EXECUTE_READWRITE, &oldP);
        *(uint64_t*)(pMods + 2) = 0x0E140E2D0E470E21ULL;
        VirtualProtect(pMods, 10, oldP, &oldP);
    }
    uint8_t* pExit = fip + 0x4D89;
    if (pExit[0] == 0x48 && pExit[1] == 0xB8 && *(uint64_t*)(pExit + 2) == 0x0074006900780045ULL) {
        DWORD oldP = 0;
        VirtualProtect(pExit, 10, PAGE_EXECUTE_READWRITE, &oldP);
        *(uint64_t*)(pExit + 2) = 0x00000E010E2D0E2DULL;
        VirtualProtect(pExit, 10, oldP, &oldP);
    }
    uint8_t* fipPool = (uint8_t*)AllocNearBase(fip, 0x1000, PAGE_READWRITE);
    if (fipPool) {
        static const wchar_t thStart[] = { 0x0E40,0x0E23,0x0E34,0x0E48,0x0E21,0x0E40,0x0E01,0x0E21, 0 };
        static const wchar_t thCont[]  = { 0x0E40,0x0E25,0x0E48,0x0E19,0x0E15,0x0E48,0x0E2D, 0 };
        memcpy(fipPool, thStart, sizeof(thStart));
        memcpy(fipPool + 64, thCont, sizeof(thCont));
        uint8_t* leaStart = fip + 0x4CC3; uint8_t* lenStart = fip + 0x4CD1;
        if (leaStart[0] == 0x4C && leaStart[1] == 0x8D && leaStart[2] == 0x0D && lenStart[0] == 0xBA && *(uint32_t*)(lenStart + 1) == 10) {
            intptr_t d = (intptr_t)fipPool - (intptr_t)(leaStart + 7);
            if (d >= (intptr_t)INT32_MIN && d <= (intptr_t)INT32_MAX) {
                DWORD oldP = 0; VirtualProtect(leaStart, 20, PAGE_EXECUTE_READWRITE, &oldP);
                *(int32_t*)(leaStart + 3) = (int32_t)d; *(uint32_t*)(lenStart + 1) = 8;
                VirtualProtect(leaStart, 20, oldP, &oldP);
            }
        }
        uint8_t* leaCont = fip + 0x4D16; uint8_t* lenCont = fip + 0x4D1D;
        if (leaCont[0] == 0x4C && leaCont[1] == 0x8D && leaCont[2] == 0x0D && lenCont[0] == 0xBA && *(uint32_t*)(lenCont + 1) == 8) {
            intptr_t d = (intptr_t)(fipPool + 64) - (intptr_t)(leaCont + 7);
            if (d >= (intptr_t)INT32_MIN && d <= (intptr_t)INT32_MAX) {
                DWORD oldP = 0; VirtualProtect(leaCont, 16, PAGE_EXECUTE_READWRITE, &oldP);
                *(int32_t*)(leaCont + 3) = (int32_t)d; *(uint32_t*)(lenCont + 1) = 7;
                VirtualProtect(leaCont, 16, oldP, &oldP);
            }
        }
        FlushInstructionCache(GetCurrentProcess(), fip + 0x4CB0, 0x100);
    }
}

static void ResolveModPaths(void) {
    wchar_t exeDir[MAX_PATH];
    DWORD length = GetModuleFileNameW(NULL, exeDir, MAX_PATH);
    if (!length || length >= MAX_PATH) return;
    wchar_t* slash = wcsrchr(exeDir, L'\\');
    if (slash) *slash = L'\0';
    _snwprintf(aliasPath,MAX_PATH-1,L"%s\\Mods\\ThaiMod\\thai_names.tsv",exeDir);aliasPath[MAX_PATH-1]=0;
    _snwprintf(g_fontPath,    MAX_PATH - 1, L"%s\\Mods\\ThaiMod\\font.ttf", exeDir); g_fontPath[MAX_PATH - 1] = L'\0';
    _snwprintf(g_logPath,     MAX_PATH - 1, L"%s\\Mods\\ThaiMod\\thai_log.txt", exeDir); g_logPath[MAX_PATH - 1] = L'\0';
    _snwprintf(g_uiPath,      MAX_PATH - 1, L"%s\\Mods\\ThaiMod\\ui_th.txt", exeDir); g_uiPath[MAX_PATH - 1] = L'\0';
    _snwprintf(g_retouchPath, MAX_PATH - 1, L"%s\\Mods\\ThaiMod\\retouch_th.txt", exeDir); g_retouchPath[MAX_PATH - 1] = L'\0';
    _snwprintf(g_untransPath, MAX_PATH - 1, L"%s\\Mods\\ThaiMod\\untranslated_log.txt", exeDir); g_untransPath[MAX_PATH - 1] = L'\0';
    _snwprintf(g_imguiUntransPath, MAX_PATH - 1, L"%s\\Mods\\ThaiMod\\untranslated_imgui.txt", exeDir); g_imguiUntransPath[MAX_PATH - 1] = L'\0';
    WideCharToMultiByte(CP_ACP, 0, g_fontPath, -1, g_fontPathA, sizeof(g_fontPathA), NULL, NULL);
    g_fontPathA[sizeof(g_fontPathA) - 1] = '\0';
}

static GenericModVtable g_vtbl;
static void ThaiModInitialize(void* self) {
    (void)self;
    ResolveModPaths();
    if (!g_logCSInit) {
        InitializeCriticalSection(&g_logCS);
        g_logCSInit = 1;
    }

    FILE* f = _wfopen(g_logPath, L"wb");
    if (f) { fprintf(f, "=== Cube World ThaiMod v1.2.1 + Retouch 1.1 (Full Thai + Retouch ImGui + Chat + Race Traits + ThaiRPG 3.4) ===\r\n"); fclose(f); }
    FILE* u = _wfopen(g_untransPath, L"wb");
    if (u) { fclose(u); }
    FILE* ui = _wfopen(g_imguiUntransPath, L"wb");
    if (ui) { fclose(ui); }

    // 1. Font redirection hooks
    int h1 = PatchIATEntry("KERNEL32.dll", "CreateFileW", (void*)HookCreateFileW, (void**)&g_origCreateFileW);
    int h2 = PatchIATEntry("KERNEL32.dll", "CreateFileA", (void*)HookCreateFileA, (void**)&g_origCreateFileA);
    int h3 = PatchIATEntry("KERNEL32.dll", "GetFileAttributesW", (void*)HookGetFileAttributesW, (void**)&g_origGetFileAttributesW);
    int h4 = PatchIATEntry("api-ms-win-crt-stdio-l1-1-0.dll", "fopen", (void*)HookFopen, (void**)&g_origFopen);
    int h5 = PatchIATEntry("api-ms-win-crt-stdio-l1-1-0.dll", "_wfopen", (void*)HookWFopen, (void**)&g_origWFopen);
    LogLine("[FONT] IAT Hooks: CreateFileW=%d CreateFileA=%d GetFileAttributesW=%d fopen=%d _wfopen=%d", h1, h2, h3, h4, h5);

    // 2. Redirect cubeworld.exe static UI strings (with lea r8d [r8..r15+origLen] fix for □!)
    ApplyUiRedirects();
    TranslateInventoryWarning();

    // 3. Patch CubeModLoader.fip StartMenu if present
    PatchCubeModLoaderStartMenu();

    // 4. Load retouch_th.txt, hook BaseWidget::DrawString, Retouch ImGui font, and Retouch SKILLS/QUESTS text
    if(NameLayout())g_vtbl.slots[4]=(void*)NameTick;
    LoadSpellings();
    LoadRetouchTable();
    InstallDrawStringHook();
    LoadRetouchNotices(); InstallChatPrintHook();
    uint8_t *retouch=(uint8_t*)GetModuleHandleA("CubeWorldRetouch.fip");
    int modern=Retouch11(retouch,ModuleImageSize(retouch));
    LogLine("[RETOUCH] Matched 1.1: %d",modern);
    InstallRetouchImGuiFontHook(modern);
    InstallRetouchTextHooks(modern);
}


static ThaiModObj g_modObj;
static int g_modInitDone = 0;

static void InitModObject(void) {
    if (g_modInitDone) return;
    g_vtbl.slots[0] = (void*)ThaiModInitialize;
    for (int i = 1; i < 64; i++) g_vtbl.slots[i] = (void*)StubZero;
    g_modObj.vtbl = &g_vtbl;
    memset(g_modObj.priorities, 2, sizeof(g_modObj.priorities));
    g_modInitDone = 1;
}

__declspec(dllexport) int ModMajorVersion(void) { return MOD_MAJOR_VERSION; }
__declspec(dllexport) int ModMinorVersion(void) { return MOD_MINOR_VERSION; }
__declspec(dllexport) void ModPreInitialize(void) { g_base = (uint8_t*)GetModuleHandleW(NULL); }
__declspec(dllexport) void* MakeMod(void) { InitModObject(); return &g_modObj; }

BOOL APIENTRY DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    (void)hinst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) g_base = (uint8_t*)GetModuleHandleW(NULL);
    return TRUE;
}
