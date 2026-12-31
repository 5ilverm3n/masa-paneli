// Phone panel: small HTTP server for the home network, audio control and shortcuts.
#define PORT 8777
#define MAX_CUTS 24
#define MAX_DEVS 12

static volatile LONG english; // interface language: 0 Turkish, 1 English
#define T(tr, en) (english ? (en) : (tr))

extern const char pageStart[] __asm__("pageStart"), pageEnd[] __asm__("pageEnd");
__asm__(".section .rdata\n.globl pageStart\npageStart:\n.incbin \"page.html\"\n.globl pageEnd\npageEnd:\n.byte 0\n.text\n");

typedef struct { double ramUsed, ramTotal; int ram, cpu; WCHAR name[TOP][40]; double mb[TOP]; } Stats;
typedef struct { WCHAR name[40]; WCHAR target[600]; } Cut;
typedef struct { char *p; size_t n, cap; } Buf;

static Stats stats;
static CRITICAL_SECTION lock; // guards stats, token and pairing state
static char token[33];        // shared secret kept by paired phones
static char pairCode[7];      // empty unless the pairing window is open
static int pairFails;
static volatile LONG clients;
static BOOL serverOk;

// ---------- text helpers ----------
static void add(Buf *b, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    int k = vsnprintf(b->p + b->n, b->cap - b->n, fmt, a);
    va_end(a);
    if (k > 0) b->n = b->n + k < b->cap ? b->n + k : b->cap - 1;
}

static void addStr(Buf *b, const WCHAR *w) {
    char u[1024];
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, u, sizeof u, NULL, NULL)) u[0] = 0;
    add(b, "\"");
    for (unsigned char *c = (unsigned char *)u; *c; c++) {
        if (*c == '"' || *c == '\\') add(b, "\\%c", *c);
        else if (*c < 32) add(b, "\\u%04x", *c);
        else add(b, "%c", *c);
    }
    add(b, "\"");
}

// ---------- token ----------
static BOOL randomBytes(void *p, ULONG n) {
    return BCryptGenRandom(NULL, p, n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

static BOOL newToken(void) {
    BYTE r[16];
    char t[33];
    if (!randomBytes(r, sizeof r)) return FALSE;
    for (int i = 0; i < 16; i++) sprintf(t + 2 * i, "%02x", r[i]);
    EnterCriticalSection(&lock);
    memcpy(token, t, 33);
    LeaveCriticalSection(&lock);
    return RegSetKeyValueA(HKEY_CURRENT_USER, "Software\\MasaPaneli", "Token", REG_SZ, t, 33) == ERROR_SUCCESS;
}

static BOOL loadToken(void) {
    DWORD n = sizeof token;
    if (RegGetValueA(HKEY_CURRENT_USER, "Software\\MasaPaneli", "Token", RRF_RT_REG_SZ, NULL, token, &n) == ERROR_SUCCESS
        && strlen(token) == 32) return TRUE;
    token[0] = 0;
    return FALSE;
}

static BOOL sameText(const char *a, const char *b, size_t n) {
    unsigned char d = 0;
    for (size_t i = 0; i < n; i++) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}

// ---------- shortcuts ----------
#define DEFAULT_CUTS "Chrome = chrome.exe\r\nVS Code = vscode://\r\nSpotify = spotify:\r\n"

static BOOL cutsPath(WCHAR *out) {
    WCHAR dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    if (!n || n > MAX_PATH - 40) return FALSE;
    wcscat(dir, L"\\MasaPaneli");
    CreateDirectoryW(dir, NULL);
    wcscpy(out, dir);
    wcscat(out, L"\\kisayollar.txt");
    if (GetFileAttributesW(out) == INVALID_FILE_ATTRIBUTES) {
        FILE *f = _wfopen(out, L"wb");
        if (!f) return FALSE;
        fputs(T("\xEF\xBB\xBF# Her satır bir kısayol:  Ad = açılacak şey\r\n"
              "# Program, klasör ya da site olabilir. Kaydedince telefonda kendiliğinden güncellenir.\r\n"
              "# Örnekler (başındaki # işaretini silince çalışır):\r\n"
              "# İndirilenler = %USERPROFILE%\\Downloads\r\n"
              "# YouTube = https://www.youtube.com\r\n"
              "# Hesap Makinesi = calc.exe\r\n\r\n"
              DEFAULT_CUTS,
              "\xEF\xBB\xBF# One shortcut per line:  Name = what to open\r\n"
              "# It can be a program, a folder or a web site. The phone updates by itself after you save.\r\n"
              "# Examples (remove the # at the start to use them):\r\n"
              "# Downloads = %USERPROFILE%\\Downloads\r\n"
              "# YouTube = https://www.youtube.com\r\n"
              "# Calculator = calc.exe\r\n\r\n"
              DEFAULT_CUTS), f);
        fclose(f);
    }
    return TRUE;
}

static WCHAR *trim(WCHAR *s) {
    while (iswspace(*s)) s++;
    size_t n = wcslen(s);
    while (n && iswspace(s[n - 1])) s[--n] = 0;
    return s;
}

static int loadCuts(Cut *cuts) {
    WCHAR path[MAX_PATH], *text;
    char *raw;
    int count = 0;
    if (!cutsPath(path)) return 0;
    FILE *f = _wfopen(path, L"rb");
    if (!f) return 0;
    raw = malloc(32769);
    text = malloc(32769 * sizeof(WCHAR));
    if (raw && text) {
        raw[fread(raw, 1, 32768, f)] = 0;
        if (!MultiByteToWideChar(CP_UTF8, 0, raw, -1, text, 32769)) text[0] = 0;
        WCHAR *p = text[0] == 0xFEFF ? text + 1 : text;
        while (p && *p && count < MAX_CUTS) {
            WCHAR *end = wcschr(p, L'\n'), *eq;
            if (end) *end = 0;
            WCHAR *line = trim(p);
            if (*line && *line != L'#' && (eq = wcschr(line, L'='))) {
                *eq = 0;
                WCHAR *name = trim(line), *target = trim(eq + 1);
                if (*name && *target && wcslen(name) < 40 && wcslen(target) < 600) {
                    wcscpy(cuts[count].name, name);
                    wcscpy(cuts[count++].target, target);
                }
            }
            p = end ? end + 1 : NULL;
        }
    }
    free(raw); free(text);
    fclose(f);
    return count;
}

// The phone sends only a name; what it opens always comes from the file on this computer.
static BOOL openCut(const WCHAR *name) {
    BOOL ok = FALSE;
    Cut *cuts = malloc(MAX_CUTS * sizeof *cuts);
    int n = cuts ? loadCuts(cuts) : 0;
    for (int i = 0; i < n; i++) {
        if (wcscmp(cuts[i].name, name)) continue;
        WCHAR full[2048], *file = full, *args = NULL;
        DWORD len = ExpandEnvironmentStringsW(cuts[i].target, full, 2048);
        if (!len || len > 2048) break;
        if (full[0] == L'"') { // "C:\path\app.exe" arguments
            file = full + 1;
            WCHAR *q = wcschr(file, L'"');
            if (q) { *q = 0; args = trim(q + 1); }
        }
        ok = (INT_PTR)ShellExecuteW(NULL, NULL, file, args, NULL, SW_SHOWNORMAL) > 32;
        break;
    }
    free(cuts);
    return ok;
}

// ---------- audio ----------
// Undocumented but widely used interface; the only way to change the default output device.
typedef struct PolicyConfig PolicyConfig;
typedef struct {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(PolicyConfig *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(PolicyConfig *);
    ULONG(STDMETHODCALLTYPE *Release)(PolicyConfig *);
    void *unused[10];
    HRESULT(STDMETHODCALLTYPE *SetDefaultEndpoint)(PolicyConfig *, LPCWSTR, ERole);
} PolicyConfigVtbl;
struct PolicyConfig { const PolicyConfigVtbl *lpVtbl; };
static const GUID CLSID_Policy = { 0x870af99c, 0x171d, 0x4f9e, { 0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9 } };
static const GUID IID_Policy = { 0xf8679f50, 0x850a, 0x41cf, { 0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8 } };
static const PROPERTYKEY KEY_NAME = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };

static IMMDeviceEnumerator *enumerator(void) {
    IMMDeviceEnumerator *e = NULL;
    CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&e);
    return e;
}

// set: 0..100 changes the volume, -1 leaves it. toggle flips mute.
static BOOL volume(int set, BOOL toggle, int *level, BOOL *mute) {
    BOOL ok = FALSE;
    IMMDevice *d = NULL;
    IAudioEndpointVolume *v = NULL;
    IMMDeviceEnumerator *e = enumerator();
    if (e && SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(e, eRender, eMultimedia, &d)) &&
        SUCCEEDED(IMMDevice_Activate(d, &IID_IAudioEndpointVolume, CLSCTX_ALL, NULL, (void **)&v))) {
        float f = 0;
        BOOL m = FALSE;
        ok = TRUE;
        if (set >= 0) ok = SUCCEEDED(IAudioEndpointVolume_SetMasterVolumeLevelScalar(v, set / 100.0f, NULL));
        IAudioEndpointVolume_GetMute(v, &m);
        if (toggle) { ok = SUCCEEDED(IAudioEndpointVolume_SetMute(v, !m, NULL)); m = !m; }
        IAudioEndpointVolume_GetMasterVolumeLevelScalar(v, &f);
        *level = (int)(f * 100 + 0.5f);
        *mute = m;
    }
    if (v) IAudioEndpointVolume_Release(v);
    if (d) IMMDevice_Release(d);
    if (e) IMMDeviceEnumerator_Release(e);
    return ok;
}

static unsigned idHash(const WCHAR *s) {
    unsigned h = 2166136261u;
    for (; *s; s++) h = (h ^ *s) * 16777619u;
    return h;
}

// Lists active outputs into b, or (b == NULL) makes the one with this hash the default.
static BOOL outputs(Buf *b, unsigned want) {
    BOOL ok = FALSE;
    IMMDeviceEnumerator *e = enumerator();
    IMMDeviceCollection *c = NULL;
    IMMDevice *def = NULL;
    LPWSTR defId = NULL;
    UINT n = 0;
    if (!e) return FALSE;
    if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(e, eRender, eMultimedia, &def))) {
        IMMDevice_GetId(def, &defId);
        IMMDevice_Release(def);
    }
    if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(e, eRender, DEVICE_STATE_ACTIVE, &c)))
        IMMDeviceCollection_GetCount(c, &n);
    for (UINT i = 0, shown = 0; i < n && shown < MAX_DEVS; i++) {
        IMMDevice *d = NULL;
        LPWSTR id = NULL;
        if (FAILED(IMMDeviceCollection_Item(c, i, &d))) continue;
        if (SUCCEEDED(IMMDevice_GetId(d, &id))) {
            unsigned h = idHash(id);
            if (b) {
                IPropertyStore *ps = NULL;
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(IMMDevice_OpenPropertyStore(d, STGM_READ, &ps))) {
                    IPropertyStore_GetValue(ps, &KEY_NAME, &pv);
                    IPropertyStore_Release(ps);
                }
                add(b, "%s{\"id\":%u,\"on\":%s,\"name\":", shown++ ? "," : "", h, defId && !wcscmp(id, defId) ? "true" : "false");
                addStr(b, pv.vt == VT_LPWSTR && pv.pwszVal ? pv.pwszVal : T(L"Ses aygıtı", L"Audio device"));
                add(b, "}");
                PropVariantClear(&pv);
            } else if (h == want) {
                PolicyConfig *p = NULL;
                if (SUCCEEDED(CoCreateInstance(&CLSID_Policy, NULL, CLSCTX_ALL, &IID_Policy, (void **)&p))) {
                    ok = SUCCEEDED(p->lpVtbl->SetDefaultEndpoint(p, id, eConsole));
                    ok = SUCCEEDED(p->lpVtbl->SetDefaultEndpoint(p, id, eMultimedia)) && ok;
                    p->lpVtbl->SetDefaultEndpoint(p, id, eCommunications);
                    p->lpVtbl->Release(p);
                }
            }
            CoTaskMemFree(id);
        }
        IMMDevice_Release(d);
    }
    if (c) IMMDeviceCollection_Release(c);
    CoTaskMemFree(defId);
    IMMDeviceEnumerator_Release(e);
    return ok;
}

static BOOL mediaKey(WORD vk) {
    INPUT in[2] = { 0 };
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wVk = in[1].ki.wVk = vk;
    in[0].ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
    in[1].ki.dwFlags = KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP;
    return SendInput(2, in, sizeof(INPUT)) == 2;
}

// ---------- HTTP ----------
static void sendAll(SOCKET s, const char *p, size_t n) {
    while (n) {
        int k = send(s, p, (int)(n > 65536 ? 65536 : n), 0);
        if (k <= 0) return;
        p += k; n -= k;
    }
}

static void reply(SOCKET s, const char *status, const char *type, const char *extra, const char *body, size_t n) {
    char h[700];
    int k = snprintf(h, sizeof h,
        "HTTP/1.1 %s\r\nContent-Type: %s; charset=utf-8\r\nContent-Length: %llu\r\nConnection: close\r\n"
        "Cache-Control: no-store\r\nX-Frame-Options: DENY\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
        "Content-Security-Policy: default-src 'self' 'unsafe-inline'\r\n%s\r\n",
        status, type, (unsigned long long)n, extra);
    sendAll(s, h, k);
    sendAll(s, body, n);
}

static void replyJson(SOCKET s, const char *status, const char *extra, const char *body) {
    reply(s, status, "application/json", extra, body, strlen(body));
}

static int hexVal(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void urlDecode(const char *in, char *out, size_t cap) {
    size_t n = 0;
    while (*in && n + 1 < cap) {
        if (in[0] == '%' && hexVal(in[1]) >= 0 && hexVal(in[2]) >= 0) {
            out[n++] = (char)(hexVal(in[1]) * 16 + hexVal(in[2]));
            in += 3;
        } else out[n++] = *in++;
    }
    out[n] = 0;
}

static const char *header(const char *req, const char *name) {
    size_t n = strlen(name);
    for (const char *p = strstr(req, "\r\n"); p; p = strstr(p, "\r\n")) {
        p += 2;
        if (!_strnicmp(p, name, n) && p[n] == ':') return p + n + 1;
    }
    return NULL;
}

static BOOL authorized(const char *req) {
    const char *c = header(req, "Cookie");
    if (!c) return FALSE;
    const char *end = strstr(c, "\r\n"), *k = strstr(c, "panel=");
    if (!k || !end || k + 6 + 32 > end) return FALSE;
    EnterCriticalSection(&lock);
    BOOL ok = token[0] && sameText(k + 6, token, 32);
    LeaveCriticalSection(&lock);
    return ok;
}

static void pair(SOCKET s, const char *code) {
    char t[33] = "", cookie[160];
    int state = 0; // 0 window closed, 1 wrong code, 2 paired
    EnterCriticalSection(&lock);
    if (pairCode[0]) {
        state = 1;
        if (strlen(code) == 6 && sameText(code, pairCode, 6)) { state = 2; memcpy(t, token, 33); }
        else if (++pairFails >= 5) pairCode[0] = 0; // needs a new code from the computer
    }
    LeaveCriticalSection(&lock);
    if (state != 2) {
        replyJson(s, "403 Forbidden", "", state ? "{\"error\":\"wrong\"}" : "{\"error\":\"closed\"}");
        return;
    }
    snprintf(cookie, sizeof cookie, "Set-Cookie: panel=%s; Path=/; Max-Age=31536000; HttpOnly; SameSite=Strict\r\n", t);
    replyJson(s, "200 OK", cookie, "{\"ok\":true}");
}

static void sendState(SOCKET s) {
    Stats st;
    Buf b = { malloc(32768), 0, 32768 };
    Cut *cuts = malloc(MAX_CUTS * sizeof *cuts);
    int level = -1;
    BOOL mute = FALSE;
    if (b.p && cuts) {
        EnterCriticalSection(&lock);
        st = stats;
        LeaveCriticalSection(&lock);
        if (!volume(-1, FALSE, &level, &mute)) level = -1;
        add(&b, "{\"lang\":\"%s\",\"ram\":%d,\"ramUsed\":%.1f,\"ramTotal\":%.1f,\"cpu\":%d,\"sys\":%ld,\"gpu\":%ld,\"vol\":%d,\"mute\":%s,\"top\":[",
            T("tr", "en"), st.ram, st.ramUsed, st.ramTotal, st.cpu, boardC, gpuC, level, mute ? "true" : "false");
        for (int i = 0, k = 0; i < TOP; i++) {
            if (!st.name[i][0]) continue;
            add(&b, "%s{\"mb\":%.0f,\"name\":", k++ ? "," : "", st.mb[i]);
            addStr(&b, st.name[i]);
            add(&b, "}");
        }
        add(&b, "],\"out\":[");
        outputs(&b, 0);
        add(&b, "],\"cuts\":[");
        int n = loadCuts(cuts);
        for (int i = 0; i < n; i++) { if (i) add(&b, ","); addStr(&b, cuts[i].name); }
        add(&b, "]}");
        reply(s, "200 OK", "application/json", "", b.p, b.n);
    }
    free(b.p); free(cuts);
}

// The page carries both languages and picks one from <html lang>.
static void sendPage(SOCKET s) {
    size_t n = pageEnd - pageStart;
    char *page = malloc(n + 1);
    if (!page) return;
    memcpy(page, pageStart, n);
    page[n] = 0;
    char *lang = strstr(page, "<html lang=\"tr\"");
    if (lang && english) memcpy(lang + 12, "en", 2);
    reply(s, "200 OK", "text/html", "", page, n);
    free(page);
}

static void handle(SOCKET s, char *req) {
    char method[8], url[1024], arg[512] = "";
    if (sscanf(req, "%7s %1023s", method, url) != 2) return;
    char *q = strchr(url, '?');
    if (q) {
        *q++ = 0;
        char *eq = strchr(q, '=');
        if (eq) urlDecode(eq + 1, arg, sizeof arg);
    }
    BOOL get = !strcmp(method, "GET"), post = !strcmp(method, "POST");
    if (get && !strcmp(url, "/")) { sendPage(s); return; }
    // Other web sites cannot send this header, so they cannot press buttons for the user.
    if (post && !header(req, "X-Panel")) { replyJson(s, "403 Forbidden", "", "{}"); return; }
    if (post && !strcmp(url, "/api/pair")) { pair(s, arg); return; }
    if (strncmp(url, "/api/", 5)) { replyJson(s, "404 Not Found", "", "{}"); return; }
    if (!authorized(req)) { replyJson(s, "401 Unauthorized", "", "{}"); return; }
    if (get && !strcmp(url, "/api/state")) { sendState(s); return; }
    if (!post) { replyJson(s, "404 Not Found", "", "{}"); return; }

    int level;
    BOOL mute, ok = FALSE;
    if (!strcmp(url, "/api/media")) {
        WORD vk = !strcmp(arg, "play") ? VK_MEDIA_PLAY_PAUSE : !strcmp(arg, "next") ? VK_MEDIA_NEXT_TRACK
                : !strcmp(arg, "prev") ? VK_MEDIA_PREV_TRACK : 0;
        ok = vk && mediaKey(vk);
    } else if (!strcmp(url, "/api/vol")) {
        int v = atoi(arg);
        ok = arg[0] >= '0' && arg[0] <= '9' && v <= 100 && volume(v, FALSE, &level, &mute);
    } else if (!strcmp(url, "/api/mute")) ok = volume(-1, TRUE, &level, &mute);
    else if (!strcmp(url, "/api/out")) ok = outputs(NULL, strtoul(arg, NULL, 10));
    else if (!strcmp(url, "/api/open")) {
        WCHAR name[64];
        ok = MultiByteToWideChar(CP_UTF8, 0, arg, -1, name, 64) && openCut(name);
    }
    replyJson(s, ok ? "200 OK" : "500 Failed", "", ok ? "{\"ok\":true}" : "{\"error\":\"failed\"}");
}

static DWORD WINAPI clientThread(LPVOID arg) {
    SOCKET s = (SOCKET)arg;
    char req[8192];
    int n = 0;
    BOOL complete = FALSE;
    ULONGLONG until = GetTickCount64() + 5000;
    DWORD ms = 3000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char *)&ms, sizeof ms);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (char *)&ms, sizeof ms);
    while (n < (int)sizeof req - 1 && GetTickCount64() < until) {
        int k = recv(s, req + n, (int)sizeof req - 1 - n, 0);
        if (k <= 0) break;
        n += k;
        req[n] = 0;
        if (strstr(req, "\r\n\r\n")) { complete = TRUE; break; }
    }
    if (complete) {
        HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        handle(s, req);
        if (SUCCEEDED(hr)) CoUninitialize();
    }
    shutdown(s, SD_SEND);
    closesocket(s);
    InterlockedDecrement(&clients);
    return 0;
}

static BOOL isLocal(ULONG a) { // host byte order; home network addresses only
    return a >> 24 == 127 || a >> 24 == 10 || a >> 20 == 0xAC1 || a >> 16 == 0xC0A8 || a >> 16 == 0xA9FE;
}

static DWORD WINAPI serverThread(LPVOID arg) {
    SOCKET l = (SOCKET)arg;
    for (;;) {
        struct sockaddr_in a;
        int n = sizeof a;
        SOCKET s = accept(l, (struct sockaddr *)&a, &n);
        if (s == INVALID_SOCKET) { Sleep(200); continue; }
        if (!isLocal(ntohl(a.sin_addr.s_addr)) || InterlockedIncrement(&clients) > 16) {
            if (isLocal(ntohl(a.sin_addr.s_addr))) InterlockedDecrement(&clients);
            closesocket(s);
            continue;
        }
        HANDLE t = CreateThread(NULL, 0, clientThread, (LPVOID)s, 0, NULL);
        if (t) CloseHandle(t);
        else { InterlockedDecrement(&clients); closesocket(s); }
    }
    return 0;
}

static BOOL startServer(void) {
    WSADATA w;
    BOOL on = TRUE;
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PORT) };
    if (WSAStartup(MAKEWORD(2, 2), &w)) return FALSE;
    SOCKET l = socket(AF_INET, SOCK_STREAM, 0);
    if (l == INVALID_SOCKET) return FALSE;
    setsockopt(l, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (char *)&on, sizeof on);
    if (bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 16)) { closesocket(l); return FALSE; }
    HANDLE t = CreateThread(NULL, 0, serverThread, (LPVOID)l, 0, NULL);
    if (!t) { closesocket(l); return FALSE; }
    CloseHandle(t);
    return TRUE;
}

// ---------- pairing window ----------
static void addresses(WCHAR *out, size_t cap) {
    ULONG size = 32768;
    IP_ADAPTER_ADDRESSES *all = malloc(size);
    out[0] = 0;
    if (all && GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS, NULL, all, &size) == NO_ERROR)
        for (IP_ADAPTER_ADDRESSES *p = all; p; p = p->Next) {
            if (p->OperStatus != IfOperStatusUp || !p->FirstGatewayAddress || !p->FirstUnicastAddress) continue;
            ULONG ip = ntohl(((struct sockaddr_in *)p->FirstUnicastAddress->Address.lpSockaddr)->sin_addr.s_addr);
            WCHAR line[128];
            if (!isLocal(ip)) continue;
            swprintf(line, 128, L"http://%lu.%lu.%lu.%lu:%d   (%.40ls)\n", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255,
                     PORT, p->FriendlyName);
            if (wcslen(out) + wcslen(line) + 1 < cap) wcscat(out, line);
        }
    free(all);
    if (!out[0]) wcscpy(out, T(L"(Ağ bağlantısı bulunamadı. Wi-Fi'ya bağlanıp yeniden dene.)\n",
                               L"(No network connection found. Connect to Wi-Fi and try again.)\n"));
}

static void showPairing(HWND w) {
    WCHAR addr[600], text[1200];
    unsigned r;
    if (!serverOk) {
        MessageBoxW(w, T(L"Telefon bağlantısı başlatılamadı: 8777 numaralı bağlantı noktası kullanımda olabilir.\n"
                         L"Bilgisayarı yeniden başlatıp tekrar dene.",
                         L"The phone connection could not start: port 8777 may be in use.\n"
                         L"Restart the computer and try again."), L"Masa Paneli", MB_ICONWARNING);
        return;
    }
    if (!randomBytes(&r, sizeof r)) return;
    char code[7];
    sprintf(code, "%06u", r % 1000000);
    EnterCriticalSection(&lock);
    memcpy(pairCode, code, 7);
    pairFails = 0;
    LeaveCriticalSection(&lock);
    addresses(addr, 600);
    swprintf(text, 1200,
             T(L"1. Telefon aynı Wi-Fi ağında olsun.\n2. Telefonun tarayıcısında şu adresi aç:\n\n%ls\n3. Bu kodu gir:   %.3hs %.3hs\n\n"
             L"Telefon bağlanana kadar bu pencereyi kapatma. Kod yalnızca pencere açıkken geçerlidir.",
               L"1. Put the phone on the same Wi-Fi network.\n2. Open this address in the phone's browser:\n\n%ls\n3. Enter this code:   %.3hs %.3hs\n\n"
               L"Keep this window open until the phone is connected. The code only works while it is open."),
             addr, code, code + 3);
    MessageBoxW(w, text, T(L"Telefonu bağla", L"Connect phone"), MB_ICONINFORMATION | MB_SETFOREGROUND);
    EnterCriticalSection(&lock);
    pairCode[0] = 0;
    LeaveCriticalSection(&lock);
}
