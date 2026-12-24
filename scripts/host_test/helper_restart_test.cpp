// NativeHelper 崩溃重启路径测试（真实实现 + 桩助手进程）。
//
// 判定：
//   1) 助手被强杀后，watchdog 退避 4s 应重新拉起新实例（重启计数 +1）；
//   2) 重启路径不得把 stop() 卡死（stop 必须 3s 内返回）。
// 退出码：0 全部通过；1 未重启；2 stop 卡死；3 起不来。
#include "host/native_helper.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

namespace {

std::string envStr2(const char* n) {
  char buf[2048]{};
  DWORD len = GetEnvironmentVariableA(n, buf, sizeof(buf));
  return len ? std::string(buf, len) : "";
}

int countPids(const std::string& path) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return 0;
  int n = 0;
  int ch;
  while ((ch = fgetc(f)) != EOF) if (ch == '\n') n++;
  fclose(f);
  return n;
}

int lastPid(const std::string& path) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return 0;
  int pid = 0;
  int ch;
  std::string cur;
  while ((ch = fgetc(f)) != EOF) {
    if (ch == '\n') { if (!cur.empty()) pid = atoi(cur.c_str()); cur.clear(); }
    else cur.push_back((char)ch);
  }
  fclose(f);
  return pid;
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 2) { printf("usage: helper_restart_test <appRoot>\n"); return 3; }
  const std::string root = argv[1];
  const std::string pidfile = root + "\\pids.txt";
  DeleteFileW(std::wstring(pidfile.begin(), pidfile.end()).c_str());
  SetEnvironmentVariableA("NC_HELPER_PIDFILE", pidfile.c_str());

  mt::NativeHelper helper;
  helper.setAppRoot(std::wstring(root.begin(), root.end()));
  int events = 0;
  helper.setStateHandler([&](const std::string&) { events++; });

  if (!helper.start()) { printf("FATAL start failed\n"); return 3; }
  for (int i = 0; i < 300 && countPids(pidfile) < 1; i++) Sleep(10);
  if (countPids(pidfile) < 1) { printf("FATAL stub never ran\n"); return 3; }
  printf("OK first spawn pid=%d events=%d\n", lastPid(pidfile), events);

  const int firstPid = lastPid(pidfile);
  HANDLE hp = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, (DWORD)firstPid);
  if (!hp) { printf("FATAL cannot open stub pid\n"); return 3; }
  TerminateProcess(hp, 1);
  WaitForSingleObject(hp, 3000);
  CloseHandle(hp);
  printf("OK stub %d terminated (simulated crash)\n", firstPid);

  // watchdog 退避 4s；给足 12s 观察窗口，全程不发起任何 request（隔离 watchdog 路径）
  int restarts = 0;
  for (int i = 0; i < 120; i++) {
    Sleep(100);
    if (countPids(pidfile) >= 2) { restarts = countPids(pidfile) - 1; break; }
  }
  if (restarts == 0) {
    printf("FAIL no restart within 12s (watchdog restart path stuck)\n");
  } else {
    printf("OK restarted %d time(s) new pid=%d after crash\n", restarts, lastPid(pidfile));
  }

  // stop() 必须及时返回：用守护线程兜底检测卡死
  #include <atomic>
  std::atomic<bool> stopping{false};
  std::thread killer([&] {
    for (int i = 0; i < 30; i++) { Sleep(100); if (stopping.load()) return; }
    printf("FAIL stop() blocked >3s\n");
    fflush(stdout);
    ExitProcess(2);
  });
  helper.stop();
  stopping.store(true);
  if (killer.joinable()) killer.join();
  printf("OK stop returned\n");

  int rc = restarts == 0 ? 1 : 0;
  printf("SUMMARY restarts=%d rc=%d\n", restarts, rc);
  if (rc != 0) return rc;

  // ---------- 阶段二：连续启动失败（无输出行）应在 3 次后放弃重启 ----------
  const std::string pidfile2 = root + "\\pids_fail.txt";
  DeleteFileW(std::wstring(pidfile2.begin(), pidfile2.end()).c_str());
  SetEnvironmentVariableA("NC_HELPER_PIDFILE", pidfile2.c_str());
  SetEnvironmentVariableA("NC_HELPER_SILENT", "1");

  mt::NativeHelper bad;
  bad.setAppRoot(std::wstring(root.begin(), root.end()));
  bad.setStateHandler([&](const std::string&) {});
  if (!bad.start()) { printf("FATAL phase2 start failed\n"); return 3; }

  // 3 次尝试、每次退避 4s：给 30s 观察窗，之后必须停止拉起
  for (int i = 0; i < 300; i++) {
    Sleep(100);
    if (countPids(pidfile2) >= 3) break;
  }
  int attempts = countPids(pidfile2);
  Sleep(6000);  // 再等 6s，确认不再有新实例
  int after = countPids(pidfile2);
  printf("GIVEUP-CHECK attempts=%d after6s=%d\n", attempts, after);
  bool gaveUp = (attempts >= 3 && after == attempts);
  if (!gaveUp) printf("FAIL giveup expected 3 attempts then stop (attempts=%d after=%d)\n", attempts, after);
  else printf("OK gave up after %d attempts, no more restarts\n", attempts);

  std::atomic<bool> stopping2{false};
  std::thread killer2([&] {
    for (int i = 0; i < 30; i++) { Sleep(100); if (stopping2.load()) return; }
    printf("FAIL phase2 stop() blocked >3s\n");
    fflush(stdout);
    ExitProcess(2);
  });
  bad.stop();
  stopping2.store(true);
  if (killer2.joinable()) killer2.join();
  printf("OK phase2 stop returned\n");

  printf("SUMMARY giveup=%d\n", gaveUp ? 1 : 0);
  if (!gaveUp) return 1;

  // ---------- 阶段三：首行有效但随即崩溃（flap）也必须计入失败并放弃 ----------
  // 这是"首行输出即清零失败计数"的经典漏洞形态：助手每次都能打印一行，然后立刻退出。
  const std::string pidfile3 = root + "\\pids_flap.txt";
  DeleteFileW(std::wstring(pidfile3.begin(), pidfile3.end()).c_str());
  SetEnvironmentVariableA("NC_HELPER_PIDFILE", pidfile3.c_str());
  SetEnvironmentVariableA("NC_HELPER_SILENT", nullptr);
  SetEnvironmentVariableA("NC_HELPER_FLAP", "1");

  mt::NativeHelper flap;
  flap.setAppRoot(std::wstring(root.begin(), root.end()));
  flap.setStateHandler([&](const std::string&) {});
  if (!flap.start()) { printf("FATAL phase3 start failed\n"); return 3; }

  for (int i = 0; i < 400; i++) {  // 最多 40s（每次退避 4s）
    Sleep(100);
    if (countPids(pidfile3) >= 3) break;
  }
  int flapAttempts = countPids(pidfile3);
  Sleep(8000);  // 比退避更长的观察窗：若仍按"首行即健康"，这里会冒出第 4、5 个实例
  int flapAfter = countPids(pidfile3);
  printf("FLAP-CHECK attempts=%d after8s=%d\n", flapAttempts, flapAfter);
  bool flapGaveUp = (flapAttempts >= 3 && flapAfter == flapAttempts);
  if (!flapGaveUp)
    printf("FAIL flap restart should give up after 3 attempts (attempts=%d after=%d)\n", flapAttempts,
           flapAfter);
  else printf("OK flap gave up after %d attempts (first line did not reset failure streak)\n", flapAttempts);

  std::atomic<bool> stopping3{false};
  std::thread killer3([&] {
    for (int i = 0; i < 30; i++) { Sleep(100); if (stopping3.load()) return; }
    printf("FAIL phase3 stop() blocked >3s\n");
    fflush(stdout);
    ExitProcess(2);
  });
  flap.stop();
  stopping3.store(true);
  if (killer3.joinable()) killer3.join();
  printf("OK phase3 stop returned\n");

  printf("SUMMARY flap_giveup=%d\n", flapGaveUp ? 1 : 0);
  return flapGaveUp ? 0 : 1;
}