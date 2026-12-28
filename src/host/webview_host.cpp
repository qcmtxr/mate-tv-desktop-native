#include "webview_host.h"
#include "../bridge/webview_bridge.h"
#include "../common/fs_util.h"
#include "../common/protocol.h"

#include <cstdlib>
#include <cstring>
#include <initguid.h>
#include <shlwapi.h>

namespace mt {

namespace {

// ---------- 自定义协议注册（matetv-wallpaper:// / matetv-icon://） ----------
class SchemeReg : public ICoreWebView2CustomSchemeRegistration {
 public:
  std::atomic<ULONG> ref{1};
  std::wstring name;
  explicit SchemeReg(const wchar_t* n) : name(n) {}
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
      *ppv = static_cast<ICoreWebView2CustomSchemeRegistration*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE get_SchemeName(LPWSTR* v) override {
    if (!v) return E_POINTER;
    *v = (LPWSTR)CoTaskMemAlloc((name.size() + 1) * sizeof(wchar_t));
    if (!*v) return E_OUTOFMEMORY;
    memcpy(*v, name.c_str(), (name.size() + 1) * sizeof(wchar_t));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_TreatAsSecure(BOOL* v) override { if (!v) return E_POINTER; *v = TRUE; return S_OK; }
  HRESULT STDMETHODCALLTYPE put_TreatAsSecure(BOOL) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE GetAllowedOrigins(UINT32* count, LPWSTR** origins) override {
    if (!count || !origins) return E_POINTER;
    *count = 1;
    *origins = (LPWSTR*)CoTaskMemAlloc(sizeof(LPWSTR));
    const wchar_t* a = L"https://matetv.local";
    size_t la = (wcslen(a) + 1) * sizeof(wchar_t);
    (*origins)[0] = (LPWSTR)CoTaskMemAlloc(la);
    memcpy((*origins)[0], a, la);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetAllowedOrigins(UINT32, LPCWSTR*) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_HasAuthorityComponent(BOOL* v) override { if (!v) return E_POINTER; *v = TRUE; return S_OK; }
  HRESULT STDMETHODCALLTYPE put_HasAuthorityComponent(BOOL) override { return S_OK; }
};

// ---------- 环境选项（Options + Options4 自定义协议） ----------
// 渲染层已彻底离线：CSP connect-src 'none'，页面不发起任何外网请求，WebView 只加载本地虚拟主机
// （matetv.local）与 matetv-* 自定义协议。固定一个本机死端口代理，既完全脱离系统代理设置，
// 又绕过 WebView2 "直连"首文档加载路径约 2.1s 的阻塞（2026-12-25 实测：显式固定 --proxy-server
// 时导航约 0.15s，直连 / 跟随系统代理在无可用代理时约 2.13s；本地映射与自定义协议不经代理）。
// 外网访问全部由宿主 WinHTTP 显式策略承担（见 SystemManager::httpGet）。
constexpr const wchar_t* kLocalOnlyProxyArgs = L" --proxy-server=http://127.0.0.1:1";

class EnvOptions : public ICoreWebView2EnvironmentOptions, public ICoreWebView2EnvironmentOptions4 {
 public:
  std::atomic<ULONG> ref{1};
  // 与原版对齐：
  //  - 沙箱默认开启（原版渲染进程 sandbox:true）。仅当受限环境（如某些代理终端的
  //    Job 对象）拦截 WebView2 子进程沙箱导致导航 status=9 时，用
  //    MATEV2_NO_SANDBOX=1 显式退回，不再无条件全局关闭。
  //  - 遮挡降频/后台节流仅视觉验证模式关闭（原版仅 SMOKE_TEST 关闭，生产保留
  //    Chromium 的遮挡降频与后台节流）。
  //  - force-device-scale-factor=1 与原版一致：整条链路跑在物理像素上。
  //  - 代理：只允许本机死端口（kLocalOnlyProxyArgs），不读取、不依赖系统代理；页面离线。
  EnvOptions() {
    char b[8]{};
    std::wstring args = L"--force-device-scale-factor=1";
    args += kLocalOnlyProxyArgs;
    if (GetEnvironmentVariableA("MATE_VERIFY_SHOT", nullptr, 0)) {
      args += L" --disable-features=CalculateNativeWinOcclusion --disable-background-timer-throttling"
              L" --disable-backgrounding-occluded-windows";
    }
    if (GetEnvironmentVariableA("MATEV2_NO_SANDBOX", b, 8)) args = L"--no-sandbox " + args;
    browserArgs = args;
  }
  std::wstring browserArgs;
  SchemeReg* wp = new SchemeReg(L"matetv-wallpaper");
  SchemeReg* ic = new SchemeReg(L"matetv-icon");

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
      *ppv = static_cast<ICoreWebView2EnvironmentOptions*>(this);
      AddRef();
      return S_OK;
    }
    if (IsEqualIID(riid, IID_ICoreWebView2EnvironmentOptions4)) {
      *ppv = static_cast<ICoreWebView2EnvironmentOptions4*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  // 未设置的字符串选项必须返回 nullptr（不能是 L""），否则 WebView2Loader
  // 会以 E_INVALIDARG 拒绝 TargetCompatibleBrowserVersion/Language。
  HRESULT STDMETHODCALLTYPE get_AdditionalBrowserArguments(LPWSTR* v) override {
    if (!v) return E_POINTER;
    *v = (LPWSTR)CoTaskMemAlloc((browserArgs.size() + 1) * sizeof(wchar_t));
    if (!*v) return E_OUTOFMEMORY;
    memcpy(*v, browserArgs.c_str(), (browserArgs.size() + 1) * sizeof(wchar_t));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_AdditionalBrowserArguments(LPCWSTR v) override { browserArgs = v ? v : L""; return S_OK; }
  HRESULT STDMETHODCALLTYPE get_Language(LPWSTR* v) override { if (!v) return E_POINTER; *v = nullptr; return S_OK; }
  HRESULT STDMETHODCALLTYPE put_Language(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_TargetCompatibleBrowserVersion(LPWSTR* v) override {
    if (!v) return E_POINTER;
    const wchar_t* ver = L"158.0.4370.26";
    size_t n = wcslen(ver);
    *v = (LPWSTR)CoTaskMemAlloc((n + 1) * sizeof(wchar_t));
    if (!*v) return E_OUTOFMEMORY;
    memcpy(*v, ver, (n + 1) * sizeof(wchar_t));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* v) override { if (!v) return E_POINTER; *v = FALSE; return S_OK; }
  HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE GetCustomSchemeRegistrations(UINT32* count, ICoreWebView2CustomSchemeRegistration*** regs) override {
    if (!count || !regs) return E_POINTER;
    *count = 2;
    *regs = (ICoreWebView2CustomSchemeRegistration**)CoTaskMemAlloc(sizeof(ICoreWebView2CustomSchemeRegistration*) * 2);
    if (!*regs) return E_OUTOFMEMORY;
    (*regs)[0] = wp;
    wp->AddRef();
    (*regs)[1] = ic;
    ic->AddRef();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetCustomSchemeRegistrations(UINT32, ICoreWebView2CustomSchemeRegistration**) override { return S_OK; }
};

void writeUtf8File(const std::wstring& path, const std::string& content) {
  FILE* f = _wfopen(path.c_str(), L"wb");
  if (f) { fwrite(content.data(), 1, content.size(), f); fclose(f); }
}

// ---------- 视觉验证：DOM 报告 ----------
class ExecScriptDone : public HandlerBase<ICoreWebView2ExecuteScriptCompletedHandler, nullptr> {
 public:
  explicit ExecScriptDone(const std::wstring& outPath) : out_(outPath) { iid_ = IID_ICoreWebView2ExecuteScriptCompletedHandler; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, iid_)) { *ppv = this; AddRef(); return S_OK; }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT, LPCWSTR resultJson) override {
    std::string j = resultJson ? wideToUtf8(resultJson) : "";
    logLine("[verify] dom report: " + j);
    writeUtf8File(out_, j);
    if (std::getenv("MATE_VERIFY_EXIT") && quitHandler_) quitHandler_();
    return S_OK;
  }

  void setQuitHandler(std::function<void()> h) { quitHandler_ = std::move(h); }

 private:
  std::wstring out_;
  GUID iid_{};
  std::function<void()> quitHandler_;
};

class CaptureDone : public HandlerBase<ICoreWebView2CapturePreviewCompletedHandler, nullptr> {
 public:
  CaptureDone(std::wstring outPath, std::function<void()> quitHandler, ICoreWebView2* webview)
      : out_(std::move(outPath)), quitHandler_(std::move(quitHandler)), webview_(webview) {
    iid_ = IID_ICoreWebView2CapturePreviewCompletedHandler;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, iid_)) { *ppv = this; AddRef(); return S_OK; }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr) override {
    logLine("[verify] capture preview hr=" + std::to_string(hr));
    std::wstring domOut = out_ + L".json";
    // 设置写入探针（仅测试用）：MATE_VERIFY_SETTING_PROBE="lyrics=0" 时在抓快照前调用
    // 一次 setSetting 并读回，用来验证"页面写入 → 宿主保存 → 重载后重新读到"的完整链路。
    bool probeOn = false;
    // 支持逗号分隔的多条写入（"lyrics=0,glow=0,lyrics=1"），用于构造连续快速切换
    std::vector<std::pair<std::string, bool>> probeOps;
    const std::string probeSpec = envStr("MATE_VERIFY_SETTING_PROBE");
    if (probeSpec.size() > 3) {
      size_t pos = 0;
      while (pos <= probeSpec.size()) {
        const size_t comma = probeSpec.find(',', pos);
        const std::string item = probeSpec.substr(
            pos, comma == std::string::npos ? std::string::npos : comma - pos);
        const size_t eq = item.find('=');
        if (eq != std::string::npos && eq + 2 == item.size() && eq > 0 && eq <= 24) {
          const std::string key = item.substr(0, eq);
          const char v = item[eq + 1];
          bool keyOk = !key.empty();
          for (char c : key) if (!isalnum((static_cast<unsigned char>(c)))) keyOk = false;
          if (keyOk && (v == '0' || v == '1')) probeOps.emplace_back(key, v == '1');
        }
        if (comma == std::string::npos) break;
        pos = comma + 1;
      }
      if (!probeOps.empty()) probeOn = true;
    }

    std::wstring probeJs;
    if (probeOn) {
      // 只发起写入，不等待（ExecuteScript 不等 Promise）；读取走页面维护的同步快照。
      // 多条按顺序连发，模拟用户连续快速切换设置。
      for (const auto& op : probeOps) {
        probeJs += L"try { window.desktop.setSetting(\"" + utf8ToWide(op.first) + L"\", " +
                  (op.second ? L"true" : L"false") + L"); } catch (e) {}\n        ";
      }
    }

    // 媒体命令探针（仅测试用）：MATE_VERIFY_MEDIA_CMD=toggle|play|pause|next|prev
    // 只对文件名含 "dom0" 的快照执行一次，用于验证恢复后的命令链路是否真的到达媒体层，
    // 以及是否出现"一次点击执行两次"（重复监听）。
    const std::string mediaCmd = envStr("MATE_VERIFY_MEDIA_CMD");
    if (!mediaCmd.empty() && out_.find(L"dom0") != std::wstring::npos &&
        (mediaCmd == "toggle" || mediaCmd == "play" || mediaCmd == "pause" ||
         mediaCmd == "next" || mediaCmd == "prev")) {
      probeJs += L"try { window.desktop.mediaCommand(\"" + utf8ToWide(mediaCmd) + L"\"); } catch (e) {}\n        ";
    }

    // UI 级探针（仅测试用）：MATE_VERIFY_UI_TOGGLE=lyrics → 在本帧快照脚本里真实点击该开关。
    // 只对 dom0 执行一次，回滚结果由后续帧（dom1）读取：用来验证"保存失败时界面不能假装成功"。
    const std::string uiToggle = envStr("MATE_VERIFY_UI_TOGGLE");
    if (!uiToggle.empty() && out_.find(L"dom0") != std::wstring::npos) {
      const wchar_t* el = nullptr;
      if (uiToggle == "lyrics") el = L"#set-lyrics";
      else if (uiToggle == "glow") el = L"#set-glow";
      else if (uiToggle == "glass") el = L"#set-glass";
      else if (uiToggle == "showTimeWeather") el = L"#set-show-weather";
      else if (uiToggle == "fullscreen") el = L"#set-fullscreen";
      if (el) {
        probeJs += std::wstring(L"try { const el = document.querySelector(\"") + el +
                   L"\"); if (el) el.click(); } catch (e) {}\n        ";
        logLine("[verify] ui toggle scheduled: " + uiToggle);
      }
    }

    const std::wstring script = std::wstring(LR"JS((function() {
      try {
        const imgs = Array.from(document.querySelectorAll('img'));
        const homeRow = document.getElementById('home-row');
        // 设置侧验收：页面本次加载后从宿主读到的值（页面在启动/invalidations 时写入该快照）
        const rawCfg = window.__settingsSnapshot;
        const cfg = rawCfg ? { glass: rawCfg.glass, glow: rawCfg.glow, fullscreen: rawCfg.fullscreen,
                               lyrics: rawCfg.lyrics, showTimeWeather: rawCfg.showTimeWeather,
                               lastPage: rawCfg.lastPage, hasWallpaper: !!rawCfg.wallpaper,
                               keys: Object.keys(rawCfg).length } : null;
        )JS") + probeJs + LR"JS(return JSON.stringify({)JS" + LR"JS(
          dpr: window.devicePixelRatio,
          inner: [window.innerWidth, window.innerHeight],
          apiType: typeof window.desktop,
          imgsTotal: imgs.length,
          imgsLoaded: imgs.filter(i => i.complete && i.naturalWidth > 0).length,
          homeCards: homeRow ? homeRow.children.length : -1,
          bodyBg: getComputedStyle(document.body).backgroundColor,
          firstCardRect: homeRow && homeRow.children[0] ? homeRow.children[0].getBoundingClientRect().toJSON() : null,
          settings: cfg,
          // 落盘失败闭环验收：开关控件的实际勾选态 + 提示条文本。
          // 只看 settings 无法区分"宿主回滚了内存值"与"界面仍显示新值"。
          toggle: (function() {
            const ids = ['set-lyrics', 'set-glow', 'set-glass', 'set-show-weather', 'set-fullscreen'];
            const o = {};
            for (const id of ids) {
              const n = document.getElementById(id);
              if (n) o[id] = !!n.checked;
            }
            return o;
          })(),
          toast: (function() {
            const n = document.getElementById('toast');
            return n ? (n.textContent || '').trim() : '';
          })(),
          // 故障恢复验收：音乐卡片是否真的拿回状态（不是只看窗口是否重新出现）
          music: (function() {
            const card = document.getElementById('home-music');
            if (!card) return { present: false };
            const txt = (id) => { const n = document.getElementById(id); return n ? (n.textContent || '').trim() : ''; };
            const cover = document.getElementById('music-cover');
            const fill = document.getElementById('music-progress-fill');
            const btn = (id) => { const n = document.getElementById(id); return !!n && !n.hidden; };
            return {
              present: true,
              cls: card.className,
              tag: txt('music-tag'),
              name: txt('music-name'),
              sub: txt('music-sub'),
              time: txt('music-time') + ' / ' + txt('music-duration'),
              coverLoaded: !!(cover && cover.complete && cover.naturalWidth > 0),
              progressWidth: fill ? Math.round(fill.getBoundingClientRect().width * 100) / 100 : -1,
              btns: { prev: btn('music-prev'), play: btn('music-play'), next: btn('music-next') }
            };
          })()
        });
      } catch (e) {
        return JSON.stringify({ error: String(e && (e.stack || e.message)) });
      }
    })())JS";
    auto* done = new ExecScriptDone(domOut);
    done->setQuitHandler(quitHandler_);
    if (webview_) webview_->ExecuteScript(script.c_str(), done);
    else delete done;
    return S_OK;
  }

 private:
  std::wstring out_;
  GUID iid_{};
  std::function<void()> quitHandler_;
  ICoreWebView2* webview_ = nullptr;
};

// ---------- WebView2 事件处理器（只转发；所有决策集中在 WebViewHost） ----------
// 每个 handler 携带创建它时的代次：重建之后旧控件的迟到回调在 owner 侧被丢弃。
const GUID IID_EnvCompletedH = IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler;
class EnvironmentCompleted : public HandlerBase<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, &IID_EnvCompletedH> {
 public:
  EnvironmentCompleted(WebViewHost* owner, uint64_t gen) : owner_(owner), gen_(gen) {}
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment* env) override {
    owner_->onEnvironmentReady(result, env, gen_);
    return S_OK;
  }

 private:
  WebViewHost* owner_;
  uint64_t gen_;
};

const GUID IID_CtrlCompletedH = IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler;
class ControllerCompleted : public HandlerBase<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, &IID_CtrlCompletedH> {
 public:
  ControllerCompleted(WebViewHost* owner, uint64_t gen) : owner_(owner), gen_(gen) {}
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* created) override {
    owner_->onControllerReady(result, created, gen_);
    return S_OK;
  }

 private:
  WebViewHost* owner_;
  uint64_t gen_;
};

const GUID IID_NavCompletedH = IID_ICoreWebView2NavigationCompletedEventHandler;
class NavCompleted : public HandlerBase<ICoreWebView2NavigationCompletedEventHandler, &IID_NavCompletedH> {
 public:
  NavCompleted(WebViewHost* owner, uint64_t gen) : owner_(owner), gen_(gen) {}
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) override {
    BOOL ok = FALSE;
    int status = 0;
    if (args) {
      args->get_IsSuccess(&ok);
      COREWEBVIEW2_WEB_ERROR_STATUS st{};
      args->get_WebErrorStatus(&st);
      status = (int)st;
    }
    owner_->onNavCompletedEvent(ok != FALSE, status, gen_);
    return S_OK;
  }

 private:
  WebViewHost* owner_;
  uint64_t gen_;
};

const GUID IID_NavStartingH = IID_ICoreWebView2NavigationStartingEventHandler;
class NavStarting : public HandlerBase<ICoreWebView2NavigationStartingEventHandler, &IID_NavStartingH> {
 public:
  NavStarting(WebViewHost* owner, uint64_t gen) : owner_(owner), gen_(gen) {}
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs*) override {
    owner_->onNavStartingEvent(gen_);
    return S_OK;
  }

 private:
  WebViewHost* owner_;
  uint64_t gen_;
};

const GUID IID_ProcFailedH = IID_ICoreWebView2ProcessFailedEventHandler;
class ProcFailed : public HandlerBase<ICoreWebView2ProcessFailedEventHandler, &IID_ProcFailedH> {
 public:
  ProcFailed(WebViewHost* owner, uint64_t gen) : owner_(owner), gen_(gen) {}
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) override {
    int kind = -1, reason = -1;
    int32_t exitCode = 0;
    std::string desc;
    if (args) {
      COREWEBVIEW2_PROCESS_FAILED_KIND k{};
      if (SUCCEEDED(args->get_ProcessFailedKind(&k))) kind = (int)k;
      Ptr<ICoreWebView2ProcessFailedEventArgs2> a2;
      if (SUCCEEDED(args->QueryInterface(IID_ICoreWebView2ProcessFailedEventArgs2, (void**)a2.put())) && a2) {
        COREWEBVIEW2_PROCESS_FAILED_REASON r{};
        if (SUCCEEDED(a2->get_Reason(&r))) reason = (int)r;
        a2->get_ExitCode(&exitCode);
        LPWSTR d = nullptr;
        if (SUCCEEDED(a2->get_ProcessDescription(&d)) && d) {
          desc = wideToUtf8(d);
          CoTaskMemFree(d);
        }
      }
    }
    owner_->onProcessFailedEvent(kind, reason, (long)exitCode, desc, gen_);
    return S_OK;
  }

 private:
  WebViewHost* owner_;
  uint64_t gen_;
};

const GUID IID_BrowserExitedH = IID_ICoreWebView2BrowserProcessExitedEventHandler;
class BrowserExited : public HandlerBase<ICoreWebView2BrowserProcessExitedEventHandler, &IID_BrowserExitedH> {
 public:
  BrowserExited(WebViewHost* owner, uint64_t gen) : owner_(owner), gen_(gen) {}
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2Environment*, ICoreWebView2BrowserProcessExitedEventArgs* args) override {
    int exitKind = -1;
    if (args) {
      COREWEBVIEW2_BROWSER_PROCESS_EXIT_KIND k{};
      if (SUCCEEDED(args->get_BrowserProcessExitKind(&k))) exitKind = (int)k;
    }
    owner_->onBrowserProcessExitedEvent(exitKind, gen_);
    return S_OK;
  }

 private:
  WebViewHost* owner_;
  uint64_t gen_;
};

} // namespace

WebViewHost::~WebViewHost() { close(); }

bool WebViewHost::loadLoader() {
  if (!loaderDll_) {
    loaderDll_ = LoadLibraryW(L"WebView2Loader.dll");
    if (!loaderDll_) loaderDll_ = LoadLibraryW((appRootW_ + L"\\WebView2Loader.dll").c_str());
  }
  if (!loaderDll_) {
    logLine("[webview] WebView2Loader.dll not found");
    return false;
  }
  if (!createEnvFn_) {
    createEnvFn_ = (CreateEnvWithOptionsFn)GetProcAddress(loaderDll_, "CreateCoreWebView2EnvironmentWithOptions");
    if (!createEnvFn_) {
      logLine("[webview] export missing");
      return false;
    }
  }
  return true;
}

bool WebViewHost::create(HWND hwnd, const std::wstring& appRootW, WebViewBridge* bridge) {
  hwnd_ = hwnd;
  appRootW_ = appRootW;
  bridge_ = bridge;
  closed_ = false;
  policy_.closing = false;
  markBoot("webview_create");
  if (!loadLoader()) return false;
  return startEnvironment();
}

// 创建环境。首次创建与故障重建共用同一条路径，唯一区别是代次自增。
bool WebViewHost::startEnvironment() {
  if (closed_ || !hwnd_ || !createEnvFn_) return false;
  const uint64_t gen = ++generation_;

  Ptr<ICoreWebView2EnvironmentOptions> opts;
  opts.reset(new EnvOptions());
  // WebView2 用户数据固定放 %LOCALAPPDATA%\MateTVDesktop\webview2（与原 Electron 版一致），
  // 不把缓存写进程序目录；目录不存在则创建。
  wchar_t localApp[MAX_PATH]{};
  GetEnvironmentVariableW(L"LOCALAPPDATA", localApp, MAX_PATH);
  std::wstring userBase = std::wstring(localApp) + L"\\MateTVDesktop";
  std::wstring userDataDir = userBase + L"\\webview2";
  CreateDirectoryW(userBase.c_str(), nullptr);
  CreateDirectoryW(userDataDir.c_str(), nullptr);

  // 记录最终交给 WebView2 的参数：browserArgs 会随环境变量（视觉验证 / 关沙箱）变化，
  // 且"是否含代理参数"直接决定首屏多等 2.1s 还是不等，出问题时先看这一行。
  {
    LPWSTR got = nullptr;
    if (SUCCEEDED(opts->get_AdditionalBrowserArguments(&got)) && got) {
      logLine("[env] browserArgs=" + wideToUtf8(std::wstring(got)));
      CoTaskMemFree(got);
    }
  }

  HRESULT hr = createEnvFn_(nullptr, userDataDir.c_str(), opts.get(), new EnvironmentCompleted(this, gen));
  if (FAILED(hr)) {
    char b[32];
    snprintf(b, 32, "0x%08X", (unsigned)hr);
    logLine(std::string("[webview] CreateCoreWebView2EnvironmentWithOptions failed hr=") + b);
    return false;
  }
  return true;
}

void WebViewHost::onEnvironmentReady(HRESULT hr, ICoreWebView2Environment* env, uint64_t gen) {
  if (gen != generation_ || closed_) {
    logLine("[recovery] stale environment callback ignored gen=" + std::to_string(gen));
    return;
  }
  if (FAILED(hr) || !env) {
    logLine("[webview] environment creation failed hr=" + std::to_string(hr));
    if (!policy_.browserLost && policy_.rebuilds == 0) {
      // 首次创建就失败：运行时缺失或损坏，提示后退出（保持既有行为）
      MessageBoxW(hwnd_, L"WebView2 运行时初始化失败，请安装或修复 Microsoft Edge WebView2 Runtime。",
                  L"MateTV Desktop", MB_ICONERROR | MB_OK);
      if (quitHandler_) quitHandler_();
      return;
    }
    recovery::abortRebuild(policy_);
    logRecovery("environment creation failed during recovery");
    return;
  }
  // 环境（browser process）就绪：是 webview_create → navigate 之间的一段外部等待
  markBoot("env_ready");
  env_.reset(env);
  {
    LPWSTR ver = nullptr;
    if (SUCCEEDED(env_->get_BrowserVersionString(&ver)) && ver) {
      logLine("[env] runtime=" + wideToUtf8(std::wstring(ver)));
      CoTaskMemFree(ver);
    }
  }

  // 环境级 BrowserProcessExited：崩溃与正常关闭都会来，是否恢复由 closing 标记决定。
  Ptr<ICoreWebView2Environment5> env5;
  if (SUCCEEDED(env_->QueryInterface(IID_ICoreWebView2Environment5, (void**)env5.put())) && env5) {
    EventRegistrationToken tok{};
    HRESULT ehr = env5->add_BrowserProcessExited(new BrowserExited(this, gen), &tok);
    if (FAILED(ehr)) {
      logLine("[recovery] add_BrowserProcessExited hr=" + std::to_string(ehr));
    } else {
      logLine("[recovery] BrowserProcessExited subscribed gen=" + std::to_string(gen));
    }
  } else {
    logLine("[recovery] ICoreWebView2Environment5 unavailable; browser-process recovery disabled");
  }

  env_->CreateCoreWebView2Controller(hwnd_, new ControllerCompleted(this, gen));
}

void WebViewHost::onControllerReady(HRESULT hr, ICoreWebView2Controller* created, uint64_t gen) {
  if (gen != generation_ || closed_) {
    logLine("[recovery] stale controller callback ignored gen=" + std::to_string(gen));
    return;
  }
  if (FAILED(hr) || !created) {
    logLine("[webview] controller creation failed hr=" + std::to_string(hr));
    recovery::abortRebuild(policy_);
    logRecovery("controller creation failed");
    return;
  }
  markBoot("controller_ready");
  controller_.reset(created);

  Ptr<ICoreWebView2> wv;
  created->get_CoreWebView2(wv.put());
  webview_.reset(wv.get());
  if (webview_) {
    Ptr<ICoreWebView2_3> wv3;
    webview_->QueryInterface(IID_ICoreWebView2_3, (void**)wv3.put());
    if (wv3) {
      HRESULT hrMap = wv3->SetVirtualHostNameToFolderMapping(
          kVirtualHostName, (appRootW_ + L"\\renderer").c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
      logLine("[webview] SetVirtualHostNameToFolderMapping hr=" + std::to_string(hrMap));
      webview3_.reset(wv3.get());
    }
    Ptr<ICoreWebView2Settings> settings;
    if (SUCCEEDED(webview_->get_Settings(settings.put())) && settings) {
      settings->put_IsScriptEnabled(TRUE);
      settings->put_AreDefaultScriptDialogsEnabled(TRUE);
      settings->put_IsWebMessageEnabled(TRUE);
      settings->put_IsStatusBarEnabled(FALSE);
      // 与原版一致：桌面层是常驻 UI，不是浏览器——关闭默认右键菜单与 DevTools，
      // 并关闭浏览器加速键（F5/Ctrl+R 会重载桌面页）
      settings->put_AreDefaultContextMenusEnabled(FALSE);
      settings->put_AreDevToolsEnabled(FALSE);
    }
    // AreBrowserAcceleratorKeysEnabled 在 Settings3 上
    Ptr<ICoreWebView2Settings3> settings3;
    if (SUCCEEDED(webview_->get_Settings(settings.put())) && settings &&
        SUCCEEDED(settings->QueryInterface(IID_ICoreWebView2Settings3, (void**)settings3.put())) && settings3) {
      settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
    }
  }

  Ptr<ICoreWebView2Controller3> ctrl3;
  controller_->QueryInterface(IID_ICoreWebView2Controller3, (void**)ctrl3.put());
  if (ctrl3) {
    ctrl3->put_ShouldDetectMonitorScaleChanges(FALSE);
    ctrl3->put_RasterizationScale(1.0);
  }
  updateBounds();
  controller_->put_IsVisible(TRUE);

  if (webview_) attachHandlersAndNavigate(gen);
}

void WebViewHost::attachHandlersAndNavigate(uint64_t gen) {
  // 控件已配置完（虚拟主机映射 + settings + bounds），只剩订阅与 Navigate
  markBoot("view_ready");
  // Bridge 重新挂到新控件上：旧控件的消息通道随旧 WebView 一起释放
  if (bridge_) bridge_->attach(webview_.get(), env_.get());

  EventRegistrationToken tok{};
  webview_->add_NavigationStarting(new NavStarting(this, gen), &tok);
  webview_->add_NavigationCompleted(new NavCompleted(this, gen), &tok);
  webview_->add_ProcessFailed(new ProcFailed(this, gen), &tok);

  // 注入 Web 层桥接脚本（window.desktop 白名单通道）
  // 宽字符读取：安装路径含中文时，fopen 的窄字符路径会被当成 ANSI 解释而打不开。
  std::wstring bridgePath = appRootW_ + L"\\js\\bridge.js";
  std::string code;
  if (readTextFile(bridgePath, code)) {
    std::wstring wcode = utf8ToWide(code);
    webview_->AddScriptToExecuteOnDocumentCreated(wcode.c_str(), nullptr);
  } else {
    // 桥接脚本读不出来 → 页面拿不到 window.desktop，界面必然不可用。
    logLine("[webview] bridge.js load failed: " + wideToUtf8(bridgePath));
    if (policy_.rebuilds == 0 && !shownOnce_) {
      // 首次创建就缺脚本 = 安装目录不完整：提示后退出，不留"能开窗但界面不可用"的死界面
      MessageBoxW(hwnd_, L"MateTV 启动失败：无法读取 js\\bridge.js。\n请确认安装目录完整后重试。",
                  L"MateTV Desktop", MB_ICONERROR | MB_OK);
      if (quitHandler_) quitHandler_();
      return;
    }
    // 重建路径：不能因为一次读失败就把整个应用带走（文件被占用、被安全软件隔离、
    // 正在被更新覆盖都会触发这种读失败）。标记为不可用 → 回到消息循环销毁半成品控件，
    // 露出宿主原生失败提示，等用户从托盘「重新启动界面」重试（重试会重新读一次 bridge.js）。
    bridgeUnavailable_ = true;
    recovery::abortRebuild(policy_);
    logRecovery("bridge.js unreadable during rebuild: abort rebuild, keep app alive");
    if (!hwnd_ || !PostMessageW(hwnd_, WM_MT_WEBVIEW_REBUILD, 0, 0)) {
      logRecovery("cannot post rebuild message for bridge failure");
    }
    return;
  }

  if (policy_.rebuilds > 0) {
    // 重建路径：控件已经可用，恢复计数在这里收尾
    recovery::finishRebuild(policy_);
    // 重建后允许再抓一轮取证帧（文件名带 _rN 后缀），用于对比故障前后首屏
    verifySlots_.clear();
    logRecovery("rebuild complete, navigating to reload page");
    // 新控件接管窗口，宿主的原生失败提示必须让位
    failUiPosted_ = false;
    notifyRecoveryUi();
  } else {
    markBoot("navigate");
  }
  webview_->Navigate(kWebIndexUrl);

  // 显示兜底：骨架信号与导航完成都没到时不无限等待（仅在首次显示前武装）
  if (hwnd_ && !shownOnce_) {
    SetTimer(hwnd_, IDT_BOOT_SHOW_FALLBACK, kBootShowFallbackMs, nullptr);
    fallbackArmed_ = true;
  }

  if (!verifyScheduled_ && GetEnvironmentVariableA("MATE_VERIFY_SHOT", nullptr, 0)) {
    verifyScheduled_ = true;
    SetTimer(hwnd_, IDT_VERIFY_CAPTURE, 6000, nullptr);
    SetTimer(hwnd_, IDT_VERIFY_EXIT, 20000, nullptr);
  }
}

void WebViewHost::teardownWebView() {
  // 先让旧代次失效，再释放对象：任何在途的异步回调都会被 gen 校验挡掉
  ++generation_;
  if (bridge_) bridge_->detach();
  webview_.reset();
  webview3_.reset();
  if (controller_) {
    controller_->Close();
    controller_.reset();
  }
  env_.reset();
}

void WebViewHost::scheduleRebuild(const char* reason) {
  if (!recovery::beginRebuild(policy_, nowMs())) {
    if (policy_.gaveUp) {
      logRecovery("rebuild refused: retry limit reached, manual restart required");
      // 放弃后要让用户看见失败态：失效控件必须在消息循环里销毁（这里还在 COM 回调栈上），
      // 销毁后窗口只剩宿主自己，由宿主绘制原生提示。
      if (!failUiPosted_ && hwnd_ && PostMessageW(hwnd_, WM_MT_WEBVIEW_REBUILD, 0, 0)) {
        failUiPosted_ = true;
      }
      // 只在第一次判定放弃时提示一次，避免每次事件都打扰用户
      if (!gaveUpNotified_) {
        gaveUpNotified_ = true;
        if (recoveryGaveUpHandler_) recoveryGaveUpHandler_();
      }
    } else {
      logRecovery(std::string("rebuild deduplicated from ") + reason);
    }
    return;
  }
  logRecovery(std::string("rebuild #") + std::to_string(policy_.rebuilds) + " scheduled from " + reason);
  // 不在 COM 事件回调栈里销毁对象：回到消息循环再重建
  if (!hwnd_ || !PostMessageW(hwnd_, WM_MT_WEBVIEW_REBUILD, 0, 0)) {
    recovery::abortRebuild(policy_);
    logRecovery("cannot post rebuild message");
  }
}

void WebViewHost::userRetry(const char* source) {
  const std::string src = source ? source : "unknown";
  if (closed_ || policy_.closing) {
    logRecovery("user retry ignored from " + src + ": closing");
    return;
  }
  if (policy_.rebuildPending) {
    logRecovery("user retry ignored from " + src + ": rebuild already in progress");
    return;
  }
  // 桥接脚本曾读不出来：必须重建控件才能重新注入（单纯刷新不会重读脚本）
  const bool needRebuild = bridgeUnavailable_;
  bridgeUnavailable_ = false;
  if (!policy_.gaveUp && webview_ && !needRebuild) {
    // 界面正常时的"重新启动界面"按刷新处理：菜单项在任何状态都有确定行为，点了不会没反应
    logRecovery("user retry from " + src + ": webview healthy, reload page");
    webview_->Navigate(kWebIndexUrl);
    return;
  }
  if (!recovery::beginUserRetry(policy_, nowMs())) {
    logRecovery("user retry refused from " + src);
    return;
  }
  gaveUpNotified_ = false;  // 新一轮预算用尽时仍要提示
  failUiPosted_ = false;
  logRecovery("user retry accepted from " + src + ", rebuild #" + std::to_string(policy_.rebuilds) +
              " (budget reset)");
  // 提示立即让位：重建开始后窗口内容由新 WebView 接管
  notifyRecoveryUi();
  if (!hwnd_ || !PostMessageW(hwnd_, WM_MT_WEBVIEW_REBUILD, 0, 0)) {
    recovery::abortRebuild(policy_);
    logRecovery("cannot post rebuild message for user retry");
  }
}

void WebViewHost::performRebuild() {
  if (closed_) {
    logRecovery("rebuild skipped: closing");
    recovery::abortRebuild(policy_);
    return;
  }
  if (policy_.gaveUp) {
    // 已放弃自动恢复：只销毁失效控件，让窗口露出宿主绘制的原生提示（不重建环境）
    logRecovery("retry limit reached: tearing down dead webview for native failure screen");
    teardownWebView();
    notifyRecoveryUi();
    return;
  }
  if (bridgeUnavailable_) {
    // 桥接脚本读不出来 → 本次重建注定失败：销毁半成品控件，露出宿主原生失败提示。
    // 不再自动重试（文件读不出来重试也没用），等用户从托盘「重新启动界面」手动重试。
    logRecovery("rebuild aborted: bridge.js unreadable, showing native failure screen");
    teardownWebView();
    notifyRecoveryUi();
    return;
  }
  logRecovery("rebuild begin");
  teardownWebView();
  if (!startEnvironment()) {
    recovery::abortRebuild(policy_);
    logRecovery("rebuild failed: cannot start environment");
  }
}

void WebViewHost::onProcessFailedEvent(int kind, int reason, long exitCode, const std::string& desc, uint64_t gen) {
  if (gen != generation_) {
    logLine("[recovery] stale process-failed ignored gen=" + std::to_string(gen));
    return;
  }
  logLine(std::string("[webview] process failed kind=") + std::to_string(kind) + " (" + recovery::kindName(kind) +
          ") reason=" + std::to_string(reason) + " exit=" + std::to_string(exitCode) +
          (desc.empty() ? "" : " desc=" + desc));
  // 测试开关：屏蔽 ProcessFailed(BROWSER_EXITED)，只留环境级 BrowserProcessExited 驱动恢复，
  // 用来实测"环境事件单独到达"这条路径（生产不设此变量）。
  if (kind == 0 && envStr("MATE_RECOVERY_IGNORE_PROCESSFAILED") == "1") {
    logRecovery("browser-exited ProcessFailed ignored by MATE_RECOVERY_IGNORE_PROCESSFAILED");
    return;
  }
  const recovery::Action act = recovery::onProcessFailed(policy_, kind);
  logRecovery(std::string("process-failed action=") + recovery::actionName(act));
  if (act == recovery::Action::Rebuild) {
    scheduleRebuild("process-failed");
    return;
  }
  if (act == recovery::Action::ReloadRender) {
    if (!webview_) return;
    ++processReloads_;
    logRecovery("reload render process #" + std::to_string(processReloads_));
    webview_->Navigate(kWebIndexUrl);
    return;
  }
  if ((kind == 1 || kind == 2) && !policy_.closing && !policy_.browserLost && !policy_.gaveUp) {
    logRecovery("render reload limit reached; giving up reload");
  }
}

void WebViewHost::onBrowserProcessExitedEvent(int exitKind, uint64_t gen) {
  if (gen != generation_) {
    logLine("[recovery] stale browser-exited ignored gen=" + std::to_string(gen));
    return;
  }
  logLine(std::string("[recovery] browser process exited kind=") + std::to_string(exitKind) +
          (exitKind == 1 ? " (failed)" : " (normal)"));
  const recovery::Action act = recovery::onBrowserProcessExited(policy_, exitKind);
  logRecovery(std::string("browser-exited exitKind=") + std::to_string(exitKind) +
              " action=" + recovery::actionName(act));
  if (act == recovery::Action::Rebuild) scheduleRebuild("browser-exited");
}

void WebViewHost::onNavCompletedEvent(bool ok, int status, uint64_t gen) {
  if (gen != generation_) {
    logLine("[recovery] stale navigation-completed ignored gen=" + std::to_string(gen));
    return;
  }
  if (bridge_) bridge_->onNavigationCompleted(ok, status);
  onNavigationCompleted(ok, status);
}

void WebViewHost::logRecovery(const std::string& line) {
  logLine("[recovery] " + line + " gen=" + std::to_string(generation_) +
          " t=+" + std::to_string(nowMs() - bootStartMs()) + "ms");
}

void WebViewHost::notifyRecoveryUi() {
  if (recoveryUiHandler_) recoveryUiHandler_();
}

void WebViewHost::close() {
  // 关闭幂等：WM_MT_QUIT 与 HostApp::shutdown 都会走到这里，重复拆除会复用已释放对象
  if (closed_) return;
  // 启动中退出：此后到达的骨架信号与超时兜底都不再显示窗口
  closed_ = true;
  // 用户主动关闭后，任何在途的故障事件与异步回调都必须失效，且不得再重建窗口内容
  policy_.closing = true;
  ++generation_;
  if (fallbackArmed_ && hwnd_) {
    KillTimer(hwnd_, IDT_BOOT_SHOW_FALLBACK);
    fallbackArmed_ = false;
  }
  if (bridge_) bridge_->detach();
  webview_.reset();
  webview3_.reset();
  if (controller_) {
    controller_->Close();
    controller_.reset();
  }
  env_.reset();
  if (loaderDll_) {
    FreeLibrary(loaderDll_);
    loaderDll_ = nullptr;
  }
  createEnvFn_ = nullptr;
  hwnd_ = nullptr;
}

void WebViewHost::updateBounds() {
  if (!controller_ || !hwnd_) return;
  RECT rc{};
  GetClientRect(hwnd_, &rc);
  if (rc.right <= 0 || rc.bottom <= 0) {
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi);
    rc.right = mi.rcMonitor.right - mi.rcMonitor.left;
    rc.bottom = mi.rcMonitor.bottom - mi.rcMonitor.top;
  }
  controller_->put_Bounds(rc);
}

void WebViewHost::onNavStartingEvent(uint64_t gen) {
  if (gen != generation_ || closed_) return;
  // Navigate 被 WebView2 受理的时刻：nav_starting − navigate 是受理排队，nav_done − nav_starting 是文档加载
  markBoot("nav_starting");
}

void WebViewHost::onNavigationCompleted(bool success, int webErrorStatus) {
  markBoot("nav_done");
  if (!success) {
    logLine("[webview] navigation failed status=" + std::to_string(webErrorStatus));
    // 导航失败不再让窗口永久不可见：交给兜底定时器显示，用户至少能看到错误状态并操作托盘退出
    return;
  }
  logLine("[webview] navigation completed");
  // 导航完成是兜底路径：正常应已被渲染层的骨架信号提前显示
  requestShow("nav");
  if (verifySlots_.empty()) scheduleVerifyShots();
  if (!verifyScheduled_ && GetEnvironmentVariableA("MATE_VERIFY_SHOT", nullptr, 0)) {
    verifyScheduled_ = true;
    char p[MAX_PATH]{};
    GetEnvironmentVariableA("MATE_VERIFY_SHOT", p, MAX_PATH);
    verifyShotPath_ = utf8ToWide(p);
    SetTimer(hwnd_, IDT_VERIFY_CAPTURE, 3500, nullptr);
  }
}

void WebViewHost::onBootStage(const std::string& stage) {
  if (stage.empty() || closed_) return;
  markBoot("web_" + stage);
  // 只记录时间点，不改变显示时机：实测渲染层的骨架信号恒晚于 NavigationCompleted
  // （window load 只在导航完成前 ~10ms 触发，而骨架要等 app.js 的异步启动链走完），
  // 因此拿它当"提前显示"的依据没有收益，留着只用于观测。
  if (stage != "skeleton" && stage != "interactive" && stage != "full") {
    logLine("[boot] unknown stage " + stage);
  }
}

void WebViewHost::requestShow(const char* reason) {
  if (shownOnce_ || closed_) return;
  shownOnce_ = true;
  markBoot(std::string("show_") + reason);
  if (fallbackArmed_ && hwnd_) {
    KillTimer(hwnd_, IDT_BOOT_SHOW_FALLBACK);
    fallbackArmed_ = false;
  }
  if (firstShowHandler_) firstShowHandler_();
}

void WebViewHost::markBoot(const std::string& name) {
  const uint64_t now = nowMs();
  {
    std::lock_guard<std::mutex> lk(bootMu_);
    if (!bootMarks_.emplace(name, now).second) return;  // 同名只记第一次（重复信号幂等）
  }
  logLine("[boot] " + name + " +" + std::to_string(now - bootStartMs()) + "ms");
}

bool WebViewHost::handleVerifyTimer(UINT_PTR timerId) {
  for (size_t i = 0; i < verifySlots_.size(); ++i) {
    if (timerId == IDT_VERIFY_CAPTURE + i) {
      KillTimer(hwnd_, IDT_VERIFY_CAPTURE + i);
      logLine("[verify] shot " + std::to_string(i) + " +" +
              std::to_string(nowMs() - bootStartMs()) + "ms");
      captureTo(verifySlots_[i].first);
      return true;
    }
  }
  if (timerId == IDT_BOOT_SHOW_FALLBACK) {
    KillTimer(hwnd_, IDT_BOOT_SHOW_FALLBACK);
    fallbackArmed_ = false;
    // 骨架信号与导航完成都没到（导航失败/信号丢失/渲染层脚本异常）：仍然显示，避免无限等待
    logLine("[boot] show fallback fired (skeleton/nav missing)");
    requestShow("fallback");
    return true;
  }
  if (timerId == IDT_VERIFY_CAPTURE) {
    KillTimer(hwnd_, IDT_VERIFY_CAPTURE);
    runVerifyCapture();
    return true;
  }
  if (timerId == IDT_VERIFY_EXIT) {
    KillTimer(hwnd_, IDT_VERIFY_EXIT);
    logLine("[verify] hard exit timer fired");
    if (quitHandler_) quitHandler_();
    return true;
  }
  return false;
}

void WebViewHost::runVerifyCapture() {
  if (!webview_) return;
  if (verifyShotPath_.empty()) {
    char p[MAX_PATH]{};
    GetEnvironmentVariableA("MATE_VERIFY_SHOT", p, MAX_PATH);
    if (p[0]) verifyShotPath_ = utf8ToWide(p);
  }
  captureTo(verifyShotPath_);
}

// MATE_VERIFY_SHOTS="D:\a.png@0;D:\b.png@450"：相对导航完成的偏移，逐个抓图。
// 用于首屏中间帧取证（骨架时刻 / 完整首屏），每帧还会附带同名 .json 的 DOM 快照。
void WebViewHost::scheduleVerifyShots() {
  std::string spec = envStr("MATE_VERIFY_SHOTS");
  if (spec.empty() || verifySlots_.size()) return;
  std::vector<std::pair<std::wstring, uint32_t>> slots;
  size_t pos = 0;
  while (pos <= spec.size() && slots.size() < 4) {
    size_t semi = spec.find(';', pos);
    std::string item = spec.substr(pos, semi == std::string::npos ? std::string::npos : semi - pos);
    size_t at = item.rfind('@');
    if (at != std::string::npos && at > 0) {
      std::string path = item.substr(0, at);
      long delay = std::strtol(item.c_str() + at + 1, nullptr, 10);
      if (!path.empty() && delay >= 0) slots.emplace_back(utf8ToWide(path), (uint32_t)delay);
    }
    if (semi == std::string::npos) break;
    pos = semi + 1;
  }
  verifySlots_ = std::move(slots);
  // 重建后的一轮取证另存一份（path_rN.png），避免覆盖故障前的首屏帧
  if (policy_.rebuilds > 0) {
    const std::wstring suffix = L"_r" + std::to_wstring(policy_.rebuilds);
    for (auto& slot : verifySlots_) {
      const size_t dot = slot.first.rfind(L'.');
      if (dot == std::wstring::npos) slot.first += suffix;
      else slot.first = slot.first.substr(0, dot) + suffix + slot.first.substr(dot);
    }
  }
  for (size_t i = 0; i < verifySlots_.size(); ++i) {
    SetTimer(hwnd_, IDT_VERIFY_CAPTURE + i, verifySlots_[i].second ? verifySlots_[i].second : 1, nullptr);
  }
  logLine("[verify] scheduled " + std::to_string(verifySlots_.size()) + " shot(s)");
}

void WebViewHost::captureTo(const std::wstring& path) {
  if (!webview_ || path.empty()) return;
  IStream* st = nullptr;
  HRESULT hr = SHCreateStreamOnFileW(path.c_str(), STGM_CREATE | STGM_READWRITE | STGM_SHARE_DENY_NONE, &st);
  logLine("[verify] SHCreateStreamOnFile hr=" + std::to_string(hr));
  if (FAILED(hr) || !st) {
    logLine("[verify] cannot create shot stream");
    if (std::getenv("MATE_VERIFY_EXIT") && quitHandler_) quitHandler_();
    return;
  }
  webview_->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_PNG, st,
                          new CaptureDone(path, quitHandler_, webview_.get()));
  st->Release();
}

} // namespace mt
