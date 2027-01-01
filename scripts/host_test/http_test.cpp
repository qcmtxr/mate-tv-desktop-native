// 网络层契约测试：真实 SystemManager + 真实 WinHTTP + 真实端点。
// 覆盖：200 正常取回、301 不跟随重定向、404 错误码透出、超时有界、shutdownHttp 有界回收、
//       退出后再发请求与二次 shutdown 不崩溃。
#include "host/system_manager.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace mt;

static uint64_t tickMs() {
  return (uint64_t)GetTickCount64();
}

struct Result {
  HttpReply reply;
  std::atomic<bool> done{false};
  uint64_t elapsedMs = 0;
};

// 发起请求并等待回调，最多 waitMs 毫秒。
static bool fetch(SystemManager& sm, const wchar_t* url, const std::string& headers, uint32_t timeoutMs,
                  size_t maxBytes, int waitMs, Result& out) {
  uint64_t t0 = tickMs();
  sm.httpGet(url, headers, timeoutMs, maxBytes, L"", [&out, t0](HttpReply r) {
    out.reply = std::move(r);
    out.elapsedMs = tickMs() - t0;
    out.done.store(true);
  });
  for (int i = 0; i < waitMs / 20; i++) {
    if (out.done.load()) return true;
    Sleep(20);
  }
  return out.done.load();
}

int main() {
  int fail = 0;
  const char* ua = "User-Agent: MateTV-Test\r\nAccept: application/vnd.github+json\r\n";

  {
    SystemManager sm;

    // 1) 200：正常正文
    {
      Result r;
      bool ok = fetch(sm, L"https://api.github.com/repos/qcmtxr/mate-tv-desktop/releases/latest",
                      ua, 8000, 512 * 1024, 20000, r);
      bool pass = ok && r.reply.status == 200 && r.reply.body.size() > 50 && r.reply.body[0] == '{';
      printf("%s http.200 status=%d bytes=%zu %llums\n", pass ? "OK" : "FAIL", r.reply.status,
             r.reply.body.size(), (unsigned long long)r.elapsedMs);
      if (!pass) fail++;
    }

    // 2) 重定向：显式跟随（302 → 具体页面），最终必须拿到 200 正文。
    //    URL 由驱动注入（host_test.py 起本地 127.0.0.1 的 302 服务：离线可跑，不受第三方站点可达性影响）；
    //    未注入时回退到 github.com releases/latest。
    {
      const char* injected = std::getenv("MATE_HTTP_TEST_REDIRECT_URL");
      const std::string url8 = (injected && *injected)
          ? std::string(injected) : std::string("https://github.com/qcmtxr/mate-tv-desktop/releases/latest");
      const std::wstring url(url8.begin(), url8.end());
      Result r;
      bool ok = fetch(sm, url.c_str(), ua, 8000, 512 * 1024, 20000, r);
      bool pass = ok && r.reply.status == 200 && r.reply.body.size() > 1000;
      printf("%s http.redirectFollow status=%d bytes=%zu %llums\n", pass ? "OK" : "FAIL", r.reply.status,
             r.reply.body.size(), (unsigned long long)r.elapsedMs);
      if (!pass) fail++;
    }

    // 3) 404：错误码透出，正文不再读取
    {
      Result r;
      bool ok = fetch(sm, L"https://api.github.com/repos/qcmtxr/mate-tv-nonexistent-probe/", ua, 8000,
                      256 * 1024, 15000, r);
      bool pass = ok && r.reply.status == 404;
      printf("%s http.404 status=%d %llums\n", pass ? "OK" : "FAIL", r.reply.status,
             (unsigned long long)r.elapsedMs);
      if (!pass) fail++;
    }

    // 4) 超时：不可达地址，1.5s 超时必须在有界时间内回调（而不是永久挂住工作线程）
    {
      Result r;
      bool ok = fetch(sm, L"http://10.255.255.1/", "", 1500, 64 * 1024, 12000, r);
      bool pass = ok && r.reply.status == 0 && r.elapsedMs < 9000;
      printf("%s http.timeout status=%d %llums (limit=1500)\n", pass ? "OK" : "FAIL", r.reply.status,
             (unsigned long long)r.elapsedMs);
      if (!pass) fail++;
    }

    // 5) shutdown 有界：3 个在途慢请求，shutdownHttp 必须在约 2s 上限内返回
    {
      for (int i = 0; i < 3; i++)
        sm.httpGet(L"http://10.255.255.1/", "", 9000, 64 * 1024, L"", [](HttpReply) {});
      uint64_t t0 = tickMs();
      sm.shutdownHttp();
      uint64_t d = tickMs() - t0;
      bool pass = d <= 2600;
      printf("%s http.shutdownBound %llums (limit=2000+)\n", pass ? "OK" : "FAIL", (unsigned long long)d);
      if (!pass) fail++;
    }

    // 6) shutdown 之后的再次请求与二次 shutdown：不崩溃、仍可正常完成一次真实请求
    {
      Result r;
      bool ok = fetch(sm, L"https://api.github.com/repos/qcmtxr/mate-tv-desktop", ua, 8000, 256 * 1024,
                      20000, r);
      sm.shutdownHttp();
      sm.shutdownHttp();
      bool pass = ok && r.reply.status == 200;
      printf("%s http.afterShutdown status=%d\n", pass ? "OK" : "FAIL", r.reply.status);
      if (!pass) fail++;
    }
  }  // SystemManager 析构（内部还会再 shutdownHttp 一次）

  printf("SUMMARY http_failures=%d\n", fail);
  return fail == 0 ? 0 : 1;
}