param([string]$Python = "python")
$trialRoot = Split-Path $PSScriptRoot -Parent
if ($Python -eq "python") {
  $candidate = Join-Path $trialRoot "../../../env/Scripts/python.exe"
  if(Test-Path -LiteralPath $candidate) { $Python=$candidate }
}
$previous = $env:PLAYER_PLUGIN_ROOT
try {
  $env:PLAYER_PLUGIN_ROOT=Join-Path $trialRoot "build/load-control-package"
  & $Python (Join-Path $trialRoot "app/main.py")
} finally { $env:PLAYER_PLUGIN_ROOT=$previous }
