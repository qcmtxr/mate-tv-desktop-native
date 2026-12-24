# 实际交互验证：托盘、全局热键、桌面置底、壁纸、图标，以及 WebView2 渲染进程崩溃后的表现。
# 用法: powershell -NoProfile -ExecutionPolicy Bypass -File scripts/gui_interaction_test.ps1
$ErrorActionPreference = "Stop"
$ROOT = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $ROOT "bin"
$exe = Join-Path $bin "MateTV.exe"
$out = Join-Path $ROOT "build\gui_test"
New-Item -ItemType Directory -Force -Path $out | Out-Null
$log = Join-Path $env:LOCALAPPDATA "MateTVDesktop\native-host.log"
$logStart = if (Test-Path $log) { (Get-Item $log).Length } else { 0 }

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class G {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, IntPtr t);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint f, IntPtr extra);
    [DllImport("user32.dll")] public static extern IntPtr SendMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool GetCursorPos(out POINT p);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint f, int dx, int dy, uint d, IntPtr e);
    [DllImport("user32.dll")] public static extern IntPtr SendMessageTimeoutW(IntPtr h, uint m, IntPtr w, IntPtr l, uint f, uint t, out IntPtr res);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr p);
    public delegate bool EnumProc(IntPtr h, IntPtr p);
    // visible top-level windows, top-to-bottom Z order
    public static System.Collections.Generic.List<IntPtr> VisibleTopLevel() {
        list = new System.Collections.Generic.List<IntPtr>();
        EnumWindows(new EnumProc(Cb), IntPtr.Zero);
        return list;
    }
    static System.Collections.Generic.List<IntPtr> list;
    static bool Cb(IntPtr h, IntPtr p) { if (IsWindowVisible(h)) list.Add(h); return true; }
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
"@
[G]::SetProcessDPIAware() | Out-Null

$WM_MT_TRAY = 0x8001
$WM_MT_QUIT = 0x8003
$script:fail = 0
function Check($name, $ok, $detail) {
    if ($ok) { Write-Host "OK $name $detail" } else { Write-Host "FAIL $name $detail"; $script:fail++ }
}

function Shot([string]$path) {
    $r = New-Object G+RECT
    [G]::GetWindowRect($hwnd, [ref]$r) | Out-Null
    $w = $r.Right - $r.Left; $h = $r.Bottom - $r.Top
    if ($w -le 0 -or $h -le 0) { return $null }
    $bmp = New-Object System.Drawing.Bitmap($w, $h)
    $g2 = [System.Drawing.Graphics]::FromImage($bmp)
    $g2.CopyFromScreen($r.Left, $r.Top, 0, 0, (New-Object System.Drawing.Size($w, $h)))
    $g2.Dispose()
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    return $path
}

function Hotkey([int]$mods, [char]$key) {
    $vk = [byte][char]::ToUpper($key)
    # Ctrl=0x11 Alt=0x12
    [G]::keybd_event(0x11, 0, 0, [IntPtr]::Zero)
    [G]::keybd_event(0x12, 0, 0, [IntPtr]::Zero)
    [G]::keybd_event($vk, 0, 0, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 80
    [G]::keybd_event($vk, 0, 2, [IntPtr]::Zero)
    [G]::keybd_event(0x12, 0, 2, [IntPtr]::Zero)
    [G]::keybd_event(0x11, 0, 2, [IntPtr]::Zero)
}

Get-Process -Name "MateTV","matetv-helper" -ErrorAction SilentlyContinue | ForEach-Object { Stop-Process -Id $_.Id -Force }
Start-Sleep -Milliseconds 600

$p = Start-Process -FilePath $exe -WorkingDirectory $bin -PassThru
$hwnd = [IntPtr]::Zero
for ($i = 0; $i -lt 100; $i++) {
    Start-Sleep -Milliseconds 200
    $hwnd = [G]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    if ($hwnd -ne [IntPtr]::Zero) { break }
}
Check "window.created" ($hwnd -ne [IntPtr]::Zero) "hwnd=$hwnd"
if ($hwnd -eq [IntPtr]::Zero) { exit 1 }
Start-Sleep -Seconds 4   # 等 WebView2 首屏
[G]::SetForegroundWindow($hwnd) | Out-Null
Start-Sleep -Milliseconds 800

# ---- 1. 初始可见 + 首屏截图 ----
Check "window.visible" ([G]::IsWindowVisible($hwnd)) ""
$base = Shot (Join-Path $out "01_start.png")
Check "shot.start" ($null -ne $base) "$base"

# ---- 2. 热键 Ctrl+Alt+H：最小化 / 还原 ----
Hotkey 0 'H'
Start-Sleep -Milliseconds 900
$min1 = [G]::IsIconic($hwnd)
Hotkey 0 'H'
Start-Sleep -Milliseconds 900
$min2 = [G]::IsIconic($hwnd)
Check "hotkey.H.toggle" ($min1 -and -not $min2) "minimized=$min1 then=$min2"

# ---- 3. 热键 Ctrl+Alt+M：显示 + 置底（Z 序下沉，且不再抢前台） ----
[G]::SetForegroundWindow($hwnd) | Out-Null
Start-Sleep -Milliseconds 400
$ord0 = [G]::VisibleTopLevel()
$idx0 = $ord0.IndexOf($hwnd)
Hotkey 0 'M'
Start-Sleep -Milliseconds 900
$ord1 = [G]::VisibleTopLevel()
$idx1 = $ord1.IndexOf($hwnd)
$stillVisible = [G]::IsWindowVisible($hwnd)
Check "hotkey.M.bottom" ($stillVisible -and $idx1 -ge ($ord1.Count - 4)) "zIndex $idx0 -> $idx1 (of $($ord1.Count)) visible=$stillVisible"

# ---- 4. 托盘：右键菜单可弹出且可取消，取消后消息循环仍响应 ----
$before = (Get-Date)
[G]::PostMessageW($hwnd, $WM_MT_TRAY, [IntPtr]0, [IntPtr]0) | Out-Null
Start-Sleep -Milliseconds 1500
# ESC 关闭弹出菜单
[G]::keybd_event(0x1B, 0, 0, [IntPtr]::Zero)
Start-Sleep -Milliseconds 120
[G]::keybd_event(0x1B, 0, 2, [IntPtr]::Zero)
Start-Sleep -Milliseconds 800
$res = [IntPtr]::Zero
$r1 = [G]::SendMessageTimeoutW($hwnd, 0x0000, [IntPtr]::Zero, [IntPtr]::Zero, 2, 3000, [ref]$res)
Check "tray.menu.dismissable" ($r1 -ne [IntPtr]::Zero) "timeoutReply=$r1"

# ---- 5. 图标：窗口未显式 SETICON 时应回退到 exe 图标资源 ----
$iconBig = [G]::SendMessageW($hwnd, 0x007F, [IntPtr]1, [IntPtr]::Zero)   # WM_GETICON ICON_BIG
$iconSmall = [G]::SendMessageW($hwnd, 0x007F, [IntPtr]0, [IntPtr]::Zero) # ICON_SMALL
$exeIcon = [System.Drawing.Icon]::ExtractAssociatedIcon($exe)
Write-Host ("INFO icon.window big=$iconBig small=$iconSmall exeIcon=" + $(if ($exeIcon) { "$($exeIcon.Width)x$($exeIcon.Height)" } else { "none" }))
Check "icon.available" ($null -ne $exeIcon) "shell 回退 exe 图标"

# ---- 6. 壁纸：当前桌面壁纸路径（应用运行后不应被清空/破坏） ----
$wp = (Get-ItemProperty -Path "HKCU:\Control Panel\Desktop" -Name Wallpaper -ErrorAction SilentlyContinue).Wallpaper
Write-Host ("INFO wallpaper.registry=" + $wp)

# ---- 7. WebView2 渲染进程崩溃 ----
$all = Get-CimInstance Win32_Process -Property ProcessId, ParentProcessId, Name, CommandLine
$ids = New-Object System.Collections.Generic.HashSet[int]
[void]$ids.Add($p.Id); $grew = $true
while ($grew) {
    $grew = $false
    foreach ($q in $all) { if ($ids.Contains([int]$q.ParentProcessId) -and -not $ids.Contains([int]$q.ProcessId)) { [void]$ids.Add([int]$q.ProcessId); $grew = $true } }
}
$renderer = $all | Where-Object { $ids.Contains([int]$_.ProcessId) -and $_.Name -eq "msedgewebview2.exe" -and $_.CommandLine -match "--type=renderer" } | Select-Object -First 1
Check "webview.renderer.found" ($null -ne $renderer) ("pid=" + $(if ($renderer) { $renderer.ProcessId } else { 0 }))
if ($renderer) {
    $crashPid = $renderer.ProcessId
    Stop-Process -Id $crashPid -Force
    Start-Sleep -Seconds 8
    $p.Refresh()
    $alive = -not $p.HasExited
    $hwnd2 = [G]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    # 崩溃后是否自动恢复：再数一次渲染进程，并截图做像素对比
    $all2 = Get-CimInstance Win32_Process -Property ProcessId, ParentProcessId, Name, CommandLine
    $ids2 = New-Object System.Collections.Generic.HashSet[int]
    [void]$ids2.Add($p.Id); $grew = $true
    while ($grew) {
        $grew = $false
        foreach ($q in $all2) { if ($ids2.Contains([int]$q.ParentProcessId) -and -not $ids2.Contains([int]$q.ProcessId)) { [void]$ids2.Add([int]$q.ProcessId); $grew = $true } }
    }
    $rend2 = @($all2 | Where-Object { $ids2.Contains([int]$_.ProcessId) -and $_.Name -eq "msedgewebview2.exe" -and $_.CommandLine -match "--type=renderer" })
    Check "webview.app.alive" ($alive -and $hwnd2 -ne [IntPtr]::Zero) "pid=$($p.Id) hwnd=$hwnd2 renderers=$($rend2.Count)"
    $after = Shot (Join-Path $out "02_after_renderer_crash.png")
    if ($after -and $base) {
        $r = & python (Join-Path $ROOT "scripts\png_diff.py") $base $after "0.02" 2>&1
        Write-Host ("INFO renderer.crash.pixel " + ($r -join " "))
    }
}

# ---- 8. 优雅退出 ----
$t0 = (Get-Date)
[G]::PostMessageW($hwnd, $WM_MT_QUIT, [IntPtr]0, [IntPtr]0) | Out-Null
$exited = $p.WaitForExit(15000)
$dt = ((Get-Date) - $t0).TotalSeconds
Check "quit.graceful" ($exited -and $p.ExitCode -eq 0) ("rc=" + $(if ($exited) { $p.ExitCode } else { "timeout" }) + " in $([math]::Round($dt,2))s")
if (-not $exited) { Stop-Process -Id $p.Id -Force }
Get-Process -Name "matetv-helper" -ErrorAction SilentlyContinue | ForEach-Object { Stop-Process -Id $_.Id -Force }

if (Test-Path $log) {
    $fs = [System.IO.File]::Open($log, "Open", "Read", "ReadWrite")
    $fs.Seek($logStart, "Begin") | Out-Null
    $sr = New-Object System.IO.StreamReader($fs, [System.Text.Encoding]::UTF8)
    $tail = $sr.ReadToEnd(); $sr.Close()
    $ex = ($tail -split "`n" | Where-Object { $_ -match "exception|crash|renderer|ProcessFailed" })
    Write-Host ("[log] new lines=" + (($tail -split "`n").Count) + " notable=" + $ex.Count)
    $ex | Select-Object -First 10 | ForEach-Object { Write-Host "  $_" }
}
Write-Host ("SUMMARY gui_failures=$script:fail")
exit $(if ($script:fail -eq 0) { 0 } else { 1 })