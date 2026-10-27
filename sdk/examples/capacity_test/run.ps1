<#
  Start the capacity test (-Python: interpreter with PySide6, default python on PATH).
    .\run.ps1 -Src "D:\clips\cam_4k.mp4" [-Count 4] [-Auto] [-Step 2] [-Max 60] [-RamStop 1.0] [-Csv result.csv]
    .\run.ps1 -Src "rtsp://user:pass@10.0.0.5/stream1" -Src "rtsp://..." -Auto
  Removes Qt SDK folders from PATH (two Qt runtimes in one process crash) and
  uses the installed SDK this example lives in.
#>
param(
  [Parameter(Mandatory)][string[]]$Src,
  [int]$Count = 4,
  [switch]$Auto,
  [int]$Step = 2,
  [int]$Max = 80,
  [double]$Warm = 20,
  [double]$Settle = 25,
  [double]$RamStop = 1.0,
  [string]$Csv = '',
  [string]$Python = 'python'
)
$env:PATH = ($env:PATH -split ';' | Where-Object { $_ -notlike '*\Qt\*' -and $_ -notlike 'C:\Qt*' }) -join ';'
$argList = @((Join-Path $PSScriptRoot 'main.py'), '--count', $Count, '--step', $Step, '--max', $Max,
             '--warm', $Warm, '--settle', $Settle, '--ram-stop', $RamStop)
foreach ($s in $Src) { $argList += @('--src', $s) }
if ($Auto) { $argList += '--auto' }
if ($Csv) { $argList += @('--csv', $Csv) }
& $Python @argList
