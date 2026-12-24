#include "bridge.h"

namespace mt {

Bridge::Bridge(ScriptRuntime& runtime, HostServices& host)
    : runtime_(runtime), host_(host), js_(runtime, host, web_), web_(runtime) {}

Bridge::~Bridge() = default;

void Bridge::install() { js_.install(); }

void Bridge::attachWebView(ICoreWebView2* webview, ICoreWebView2Environment* env) {
  web_.attach(webview, env);
}

void Bridge::detachWebView() { web_.detach(); }

void Bridge::releaseWebChannel() { web_.detach(); }

void Bridge::onHostEvent(const char* name, const std::string& payload) {
  js_.onHostEvent(name, payload);
}

} // namespace mt
