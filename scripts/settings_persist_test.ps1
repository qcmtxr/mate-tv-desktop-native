# 关键开关落盘时序测试：证明"改完立刻强杀"不丢值、连续切换不互相覆盖、负向对照能抓到旧的纯防抖窗口。
# 必须用 pwsh 7 运行：pwsh -File scripts/settings_persist_test.ps1 -Case all
# 时序判据来自宿主侧探针：MATE_VERIFY_SETTING_CMD 直写设置后立刻打一行 [probe] setting applied，
# 脚本等到这一行就 Stop-Process -Force（不 flush、不走退出流程），等价于"用户改完设置，进程当场被杀"。
param(
    [ValidateSet("apply", "burst", "flip", "neg", "restart", "all")]
    [string]$Case = "all"
)
$ErrorActionPreference = "Stop"
$ROOT = Split-Path -Parent $PSScriptRoot
$BIN = Join-Path $ROOT "bin"
$EXE = Join-Path $BIN "MateTV.exe"
$OUT = Join-Path $ROOT "build\settings"
$LOG = Join-Path $env:LOCALAPPDATA "MateTVDesktop\native-host.log"
New-Item -ItemType Directory -Force -Path $OUT | Out-Null

Add-Type @"
using System;
using System.Runtime.InteropServices;
public class S {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, IntPtr t);
  [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool RedrawWindow(IntPtr h, IntPtr r, IntPtr rg, uint flags);
}
"@

$script:fail = 0
function Check([string]$name, [bool]$ok, [string]$detail) {
    if ($ok) { Write-Host ("OK   " + $name + "  " + $detail) }
    else { Write-Host ("FAIL " + $name + "  " + $detail); $script:fail++ }
}

# ---------- 日志偏移读法：多次运行共用同一个 native-host.log，只认本次运行新增的行 ----------
function LogSize {
    if (Test-Path $LOG) { return (Get-Item $LOG).Length }
    return 0
}
function LogSince([long]$offset) {
    if (-not (Test-Path $LOG)) { return "" }
    $fs = [System.IO.File]::Open($LOG, 'Open', 'Read', 'ReadWrite')
    try {
        if ($offset -gt $fs.Length) { $offset = 0 }
        [void]$fs.Seek($offset, 'Begin')
        $sr = New-Object System.IO.StreamReader($fs, [System.Text.Encoding]::UTF8)
        return $sr.ReadToEnd()
    } finally { $fs.Dispose() }
}
# 等新增日志里累计出现 $count 行匹配；返回最后一条匹配行（超时返回已匹配到的内容）
function WaitLogN([long]$offset, [string]$pattern, [int]$count = 1, [int]$timeoutMs = 30000) {
    $deadline = (Get-Date).AddMilliseconds($timeoutMs)
    $last = $null
    while ($true) {
        $text = LogSince $offset
        if ($text) {
            $hits = ($text -split "`r?`n") | Where-Object { $_ -match $pattern }
            if ($hits) {
                $last = @($hits)
                if ($last.Count -ge $count) { return $last[-1] }
            }
        }
        if ((Get-Date) -ge $deadline) { return $last }
        Start-Sleep -Milliseconds 10
    }
}

function WaitWindow([int]$timeoutMs = 25000) {
    $deadline = (Get-Date).AddMilliseconds($timeoutMs)
    while ((Get-Date) -lt $deadline) {
        $h = [S]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
        if ($h -ne [IntPtr]::Zero -and [S]::IsWindow($h)) { return $h }
        Start-Sleep -Milliseconds 100
    }
    return [IntPtr]::Zero
}

# 只对本次启动的进程发退出（窗口句柄会被下一个实例复用，必须核对 pid）
function QuitProcess($proc) {
    if (-not $proc) { return $true }
    try { $proc.Refresh() } catch { return $true }
    if ($proc.HasExited) { return $true }
    $h = [S]::FindWindowW("MateTVDesktopWnd", [IntPtr]::Zero)
    if ($h -ne [IntPtr]::Zero) {
        $owner = [uint32]0
        [void][S]::GetWindowThreadProcessId($h, [ref]$owner)
        if ([int]$owner -eq $proc.Id) {
            [void][S]::PostMessageW($h, 0x8003, [IntPtr]::Zero, [IntPtr]::Zero)
        }
    }
    [void]$proc.WaitForExit(12000)
    if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force; [void]$proc.WaitForExit(5000) }
    return $proc.HasExited
}

# 强杀：模拟进程被直接干掉（不 flush、不清理），这是本测试的核心手段
function KillHard($proc) {
    if (-not $proc) { return }
    try { $proc.Refresh() } catch { return }
    if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force; [void]$proc.WaitForExit(5000) }
}

function ReadCfg([string]$ud) {
    $p = Join-Path $ud "config.json"
    if (-not (Test-Path $p)) { return $null }
    try { return (Get-Content $p -Raw -Encoding UTF8 | ConvertFrom-Json) } catch { return $null }
}
function CfgVal($cfg, [string]$key) {
    if ($null -eq $cfg) { return "<no file>" }
    $p = $cfg.PSObject.Properties[$key]
    if ($null -eq $p) { return "<missing>" }
    return $p.Value
}
function SeedCfg([string]$ud, [string]$json) {
    if (Test-Path $ud) { Remove-Item -Recurse -Force $ud }
    New-Item -ItemType Directory -Force -Path $ud | Out-Null
    [System.IO.File]::WriteAllText((Join-Path $ud "config.json"), $json, (New-Object System.Text.UTF8Encoding($false)))
}
function TmpLeft([string]$ud) { return (Test-Path (Join-Path $ud "config.json.tmp")) }

function StartApp([string]$ud, [string]$cmd, [switch]$ForceDebounce) {
    $env:SMOKE_TEST = "1"
    $env:SMOKE_USERDATA = $ud
    if ($cmd) { $env:MATE_VERIFY_SETTING_CMD = $cmd }
    else { Remove-Item Env:MATE_VERIFY_SETTING_CMD -ErrorAction SilentlyContinue }
    if ($ForceDebounce) { $env:MATE_VERIFY_FORCE_DEBOUNCE = "1" }
    else { Remove-Item Env:MATE_VERIFY_FORCE_DEBOUNCE -ErrorAction SilentlyContinue }
    return (Start-Process -FilePath $EXE -WorkingDirectory $BIN -PassThru)
}

# 基线配置：关键开关都为 true，被改成 false 时差异一眼可辨
$BASE = '{"lyrics":true,"glow":true,"showTimeWeather":true,"fullscreen":false,"glass":false,"lastPage":0,"taskbarOriginalState":1}'
$CASES = @()
if ($Case -eq "all") { $CASES = @("apply", "burst", "flip", "neg", "restart") } else { $CASES = @($Case) }

foreach ($c in $CASES) {
    Write-Host ("=== case " + $c + " ===")

    if ($c -eq "apply") {
        # 每个关键开关各跑一轮：设置生效的瞬间强杀，磁盘上必须已经是新值
        foreach ($k in @("lyrics", "glow", "showTimeWeather")) {
            $ud = Join-Path $OUT ("ud-apply-" + $k)
            SeedCfg $ud $BASE
            $off = LogSize
            $p = StartApp $ud ($k + "=0@2600")
            $hwnd = WaitWindow 25000
            $hit = WaitLogN $off ("\[probe\] setting applied key=" + $k + " ") 1 30000
            Check ("apply." + $k + ".probe") ($null -ne $hit) ("line=" + $hit)
            KillHard $p
            $cfg = ReadCfg $ud
            Check ("apply." + $k + ".survives.kill") ((CfgVal $cfg $k) -eq $false) ("disk." + $k + "=" + (CfgVal $cfg $k) + " hwnd=" + $hwnd)
            Check ("apply." + $k + ".no.tmp") (-not (TmpLeft $ud)) ("tmp=" + (TmpLeft $ud))
        }
    }

    if ($c -eq "burst") {
        # 连续改多项（关键项 + 高频项混排）后强杀：不能互相覆盖，也不能只剩最后一次
        $ud = Join-Path $OUT "ud-burst"
        SeedCfg $ud $BASE
        $off = LogSize
        $cmd = "lyrics=0@2600;glow=0@2640;showTimeWeather=0@2680;lastPage=3@2720"
        $p = StartApp $ud $cmd
        [void](WaitWindow 25000)
        $hit = WaitLogN $off "\[probe\] setting applied key=lastPage " 1 30000
        Check "burst.probe.all" ($null -ne $hit) ("line=" + $hit)
        # lastPage 是高频项，走 150ms 合批；等它落盘再有意义
        Start-Sleep -Milliseconds 400
        KillHard $p
        $cfg = ReadCfg $ud
        Check "burst.lyrics" ((CfgVal $cfg "lyrics") -eq $false) ("disk.lyrics=" + (CfgVal $cfg "lyrics"))
        Check "burst.glow" ((CfgVal $cfg "glow") -eq $false) ("disk.glow=" + (CfgVal $cfg "glow"))
        Check "burst.showTimeWeather" ((CfgVal $cfg "showTimeWeather") -eq $false) ("disk.showTimeWeather=" + (CfgVal $cfg "showTimeWeather"))
        Check "burst.lastPage" ((CfgVal $cfg "lastPage") -eq 3) ("disk.lastPage=" + (CfgVal $cfg "lastPage"))
        Check "burst.file.parsable" ($null -ne $cfg) ("parsed=" + ($null -ne $cfg))
        Check "burst.no.tmp" (-not (TmpLeft $ud)) ("tmp=" + (TmpLeft $ud))
    }

    if ($c -eq "flip") {
        # 同一个开关连续切换 4 次后强杀：最终磁盘值必须等于最后一次，且每次都真的写了盘
        $ud = Join-Path $OUT "ud-flip"
        SeedCfg $ud $BASE
        $off = LogSize
        $cmd = "lyrics=0@2600;lyrics=1@2660;lyrics=0@2720;lyrics=1@2780"
        $p = StartApp $ud $cmd
        [void](WaitWindow 25000)
        $hit = WaitLogN $off "\[probe\] setting applied key=lyrics " 4 30000
        Check "flip.probe.count" ($null -ne $hit) ("last=" + $hit)
        KillHard $p
        $cfg = ReadCfg $ud
        Check "flip.final.value" ((CfgVal $cfg "lyrics") -eq $true) ("disk.lyrics=" + (CfgVal $cfg "lyrics"))
        $txt = LogSince $off
        $writes = @(($txt -split "`r?`n") | Where-Object { $_ -match "\[config\] save ok .*reason=setting:lyrics" })
        Check "flip.each.write.persisted" ($writes.Count -ge 4) ("save.ok.lines=" + $writes.Count)
        Check "flip.no.tmp" (-not (TmpLeft $ud)) ("tmp=" + (TmpLeft $ud))
    }

    if ($c -eq "neg") {
        # 负向对照：强制退回旧的纯防抖路径（MATE_VERIFY_FORCE_DEBOUNCE=1），
        # 在设置生效的瞬间强杀，值应当丢失 —— 这说明本测试确实能抓到防抖窗口，apply 的通过不是碰巧。
        $lost = 0
        for ($i = 1; $i -le 3; $i++) {
            $ud = Join-Path $OUT ("ud-neg-" + $i)
            SeedCfg $ud $BASE
            $off = LogSize
            $p = StartApp $ud "lyrics=0@2600" -ForceDebounce
            [void](WaitWindow 25000)
            $hit = WaitLogN $off "\[probe\] setting applied key=lyrics mode=deferred" 1 30000
            KillHard $p
            $cfg = ReadCfg $ud
            $v = CfgVal $cfg "lyrics"
            if ($v -eq $true) { $lost++ }
            Write-Host ("INFO neg round " + $i + ": disk.lyrics=" + $v + " probe=" + $hit)
        }
        Check "neg.debounce.window.observed" ($lost -ge 2) ("lost=" + $lost + "/3 (期望丢失，证明防抖窗口真实存在)")
    }

    if ($c -eq "restart") {
        # 改完 → 正常退出 → 重启，页面必须重新读到新值（不只是文件对）
        $ud = Join-Path $OUT "ud-restart"
        SeedCfg $ud $BASE
        $snap1 = Join-Path $OUT "restart-dom0.png"
        Get-ChildItem -Path $OUT -Filter "restart-dom0.*" -ErrorAction SilentlyContinue | Remove-Item -Force
        $env:MATE_VERIFY_SHOTS = $snap1 + "@1500"
        $off = LogSize
        $p = StartApp $ud "lyrics=0@2600"
        [void](WaitWindow 25000)
        $hit = WaitLogN $off "\[probe\] setting applied key=lyrics " 1 30000
        Check "restart.probe" ($null -ne $hit) ("line=" + $hit)
        Start-Sleep -Milliseconds 2200
        $q1 = QuitProcess $p
        Check "restart.first.exits" $q1 ("exitCode=" + $(if ($q1) { $p.ExitCode } else { "alive" }))
        Remove-Item Env:MATE_VERIFY_SHOTS -ErrorAction SilentlyContinue

        $cfg = ReadCfg $ud
        Check "restart.disk.value" ((CfgVal $cfg "lyrics") -eq $false) ("disk.lyrics=" + (CfgVal $cfg "lyrics"))

        # 第二阶段：全新实例读回（快照必须由本次实例生成，先删旧文件再等）
        Start-Sleep -Milliseconds 800
        $snap2 = Join-Path $OUT "restart2-dom0.png"
        Get-ChildItem -Path $OUT -Filter "restart2-dom0.*" -ErrorAction SilentlyContinue | Remove-Item -Force
        $env:MATE_VERIFY_SHOTS = $snap2 + "@1500"
        $p2 = StartApp $ud ""
        $h2 = WaitWindow 25000
        $json2 = $snap2 + ".json"
        $deadline = (Get-Date).AddSeconds(30)
        while ((Get-Date) -lt $deadline) {
            if (Test-Path $json2) { break }
            if ($p2.HasExited) { break }
            Start-Sleep -Milliseconds 200
        }
        $snap = $null
        if (Test-Path $json2) {
            $snap = Get-Content $json2 -Raw -Encoding UTF8 | ConvertFrom-Json
            if ($snap -is [string]) { $snap = $snap | ConvertFrom-Json }
        }
        Check "restart.window" ($h2 -ne [IntPtr]::Zero) ("hwnd=" + $h2)
        Check "restart.snap.fresh" ($null -ne $snap) ("exists=" + (Test-Path $json2) + " alive=" + (-not $p2.HasExited))
        Check "restart.page.readback" ($null -ne $snap -and $null -ne $snap.settings -and $snap.settings.lyrics -eq $false) (
            "dom.lyrics=" + $(if ($snap -and $snap.settings) { $snap.settings.lyrics } else { "<no snap>" }))
        $q2 = QuitProcess $p2
        Check "restart.second.exits" $q2 ("exitCode=" + $(if ($q2) { $p2.ExitCode } else { "alive" }))
        Remove-Item Env:MATE_VERIFY_SHOTS -ErrorAction SilentlyContinue
    }
}

# ---------- 收尾 ----------
# 本测试不改窗口几何，但仍统一清进程 + 重绘桌面：强杀留下的置底窗口可能压着壁纸不重绘
foreach ($n in @("MateTV", "matetv-helper")) {
    Get-Process -Name $n -ErrorAction SilentlyContinue | ForEach-Object { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue }
}
Remove-Item Env:SMOKE_TEST -ErrorAction SilentlyContinue
Remove-Item Env:SMOKE_USERDATA -ErrorAction SilentlyContinue
Remove-Item Env:MATE_VERIFY_SETTING_CMD -ErrorAction SilentlyContinue
Remove-Item Env:MATE_VERIFY_FORCE_DEBOUNCE -ErrorAction SilentlyContinue
Remove-Item Env:MATE_VERIFY_SHOTS -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300
[void][S]::RedrawWindow([IntPtr]::Zero, [IntPtr]::Zero, [IntPtr]::Zero, 0x0185)

Write-Host ("SUMMARY failures=" + $script:fail)
if ($script:fail -gt 0) { exit 1 }
exit 0