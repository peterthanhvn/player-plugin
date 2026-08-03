# Multi-Camera Demo — PySide6 + QQuickWidget + QML + VideoItem (C++) — Design

**Date:** 2026-07-31
**Status:** Approved (design); pending implementation plan

## Goal

Dựng demo xem nhiều camera cùng lúc trên nền core player sẵn có, với lưới camera
viết bằng QML và một QQuickItem C++ (`VideoItem`) render thẳng AVFrame lên GPU.
Cửa sổ chính vẫn là QWidget; danh sách camera nằm ở TreeView bên trái, kéo thả
sang lưới bên phải.

## Decisions (chốt qua brainstorming)

| Vấn đề | Lựa chọn |
|---|---|
| Đường dữ liệu frame | AVFrame (YUV) zero-copy tới GPU; **bỏ hẳn** đường RGB24 + `sws_scale` xuất RGB |
| Vòng đời Player | Plugin C++ sở hữu; QML chỉ khai báo `url` |
| Decode | Software decode. Hardware decode ngoài phạm vi |
| Toolchain | Port core từ pthread sang Win32 threads, build **toàn bộ bằng MSVC**, một CMake |
| Tầng render | QRhi + texture R8 cho từng plane, shader `.qsb` convert YUV→RGB trên GPU |
| Mô hình lưới | Lưới tự co giãn theo số camera (`ceil(sqrt(N))`) |
| Tính năng UI | TreeView danh sách camera, kéo thả đơn/đa, nút đóng trên cell, click phóng to/thu nhỏ |
| Demo cũ | Xoá `example/demo_simple_player.py` và `example/demo_multi_player.py` |

### Ràng buộc môi trường (đã kiểm chứng trên máy hiện tại)

- PySide6 **6.7.3** — Qt trong wheel build bằng MSVC. Plugin C++ nạp vào process
  này **bắt buộc** phải là MSVC ABI.
- Qt SDK **6.7.3 msvc2022_64** có sẵn, kèm `qsb.exe` và `Qt6ShaderTools`.
- MSVC 2022 Community có sẵn.
- FFmpeg tại `C:/ffmpeg` có cả `.lib` (MSVC) lẫn `.dll.a` (MinGW) → core build được bằng MSVC.
- `player.c` hiện dùng `pthread` nên chỉ build được bằng MinGW → phải port.

### Giới hạn đã biết, chấp nhận có ý thức

Với software decode, thứ chặn mật độ camera là **CPU decode**, không phải băng
thông upload GPU. Bỏ `sws_scale` tiết kiệm khoảng 30–40% CPU mỗi luồng nhưng
không gỡ được chi phí decode. Để chạy rất nhiều camera trong thực tế, dùng
**substream** của camera (ví dụ `subtype=1`, 704x576) cho lưới. Kiến trúc này
hỗ trợ tốt vì mọi tầng đều bám theo độ phân giải nguồn, không ép cỡ cố định.

## Architecture

```
┌─ app/ (Python, PySide6) ────────────────────────────────────────┐
│  QMainWindow (QWidget)                                           │
│    ├── QTreeWidget: danh sách camera (từ cameras.json)           │
│    └── QQuickWidget ──► Grid.qml                                 │
│  Python chỉ: nạp danh sách, khởi tạo drag, nhận drop, nghe signal│
│  KHÔNG còn ctypes.                                               │
└───────────────────────┬──────────────────────────────────────────┘
                        │ QML property/signal (QMetaObject)
┌─ plugin/ (C++, MSVC) ─┴──────────────────────────────────────────┐
│  QML module "Player" 1.0                                          │
│    VideoItem : QQuickItem                                         │
│      property url, state, sourceWidth/Height, fps,                │
│               fillMode, maxRenderFps                              │
│      ├── PlayerHandle  — bọc vòng đời Player, open/close async    │
│      └── VideoNode     — QSGGeometryNode + YuvMaterial (.qsb)     │
│           └── PlaneTexture — QSGTexture + QRhiTexture R8           │
│    RenderClock — một QTimer dùng chung cho mọi VideoItem          │
└───────────────────────┬──────────────────────────────────────────┘
                        │ C ABI thuần (player.h) — không lộ FFmpeg
┌─ core/ (C, MSVC) ─────┴──────────────────────────────────────────┐
│  player.c: read thread → packet queue → decode thread             │
│            → latest-frame slot (AVFrame, ref-counted)             │
└──────────────────────────────────────────────────────────────────┘
```

Ranh giới giữa core và plugin là **C ABI thuần**: `player.h` không include bất kỳ
header FFmpeg nào và không lộ kiểu FFmpeg nào ra ngoài. Plugin C++ không cần
FFmpeg header cũng không link FFmpeg.

## Component 1 — `core/player.h` (API mới)

Các API bị **xoá**: `player_frame_callback`, `player_set_frame_callback`,
`player_get_frame`, `player_get_frame_size`, `player_set_display_size`,
`player_get_src_width`, `player_get_src_height`, `player_is_running`.

`player_is_running` bị thay bằng `player_get_state` để chỉ còn **một** nguồn sự
thật về trạng thái. Cờ `running` hiện tại không phân biệt được "đang phát" với
"stream đã đứt": read thread thoát khi EOF hoặc lỗi mạng nhưng `running` vẫn là 1,
nên tầng trên không có cách nào biết stream đã chết.

Các API **giữ nguyên**: `player_create`, `player_destroy`, `player_open`,
`player_close`, `player_get_fps`. `player_get_width` / `player_get_height` giữ lại
và nay mang nghĩa **kích thước nguồn** (vì core không còn scale).

API **mới**:

```c
typedef enum { PLAYER_PIX_NONE = 0, PLAYER_PIX_I420, PLAYER_PIX_NV12 } PlayerPixFmt;
typedef enum { PLAYER_RANGE_LIMITED = 0, PLAYER_RANGE_FULL } PlayerColorRange;

typedef enum {
  PLAYER_STATE_IDLE = 0,   /* chưa mở, hoặc đã đóng */
  PLAYER_STATE_OPENING,    /* player_open đang chạy */
  PLAYER_STATE_PLAYING,    /* read/decode thread đang chạy */
  PLAYER_STATE_ENDED,      /* read thread thoát do EOF */
  PLAYER_STATE_ERROR       /* mở thất bại, hoặc read/decode lỗi */
} PlayerState;

typedef struct PlayerFrame PlayerFrame;   /* opaque, đếm tham chiếu */

typedef struct {
  int width, height;
  PlayerPixFmt      format;
  PlayerColorRange  range;      /* dải màu thật của nguồn (xem quy tắc 3) */
  const uint8_t    *plane[3];
  int               linesize[3];
  uint64_t          seq;        /* số thứ tự frame, tăng dần */
} PlayerFrameInfo;

/* Lấy frame mới nhất nếu nó mới hơn last_seq.
 * Trả 1 = có frame mới (đã giữ ref, người gọi phải release),
 *      0 = chưa có gì mới (*out = NULL). */
PLAYER_API int      player_acquire_frame(Player *p, uint64_t last_seq, PlayerFrame **out);
PLAYER_API void     player_frame_info(const PlayerFrame *f, PlayerFrameInfo *info);
PLAYER_API void     player_frame_release(PlayerFrame *f);

/* Đọc atomic, rất rẻ — dùng để biết có cần acquire hay không. */
PLAYER_API uint64_t player_latest_seq(Player *p);

/* Trạng thái hiện tại. Đọc atomic, an toàn từ mọi luồng. */
PLAYER_API PlayerState  player_get_state(Player *p);

/* Chép mô tả lỗi (khi state == ERROR) vào buf, trả độ dài đã chép, 0 nếu không
 * có lỗi. Chép dưới khoá nên an toàn gọi song song với luồng đang ghi lỗi. */
PLAYER_API size_t       player_get_error(Player *p, char *buf, size_t bufsize);
```

`player_get_error` **chép ra buffer của người gọi** thay vì trả `const char*` vào
bộ đệm nội bộ. Lý do: luồng decode ghi bộ đệm lỗi bằng `snprintf` trong khi GUI
thread đọc nó ở nhịp 20Hz — trả con trỏ thô là data race, và không có cách nào
sửa bằng tài liệu. Kéo theo `player.h` include thêm `<stddef.h>` cho `size_t`.

Read thread đặt `ENDED` khi `av_read_frame` trả `AVERROR_EOF`, đặt `ERROR` kèm
`av_strerror` khi trả lỗi khác, trước khi thoát. Nhờ vậy tầng trên phân biệt được
"hết file" với "rớt mạng" mà không phải đoán.

### Bốn quy tắc của core

1. **`PlayerFrame` sống độc lập với `Player`.** Là object riêng trên heap giữ
   `AVFrame*` + refcount atomic, **không trỏ ngược về `Player`**. Nhờ vậy render
   thread có thể đang cầm một frame trong khi worker thread gọi `player_close` /
   `player_destroy`. Đây là điều kiện bắt buộc để async close an toàn.
2. **Chỉ giữ frame mới nhất, không xếp hàng frame.** Decode thread ghi frame vừa
   decode vào một slot duy nhất (release ref cũ, giữ ref mới, `seq++` atomic).
   Render chậm thì frame cũ bị bỏ tự nhiên, không đọng bộ nhớ. Packet queue giữa
   read thread và decode thread vẫn giữ nguyên như hiện tại.
3. **Chuẩn hoá format tại core, GPU chỉ thấy hai layout.** `YUV420P`/`YUVJ420P`
   → `PLAYER_PIX_I420` (không copy, chỉ trỏ planes). `NV12` → `PLAYER_PIX_NV12`.
   Mọi format khác (YUV422P/444P, 10-bit…) → `sws_scale` sang I420 một lần trong
   decode thread.

   **Dải màu lấy từ `AVFrame.color_range`, không chỉ từ tên format.** Ban đầu
   thiết kế này ghi "`YUVJ*` là FULL, còn lại LIMITED" — đo đạc thực tế trên
   FFmpeg 6.1 cho thấy điều đó sai: H.264/HEVC 8-bit full-range đúng là ra
   `yuvj420p`, nhưng **HEVC Main10 full-range ra `yuv420p10le` + `color_range=pc`**,
   không có format YUVJ tương ứng để nhận ra. Vì vậy `pix_fmt_map` nhận thêm
   `frame->color_range` và coi là FULL khi `AVCOL_RANGE_JPEG` **hoặc** format
   thuộc họ YUVJ. `AVCOL_RANGE_UNSPECIFIED` → LIMITED.

   Kèm theo đó, nhánh convert phải gọi `sws_setColorspaceDetails` với `srcRange`
   đúng: swscale chỉ tự suy dải màu từ **tên** format, nên nguồn full-range mang
   tên thường sẽ đi qua mà không đổi thang giá trị mẫu — frame ra vẫn 0-255 trong
   khi bị gán nhãn LIMITED, làm bệt bóng tối và cháy vùng sáng.
4. **Core không scale theo kích thước hiển thị.** GPU scale khi vẽ. Thêm
   `sws_scale` chỉ làm nặng CPU — đúng thứ đang là nút thắt.

`player_open` và `player_close` **vẫn chặn** (open có thể mất tới 5s do
`stimeout`; close phải join thread). Core giữ nguyên tính chất đó; đẩy sang
thread nền là trách nhiệm của tầng plugin.

### Port threading sang MSVC

Ánh xạ 1-1, gói trong khoảng 30 dòng ở đầu `player.c`:

| pthread | Win32 |
|---|---|
| `pthread_mutex_t` | `SRWLOCK` (`AcquireSRWLockExclusive` / `ReleaseSRWLockExclusive`) |
| `pthread_cond_t` | `CONDITION_VARIABLE` (`SleepConditionVariableSRW`, `WakeConditionVariable`, `WakeAllConditionVariable`) |
| `pthread_create` / `pthread_join` | `_beginthreadex` / `WaitForSingleObject` + `CloseHandle` |

`SRWLOCK` và `CONDITION_VARIABLE` không cần init/destroy tường minh ngoài việc
gán giá trị khởi tạo, nên `pq_destroy` gọn lại tương ứng.

## Component 2 — `plugin/` (QML module "Player" 1.0)

### Đăng ký & nạp

`qt_add_qml_module` sinh plugin + `qmldir` vào `build/qml/Player/`. Python gọi
`view.engine().addImportPath(".../build/qml")` trước `setSource()`; QML viết
`import Player 1.0`. Không cần shiboken binding — Python tương tác với VideoItem
qua property/signal của hệ meta-object.

### Ba luồng, ba trách nhiệm

| Luồng | Trách nhiệm |
|---|---|
| GUI | đọc/ghi property QML, phát signal đổi trạng thái, quyết định khi nào gọi `update()` |
| Worker pool (`QThreadPool`, `maxThreadCount = 8`) | `player_open` / `player_close` / `player_destroy` — mọi lời gọi chặn |
| QSG render | `updatePaintNode`: lấy frame, upload texture, dựng node |

### Vòng đời an toàn

`PlayerHandle` giữ `std::shared_ptr<Player>`, bảo vệ bằng `QMutex` (mutex chỉ bảo
vệ chính con trỏ, không bao lấy lời gọi nào vào core):

```cpp
std::shared_ptr<Player> p(raw, [pool](Player *q) {
    pool->start([q] { player_close(q); player_destroy(q); });   // KHÔNG chặn tại chỗ
});
```

Render thread copy `shared_ptr` ra dưới mutex rồi **thả mutex trước khi** gọi
`player_acquire_frame`. Khi đổi url hoặc đóng cell, GUI thread chỉ `reset()`; ref
cuối cùng rơi ở luồng nào cũng không chặn luồng đó, vì deleter đẩy `player_close`
(có thể mất vài giây do network timeout) sang worker pool. Cộng với quy tắc 1 của
core, frame mà render thread đang cầm vẫn hợp lệ kể cả khi `Player` đã bị destroy.

Đổi `url`: reset handle cũ → enqueue task mở url mới → khi xong, publish
`shared_ptr` mới về GUI thread bằng queued invoke và phát signal đổi `state`.

### Nhịp render

`RenderClock` là singleton chạy đúng **một** `QTimer` cho toàn bộ ứng dụng. Chu kỳ
timer bằng `max(maxRenderFps của các item đã đăng ký)` — tính lại mỗi khi có item
đăng ký, huỷ đăng ký, hoặc đổi `maxRenderFps`. Mỗi `VideoItem` tự bỏ bớt tick để
tôn trọng `maxRenderFps` của riêng nó, dựa trên mốc thời gian lần update gần nhất.
Nhờ vậy property per-item vẫn có nghĩa mà vẫn chỉ tồn tại một timer.

Mỗi tick, clock duyệt các item đã đăng ký; item nào thoả **cả ba** điều kiện mới
gọi `update()`:

1. đã qua `1000 / maxRenderFps` ms kể từ lần update trước,
2. `player_latest_seq() != m_seq` (seq đang hiển thị),
3. `isVisible()` là true.

`m_seq` được render thread ghi và GUI thread đọc nên phải là `std::atomic<uint64_t>`.

40 camera vẫn chỉ một timer; item bị che hoặc ngoài viewport không tốn upload nào.
Nhịp decode và nhịp render tách rời hoàn toàn.

Cùng tick này, clock cũng đọc `player_get_state()` của từng item (atomic, rẻ) và
phát signal khi khác giá trị đang giữ. Nhờ vậy trạng thái lan lên QML mà core
không cần callback ngược, và không cần thêm timer nào khác.

### Đường frame trong `updatePaintNode` (render thread)

```
player_latest_seq() > m_seq ?
   └─ player_acquire_frame() → player_frame_info() → upload planes → player_frame_release()
```

Ref được thả ngay trong cùng lời gọi — không giữ AVFrame qua nhiều frame render.

### Tầng texture — `PlaneTexture : QSGTexture`

Override `rhiTexture()` và `commitTextureOperations(QRhi*, QRhiResourceUpdateBatch*)`
— hook chính thức của Qt 6 cho texture tự quản; scene graph tự cung cấp `QRhi` và
batch đúng thời điểm, ta không phải tự lấy `QRhi` từ window.

- Mỗi plane một `QRhiTexture` định dạng **R8**, **tái sử dụng qua các frame**,
  chỉ tạo lại khi đổi kích thước hoặc format.
- Upload dùng `QRhiTextureSubresourceUploadDescription::setDataStride(linesize)`.
  Bắt buộc: `linesize` của AVFrame gần như luôn lớn hơn `width` do align 32/64
  byte; bỏ qua chỗ này thì hình bị xé chéo.
- I420 dùng 3 texture (Y đủ cỡ, U và V nửa cỡ mỗi chiều). NV12 dùng 2 texture
  (Y định dạng R8, UV định dạng RG8 nửa cỡ).

Đây là **chỗ duy nhất trong toàn bộ codebase đụng tới QRhi**. Nếu sau này cần
đổi sang đường khác (ví dụ `createTextureFromImage`), chỉ thay ruột file này.

### Material

`YuvMaterial` chọn một trong hai shader `.qsb` (`yuv_i420.frag.qsb`,
`yuv_nv12.frag.qsb`) được bake sẵn bằng `qt_add_shaders`. Ma trận chuyển màu
truyền qua uniform buffer, chọn theo `range` (limited/full) và độ cao frame
(BT.601 khi `height < 720`, BT.709 khi `height >= 720`).

### Property công khai của `VideoItem`

| Property | Kiểu | Ý nghĩa |
|---|---|---|
| `url` | string | set là mở, set rỗng là đóng — đều async |
| `state` | enum | `Idle` / `Opening` / `Playing` / `Ended` / `Error`, ánh xạ 1-1 từ `PlayerState`. Khi task mở còn nằm trong hàng đợi pool (chưa có `Player`) thì là `Opening` |
| `errorString` | string | mô tả lỗi khi `state == Error` |
| `sourceWidth`, `sourceHeight` | int | kích thước nguồn, để overlay |
| `fps` | double | fps khai báo trong metadata stream |
| `fillMode` | enum | `PreserveAspectFit` (mặc định) hoặc `Stretch` |
| `maxRenderFps` | int | trần nhịp render, mặc định 20 |

Đổi `state` phát signal → QML tự đổi overlay mà Python không phải làm gì.

Khi Qt hủy scene graph (`releaseResources`, đổi window): bỏ tham chiếu node, để
QSG tự hủy `PlaneTexture`. Không `delete` texture từ GUI thread.

## Component 3 — `app/` (Python)

### Bố cục file

```
core/     player.c, player.h
plugin/   videoitem.{h,cpp}, playerhandle.{h,cpp}, videonode.{h,cpp},
          planetexture.{h,cpp}, renderclock.{h,cpp}
          shaders/yuv.vert, shaders/yuv_i420.frag, shaders/yuv_nv12.frag
app/      main.py, camera_tree.py, cameras.json
          qml/Grid.qml, qml/CameraCell.qml
tests/    test_queue.c
tools/    probe_frame.c
```

### Cửa sổ chính

`QMainWindow` chứa `QSplitter`:

- **Trái:** `QTreeWidget` gom camera theo nhóm, đọc từ `cameras.json` — mảng các
  object `{ "name": "...", "group": "...", "url": "rtsp://..." }`, thay cho list
  `URLS` hardcode trong demo cũ.
- **Phải:** `QQuickWidget` nạp `Grid.qml`, `resizeMode = SizeRootObjectToView`.

### Kéo thả

TreeWidget bật `ExtendedSelection` + `dragEnabled`, sinh mime
`application/x-camera-list` chứa JSON của các camera đang chọn.

Phía nhận: **xử lý drop trong Python** bằng subclass `QQuickWidget`
(`dragEnterEvent` / `dragLeaveEvent` / `dropEvent`), rồi gọi
`QMetaObject.invokeMethod(root, "addCameras", ...)`. Lý do không dùng `DropArea`
của QML: việc QQuickWidget forward drag event vào scene không ổn định qua các
bản Qt, còn cách này khoảng 20 dòng và chắc chắn chạy. Hiệu ứng highlight khi kéo
vào vẫn làm được bằng cách set một property trên root item lúc `dragEnter` /
`dragLeave`.

Thả nhiều camera cùng lúc → `addCameras` nối lần lượt vào cuối model.

### Lưới QML

Một `ListModel` giữ `{name, url}`; `Repeater` sinh `CameraCell`, mỗi cell tự tính
vị trí từ `index`:

```qml
// thuộc tính của grid, cùng bind theo model.count
cols  = Math.max(1, Math.ceil(Math.sqrt(model.count)))
rows  = Math.max(1, Math.ceil(model.count / cols))
cellW = grid.width  / cols
cellH = grid.height / rows

// mỗi CameraCell
x = (index % cols) * cellW
y = Math.floor(index / cols) * cellH
width = cellW;  height = cellH
Behavior on x/y/width/height { NumberAnimation { duration: 150 } }
```

`Math.max(1, ...)` là bắt buộc: `model.count == 0` sẽ cho `cols = 0` và mọi phép
chia thành `Infinity`.

Thêm hoặc xoá camera → `cols` đổi → mọi cell trượt mượt về vị trí mới.

Cho phép thả **trùng** camera: kéo cùng một camera vào lưới nhiều lần thì mỗi cell
là một `Player` độc lập, mở kết nối riêng. Không khử trùng lặp — đây là hành vi
hữu ích khi muốn xem một camera vừa ở ô nhỏ vừa ở ô phóng to.

**`CameraCell`** = `VideoItem` + overlay:

- Tên camera và trạng thái, bind thẳng vào `videoItem.state` / `errorString`.
- Nút `✕` góc phải: xoá khỏi model → delegate bị hủy → `VideoItem` reset url →
  `player_close` chạy trên pool, GUI không khựng.
- `MouseArea` click để phóng to: set `grid.zoomedIndex`; cell đó nhận
  `x: 0, y: 0, width: grid.width, height: grid.height, z: 1`, các cell khác giữ
  binding cũ. Click lần nữa trả `zoomedIndex = -1`.
- Model rỗng → hiện gợi ý "Kéo camera từ danh sách vào đây".

## Build

Một `CMakeLists.txt`, một compiler:

```cmake
find_package(Qt6 6.7.3 EXACT COMPONENTS Quick Gui GuiPrivate ShaderTools)

add_library(player SHARED core/player.c)          # C ABI thuần, link FFmpeg
target_link_libraries(player PRIVATE avcodec avformat avutil swscale)

qt_add_qml_module(playerqml
    URI Player  VERSION 1.0
    OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml/Player
    SOURCES videoitem.cpp playerhandle.cpp videonode.cpp
            planetexture.cpp renderclock.cpp)
target_link_libraries(playerqml PRIVATE player Qt6::Quick Qt6::GuiPrivate)

qt_add_shaders(playerqml "shaders"
    PREFIX "/shaders"
    FILES shaders/yuv.vert shaders/yuv_i420.frag shaders/yuv_nv12.frag)
```

`playerqml` link `player` chứ không link FFmpeg — plugin không hề biết FFmpeg tồn tại.

Generator `"Visual Studio 17 2022" -A x64` để không cần chạy `vcvars`.
`build.sh` (MinGW) được thay bằng `build.ps1`.

**Ràng buộc runtime bắt buộc:** app chỉ được nạp Qt DLL **của PySide6**, không
bao giờ của `C:/Qt`. `PATH` / `os.add_dll_directory` chỉ thêm `build/` và
`C:/ffmpeg/bin`. Trộn hai bộ `Qt6Core.dll` vẫn crash dù cùng version. Ta build
bằng header của Qt SDK 6.7.3 nhưng chạy trên DLL của PySide6 6.7.3 — khớp version
nên hợp lệ.

## Error Handling

| Tình huống | Hành vi |
|---|---|
| `player_open` thất bại | `state = Error`, `errorString` mang mã lỗi FFmpeg, cell hiện "NO SIGNAL". Các camera khác không ảnh hưởng |
| Stream đứt giữa chừng | read thread thoát → `state = Ended`, cell hiện "Stream ended". Không auto-reconnect |
| Pixel format lạ | `sws_scale` sang I420 trong decode thread; nếu fail → `state = Error` |
| Tạo `QRhiTexture` thất bại | ghi log, cell vẽ đen, không crash |
| Đóng app | reset toàn bộ url → pool đóng player; `QThreadPool::waitForDone(5000)` rồi thoát dù còn task treo |

## Testing

- **`tests/test_queue.c`** — packet queue và frame slot: push/pop/abort, và
  refcount của frame slot, đặc biệt ca "release ref sau khi `player_destroy`"
  (quy tắc 1). Thuần logic, không cần stream thật.
- **`tools/probe_frame.c`** — mở một URL, lấy một frame qua API mới, ghi ra PPM.
  Xác nhận core đúng **độc lập hoàn toàn với Qt**: hình lỗi thì biết ngay lỗi ở
  core hay ở shader.
- **Smoke test render** — QML tối giản một camera với file mp4 local; xác nhận
  bằng mắt màu và tỉ lệ đúng. Đây là chỗ lỗi stride và color-range lộ ra.
- **Integration** — app đầy đủ: kéo 4–9 camera vào lưới, phóng to, đóng cell,
  đóng app.

## Thứ tự triển khai

Bốn chặng, mỗi chặng kết thúc bằng một thứ chạy được và kiểm chứng được — không
chặng nào phải chờ chặng sau mới biết mình đúng hay sai:

1. **Core**: port threading sang Win32, thay đường RGB24 bằng frame slot + API mới,
   thêm `PlayerState`. Xong thì `tests/test_queue.c` và `tools/probe_frame.c` chạy
   được → core được chứng minh đúng mà chưa cần dòng Qt nào.
2. **Plugin, đường render tối giản**: `VideoItem` + `PlaneTexture` + shader I420,
   chưa async, chưa `RenderClock` (mở đồng bộ trong `setUrl`, `update()` bằng một
   `QTimer` tạm). Xong thì smoke test một camera từ file mp4 local hiện hình đúng
   màu, đúng tỉ lệ → chứng minh tầng shader và stride đúng.
3. **Plugin, phần vòng đời và nhịp**: `PlayerHandle` async qua `QThreadPool`,
   `RenderClock` dùng chung, `state`/`errorString`, shader NV12. Xong thì mở/đóng
   nhiều camera không khựng GUI và không crash.
4. **App**: `QMainWindow` + TreeWidget + `QQuickWidget`, `cameras.json`, kéo thả,
   lưới tự co giãn, nút đóng, phóng to. Xoá hai demo ctypes cũ và `build.sh`.

## Out of scope (bản này)

- Auto-reconnect khi camera rớt.
- Hardware decode (D3D11VA/DXVA2) và zero-copy texture D3D11.
- Audio, ghi hình.
- Kéo thả đổi chỗ camera giữa các ô.
- Lưu và khôi phục layout.

## Số đo thực tế (2026-08-03)

Đo trên máy phát triển: 12 core, RTX 3050, Windows 11. Nguồn là **file mp4 cục
bộ**, không phải camera RTSP.

| Số luồng | CPU (core) | % toàn máy | RAM | RAM/luồng |
|---|---|---|---|---|
| 1 | 2.02 | 16.8% | 163 MB | 163 MB |
| 4 | 7.52 | 62.7% | 320 MB | 80 MB |
| 9 | 8.50 | 70.8% | 573 MB | 64 MB |
| 16 | 9.14 | 76.2% | 904 MB | 57 MB |

Thông lượng decode: **1 luồng đạt ~790 fps** ở 1080p (≈32× thời gian thực), 16
luồng còn 38–166 fps mỗi luồng. Quy đổi sang camera 25fps thời gian thực:
khoảng **0.06 core/luồng khi chạy một mình**, **0.16 core/luồng khi 16 luồng
tranh nhau** — tranh chấp cache và bộ nhớ làm hiệu suất mỗi khung hình giảm hơn
hai lần.

### Ba giới hạn khiến các con số này là CẬN TRÊN, không phải dự báo

1. **Nguồn là `testsrc2` tổng hợp** — ít chi tiết, bitrate 2 Mbps. Ảnh camera
   thật ở 1080p nhiều chi tiết tốn hơn đáng kể. Đây là điểm làm sai lệch nhiều
   nhất.
2. **Đọc file không bị ghìm nhịp.** Read thread đọc nhanh hết mức đĩa cho phép
   nên queue đầy 64/64 ngay từ 4 luồng, `in > out` ở mọi mật độ. Với camera thật,
   mạng ghìm nhịp ở đúng 25 fps và queue phải gần 0. **Chính vì vậy phép đo này
   cho biết thông lượng decode tối đa, không phải chi phí lúc chạy đều.**
3. **Không có tầng mạng.** Không RTSP, không TCP, không mất gói, không
   reconnect.

### Điều rút ra được, bất chấp giới hạn trên

- **RAM ~57 MB/luồng** ở mật độ cao, và giảm dần theo số luồng (chi phí cố định
  của tiến trình được chia đều). Con số này ít phụ thuộc nội dung nên đáng tin
  hơn con số CPU.
- **CPU bão hoà quanh 9/12 core** rồi không tăng nữa — vượt mức đó thì thêm
  luồng chỉ làm mỗi luồng chậm đi, không tăng tổng thông lượng.
- **Dự đoán ban đầu của spec được xác nhận về chất:** nút thắt là CPU decode.
  GPU và băng thông upload không hề xuất hiện trong bất kỳ phép đo nào.
- Số packet tồn trong queue là chỉ báo tốt nhất khi chạy thật: `in ≈ out` và tồn
  gần 0 nghĩa là decode theo kịp; chạm trần 64 nghĩa là đã quá tải.

### Việc còn thiếu

Đo lại với camera RTSP thật, ở cả substream (704x576) lẫn mainstream (1080p).
Chỉ khi đó mới trả lời được câu hỏi thật sự: **mở được bao nhiêu camera**.
