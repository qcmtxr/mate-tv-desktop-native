#include "webview_bridge.h"
#include "file_range_stream.h"
#include "../common/protocol.h"

#include <algorithm>
#include <shlwapi.h>

namespace mt {

namespace {

// ---------- 小工具 ----------
std::string urlDecode(const std::string& s) {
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

std::string queryParamP(const std::string& uri) {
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

std::string propStr(JSContext* c, JSValueConst obj, const char* key) {
  JSValue v = JS_GetPropertyStr(c, obj, key);
  const char* s = (JS_IsUndefined(v) || JS_IsNull(v)) ? nullptr : JS_ToCString(c, v);
  std::string r = s ? s : "";
  if (s) JS_FreeCString(c, s);
  JS_FreeValue(c, v);
  return r;
}

uint64_t getFileSize(const std::wstring& p) {
  HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return 0;
  LARGE_INTEGER sz{};
  GetFileSizeEx(h, &sz);
  CloseHandle(h);
  return (uint64_t)(sz.QuadPart > 0 ? sz.QuadPart : 0);
}

// ---------- Web 消息处理器 ----------
const GUID IID_WebMsgH = IID_ICoreWebView2WebMessageReceivedEventHandler;
class WebMsgHandler : public HandlerBase<ICoreWebView2WebMessageReceivedEventHandler, &IID_WebMsgH> {
 public:
  explicit WebMsgHandler(WebViewBridge* owner) : owner_(owner) {}
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) override {
    if (!args) return S_OK;
    LPWSTR srcW = nullptr;
    args->get_Source(&srcW);
    std::string src = srcW ? wideToUtf8(srcW) : "";
    if (srcW) CoTaskMemFree(srcW);
    // 最小权限：只接受本虚拟主机的顶层文档消息
    if (src.rfind(kWebOriginPrefix, 0) != 0) {
      logLine("[ipc] rejected message from " + src);
      return S_OK;
    }
    LPWSTR jsonW = nullptr;
    if (FAILED(args->get_WebMessageAsJson(&jsonW)) || !jsonW) {
      if (jsonW) CoTaskMemFree(jsonW);
      return S_OK;
    }
    std::string jsonUtf8 = wideToUtf8(jsonW);
    CoTaskMemFree(jsonW);
    owner_->onWebMessage(jsonUtf8);
    return S_OK;
  }

 private:
  WebViewBridge* owner_;
};

// ---------- 自定义协议资源处理器 ----------
const GUID IID_WebResH = IID_ICoreWebView2WebResourceRequestedEventHandler;
class WebResHandler : public HandlerBase<ICoreWebView2WebResourceRequestedEventHandler, &IID_WebResH> {
 public:
  explicit WebResHandler(WebViewBridge* owner) : owner_(owner) {}
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) override {
    owner_->onResourceRequested(args);
    return S_OK;
  }

 private:
  WebViewBridge* owner_;
};

// ---------- 权限处理器（最小权限：全部拒绝；代码内无任何 clipboard API 调用） ----------
const GUID IID_PermH = IID_ICoreWebView2PermissionRequestedEventHandler;
class PermissionHandler : public HandlerBase<ICoreWebView2PermissionRequestedEventHandler, &IID_PermH> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) override {
    if (!args) return S_OK;
    args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
    return S_OK;
  }
};

// ---------- 导航拦截（对齐原版 will-navigate：只允许本地虚拟主机） ----------
const GUID IID_NavStartH = IID_ICoreWebView2NavigationStartingEventHandler;
class NavStartHandler : public HandlerBase<ICoreWebView2NavigationStartingEventHandler, &IID_NavStartH> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) override {
    if (!args) return S_OK;
    LPWSTR uriW = nullptr;
    args->get_Uri(&uriW);
    std::string uri = uriW ? wideToUtf8(uriW) : "";
    if (uriW) CoTaskMemFree(uriW);
    if (uri.rfind(kWebOriginPrefix, 0) == 0) return S_OK;
    logLine("[webview] blocked navigation to " + uri.substr(0, 120));
    args->put_Cancel(TRUE);
    return S_OK;
  }
};

// ---------- 新窗口拦截（对齐原版 setWindowOpenHandler deny） ----------
const GUID IID_NewWinH = IID_ICoreWebView2NewWindowRequestedEventHandler;
class NewWindowHandler : public HandlerBase<ICoreWebView2NewWindowRequestedEventHandler, &IID_NewWinH> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) override {
    if (!args) return S_OK;
    LPWSTR uriW = nullptr;
    args->get_Uri(&uriW);
    if (uriW) {
      logLine("[webview] blocked window.open to " + std::string(wideToUtf8(uriW)).substr(0, 120));
      CoTaskMemFree(uriW);
    }
    args->put_Handled(TRUE);  // 不创建新窗口，也不交给默认处理
    return S_OK;
  }
};

} // namespace

WebViewBridge::WebViewBridge(ScriptRuntime& runtime) : runtime_(runtime) {}

WebViewBridge::~WebViewBridge() { detach(); }

void WebViewBridge::attach(ICoreWebView2* webview, ICoreWebView2Environment* env) {
  if (!webview) return;
  webview_.reset(webview);
  if (env) env_.reset(env);
  if (!webview_) return;

  EventRegistrationToken tok{};
  webview_->add_WebResourceRequested(new WebResHandler(this), &tok);
  webview_->AddWebResourceRequestedFilter(L"matetv-wallpaper://*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
  webview_->AddWebResourceRequestedFilter(L"matetv-icon://*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
  webview_->add_WebMessageReceived(new WebMsgHandler(this), &tok);
  webview_->add_PermissionRequested(new PermissionHandler(), &tok);
  // 导航与新窗口策略：桌面页是唯一入口，其余一律拒绝
  webview_->add_NavigationStarting(new NavStartHandler(), &tok);
  webview_->add_NewWindowRequested(new NewWindowHandler(), &tok);
}

void WebViewBridge::detach() {
  webview_.reset();
  env_.reset();
  pending_.clear();
  // 重建后新页面又处于加载态：消息必须重新排队，等导航完成再补发
  loading_ = true;
}

// 从 {"kind":"event","channel":"...","payload":...} 提取 channel；非事件或解析失败返回空串。
static std::string eventChannelOf(const std::string& json) {
  const std::string tag = "\"channel\":\"";
  size_t a = json.find(tag);
  if (a == std::string::npos) return "";
  a += tag.size();
  size_t b = json.find('"', a);
  if (b == std::string::npos || b - a > 64) return "";
  return json.substr(a, b - a);
}

void WebViewBridge::postToWeb(const std::string& jsonUtf8) {
  if (!webview_ || loading_) {
    // 页面加载/重建期间排队，导航完成后补发。现有事件均为状态快照或幂等通知
    // （settings-changed / wallpaper-changed / media-* / icons-ready / apps-updated 等），
    // 同 channel 只保留最新一条：避免重放过期的连续变更与多份大 payload，队列也不会再被旧进度挤满。
    const std::string chan = eventChannelOf(jsonUtf8);
    if (!chan.empty()) {
      for (auto it = pending_.begin(); it != pending_.end();) {
        if (eventChannelOf(*it) == chan) it = pending_.erase(it);
        else ++it;
      }
    } else if (pending_.size() >= 256) {
      pending_.erase(pending_.begin());
    }
    pending_.push_back(jsonUtf8);
    return;
  }
  std::wstring w = utf8ToWide(jsonUtf8);
  webview_->PostWebMessageAsString(w.c_str());
}

void WebViewBridge::flushPending() {
  if (!webview_) {
    pending_.clear();
    return;
  }
  for (const auto& m : pending_) {
    std::wstring w = utf8ToWide(m);
    webview_->PostWebMessageAsString(w.c_str());
  }
  pending_.clear();
}

void WebViewBridge::onWebMessage(const std::string& jsonUtf8) {
  JSValue arg = JS_NewStringLen(runtime_.ctx(), jsonUtf8.c_str(), jsonUtf8.size());
  runtime_.callGlobal("__onWebMessage", 1, &arg);
  JS_FreeValue(runtime_.ctx(), arg);
}

void WebViewBridge::onNavigationCompleted(bool success, int webErrorStatus) {
  loading_ = false;
  if (!success) {
    runtime_.callGlobal("__onPageLoadFailed", 0, nullptr);
    return;
  }
  flushPending();
  runtime_.callGlobal("__onNavigationCompleted", 0, nullptr);
}

void WebViewBridge::onResourceRequested(ICoreWebView2WebResourceRequestedEventArgs* args) {
  if (!args || !env_) return;
  Ptr<ICoreWebView2WebResourceRequest> req;
  if (FAILED(args->get_Request(req.put())) || !req) return;
  LPWSTR uriW = nullptr;
  req->get_Uri(&uriW);
  std::string uri = uriW ? wideToUtf8(uriW) : "";
  if (uriW) CoTaskMemFree(uriW);

  bool isWp = uri.rfind("matetv-wallpaper:", 0) == 0;
  int kind = isWp ? 1 : 2;
  std::string pParam = queryParamP(uri);

  // 资源策略由宿主侧脚本裁决（__resourcePath），Web 页面无法自行决定可访问的文件。
  JSContext* c = runtime_.ctx();
  JSValue global = JS_GetGlobalObject(c);
  JSValue fn = JS_GetPropertyStr(c, global, "__resourcePath");
  JSValue policy = JS_UNDEFINED;
  if (JS_IsFunction(c, fn)) {
    JSValue a[2] = {JS_NewInt32(c, kind), JS_NewStringLen(c, pParam.c_str(), pParam.size())};
    policy = JS_Call(c, fn, JS_UNDEFINED, 2, a);
    JS_FreeValue(c, a[0]);
    JS_FreeValue(c, a[1]);
  }
  JS_FreeValue(c, fn);
  JS_FreeValue(c, global);
  if (JS_IsException(policy)) {
    runtime_.reportError(policy);
    JS_FreeValue(c, policy);
    policy = JS_NULL;
  }

  int status = 403;
  std::string file;
  std::string contentType = isWp ? "" : "image/png";
  std::string cacheControl = isWp ? "no-cache" : "public, max-age=31536000, immutable";
  bool cors = true;
  if (JS_IsObject(policy)) {
    std::string f = propStr(c, policy, "file");
    if (!f.empty()) {
      file = f;
      std::string ct = propStr(c, policy, "contentType");
      if (!ct.empty()) contentType = ct;
      status = 200;
    } else {
      std::string r = propStr(c, policy, "reason");
      status = r == "notfound" ? 404 : 403;
    }
  }
  JS_FreeValue(c, policy);

  if (status != 200 || file.empty()) {
    std::string reason = status == 403 ? "forbidden" : (status == 404 ? "not found" : "error");
    std::vector<uint8_t> body(reason.begin(), reason.end());
    IStream* st = SHCreateMemStream(body.data(), (UINT)body.size());
    Ptr<ICoreWebView2WebResourceResponse> resp;
    std::wstring rw = utf8ToWide(reason);
    env_->CreateWebResourceResponse(st, status, rw.c_str(), L"", resp.put());
    if (st) st->Release();
    if (resp) args->put_Response(resp.get());
    return;
  }

  uint64_t total = getFileSize(utf8ToWide(file));
  uint64_t rangeStart = 0, rangeEnd = total ? total - 1 : 0;
  int respStatus = 200;
  std::string contentRange;

  Ptr<ICoreWebView2HttpRequestHeaders> rh;
  // 空文件不解析 Range：否则 total-1 下溢，并会向 WebView 承诺 1 字节却无数据可读
  if (total > 0 && SUCCEEDED(req->get_Headers(rh.put())) && rh) {
    LPWSTR rangeVal = nullptr;
    if (SUCCEEDED(rh->GetHeader(L"Range", &rangeVal)) && rangeVal) {
      std::string rv = wideToUtf8(rangeVal);
      if (rv.rfind("bytes=", 0) == 0) {
        std::string spec = rv.substr(6);
        size_t dash = spec.find('-');
        if (dash != std::string::npos) {
          uint64_t s = (dash > 0) ? (uint64_t)_strtoui64(spec.substr(0, dash).c_str(), nullptr, 10) : 0;
          uint64_t e = total - 1;
          if (dash == 0) { // 后缀范围 bytes=-N：取末尾 N 字节
            uint64_t n = (uint64_t)_strtoui64(spec.substr(1).c_str(), nullptr, 10);
            if (n > 0) s = (n >= total) ? 0 : (total - n);
          } else if (dash + 1 < spec.size()) {
            e = (uint64_t)_strtoui64(spec.substr(dash + 1).c_str(), nullptr, 10);
          }
          // 浏览器（尤其视频 Range 探测）常给超出文件长度的 e，必须夹到 total-1，
          // 否则 Content-Range 越界且 FileRangeStream 承诺的字节数远大于实际文件。
          if (e >= total) e = total - 1;
          if (s <= e && s < total) {
            rangeStart = s;
            rangeEnd = e;
            respStatus = 206;
            contentRange = "bytes " + std::to_string(s) + "-" + std::to_string(e) + "/" + std::to_string(total);
          }
        }
      }
      CoTaskMemFree(rangeVal);
    }
  }

  uint64_t len = rangeEnd >= rangeStart ? (rangeEnd - rangeStart + 1) : 0;
  auto* stream = new FileRangeStream(utf8ToWide(file), rangeStart, len);
  std::string headers = "Content-Type: " + (contentType.empty() ? "application/octet-stream" : contentType) +
                        "\r\nAccept-Ranges: bytes\r\nCache-Control: " + cacheControl;
  if (cors) headers += "\r\nAccess-Control-Allow-Origin: *";
  if (!contentRange.empty()) headers += "\r\nContent-Range: " + contentRange;
  std::wstring hw = utf8ToWide(headers);
  std::wstring reasonW = respStatus == 206 ? L"Partial Content" : L"OK";
  Ptr<ICoreWebView2WebResourceResponse> resp;
  env_->CreateWebResourceResponse(stream, respStatus, reasonW.c_str(), hw.c_str(), resp.put());
  stream->Release();
  if (resp) args->put_Response(resp.get());
}

} // namespace mt
