// SMTC 媒体会话通道：WinRT ABI 直调（不依赖 C++/WinRT 生成头）。
// 线程：startMediaThread() 启动独立轮询线程；stdin 线程通过 sendMediaCommand() 投递控制命令并立即唤醒。
#pragma once
#include <string>

void startMediaThread();
void sendMediaCommand(const std::string& cmd);
void stopMediaThread();
// 播放状态数值 → 对外状态名（自测钩子 statusmap N 与实际取值共用同一份映射）
std::string mediaStatusName(int status);
// 诊断：探测 statics 各虚表槽位（确认 RequestAsync 的真实槽位）
void probeStaticsSlots();
