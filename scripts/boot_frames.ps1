# 启动中间帧取证：冷启动后按固定间隔截全屏，用于人工检查首屏是否出现空白、
# 字体跳变、图标补齐或闪黑。结果为逐帧 PNG，文件名带相对启动的毫秒数。
#
# 用法：powershell -NoProfile -ExecutionPolicy Bypass -File scripts\boot_frames.ps1 [-Count 16] [-IntervalMs 150]
param(
  [int]$Count = 16,
  [int]$IntervalMs = 150,
  [string]$OutDir = ""
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $root 'build\boot_frames' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
Get-ChildItem $OutDir -Filter *.png -ErrorAction SilentlyContinue | Remove-Item -Force

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

$exe = Join-Path $root 'bin\MateTV.exe'
if (-not (Test-Path $exe)) { throw "missing $exe" }

Get-Process -Name MateTV,matetv-helper -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 600

$bounds = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$sw = [System.Diagnostics.Stopwatch]::StartNew()
Start-Process -FilePath $exe | Out-Null

for ($i = 0; $i -lt $Count; $i++) {
  $due = $i * $IntervalMs
  while ($sw.ElapsedMilliseconds -lt $due) { Start-Sleep -Milliseconds 5 }
  $bmp = New-Object System.Drawing.Bitmap $bounds.Width, $bounds.Height
  $g = [System.Drawing.Graphics]::FromImage($bmp)
  $g.CopyFromScreen($bounds.Location, [System.Drawing.Point]::Empty, $bounds.Size)
  $g.Dispose()
  $ms = $sw.ElapsedMilliseconds
  $name = 'frame_{0:d2}_{1:d4}ms.png' -f $i, $ms
  $bmp.Save((Join-Path $OutDir $name), [System.Drawing.Imaging.ImageFormat]::Png)
  $bmp.Dispose()
}

Write-Output ("frames=" + $Count + " intervalMs=" + $IntervalMs + " dir=" + $OutDir)