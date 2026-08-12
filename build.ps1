<#
.SYNOPSIS
  Build core + plugin QML bằng MSVC 2022.

.DESCRIPTION
  Tự dò Qt và FFmpeg, kiểm tra các điều kiện dễ hỏng rồi mới cấu hình.

  Kiểm tra quan trọng nhất: Qt SDK dùng để build phải TRÙNG version với Qt mà
  PySide6 mang theo. Lệch version thì plugin vẫn build được nhưng sẽ crash hoặc
  không nạp được lúc chạy, với thông báo không chỉ ra nguyên nhân. Thà dừng ở
  đây còn hơn mất một buổi truy lỗi.

.PARAMETER Clean
  Xoá thư mục build trước khi cấu hình.

.PARAMETER Config
  Debug hoặc Release. Mặc định Release.

.PARAMETER NoPlugin
  Chỉ build core (player.dll, test, probe_frame) — không cần Qt.

.PARAMETER Test
  Chạy ctest sau khi build.

.PARAMETER QtRoot
  Thư mục Qt msvc2022_64. Bỏ trống thì tự dò trong C:\Qt.

.PARAMETER FfmpegRoot
  Thư mục FFmpeg có include/ và bin/*.lib. Mặc định dùng sibling
  ../ffmpeg/install.

.EXAMPLE
  .\build.ps1
  .\build.ps1 -Clean -Test
  .\build.ps1 -NoPlugin
  .\build.ps1 -QtRoot D:\Qt\6.7.3\msvc2022_64 -FfmpegRoot D:\ffmpeg

.NOTES
  Nếu PowerShell báo "running scripts is disabled on this system", chạy một lần:
      Set-ExecutionPolicy -Scope CurrentUser RemoteSigned
#>
param(
    [switch]$Clean,
    [ValidateSet("Debug", "Release")] [string]$Config = "Release",
    [switch]$NoPlugin,
    [switch]$Test,
    [string]$QtRoot = "",
    [string]$FfmpegRoot = ""
)

$ErrorActionPreference = "Stop"
$root  = $PSScriptRoot
$build = Join-Path $root "build"
if (-not $FfmpegRoot) {
    $FfmpegRoot = Join-Path (Split-Path $root -Parent) "ffmpeg/install"
}

function Write-Step($msg) { Write-Host "==> $msg" -ForegroundColor Cyan }
function Write-Note($msg) { Write-Host "    $msg" -ForegroundColor DarkGray }
function Fail($msg)       { Write-Host "LỖI: $msg" -ForegroundColor Red; exit 1 }

# ---------------------------------------------------------------------------
# FFmpeg
# ---------------------------------------------------------------------------

Write-Step "Kiểm tra FFmpeg"

if (-not (Test-Path (Join-Path $FfmpegRoot "include/libavcodec/avcodec.h"))) {
    Fail "Không thấy header FFmpeg ở $FfmpegRoot/include. Truyền -FfmpegRoot <đường dẫn>."
}

# Core build bằng MSVC nên cần import lib .lib, không dùng được .dll.a của MinGW.
if (-not (Test-Path (Join-Path $FfmpegRoot "bin/avcodec.lib")) -and
    -not (Test-Path (Join-Path $FfmpegRoot "lib/avcodec.lib"))) {
    Fail @"
$FfmpegRoot thiếu bin/avcodec.lib hoặc lib/avcodec.lib.
Bản FFmpeg này có vẻ chỉ kèm .dll.a (dạng MinGW). Project build bằng MSVC nên
cần bản shared có kèm .lib — tải bản 'shared' từ gyan.dev hoặc BtbN.
"@
}

Write-Note "FFmpeg: $FfmpegRoot"

# ---------------------------------------------------------------------------
# Qt — chỉ cần khi build plugin
# ---------------------------------------------------------------------------

$qtVersion = ""

if (-not $NoPlugin) {
    Write-Step "Kiểm tra Qt"

    if (-not $QtRoot) {
        # Dò các bản Qt 6 có kit msvc2022_64, ưu tiên bản mới nhất.
        #
        # @(...) bọc ngoài là BẮT BUỘC: khi pipeline chỉ ra đúng một phần tử,
        # PowerShell mở gói thành chuỗi, và $candidates[0] khi đó trả về ký tự
        # đầu tiên ('C') thay vì đường dẫn. Máy chỉ cài một bản Qt — tức đa số —
        # sẽ dính đúng ca này.
        $candidates = @()
        if (Test-Path "C:\Qt") {
            $candidates = @(
                Get-ChildItem "C:\Qt" -Directory -ErrorAction SilentlyContinue |
                    Where-Object { $_.Name -match '^6\.\d+\.\d+$' } |
                    Sort-Object { [version]$_.Name } -Descending |
                    ForEach-Object { Join-Path $_.FullName "msvc2022_64" } |
                    Where-Object { Test-Path (Join-Path $_ "lib\cmake\Qt6") }
            )
        }
        if ($candidates.Count -eq 0) {
            Fail @"
Không tự dò được Qt trong C:\Qt.
Truyền -QtRoot <đường dẫn tới ...\msvc2022_64>, hoặc dùng -NoPlugin nếu chỉ cần core.
"@
        }
        $QtRoot = $candidates[0]
    }

    if (-not (Test-Path (Join-Path $QtRoot "lib\cmake\Qt6"))) {
        Fail "$QtRoot không giống thư mục Qt (thiếu lib\cmake\Qt6)."
    }

    # Version lấy từ tên thư mục cha: ...\6.7.3\msvc2022_64
    $qtVersion = Split-Path (Split-Path $QtRoot -Parent) -Leaf
    Write-Note "Qt SDK: $QtRoot  (version $qtVersion)"

    # -- Kiểm tra khớp version với PySide6 ---------------------------------
    #
    # Plugin nạp vào tiến trình Python sẽ dùng Qt DLL CỦA PySide6, không phải
    # của SDK. Hai bên lệch version là hỏng chắc chắn, mà thông báo lúc chạy chỉ
    # là "The specified module could not be found" hoặc crash im lặng.
    $pysideQt = ""
    try {
        $pysideQt = (& python -c "from PySide6.QtCore import qVersion; print(qVersion())" 2>$null).Trim()
    } catch {
        $pysideQt = ""
    }

    if (-not $pysideQt) {
        Write-Note "Không hỏi được version Qt của PySide6 (chưa cài?) — bỏ qua bước đối chiếu."
    } elseif ($pysideQt -ne $qtVersion) {
        Fail @"
Qt SDK ($qtVersion) KHÁC Qt của PySide6 ($pysideQt).

Plugin build bằng SDK nhưng lúc chạy dùng Qt DLL của PySide6, nên lệch version
là crash hoặc không nạp được — và thông báo lỗi sẽ không nói ra nguyên nhân.

Chọn một trong hai:
  - Cài Qt $pysideQt qua Qt Maintenance Tool rồi truyền -QtRoot tới kit msvc2022_64 của nó.
  - Hoặc cài PySide6 đúng version $qtVersion :  pip install "PySide6==$qtVersion"
"@
    } else {
        Write-Note "PySide6 dùng Qt $pysideQt — khớp."
    }
}

# ---------------------------------------------------------------------------
# Cấu hình và build
# ---------------------------------------------------------------------------

if ($Clean -and (Test-Path $build)) {
    Write-Step "Xoá $build"
    Remove-Item -Recurse -Force $build
}

Write-Step "Cấu hình"

$cmakeArgs = @(
    "-G", "Visual Studio 17 2022", "-A", "x64",
    "-S", $root, "-B", $build,
    "-DFFMPEG_ROOT=$FfmpegRoot"
)
if ($NoPlugin) {
    $cmakeArgs += "-DBUILD_QML_PLUGIN=OFF"
    Write-Note "Bỏ qua plugin QML (-NoPlugin)"
} else {
    $cmakeArgs += "-DBUILD_QML_PLUGIN=ON"
    $cmakeArgs += "-DCMAKE_PREFIX_PATH=$QtRoot"
}

& cmake @cmakeArgs
if ($LASTEXITCODE -ne 0) { Fail "cmake configure thất bại" }

Write-Step "Build ($Config)"
& cmake --build $build --config $Config --parallel
if ($LASTEXITCODE -ne 0) { Fail "cmake build thất bại" }

if (-not $NoPlugin) {
    Write-Step "Cài Player QML SDK"
    $sdk = Join-Path $root "dist\player-plugin"
    & cmake --install $build --config $Config --prefix $sdk
    if ($LASTEXITCODE -ne 0) { Fail "cmake install thất bại" }
}

# ---------------------------------------------------------------------------
# Test
# ---------------------------------------------------------------------------

if ($Test) {
    Write-Step "Chạy test"
    & ctest --test-dir $build -C $Config --output-on-failure
    if ($LASTEXITCODE -ne 0) { Fail "có test thất bại" }
}

# ---------------------------------------------------------------------------
# Tổng kết
# ---------------------------------------------------------------------------

Write-Host ""
Write-Step "Xong"
Write-Note "core:        $build\$Config\player.dll"
Write-Note "probe_frame: $build\$Config\probe_frame.exe"

if (-not $NoPlugin) {
    $pluginDir = Join-Path $root "dist\player-plugin\qml\Player"
    Write-Note "plugin SDK:  $pluginDir\playerqml.dll"

    # player.dll và FFmpeg được CMake chép sang cạnh plugin — thiếu thì lúc chạy
    # Qt chỉ báo "module could not be found" mà không nói thiếu cái gì.
    foreach ($f in @("playerqml.dll", "qmldir", "player.dll", "avcodec-61.dll")) {
        if (-not (Test-Path (Join-Path $pluginDir $f))) {
            Write-Host "    CẢNH BÁO: thiếu $f trong $pluginDir" -ForegroundColor Yellow
        }
    }
}

Write-Host ""
if (-not $Test) {
    Write-Note "Chạy test:  ctest --test-dir $build -C $Config --output-on-failure"
}
if (-not $NoPlugin) {
    Write-Note "Chạy app:   python app\main.py"
    Write-Note "Chẩn đoán:  python app\harness.py   (sửa URLS ở đầu file)"
}
