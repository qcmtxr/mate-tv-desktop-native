'use strict';
// 与 origin main/win32.js 同一接口与任务栏状态机，底层 Win32 调用改由 C++ 宿主直调。
function createWin32({ screen, getWindow, isFullscreen, getTaskbarBaseline }) {
  function sendToBottom() { __native.sendToBottom(); }
  function fillScreen() { __native.fillScreen(); }
  function displayInfo() {
    const d = __native.displayInfo();
    if (isFullscreen()) d.taskbar = 0;
    return d;
  }
  function appBarState() { return __native.appBarGetState() >>> 0; }
  function setAppBarState(state) { __native.appBarSetState(state >>> 0); }

  let originalTaskbarState = null;
  function setTaskbarAutoHide(enable) {
    try {
      if (originalTaskbarState === null) originalTaskbarState = getTaskbarBaseline ? getTaskbarBaseline(appBarState()) : appBarState();
      if (enable) __native.ensureTaskbarVisible();
      const target = enable ? (originalTaskbarState | 1) : originalTaskbarState;
      if (appBarState() !== target) setAppBarState(target);
    } catch (e) { console.error('[taskbar] autohide failed', e && e.message); }
  }
  function resizeAll() {
    const win = getWindow();
    fillScreen();
    if (win) win.webContents.send('display-changed', displayInfo());
  }
  function applyFullscreen() {
    setTaskbarAutoHide(isFullscreen());
    setTimeout(() => {
      fillScreen();
      const win = getWindow();
      if (win) win.webContents.send('display-changed', displayInfo());
    }, 300);
  }
  function activateRunningWindow(targetPath) { return __native.activateRunningWindow(targetPath); }
  return { sendToBottom, fillScreen, displayInfo, setTaskbarAutoHide, resizeAll, applyFullscreen, activateRunningWindow };
}
module.exports = { createWin32 };
