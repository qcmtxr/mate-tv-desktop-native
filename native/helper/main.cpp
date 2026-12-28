// mate-tv-helper: native replacement for the resident PowerShell workers.
#include "common.h"
#include "smtc.h"
#include "sysinfo.h"
#include <io.h>
#include <fcntl.h>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <iostream>
#include <dbghelp.h>

// 本工具链（GCC14 MinGW-w64, -static）的 libsupc++ 未提供 __cxa_pure_virtual 的
// 实体：PE 弱 extern 落空后 ld 把调用点指到 0x100000000（ASLR 下 = 模块基址-0x40000000），
// 异常 landing pad 一经触达即跳到非法地址（0xC0000005）。
// 这里给出强定义兜底：正常流程不应被调用。
extern "C" void __cxa_pure_virtual() {
  fprintf(stderr, "fatal: pure virtual call\n");
  fflush(stderr);
  std::terminate();
}

// 诊断用：未处理异常时用 dbghelp 回溯调用栈写入日志。
static void dumpStackFrame(FILE* f, HANDLE proc, HANDLE thread, CONTEXT* ctx, uintptr_t modBase) {
  SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
  if (!SymInitialize(proc, nullptr, TRUE)) {
    fprintf(f, "  SymInitialize failed\n");
    return;
  }
  STACKFRAME64 sf{};
  sf.AddrPC.Offset = ctx->Rip;
  sf.AddrPC.Mode = AddrModeFlat;
  sf.AddrFrame.Offset = ctx->Rbp;
  sf.AddrFrame.Mode = AddrModeFlat;
  sf.AddrStack.Offset = ctx->Rsp;
  sf.AddrStack.Mode = AddrModeFlat;
  IMAGEHLP_SYMBOL64* sym = (IMAGEHLP_SYMBOL64*)alloca(sizeof(IMAGEHLP_SYMBOL64) + 256);
  for (int i = 0; i < 24; i++) {
    if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, thread, &sf, ctx, nullptr,
                     SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
      break;
    DWORD64 pc = sf.AddrPC.Offset;
    if (!pc) break;
    memset(sym, 0, sizeof(IMAGEHLP_SYMBOL64) + 256);
    sym->SizeOfStruct = sizeof(IMAGEHLP_SYMBOL64);
    sym->MaxNameLength = 255;
    DWORD64 disp = 0;
    if (SymGetSymFromAddr64(proc, pc, &disp, sym))
      fprintf(f, "  #%02d %s+0x%llx\n", i, sym->Name, (unsigned long long)disp);
    else
      fprintf(f, "  #%02d pc=%llx base_off=0x%llx\n", i, (unsigned long long)pc,
              (unsigned long long)((uintptr_t)pc - modBase));
  }
  SymCleanup(proc);
}

static LONG WINAPI crashReport(EXCEPTION_POINTERS* ep) {
  const char* lad = getenv("LOCALAPPDATA");
  std::string path = (lad ? std::string(lad) + "\\MateTVDesktop" : ".") + std::string("\\helper-crash.log");
  // 覆盖写：只保留最后一次崩溃现场，带本地时间，避免过期记录误导排查
  FILE* f = fopen(path.c_str(), "wb");
  if (f) {
    HMODULE base = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)&crashReport, &base);
    uintptr_t modBase = (uintptr_t)base;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(f, "=== %04d-%02d-%02d %02d:%02d:%02d crash code=%08lx ea=%p rip=%p rip_off=0x%llx base=%p\n",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
            (unsigned long)ep->ExceptionRecord->ExceptionCode,
            ep->ExceptionRecord->ExceptionAddress,
            (void*)ep->ContextRecord->Rip,
            (unsigned long long)((uintptr_t)ep->ContextRecord->Rip - modBase),
            (void*)base);
    dumpStackFrame(f, GetCurrentProcess(), GetCurrentThread(), ep->ContextRecord, modBase);
    fclose(f);
  }
  return EXCEPTION_EXECUTE_HANDLER;
}

struct Job {
  std::string id;
  std::string cmd;
  std::string arg;
};

static std::mutex qMu;
static std::condition_variable qCv;
static std::deque<Job> qControl;
static std::deque<Job> qNet;
static std::deque<Job> qBri;
static std::atomic<bool> gStopping{false};

static void runJob(const Job& j) {
  std::string r;
  if (j.cmd == "vol") r = sysVolGet();
  else if (j.cmd == "vol!") r = sysVolSet(atoi(j.arg.c_str()));
  else if (j.cmd == "bri") r = sysBriGet();
  else if (j.cmd == "bri!") r = sysBriSet(atoi(j.arg.c_str()));
  else if (j.cmd == "bt") r = sysBtCount();
  else if (j.cmd == "net") r = sysNet();
  else r = "null";
  outLine("#" + j.id + " " + r);
}

// kind: 0=vol/setting, 1=net/bt, 2=bri（WMI 亮度查询串行时会拖慢音量，单独分线程）
static void worker(int kind) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  std::deque<Job>& q = kind == 1 ? qNet : kind == 2 ? qBri : qControl;
  for (;;) {
    Job j;
    {
      std::unique_lock<std::mutex> lk(qMu);
      qCv.wait(lk, [&] { return gStopping.load() || !q.empty(); });
      if (gStopping.load() && q.empty()) break;
      if (q.empty()) continue;
      j = q.front();
      q.pop_front();
    }
    runJob(j);
  }
  CoUninitialize();
}

int main() {
  SetUnhandledExceptionFilter(crashReport);
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
  startMediaThread();
  std::thread wc(worker, 0);
  std::thread wn(worker, 1);
  std::thread wb(worker, 2);
  std::string line;
  while (std::getline(std::cin, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    if (line == "quit") break;
    if (line[0] == 'R') {
      size_t sp = line.find(' ');
      if (sp == std::string::npos) continue;
      Job j;
      j.id = line.substr(1, sp - 1);
      std::string rest = line.substr(sp + 1);
      size_t sp2 = rest.find(' ');
      if (sp2 == std::string::npos) {
        j.cmd = rest;
      } else {
        j.cmd = rest.substr(0, sp2);
        j.arg = rest.substr(sp2 + 1);
      }
      bool isNet = (j.cmd == "net" || j.cmd == "bt");
      bool isBri = (j.cmd == "bri" || j.cmd == "bri!");
      {
        std::lock_guard<std::mutex> lk(qMu);
        (isNet ? qNet : isBri ? qBri : qControl).push_back(j);
      }
      qCv.notify_all();
      continue;
    }
    // 自测钩子：statusmap N —— 打印播放状态数值对应的对外状态名（与实际取值共用同一份映射）。
    // 没有真实媒体会话时也能验证状态语义对不对（Windows.Media.MediaPlaybackStatus: 0..4）。
    if (line == "staticsprobe") {
      probeStaticsSlots();
      continue;
    }
    if (line.rfind("statusmap ", 0) == 0) {
      int n = atoi(line.c_str() + 10);
      outLine(std::string("statusmap ") + std::to_string(n) + " " + mediaStatusName(n));
      continue;
    }
    if (line == "toggle" || line == "play" || line == "pause" || line == "next" || line == "prev") {
      sendMediaCommand(line);
    }
  }
  gStopping.store(true);
  qCv.notify_all();
  stopMediaThread();
  if (wc.joinable()) wc.join();
  if (wn.joinable()) wn.join();
  if (wb.joinable()) wb.join();
  return 0;
}
