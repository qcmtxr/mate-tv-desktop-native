#include "native_helper.h"

#include <algorithm>

namespace mt {

namespace {

// 重启退避与原 Node 版实现保持一致（4s）
constexpr uint64_t kRestartDelayMs = 4000;
constexpr uint64_t kWatchdogTickMs = 100;
// 收到首个输出行后必须存活这么久，才认定为"真的健康"并清零失败计数。
// 否则"启动→输出一行→立刻崩溃"每次都会清零计数，形成无限重启。
constexpr uint64_t kHealthyAfterMs = 3000;

std::string trimLine(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) b++;
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) e--;
  return s.substr(b, e - b);
}

} // namespace

NativeHelper::~NativeHelper() { stop(); }

bool NativeHelper::available() const {
  if (appRootW_.empty()) return false;
  std::wstring exe = appRootW_ + L"\\scripts\\matetv-helper.exe";
  return GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool NativeHelper::start() {
  if (stopped_) return false;
  std::lock_guard<std::mutex> life(lifecycleMu_);
  return startLocked();
}

// 调用方必须已持有 lifecycleMu_。watchdog 线程在持有该锁时重启助手，
// 若这里再次加锁（std::mutex 非递归）会造成死锁：助手再也拉不起来，
// 且后续 stop() 永久阻塞（退出流程卡死）。
bool NativeHelper::startLocked() {
  if (stopped_) return false;
  if (running_.load()) return true;
  // 助手进程退出后旧 reader 线程已结束但可能尚未 join：
  // joinable 状态下对 std::thread 做 move 赋值会触发 std::terminate，必须先 join。
  if (reader_.joinable()) reader_.join();
  // 必须在 spawn() 覆盖成员之前关闭上一轮的三个句柄：否则关掉的是新管道的
  // hStdin_/hStdout_/hProcess_，子进程 stdin 立刻 EOF 秒退、音乐卡永久空态。
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (hStdin_) { CloseHandle(hStdin_); hStdin_ = nullptr; }
    if (hStdout_) { CloseHandle(hStdout_); hStdout_ = nullptr; }
    if (hProcess_) { CloseHandle(hProcess_); hProcess_ = nullptr; }
  }
  if (!spawn()) return false;
  running_.store(true);
  {
    std::lock_guard<std::mutex> lk(mu_);
    // 不清零 failStreak_：连续失败要按"生命周期"累计（spawn 成功但子进程立刻退出也计入），
    // 否则启动即崩的助手会无限每 4s 重启一次。健康判定见 handleLine / watchdogLoop。
    sawValidLine_ = false;
    healthyAtMs_ = 0;
    restartAtMs_ = 0;
  }
  reader_ = std::thread([this] { readerLoop(); });
  if (!watchdog_.joinable()) watchdog_ = std::thread([this] { watchdogLoop(); });
  return true;
}

bool NativeHelper::spawn() {
  std::wstring exe = appRootW_ + L"\\scripts\\matetv-helper.exe";
  if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return false;

  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE hInRead = nullptr, hInWrite = nullptr, hOutRead = nullptr, hOutWrite = nullptr;
  if (!CreatePipe(&hInRead, &hInWrite, &sa, 0)) return false;
  if (!CreatePipe(&hOutRead, &hOutWrite, &sa, 0)) {
    CloseHandle(hInRead);
    CloseHandle(hInWrite);
    return false;
  }
  SetHandleInformation(hInWrite, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(hOutRead, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = hInRead;
  si.hStdOutput = hOutWrite;
  si.hStdError = hOutWrite;
  PROCESS_INFORMATION pi{};
  std::wstring cmdLine = L"\"" + exe + L"\"";
  std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
  cmdBuf.push_back(0);
  BOOL ok = CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                           nullptr, nullptr, &si, &pi);
  CloseHandle(hInRead);
  CloseHandle(hOutWrite);
  if (!ok) {
    CloseHandle(hInWrite);
    CloseHandle(hOutRead);
    return false;
  }
  CloseHandle(pi.hThread);
  hProcess_ = pi.hProcess;
  hStdin_ = hInWrite;
  hStdout_ = hOutRead;
  return true;
}

void NativeHelper::stop() {
  if (stopped_.exchange(true)) return;
  std::lock_guard<std::mutex> life(lifecycleMu_);

  HANDLE hProc = nullptr;
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (hStdin_) {
      const char* q = "quit\n";
      DWORD wr = 0;
      WriteFile(hStdin_, q, (DWORD)strlen(q), &wr, nullptr);
    }
    hProc = hProcess_;
  }
  // 等待助手自行退出，超时则强制结束，避免 join 被永久阻塞。
  if (hProc) {
    if (WaitForSingleObject(hProc, 1000) == WAIT_TIMEOUT) TerminateProcess(hProc, 0);
  }

  if (reader_.joinable()) reader_.join();
  if (watchdog_.joinable()) watchdog_.join();
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (hStdin_) { CloseHandle(hStdin_); hStdin_ = nullptr; }
    if (hStdout_) { CloseHandle(hStdout_); hStdout_ = nullptr; }
    if (hProcess_) { CloseHandle(hProcess_); hProcess_ = nullptr; }
  }
  running_.store(false);
  failPending();
}

void NativeHelper::failPending() {
  std::vector<HelperReply> replies;
  {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& kv : pending_) if (kv.second.reply) replies.push_back(kv.second.reply);
    pending_.clear();
  }
  for (auto& r : replies) r(false, "");
}

bool NativeHelper::command(const std::string& cmd) {
  if (stopped_) return false;
  if (!start()) return false;
  std::lock_guard<std::mutex> lk(mu_);
  if (!hStdin_) return false;
  std::string line = cmd + "\n";
  DWORD wr = 0;
  BOOL ok = WriteFile(hStdin_, line.data(), (DWORD)line.size(), &wr, nullptr);
  return ok && wr == line.size();
}

void NativeHelper::request(const std::string& cmd, uint32_t timeoutMs, HelperReply reply) {
  if (stopped_ || !start()) {
    if (reply) reply(false, "");
    return;
  }
  {
    std::lock_guard<std::mutex> lk(mu_);
    // 在途请求上限：每条命令经同步 WriteFile 写入 4KB 管道，子进程若卡死不读 stdin，
    // 无上限积压会把管道写满、持 mu_ 阻塞在 WriteFile 上，进而卡死 watchdog 超时清理与 stop()。
    // 32 条小命令远小于管道容量，写满风险被封住。
    if (!hStdin_ || pending_.size() >= 32) {
      if (reply) reply(false, "");
      return;
    }
    int id = nextId_++;
    pending_[id] = Pending{std::move(reply), nowMs() + (timeoutMs ? timeoutMs : 8000)};
    std::string line = "R" + std::to_string(id) + " " + cmd + "\n";
    DWORD wr = 0;
    BOOL ok = WriteFile(hStdin_, line.data(), (DWORD)line.size(), &wr, nullptr);
    if (!ok || wr != line.size()) {
      auto it = pending_.find(id);
      HelperReply r = (it != pending_.end()) ? it->second.reply : nullptr;
      pending_.erase(id);
      if (r) r(false, "");
    }
  }
}

void NativeHelper::handleLine(const std::string& raw) {
  std::string line = trimLine(raw);
  if (line.empty()) return;
  if (line[0] == '#') {
    size_t sp = line.find(' ');
    int id = 0;
    std::string result;
    if (sp > 1) {
      id = atoi(line.substr(1, sp - 1).c_str());
      result = line.substr(sp + 1);
    } else if (sp == std::string::npos) {
      id = atoi(line.substr(1).c_str());
    }
    HelperReply reply;
    {
      std::lock_guard<std::mutex> lk(mu_);
      auto it = pending_.find(id);
      if (it == pending_.end()) return;
      reply = it->second.reply;
      pending_.erase(it);
    }
    if (reply) reply(true, result);
    // 完成一次真实请求-响应，说明助手确实在工作：直接判定健康并清零失败计数。
    {
      std::lock_guard<std::mutex> lk(mu_);
      failStreak_ = 0;
      healthyAtMs_ = 0;
      sawValidLine_ = true;
    }
    return;
  }
  if (line[0] == '{') {
    {
      std::lock_guard<std::mutex> lk(mu_);
      sawValidLine_ = true;
      // 首行只起"存活确认"作用；健康清零延后到稳定存活 kHealthyAfterMs（见 watchdogLoop）
      if (!healthyAtMs_) healthyAtMs_ = nowMs() + kHealthyAfterMs;
    }
    // 助手固定输出 {"type":"progress",...} 走进度通道，其余走状态通道（与原 Node 版一致）
    if (line.rfind("{\"type\":\"progress\"", 0) == 0) {
      if (progressHandler_) progressHandler_(line);
      return;
    }
    // unsupported 通知只走 unsupportedHandler_（MediaManager 同样投递 helperState）：
    // 此前还会落到下面的 stateHandler_，同一条消息被投递两次；精确匹配字段避免歌名含 unsupported 误触发。
    if (line.find("\"unsupported\":true") != std::string::npos) {
      if (unsupportedHandler_) unsupportedHandler_(line);
      return;
    }
    if (stateHandler_) stateHandler_(line);
  }
}

void NativeHelper::readerLoop() {
  std::string buf;
  size_t scanPos = 0;  // 已扫描确认无换行的前缀长度：16KB 分片追加时只扫新字节，避免单行大 JSON 反复全量 find 成 O(N^2)
  char chunk[16384];
  for (;;) {
    HANDLE h = nullptr;
    {
      std::lock_guard<std::mutex> lk(mu_);
      h = hStdout_;
    }
    if (!h) break;
    DWORD rd = 0;
    if (!ReadFile(h, chunk, sizeof(chunk), &rd, nullptr) || rd == 0) break;
    buf.append(chunk, rd);
    size_t pos;
    while ((pos = buf.find('\n', scanPos)) != std::string::npos) {
      std::string line = buf.substr(0, pos);
      buf.erase(0, pos + 1);
      scanPos = 0;
      handleLine(line);
    }
    scanPos = buf.size();
    // 单行状态 JSON 可携带 base64 封面；上限仅用于兜底异常/失控的无换行输出。
    if (buf.size() > (8u << 20)) { buf.clear(); scanPos = 0; }
  }
  onProcessExit();
}

void NativeHelper::onProcessExit() {
  running_.store(false);
  failPending();
  // 进程退出：通知媒体通道"无播放"，并按原策略延迟重启。
  if (stateHandler_) stateHandler_("{\"has\":false,\"pos\":0,\"dur\":0}");
  if (stopped_) return;
  bool giveUp = false;
  {
    std::lock_guard<std::mutex> lk(mu_);
    // 只有"活过稳定期"或"完成过一次真实请求"的实例才算健康退出：
    // 输出过首行但没到 healthyAtMs_ 就崩，仍按失败累计。
    bool healthy = sawValidLine_ && healthyAtMs_ == 0;
    if (!healthy) {
      failStreak_++;
      if (failStreak_ >= 3) giveUp = true;
    }
    sawValidLine_ = false;
    healthyAtMs_ = 0;
    if (!giveUp) restartAtMs_ = nowMs() + kRestartDelayMs;
  }
  if (giveUp) logLine("[helper] failed 3 times in a row; giving up restart");
}

void NativeHelper::watchdogLoop() {
  while (!stopped_.load()) {
    std::vector<HelperReply> expired;
    bool doRestart = false;
    {
      std::lock_guard<std::mutex> lk(mu_);
      uint64_t now = nowMs();
      for (auto it = pending_.begin(); it != pending_.end();) {
        if (it->second.dueMs <= now) {
          if (it->second.reply) expired.push_back(it->second.reply);
          it = pending_.erase(it);
        } else {
          ++it;
        }
      }
      if (!running_.load() && restartAtMs_ && now >= restartAtMs_) {
        restartAtMs_ = 0;
        doRestart = true;
      }
      // 活过稳定期：确认这是健康实例，清零失败计数（"输出一行就崩"永远走不到这里）
      if (healthyAtMs_ && now >= healthyAtMs_) {
        healthyAtMs_ = 0;
        failStreak_ = 0;
      }
    }
    for (auto& r : expired) r(false, "");

    if (doRestart && !stopped_.load()) {
      // 旧 reader 线程随进程退出而结束，先回收再拉起新实例。
      // 这里已持有 lifecycleMu_：必须调用不加锁的 startLocked()。
      std::lock_guard<std::mutex> life(lifecycleMu_);
      if (reader_.joinable()) reader_.join();
      if (!stopped_.load()) {
        if (!startLocked()) {
          std::lock_guard<std::mutex> lk(mu_);
          restartAtMs_ = nowMs() + kRestartDelayMs;
        }
      }
    }
    Sleep(kWatchdogTickMs);
  }
}

} // namespace mt
