# Zoom Detail trong native — thiết kế

Ngày: 2026-10-07. Trạng thái: đã triển khai cả hai nhánh (D3D11 và software), chưa commit; chưa nghiệm thu trên camera thật.

## Mục tiêu

iVMS đã gửi thao tác Zoom Detail xuống `VideoItem` qua hai invokable (hiện là stub chỉ ghi log). Tài liệu này mô tả cách native biến thao tác đó thành hình ảnh được phóng to từ pixel gốc của khung nguồn.

Ngoài phạm vi: xoay hình, pan bằng kéo chuột, lưu `view` qua lần tạo lại `VideoItem`, báo `view` ngược lên iVMS.

Tính năng "Create detail view" của iVMS được **giữ nguyên**: thay đổi này không sửa và không gỡ code nào của nó. Tương tác giữa hai tính năng tạm để ngỏ, chưa xử lý: ô chi tiết mượn hình của tile nguồn với ROI tính trên toàn cảnh, nên khi tile nguồn đang zoom thì ô chi tiết sẽ hiện vùng khác với lúc tạo.

## Vì sao phải crop trước khi scale

Cả hai nhánh render đều thu nhỏ frame về kích thước pixel của tile trước khi đưa vào scene graph:

| Nhánh | Thu nhỏ ở đâu | Thread |
|---|---|---|
| Software | `sws_scale` trong `core/player/src/output/output_scaler.c` | process thread |
| D3D11 | `VideoProcessorBlt` trong `PlaneTexture::commitTextureOperations` (`plugin/render/planetexture.cpp`) | render thread |

Nếu zoom bằng tọa độ texture ở shader thì chỉ phóng to tấm hình đã thu nhỏ. Vì vậy vùng cần xem phải được cắt **ngay tại bước scale**: tile vẫn nhận đủ số pixel như cũ, nhưng lấy từ pixel gốc của vùng đó.

## Các quyết định đã chốt

| # | Quyết định |
|---|---|
| 1 | Native giữ `view`. iVMS chỉ gửi thao tác. |
| 2 | `view` được tính ngay trong `VideoItem::zoomDetailRegion` / `zoomDetailWheel` và lưu ở `VideoItem::m_view`. |
| 3 | Zoom đều hai chiều: `view` gồm tâm và một cỡ dùng chung cho cả hai trục, nên hình không méo và letterbox không đổi. |
| 4 | Có cờ `active`. Khi `active = 0`, ảnh full size đi qua pipeline scale đúng như hiện tại. |
| 5 | `view` sống suốt vòng đời `VideoItem`/`Player`: đổi URL, MAIN ↔ SUB, reconnect, pause, fullscreen đều giữ nguyên. |
| 6 | Wheel dùng số nấc có dấu `notches = angleDelta.y / 120` (dương là zoom in). |
| 7 | Tắt mode Zoom Detail ở iVMS thì hình về toàn cảnh. |

Ghi chú cho quyết định 5: `Player` được tạo một lần và dùng lại qua `player_open` / `player_stop` / `player_reopen` (`PlayerHandle::startPendingOpen`, `plugin/playback/playerhandle.cpp`); nó chỉ bị thả trong `PlayerHandle::shutdown()` và destructor. Fullscreen ở iVMS là animation trên cùng một delegate nên không tạo lại `VideoItem`.

## Dữ liệu và tổ chức code

Header công khai chỉ chứa kiểu dữ liệu và khai báo; phần cài đặt nằm trong `player.dll` và không đi kèm gói SDK.

| Nơi | Nội dung | Có trong gói SDK |
|---|---|---|
| `core/player/include/player_types.h` | `struct PlayerViewRect` | có (chỉ dữ liệu) |
| `core/player/include/player.h` | khai báo `player_view_*` và `player_set_view_rect` | có (chỉ khai báo) |
| `core/player/src/output/view_rect.c` | toàn bộ thuật toán và hằng số (hệ số mỗi nấc, sàn zoom) | không |
| `core/player/src/output/output_scaler.c` | crop frame software theo `view` | không |

```c
/* player_types.h */
typedef struct PlayerViewRect {
  int    active;  /* 0: ảnh full size đi qua pipeline scale như hiện tại */
  double cx, cy;  /* tâm, chuẩn hóa 0..1 trên khung nguồn chưa xoay, gốc trên-trái */
  double size;    /* phần khung hình hiển thị, dùng chung cho hai chiều, (0, 1] */
} PlayerViewRect;

/* player.h — hàm thuần, export từ player.dll */
PLAYER_API void player_view_reset(PlayerViewRect *view);
PLAYER_API void player_view_zoom_region(PlayerViewRect *view, double cx, double cy,
                                        double w, double h, double min_size);
PLAYER_API void player_view_zoom_wheel(PlayerViewRect *view, double cx, double cy,
                                       double notches, double min_size);
PLAYER_API void player_view_set(PlayerViewRect *view, int active, double cx, double cy, double size);
PLAYER_API int  player_view_equal(const PlayerViewRect *a, const PlayerViewRect *b);
PLAYER_API void player_view_source_rect(const PlayerViewRect *view,
                                        int frame_width, int frame_height,
                                        int *x, int *y, int *width, int *height);

/* player.h — trạng thái của Player */
PLAYER_API void player_set_view_rect(Player *player, const PlayerViewRect *view);
```

- Giá trị khởi tạo bằng 0 (`PlayerViewRect view{}`) nghĩa là chưa zoom; `NULL` và `view` chưa kích hoạt đều là "cả khung".
- Các hàm zoom sửa `view` tại chỗ; tham số không hợp lệ thì giữ nguyên.
- Tham số và kết quả đi qua con trỏ, không trả struct bằng giá trị, để ABI của DLL không phụ thuộc trình biên dịch và gọi được từ `ctypes`.
- `VideoItem` gọi `player_view_zoom_region` / `player_view_zoom_wheel` ngay trong hai invokable; renderer D3D11 và scaler của core cùng dùng `player_view_source_rect`, nên chỉ có một cài đặt cho việc đổi `view` sang pixel.

Tọa độ chuẩn hóa nên một `view` dùng được cho mọi độ phân giải; hình chữ nhật pixel được tính lại cho từng frame.

## Thuật toán

Ký hiệu: `view = (cx, cy, s)`; góc trên-trái của vùng đang hiển thị là `x0 = cx − s/2`, `y0 = cy − s/2`. `view` chưa kích hoạt được coi là `(0.5, 0.5, 1)`.

Tọa độ iVMS gửi luôn tính trên **hình đang hiển thị**, nên phải quy đổi về khung nguồn qua `view` hiện tại. Đây là điều làm cho các lần vẽ liên tiếp cho ra đúng vùng.

**Vẽ vùng** `(rcx, rcy, rw, rh)`:

```
s'  = max(rw, rh) · s
cx' = x0 + rcx · s
cy' = y0 + rcy · s
```

**Lăn chuột** tại `(pcx, pcy)` với `notches`:

```
s'  = s / 1.25^notches
px  = x0 + pcx · s            (điểm nguồn dưới con trỏ; py tương tự)
cx' = px − pcx · s' + s'/2    (giữ điểm đó đứng yên trên tile)
```

**Kẹp**, áp dụng sau cả hai phép trên:

1. `s' = clamp(s', min_size, 1)`.
2. Nếu `s' ≥ 1 − 1e-6` thì về toàn cảnh (`active = 0`).
3. `cx' = clamp(cx', s'/2, 1 − s'/2)`, tương tự cho `cy'`.
4. `active = 1`.

Tham số không hữu hạn, hoặc `rw ≤ 0`, `rh ≤ 0`, `notches = 0`: trả về `view` cũ.

**`min_size`** do `VideoItem` tính lúc nhận thao tác: vùng crop không nhỏ hơn 1/4 số pixel của tile theo chiều rộng, và không nhỏ hơn 1/32 khung hình.

```
min_size = clamp(tile_pixel_width / (4 · source_width), 1/32, 1/2)
```

Chặn trên 1/2 để nguồn rất nhỏ so với tile (ví dụ luồng SUB trong tile lớn) vẫn zoom được 2 lần.

**Đổi sang pixel** cho frame `W × H`:

```
width  = max(2, round(s · W) & ~1)       height tương tự
x      = clamp(round(x0 · W) & ~1, 0, W − width)     y tương tự
```

Làm tròn tới pixel gần nhất trước khi làm chẵn: `0.325 · 1920` trong số thực là `623.99…`, lấy sàn sẽ lệch 2 pixel.

Làm chẵn vì NV12 và YUV420 lấy mẫu chroma 2×2.

Ví dụ với nguồn 1920×1080:

| Lần | Thao tác (theo hình đang thấy) | `view` | Vùng pixel |
|---|---|---|---|
| 0 | — | `(0.5, 0.5, 1)`, chưa kích hoạt | cả khung |
| 1 | vẽ tâm `(0.5, 0.5)`, cỡ `0.5 × 0.5` | `(0.5, 0.5, 0.5)` | `(480, 270)` cỡ `960 × 540` |
| 2 | vẽ tâm `(0.75, 0.25)`, cỡ `0.5 × 0.5` | `(0.625, 0.375, 0.25)` | `(960, 270)` cỡ `480 × 270` |

### Trộn hai loại thao tác

`PlayerViewRect` là **trạng thái sau khi đã tính**, không phải bản ghi của một thao tác. Cả `player_view_zoom_region` lẫn `player_view_zoom_wheel` đều đọc `view` hiện tại và ghi lại `view` mới cùng kiểu, nên đầu ra của hàm này là đầu vào hợp lệ của hàm kia. Struct không cần biết `view` hiện tại sinh ra từ thao tác nào, và người dùng trộn hai thao tác theo thứ tự bất kỳ đều được.

Ví dụ với nguồn 1920×1080, nối tiếp nhau:

| Bước | Thao tác (theo hình đang thấy) | `view` sau bước | Vùng pixel |
|---|---|---|---|
| 1 | vẽ tâm `(0.5, 0.5)`, cỡ `0.5 × 0.5` | `(0.5, 0.5, 0.5)` | `(480, 270)` cỡ `960 × 540` |
| 2 | lăn vào 1 nấc tại `(0.75, 0.25)` | `(0.525, 0.475, 0.4)` | `(624, 296)` cỡ `768 × 432` |
| 3 | vẽ tâm `(0.5, 0.5)`, cỡ `0.5 × 0.5` | `(0.525, 0.475, 0.2)` | `(816, 404)` cỡ `384 × 216` |
| 4 | lăn ra 8 nấc tại điểm bất kỳ | chưa kích hoạt | cả khung |

Bước 2: `s' = 0.5 / 1.25 = 0.4`; điểm nguồn dưới con trỏ là `0.25 + 0.75 · 0.5 = 0.625`; `cx' = 0.625 − 0.75 · 0.4 + 0.2 = 0.525`. Kiểm lại: trên hình mới, vị trí `0.75` ứng với `0.325 + 0.75 · 0.4 = 0.625`, đúng điểm cũ.

## Luồng dữ liệu

```
iVMS (QML)
  │  videoItem.zoomDetailRegion(cx, cy, w, h)
  │  videoItem.zoomDetailWheel(cx, cy, notches)
  │  videoItem.resetZoomDetail()
  ▼
VideoItem (GUI thread)        tính view mới, lưu m_view, gọi update()
  │
  ├──► D3D11:    updatePaintNode đọc m_view → VideoNode → YuvMaterial → PlaneTexture
  │              → VideoProcessorSetStreamSourceRect(vùng pixel)
  │
  └──► software: PlayerHandle::setViewRect → player_set_view_rect → output_scaler
                 → sws_scale chỉ vùng pixel
```

Render thread đọc `m_view` trong `updatePaintNode`, lúc GUI thread đang bị chặn, nên không cần atomic hay mutex.

## API của `VideoItem`

```cpp
Q_INVOKABLE void zoomDetailRegion(double cx, double cy, double w, double h);
Q_INVOKABLE void zoomDetailWheel(double cx, double cy, double notches);   // đổi chữ ký
Q_INVOKABLE void resetZoomDetail();                                       // mới
Q_INVOKABLE void setZoomDetailView(bool active, double cx, double cy, double size);

signals:
void zoomDetailViewChanged(bool active, double cx, double cy, double size);
```

`zoomDetailViewChanged` phát mỗi khi view thực sự đổi, với giá trị SAU khi tính, bất kể do thao tác nào. Bên nghe chuyển tiếp được nguyên vẹn mà không cần biết thuật toán; iVMS dùng nó để gửi view sang Virtual Matrix.

`setZoomDetailView` đặt thẳng một view do nơi khác tính (slave nhận view của master). Nó dùng `player_view_set` của core: tuyệt đối, không phụ thuộc view hiện tại, và **không** áp giới hạn zoom theo kích thước tile, chỉ áp sàn 1/32 và giữ view trong khung. Hai `VideoItem` nhận cùng giá trị thì hiện cùng một vùng.

Cả ba ghi một dòng log, component `videoitem`. `region` và `reset` ở mức INFO; `wheel` ở mức DEBUG vì một cú vuốt touchpad là hàng chục sự kiện.

```
zoomDetail kind=region|wheel|reset changed=1 active=1 cx=0.625 cy=0.375 size=0.250 url=...
```

## Nhánh D3D11

- `PlaneTexture::setNativeNv12` nhận thêm vùng pixel nguồn; `commitTextureOperations` dùng nó cho `VideoProcessorSetStreamSourceRect`. Khi `active = 0`, vùng đó là cả khung, tức đúng lời gọi hiện tại.
- Texture output **giữ nguyên kích thước**, không bám theo vùng crop. `PlaneTexture` hủy và tạo lại video processor cùng texture mỗi khi kích thước output đổi; nếu output bám theo crop thì mỗi nấc lăn chuột sẽ tạo lại toàn bộ. Khi vùng crop nhỏ hơn tile, video processor tự phóng lên.
- Khi không có frame mới (đang pause, hoặc giữa hai frame): nhánh `player_acquire_frame` thất bại trong `updatePaintNode` hiện trả về node cũ. `YuvMaterial` vẫn giữ frame cuối, nên ở nhánh đó nếu `m_view` khác `view` đã áp cho node thì cập nhật vùng nguồn và `markDirty(DirtyMaterial)`.

Nhánh này không cần sửa core.

## Nhánh software

- `player.h` thêm `PLAYER_API void player_set_view_rect(Player *player, const PlayerViewRect *view);`. Core lưu trong `PlayerOutputScaler` dưới `config_mutex` sẵn có. Scaler được khởi tạo một lần cùng `Player` nên giá trị tự sống qua `player_open` / `player_stop` / `player_reopen`.
- `output_scaler_process`: khi `active = 1`, tính vùng pixel theo frame nguồn, tạo context `sws_getCachedContext(width, height → out_w, out_h)` và gọi `sws_scale` với con trỏ đã dịch:
  - plane 0: `data[0] + y · linesize[0] + x · (số byte mỗi mẫu)`;
  - các plane chroma: dịch theo `x >> log2_chroma_w`, `y >> log2_chroma_h` từ `av_pix_fmt_desc_get`, nhân bước byte của plane (NV12: 2 byte cho mỗi cặp UV).
- Kích thước output: `min(kích thước yêu cầu, vùng crop)` thay cho `min(kích thước yêu cầu, khung nguồn)`.
- Điều kiện tạo lại context gồm thêm kích thước vùng crop. Chỉ đổi vị trí crop thì không tạo lại.
- **Khi không có frame mới** (pause, chờ keyframe, mất dữ liệu): `force_refresh` chỉ được ghi bên trong `video_refresh`, nên hiện không có đường nào để bên ngoài yêu cầu phát lại frame cuối. Thêm một cờ atomic `output_refresh_requested` trong `Player`: `player_set_view_rect` bật cờ, `video_refresh` thấy cờ thì đặt `force_refresh = 1`, và `deliver_video_frame` scale lại `frame_queue_peek_last()`.
- `PlayerHandle::setViewRect` nhớ `view` và áp lại trong `finishOpen()` cạnh `player_set_output_size`, để phủ khoảng thời gian lease bị ẩn trong lúc đang mở nguồn.

## Đổi backend decode lúc đang chạy

Core có thể đổi decoder giữa GPU và CPU trong lúc phát: `player_switch_video_decoder` (`core/player/src/engine/player_stream.c`), được `video_thread` gọi khi `backend_governor_claim` cấp quyền (tự động ở chế độ AUTO, theo tải) hoặc khi có yêu cầu qua `player_request_decode_backend`.

Hàm này chỉ thay `AVCodecContext` của `viddec`, đóng/mở phiên hardware và gọi `packet_queue_resync_to_key`. Nó **không** đụng tới `Player`, `output_scaler`, `frame_slot`, `pictq` hay `VideoItem`. Hệ quả cho Zoom Detail:

| Câu hỏi | Trả lời |
|---|---|
| `view` có mất không | Không. `m_view` ở `VideoItem` và bản sao trong `output_scaler` đều nằm ngoài những gì hàm này thay. |
| Ai crop sau khi đổi | Nơi crop được chọn **theo định dạng của từng frame**, không theo backend đang cấu hình: frame `AV_PIX_FMT_D3D11` (native NV12) → renderer crop; mọi frame khác → core crop rồi ra BGRA. Frame cũ còn trong `pictq` vẫn đi đúng nhánh của nó. |
| Có crop hai lần không | Không. `output_scaler_process` trả nguyên frame D3D11 (không crop); `SoftwareVideoNode` không crop frame BGRA. |
| `d3d11va-shared` | Decode bằng GPU nhưng `hw_decoder_resolve_frame` chuyển frame về RAM, nên đi nhánh software. |
| Node của scene graph | `updatePaintNode` đã hủy node cũ và tạo node đúng loại khi định dạng frame đổi. Node mới phải nhận `view` ngay ở frame đầu tiên. |

Ba yêu cầu thiết kế rút ra:

1. **Hai giai đoạn phải phát hành cùng nhau.** Cấu hình hiện tại của iVMS là MAIN = AUTO, SUB = AUTO, nên governor có thể hạ một tile từ GPU xuống CPU bất cứ lúc nào. Nếu chỉ có nhánh D3D11, hình đang zoom sẽ bật về toàn cảnh khi bị hạ xuống CPU và zoom lại khi được nâng lên.
2. **`view` đã áp phải do node tự nhớ**, không phải `VideoItem`. `VideoNode` giữ `view` nó đã đưa cho `PlaneTexture`; node mới tạo sau khi đổi backend bắt đầu ở trạng thái "chưa áp", nên luôn nhận `m_view` hiện tại. `setFrame` truyền `view` ở mọi frame.
3. **Cờ `output_refresh_requested` không chỉ dành cho pause.** Sau khi đổi decoder, core chờ keyframe kế tiếp nên có một khoảng không có frame mới. Trong khoảng đó (cũng như khi luồng mất dữ liệu hoặc fps rất thấp), nhánh software chỉ vẽ lại theo `view` mới nếu core phát lại frame cuối. Nhánh D3D11 tự blit lại frame đang giữ; frame đó giữ tham chiếu tới `hw_frames_ctx` nên texture vẫn sống sau khi context decoder cũ bị giải phóng.

## Khi nào hình được vẽ lại

| | Có frame mới | Không có frame mới (pause, chờ keyframe sau khi đổi decoder, mất dữ liệu) |
|---|---|---|
| D3D11 | Lần vẽ kế tiếp | Blit lại frame đang giữ |
| Software | Frame kế tiếp (sau `frame_slot_request_publish`) | Core phát lại frame cuối nhờ `output_refresh_requested` |

## Vòng đời của `view`

| Sự kiện | `view` |
|---|---|
| Vẽ vùng, hoặc lăn chuột cho ra `size < 1` | `active = 1` |
| Lăn chuột ra tới toàn cảnh | `active = 0` |
| `resetZoomDetail()` (iVMS gọi khi tắt mode) | `active = 0` |
| Đổi URL, MAIN ↔ SUB, reconnect, làm mới token | giữ nguyên |
| Pause, fullscreen, đổi cỡ tile | giữ nguyên |
| `VideoItem` bị hủy, hoặc ứng dụng tắt | mất |

## Thứ không đổi

`videoTargetRect`, `contentBounds`, shader, `sourceWidth/Height`, decode, load-control, recording (remux), audio, đồng hồ phát.

Chụp ảnh của iVMS dùng `grabToImage` nên sẽ ra hình đã zoom.

## Thay đổi phía iVMS

- `zoom_detail.wheel_step` → trả về `notches` (số thực có dấu); `CameraGridItem.zoomDetailWheel` thành `Signal(float, float, float)`.
- `GridItemCamera.qml`: chuyển tiếp `zoomDetailWheel(cx, cy, notches)`; khi `zoomDetailActive` chuyển sang `false` thì gọi `videoItem.resetZoomDetail()`.
- Cập nhật test và spec `docs/plans/zoom-detail-mode.md` của iVMS.

## Kế hoạch triển khai

**Giai đoạn 1 — D3D11, chỉ sửa plugin (`playerqml.dll`) và iVMS**

1. `core/player/src/output/view_rect.c` + khai báo trong `player.h` + `tests/test_view_rect.c` (ctest, không cần FFmpeg hay Qt): hợp thành nhiều lần vẽ, zoom quanh con trỏ, trộn vẽ vùng và lăn chuột theo cả hai thứ tự (đúng bảng ví dụ ở mục "Trộn hai loại thao tác"), kẹp biên, về toàn cảnh, làm chẵn pixel, tham số không hợp lệ.
2. `VideoItem`: `m_view`, ba invokable, tính `min_size`, log.
3. `VideoNode` / `YuvMaterial` / `PlaneTexture`: truyền vùng nguồn ở mọi frame, node tự nhớ `view` đã áp, giữ kích thước output, blit lại khi `view` đổi mà không có frame mới.
4. iVMS: wheel sang `notches`, gọi `resetZoomDetail()` khi tắt mode, cập nhật test.
5. Build `playerqml`, chép `playerqml.dll` + `playerqml.qmltypes` sang SDK, kiểm trên app.

Sau giai đoạn 1: tile decode bằng `d3d11va-qt` zoom được, kể cả khi pause. Tile đi nhánh software (decode phần mềm, hoặc `d3d11va-shared`) chưa zoom. Giai đoạn 1 chỉ là mốc để kiểm nội bộ, **không phát hành riêng**: ở chế độ AUTO, governor có thể chuyển một tile sang CPU bất cứ lúc nào và hình sẽ bật về toàn cảnh (xem "Đổi backend decode lúc đang chạy").

**Giai đoạn 2 — software, sửa core (`player.dll`)**

6. `player_set_view_rect`, crop trong `output_scaler`, mở rộng `tests/test_output_scaler.c` (kiểm pixel của vùng crop với YUV420P và NV12).
7. Cờ `output_refresh_requested` cho pause; nối luôn cho `player_set_output_size`.
8. `PlayerHandle::setViewRect` + áp lại trong `finishOpen()`; `VideoItem` gọi xuống mỗi khi `m_view` đổi.
9. Build `player.dll` + `playerqml.dll`, chép sang SDK Windows; build lại SDK Linux.

## Tiêu chí nghiệm thu

1. Vẽ vùng giữa khung hình trên tile 1080p: chữ nhỏ trong vùng đó đọc rõ hơn so với trước khi zoom (không phải hình thu nhỏ bị kéo giãn).
2. Vẽ vùng lần hai trên hình đã zoom: log cho `size` bằng tích hai lần, tâm đúng theo công thức hợp thành.
3. Lăn chuột vào rồi ra cùng số nấc tại cùng một điểm: hình về đúng vị trí cũ; lăn ra hết cỡ thì `active=0`.
4. Đang zoom, đổi MAIN ↔ SUB: frame đầu của luồng mới đã ở đúng vùng zoom.
5. Đang pause, vẽ vùng hoặc lăn chuột: hình đổi ngay.
6. Tắt mode Zoom Detail: hình về toàn cảnh.
7. Không zoom: hình và mức dùng CPU/GPU không đổi so với trước thay đổi.
8. Đang zoom, ép đổi backend bằng `player_request_decode_backend` theo cả hai chiều (GPU → CPU, CPU → GPU): hình giữ đúng vùng zoom sau khi đổi; vẽ vùng hoặc lăn chuột trong lúc chờ keyframe thì hình đổi ngay.

## Đã kiểm

- `tests/test_view_rect.c`: toán của `view`, gồm hai bảng ví dụ ở trên, cả hai thứ tự trộn thao tác, touchpad, kẹp biên, tham số không hợp lệ.
- `tests/test_output_scaler.c`: crop trước khi scale với YUV420P và NV12 (kiểm cả plane chroma), không phóng quá vùng crop, đổi vị trí crop, về toàn cảnh.
- Chạy plugin từ thư mục build với một clip bốn màu, đọc lại pixel của cửa sổ, trên cả `software` và `d3d11va-qt`: vẽ vùng, vẽ vùng lần hai, lăn chuột, reset, đổi nguồn 720p → 360p trong lúc đang zoom, và mọi thao tác trên lúc đang pause.

## Điểm chưa xác minh

- Đổi decoder lúc đang chạy (`player_switch_video_decoder`) trong khi đang zoom: mới phân tích từ code, chưa chạy thử; plugin không có đường nào để ép đổi backend từ QML.
- Hình thật từ camera: độ nét sau khi zoom, và hành vi trong iVMS với DLL mới.

- Chất lượng phóng to của D3D11 video processor khi vùng crop nhỏ hơn tile, so với nội suy tuyến tính của sampler.
- Thời gian tạo lại `SwsContext` khi kích thước crop đổi theo từng nấc lăn chuột.
- Đổi cỡ tile lúc pause ở nhánh software hiện có vẻ không scale lại hình (suy ra từ code, chưa chạy thử). Mục 7 của kế hoạch sửa luôn chỗ này.
