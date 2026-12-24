#include "common.h"
#include "js_engine.h"
#include "native_api.h"
#include "host_hooks.h"

#include <windowsx.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <dwmapi.h>
#include <shobjidl.h>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

#include <initguid.h>
#include "WebView2.h"

namespace mt {

static HWND g_hwnd = nullptr;
static HINSTANCE g_inst = nullptr;
static bool g_quitting = false;
static bool g_webviewReady = false;
static bool g_loading = true;
static bool g_quitMessagePosted = false;
static std::wstring g_appRootW;     // directory containing exe (runtime root with renderer/, assets/, js/)
static std::wstring g_exeDirW;
static std::wstring g_userDataW;    // WebView2 cache dir (separate from JS config userData)

// Minimal COM smart pointer (no WRL dependency)
template <typename T>
struct Ptr {
  T* p = nullptr;
  Ptr() = default;
  Ptr(T* x) : p(x) { if (p) p->AddRef(); }
  Ptr(const Ptr& o) : p(o.p) { if (p) p->AddRef(); }
  Ptr(Ptr&& o) noexcept : p(o.p) { o.p = nullptr; }
  Ptr& operator=(Ptr x) { if (x.p) x.p->AddRef(); if (p) p->Release(); p = x.p; return *this; }
  ~Ptr() { if (p) p->Release(); }
  T* get() const { return p; }
  T* operator->() const { return p; }
  T** put() { if (p) p->Release(); p = nullptr; return &p; }
  void reset(T* x = nullptr) { if (x) x->AddRef(); if (p) p->Release(); p = x; }
  T* release() { T* r = p; p = nullptr; return r; }
  explicit operator bool() const { return p != nullptr; }
};

template <typename IFace, const GUID* PIid>
struct HandlerBase : IFace {
  std::atomic<ULONG> ref{1};
  ULONG STDMETHODCALLTYPE AddRef() override { return ref.fetch_add(1) + 1; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = ref.fetch_sub(1) - 1;
    if (r == 0) delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || (PIid && IsEqualIID(riid, *PIid))) {
      *ppv = static_cast<IFace*>(this); AddRef(); return S_OK;
    }
    *ppv = nullptr; return E_NOINTERFACE;
  }
  virtual ~HandlerBase() = default;
};

// Custom scheme registration (pure COM)
class SchemeReg : public ICoreWebView2CustomSchemeRegistration {
 public:
  std::atomic<ULONG> ref{1};
  std::wstring name;
  SchemeReg(const wchar_t* n) : name(n) {}
  virtual ~SchemeReg() = default;
  ULONG STDMETHODCALLTYPE AddRef() override { return ref.fetch_add(1) + 1; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = ref.fetch_sub(1) - 1;
    if (r == 0) delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICoreWebView2CustomSchemeRegistration)) {
      *ppv = static_cast<ICoreWebView2CustomSchemeRegistration*>(this); AddRef(); return S_OK;
    }
    *ppv = nullptr; return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE get_SchemeName(LPWSTR* v) override {
    if (!v) return E_POINTER;
    *v = (LPWSTR)CoTaskMemAlloc((name.size() + 1) * sizeof(wchar_t));
    if (!*v) return E_OUTOFMEMORY;
    memcpy(*v, name.c_str(), (name.size() + 1) * sizeof(wchar_t));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_TreatAsSecure(BOOL* v) override { if (!v) return E_POINTER; *v = TRUE; return S_OK; }
  HRESULT STDMETHODCALLTYPE put_TreatAsSecure(BOOL v) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE GetAllowedOrigins(UINT32* count, LPWSTR** origins) override {
    if (!count || !origins) return E_POINTER;
    *count = 1;
    *origins = (LPWSTR*)CoTaskMemAlloc(sizeof(LPWSTR));
    const wchar_t* a = L"https://matetv.local";
    size_t la = (wcslen(a) + 1) * sizeof(wchar_t);
    (*origins)[0] = (LPWSTR)CoTaskMemAlloc(la); memcpy((*origins)[0], a, la);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetAllowedOrigins(UINT32, LPCWSTR*) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_HasAuthorityComponent(BOOL* v) override { if (!v) return E_POINTER; *v = TRUE; return S_OK; }
  HRESULT STDMETHODCALLTYPE put_HasAuthorityComponent(BOOL v) override { return S_OK; }
};

// Environment options implementing Options (base) + Options4 (CustomSchemeRegistrations)
class EnvOptions : public ICoreWebView2EnvironmentOptions, public ICoreWebView2EnvironmentOptions4 {
 public:
  std::atomic<ULONG> ref{1};
  // --no-sandbox: required on Windows environments whose security policy blocks
  // WebView2 child-process sandbox (otherwise navigation fails with status=9 /
  // controller creation 0x80080005). Renderer still has no Node and reaches the
  // host only through the window.desktop whitelist.
  std::wstring browserArgs = L"--no-sandbox --no-proxy-server --force-device-scale-factor=1 --disable-features=CalculateNativeWinOcclusion --disable-background-timer-throttling --disable-backgrounding-occluded-windows";
  SchemeReg* wp = new SchemeReg(L"matetv-wallpaper");
  SchemeReg* ic = new SchemeReg(L"matetv-icon");

  EnvOptions() {}
  virtual ~EnvOptions() { wp->Release(); ic->Release(); }

  ULONG STDMETHODCALLTYPE AddRef() override { return ref.fetch_add(1) + 1; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = ref.fetch_sub(1) - 1;
    if (r == 0) delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICoreWebView2EnvironmentOptions)) {
      *ppv = static_cast<ICoreWebView2EnvironmentOptions*>(this); AddRef(); return S_OK;
    }
    if (IsEqualIID(riid, IID_ICoreWebView2EnvironmentOptions4)) {
      *ppv = static_cast<ICoreWebView2EnvironmentOptions4*>(this); AddRef(); return S_OK;
    }
    *ppv = nullptr; return E_NOINTERFACE;
  }
  // Options base. Unset string options MUST return nullptr (not L""), otherwise
  // WebView2Loader rejects empty TargetCompatibleBrowserVersion/Language with E_INVALIDARG.
  HRESULT STDMETHODCALLTYPE get_AdditionalBrowserArguments(LPWSTR* v) override {
    if (!v) return E_POINTER;
    *v = (LPWSTR)CoTaskMemAlloc((browserArgs.size() + 1) * sizeof(wchar_t));
    if (!*v) return E_OUTOFMEMORY;
    memcpy(*v, browserArgs.c_str(), (browserArgs.size() + 1) * sizeof(wchar_t)); return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_AdditionalBrowserArguments(LPCWSTR v) override { browserArgs = v ? v : L""; return S_OK; }
  HRESULT STDMETHODCALLTYPE get_Language(LPWSTR* v) override { if (!v) return E_POINTER; *v = nullptr; return S_OK; }
  HRESULT STDMETHODCALLTYPE put_Language(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_TargetCompatibleBrowserVersion(LPWSTR* v) override {
    if (!v) return E_POINTER;
    const wchar_t* ver = L"158.0.4370.26"; // must be a valid version string (SDK default), never nullptr/L""
    size_t n = wcslen(ver);
    *v = (LPWSTR)CoTaskMemAlloc((n + 1) * sizeof(wchar_t));
    if (!*v) return E_OUTOFMEMORY;
    memcpy(*v, ver, (n + 1) * sizeof(wchar_t));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* v) override { if (!v) return E_POINTER; *v = FALSE; return S_OK; }
  HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL v) override { return S_OK; }
  // Options4
  HRESULT STDMETHODCALLTYPE GetCustomSchemeRegistrations(UINT32* count, ICoreWebView2CustomSchemeRegistration*** regs) override {
    if (!count || !regs) return E_POINTER;
    *count = 2;
    *regs = (ICoreWebView2CustomSchemeRegistration**)CoTaskMemAlloc(sizeof(ICoreWebView2CustomSchemeRegistration*) * 2);
    (*regs)[0] = wp; wp->AddRef();
    (*regs)[1] = ic; ic->AddRef();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetCustomSchemeRegistrations(UINT32, ICoreWebView2CustomSchemeRegistration**) override { return S_OK; }
};

// File stream over a bounded byte range of a file (supports lazy sequential reads for video)
class FileRangeStream : public IStream {
 public:
  std::atomic<ULONG> ref{1};
  HANDLE hFile = nullptr;
  uint64_t base = 0, cur = 0, length = 0;

  FileRangeStream(const std::wstring& path, uint64_t start, uint64_t len) {
    hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) hFile = nullptr;
    base = start; cur = start; length = len;
    if (hFile) {
      LARGE_INTEGER li{}; li.QuadPart = (LONGLONG)start;
      SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN);
    }
  }
  virtual ~FileRangeStream() { if (hFile) CloseHandle(hFile); }

  ULONG STDMETHODCALLTYPE AddRef() override { return ref.fetch_add(1) + 1; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = ref.fetch_sub(1) - 1; if (r == 0) delete this; return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IStream) || IsEqualIID(riid, IID_ISequentialStream)) {
      *ppv = static_cast<IStream*>(this); AddRef(); return S_OK;
    }
    *ppv = nullptr; return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* pcbRead) override {
    if (!pcbRead) return STG_E_INVALIDPOINTER;
    *pcbRead = 0;
    if (!hFile || !pv) return S_FALSE;
    uint64_t consumed = cur - base;
    uint64_t remain = consumed < length ? (length - consumed) : 0;
    DWORD toRead = (DWORD)(cb > remain ? remain : cb);
    if (toRead == 0) return S_FALSE;
    DWORD rd = 0;
    if (!ReadFile(hFile, pv, toRead, &rd, nullptr)) return STG_E_READFAULT;
    cur += rd;
    *pcbRead = rd;
    return rd == cb ? S_OK : S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_CANTSAVE; }
  HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* posOut) override {
    uint64_t consumed = cur - base;
    int64_t next = 0;
    if (origin == STREAM_SEEK_SET) next = (int64_t)move.QuadPart;
    else if (origin == STREAM_SEEK_CUR) next = (int64_t)consumed + move.QuadPart;
    else if (origin == STREAM_SEEK_END) next = (int64_t)length + move.QuadPart;
    if (next < 0) return STG_E_INVALIDFUNCTION;
    consumed = (uint64_t)next > length ? length : (uint64_t)next;
    cur = base + consumed;
    LARGE_INTEGER absPos{}; absPos.QuadPart = (LONGLONG)cur;
    LARGE_INTEGER newPtr{};
    if (!SetFilePointerEx(hFile, absPos, &newPtr, FILE_BEGIN)) return STG_E_CANTSAVE;
    if (posOut) posOut->QuadPart = consumed;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_CANTSAVE; }
  HRESULT STDMETHODCALLTYPE CopyTo(IStream* pstm, ULARGE_INTEGER cb, ULARGE_INTEGER* read, ULARGE_INTEGER* written) override {
    if (read) read->QuadPart = 0;
    if (written) written->QuadPart = 0;
    std::vector<char> tmp(65536);
    ULARGE_INTEGER total = {};
    ULARGE_INTEGER remain = cb;
    while (remain.QuadPart > 0) {
      ULONG chunk = (ULONG)std::min<uint64_t>(tmp.size(), remain.QuadPart);
      ULONG r = 0;
      HRESULT hr = Read(tmp.data(), chunk, &r);
      if (r > 0) {
        ULONG w = 0;
        HRESULT hrW = pstm->Write(tmp.data(), r, &w);
        written->QuadPart += w;
        if (FAILED(hrW) || w != r) break;
      }
      total.QuadPart += r; remain.QuadPart -= r;
      if (FAILED(hr) || r == 0) break;
    }
    if (read) read->QuadPart = total.QuadPart;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE Revert() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INSUFFICIENTMEMORY; }
  HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INSUFFICIENTMEMORY; }
  HRESULT STDMETHODCALLTYPE Stat(STATSTG* pstatstg, DWORD) override {
    if (!pstatstg) return STG_E_INVALIDPOINTER;
    memset(pstatstg, 0, sizeof(STATSTG));
    pstatstg->type = STGTY_STREAM;
    pstatstg->cbSize.QuadPart = length;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Clone(IStream** ppstm) override {
    if (!ppstm) return STG_E_INVALIDPOINTER;
    wchar_t path[MAX_PATH]{}; DWORD n = GetFinalPathNameByHandleW(hFile, path, MAX_PATH, FILE_NAME_NORMALIZED);
    std::wstring wp = (n > 4) ? std::wstring(path + 4, n - 4) : std::wstring();
    auto* s = new FileRangeStream(wp, base, length);
    LARGE_INTEGER off{}; off.QuadPart = (LONGLONG)(cur - base);
    s->Seek(off, STREAM_SEEK_SET, nullptr);
    *ppstm = s;
    return S_OK;
  }
};

static uint64_t getFileSizeW(const std::wstring& p) {
  HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return 0;
  LARGE_INTEGER sz{}; GetFileSizeEx(h, &sz); CloseHandle(h);
  return (uint64_t)(sz.QuadPart > 0 ? sz.QuadPart : 0);
}

// Globals for WebView2
static ICoreWebView2Environment* g_envRaw = nullptr;
static Ptr<ICoreWebView2Controller> g_controller;
static Ptr<ICoreWebView2> g_webview;
static Ptr<ICoreWebView2_3> g_webview3;
static std::string g_appRootUtf8;

std::string getAppRootUtf8() { return g_appRootUtf8; }
bool isHostQuitting() { return g_quitting; }

static void updateBounds() {
  if (!g_controller || !g_hwnd) return;
  RECT rc{}; GetClientRect(g_hwnd, &rc);
  if (rc.right <= 0 || rc.bottom <= 0) {
    rc.right = hostGetDisplayWidth(); rc.bottom = hostGetDisplayHeight();
  }
  g_controller->put_Bounds(rc);
}

static std::vector<std::string> g_pendingWebMsgs;
void hostPostToWeb(const std::string& jsonStr) {
  if (!g_webview || g_loading) { g_pendingWebMsgs.push_back(jsonStr); return; }
  std::wstring w = utf8ToWide(jsonStr);
  g_webview->PostWebMessageAsString(w.c_str());
}
static void flushPendingWebMsgs() {
  for (const auto& m : g_pendingWebMsgs) {
    std::wstring w = utf8ToWide(m);
    if (g_webview) g_webview->PostWebMessageAsString(w.c_str());
  }
  g_pendingWebMsgs.clear();
}

bool hostIsLoading() { return g_loading; }
int hostGetDisplayWidth() {
  MONITORINFO mi{sizeof(mi)};
  if (GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return mi.rcMonitor.right - mi.rcMonitor.left;
  return GetSystemMetrics(SM_CXSCREEN);
}
int hostGetDisplayHeight() {
  MONITORINFO mi{sizeof(mi)};
  if (GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return mi.rcMonitor.bottom - mi.rcMonitor.top;
  return GetSystemMetrics(SM_CYSCREEN);
}
int hostGetWorkAreaHeight() {
  MONITORINFO mi{sizeof(mi)};
  if (GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return mi.rcWork.bottom - mi.rcWork.top;
  return GetSystemMetrics(SM_CYSCREEN);
}
bool hostIsFullscreenMode() { return true; }

void hostMinimizeWindow() {
  HWND w = g_hwnd;
  if (!w) return;
  ShowWindow(w, SW_MINIMIZE);
}
void hostRestoreWindow(bool focus) {
  HWND w = g_hwnd;
  if (!w) return;
  int cw = hostGetDisplayWidth(), ch = hostGetDisplayHeight();
  ShowWindow(w, SW_RESTORE);
  SetWindowPos(w, HWND_BOTTOM, 0, 0, cw, ch, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  updateBounds();
  if (focus) {
    SetForegroundWindow(w);
    SetFocus(w);
  } else {
    SetWindowPos(w, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
  }
  JSValue a = JS_NewStringLen(g_js->ctx, "show", 4);
  g_js->callGlobal("__onWindowEvent", 1, &a);
  JS_FreeValue(g_js->ctx, a);
}
void hostShowWindow() { hostRestoreWindow(false); }

void hostQuitNow() {
  if (g_quitting) return;
  g_quitting = true;
  UnregisterHotKey(g_hwnd, 1);
  UnregisterHotKey(g_hwnd, 2);
  // Remove tray icon
  NOTIFYICONDATAW nid{}; nid.cbSize = sizeof(nid); nid.hWnd = g_hwnd; nid.uID = 1;
  Shell_NotifyIconW(NIM_DELETE, &nid);
  // Close WebView2 controller first so renderer terminates cleanly
  g_webview.reset(); g_webview3.reset();
  if (g_controller) { g_controller->Close(); g_controller.reset(); }
  if (g_envRaw) { g_envRaw->Release(); g_envRaw = nullptr; }
  PostQuitMessage(0);
  PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
}

// Helpers for JS strings from WebView2 callback
static void freeTaskMemStr(LPWSTR s) { if (s) CoTaskMemFree(s); }

static std::string urlDecode(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%' && i + 2 < s.size()) {
      auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
      };
      int h1 = hex(s[i + 1]), h2 = hex(s[i + 2]);
      if (h1 >= 0 && h2 >= 0) { out.push_back((char)(h1 * 16 + h2)); i += 2; continue; }
    }
    out.push_back(s[i] == '+' ? ' ' : s[i]);
  }
  return out;
}

static std::string queryParamP(const std::string& uri) {
  size_t q = uri.find('?');
  if (q == std::string::npos) return "";
  std::string qs = uri.substr(q + 1);
  size_t pos = 0;
  while (pos < qs.size()) {
    size_t amp = qs.find('&', pos);
    if (amp == std::string::npos) amp = qs.size();
    std::string pair = qs.substr(pos, amp - pos);
    size_t eq = pair.find('=');
    if (eq != std::string::npos && pair.substr(0, eq) == "p") return urlDecode(pair.substr(eq + 1));
    pos = amp + 1;
  }
  return "";
}

// JS resource policy hook: global __resourcePath(kind(1=wallpaper,2=icon), pathParam) -> { file, contentType, cacheControl, allowCors } | null
static JSValue invokeResourcePolicy(int kind, const std::string& pParam) {
  JSValue global = JS_GetGlobalObject(g_js->ctx);
  JSValue fn = JS_GetPropertyStr(g_js->ctx, global, "__resourcePath");
  JSValue res = JS_UNDEFINED;
  if (JS_IsFunction(g_js->ctx, fn)) {
    JSValue a[2] = {JS_NewInt32(g_js->ctx, kind), JS_NewStringLen(g_js->ctx, pParam.c_str(), pParam.size())};
    res = JS_Call(g_js->ctx, fn, JS_UNDEFINED, 2, a);
    JS_FreeValue(g_js->ctx, a[0]); JS_FreeValue(g_js->ctx, a[1]);
  }
  JS_FreeValue(g_js->ctx, fn); JS_FreeValue(g_js->ctx, global);
  return res;
}

static JSValue objProp(JSContext* c, JSValueConst obj, const char* key) {
  return JS_GetPropertyStr(c, obj, key);
}
static std::string propStr(JSValueConst obj, const char* key) {
  JSValue v = objProp(g_js->ctx, obj, key);
  const char* s = JS_IsUndefined(v) || JS_IsNull(v) ? nullptr : JS_ToCString(g_js->ctx, v);
  std::string r = s ? s : "";
  if (s) JS_FreeCString(g_js->ctx, s);
  JS_FreeValue(g_js->ctx, v);
  return r;
}

static const GUID IID_WebResH = IID_ICoreWebView2WebResourceRequestedEventHandler;
class WebResHandler : public HandlerBase<ICoreWebView2WebResourceRequestedEventHandler, &IID_WebResH> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) override {
    if (!args || !g_envRaw) return S_OK;
    Ptr<ICoreWebView2WebResourceRequest> req;
    if (FAILED(args->get_Request(req.put())) || !req) return S_OK;
    LPWSTR uriW = nullptr; req->get_Uri(&uriW);
    std::string uri = uriW ? wideToUtf8(uriW) : "";
    freeTaskMemStr(uriW);

    bool isWp = uri.rfind("matetv-wallpaper:", 0) == 0;
    int kind = isWp ? 1 : 2;
    std::string pParam = queryParamP(uri);
    JSValue policy = invokeResourcePolicy(kind, pParam);
    if (JS_IsException(policy)) {
      g_js->reportError(policy);
      JS_FreeValue(g_js->ctx, policy);
      policy = JS_NULL;
    }
    int status = 403;
    std::string file, contentType = isWp ? "" : "image/png", cacheControl = isWp ? "no-cache" : "public, max-age=31536000, immutable";
    bool cors = true;
    if (JS_IsObject(policy)) {
      std::string f = propStr(policy, "file");
      if (!f.empty()) {
        file = f;
        std::string ct = propStr(policy, "contentType");
        if (!ct.empty()) contentType = ct;
        status = 200;
      } else {
        std::string r = propStr(policy, "reason");
        status = r == "notfound" ? 404 : 403;
      }
    }
    JS_FreeValue(g_js->ctx, policy);

    if (status != 200 || file.empty()) {
      std::string reason = status == 403 ? "forbidden" : (status == 404 ? "not found" : "error");
      std::vector<uint8_t> body(reason.begin(), reason.end());
      IStream* st = SHCreateMemStream(body.data(), (UINT)body.size());
      Ptr<ICoreWebView2WebResourceResponse> resp;
      std::wstring rw = utf8ToWide(reason); g_envRaw->CreateWebResourceResponse(st, status, rw.c_str(), L"", resp.put());
      if (st) st->Release();
      if (resp) args->put_Response(resp.get());
      return S_OK;
    }

    uint64_t total = getFileSizeW(utf8ToWide(file));
    uint64_t rangeStart = 0, rangeEnd = total ? total - 1 : 0;
    int respStatus = 200;
    std::string contentRange;

    Ptr<ICoreWebView2HttpRequestHeaders> rh;
    if (SUCCEEDED(req->get_Headers(rh.put())) && rh) {
      LPWSTR rangeVal = nullptr;
      if (SUCCEEDED(rh->GetHeader(L"Range", &rangeVal)) && rangeVal) {
        std::string rv = wideToUtf8(rangeVal);
        if (rv.rfind("bytes=", 0) == 0) {
          std::string spec = rv.substr(6);
          size_t dash = spec.find('-');
          if (dash != std::string::npos) {
            uint64_t s = (uint64_t)_strtoui64(spec.substr(0, dash).c_str(), nullptr, 10);
            uint64_t e = (dash + 1 < spec.size()) ? (uint64_t)_strtoui64(spec.substr(dash + 1).c_str(), nullptr, 10) : (total - 1);
            if (s <= e && s < total) { rangeStart = s; rangeEnd = e; respStatus = 206; contentRange = "bytes " + std::to_string(s) + "-" + std::to_string(e) + "/" + std::to_string(total); }
          }
        }
        freeTaskMemStr(rangeVal);
      }
    }

    uint64_t len = rangeEnd >= rangeStart ? (rangeEnd - rangeStart + 1) : 0;
    if (len == 0) len = 1;
    auto* stream = new FileRangeStream(utf8ToWide(file), rangeStart, len);
    std::string headers = "Content-Type: " + (contentType.empty() ? "application/octet-stream" : contentType)
        + "\r\nAccept-Ranges: bytes\r\nCache-Control: " + cacheControl;
    if (cors) headers += "\r\nAccess-Control-Allow-Origin: *";
    if (!contentRange.empty()) headers += "\r\nContent-Range: " + contentRange;
    std::wstring hw = utf8ToWide(headers);
    std::wstring reasonW = respStatus == 206 ? L"Partial Content" : L"OK";
    Ptr<ICoreWebView2WebResourceResponse> resp;
    g_envRaw->CreateWebResourceResponse(stream, respStatus, reasonW.c_str(), hw.c_str(), resp.put());
    stream->Release();
    if (resp) args->put_Response(resp.get());
    return S_OK;
  }
};


// Automated visual/IPC verification hook (active only when MATE_VERIFY_SHOT is set)
static std::wstring g_verifyShotPath;

static void writeUtf8File(const std::wstring& path, const std::string& content) {
  FILE* f = _wfopen(path.c_str(), L"wb");
  if (f) { fwrite(content.data(), 1, content.size(), f); fclose(f); }
}

class ExecScriptDone : public HandlerBase<ICoreWebView2ExecuteScriptCompletedHandler, nullptr> {
 public:
  explicit ExecScriptDone(const std::wstring& outPath) : out_(outPath) { iid_ = IID_ICoreWebView2ExecuteScriptCompletedHandler; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, iid_)) { *ppv = this; AddRef(); return S_OK; }
    *ppv = nullptr; return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT, LPCWSTR resultJson) override {
    std::string j = resultJson ? wideToUtf8(resultJson) : "";
    logLine("[verify] dom report: " + j);
    writeUtf8File(out_, j);
    if (std::getenv("MATE_VERIFY_EXIT")) hostQuitNow();
    return S_OK;
  }
 private:
  std::wstring out_;
  GUID iid_;
};

class CaptureDone : public HandlerBase<ICoreWebView2CapturePreviewCompletedHandler, nullptr> {
 public:
  explicit CaptureDone(std::wstring outPath) : out_(std::move(outPath)) { iid_ = IID_ICoreWebView2CapturePreviewCompletedHandler; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, iid_)) { *ppv = this; AddRef(); return S_OK; }
    *ppv = nullptr; return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr) override {
    logLine("[verify] capture preview hr=" + std::to_string(hr));
    // Actually run DOM script after screenshot is saved
    std::wstring domOut = out_ + L".json";
    const wchar_t script[] = LR"JS((function() {
      try {
        const imgs = Array.from(document.querySelectorAll('img'));
        const homeRow = document.getElementById('home-row');
        return JSON.stringify({
          dpr: window.devicePixelRatio,
          inner: [window.innerWidth, window.innerHeight],
          apiType: typeof window.desktop,
          imgsTotal: imgs.length,
          imgsLoaded: imgs.filter(i => i.complete && i.naturalWidth > 0).length,
          homeCards: homeRow ? homeRow.children.length : -1,
          bodyBg: getComputedStyle(document.body).backgroundColor,
          firstCardRect: homeRow && homeRow.children[0] ? homeRow.children[0].getBoundingClientRect().toJSON() : null
        });
      } catch (e) {
        return JSON.stringify({ error: String(e && (e.stack || e.message)) });
      }
    })())JS";
    g_webview->ExecuteScript(script, new ExecScriptDone(domOut));
    return S_OK;
  }
 private:
  std::wstring out_;
  GUID iid_;
};

static void runVerifyCapture() {
  if (!g_webview) return;
  if (g_verifyShotPath.empty()) {
    char p[MAX_PATH]{}; GetEnvironmentVariableA("MATE_VERIFY_SHOT", p, MAX_PATH);
    if (p[0]) g_verifyShotPath = utf8ToWide(p);
  }
  IStream* st = nullptr;
  HRESULT hr = SHCreateStreamOnFileW(g_verifyShotPath.c_str(), STGM_CREATE | STGM_READWRITE | STGM_SHARE_DENY_NONE, &st);
  logLine("[verify] SHCreateStreamOnFile hr=" + std::to_string(hr));
  if (FAILED(hr) || !st) {
    logLine("[verify] cannot create shot stream");
    if (std::getenv("MATE_VERIFY_EXIT")) { hostQuitNow(); }
    return;
  }
  g_webview->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_PNG, st, new CaptureDone(g_verifyShotPath));
  st->Release();
}

// WebMessage handler from page bridge
static const GUID IID_WebMsgH = IID_ICoreWebView2WebMessageReceivedEventHandler;
class WebMsgHandler : public HandlerBase<ICoreWebView2WebMessageReceivedEventHandler, &IID_WebMsgH> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) override {
    if (!args) return S_OK;
    LPWSTR srcW = nullptr; args->get_Source(&srcW);
    std::string src = srcW ? wideToUtf8(srcW) : "";
    freeTaskMemStr(srcW);
    if (src.rfind("https://matetv.local/", 0) != 0) {
      logLine("[ipc] rejected message from " + src);
      return S_OK;
    }
    LPWSTR jsonW = nullptr;
    if (FAILED(args->get_WebMessageAsJson(&jsonW)) || !jsonW) { freeTaskMemStr(jsonW); return S_OK; }
    std::string jsonUtf8 = wideToUtf8(jsonW);
    freeTaskMemStr(jsonW);
    JSValue arg = JS_NewStringLen(g_js->ctx, jsonUtf8.c_str(), jsonUtf8.size());
    g_js->callGlobal("__onWebMessage", 1, &arg);
    JS_FreeValue(g_js->ctx, arg);
    return S_OK;
  }
};

static const GUID IID_PermH = IID_ICoreWebView2PermissionRequestedEventHandler;
class PermissionHandler : public HandlerBase<ICoreWebView2PermissionRequestedEventHandler, &IID_PermH> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) override {
    if (!args) return S_OK;
    COREWEBVIEW2_PERMISSION_KIND kind;
    args->get_PermissionKind(&kind);
    LPWSTR uri = nullptr; args->get_Uri(&uri);
    std::string u = uri ? wideToUtf8(uri) : "";
    freeTaskMemStr(uri);
    if (u.rfind("https://matetv.local/", 0) == 0 &&
        (kind == COREWEBVIEW2_PERMISSION_KIND_CLIPBOARD_READ)) {
      args->put_State(COREWEBVIEW2_PERMISSION_STATE_ALLOW);
    } else {
      args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
    }
    return S_OK;
  }
};

static void callJsVoidStr(const char* name, const std::string& argStr) {
  JSValue a = JS_NewStringLen(g_js->ctx, argStr.c_str(), argStr.size());
  g_js->callGlobal(name, 1, &a);
  JS_FreeValue(g_js->ctx, a);
}

static const GUID IID_NavH = IID_ICoreWebView2NavigationCompletedEventHandler;
class NavigationCompletedHandler : public HandlerBase<ICoreWebView2NavigationCompletedEventHandler, &IID_NavH> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) override {
    BOOL isSuccess = FALSE;
    if (args) args->get_IsSuccess(&isSuccess);
    if (!isSuccess) {
      COREWEBVIEW2_WEB_ERROR_STATUS st{};
      if (args) args->get_WebErrorStatus(&st);
      UINT64 navId = 0; args->get_NavigationId(&navId); logLine("[webview] navigation failed navId=" + std::to_string(navId) + " status=" + std::to_string((int)st));
      g_loading = false;
      callJsVoidStr("__onPageLoadFailed", std::to_string((int)st));
      return S_OK;
    }
    logLine("[webview] navigation completed");
    g_loading = false;
    flushPendingWebMsgs();
    g_js->callGlobal("__onNavigationCompleted", 0, nullptr);
    static bool verifyScheduled = false;
    if (!verifyScheduled && GetEnvironmentVariableA("MATE_VERIFY_SHOT", nullptr, 0)) {
      verifyScheduled = true;
      char p[MAX_PATH]{}; GetEnvironmentVariableA("MATE_VERIFY_SHOT", p, MAX_PATH);
      g_verifyShotPath = utf8ToWide(p);
      SetTimer(g_hwnd, 0x7202, 3500, nullptr);
    }
    return S_OK;
  }
};

static const GUID IID_CtrlH = IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler;
class ControllerCompleted : public HandlerBase<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, &IID_CtrlH> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* created) override {
    if (FAILED(result) || !created) {
      logLine("[webview] controller creation failed hr=" + std::to_string(result));
      return S_OK;
    }
    g_controller.reset(created);
    Ptr<ICoreWebView2> wv;
    created->get_CoreWebView2(wv.put());
    g_webview.reset(wv.get());
    if (g_webview) {
      Ptr<ICoreWebView2_3> wv3;
      g_webview->QueryInterface(IID_ICoreWebView2_3, (void**)wv3.put());
      if (wv3) {
        HRESULT hrMap = wv3->SetVirtualHostNameToFolderMapping(L"matetv.local", (g_appRootW + L"\\renderer").c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW); logLine("[webview] SetVirtualHostNameToFolderMapping hr=" + std::to_string(hrMap));
        g_webview3.reset(wv3.get());
      }
      Ptr<ICoreWebView2Settings> settings;
      if (SUCCEEDED(g_webview->get_Settings(settings.put())) && settings) {
        settings->put_IsScriptEnabled(TRUE);
        settings->put_AreDefaultScriptDialogsEnabled(TRUE);
        settings->put_IsWebMessageEnabled(TRUE);
        settings->put_IsStatusBarEnabled(FALSE);
        settings->put_AreDefaultContextMenusEnabled(TRUE);
        settings->put_AreDevToolsEnabled(TRUE);
      }
    }
    Ptr<ICoreWebView2Controller3> ctrl3;
    g_controller->QueryInterface(IID_ICoreWebView2Controller3, (void**)ctrl3.put());
    if (ctrl3) {
      ctrl3->put_ShouldDetectMonitorScaleChanges(FALSE);
      ctrl3->put_RasterizationScale(1.0);
    }
    updateBounds();
    g_controller->put_IsVisible(TRUE);

    if (g_webview) {
      EventRegistrationToken tok{};
      g_webview->add_WebResourceRequested(new WebResHandler(), &tok);
      g_webview->AddWebResourceRequestedFilter(L"matetv-wallpaper://*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
      g_webview->AddWebResourceRequestedFilter(L"matetv-icon://*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
      g_webview->add_WebMessageReceived(new WebMsgHandler(), &tok);
      g_webview->add_PermissionRequested(new PermissionHandler(), &tok);
      g_webview->add_NavigationCompleted(new NavigationCompletedHandler(), &tok);

      std::string bridgePath = g_appRootUtf8 + "\\js\\bridge.js";
      FILE* f = fopen(bridgePath.c_str(), "rb");
      if (f) {
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        std::string code(sz > 0 ? sz : 0, '\0');
        if (sz > 0) fread(code.data(), 1, (size_t)sz, f);
        fclose(f);
        std::wstring wcode = utf8ToWide(code);
        g_webview->AddScriptToExecuteOnDocumentCreated(wcode.c_str(), nullptr);
      } else {
        logLine("[webview] bridge.js missing!");
      }
      g_webview->Navigate(L"https://matetv.local/index.html");
      if (GetEnvironmentVariableA("MATE_VERIFY_SHOT", nullptr, 0)) {
        SetTimer(g_hwnd, 0x7202, 6000, nullptr);
        SetTimer(g_hwnd, 0x7209, 20000, nullptr);
      }
      g_webviewReady = true;
    }
    return S_OK;
  }
};

static const GUID IID_EnvH = IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler;
class EnvironmentCompleted : public HandlerBase<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, &IID_EnvH> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment* env) override {
    if (FAILED(result) || !env) {
      logLine("[webview] environment creation failed hr=" + std::to_string(result));
      MessageBoxW(g_hwnd, L"WebView2 运行时初始化失败，请安装或修复 Microsoft Edge WebView2 Runtime。", L"MateTV Desktop", MB_ICONERROR | MB_OK);
      hostQuitNow();
      return S_OK;
    }
    g_envRaw = env; g_envRaw->AddRef();
    env->CreateCoreWebView2Controller(g_hwnd, new ControllerCompleted());
    return S_OK;
  }
};

using CreateEnvWithOptionsFn = HRESULT (STDAPICALLTYPE*)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
static HMODULE g_loaderDll = nullptr;

static void initWebView2() {
  if (!g_loaderDll) {
    g_loaderDll = LoadLibraryW(L"WebView2Loader.dll");
    if (!g_loaderDll) g_loaderDll = LoadLibraryW((g_appRootW + L"\\WebView2Loader.dll").c_str());
  }
  if (!g_loaderDll) { logLine("[webview] WebView2Loader.dll not found"); hostQuitNow(); return; }
  auto createFn = (CreateEnvWithOptionsFn)GetProcAddress(g_loaderDll, "CreateCoreWebView2EnvironmentWithOptions");
  if (!createFn) { logLine("[webview] export missing"); hostQuitNow(); return; }
  Ptr<ICoreWebView2EnvironmentOptions> opts;
  opts.reset(new EnvOptions());
  HRESULT hr = createFn(nullptr, (g_userDataW + L"\\webview2").c_str(), opts.get(), new EnvironmentCompleted());
  if (FAILED(hr)) { char b[32]; snprintf(b, 32, "0x%08X", (unsigned)hr); logLine(std::string("[webview] CreateCoreWebView2EnvironmentWithOptions failed hr=") + b); hostQuitNow(); }
}

// Tray & native menu & window messages
static HICON g_trayIcon = nullptr;
static void updateTray() {
  if (!g_hwnd) return;
  if (!g_trayIcon) {
    std::wstring ico = g_appRootW + L"\\assets\\tray.ico";
    g_trayIcon = (HICON)LoadImageW(nullptr, ico.c_str(), IMAGE_ICON, 32, 32, LR_LOADFROMFILE);
  }
  NOTIFYICONDATAW nid{}; nid.cbSize = sizeof(nid); nid.hWnd = g_hwnd; nid.uID = 1;
  nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP; nid.uCallbackMessage = WM_APP + 1;
  nid.hIcon = g_trayIcon;
  wcscpy_s(nid.szTip, L"MateTV Desktop");
  Shell_NotifyIconW(NIM_ADD, &nid);
}

static JSValue jsTrayPopup(JSContext* c, JSValueConst, int argc, JSValueConst* argv) {
  if (argc < 1 || !JS_IsArray(c, argv[0])) return JS_NewInt32(c, 0);
  HMENU menu = CreatePopupMenu();
  uint32_t idx = 0;
  for (;;) {
    JSValue item = JS_GetPropertyUint32(c, argv[0], idx);
    if (JS_IsUndefined(item)) { JS_FreeValue(c, item); break; }
    JSValue sepV = JS_GetPropertyStr(c, item, "sep");
    JSValue labelV = JS_GetPropertyStr(c, item, "label");
    JSValue chkV = JS_GetPropertyStr(c, item, "checked");
    bool isSep = JS_ToBool(c, sepV);
    bool checked = JS_ToBool(c, chkV);
    const char* ls = JS_IsUndefined(labelV) ? "" : JS_ToCString(c, labelV);
    if (isSep) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    else {
      UINT flags = MF_STRING | (checked ? MF_CHECKED : 0);
      std::wstring lw = utf8ToWide(ls ? ls : "");
      AppendMenuW(menu, flags, 1000 + (UINT)idx, lw.c_str());
    }
    if (ls) JS_FreeCString(c, ls);
    JS_FreeValue(c, sepV); JS_FreeValue(c, labelV); JS_FreeValue(c, chkV); JS_FreeValue(c, item);
    idx++;
  }
  SetForegroundWindow(g_hwnd);
  POINT pt{}; GetCursorPos(&pt);
  UINT cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, g_hwnd, nullptr);
  PostMessageW(g_hwnd, WM_NULL, 0, 0);
  DestroyMenu(menu);
  return JS_NewInt32(c, cmd >= 1000 ? (int)(cmd - 1000) : -1);
}

// ActivateRunningWindow post-delay for main.js setTimeout(sendToBottom, 500) handled in JS timers

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_ERASEBKGND:
      return 1;
    case WM_TIMER:
      if (wp == 0x7101 && g_js) { g_js->pumpTimers(); return 0; }
      if (wp == 0x7202) { KillTimer(hwnd, 0x7202); runVerifyCapture(); return 0; }
      if (wp == 0x7209) { KillTimer(hwnd, 0x7209); logLine("[verify] hard exit timer fired"); hostQuitNow(); return 0; }
      return 0;
    case WM_APP_JS_PUMP:
      if (g_js) g_js->pumpFromMainThread();
      return 0;
    case WM_SIZE:
      updateBounds();
      return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
      // Desktop window never covers other apps: sink immediately on focus/blur
      {
        HWND self = hwnd;
        SetWindowPos(self, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
      }
      if (g_js) {
        const char* ev = msg == WM_SETFOCUS ? "focus" : "blur";
        JSValue a = JS_NewStringLen(g_js->ctx, ev, (int)strlen(ev));
        g_js->callGlobal("__onWindowEvent", 1, &a);
        JS_FreeValue(g_js->ctx, a);
      }
      return 0;
    case WM_CLOSE:
      if (!g_quitting) { hostMinimizeWindow(); return 0; }
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      if (!g_quitMessagePosted) { g_quitMessagePosted = true; PostQuitMessage(0); }
      return 0;
    case WM_HOTKEY:
      if (g_js) {
        char buf[32]; snprintf(buf, sizeof(buf), "%u", (unsigned)wp);
        callJsVoidStr("__onHotkey", buf);
      }
      return 0;
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
      if (g_js) callJsVoidStr("__onWindowEvent", "display-change");
      return 0;
    case WM_POWERBROADCAST:
      if (wp == PBT_APMRESUMEAUTOMATIC && g_js) callJsVoidStr("__onWindowEvent", "resume");
      return TRUE;
    case WM_APP + 1: // tray callback
      if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU || lp == WM_LBUTTONDBLCLK) {
        if (g_js) callJsVoidStr("__onTrayClick", "right");
      } else if (lp == WM_LBUTTONUP) {
        if (g_js) callJsVoidStr("__onTrayClick", "left");
      }
      return 0;
    case WM_APP + 2: // second instance signal
      hostRestoreWindow(false);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace mt

using namespace mt;

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int) {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  using SetDpiCtxFn = BOOL (WINAPI*)(HANDLE);
  if (auto fn = (SetDpiCtxFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")) fn((HANDLE)(intptr_t)-4); // -4 = PER_MONITOR_AWARE_V2

  // Single instance lock
  HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\MateTVDesktopWin32HostMutex");
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    HWND prev = FindWindowW(L"MateTVDesktopWnd", nullptr);
    if (prev) PostMessageW(prev, WM_APP + 2, 0, 0);
    return 0;
  }

  g_inst = hInst;
  wchar_t exeBuf[MAX_PATH]{};
  GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
  std::wstring exePath = exeBuf;
  size_t bs = exePath.find_last_of(L'\\');
  g_exeDirW = (bs == std::string::npos) ? L"." : exePath.substr(0, bs);
  g_appRootW = g_exeDirW; // exe placed in app root folder next to renderer/ assets/ js/
  g_appRootUtf8 = wideToUtf8(g_appRootW);

  char localApp[1024];
  GetEnvironmentVariableA("LOCALAPPDATA", localApp, sizeof(localApp));
  g_userDataW = utf8ToWide(localApp) + L"\\MateTVDesktop";
  CreateDirectoryW(g_userDataW.c_str(), nullptr);

  WNDCLASSEXW wc{}; wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc; wc.hInstance = hInst; wc.lpszClassName = L"MateTVDesktopWnd";
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = CreateSolidBrush(RGB(0x0b, 0x0b, 0x16));
  RegisterClassExW(&wc);

  int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
  HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"MateTVDesktopWnd", L"MateTV Desktop", WS_POPUP,
                              0, 0, sw, sh, nullptr, nullptr, hInst, nullptr);
  g_hwnd = hwnd;
  BOOL dontRound = TRUE; // DWMWCP_DONOTROUND == 1
  DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &dontRound, sizeof(dontRound));

  MONITORINFO mi{sizeof(mi)};
  GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
  SetWindowPos(hwnd, HWND_BOTTOM, mi.rcMonitor.left, mi.rcMonitor.top,
               mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
               SWP_NOACTIVATE | SWP_SHOWWINDOW);

  // QuickJS runtime + prelude + host composition root (loads modules asynchronously/synchronously before UI navigation)
  JsEngine engine;
  engine.init(hwnd);
  installNativeApi(&engine);
  JSValue global = JS_GetGlobalObject(engine.ctx);
  JSValue nat = JS_GetPropertyStr(engine.ctx, global, "__native");
  JS_SetPropertyStr(engine.ctx, nat, "trayPopup", JS_NewCFunction(engine.ctx, jsTrayPopup, "trayPopup", 1));
  JS_FreeValue(engine.ctx, nat); JS_FreeValue(engine.ctx, global);

  std::string rootU = g_appRootUtf8;
  auto evalWrappedFile = [&](const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) { logLine("[boot] missing file " + path); return; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    std::string code(sz > 0 ? sz : 0, '\0');
    if (sz > 0) fread(code.data(), 1, (size_t)sz, f);
    fclose(f);
    engine.evalStr("(function(){\n" + code + "\n}).call(globalThis);\n//# sourceURL=" + path, path);
  };
  evalWrappedFile(rootU + "\\js\\prelude.js");
  engine.evalStr("globalThis.__appRoot = " + std::string("\"") + [&]{ std::string s; for (char c : rootU) { if (c=='\\') s += '/'; else s += c; } return s; }() + "\";", "<boot>");
  evalWrappedFile(rootU + "\\js\\main_host.js");
  engine.callGlobal("__startHostApp", 0, nullptr);

  updateTray();
  RegisterHotKey(hwnd, 1, MOD_CONTROL | MOD_ALT, 'M');
  RegisterHotKey(hwnd, 2, MOD_CONTROL | MOD_ALT, 'H');

  initWebView2();

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  // Cleanup on exit path
  g_quitting = true;
  engine.callGlobal("__onShutdown", 0, nullptr);
  cleanupNativeApi();
  engine.shutdown();
  ReleaseMutex(mutex);
  CloseHandle(mutex);
  CoUninitialize();
  return 0;
}
