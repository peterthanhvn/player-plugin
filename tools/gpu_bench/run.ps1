<#
  Run one bench on the GPU of a vendor.
    .\run.ps1 -Vendor intel|nvidia -N 4 -Tag intel_800x500 [-Mode HARDWARE_ONLY] [-Script bench.py]
  BENCH_* variables pass through to the script. The DXGI index of the vendor
  is looked up right before the run (DXGI order follows the primary display).
  Refuses to run (exit 3, BLOCKED) when free RAM < 4 GB or NVIDIA uses >= 1.5 GB.
#>
param(
  [Parameter(Mandatory)][ValidateSet('intel', 'nvidia')][string]$Vendor,
  [int]$N = 4,
  [string]$Tag = "$Vendor",
  [string]$Mode = 'HARDWARE_ONLY',
  [string]$Script = 'bench.py',
  [int]$TimeoutSec = 150,
  [string]$Python = 'python'
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$freeMb = [int]((Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1024)
$nvMb = -1
if (Get-Command nvidia-smi -ErrorAction SilentlyContinue) {
  $nvMb = [int](nvidia-smi --query-gpu=memory.used --format=csv,noheader,nounits | Select-Object -First 1)
}
Write-Output "PRE free_ram_mb=$freeMb nv_used_mb=$nvMb"
if ($freeMb -lt 4096 -or $nvMb -ge 1536) { Write-Output 'BLOCKED'; exit 3 }

$index = & $Python -I (Join-Path $here 'adapters.py') $Vendor
if ($LASTEXITCODE -ne 0) { throw "no $Vendor adapter" }
$env:QT_D3D_ADAPTER_INDEX = "$index".Trim()
$env:BENCH_QT_VENDOR = $Vendor
$env:QSG_RHI_BACKEND = 'd3d11'
$env:QT_FORCE_STDERR_LOGGING = '1'
Write-Output "ADAPTER $Vendor -> QT_D3D_ADAPTER_INDEX=$($env:QT_D3D_ADAPTER_INDEX)"

$out = if ($env:BENCH_OUT) { $env:BENCH_OUT } else { Join-Path $here '..\..\build\gpu_bench' }
New-Item -ItemType Directory -Force $out | Out-Null
$log = Join-Path $out "$Tag`_n$N$($env:BENCH_SUFFIX).log"
$argList = @("`"$(Join-Path $here $Script)`"", $N, $Tag, $Mode)
$p = Start-Process -FilePath $Python -ArgumentList $argList -NoNewWindow -PassThru `
       -RedirectStandardOutput $log -RedirectStandardError "$log.err"
if (-not $p.WaitForExit($TimeoutSec * 1000)) { $p.Kill(); Write-Output "TIMEOUT $Tag" }
Get-Content $log, "$log.err" | Select-String -Pattern 'SUMMARY|BACKEND|CELL|TRACE|DIST|ADD|MEAS_START|RAM_STOP|COLOR|QML|Traceback|Error|SCREEN|D3D11 (ERROR|WARNING|CORRUPTION)' |
  ForEach-Object { $_.Line }
