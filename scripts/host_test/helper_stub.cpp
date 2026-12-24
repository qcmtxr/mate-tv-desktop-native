// 助手进程桩：打印一行状态、记录自身 PID，然后阻塞在读 stdin（模拟真实助手常驻）。
#include <windows.h>
#include <cstdio>
#include <string>

int main() {
  // NC_HELPER_SILENT：不输出任何行就退出，用于验证"连续启动失败 3 次后放弃重启"。
  bool silent = getenv("NC_HELPER_SILENT") != nullptr;
  // NC_HELPER_FLAP：输出一行后立刻退出（"能启动、首行正常、随即崩溃"的形态）。
  // 首行有效但没活过健康期，必须仍按失败累计，否则会无限重启。
  bool flap = getenv("NC_HELPER_FLAP") != nullptr;
  if (!silent) {
    fprintf(stdout, "{\"type\":\"progress\",\"has\":false,\"pos\":0,\"dur\":0}\n");
    fflush(stdout);
  }
  if (const char* pidfile = getenv("NC_HELPER_PIDFILE")) {
    FILE* f = fopen(pidfile, "ab");
    if (f) {
      fprintf(f, "%lu\n", (unsigned long)GetCurrentProcessId());
      fclose(f);
    }
  }
  if (silent) return 1;  // 立即失败退出（无任何输出行）
  if (flap) return 1;    // 首行已输出，随即崩溃
  std::string line;
  int ch;
  while ((ch = fgetc(stdin)) != EOF) {
    if (ch == '\n') {
      if (line == "quit") break;
      fprintf(stdout, "{\"type\":\"progress\",\"has\":false,\"pos\":0,\"dur\":0}\n");
      fflush(stdout);
      line.clear();
    } else {
      line.push_back((char)ch);
    }
  }
  return 0;
}