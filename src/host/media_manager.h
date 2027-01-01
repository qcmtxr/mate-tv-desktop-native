#pragma once
// Host / MediaManager：Windows 媒体会话（SMTC）通道的唯一所有者。
// 职责：启动/停止媒体助手通道、下发播放控制命令、把 SMTC 状态与进度事件转发给 Bridge。
// 数据来源为共享的 NativeHelper（同一个 matetv-helper.exe 进程，与系统查询通道共用）。
#include "../common/common.h"
#include "../common/bridge_types.h"
#include "../common/host_services.h"

#include <string>

namespace mt {

class NativeHelper;

class MediaManager {
 public:
  void setHelper(NativeHelper* helper) { helper_ = helper; }
  void setEventSink(HostEventSink* sink) { sink_ = sink; }

  bool available() const;
  void start();
  void stop();

  // 播放控制：toggle / play / pause / next / prev
  bool command(const std::string& cmd);

 private:
  NativeHelper* helper_ = nullptr;
  HostEventSink* sink_ = nullptr;
};

} // namespace mt
