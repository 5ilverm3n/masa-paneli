// Masa Paneli: the Mini Monitor overlay plus a control panel for a phone on the same Wi-Fi.
// No admin rights. Listens on port 8777, answers only home-network addresses and paired phones.
// Build: see build.sh
#define _WIN32_WINNT 0x0A00
#define COBJMACROS
#define INITGUID
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <shellapi.h>
#include <bcrypt.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define ROWS 7
#define TOP 3
#define MAX_NAMES 512
#define BASE_W 250
#define BASE_ROW 20
#define BASE_PAD 8
#define COL_BG RGB(24, 24, 28)
#define COL_DIM RGB(150, 150, 160)
#define COL_OK RGB(120, 220, 150)
#define COL_WARN RGB(255, 190, 80)
#define COL_HOT RGB(255, 95, 95)

typedef struct { WCHAR label[40]; WCHAR value[40]; COLORREF color; } Row;
typedef struct { WCHAR name[40]; ULONGLONG bytes; } Usage;

// Leading part of SYSTEM_PROCESS_INFORMATION on x64.
typedef struct {
    ULONG next, threads;
    LARGE_INTEGER workingSetPrivate;
    ULONG hardFault, highWater;
    ULONGLONG cycles;
    LARGE_INTEGER createTime, userTime, kernelTime;
    USHORT nameLen, nameMax;
    PWSTR name;
    LONG priority;
    HANDLE pid, parent;
    ULONG handles, session;
    ULONG_PTR key;
    SIZE_T peakVirtual, virtualSize;
    ULONG pageFaults;
    SIZE_T peakWorkingSet, workingSet;
} ProcInfo;

typedef LONG(WINAPI *NtQueryFn)(ULONG, PVOID, ULONG, PULONG);
typedef int (*NvInitFn)(void);
typedef int (*NvHandleFn)(unsigned, void **);
typedef int (*NvTempFn)(void *, int, unsigned *);

static Row rows[ROWS];
static Usage usage[MAX_NAMES];
static HFONT font;
static int dpi = 96, tick;
static NtQueryFn ntQuery;
static BYTE *procBuf;
static ULONG procCap = 512 * 1024;
static NvTempFn nvTemp;
static void *nvDevice;
static PDH_HQUERY query;
static PDH_HCOUNTER thermal;
static BOOL thermalOk;
#define TEMP_NONE (-1)
#define TEMP_PENDING (-2)
// Written by the sensor thread, read by the window thread.
static volatile LONG boardC = TEMP_PENDING, gpuC = TEMP_PENDING;

#include "server.h"

static int px(int v) { return MulDiv(v, dpi, 96); }

static COLORREF level(double v, double warn, double hot) {
    return v >= hot ? COL_HOT : v >= warn ? COL_WARN : COL_OK;
}

static void initSensors(void) {
    // NVIDIA driver library; simply absent on other GPUs.
    HMODULE nv = LoadLibraryExW(L"nvml.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (nv) {
        NvInitFn init = (NvInitFn)(void *)GetProcAddress(nv, "nvmlInit_v2");
        NvHandleFn handle = (NvHandleFn)(void *)GetProcAddress(nv, "nvmlDeviceGetHandleByIndex_v2");
        NvTempFn temp = (NvTempFn)(void *)GetProcAddress(nv, "nvmlDeviceGetTemperature");
        if (init && handle && temp && init() == 0 && handle(0, &nvDevice) == 0) nvTemp = temp;
    }

    if (PdhOpenQueryW(NULL, 0, &query) == ERROR_SUCCESS)
        thermalOk = PdhAddEnglishCounterW(query, L"\\Thermal Zone Information(*)\\Temperature",
                                          0, &thermal) == ERROR_SUCCESS;
}

// Hottest ACPI thermal zone in Celsius, or -1 if the machine does not report one.
static double boardTemp(void) {
    double best = -1;
    DWORD size = 0, count = 0;
    if (!thermalOk || PdhCollectQueryData(query) != ERROR_SUCCESS) return best;
    if (PdhGetFormattedCounterArrayW(thermal, PDH_FMT_DOUBLE, &size, &count, NULL) != (PDH_STATUS)PDH_MORE_DATA)
        return best;
    PDH_FMT_COUNTERVALUE_ITEM_W *items = malloc(size);
    if (!items) return best;
    if (PdhGetFormattedCounterArrayW(thermal, PDH_FMT_DOUBLE, &size, &count, items) == ERROR_SUCCESS)
        for (DWORD i = 0; i < count; i++) {
            double c = items[i].FmtValue.doubleValue - 273.15;
            if (items[i].FmtValue.CStatus == ERROR_SUCCESS && c > 0 && c < 125 && c > best) best = c;
        }
    free(items);
    return best;
}

// Drivers can be slow or hang, so all sensor access stays off the window thread.
static DWORD WINAPI sensorThread(LPVOID arg) {
    (void)arg;
    initSensors();
    for (;;) {
        unsigned t = 0;
        InterlockedExchange(&gpuC, nvTemp && nvTemp(nvDevice, 0, &t) == 0 ? (LONG)t : TEMP_NONE);
        double c = boardTemp();
        InterlockedExchange(&boardC, c < 0 ? TEMP_NONE : (LONG)(c + 0.5));
        Sleep(2000);
    }
    return 0;
}

static double cpuLoad(void) {
    static ULONGLONG lastIdle, lastTotal;
    ULARGE_INTEGER i, k, u;
    FILETIME fi, fk, fu;
    if (!GetSystemTimes(&fi, &fk, &fu)) return 0;
    i.LowPart = fi.dwLowDateTime; i.HighPart = fi.dwHighDateTime;
    k.LowPart = fk.dwLowDateTime; k.HighPart = fk.dwHighDateTime;
    u.LowPart = fu.dwLowDateTime; u.HighPart = fu.dwHighDateTime;
    ULONGLONG total = k.QuadPart + u.QuadPart; // kernel time includes idle time
    ULONGLONG dt = total - lastTotal, di = i.QuadPart - lastIdle;
    lastTotal = total; lastIdle = i.QuadPart;
    return dt && di <= dt ? 100.0 * (double)(dt - di) / (double)dt : 0;
}

// Sums private memory per program name and fills the last TOP rows.
static void updateTop(void) {
    ULONG need = 0;
    LONG st = -1;
    int n = 0;
    if (!ntQuery) return;
    for (int attempt = 0; attempt < 4; attempt++) {
        if (!procBuf && !(procBuf = malloc(procCap))) return;
        st = ntQuery(5, procBuf, procCap, &need);
        if (st != (LONG)0xC0000004) break; // STATUS_INFO_LENGTH_MISMATCH
        free(procBuf); procBuf = NULL;
        procCap = (need > procCap ? need : procCap) + 128 * 1024;
    }
    if (st < 0 || !procBuf) return;
    for (BYTE *p = procBuf;;) {
        ProcInfo *pi = (ProcInfo *)p;
        if (pi->name && pi->nameLen) {
            WCHAR name[40];
            int len = pi->nameLen / 2, i;
            if (len > 39) len = 39;
            memcpy(name, pi->name, len * sizeof(WCHAR));
            name[len] = 0;
            for (i = 0; i < n && _wcsicmp(usage[i].name, name); i++) {}
            if (i == n && n < MAX_NAMES) { wcscpy(usage[n].name, name); usage[n++].bytes = 0; }
            // Fall back to the full working set if private memory is not reported.
            if (i < n) usage[i].bytes += pi->workingSetPrivate.QuadPart ? (ULONGLONG)pi->workingSetPrivate.QuadPart
                                                                        : pi->workingSet;
        }
        if (!pi->next) break;
        p += pi->next;
    }
    for (int t = 0; t < TOP; t++) {
        Row *r = &rows[ROWS - TOP + t];
        int best = -1;
        for (int i = 0; i < n; i++)
            if (usage[i].bytes && (best < 0 || usage[i].bytes > usage[best].bytes)) best = i;
        r->label[0] = r->value[0] = 0;
        EnterCriticalSection(&lock);
        wcscpy(stats.name[t], best < 0 ? L"" : usage[best].name);
        stats.mb[t] = best < 0 ? 0 : usage[best].bytes / 1048576.0;
        LeaveCriticalSection(&lock);
        if (best < 0) continue;
        double mb = usage[best].bytes / 1048576.0;
        swprintf(r->label, 40, L"%d. %.30ls", t + 1, usage[best].name);
        if (mb >= 1024) swprintf(r->value, 40, L"%.1f GB", mb / 1024);
        else swprintf(r->value, 40, L"%.0f MB", mb);
        r->color = COL_DIM;
        usage[best].bytes = 0;
    }
}

static void tempRow(Row *r, const WCHAR *label, LONG c) {
    wcscpy(r->label, label);
    if (c < 0) { wcscpy(r->value, c == TEMP_PENDING ? L"..." : T(L"yok", L"n/a")); r->color = COL_DIM; }
    else { swprintf(r->value, 40, L"%ld \u00B0C", c); r->color = level(c, 85, 95); }
}

static void update(HWND w) {
    MEMORYSTATUSEX m = { .dwLength = sizeof m };
    GlobalMemoryStatusEx(&m);
    wcscpy(rows[0].label, L"RAM");
    swprintf(rows[0].value, 40, T(L"%.1f / %.1f GB  %%%lu", L"%.1f / %.1f GB  %lu%%"), (m.ullTotalPhys - m.ullAvailPhys) / 1073741824.0,
             m.ullTotalPhys / 1073741824.0, m.dwMemoryLoad);
    rows[0].color = level(m.dwMemoryLoad, 75, 90);

    double cpu = cpuLoad();
    wcscpy(rows[1].label, T(L"İşlemci", L"CPU"));
    swprintf(rows[1].value, 40, T(L"%%%.0f", L"%.0f%%"), cpu);
    rows[1].color = level(cpu, 70, 90);

    tempRow(&rows[2], T(L"Sistem ısısı", L"System temperature"), boardC);
    tempRow(&rows[3], T(L"Ekran kartı ısısı", L"GPU temperature"), gpuC);

    EnterCriticalSection(&lock);
    stats.ramUsed = (m.ullTotalPhys - m.ullAvailPhys) / 1073741824.0;
    stats.ramTotal = m.ullTotalPhys / 1073741824.0;
    stats.ram = (int)m.dwMemoryLoad;
    stats.cpu = (int)(cpu + 0.5);
    LeaveCriticalSection(&lock);

    if (tick++ % 3 == 0) updateTop();
    InvalidateRect(w, NULL, FALSE);
}

static const WCHAR CLASS_NAME[] = L"MasaPaneli";
static const WCHAR RUN_KEY[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const WCHAR RUN_NAME[] = L"MiniMonitor"; // same entry, so this replaces Mini Monitor at startup

static BOOL autostartOn(void) {
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_NAME, RRF_RT_REG_SZ, NULL, NULL, NULL) == ERROR_SUCCESS;
}

static BOOL setAutostart(BOOL on) {
    WCHAR path[1024], quoted[1030];
    if (!on) return RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_NAME) == ERROR_SUCCESS;
    DWORD n = GetModuleFileNameW(NULL, path, 1024);
    if (!n || n >= 1024) return FALSE;
    swprintf(quoted, 1030, L"\"%ls\"", path);
    return RegSetKeyValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_NAME, REG_SZ, quoted,
                           (DWORD)((wcslen(quoted) + 1) * sizeof(WCHAR))) == ERROR_SUCCESS;
}

static void paint(HWND w) {
    PAINTSTRUCT ps;
    RECT rc;
    HDC dc = BeginPaint(w, &ps);
    GetClientRect(w, &rc);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    HGDIOBJ oldBmp = SelectObject(mem, bmp), oldFont = SelectObject(mem, font);
    HBRUSH bg = CreateSolidBrush(COL_BG);
    FillRect(mem, &rc, bg);
    DeleteObject(bg);
    SetBkMode(mem, TRANSPARENT);
    for (int i = 0; i < ROWS; i++) {
        int y = px(BASE_PAD + i * BASE_ROW);
        RECT v = { px(10), y, rc.right - px(10), y + px(BASE_ROW) }, l = v, size = { 0 };
        DrawTextW(mem, rows[i].value, -1, &size, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        l.right -= size.right + px(8);
        SetTextColor(mem, COL_DIM);
        DrawTextW(mem, rows[i].label, -1, &l, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SetTextColor(mem, rows[i].color);
        DrawTextW(mem, rows[i].value, -1, &v, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldFont);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(w, &ps);
}

// ---------- language ----------
static BOOL loadLanguage(void) { // FALSE until the user has chosen; then the Windows language is the guess
    WCHAR v[8];
    DWORD n = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\MasaPaneli", L"Language", RRF_RT_REG_SZ, NULL, v, &n) == ERROR_SUCCESS
        && (!wcscmp(v, L"tr") || !wcscmp(v, L"en"))) {
        english = v[0] == L'e';
        return TRUE;
    }
    english = PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_TURKISH;
    return FALSE;
}

static int languageChoice; // 0 none, 1 Turkish, 2 English

static LRESULT CALLBACK languageProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COMMAND && (LOWORD(wp) == 101 || LOWORD(wp) == 102)) { languageChoice = LOWORD(wp) - 100; DestroyWindow(w); return 0; }
    if (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL) { DestroyWindow(w); return 0; } // Esc
    return DefWindowProcW(w, msg, wp, lp);
}

// Returns FALSE if the window was closed without a choice.
static BOOL chooseLanguage(HWND owner) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSW wc = { .lpfnWndProc = languageProc, .hInstance = inst, .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                     .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1), .lpszClassName = L"MasaPaneliLanguage" };
    RegisterClassW(&wc); // fails harmlessly the second time
    if (FindWindowW(wc.lpszClassName, NULL)) return FALSE;
    RECT r = { 0, 0, px(300), px(118) };
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRect(&r, style, FALSE);
    int cx = r.right - r.left, cy = r.bottom - r.top;
    HWND w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_APPWINDOW, wc.lpszClassName, L"Masa Paneli", style,
                             (GetSystemMetrics(SM_CXSCREEN) - cx) / 2, (GetSystemMetrics(SM_CYSCREEN) - cy) / 2, cx, cy,
                             NULL, NULL, inst, NULL);
    if (!w) return FALSE;
    HWND text = CreateWindowW(L"STATIC", L"Dil seçin / Choose a language", WS_CHILD | WS_VISIBLE | SS_CENTER,
                              px(10), px(20), px(280), px(22), w, NULL, inst, NULL);
    HWND tr = CreateWindowW(L"BUTTON", L"Türkçe", WS_CHILD | WS_VISIBLE | WS_TABSTOP | (english ? 0 : BS_DEFPUSHBUTTON),
                            px(20), px(60), px(125), px(36), w, (HMENU)101, inst, NULL);
    HWND en = CreateWindowW(L"BUTTON", L"English", WS_CHILD | WS_VISIBLE | WS_TABSTOP | (english ? BS_DEFPUSHBUTTON : 0),
                            px(155), px(60), px(125), px(36), w, (HMENU)102, inst, NULL);
    SendMessageW(text, WM_SETFONT, (WPARAM)font, 0);
    SendMessageW(tr, WM_SETFONT, (WPARAM)font, 0);
    SendMessageW(en, WM_SETFONT, (WPARAM)font, 0);
    if (owner) EnableWindow(owner, FALSE);
    languageChoice = 0;
    ShowWindow(w, SW_SHOWNORMAL);
    SetForegroundWindow(w);
    SetFocus(english ? en : tr);
    MSG m;
    while (IsWindow(w)) {
        int got = GetMessageW(&m, NULL, 0, 0);
        if (got <= 0) { if (!got) PostQuitMessage((int)m.wParam); break; }
        if (!IsDialogMessageW(w, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    if (owner) EnableWindow(owner, TRUE);
    if (!languageChoice) return FALSE;
    english = languageChoice == 2;
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\MasaPaneli", L"Language", REG_SZ, T(L"tr", L"en"), 3 * sizeof(WCHAR));
    return TRUE;
}

static LRESULT CALLBACK proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER: update(w); return 0;
    case WM_PAINT: paint(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN: // drag from anywhere
        ReleaseCapture();
        SendMessageW(w, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return 0;
    case WM_RBUTTONUP: {
        POINT p;
        HMENU menu = CreatePopupMenu();
        BOOL on = autostartOn();
        AppendMenuW(menu, MF_STRING, 3, T(L"Telefonu bağla", L"Connect phone"));
        AppendMenuW(menu, MF_STRING, 4, T(L"Kısayolları düzenle", L"Edit shortcuts"));
        AppendMenuW(menu, MF_STRING, 5, T(L"Bağlı telefonları çıkar", L"Remove connected phones"));
        AppendMenuW(menu, MF_STRING, 6, L"Dil / Language");
        AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        AppendMenuW(menu, MF_STRING | (on ? MF_CHECKED : 0), 2, T(L"Windows ile başlat", L"Start with Windows"));
        AppendMenuW(menu, MF_STRING, 1, T(L"Kapat", L"Quit"));
        GetCursorPos(&p);
        SetForegroundWindow(w);
        int choice = TrackPopupMenu(menu, TPM_RETURNCMD, p.x, p.y, 0, w, NULL);
        DestroyMenu(menu);
        if (choice == 2 && !setAutostart(!on))
            MessageBoxW(w, T(L"Ayar kaydedilemedi.", L"The setting could not be saved."), L"Masa Paneli", MB_ICONWARNING);
        if (choice == 3) showPairing(w);
        if (choice == 4) {
            WCHAR path[MAX_PATH];
            if (cutsPath(path)) ShellExecuteW(w, NULL, L"notepad.exe", path, NULL, SW_SHOWNORMAL);
        }
        if (choice == 5 && newToken())
            MessageBoxW(w, T(L"Bağlı telefonlar çıkarıldı. Yeniden bağlamak için Telefonu bağla'yı seç.",
                             L"Connected phones were removed. Choose Connect phone to pair again."), L"Masa Paneli", MB_ICONINFORMATION);
        if (choice == 6 && chooseLanguage(w)) update(w);
        if (choice == 1) DestroyWindow(w);
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show) {
    (void)prev; (void)cmd; (void)show;
    BOOL languageKnown = loadLanguage();
    CreateMutexW(NULL, FALSE, L"MasaPaneliSingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(NULL, T(L"Masa Paneli zaten çalışıyor. Ana ekranın sağ alt köşesine bak.",
                         L"Masa Paneli is already running. Look at the bottom right of the main screen."),
                    L"Masa Paneli", MB_ICONINFORMATION | MB_SETFOREGROUND);
        return 0;
    }

    HWND old = FindWindowW(L"MiniMonitorV2", NULL); // this program replaces Mini Monitor
    if (old) PostMessageW(old, WM_CLOSE, 0, 0);
    InitializeCriticalSection(&lock);

    SetProcessDPIAware();
    HDC screen = GetDC(NULL);
    dpi = GetDeviceCaps(screen, LOGPIXELSY);
    ReleaseDC(NULL, screen);
    font = CreateFontW(-px(13), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    if (!languageKnown && !chooseLanguage(NULL)) return 0; // asked before anything else opens

    WNDCLASSW wc = { .lpfnWndProc = proc, .hInstance = inst, .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                     .lpszClassName = CLASS_NAME };
    RegisterClassW(&wc);
    RECT area;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    int width = px(BASE_W), height = px(2 * BASE_PAD + ROWS * BASE_ROW);
    HWND w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE, wc.lpszClassName,
                             L"Masa Paneli", WS_POPUP, area.right - width - px(12), area.bottom - height - px(12),
                             width, height, NULL, NULL, inst, NULL);
    if (!w) {
        MessageBoxW(NULL, T(L"Pencere açılamadı.", L"The window could not be opened."), L"Masa Paneli", MB_ICONERROR);
        return 1;
    }
    SetLayeredWindowAttributes(w, 0, 235, LWA_ALPHA);
    // Show the window before anything that could be slow.
    ShowWindow(w, SW_SHOWNOACTIVATE);
    UpdateWindow(w);

    HANDLE th = CreateThread(NULL, 0, sensorThread, NULL, 0, NULL);
    if (th) CloseHandle(th);
    else boardC = gpuC = TEMP_NONE;
    if (autostartOn()) setAutostart(TRUE); // keep the path right if the file was moved
    ntQuery = (NtQueryFn)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation");
    cpuLoad();
    update(w);
    SetTimer(w, 1, 2000, NULL);

    BOOL known = loadToken();
    serverOk = (known || newToken()) && startServer();
    if (!known || !serverOk) showPairing(w); // first run

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    return 0;
}
