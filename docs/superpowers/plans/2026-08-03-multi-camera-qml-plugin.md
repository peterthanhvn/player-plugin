# QML Plugin — VideoItem (Plan 2/3)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Một QML module `Player 1.0` chứa `VideoItem` — một `QQuickItem` C++ nhận `url`, tự quản vòng đời `Player` của core, và render frame YUV thẳng lên GPU bằng shader, dùng được từ PySide6 qua `QQuickWidget`.

**Architecture:** `VideoItem` (QQuickItem, GUI thread) giữ `PlayerHandle` (bọc `shared_ptr<Player>`, mở/đóng trên `QThreadPool`) và dựng `VideoNode` (`QSGGeometryNode` + `YuvMaterial`) trên render thread. `PlaneTexture` là `QSGTexture` tự quản, upload từng plane vào `QRhiTexture` R8/RG8 tái sử dụng. `RenderClock` là một `QTimer` dùng chung quyết định khi nào item nào cần `update()`.

**Tech Stack:** C++17, MSVC 2022 x64, Qt 6.7.3 msvc2022_64 (`Quick`, `Gui`, `GuiPrivate`, `ShaderTools`), PySide6 6.7.3, `libplayer` từ Plan 1.

**Spec:** [2026-07-31-multi-camera-qml-demo-design.md](../specs/2026-07-31-multi-camera-qml-demo-design.md) — phần "Component 2".
**Plan trước:** [2026-07-31-multi-camera-core-avframe.md](2026-07-31-multi-camera-core-avframe.md) — đã hoàn tất.

---

## Điều kiện tiên quyết (đã có)

Plan 1 xong trên nhánh `feat/core-avframe`: `build/Release/player.dll` + `player.lib`, API `player_acquire_frame` / `player_frame_info` / `player_frame_release` / `player_latest_seq` / `player_get_state` / `player_get_error`, 4/4 unit test xanh, `probe_frame` xác nhận core đúng màu.

## Sự thật môi trường đã kiểm chứng (đừng kiểm lại)

| Điều | Kết quả |
|---|---|
| `qrhi.h` | `C:/Qt/6.7.3/msvc2022_64/include/QtGui/6.7.3/QtGui/rhi/qrhi.h` — include bằng `<rhi/qrhi.h>`, cần target `Qt6::GuiPrivate` |
| `Qt6::GuiPrivate` | Tồn tại (`add_library(Qt6::GuiPrivate INTERFACE IMPORTED)`) |
| Lớp QRhi | `Q_GUI_EXPORT` → export từ `Qt6Gui.dll`, link được |
| `QSGTexture::rhiTexture()` | `virtual QRhiTexture *rhiTexture() const` — có |
| `QSGTexture::commitTextureOperations()` | `virtual void commitTextureOperations(QRhi*, QRhiResourceUpdateBatch*)` — có |
| `QRhiTextureSubresourceUploadDescription::setDataStride()` | Có — bắt buộc dùng cho `linesize` |
| `QRhiTexture::R8`, `RG8` | Có |
| `QQuickWindow::rhi()` | Public trong 6.7.3 |
| `qsb.exe` + `Qt6ShaderTools` | Có |
| PySide6 | 6.7.3, Qt trùng version |

## Rủi ro lớn nhất, và cách plan này xử lý

Câu hỏi không thể trả lời bằng đọc code: **một plugin C++ build bằng Qt SDK 6.7.3 có thật sự nạp được vào tiến trình PySide6 và render không?** Đó là câu hỏi ABI — hoặc chạy, hoặc crash.

Vì vậy **Task 1 là một spike tối giản**: một `VideoItem` chỉ vẽ ô màu đặc, nạp từ PySide6. Không shader, không FFmpeg, không thread. Nếu nó hiện lên màn hình thì mọi thứ còn lại là tăng dần. Nếu không, ta biết sau một giờ thay vì sau khi đã viết sáu file.

Đây là cùng một triết lý với `probe_frame` ở Plan 1: chứng minh tầng nền trước, bằng thứ nhỏ nhất có thể.

## File Structure

| File | Trách nhiệm |
|---|---|
| `plugin/CMakeLists.txt` | `qt_add_qml_module` + `qt_add_shaders`, link `player` và `Qt6::GuiPrivate` |
| `plugin/videoitem.h` / `.cpp` | `QQuickItem`: property `url`/`state`/`fillMode`/`maxRenderFps`, `updatePaintNode` |
| `plugin/playerhandle.h` / `.cpp` | `shared_ptr<Player>` + mở/đóng bất đồng bộ qua `QThreadPool` |
| `plugin/planetexture.h` / `.cpp` | `QSGTexture` bọc `QRhiTexture` R8/RG8 — **chỗ duy nhất đụng QRhi** |
| `plugin/yuvmaterial.h` / `.cpp` | `QSGMaterial` + `QSGMaterialShader`, ma trận chuyển màu |
| `plugin/videonode.h` / `.cpp` | `QSGGeometryNode`: hình học, fillMode, gắn material |
| `plugin/renderclock.h` / `.cpp` | Một `QTimer` dùng chung, giới hạn fps theo từng item |
| `plugin/shaders/yuv.vert` | Vertex shader dùng chung |
| `plugin/shaders/yuv_i420.frag` | 3 sampler R8 |
| `plugin/shaders/yuv_nv12.frag` | 2 sampler (R8 + RG8) |
| `app/harness.py` | Cửa sổ PySide6 tối giản một camera, để kiểm chứng từng chặng |
| `app/qml/Harness.qml` | QML tối giản dùng `VideoItem` |

---

## Task 1: Spike — plugin C++ nạp được vào PySide6

Mục tiêu duy nhất: chứng minh ABI khớp. `VideoItem` ở task này **chưa** liên quan gì tới video.

**Files:**
- Create: `plugin/videoitem.h`, `plugin/videoitem.cpp`
- Create: `plugin/CMakeLists.txt`
- Create: `app/qml/Harness.qml`, `app/harness.py`
- Modify: `CMakeLists.txt` (thêm `add_subdirectory(plugin)`)

- [ ] **Step 1: Viết `plugin/videoitem.h` — bản stub**

```cpp
#pragma once

#include <QColor>
#include <QQuickItem>

/*
 * Task 1 chỉ là spike kiểm chứng ABI: vẽ một ô màu đặc.
 * Toàn bộ phần video được thêm ở các task sau.
 */
class VideoItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT

  Q_PROPERTY(QColor fillColor READ fillColor WRITE setFillColor NOTIFY fillColorChanged)

public:
  explicit VideoItem(QQuickItem *parent = nullptr);

  QColor fillColor() const { return m_fillColor; }
  void   setFillColor(const QColor &c);

signals:
  void fillColorChanged();

protected:
  QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;

private:
  QColor m_fillColor = QColor(32, 96, 160);
};
```

- [ ] **Step 2: Viết `plugin/videoitem.cpp`**

```cpp
#include "videoitem.h"

#include <QSGSimpleRectNode>

VideoItem::VideoItem(QQuickItem *parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
}

void VideoItem::setFillColor(const QColor &c) {
  if (m_fillColor == c)
    return;
  m_fillColor = c;
  emit fillColorChanged();
  update();
}

QSGNode *VideoItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *) {
  auto *node = static_cast<QSGSimpleRectNode *>(old);
  if (!node)
    node = new QSGSimpleRectNode();
  node->setRect(boundingRect());
  node->setColor(m_fillColor);
  return node;
}
```

- [ ] **Step 3: Viết `plugin/CMakeLists.txt`**

```cmake
find_package(Qt6 6.7.3 EXACT REQUIRED COMPONENTS Quick Gui ShaderTools)

qt_standard_project_setup(REQUIRES 6.5)

# PLUGIN_TARGET trỏ về chính backing target: module chỉ còn MỘT DLL.
# Mặc định Qt sinh hai DLL (playerqml.dll + playerqmlplugin.dll) và cái sau phụ
# thuộc cái trước; khi QML engine nạp plugin, phụ thuộc chéo đó không giải quyết
# được, và thông báo lỗi chỉ là "Cannot load library ...: The specified module
# could not be found" — không hề nói DLL nào thiếu. Một DLL thì không có vấn đề.
qt_add_qml_module(playerqml
    URI Player
    VERSION 1.0
    PLUGIN_TARGET playerqml
    OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml/Player
    SOURCES
        videoitem.h
        videoitem.cpp
)

target_link_libraries(playerqml PRIVATE Qt6::Quick Qt6::Gui)

# OUTPUT_DIRECTORY chỉ quyết định chỗ đặt qmldir/qmltypes; DLL vẫn rơi vào thư
# mục build mặc định. QML engine lại tìm plugin NGAY CẠNH qmldir, nên phải kéo
# target về đó. Generator của Visual Studio còn tự chèn thêm thư mục con theo
# cấu hình (Release/Debug), nên phải đặt cả biến thể _<CONFIG> để triệt.
set(PLAYER_QML_DIR ${CMAKE_BINARY_DIR}/qml/Player)

set_target_properties(playerqml PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY         ${PLAYER_QML_DIR}
    RUNTIME_OUTPUT_DIRECTORY_DEBUG   ${PLAYER_QML_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${PLAYER_QML_DIR}
    LIBRARY_OUTPUT_DIRECTORY         ${PLAYER_QML_DIR}
    LIBRARY_OUTPUT_DIRECTORY_DEBUG   ${PLAYER_QML_DIR}
    LIBRARY_OUTPUT_DIRECTORY_RELEASE ${PLAYER_QML_DIR})
```

`Qt6::GuiPrivate`, `player`, và shader được thêm ở các task sau — task này giữ bề mặt nhỏ nhất để nếu crash thì biết chắc nguyên nhân là ABI chứ không phải thứ khác.

- [ ] **Step 4: Nối vào `CMakeLists.txt` gốc**

Thêm vào cuối file:

```cmake
# ============================================================================
# plugin QML (Plan 2)
# ============================================================================

option(BUILD_QML_PLUGIN "Build the Qt/QML VideoItem plugin" ON)
if(BUILD_QML_PLUGIN)
    add_subdirectory(plugin)
endif()
```

Cờ `BUILD_QML_PLUGIN` để ai chỉ cần core (ví dụ chạy `probe_frame`) vẫn build được mà không cần Qt.

Cần thêm `CXX` vào `project()` ở dòng đầu:

```cmake
project(player_sample VERSION 2.0.0 LANGUAGES C CXX)
```

- [ ] **Step 5: Viết `app/qml/Harness.qml`**

```qml
import QtQuick
import Player 1.0

Rectangle {
    color: "#111"

    VideoItem {
        id: video
        anchors.fill: parent
        anchors.margins: 24
        fillColor: "#2060a0"
    }

    Text {
        anchors.centerIn: parent
        color: "white"
        font.pixelSize: 18
        text: "VideoItem C++ đã nạp được: " + video.width.toFixed(0) + "x" + video.height.toFixed(0)
    }
}
```

- [ ] **Step 6: Viết `app/harness.py`**

```python
"""
Harness tối giản: nạp plugin QML C++ vào tiến trình PySide6.

Mục đích của Task 1 là trả lời đúng một câu hỏi: plugin build bằng Qt SDK
6.7.3 có nạp được vào tiến trình dùng Qt của PySide6 6.7.3 không?

Chỉ được nạp Qt DLL CỦA PySide6. Không bao giờ thêm C:/Qt vào PATH — hai bộ
Qt6Core.dll trong một tiến trình sẽ crash dù cùng version.
"""

import os
import sys
from pathlib import Path

from PySide6.QtCore import QUrl
from PySide6.QtQuickWidgets import QQuickWidget
from PySide6.QtWidgets import QApplication, QMainWindow

ROOT = Path(__file__).resolve().parent.parent
QML_IMPORT_DIR = ROOT / "build" / "qml"
QML_FILE = Path(__file__).resolve().parent / "qml" / "Harness.qml"

# player.dll và FFmpeg cần tìm được; Qt thì lấy từ PySide6 (đã nạp sẵn).
for d in (ROOT / "build" / "Release", Path(os.environ.get("FFMPEG_BIN", r"C:\ffmpeg\bin"))):
    if d.is_dir():
        os.add_dll_directory(str(d))


def main() -> int:
    app = QApplication(sys.argv)

    win = QMainWindow()
    win.setWindowTitle("VideoItem harness")
    win.resize(960, 540)

    view = QQuickWidget()
    view.engine().addImportPath(str(QML_IMPORT_DIR))
    view.setResizeMode(QQuickWidget.ResizeMode.SizeRootObjectToView)
    view.setSource(QUrl.fromLocalFile(str(QML_FILE)))

    if view.status() == QQuickWidget.Status.Error:
        for err in view.errors():
            print(f"QML error: {err.toString()}", file=sys.stderr)
        return 1

    win.setCentralWidget(view)
    win.show()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
```

- [ ] **Step 7: Build**

```
cmake -G "Visual Studio 17 2022" -A x64 -S . -B build -DFFMPEG_ROOT=C:/ffmpeg -DCMAKE_PREFIX_PATH=C:/Qt/6.7.3/msvc2022_64
cmake --build build --config Release --parallel
```

Expected: `build/qml/Player/` chứa `playerqml.dll` (hoặc `playerqmlplugin.dll`) và `qmldir`.

Kiểm tra: `ls build/qml/Player/` phải thấy `qmldir`.

- [ ] **Step 8: Chạy harness — đây là phép thử ABI**

```
python app/harness.py --shot spike.png
```

`harness.py` có chế độ `--shot`: đợi rồi gọi `QQuickWidget.grabFramebuffer()`, ghi
ra PNG và thoát. Ảnh đó là **bằng chứng khách quan** rằng scene graph đã vẽ thật,
khác hẳn với "cửa sổ trông có vẻ chạy" — và kiểm chứng lại được bất cứ lúc nào.

Expected: PNG 960x540, nền tối, ô xanh có lề 24px, chữ trắng ở giữa báo `912x492`
(960−48 × 540−48).

**Nếu crash ngay khi khởi động** thì đó chính là bất khớp ABI — dừng lại và báo,
đừng sửa vòng vo. Kiểm tra: `python -c "import PySide6.QtCore as c; print(c.__version__)"`
phải in `6.7.3`, và `PATH` **không** được chứa `C:\Qt\...\bin`.

**Nếu QML báo `module "Player" is not installed`**: đường import sai. Xác nhận
`build/qml/Player/qmldir` tồn tại và `QML_IMPORT_DIR` trỏ vào `build/qml` (thư mục
cha), không phải `build/qml/Player`.

**Nếu QML báo `Cannot load library ...: The specified module could not be found`**:
plugin nạp không được vì thiếu DLL phụ thuộc, KHÔNG phải vì ABI. Thông báo này
không nói tên DLL thiếu, nên soi bằng
`C:/Qt/Tools/mingw1310_64/bin/objdump.exe -p <dll> | grep "DLL Name"`.
Nguyên nhân hay gặp nhất chính là phụ thuộc chéo giữa hai DLL của module — đã
được xử lý bằng `PLUGIN_TARGET` ở Step 3.

- [ ] **Step 9: Commit**

```bash
git add plugin/ app/ CMakeLists.txt
git commit -m "feat(plugin): minimal QML module loading in PySide6"
```

---

## Task 2: `PlaneTexture` — texture R8/RG8 tự quản

**Files:**
- Create: `plugin/planetexture.h`, `plugin/planetexture.cpp`
- Modify: `plugin/CMakeLists.txt`

- [ ] **Step 1: Viết `plugin/planetexture.h`**

```cpp
#pragma once

#include <QSGTexture>
#include <QSize>
#include <rhi/qrhi.h>

#include <vector>

/*
 * Một plane của frame YUV, nằm trong một QRhiTexture tái sử dụng.
 *
 * Đây là chỗ DUY NHẤT trong codebase đụng tới QRhi. Nếu về sau cần đổi sang
 * đường khác (ví dụ QQuickWindow::createTextureFromImage) thì chỉ thay ruột
 * file này, không lan ra ngoài.
 *
 * Vòng đời: đối tượng do scene graph sở hữu (VideoNode giao cho material),
 * mọi phương thức chỉ được gọi trên render thread.
 */
class PlaneTexture : public QSGTexture {
public:
  PlaneTexture();
  ~PlaneTexture() override;

  /* Nhận dữ liệu plane cho frame kế tiếp. Chỉ sao chép vào staging buffer —
   * việc upload thật diễn ra trong commitTextureOperations, đúng thời điểm
   * scene graph đưa QRhi và batch vào.
   *
   * stride là linesize của AVFrame, gần như luôn LỚN HƠN width do align 32/64
   * byte. Quên chỗ này là hình bị xé chéo. */
  void setPlane(const uchar *data, int stride, const QSize &size,
                QRhiTexture::Format format);

  /* QSGTexture */
  QSize        textureSize() const override { return m_size; }
  bool         hasAlphaChannel() const override { return false; }
  bool         hasMipmaps() const override { return false; }
  qint64       comparisonKey() const override;
  QRhiTexture *rhiTexture() const override { return m_texture; }
  void commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *batch) override;

private:
  QRhiTexture         *m_texture = nullptr;
  QSize                m_size;
  QRhiTexture::Format  m_format = QRhiTexture::R8;
  std::vector<uchar>   m_staging; /* đã gói chặt: stride == width */
  bool                 m_dirty = false;
};
```

- [ ] **Step 2: Viết `plugin/planetexture.cpp`**

```cpp
#include "planetexture.h"

#include <cstring>

PlaneTexture::PlaneTexture() = default;

PlaneTexture::~PlaneTexture() {
  delete m_texture;
}

qint64 PlaneTexture::comparisonKey() const {
  /* Mỗi PlaneTexture là một tài nguyên riêng; dùng chính địa chỉ làm khoá. */
  return qint64(this);
}

void PlaneTexture::setPlane(const uchar *data, int stride, const QSize &size,
                            QRhiTexture::Format format) {
  if (!data || size.isEmpty() || stride <= 0)
    return;

  if (size != m_size || format != m_format) {
    /* Kích thước hoặc định dạng đổi → texture cũ vô dụng. Xoá con trỏ để
     * commitTextureOperations tạo lại; QRhiTexture chỉ được tạo khi đã có QRhi,
     * mà ở đây ta chưa có. */
    delete m_texture;
    m_texture = nullptr;
    m_size    = size;
    m_format  = format;
  }

  /* Số byte mỗi pixel theo định dạng đang dùng. */
  const int bpp = (format == QRhiTexture::RG8) ? 2 : 1;
  const int packedStride = m_size.width() * bpp;

  m_staging.resize(size_t(packedStride) * m_size.height());

  /* Gói chặt từng dòng: bỏ phần padding của linesize. QRhi có setDataStride,
   * nhưng gói ở đây khiến staging buffer nhỏ hơn và độc lập với align của
   * FFmpeg, đổi lại một lần memcpy mỗi dòng — rẻ hơn nhiều so với việc giữ
   * tham chiếu vào AVFrame qua nhiều frame render. */
  for (int y = 0; y < m_size.height(); ++y)
    std::memcpy(m_staging.data() + size_t(y) * packedStride,
                data + size_t(y) * stride, size_t(packedStride));

  m_dirty = true;
}

void PlaneTexture::commitTextureOperations(QRhi *rhi, QRhiResourceUpdateBatch *batch) {
  if (m_size.isEmpty())
    return;

  if (!m_texture) {
    m_texture = rhi->newTexture(m_format, m_size, 1, QRhiTexture::UsedAsTransferSource);
    if (!m_texture || !m_texture->create()) {
      delete m_texture;
      m_texture = nullptr;
      return;
    }
    m_dirty = true; /* texture mới thì phải nạp lại dữ liệu */
  }

  if (!m_dirty)
    return;

  const int bpp = (m_format == QRhiTexture::RG8) ? 2 : 1;

  QRhiTextureSubresourceUploadDescription sub(m_staging.data(),
                                              int(m_staging.size()));
  sub.setDataStride(quint32(m_size.width() * bpp));

  QRhiTextureUploadDescription desc({0, 0, sub});
  batch->uploadTexture(m_texture, desc);

  m_dirty = false;
}
```

- [ ] **Step 3: Cập nhật `plugin/CMakeLists.txt`**

Chỉ hai thay đổi: thêm nguồn vào `SOURCES`, và thêm `Qt6::GuiPrivate` vào
`target_link_libraries`.

```cmake
    SOURCES
        videoitem.h     videoitem.cpp
        planetexture.h  planetexture.cpp
)

target_link_libraries(playerqml PRIVATE Qt6::Quick Qt6::Gui Qt6::GuiPrivate)
```

**Đừng thêm `GuiPrivate` vào `find_package(... COMPONENTS ...)`** — nó không phải
component tìm được (không có `Qt6GuiPrivateConfig.cmake`), và CMake sẽ dừng với
lỗi "could not find package". Target `Qt6::GuiPrivate` được định nghĩa sẵn bên
trong `Qt6GuiConfig.cmake`, nên tìm `Gui` là đủ để link vào nó.

- [ ] **Step 4: Build để xác nhận `<rhi/qrhi.h>` include được**

Run: `cmake --build build --config Release --target playerqml`
Expected: build thành công. Nếu báo `Cannot open include file: 'rhi/qrhi.h'` thì `Qt6::GuiPrivate` chưa được link — kiểm tra lại `target_link_libraries`.

- [ ] **Step 5: Commit**

```bash
git add plugin/
git commit -m "feat(plugin): add PlaneTexture wrapping a reusable QRhi texture"
```

---

## Task 3: Shader và `YuvMaterial`

**Files:**
- Create: `plugin/shaders/yuv.vert`, `plugin/shaders/yuv_i420.frag`, `plugin/shaders/yuv_nv12.frag`
- Create: `plugin/yuvmaterial.h`, `plugin/yuvmaterial.cpp`
- Modify: `plugin/CMakeLists.txt`

- [ ] **Step 1: Viết `plugin/shaders/yuv.vert`**

```glsl
#version 440

layout(location = 0) in vec4 qt_Vertex;
layout(location = 1) in vec2 qt_MultiTexCoord0;

layout(location = 0) out vec2 vTexCoord;

layout(std140, binding = 0) uniform buf {
    mat4  qt_Matrix;
    mat4  colorMatrix;
    float qt_Opacity;
} ubuf;

void main() {
    gl_Position = ubuf.qt_Matrix * qt_Vertex;
    vTexCoord   = qt_MultiTexCoord0;
}
```

- [ ] **Step 2: Viết `plugin/shaders/yuv_i420.frag`**

```glsl
#version 440

layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4  qt_Matrix;
    mat4  colorMatrix;
    float qt_Opacity;
} ubuf;

layout(binding = 1) uniform sampler2D planeY;
layout(binding = 2) uniform sampler2D planeU;
layout(binding = 3) uniform sampler2D planeV;

void main() {
    float y = texture(planeY, vTexCoord).r;
    float u = texture(planeU, vTexCoord).r;
    float v = texture(planeV, vTexCoord).r;

    // colorMatrix gói cả hệ số YUV->RGB lẫn phần bù dải màu (xem yuvmaterial.cpp)
    vec4 rgb = ubuf.colorMatrix * vec4(y, u, v, 1.0);
    fragColor = vec4(clamp(rgb.rgb, 0.0, 1.0), 1.0) * ubuf.qt_Opacity;
}
```

- [ ] **Step 3: Viết `plugin/shaders/yuv_nv12.frag`**

Giống hệt bản I420, chỉ khác chỗ lấy U và V: NV12 để U/V xen kẽ trong một plane RG8.

```glsl
#version 440

layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4  qt_Matrix;
    mat4  colorMatrix;
    float qt_Opacity;
} ubuf;

layout(binding = 1) uniform sampler2D planeY;
layout(binding = 2) uniform sampler2D planeUV;

void main() {
    float y  = texture(planeY, vTexCoord).r;
    vec2  uv = texture(planeUV, vTexCoord).rg;

    vec4 rgb = ubuf.colorMatrix * vec4(y, uv.x, uv.y, 1.0);
    fragColor = vec4(clamp(rgb.rgb, 0.0, 1.0), 1.0) * ubuf.qt_Opacity;
}
```

- [ ] **Step 4: Viết `plugin/yuvmaterial.h`**

```cpp
#pragma once

#include <QMatrix4x4>
#include <QSGMaterial>
#include <QSGMaterialShader>

#include "planetexture.h"
#include "player.h"

/*
 * Material chuyển YUV -> RGB trên GPU.
 *
 * Ma trận màu được tính sẵn trên CPU và gói vào uniform, thay vì phân nhánh
 * trong shader: cùng một shader phục vụ được cả BT.601/BT.709 và cả hai dải màu.
 */
class YuvMaterial : public QSGMaterial {
public:
  explicit YuvMaterial(PlayerPixFmt fmt);
  ~YuvMaterial() override;

  QSGMaterialType     *type() const override;
  QSGMaterialShader   *createShader(QSGRendererInterface::RenderMode) const override;
  int                  compare(const QSGMaterial *other) const override;

  /* Nạp dữ liệu frame mới. Gọi trên render thread. */
  void setFrame(const PlayerFrameInfo &info);

  PlayerPixFmt   format() const { return m_format; }
  PlaneTexture  *plane(int i) const { return m_planes[i]; }
  int            planeCount() const { return m_format == PLAYER_PIX_NV12 ? 2 : 3; }
  const QMatrix4x4 &colorMatrix() const { return m_colorMatrix; }

private:
  PlayerPixFmt  m_format;
  PlaneTexture *m_planes[3] = {nullptr, nullptr, nullptr};
  QMatrix4x4    m_colorMatrix;
};
```

- [ ] **Step 5: Viết `plugin/yuvmaterial.cpp`**

```cpp
#include "yuvmaterial.h"

#include <QFile>

namespace {

/*
 * Ma trận chuyển YUV -> RGB, gói luôn phần bù dải màu.
 *
 * Tác động lên vec4(Y, U, V, 1) với các thành phần đã chuẩn hoá về [0,1].
 * Hàng cuối là hằng số: nó bù đi phần offset (Y-16/255, U-128/255, V-128/255)
 * nên shader không phải trừ tay.
 *
 * Chọn hệ số theo chiều cao: SD dùng BT.601, HD trở lên dùng BT.709. Đây là
 * quy ước thực tế khi nguồn không khai báo colorspace, đúng với đa số camera IP.
 */
QMatrix4x4 makeColorMatrix(PlayerColorRange range, int height) {
  const bool hd = height >= 720;

  if (range == PLAYER_RANGE_FULL) {
    if (hd) /* BT.709 full */
      return QMatrix4x4(1.0f,  0.000000f,  1.574800f, -0.787400f,
                        1.0f, -0.187324f, -0.468124f,  0.327724f,
                        1.0f,  1.855600f,  0.000000f, -0.927800f,
                        0.0f,  0.0f,       0.0f,       1.0f);
    /* BT.601 full */
    return QMatrix4x4(1.0f,  0.000000f,  1.402000f, -0.701000f,
                      1.0f, -0.344136f, -0.714136f,  0.529136f,
                      1.0f,  1.772000f,  0.000000f, -0.886000f,
                      0.0f,  0.0f,       0.0f,       1.0f);
  }

  if (hd) /* BT.709 limited */
    return QMatrix4x4(1.164383f,  0.000000f,  1.792741f, -0.972945f,
                      1.164383f, -0.213249f, -0.532909f,  0.301983f,
                      1.164383f,  2.112402f,  0.000000f, -1.133402f,
                      0.0f,       0.0f,       0.0f,       1.0f);

  /* BT.601 limited — mặc định phổ biến nhất của camera SD */
  return QMatrix4x4(1.164383f,  0.000000f,  1.596027f, -0.874202f,
                    1.164383f, -0.391762f, -0.812968f,  0.531668f,
                    1.164383f,  2.017232f,  0.000000f, -1.085631f,
                    0.0f,       0.0f,       0.0f,       1.0f);
}

class YuvShader : public QSGMaterialShader {
public:
  explicit YuvShader(PlayerPixFmt fmt) {
    setShaderFileName(VertexStage, QStringLiteral(":/shaders/yuv.vert.qsb"));
    setShaderFileName(FragmentStage,
                      fmt == PLAYER_PIX_NV12
                          ? QStringLiteral(":/shaders/yuv_nv12.frag.qsb")
                          : QStringLiteral(":/shaders/yuv_i420.frag.qsb"));
  }

  bool updateUniformData(RenderState &state, QSGMaterial *newMaterial,
                         QSGMaterial *oldMaterial) override {
    QByteArray *buf = state.uniformData();
    Q_ASSERT(buf->size() >= 132);
    bool changed = false;

    if (state.isMatrixDirty()) {
      const QMatrix4x4 m = state.combinedMatrix();
      std::memcpy(buf->data() + 0, m.constData(), 64);
      changed = true;
    }

    auto *mat = static_cast<YuvMaterial *>(newMaterial);
    if (!oldMaterial || newMaterial != oldMaterial) {
      std::memcpy(buf->data() + 64, mat->colorMatrix().constData(), 64);
      changed = true;
    }

    if (state.isOpacityDirty()) {
      const float opacity = state.opacity();
      std::memcpy(buf->data() + 128, &opacity, 4);
      changed = true;
    }

    return changed;
  }

  void updateSampledImage(RenderState &state, int binding, QSGTexture **texture,
                          QSGMaterial *newMaterial, QSGMaterial *) override {
    auto *mat = static_cast<YuvMaterial *>(newMaterial);
    /* binding 0 là uniform buffer, sampler bắt đầu từ 1. */
    const int idx = binding - 1;
    if (idx < 0 || idx >= mat->planeCount())
      return;

    PlaneTexture *t = mat->plane(idx);
    /* Scene graph KHÔNG tự gọi commitTextureOperations cho texture tự quản —
     * chính material shader phải gọi, ngay tại đây. Đây là mẫu mà mọi node dựng
     * sẵn của Qt đều dùng (xem qsgdefaultspritenode.cpp, qsgrhishadereffectnode.cpp).
     * Thiếu lời gọi này thì texture không bao giờ được upload, shader sample ra
     * toàn 0, và KHÔNG có một cảnh báo nào — biểu hiện duy nhất là khung hình
     * một màu, chính là màu mà ma trận chuyển đổi cho ra từ Y=U=V=0. */
    t->commitTextureOperations(state.rhi(), state.resourceUpdateBatch());
    *texture = t;
  }
};

} // namespace

YuvMaterial::YuvMaterial(PlayerPixFmt fmt) : m_format(fmt) {
  const int n = planeCount();
  for (int i = 0; i < n; ++i)
    m_planes[i] = new PlaneTexture();
  setFlag(Blending, false);
}

YuvMaterial::~YuvMaterial() {
  for (auto *p : m_planes)
    delete p;
}

QSGMaterialType *YuvMaterial::type() const {
  /* Hai type tĩnh riêng biệt: scene graph dùng con trỏ này để quyết định có
   * dùng lại pipeline hay không, nên I420 và NV12 phải khác nhau. */
  static QSGMaterialType i420Type;
  static QSGMaterialType nv12Type;
  return m_format == PLAYER_PIX_NV12 ? &nv12Type : &i420Type;
}

QSGMaterialShader *YuvMaterial::createShader(QSGRendererInterface::RenderMode) const {
  return new YuvShader(m_format);
}

int YuvMaterial::compare(const QSGMaterial *other) const {
  auto *o = static_cast<const YuvMaterial *>(other);
  if (o == this)
    return 0;
  /* Khác đối tượng nghĩa là khác texture — không gộp batch được. */
  return this < o ? -1 : 1;
}

void YuvMaterial::setFrame(const PlayerFrameInfo &info) {
  m_colorMatrix = makeColorMatrix(info.range, info.height);

  const QSize luma(info.width, info.height);
  const QSize chroma((info.width + 1) / 2, (info.height + 1) / 2);

  m_planes[0]->setPlane(info.plane[0], info.linesize[0], luma, QRhiTexture::R8);

  if (m_format == PLAYER_PIX_NV12) {
    m_planes[1]->setPlane(info.plane[1], info.linesize[1], chroma, QRhiTexture::RG8);
  } else {
    m_planes[1]->setPlane(info.plane[1], info.linesize[1], chroma, QRhiTexture::R8);
    m_planes[2]->setPlane(info.plane[2], info.linesize[2], chroma, QRhiTexture::R8);
  }
}
```

- [ ] **Step 6: Cập nhật `plugin/CMakeLists.txt` để bake shader**

```cmake
qt_add_qml_module(playerqml
    URI Player
    VERSION 1.0
    OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml/Player
    SOURCES
        videoitem.h      videoitem.cpp
        planetexture.h   planetexture.cpp
        yuvmaterial.h    yuvmaterial.cpp
)

qt_add_shaders(playerqml "playerqml_shaders"
    PREFIX "/shaders"
    FILES
        shaders/yuv.vert
        shaders/yuv_i420.frag
        shaders/yuv_nv12.frag
)

target_link_libraries(playerqml PRIVATE Qt6::Quick Qt6::Gui Qt6::GuiPrivate player)
```

`player` được link từ đây để `yuvmaterial.h` include được `player.h`.

- [ ] **Step 7: Build và xác nhận shader được bake**

Run: `cmake --build build --config Release --target playerqml`
Expected: build thành công, và trong log có bước chạy `qsb`. Nếu shader sai cú pháp, `qsb` sẽ báo lỗi biên dịch GLSL kèm số dòng — sửa theo đó.

- [ ] **Step 8: Commit**

```bash
git add plugin/
git commit -m "feat(plugin): add YUV->RGB shaders and material"
```

---

## Task 4: `VideoNode` và render một frame tĩnh

Task này chứng minh cả chuỗi texture → shader → màn hình bằng **frame tổng hợp tạo tại chỗ**, chưa cần `Player`. Nếu màu sai ở đây thì lỗi nằm ở shader hoặc stride, không phải ở core hay ở luồng.

**Files:**
- Create: `plugin/videonode.h`, `plugin/videonode.cpp`
- Modify: `plugin/videoitem.h`, `plugin/videoitem.cpp`, `plugin/CMakeLists.txt`, `app/qml/Harness.qml`

- [ ] **Step 1: Viết `plugin/videonode.h`**

```cpp
#pragma once

#include <QSGGeometryNode>

#include "player.h"
#include "yuvmaterial.h"

class VideoNode : public QSGGeometryNode {
public:
  explicit VideoNode(PlayerPixFmt fmt);

  /* Đặt vùng vẽ. keepAspect = true thì thu vào giữa theo tỉ lệ nguồn. */
  void setRect(const QRectF &bounds, const QSize &source, bool keepAspect);

  void setFrame(const PlayerFrameInfo &info);

  PlayerPixFmt format() const { return m_material->format(); }

private:
  QSGGeometry  m_geometry;
  YuvMaterial *m_material;
};
```

- [ ] **Step 2: Viết `plugin/videonode.cpp`**

```cpp
#include "videonode.h"

VideoNode::VideoNode(PlayerPixFmt fmt)
    : m_geometry(QSGGeometry::defaultAttributes_TexturedPoint2D(), 4),
      m_material(new YuvMaterial(fmt)) {
  setGeometry(&m_geometry);
  setMaterial(m_material);
  setFlag(OwnsMaterial, true);
}

void VideoNode::setRect(const QRectF &bounds, const QSize &source, bool keepAspect) {
  QRectF target = bounds;

  if (keepAspect && !source.isEmpty() && !bounds.isEmpty()) {
    const qreal srcAspect = qreal(source.width()) / source.height();
    const qreal dstAspect = bounds.width() / bounds.height();

    if (dstAspect > srcAspect) { /* thừa bề ngang → thu hẹp, căn giữa */
      const qreal w = bounds.height() * srcAspect;
      target.setX(bounds.x() + (bounds.width() - w) / 2);
      target.setWidth(w);
    } else { /* thừa chiều cao */
      const qreal h = bounds.width() / srcAspect;
      target.setY(bounds.y() + (bounds.height() - h) / 2);
      target.setHeight(h);
    }
  }

  QSGGeometry::updateTexturedRectGeometry(&m_geometry, target, QRectF(0, 0, 1, 1));
  markDirty(QSGNode::DirtyGeometry);
}

void VideoNode::setFrame(const PlayerFrameInfo &info) {
  m_material->setFrame(info);
  markDirty(QSGNode::DirtyMaterial);
}
```

- [ ] **Step 3: Thay `videoitem.h` — bỏ stub, thêm frame tổng hợp**

```cpp
#pragma once

#include <QQuickItem>

#include <vector>

class VideoItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT

  Q_PROPERTY(bool testPattern READ testPattern WRITE setTestPattern NOTIFY testPatternChanged)

public:
  explicit VideoItem(QQuickItem *parent = nullptr);

  bool testPattern() const { return m_testPattern; }
  void setTestPattern(bool on);

signals:
  void testPatternChanged();

protected:
  QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;

private:
  void buildTestPattern();

  bool                 m_testPattern = false;
  std::vector<uint8_t> m_y, m_u, m_v; /* frame I420 tổng hợp */
  int                  m_w = 0, m_h = 0;
};
```

- [ ] **Step 4: Thay `videoitem.cpp`**

```cpp
#include "videoitem.h"

#include "videonode.h"

VideoItem::VideoItem(QQuickItem *parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
}

void VideoItem::setTestPattern(bool on) {
  if (m_testPattern == on)
    return;
  m_testPattern = on;
  if (on)
    buildTestPattern();
  emit testPatternChanged();
  update();
}

/*
 * Tám dải màu dọc theo thứ tự SMPTE, dựng thẳng trong không gian YUV.
 * Dùng để kiểm chứng đường texture -> shader mà không cần decoder: nếu ảnh này
 * đúng thì lỗi màu về sau chắc chắn nằm ở phía core, không phải ở shader.
 */
void VideoItem::buildTestPattern() {
  m_w = 640;
  m_h = 360;

  /* Y, U, V (limited range) của 8 dải chuẩn. */
  static const uint8_t bars[8][3] = {
      {235, 128, 128}, /* trắng */
      {210, 16,  146}, /* vàng  */
      {170, 166, 16 }, /* cyan  */
      {145, 54,  34 }, /* lục   */
      {106, 202, 222}, /* tím   */
      {81,  90,  240}, /* đỏ    */
      {41,  240, 110}, /* lam   */
      {16,  128, 128}, /* đen   */
  };

  m_y.assign(size_t(m_w) * m_h, 0);
  const int cw = m_w / 2, ch = m_h / 2;
  m_u.assign(size_t(cw) * ch, 0);
  m_v.assign(size_t(cw) * ch, 0);

  for (int y = 0; y < m_h; ++y)
    for (int x = 0; x < m_w; ++x)
      m_y[size_t(y) * m_w + x] = bars[x * 8 / m_w][0];

  for (int y = 0; y < ch; ++y)
    for (int x = 0; x < cw; ++x) {
      const int bar = (x * 2) * 8 / m_w;
      m_u[size_t(y) * cw + x] = bars[bar][1];
      m_v[size_t(y) * cw + x] = bars[bar][2];
    }
}

QSGNode *VideoItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *) {
  if (!m_testPattern || m_w == 0) {
    delete old;
    return nullptr;
  }

  auto *node = static_cast<VideoNode *>(old);
  if (!node)
    node = new VideoNode(PLAYER_PIX_I420);

  PlayerFrameInfo info{};
  info.width       = m_w;
  info.height      = m_h;
  info.format      = PLAYER_PIX_I420;
  info.range       = PLAYER_RANGE_LIMITED;
  info.plane[0]    = m_y.data();
  info.plane[1]    = m_u.data();
  info.plane[2]    = m_v.data();
  info.linesize[0] = m_w;
  info.linesize[1] = m_w / 2;
  info.linesize[2] = m_w / 2;

  node->setFrame(info);
  node->setRect(boundingRect(), QSize(m_w, m_h), true);
  return node;
}
```

- [ ] **Step 5: Thêm `videonode` vào `plugin/CMakeLists.txt`**

```cmake
        videonode.h      videonode.cpp
```

- [ ] **Step 6: Cập nhật `app/qml/Harness.qml`**

```qml
import QtQuick
import Player 1.0

Rectangle {
    color: "#111"

    VideoItem {
        anchors.fill: parent
        anchors.margins: 24
        testPattern: true
    }
}
```

- [ ] **Step 7: Chạy và so bằng mắt**

```
cmake --build build --config Release --parallel
python app/harness.py
```

Expected: tám dải dọc theo đúng thứ tự **trắng, vàng, cyan, lục, tím, đỏ, lam, đen**, giữ tỉ lệ 16:9 và căn giữa khi cửa sổ đổi kích thước.

So trực tiếp với `bars.ppm` mà `probe_frame` sinh ra ở Plan 1 — cùng thứ tự màu nghĩa là shader và ma trận màu đúng.

**Nếu màu bị nhạt hoặc bệt:** ma trận dải màu sai (limited/full lẫn lộn).
**Nếu ảnh xé chéo:** stride sai — kiểm tra `setDataStride` và bước gói dòng trong `PlaneTexture::setPlane`.
**Nếu đỏ và lam hoán vị:** thứ tự plane U/V bị đảo.

- [ ] **Step 8: Commit**

```bash
git add plugin/ app/
git commit -m "feat(plugin): render a synthetic I420 test pattern end to end"
```

---

## Task 5: `PlayerHandle` — vòng đời bất đồng bộ

**Files:**
- Create: `plugin/playerhandle.h`, `plugin/playerhandle.cpp`
- Modify: `plugin/CMakeLists.txt`

- [ ] **Step 1: Viết `plugin/playerhandle.h`**

```cpp
#pragma once

#include <QMutex>
#include <QObject>
#include <QString>

#include <memory>

#include "player.h"

/*
 * Bọc vòng đời một Player của core.
 *
 * player_open có thể mất tới 5 giây, player_close phải join thread — cả hai đều
 * CHẶN, nên không bao giờ được gọi trên GUI thread. Lớp này đẩy chúng sang một
 * QThreadPool dùng chung.
 *
 * Điểm mấu chốt: shared_ptr<Player> có deleter KHÔNG hủy tại chỗ mà đẩy việc
 * hủy sang pool. Nhờ vậy tham chiếu cuối cùng rơi ở luồng nào cũng không chặn
 * luồng đó — kể cả render thread.
 */
class PlayerHandle : public QObject {
  Q_OBJECT

public:
  explicit PlayerHandle(QObject *parent = nullptr);
  ~PlayerHandle() override;

  /* Mở url mới (rỗng = đóng). Trả về ngay; kết quả báo qua signal. */
  void setUrl(const QString &url);

  /* Lấy con trỏ dùng được trên render thread. Có thể là nullptr. */
  std::shared_ptr<Player> player() const;

  PlayerState state() const { return m_state; }
  QString     errorString() const { return m_error; }

signals:
  void stateChanged();

public slots:
  /* RenderClock gọi mỗi tick để lan trạng thái của core lên QML. */
  void pollState();

private:
  void publish(const std::shared_ptr<Player> &p);
  void setState(PlayerState st, const QString &err);

  mutable QMutex          m_mutex; /* chỉ bảo vệ chính con trỏ */
  std::shared_ptr<Player> m_player;

  QString     m_pendingUrl;
  quint64     m_generation = 0; /* bỏ qua kết quả của lần mở đã cũ */
  PlayerState m_state      = PLAYER_STATE_IDLE;
  QString     m_error;
};
```

- [ ] **Step 2: Viết `plugin/playerhandle.cpp`**

```cpp
#include "playerhandle.h"

#include <QRunnable>
#include <QThreadPool>
#include <QtGlobal>

namespace {

/* Pool riêng cho việc mở/đóng: chúng chặn hàng giây, không được để chúng chiếm
 * chỗ của QThreadPool::globalInstance() vốn dùng cho việc ngắn. */
QThreadPool *ioPool() {
  static QThreadPool pool;
  static bool        init = [] {
    pool.setMaxThreadCount(8);
    pool.setExpiryTimeout(30000);
    return true;
  }();
  Q_UNUSED(init);
  return &pool;
}

} // namespace

PlayerHandle::PlayerHandle(QObject *parent) : QObject(parent) {}

PlayerHandle::~PlayerHandle() {
  /* Chỉ thả tham chiếu. Deleter sẽ đẩy player_close sang pool, nên destructor
   * không chặn — quan trọng khi đóng một lưới 40 camera. */
  QMutexLocker lock(&m_mutex);
  m_player.reset();
}

std::shared_ptr<Player> PlayerHandle::player() const {
  QMutexLocker lock(&m_mutex);
  return m_player; /* copy shared_ptr dưới khoá, rồi dùng ngoài khoá */
}

void PlayerHandle::publish(const std::shared_ptr<Player> &p) {
  QMutexLocker lock(&m_mutex);
  m_player = p;
}

void PlayerHandle::setState(PlayerState st, const QString &err) {
  if (m_state == st && m_error == err)
    return;
  m_state = st;
  m_error = err;
  emit stateChanged();
}

void PlayerHandle::setUrl(const QString &url) {
  const quint64 gen = ++m_generation;

  /* Thả player cũ trước: deleter đẩy player_close sang pool, không chặn ở đây. */
  publish(nullptr);

  if (url.isEmpty()) {
    setState(PLAYER_STATE_IDLE, QString());
    return;
  }

  setState(PLAYER_STATE_OPENING, QString());

  const QByteArray urlUtf8 = url.toUtf8();
  QPointer<PlayerHandle> self(this);

  ioPool()->start([self, urlUtf8, gen] {
    Player *raw = player_create();
    if (!raw)
      return;

    const int rc = player_open(raw, urlUtf8.constData(), "", 0);

    char err[256] = {0};
    player_get_error(raw, err, sizeof(err));
    const PlayerState st = player_get_state(raw);

    /* Deleter đẩy việc hủy sang pool — không bao giờ chặn nơi thả ref cuối. */
    std::shared_ptr<Player> p(raw, [](Player *q) {
      ioPool()->start([q] {
        player_close(q);
        player_destroy(q);
      });
    });

    if (rc < 0)
      p.reset(); /* mở lỗi: bỏ luôn, nhưng vẫn qua deleter để dọn đúng cách */

    QMetaObject::invokeMethod(
        qApp,
        [self, p, gen, st, e = QString::fromUtf8(err)] {
          if (!self || self->m_generation != gen)
            return; /* đã có lần setUrl mới hơn — kết quả này lỗi thời */
          self->publish(p);
          self->setState(st, e);
        },
        Qt::QueuedConnection);
  });
}

void PlayerHandle::pollState() {
  auto p = player();
  if (!p)
    return;

  const PlayerState st = player_get_state(p.get());
  if (st == m_state)
    return;

  char err[256] = {0};
  if (st == PLAYER_STATE_ERROR)
    player_get_error(p.get(), err, sizeof(err));

  setState(st, QString::fromUtf8(err));
}
```

- [ ] **Step 3: Thêm vào `plugin/CMakeLists.txt`** và build

```cmake
        playerhandle.h   playerhandle.cpp
```

Run: `cmake --build build --config Release --target playerqml`
Expected: build sạch. Cần `#include <QPointer>` và `<QCoreApplication>` nếu compiler báo thiếu.

- [ ] **Step 4: Commit**

```bash
git add plugin/
git commit -m "feat(plugin): add async PlayerHandle with non-blocking teardown"
```

---

## Task 6: `RenderClock` — một đồng hồ cho tất cả

**Files:**
- Create: `plugin/renderclock.h`, `plugin/renderclock.cpp`
- Modify: `plugin/CMakeLists.txt`

- [ ] **Step 1: Viết `plugin/renderclock.h`**

```cpp
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QTimer>

class VideoItem;

/*
 * Một QTimer duy nhất cho toàn ứng dụng.
 *
 * 40 camera mà mỗi cái một QTimer là 40 nguồn đánh thức; ở đây chỉ còn một.
 * Chu kỳ timer bằng maxRenderFps LỚN NHẤT trong các item đã đăng ký, còn mỗi
 * item tự bỏ bớt tick để giữ đúng giới hạn riêng của nó — nhờ vậy property
 * per-item vẫn có nghĩa mà vẫn chỉ tồn tại một timer.
 */
class RenderClock : public QObject {
  Q_OBJECT

public:
  static RenderClock *instance();

  void registerItem(VideoItem *item, int maxFps);
  void unregisterItem(VideoItem *item);
  void setMaxFps(VideoItem *item, int maxFps);

private slots:
  void tick();

private:
  RenderClock();
  void retune();

  struct Entry {
    int    maxFps    = 20;
    qint64 lastUpdMs = 0;
  };

  QTimer                    m_timer;
  QElapsedTimer             m_elapsed;
  QHash<VideoItem *, Entry> m_items;
};
```

- [ ] **Step 2: Viết `plugin/renderclock.cpp`**

```cpp
#include "renderclock.h"

#include "videoitem.h"

RenderClock::RenderClock() {
  m_elapsed.start();
  connect(&m_timer, &QTimer::timeout, this, &RenderClock::tick);
}

RenderClock *RenderClock::instance() {
  static RenderClock clock;
  return &clock;
}

void RenderClock::registerItem(VideoItem *item, int maxFps) {
  Entry e;
  e.maxFps = qBound(1, maxFps, 240);
  m_items.insert(item, e);
  retune();
}

void RenderClock::unregisterItem(VideoItem *item) {
  m_items.remove(item);
  retune();
}

void RenderClock::setMaxFps(VideoItem *item, int maxFps) {
  auto it = m_items.find(item);
  if (it == m_items.end())
    return;
  it->maxFps = qBound(1, maxFps, 240);
  retune();
}

void RenderClock::retune() {
  if (m_items.isEmpty()) {
    m_timer.stop();
    return;
  }

  int fastest = 1;
  for (const Entry &e : m_items)
    fastest = qMax(fastest, e.maxFps);

  const int interval = qMax(1, 1000 / fastest);
  if (m_timer.interval() != interval)
    m_timer.setInterval(interval);
  if (!m_timer.isActive())
    m_timer.start();
}

void RenderClock::tick() {
  const qint64 now = m_elapsed.elapsed();

  for (auto it = m_items.begin(); it != m_items.end(); ++it) {
    VideoItem *item = it.key();
    Entry     &e    = it.value();

    const qint64 minGap = 1000 / e.maxFps;
    if (now - e.lastUpdMs < minGap)
      continue;

    if (!item->maybeUpdate(now))
      continue; /* item tự quyết: không hiển thị, hoặc chưa có frame mới */

    e.lastUpdMs = now;
  }
}
```

- [ ] **Step 3: Thêm `maybeUpdate` vào `VideoItem` để task này build được**

`RenderClock::tick` gọi `item->maybeUpdate(now)`, nên `VideoItem` phải có sẵn hàm
đó ngay từ task này — kết thúc mỗi task bằng một build hỏng là cách chắc chắn để
sau này không biết lỗi mới xuất hiện từ đâu. Bản đầy đủ nằm ở Task 7; ở đây chỉ
cần phần khung.

Thêm vào `plugin/videoitem.h`, phần `public`:

```cpp
  /* RenderClock gọi trên GUI thread. Trả true nếu đã yêu cầu vẽ lại.
   * Task 7 thay phần thân bằng kiểm tra seq của player thật. */
  bool maybeUpdate(qint64 nowMs);
```

và vào `plugin/videoitem.cpp`:

```cpp
bool VideoItem::maybeUpdate(qint64) {
  if (!isVisible() || width() <= 0 || height() <= 0)
    return false;
  if (!m_testPattern)
    return false;
  return false; /* frame tĩnh: không cần vẽ lại sau lần đầu */
}
```

Đồng thời đăng ký/huỷ đăng ký với clock trong constructor và destructor:

```cpp
VideoItem::VideoItem(QQuickItem *parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  RenderClock::instance()->registerItem(this, 20);
}

VideoItem::~VideoItem() {
  RenderClock::instance()->unregisterItem(this);
}
```

Khai báo destructor trong header (`~VideoItem() override;`) và `#include "renderclock.h"` trong `.cpp`.

- [ ] **Step 4: Build và xác nhận không hỏng gì**

Run: `cmake --build build --config Release --parallel` rồi `python app/harness.py`
Expected: vẫn hiện tám dải màu như Task 4 — clock chạy nhưng chưa yêu cầu vẽ lại
lần nào, đúng như mong đợi với một frame tĩnh.

- [ ] **Step 5: Commit**

```bash
git add plugin/
git commit -m "feat(plugin): add shared RenderClock"
```

---

## Task 7: Ghép lại — `VideoItem` hoàn chỉnh

**Files:**
- Modify: `plugin/videoitem.h`, `plugin/videoitem.cpp`
- Modify: `app/qml/Harness.qml`, `app/harness.py`

- [ ] **Step 1: Thay `plugin/videoitem.h`**

```cpp
#pragma once

#include <QQuickItem>
#include <QString>

#include <atomic>

#include "playerhandle.h"

class VideoItem : public QQuickItem {
  Q_OBJECT
  QML_ELEMENT

  Q_PROPERTY(QString url READ url WRITE setUrl NOTIFY urlChanged)
  Q_PROPERTY(State state READ state NOTIFY stateChanged)
  Q_PROPERTY(QString errorString READ errorString NOTIFY stateChanged)
  Q_PROPERTY(int sourceWidth READ sourceWidth NOTIFY frameGeometryChanged)
  Q_PROPERTY(int sourceHeight READ sourceHeight NOTIFY frameGeometryChanged)
  Q_PROPERTY(double fps READ fps NOTIFY frameGeometryChanged)
  Q_PROPERTY(FillMode fillMode READ fillMode WRITE setFillMode NOTIFY fillModeChanged)
  Q_PROPERTY(int maxRenderFps READ maxRenderFps WRITE setMaxRenderFps NOTIFY maxRenderFpsChanged)

public:
  enum State { Idle, Opening, Playing, Ended, Error };
  Q_ENUM(State)

  enum FillMode { PreserveAspectFit, Stretch };
  Q_ENUM(FillMode)

  explicit VideoItem(QQuickItem *parent = nullptr);
  ~VideoItem() override;

  QString url() const { return m_url; }
  void    setUrl(const QString &url);

  State   state() const;
  QString errorString() const { return m_handle.errorString(); }

  int    sourceWidth() const { return m_sourceWidth; }
  int    sourceHeight() const { return m_sourceHeight; }
  double fps() const { return m_fps; }

  FillMode fillMode() const { return m_fillMode; }
  void     setFillMode(FillMode m);

  int  maxRenderFps() const { return m_maxRenderFps; }
  void setMaxRenderFps(int fps);

  /* RenderClock gọi trên GUI thread. Trả true nếu đã yêu cầu vẽ lại. */
  bool maybeUpdate(qint64 nowMs);

signals:
  void urlChanged();
  void stateChanged();
  void frameGeometryChanged();
  void fillModeChanged();
  void maxRenderFpsChanged();

protected:
  QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
  void     geometryChange(const QRectF &newGeom, const QRectF &oldGeom) override;
  void     releaseResources() override;

private:
  PlayerHandle m_handle;
  QString      m_url;
  FillMode     m_fillMode     = PreserveAspectFit;
  int          m_maxRenderFps = 20;

  int    m_sourceWidth = 0, m_sourceHeight = 0;
  double m_fps = 0.0;

  /* Render thread ghi, GUI thread đọc → phải nguyên tử. */
  std::atomic<quint64> m_shownSeq{0};
};
```

- [ ] **Step 2: Thay `plugin/videoitem.cpp`**

```cpp
#include "videoitem.h"

#include "renderclock.h"
#include "videonode.h"

VideoItem::VideoItem(QQuickItem *parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);

  connect(&m_handle, &PlayerHandle::stateChanged, this, [this] {
    emit stateChanged();
    auto p = m_handle.player();
    if (p) {
      const int    w = player_get_width(p.get());
      const int    h = player_get_height(p.get());
      const double f = player_get_fps(p.get());
      if (w != m_sourceWidth || h != m_sourceHeight || !qFuzzyCompare(f, m_fps)) {
        m_sourceWidth  = w;
        m_sourceHeight = h;
        m_fps          = f;
        emit frameGeometryChanged();
      }
    }
  });

  RenderClock::instance()->registerItem(this, m_maxRenderFps);
}

VideoItem::~VideoItem() {
  RenderClock::instance()->unregisterItem(this);
}

VideoItem::State VideoItem::state() const {
  switch (m_handle.state()) {
  case PLAYER_STATE_OPENING: return Opening;
  case PLAYER_STATE_PLAYING: return Playing;
  case PLAYER_STATE_ENDED:   return Ended;
  case PLAYER_STATE_ERROR:   return Error;
  default:                   return Idle;
  }
}

void VideoItem::setUrl(const QString &url) {
  if (m_url == url)
    return;
  m_url = url;
  m_shownSeq.store(0);
  m_handle.setUrl(url);
  emit urlChanged();
  update();
}

void VideoItem::setFillMode(FillMode m) {
  if (m_fillMode == m)
    return;
  m_fillMode = m;
  emit fillModeChanged();
  update();
}

void VideoItem::setMaxRenderFps(int fps) {
  fps = qBound(1, fps, 240);
  if (m_maxRenderFps == fps)
    return;
  m_maxRenderFps = fps;
  RenderClock::instance()->setMaxFps(this, fps);
  emit maxRenderFpsChanged();
}

/*
 * Ba điều kiện, theo thứ tự từ rẻ tới đắt: item có đang hiển thị không, có
 * player không, và đã có frame mới hơn cái đang hiện chưa. Item bị che hoặc
 * ngoài viewport không tốn một byte upload nào.
 */
bool VideoItem::maybeUpdate(qint64) {
  m_handle.pollState();

  if (!isVisible() || width() <= 0 || height() <= 0)
    return false;

  auto p = m_handle.player();
  if (!p)
    return false;

  if (player_latest_seq(p.get()) == m_shownSeq.load())
    return false;

  update();
  return true;
}

void VideoItem::geometryChange(const QRectF &newGeom, const QRectF &oldGeom) {
  QQuickItem::geometryChange(newGeom, oldGeom);
  if (newGeom.size() != oldGeom.size())
    update();
}

void VideoItem::releaseResources() {
  /* Scene graph sắp bị hủy. Không tự delete node — đánh dấu để lần vẽ sau
   * dựng lại từ đầu. */
  m_shownSeq.store(0);
  QQuickItem::releaseResources();
}

QSGNode *VideoItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *) {
  auto p = m_handle.player();
  if (!p) {
    delete old;
    return nullptr;
  }

  PlayerFrame *frame = nullptr;
  if (!player_acquire_frame(p.get(), m_shownSeq.load(), &frame)) {
    /* Chưa có frame mới. Giữ nguyên node cũ để không nháy hình. */
    return old;
  }

  PlayerFrameInfo info;
  player_frame_info(frame, &info);

  auto *node = static_cast<VideoNode *>(old);
  if (node && node->format() != info.format) {
    /* Nguồn đổi layout giữa chừng — pipeline khác hẳn, phải dựng lại node. */
    delete node;
    node = nullptr;
  }
  if (!node)
    node = new VideoNode(info.format);

  node->setFrame(info);
  node->setRect(boundingRect(), QSize(info.width, info.height),
                m_fillMode == PreserveAspectFit);

  m_shownSeq.store(info.seq);

  /* Thả ngay trong cùng lời gọi — không giữ AVFrame qua nhiều frame render. */
  player_frame_release(frame);
  return node;
}
```

- [ ] **Step 3: Cập nhật `app/qml/Harness.qml`**

```qml
import QtQuick
import Player 1.0

Rectangle {
    id: root
    color: "#111"

    property string source: ""

    VideoItem {
        id: video
        anchors.fill: parent
        anchors.margins: 12
        url: root.source
    }

    Text {
        anchors { left: parent.left; top: parent.top; margins: 20 }
        color: "#ddd"
        font.pixelSize: 14
        text: {
            switch (video.state) {
            case VideoItem.Opening: return "Connecting…"
            case VideoItem.Playing: return video.sourceWidth + "x" + video.sourceHeight
                                           + " @ " + video.fps.toFixed(1) + " fps"
            case VideoItem.Ended:   return "Stream ended"
            case VideoItem.Error:   return "Error: " + video.errorString
            default:                return "Idle"
            }
        }
    }
}
```

- [ ] **Step 4: Cho `app/harness.py` nhận URL từ dòng lệnh**

Thay phần `setSource` bằng:

```python
    view.setSource(QUrl.fromLocalFile(str(QML_FILE)))

    if view.status() == QQuickWidget.Status.Error:
        for err in view.errors():
            print(f"QML error: {err.toString()}", file=sys.stderr)
        return 1

    if len(sys.argv) > 1:
        view.rootObject().setProperty("source", sys.argv[1])
```

- [ ] **Step 5: Chạy với file cục bộ**

```
cmake --build build --config Release --parallel
python app/harness.py <đường-dẫn>/bars.mp4
```

Expected: video thanh màu chạy, overlay hiện `640x360 @ 25.0 fps`, đúng màu như `bars.ppm` của Plan 1.

- [ ] **Step 6: Chạy với RTSP thật**

```
python app/harness.py "rtsp://<camera>/..."
```

Expected: `Connecting…` rồi chuyển sang kích thước và fps thật. **Cửa sổ không được đơ trong lúc mở** — đó chính là điều `PlayerHandle` sinh ra để bảo đảm. Thử cả một URL chết: phải hiện `Error: ...` sau khoảng 5 giây, và cửa sổ vẫn kéo thả được suốt thời gian đó.

- [ ] **Step 7: Commit**

```bash
git add plugin/ app/
git commit -m "feat(plugin): wire VideoItem to the core player"
```

---

## Task 8: Đo mật độ và dọn dẹp

- [ ] **Step 1: Thêm chế độ lưới vào harness**

Tạo `app/qml/Grid.qml` — bản tối giản, chỉ để đo mật độ; lưới đầy đủ có kéo thả
nằm ở Plan 3:

```qml
import QtQuick
import Player 1.0

Rectangle {
    id: root
    color: "#111"

    property var urls: []

    readonly property int cols: Math.max(1, Math.ceil(Math.sqrt(urls.length)))
    readonly property int rows: Math.max(1, Math.ceil(urls.length / cols))

    Repeater {
        model: root.urls

        Rectangle {
            color: "#000"
            border { width: 1; color: "#333" }

            width:  root.width  / root.cols
            height: root.height / root.rows
            x: (index % root.cols) * width
            y: Math.floor(index / root.cols) * height

            VideoItem {
                id: video
                anchors.fill: parent
                anchors.margins: 1
                url: modelData
            }

            Text {
                anchors { left: parent.left; top: parent.top; margins: 4 }
                color: "#bbb"
                font.pixelSize: 11
                text: "#" + (index + 1) + "  " +
                      (video.state === VideoItem.Playing
                           ? video.sourceWidth + "x" + video.sourceHeight
                           : video.state === VideoItem.Error ? "NO SIGNAL" : "…")
            }
        }
    }
}
```

Thay phần cuối `main()` trong `app/harness.py`:

```python
    urls = sys.argv[1:]

    qml_file = (Path(__file__).resolve().parent / "qml" /
                ("Grid.qml" if len(urls) > 1 else "Harness.qml"))
    view.setSource(QUrl.fromLocalFile(str(qml_file)))

    if view.status() == QQuickWidget.Status.Error:
        for err in view.errors():
            print(f"QML error: {err.toString()}", file=sys.stderr)
        return 1

    if len(urls) > 1:
        view.rootObject().setProperty("urls", urls)
    elif urls:
        view.rootObject().setProperty("source", urls[0])
```

- [ ] **Step 2: Đo với 4, 9, 16 camera cùng lúc**

```powershell
python app/harness.py <url1> <url2> ... <url16>
```

Trong lúc chạy, ghi lại từ Task Manager và từ log của core (core đã in tình trạng
queue mỗi giây):

| Số camera | CPU % | RAM (MB) | Packet tồn trong queue | Nhận xét |
|---|---|---|---|---|
| 4 | | | | |
| 9 | | | | |
| 16 | | | | |

Điều cần trả lời: **queue có bị dồn không?** Nếu `in` xấp xỉ `out` và số packet
tồn gần 0 thì decode đang theo kịp. Nếu queue chạm trần 64 và `in` tụt xuống thì
CPU decode đã bão hoà — đúng như spec dự đoán, và là lúc phải chuyển sang
substream của camera.

Ghi kết quả vào cuối file spec, mục "Số đo thực tế". Số đo thật đáng giá hơn dự
đoán, kể cả khi nó bác bỏ dự đoán.

- [ ] **Step 3: Cập nhật `README.md`**

Chèn sau mục "Kiểm chứng nhanh, không cần Qt":

```markdown
## Plugin QML và harness

Cần thêm Qt 6.7.3 msvc2022_64 lúc cấu hình:

```powershell
cmake -G "Visual Studio 17 2022" -A x64 -S . -B build `
      -DFFMPEG_ROOT=C:/ffmpeg `
      -DCMAKE_PREFIX_PATH=C:/Qt/6.7.3/msvc2022_64
cmake --build build --config Release --parallel
```

Chạy:

```powershell
python app/harness.py <file-hoặc-rtsp-url>        # một camera
python app/harness.py <url1> <url2> <url3> ...    # lưới
```

**Tuyệt đối không thêm `C:\Qt\6.7.3\msvc2022_64\bin` vào `PATH` khi chạy Python.**
Tiến trình phải dùng đúng bộ Qt DLL mà PySide6 mang theo; hai bộ `Qt6Core.dll`
trong cùng một tiến trình sẽ crash dù trùng version. Chỉ build là cần Qt SDK.

Nếu chỉ muốn core mà không cần Qt: `-DBUILD_QML_PLUGIN=OFF`.
```

- [ ] **Step 4: Commit**

```bash
git add -A
git commit -m "feat(app): multi-camera harness, document density measurements"
```

---

## Hoàn thành Plan 2 khi

- [ ] `cmake --build` sạch, không warning từ file của project
- [ ] `python app/harness.py <file.mp4>` hiện video đúng màu, đúng tỉ lệ
- [ ] URL chết → `Error` sau ~5s, GUI không đơ một khoảnh khắc nào
- [ ] Đóng cửa sổ khi đang phát không crash và không treo
- [ ] Chỉ có **một** `QTimer` trong toàn app dù mở bao nhiêu camera
- [ ] `plugin/planetexture.cpp` là file duy nhất include `<rhi/qrhi.h>`:
      `git grep -l "rhi/qrhi.h" plugin/` chỉ ra một dòng

Sau đó chuyển sang **Plan 3 — app PySide6 với TreeView và kéo thả**.

## Rủi ro đã biết

**ABI PySide6.** Toàn bộ plan đứng trên giả định plugin build bằng Qt SDK 6.7.3 nạp được vào tiến trình PySide6 6.7.3. Task 1 kiểm chứng điều này trước khi viết bất cứ thứ gì khác. Nếu hỏng, phương án dự phòng là build plugin bằng chính Qt mà PySide6 mang theo (`PySide6/include`) — nhưng wheel không kèm header private, nên khi đó phải bỏ QRhi và chuyển sang `createTextureFromImage`, trả giá bằng băng thông gấp 4.

**`qt_add_shaders` và tài nguyên.** Shader `.qsb` được nhúng qua hệ tài nguyên Qt với prefix `/shaders`. Nếu `setShaderFileName` không tìm thấy file, scene graph báo lỗi lúc chạy chứ không phải lúc build. Task 3 build được không có nghĩa là shader nạp được — Task 4 mới là phép thử thật.

**Chưa có test tự động cho tầng render.** Không như core, phần này kiểm chứng bằng ảnh chụp. Đó là lý do Task 4 dựng frame tổng hợp trước khi đụng tới `Player`: khi hình sai, cần biết ngay lỗi ở shader hay ở core.

## Năm cái bẫy đã trả giá để biết

Cả bốn đều có chung một tính chất: **build sạch, không cảnh báo, chỉ sai lúc chạy** — và ba trong số đó không hề in ra thông báo nào hữu ích.

1. **Qt nuốt log của chính nó.** Trên Windows, khi không nhận ra console, Qt đẩy mọi thông điệp sang `OutputDebugString`; chạy từ terminal là mất sạch. Phải cài `qInstallMessageHandler` in qua stderr của Python — nếu không thì chẩn đoán trong bóng tối. Đây là điều kiện tiên quyết cho ba mục dưới.
2. **`qt_add_shaders` ghép PREFIX vào đường dẫn *tương đối* của file**, nên `PREFIX "/shaders"` cho ra `:/shaders/shaders/…`. Shader không nạp được thì **segfault** ngay lần render đầu, không một dòng lỗi.
3. **Thiếu `BATCHABLE`.** Scene graph cần biến thể vertex shader do `qsb` viết lại. Không có nó, Qt báo *"No HLSL code found"* trong khi `qsb -d` liệt kê rõ ràng là có — vì nó tra khoá theo `variant`, không phải theo `source`. Chỉ vertex stage hỏng.
4. **Material shader phải tự gọi `commitTextureOperations`.** Renderer không làm hộ. Thiếu nó, texture không bao giờ được upload và shader sample ra toàn 0 — không cảnh báo, không crash, chỉ là một khung hình một màu. Muốn đoán ra thì phải nhận ra màu đó chính là kết quả của ma trận chuyển đổi áp lên Y=U=V=0.

5. **Dưới Python, Qt không thể tự tìm phụ thuộc bắc cầu của plugin.** Hai cơ chế đá nhau: từ Python 3.8 trình thông dịch gọi `SetDefaultDllDirectories`, loại `PATH` khỏi thứ tự tìm DLL của **toàn tiến trình**; còn Qt nạp plugin bằng `LOAD_WITH_ALTERED_SEARCH_PATH`, cơ chế lại không tra danh sách của `os.add_dll_directory`. Kết quả là **không đường nào dùng được**: đặt PATH vô ích, `add_dll_directory` vô ích, và đặt mọi DLL cạnh plugin cũng vẫn hỏng. Thông báo duy nhất là *"The specified module could not be found"*, không nói thiếu gì.

   Cách gỡ: **nạp sẵn plugin bằng `ctypes.WinDLL` trước khi QML engine chạm tới** (`ctypes` dùng `LOAD_LIBRARY_SEARCH_DEFAULT_DIRS` nên tôn trọng `add_dll_directory`). Sau đó Qt chỉ việc dùng lại module đã có trong tiến trình, vì Windows phân giải theo tên. Ba dòng trong `harness.py`.

   Cách chẩn đoán khi gặp lại: `ctypes.WinDLL(<dll>)` để lấy mã lỗi Windows thật (126 = thiếu file, **127 = thiếu symbol** — hai chuyện hoàn toàn khác nhau mà Qt gộp thành một câu), và `objdump -p` để đối chiếu import với export.

Bài học chung: khi tầng render im lặng cho ra sai, **hãy tính xem màu sai đó tương ứng với dữ liệu vào nào**. Nó chỉ thẳng vào mắt xích hỏng nhanh hơn mọi phỏng đoán.
