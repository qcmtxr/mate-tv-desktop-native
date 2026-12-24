#include "webview_host.h"
#include "../bridge/webview_bridge.h"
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
  EnvOptions() {
    char b[8]{};
    std::wstring args = L"--no-proxy-server --force-device-scale-factor=1";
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
    auto* done = new ExecScriptDone(domOut);
    done->setQuitHandler(quitHandler_);
    if (webview_) webview_->ExecuteScript(script, done);
    else delete done;
    return S_OK;
  }

 private:
  std::wstring out_;
  GUID iid_{};
  std::function<void()> quitHandler_;
  ICoreWebView2* webview_ = nullptr;
};

using CreateEnvWithOptionsFn = HRESULT(STDAPICALLTYPE*)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
                                                            ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

} // namespace

WebViewHost::~WebViewHost() { close(); }

bool WebViewHost::create(HWND hwnd, const std::wstring& appRootW, WebViewBridge* bridge) {
  hwnd_ = hwnd;
  appRootW_ = appRootW;
  bridge_ = bridge;
  closed_ = false;
  markBoot("webview_create");

  if (!loaderDll_) {
    loaderDll_ = LoadLibraryW(L"WebView2Loader.dll");
    if (!loaderDll_) loaderDll_ = LoadLibraryW((appRootW_ + L"\\WebView2Loader.dll").c_str());
  }
  if (!loaderDll_) {
    logLine("[webview] WebView2Loader.dll not found");
    return false;
  }
  auto createFn = (CreateEnvWithOptionsFn)GetProcAddress(loaderDll_, "CreateCoreWebView2EnvironmentWithOptions");
  if (!createFn) {
    logLine("[webview] export missing");
    return false;
  }

  // 控制器创建完成后才注册 Bridge 通道
  class ControllerCompleted : public HandlerBase<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, nullptr> {
   public:
    ControllerCompleted(WebViewHost* owner, WebViewBridge* bridge) : owner_(owner), bridge_(bridge) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
      if (!ppv) return E_POINTER;
      if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler)) {
        *ppv = this;
        AddRef();
        return S_OK;
      }
      *ppv = nullptr;
      return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* created) override {
      if (FAILED(result) || !created) {
        logLine("[webview] controller creation failed hr=" + std::to_string(result));
        return S_OK;
      }
      owner_->controller_.reset(created);

      Ptr<ICoreWebView2> wv;
      created->get_CoreWebView2(wv.put());
      owner_->webview_.reset(wv.get());
      if (owner_->webview_) {
        Ptr<ICoreWebView2_3> wv3;
        owner_->webview_->QueryInterface(IID_ICoreWebView2_3, (void**)wv3.put());
        if (wv3) {
          HRESULT hrMap = wv3->SetVirtualHostNameToFolderMapping(
              kVirtualHostName, (owner_->appRootW_ + L"\\renderer").c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
          logLine("[webview] SetVirtualHostNameToFolderMapping hr=" + std::to_string(hrMap));
          owner_->webview3_.reset(wv3.get());
        }
        Ptr<ICoreWebView2Settings> settings;
        if (SUCCEEDED(owner_->webview_->get_Settings(settings.put())) && settings) {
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
        if (SUCCEEDED(owner_->webview_->get_Settings(settings.put())) && settings &&
            SUCCEEDED(settings->QueryInterface(IID_ICoreWebView2Settings3, (void**)settings3.put())) && settings3) {
          settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
        }
      }

      Ptr<ICoreWebView2Controller3> ctrl3;
      owner_->controller_->QueryInterface(IID_ICoreWebView2Controller3, (void**)ctrl3.put());
      if (ctrl3) {
        ctrl3->put_ShouldDetectMonitorScaleChanges(FALSE);
        ctrl3->put_RasterizationScale(1.0);
      }
      owner_->updateBounds();
      owner_->controller_->put_IsVisible(TRUE);

      if (owner_->webview_) {
        // Bridge 注册 WebView→Native 通道（消息、资源、权限）
        if (bridge_) bridge_->attach(owner_->webview_.get(), owner_->env_.get());

        // 导航完成 → Bridge（消息缓存补发）+ WebViewHost（视觉验证钩子）
        class NavHandler : public HandlerBase<ICoreWebView2NavigationCompletedEventHandler, nullptr> {
         public:
          NavHandler(WebViewHost* owner, WebViewBridge* bridge) : owner_(owner), bridge_(bridge) {}
          HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (!ppv) return E_POINTER;
            if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICoreWebView2NavigationCompletedEventHandler)) {
              *ppv = this;
              AddRef();
              return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
          }
          HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) override {
            BOOL ok = FALSE;
            int status = 0;
            if (args) {
              args->get_IsSuccess(&ok);
              COREWEBVIEW2_WEB_ERROR_STATUS st{};
              args->get_WebErrorStatus(&st);
              status = (int)st;
            }
            if (bridge_) bridge_->onNavigationCompleted(ok != FALSE, status);
            owner_->onNavigationCompleted(ok != FALSE, status);
            return S_OK;
          }

         private:
          WebViewHost* owner_;
          WebViewBridge* bridge_;
        };
        EventRegistrationToken navTok{};
        owner_->webview_->add_NavigationCompleted(new NavHandler(owner_, bridge_), &navTok);

        // 渲染进程崩溃恢复（对齐原版 unresponsive 兜底：重载限 2 次）
        class ProcFailHandler : public HandlerBase<ICoreWebView2ProcessFailedEventHandler, nullptr> {
         public:
          explicit ProcFailHandler(WebViewHost* owner) : owner_(owner) { iid_ = IID_ICoreWebView2ProcessFailedEventHandler; }
          HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (!ppv) return E_POINTER;
            if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, iid_)) { *ppv = this; AddRef(); return S_OK; }
            *ppv = nullptr;
            return E_NOINTERFACE;
          }
          HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) override {
            if (!args) return S_OK;
            COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
            args->get_ProcessFailedKind(&kind);
            logLine("[webview] process failed kind=" + std::to_string((int)kind));
            if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) return S_OK;  // 环境已死，无处重载
            if (owner_->processReloads_ >= 2) {
              logLine("[webview] render process failed repeatedly, giving up reload");
              return S_OK;
            }
            owner_->processReloads_++;
            owner_->webview_->Navigate(kWebIndexUrl);
            return S_OK;
          }

         private:
          WebViewHost* owner_;
          GUID iid_{};
        };
        EventRegistrationToken procTok{};
        owner_->webview_->add_ProcessFailed(new ProcFailHandler(owner_), &procTok);

        // 注入 Web 层桥接脚本（window.desktop 白名单通道）
        std::string bridgePath = wideToUtf8(owner_->appRootW_) + "\\js\\bridge.js";
        FILE* f = fopen(bridgePath.c_str(), "rb");
        if (f) {
          fseek(f, 0, SEEK_END);
          long sz = ftell(f);
          fseek(f, 0, SEEK_SET);
          std::string code(sz > 0 ? sz : 0, '\0');
          if (sz > 0) fread(code.data(), 1, (size_t)sz, f);
          fclose(f);
          std::wstring wcode = utf8ToWide(code);
          owner_->webview_->AddScriptToExecuteOnDocumentCreated(wcode.c_str(), nullptr);
        } else {
          logLine("[webview] bridge.js missing!");
        }
        owner_->markBoot("navigate");
        owner_->webview_->Navigate(kWebIndexUrl);
        // 显示兜底：骨架信号与导航完成都没到时不无限等待
        if (owner_->hwnd_ && !owner_->shownOnce_) {
          SetTimer(owner_->hwnd_, IDT_BOOT_SHOW_FALLBACK, kBootShowFallbackMs, nullptr);
          owner_->fallbackArmed_ = true;
        }

        if (GetEnvironmentVariableA("MATE_VERIFY_SHOT", nullptr, 0)) {
          SetTimer(owner_->hwnd_, IDT_VERIFY_CAPTURE, 6000, nullptr);
          SetTimer(owner_->hwnd_, IDT_VERIFY_EXIT, 20000, nullptr);
        }
      }
      return S_OK;
    }

   private:
    WebViewHost* owner_;
    WebViewBridge* bridge_;
  };

  class EnvironmentCompleted : public HandlerBase<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, nullptr> {
   public:
    EnvironmentCompleted(WebViewHost* owner, WebViewBridge* bridge) : owner_(owner), bridge_(bridge) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
      if (!ppv) return E_POINTER;
      if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler)) {
        *ppv = this;
        AddRef();
        return S_OK;
      }
      *ppv = nullptr;
      return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment* env) override {
      if (FAILED(result) || !env) {
        logLine("[webview] environment creation failed hr=" + std::to_string(result));
        MessageBoxW(owner_->hwnd_, L"WebView2 运行时初始化失败，请安装或修复 Microsoft Edge WebView2 Runtime。",
                    L"MateTV Desktop", MB_ICONERROR | MB_OK);
        if (owner_->quitHandler_) owner_->quitHandler_();
        return S_OK;
      }
      owner_->env_.reset(env);
      owner_->env_->CreateCoreWebView2Controller(owner_->hwnd_, new ControllerCompleted(owner_, bridge_));
      return S_OK;
    }

   private:
    WebViewHost* owner_;
    WebViewBridge* bridge_;
  };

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
  HRESULT hr = createFn(nullptr, userDataDir.c_str(), opts.get(),
                        new EnvironmentCompleted(this, bridge));
  if (FAILED(hr)) {
    char b[32];
    snprintf(b, 32, "0x%08X", (unsigned)hr);
    logLine(std::string("[webview] CreateCoreWebView2EnvironmentWithOptions failed hr=") + b);
    return false;
  }
  return true;
}

void WebViewHost::close() {
  // 启动中退出：此后到达的骨架信号与超时兜底都不再显示窗口
  closed_ = true;
  if (fallbackArmed_ && hwnd_) {
    KillTimer(hwnd_, IDT_BOOT_SHOW_FALLBACK);
    fallbackArmed_ = false;
  }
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
