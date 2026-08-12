# player-sample

Thư viện player video tối giản trên nền FFmpeg. Core xuất AVFrame dạng YUV qua
handle đếm tham chiếu; consumer tự upload lên GPU. Không còn đường RGB24.

## Build

Yêu cầu: MSVC 2022 x64, CMake ≥ 3.21. FFmpeg 7 mặc định được lấy từ sibling
`../ffmpeg/install`.

```powershell
.\build.ps1                 # core + plugin QML, Release
.\build.ps1 -Clean -Test    # xoá build cũ, build xong chạy luôn ctest
.\build.ps1 -NoPlugin       # chỉ core, không cần cài Qt
.\build.ps1 -QtRoot D:\Qt\6.7.3\msvc2022_64 -FfmpegRoot D:\ffmpeg
```

Chạy từ Git Bash thì dùng `build.sh`, tham số tương đương:

```bash
./build.sh                  # core + plugin QML, Release
./build.sh --clean --test
./build.sh --no-plugin
./build.sh --qt-root /d/Qt/6.7.3/msvc2022_64 --ffmpeg-root /d/ffmpeg
```

Cả hai script tự dò Qt trong `C:\Qt` và **dừng lại nếu Qt SDK lệch version với Qt
của PySide6** — lệch thì plugin vẫn build được nhưng lúc chạy sẽ crash hoặc không
nạp được, kèm thông báo không chỉ ra nguyên nhân.

Kết quả: `build/Release/player.dll` và `build/qml/Player/` (module QML).

Nếu PowerShell báo *"running scripts is disabled on this system"*, chạy một lần:

```powershell
Set-ExecutionPolicy -Scope CurrentUser RemoteSigned
```

hoặc gọi thẳng cmake, đúng những gì `build.ps1` làm:

```powershell
cmake -G "Visual Studio 17 2022" -A x64 -S . -B build `
      -DFFMPEG_ROOT=../ffmpeg/install
cmake --build build --config Release --parallel
```

Chỉ build được bằng MSVC — plugin Qt sẽ dùng thư viện này phải khớp ABI với bản
Qt nằm trong wheel PySide6, vốn build bằng MSVC.

## Test

```powershell
ctest --test-dir build -C Release --output-on-failure
```

## Kiểm chứng nhanh, không cần Qt

```powershell
$env:PATH = "..\ffmpeg\install\bin;$env:PATH"
.\build\Release\probe_frame.exe <url-hoặc-file> out.ppm
```

Ghi frame đầu tiên ra file PPM. Ảnh đúng màu và đúng tỉ lệ nghĩa là core chạy
đúng — lỗi hiển thị sau đó nằm ở tầng shader, không phải ở core.

## App demo

```powershell
python app/main.py
```

Sửa danh sách camera trong `app/cameras.json` (`name`, `group`, `url`). Kéo
camera từ cây bên trái vào lưới bên phải — chọn nhiều rồi kéo một lần cũng được,
hoặc double-click, hoặc nút "Thêm đã chọn". Click vào ô để phóng to, bấm ✕ để
đóng. Lưới tự đổi số cột và các ô trượt về chỗ mới.

## Plugin QML và harness

Cần thêm Qt 6.7.3 msvc2022_64 lúc cấu hình:

```powershell
cmake -G "Visual Studio 17 2022" -A x64 -S . -B build `
      -DFFMPEG_ROOT=../ffmpeg/install `
      -DCMAKE_PREFIX_PATH=C:/Qt/6.7.3/msvc2022_64
cmake --build build --config Release --parallel
```

Chỉ cần core, không cần Qt: thêm `-DBUILD_QML_PLUGIN=OFF`.

Chạy: mở `app/harness.py`, sửa danh sách `URLS` ở đầu file rồi

```powershell
python app/harness.py
```

Một URL thì hiển thị đơn, nhiều URL thì tự xếp thành lưới `ceil(sqrt(N))`. Ba
hằng số khác ngay bên dưới `URLS`:

| Hằng số | Ý nghĩa |
|---|---|
| `MAX_RENDER_FPS` | trần nhịp upload GPU mỗi cell (decode vẫn chạy đủ tốc độ nguồn) |
| `SHOT` / `SHOT_DELAY_MS` | đặt đường dẫn PNG để chụp cửa sổ rồi thoát — dùng để kiểm chứng |
| `MEASURE_SECONDS` | đặt số giây để đo CPU/RAM rồi in tổng kết và thoát |

### Hai điều bắt buộc khi chạy dưới Python

**Không bao giờ thêm `C:\Qt\6.7.3\msvc2022_64\bin` vào `PATH`.** Tiến trình phải
dùng đúng bộ Qt DLL mà PySide6 mang theo; hai bộ `Qt6Core.dll` trong cùng một
tiến trình sẽ crash dù trùng version. Qt SDK chỉ cần lúc build.

**Plugin phải được nạp sẵn bằng `ctypes` trước khi QML engine chạm tới** —
`app/qmlsupport.py` lo sẵn trong `bootstrap()`, cả `main.py` lẫn `harness.py` đều gọi. Từ Python 3.8, trình thông
dịch gọi `SetDefaultDllDirectories` khiến `PATH` bị loại khỏi thứ tự tìm DLL của
toàn tiến trình; còn Qt nạp plugin bằng `LOAD_WITH_ALTERED_SEARCH_PATH` vốn
không tra danh sách của `os.add_dll_directory`. Không có lối nào khác cho Qt thấy
phụ thuộc bắc cầu của plugin, và nó chỉ báo *"The specified module could not be
found"* mà không cho biết thiếu gì.

Khi gặp lỗi nạp plugin, dùng `ctypes.WinDLL(<đường dẫn>)` để lấy mã lỗi Windows
thật: **126 là thiếu file, 127 là thiếu symbol** — hai nguyên nhân hoàn toàn khác
nhau mà Qt gộp chung thành một câu.

## Hardware decode

Software decode is the default. Enable D3D11VA for all cameras in
`app/cameras.json`:

```json
{
  "hardwareDecode": true,
  "cameras": []
}
```

A camera can override the global setting:

```json
{
  "name": "Camera H265",
  "group": "Camera",
  "url": "rtsp://...",
  "hardwareDecode": true
}
```

Missing `hardwareDecode`, or `false`, selects software decode. With hardware
enabled, the fallback order is Qt's D3D11 device, a process-wide FFmpeg D3D11
device, then software decode. The QML `VideoItem.decodeBackend` property reports
the backend actually in use:

- `d3d11va-qt`: native decoder textures can be rendered without a CPU download.
- `d3d11va-shared`: hardware decode remains active, but frames are downloaded
  because the decoder and Qt use different D3D11 devices.
- `software`: software was selected or every hardware candidate failed.

`VideoItem.fallbackReason` contains the setup/open/runtime-format failure that
caused the player to move to the next backend. An empty value means no fallback
has occurred.

### Software render fallback

When Qt Quick selects its software adaptation, `VideoItem` bypasses the custom
QRhi material. CPU I420/NV12 frames are converted and scaled directly to the
visible tile size, then rendered through `QImage` and `QSGSimpleTextureNode`.
This path guarantees video output on machines where no usable graphics backend
is available, but it is intended for compatibility rather than high-density 4K
grids because decode, color conversion and composition all consume CPU time.

For software-decoded I420/NV12 frames, the renderer always scales and converts
on the CPU directly to the visible tile size. With the normal Qt Quick GPU
backend, only that tile-sized BGRA image is uploaded for composition; the full
source frame is not uploaded. Native `d3d11va-qt` frames keep their D3D11
texture and use the zero-copy GPU render path.

Force this path for testing on Windows:

```powershell
$env:QT_QUICK_BACKEND="software"
python app/main.py
```

## Getting started

To make it easy for you to get started with GitLab, here's a list of recommended next steps.

Already a pro? Just edit this README.md and make it your own. Want to make it easy? [Use the template at the bottom](#editing-this-readme)!

## Add your files

* [Create](https://docs.gitlab.com/user/project/repository/web_editor/#create-a-file) or [upload](https://docs.gitlab.com/user/project/repository/web_editor/#upload-a-file) files
* [Add files using the command line](https://docs.gitlab.com/topics/git/add_files/#add-files-to-a-git-repository) or push an existing Git repository with the following command:

```
cd existing_repo
git remote add origin https://gitlab.ai-vlab.com/thanhnd/player-sample.git
git branch -M main
git push -uf origin main
```

## Integrate with your tools

* [Set up project integrations](https://gitlab.ai-vlab.com/thanhnd/player-sample/-/settings/integrations)

## Collaborate with your team

* [Invite team members and collaborators](https://docs.gitlab.com/user/project/members/)
* [Create a new merge request](https://docs.gitlab.com/user/project/merge_requests/creating_merge_requests/)
* [Automatically close issues from merge requests](https://docs.gitlab.com/user/project/issues/managing_issues/#closing-issues-automatically)
* [Enable merge request approvals](https://docs.gitlab.com/user/project/merge_requests/approvals/)
* [Set auto-merge](https://docs.gitlab.com/user/project/merge_requests/auto_merge/)

## Test and Deploy

Use the built-in continuous integration in GitLab.

* [Get started with GitLab CI/CD](https://docs.gitlab.com/ci/quick_start/)
* [Analyze your code for known vulnerabilities with Static Application Security Testing (SAST)](https://docs.gitlab.com/user/application_security/sast/)
* [Deploy to Kubernetes, Amazon EC2, or Amazon ECS using Auto Deploy](https://docs.gitlab.com/topics/autodevops/requirements/)
* [Use pull-based deployments for improved Kubernetes management](https://docs.gitlab.com/user/clusters/agent/)
* [Set up protected environments](https://docs.gitlab.com/ci/environments/protected_environments/)

***

# Editing this README

When you're ready to make this README your own, just edit this file and use the handy template below (or feel free to structure it however you want - this is just a starting point!). Thanks to [makeareadme.com](https://www.makeareadme.com/) for this template.

## Suggestions for a good README

Every project is different, so consider which of these sections apply to yours. The sections used in the template are suggestions for most open source projects. Also keep in mind that while a README can be too long and detailed, too long is better than too short. If you think your README is too long, consider utilizing another form of documentation rather than cutting out information.

## Name
Choose a self-explaining name for your project.

## Description
Let people know what your project can do specifically. Provide context and add a link to any reference visitors might be unfamiliar with. A list of Features or a Background subsection can also be added here. If there are alternatives to your project, this is a good place to list differentiating factors.

## Badges
On some READMEs, you may see small images that convey metadata, such as whether or not all the tests are passing for the project. You can use Shields to add some to your README. Many services also have instructions for adding a badge.

## Visuals
Depending on what you are making, it can be a good idea to include screenshots or even a video (you'll frequently see GIFs rather than actual videos). Tools like ttygif can help, but check out Asciinema for a more sophisticated method.

## Installation
Within a particular ecosystem, there may be a common way of installing things, such as using Yarn, NuGet, or Homebrew. However, consider the possibility that whoever is reading your README is a novice and would like more guidance. Listing specific steps helps remove ambiguity and gets people to using your project as quickly as possible. If it only runs in a specific context like a particular programming language version or operating system or has dependencies that have to be installed manually, also add a Requirements subsection.

## Usage
Use examples liberally, and show the expected output if you can. It's helpful to have inline the smallest example of usage that you can demonstrate, while providing links to more sophisticated examples if they are too long to reasonably include in the README.

## Support
Tell people where they can go to for help. It can be any combination of an issue tracker, a chat room, an email address, etc.

## Roadmap
If you have ideas for releases in the future, it is a good idea to list them in the README.

## Contributing
State if you are open to contributions and what your requirements are for accepting them.

For people who want to make changes to your project, it's helpful to have some documentation on how to get started. Perhaps there is a script that they should run or some environment variables that they need to set. Make these steps explicit. These instructions could also be useful to your future self.

You can also document commands to lint the code or run tests. These steps help to ensure high code quality and reduce the likelihood that the changes inadvertently break something. Having instructions for running tests is especially helpful if it requires external setup, such as starting a Selenium server for testing in a browser.

## Authors and acknowledgment
Show your appreciation to those who have contributed to the project.

## License
For open source projects, say how it is licensed.

## Project status
If you have run out of energy or time for your project, put a note at the top of the README saying that development has slowed down or stopped completely. Someone may choose to fork your project or volunteer to step in as a maintainer or owner, allowing your project to keep going. You can also make an explicit request for maintainers.
# Reusable PySide6 QML plugin

The build scripts install a relocatable runtime SDK to
`dist/player-plugin`. The demo application consumes this installed SDK rather
than loading binaries from the CMake build tree.

```powershell
.\build.ps1
python .\app\main.py
```

Manual packaging uses the standard CMake install step:

```powershell
cmake --build build --config Release
cmake --install build --config Release --prefix dist\player-plugin
```

Another PySide6 application can vendor that directory and bootstrap it before
creating a QML engine:

```python
import sys
from pathlib import Path

sdk = Path("third_party/player-plugin")
sys.path.insert(0, str(sdk / "python"))

from player_plugin import install

runtime = install()
engine.addImportPath(str(runtime.qml_import_path))
```

QML then uses the native extension normally:

```qml
import Player 1.0

VideoItem { }
```

The package is Windows x64 and requires the exact Qt version recorded in
`player-plugin.json`, because the renderer links against Qt GUI private APIs.
