# 关键开关落盘时序与失败反馈测试
# 用法: powershell -NoProfile -ExecutionPolicy Bypass -File scripts\settings_persist_test.ps1 -Case all
# 时序判据来自宿主侧探针：MATE_VERIFY_SETTING_CMD 直写设置后立刻打一行 [probe] setting applied，
# 脚本等到这一行就 Stop-Process -Force（不 flush、不走退出流程），等价于"用户改完设置，进程当场被杀"。
param(
    [ValidateSet("apply", "burst", "flip", "neg", "restart", "writefail", "pending", "illegal", "corrupt", "all")]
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
# DOM 快照（ExecuteScript 返回的是双重编码字符串）
function ReadSnap([string]$path) {
    if (-not (Test-Path $path)) { return $null }
    try {
        $j = Get-Content $path -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($j -is [string]) { $j = $j | ConvertFrom-Json }
        return $j
    } catch { return $null }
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
if ($Case -eq "all") { $CASES = @("apply", "burst", "flip", "neg", "restart", "writefail", "pending", "illegal", "corrupt") } else { $CASES = @($Case) }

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
        $snap = ReadSnap $json2
        Check "restart.window" ($h2 -ne [IntPtr]::Zero) ("hwnd=" + $h2)
        Check "restart.snap.fresh" ($null -ne $snap) ("exists=" + (Test-Path $json2) + " alive=" + (-not $p2.HasExited))
        Check "restart.page.readback" ($null -ne $snap -and $null -ne $snap.settings -and $snap.settings.lyrics -eq $false) (
            "dom.lyrics=" + $(if ($snap -and $snap.settings) { $snap.settings.lyrics } else { "<no snap>" }))
        $q2 = QuitProcess $p2
        Check "restart.second.exits" $q2 ("exitCode=" + $(if ($q2) { $p2.ExitCode } else { "alive" }))
        Remove-Item Env:MATE_VERIFY_SHOTS -ErrorAction SilentlyContinue
    }

    if ($c -eq "writefail") {
        # 真实写入失败下的闭环：把 config.json 设成只读 → MoveFileExW(REPLACE_EXISTING) 替换必失败。
        # 选这个注入点而不是占用 tmp 路径：tmp 占用会在第一次失败后被 writeAtomic 的清理删掉，
        # 只能失败一次；只读目标是持续失败，且更接近"权限/占用"这类真实故障。
        # UI 探针在 dom0 帧真实点击 #set-lyrics（true → false），dom1 帧读回滚后的状态。
        $ud = Join-Path $OUT "ud-writefail"
        SeedCfg $ud $BASE
        Get-ChildItem -Path $OUT -Filter "writefail-dom*" -ErrorAction SilentlyContinue | Remove-Item -Force
        $shot0 = Join-Path $OUT "writefail-dom0.png"
        $shot1 = Join-Path $OUT "writefail-dom1.png"
        # 时间线：窗口约 3.3s 出现 → 脚本立刻把 config.json 置只读 → 导航完成后 6s 才点击开关。
        $env:MATE_VERIFY_SHOTS = $shot0 + "@6000;" + $shot1 + "@7500"
        $env:MATE_VERIFY_UI_TOGGLE = "lyrics"
        $off = LogSize
        $p = StartApp $ud ""
        $h = WaitWindow 25000
        $cfgPath = Join-Path $ud "config.json"
        Set-ItemProperty -LiteralPath $cfgPath -Name IsReadOnly -Value $true
        $ro = (Get-Item -LiteralPath $cfgPath).IsReadOnly
        Check "writefail.config.readonly" ($ro -eq $true) ("readonly=" + $ro)
        $json1 = $shot1 + ".json"
        $deadline = (Get-Date).AddSeconds(45)
        while ((Get-Date) -lt $deadline) {
            if (Test-Path $json1) { break }
            if ($p.HasExited) { break }
            Start-Sleep -Milliseconds 200
        }
        $s0 = ReadSnap ($shot0 + ".json")
        $s1 = ReadSnap $json1
        Remove-Item Env:MATE_VERIFY_UI_TOGGLE -ErrorAction SilentlyContinue
        Remove-Item Env:MATE_VERIFY_SHOTS -ErrorAction SilentlyContinue
        $runText = LogSince $off
        $failedLines = @(($runText -split "`r?`n") | Where-Object { $_ -match "\[config\] save failed" })
        Check "writefail.log.records.failure" ($failedLines.Count -ge 1) ("lines=" + $failedLines.Count + " first=" + $(if ($failedLines.Count) { $failedLines[0] } else { "<none>" }))
        Check "writefail.frame2.exists" ($null -ne $s1) ("exists=" + (Test-Path $json1) + " hwnd=" + $h)
        # 宿主内存必须回滚：页面读到的 settings.lyrics 仍是 true
        Check "writefail.host.settings.rolledback" ($null -ne $s1 -and $null -ne $s1.settings -and $s1.settings.lyrics -eq $true) (
            "dom.settings.lyrics=" + $(if ($s1 -and $s1.settings) { $s1.settings.lyrics } else { "<no snap>" }))
        # 控件必须弹回：否则用户会以为已经关掉了歌词
        $tg = $null
        if ($null -ne $s1 -and $null -ne $s1.toggle) { $tg = $s1.toggle.'set-lyrics' }
        Check "writefail.ui.rolledback" ($tg -eq $true) ("checkbox.checked=" + $tg)
        # 必须有可见提示，不能静默
        Check "writefail.toast.visible" ($null -ne $s1 -and $s1.toast -match "未保存") ("toast=" + $(if ($s1) { $s1.toast } else { "<no snap>" }))
        # 磁盘必须仍是旧值（失败没有产生半截或新值）
        $cfg = ReadCfg $ud
        Check "writefail.disk.unchanged" ((CfgVal $cfg "lyrics") -eq $true) ("disk.lyrics=" + (CfgVal $cfg "lyrics"))
        Write-Host ("INFO writefail frame0.toggle=" + $(if ($s0 -and $s0.toggle) { $s0.toggle.'set-lyrics' } else { "<none>" }) + " frame0.toast=" + $(if ($s0) { $s0.toast } else { "<none>" }))
        [void](QuitProcess $p)
    }

    if ($c -eq "pending") {
        # 关键项写入失败不得吞掉已排队的高频保存任务（这是 writefail 覆盖不到的另一条路径）。
        # 场景：lastPage 走 150ms 合批（saveConfig 排了定时器）→ 用户随即点歌词（saveNow 会 clearTimeout
        # 那个定时器）→ 关键项这次写失败。修复前定时器没了、失败也不重排，退出时 flush 又只看定时器，
        # lastPage 永远不会落盘。修复后：失败时把被取消的合批任务重新排队（日志可见第二次 debounced 写），
        # 且退出前的 flush 按 dirty 兜底。
        $ud = Join-Path $OUT "ud-pending"
        SeedCfg $ud $BASE
        $off = LogSize
        # 两条探针同一毫秒执行（按注册顺序：lastPage 先排合批，lyrics 后走立即写），必然落在 150ms 窗口内
        $p = StartApp $ud "lastPage=3@7000;lyrics=0@7000"
        $h = WaitWindow 25000
        $cfgPath = Join-Path $ud "config.json"
        Set-ItemProperty -LiteralPath $cfgPath -Name IsReadOnly -Value $true
        Check "pending.config.readonly" ((Get-Item -LiteralPath $cfgPath).IsReadOnly -eq $true) ("readonly=" + (Get-Item -LiteralPath $cfgPath).IsReadOnly)
        # 前提：lastPage 走的是合批路径（不是立即写），否则本用例测不到定时器被取消的场景
        $lp = WaitLogN $off "\[probe\] setting applied key=lastPage mode=deferred" 1 40000
        Check "pending.lastpage.queued" ($null -ne $lp) ("line=" + $lp)
        # 关键项这次写必须真的失败
        $crit = WaitLogN $off "\[config\] save failed .*reason=setting:lyrics" 1 40000
        Check "pending.critical.failed" ($null -ne $crit) ("line=" + $crit)
        # 被 clearTimeout 掉的合批任务必须重新排队。不能直接匹配"任意一条 debounced 失败"：
        # 启动阶段自身的 saveConfig 也会写一次盘，那时文件已只读，会先产生一条无关的 debounced 失败
        # （实测出现过：48.520 早于探针 51.895，会把这条断言变成假通过）。
        # 判据必须是"出现在关键项失败之后"。
        Start-Sleep -Milliseconds 400
        $runText = LogSince $off
        $lines = @($runText -split "`r?`n")
        $critIdx = -1
        for ($i = 0; $i -lt $lines.Count; $i++) {
            if ($lines[$i] -match "\[config\] save failed .*reason=setting:lyrics") { $critIdx = $i }
        }
        $after = @()
        if ($critIdx -ge 0) {
            for ($j = $critIdx + 1; $j -lt $lines.Count; $j++) {
                if ($lines[$j] -match "\[config\] save failed .*reason=debounced") { $after += $lines[$j] }
            }
        }
        Check "pending.requeued" ($after.Count -ge 1) ("debounced.after.critical=" + $after.Count + " " + $(if ($after.Count) { $after[0] } else { "<none>" }))
        $cfgMid = ReadCfg $ud
        Check "pending.disk.still.old" ((CfgVal $cfgMid "lastPage") -eq 0) ("disk.lastPage=" + (CfgVal $cfgMid "lastPage") + " (仍在失败期，内存值不该已落盘)")
        # 恢复可写后正常退出：退出前 flush 必须把内存里的 lastPage 写回磁盘
        Set-ItemProperty -LiteralPath $cfgPath -Name IsReadOnly -Value $false
        $q = QuitProcess $p
        Check "pending.exit" $q ("exitCode=" + $(if ($q) { $p.ExitCode } else { "alive" }))
        $cfg = ReadCfg $ud
        Check "pending.lastpage.after.flush" ((CfgVal $cfg "lastPage") -eq 3) ("disk.lastPage=" + (CfgVal $cfg "lastPage"))
        Check "pending.lyrics.rolledback" ((CfgVal $cfg "lyrics") -eq $true) ("disk.lyrics=" + (CfgVal $cfg "lyrics"))
        Check "pending.no.tmp" (-not (TmpLeft $ud)) ("tmp=" + (TmpLeft $ud))
        $runText = LogSince $off
        $okFlush = @(($runText -split "`r?`n") | Where-Object { $_ -match "\[config\] save ok .*reason=flush" })
        Check "pending.flush.wrote" ($okFlush.Count -ge 1) ("save.ok.flush.lines=" + $okFlush.Count + " hwnd=" + $h)
    }

    if ($c -eq "illegal") {
        # 探针非法入参必须被拒绝并报错，不能静默当成 false/0 写进配置
        $ud = Join-Path $OUT "ud-illegal"
        SeedCfg $ud $BASE
        $off = LogSize
        $p = StartApp $ud "lyrics=abc;lastPage=xyz;glow=0@2600"
        [void](WaitWindow 25000)
        $rej = WaitLogN $off "\[probe\] setting rejected" 2 30000
        $applied = WaitLogN $off "\[probe\] setting applied key=glow " 1 30000
        KillHard $p
        $txt = LogSince $off
        $rejLines = @(($txt -split "`r?`n") | Where-Object { $_ -match "\[probe\] setting rejected" })
        Check "illegal.rejected.twice" ($rejLines.Count -ge 2) ("rejected=" + $rejLines.Count + " last=" + $rej)
        # 被拒绝的项不应该产生任何写盘记录（否则说明它只是"解析成了别的值"）
        $lyricsWrites = @(($txt -split "`r?`n") | Where-Object { $_ -match "\[config\] save ok .*reason=setting:lyrics" })
        Check "illegal.no.lyrics.write" ($lyricsWrites.Count -eq 0) ("save.ok.lines=" + $lyricsWrites.Count)
        $cfg = ReadCfg $ud
        Check "illegal.lyrics.unchanged" ((CfgVal $cfg "lyrics") -eq $true) ("disk.lyrics=" + (CfgVal $cfg "lyrics"))
        Check "illegal.lastpage.unchanged" ((CfgVal $cfg "lastPage") -eq 0) ("disk.lastPage=" + (CfgVal $cfg "lastPage"))
        Check "illegal.valid.write.still.works" ((CfgVal $cfg "glow") -eq $false) ("disk.glow=" + (CfgVal $cfg "glow") + " probe=" + $applied)
        foreach ($l in $rejLines) { Write-Host ("INFO illegal " + $l) }
    }

    if ($c -eq "corrupt") {
        # 配置内容不可解析时不能静默回落默认值再被下一次写入覆盖（原实现 catch 成 {}，用户配置无痕丢失）。
        # 必须先把原文件隔离成 config.json.broken-<时间戳>、记 [config] load failed，再走默认值。
        # 两个形态：截断 JSON（磁盘/第三方写坏的典型），以及合法但非对象的 "null"（原实现会返回 null，在后续赋值处抛错）。
        foreach ($variant in @(
            @{ name = "truncated"; ud = "ud-corrupt"; body = '{"lyrics": tru' },
            @{ name = "null"; ud = "ud-corrupt-null"; body = 'null' }
        )) {
            $ud = Join-Path $OUT $variant.ud
            SeedCfg $ud $variant.body
            $off = LogSize
            $p = StartApp $ud ""
            $h = WaitWindow 25000
            $hit = WaitLogN $off "\[config\] load failed" 1 20000
            Check ("corrupt." + $variant.name + ".logged") ($null -ne $hit) ("line=" + $hit)
            $broken = @(Get-ChildItem -LiteralPath $ud -Filter "config.json.broken-*" -File -ErrorAction SilentlyContinue)
            Check ("corrupt." + $variant.name + ".quarantined") ($broken.Count -ge 1) ("files=" + $broken.Count + " " + $(if ($broken.Count) { $broken[0].Name } else { "<none>" }))
            # 原始内容必须原样保留在隔离文件里，不能被默认值覆盖
            $kept = if ($broken.Count) { (Get-Content -LiteralPath $broken[0].FullName -Raw -Encoding UTF8) } else { "<none>" }
            if ($null -ne $kept) { $kept = $kept.Trim() }
            Check ("corrupt." + $variant.name + ".original.kept") ($kept -eq $variant.body) ("content=[" + $kept + "]")
            $q = QuitProcess $p
            Check ("corrupt." + $variant.name + ".exit") $q ("exitCode=" + $(if ($q) { $p.ExitCode } else { "alive" }) + " hwnd=" + $h)
            # 退出时 flush 写回默认配置：文件必须重新变成可解析对象
            $cfg = ReadCfg $ud
            Check ("corrupt." + $variant.name + ".rebuilt") ($null -ne $cfg) ("parsed=" + ($null -ne $cfg) + " homeLayout=" + ($null -ne $cfg -and $null -ne $cfg.PSObject.Properties["homeLayout"]))
        }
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
Remove-Item Env:MATE_VERIFY_UI_TOGGLE -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300
[void][S]::RedrawWindow([IntPtr]::Zero, [IntPtr]::Zero, [IntPtr]::Zero, 0x0185)

Write-Host ("SUMMARY failures=" + $script:fail)
if ($script:fail -gt 0) { exit 1 }
exit 0