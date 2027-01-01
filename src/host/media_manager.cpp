#include "media_manager.h"
#include "native_helper.h"
#include "../common/bridge_types.h"

namespace mt {

bool MediaManager::available() const {
  return helper_ && helper_->available();
}

void MediaManager::start() {
  if (!helper_) return;
  helper_->setStateHandler([this](const std::string& json) {
    if (sink_) sink_->onHostEvent("helperState", json);
  });
  helper_->setProgressHandler([this](const std::string& json) {
    if (sink_) sink_->onHostEvent("helperProgress", json);
  });
  helper_->setUnsupportedHandler([this](const std::string& json) {
    if (sink_) sink_->onHostEvent("helperState", json);
  });
  helper_->start();
}

void MediaManager::stop() {
  if (!helper_) return;
  // 必须先停线程再清 handler：reader 线程会同步读取 stateHandler_ / progressHandler_，
  // 在它运行期间重置 std::function 属于数据竞争（退出时助手每秒推送进度，命中概率不低）。
  helper_->stop();
  helper_->setStateHandler(nullptr);
  helper_->setProgressHandler(nullptr);
  helper_->setUnsupportedHandler(nullptr);
}

bool MediaManager::command(const std::string& cmd) {
  if (!helper_) return false;
  return helper_->command(cmd);
}

} // namespace mt
