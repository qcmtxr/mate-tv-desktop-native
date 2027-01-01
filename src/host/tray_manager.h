#pragma once
// Host / TrayManager：系统托盘图标的唯一所有者。
// 职责：托盘图标创建/销毁、右键菜单弹出与选择返回、托盘点击事件通知。
// 生命周期：create() 加载图标并注册；destroy() 释放图标并移除托盘项。
#include "../common/common.h"

#include <functional>
#include <string>
#include <vector>

#include "../common/host_services.h"

namespace mt {

class TrayManager {
 public:
  TrayManager() = default;
  ~TrayManager();

  TrayManager(const TrayManager&) = delete;
  TrayManager& operator=(const TrayManager&) = delete;

  // 创建托盘图标（assetsDir 下取 tray.ico）
  bool create(HWND hwnd, const std::wstring& assetsDirW);
  // explorer 重启（TaskbarCreated 广播）后重新注册托盘项
  void recreate();
  // 移除托盘图标并释放 HICON
  void destroy();

  // 弹出托盘菜单，返回选中项索引（-1 表示取消）
  int showPopup(const std::vector<TrayMenuItem>& items);

  // 托盘气泡通知：用于必须让用户知道、但不该弹窗打断的场景（如恢复达到重试上限）
  void notify(const std::wstring& title, const std::wstring& text);

  // 托盘点击回调：参数为 "left" / "right"
  void setClickHandler(std::function<void(const char*)> handler) { clickHandler_ = std::move(handler); }

  // 由窗口消息分发调用，返回 true 表示已处理
  bool handleCallback(LPARAM lParam);

 private:
  HWND hwnd_ = nullptr;
  std::wstring assetsDirW_;
  HICON icon_ = nullptr;
  bool added_ = false;
  std::function<void(const char*)> clickHandler_;
};

} // namespace mt
