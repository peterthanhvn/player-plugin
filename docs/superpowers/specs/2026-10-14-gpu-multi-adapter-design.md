# Phương án tích hợp khai thác GPU vào player-plugin (VMS) — bản 3, để review

> **Đã cũ (2026-10-27):** tài liệu này mô tả runtime governor / load monitor, đã bị gỡ ở commit 90f17bb và thay bằng allocator chọn GPU lúc mở luồng — xem `docs/superpowers/specs/2026-10-21-open-time-gpu-allocator-design.md`. Dòng log `[load-control] PROBE` nay là `[gpu-probe]`. Giữ lại làm lịch sử.

**Ngày:** 2026-10-14 · **Trạng thái:** Đã duyệt (2026-10-14) — bản 3 + quyết định bổ sung ở mục 5
**Đích:** `C:\source\video-management-system\lib_3rdparty\source\player-plugin` (core chính)
**Tham khảo:** `C:\source\player-sample` (nhánh `feature/gpu-decode`)
**Mục tiêu:** ứng dụng chạy trên nhiều máy cấu hình khác nhau; trên mỗi máy tự khai thác tối đa phần cứng có sẵn
(1 hay nhiều GPU) để mở được nhiều camera 4K30 nhất. RAM hệ thống tạm không là ràng buộc trên máy hiện tại.

## 0. Quyết định đã chốt (chủ dự án, 2026-10-14)

1. **Intel dùng shader** để đổi màu + thu nhỏ frame GPU (thay `VideoProcessorBlt`).
2. **Máy có ≥ 2 GPU: tự động dùng GPU khác** — không cần cấu hình tay.
3. **Cơ chế đo tải GPU phải đo được tải của từng GPU (≥ 2 GPU)**, đủ để biết GPU nào quá tải và chuyển luồng sang CPU.
4. **Giữ tối đa 4 luồng GPU lúc khởi động** (`GPU_INITIAL_STREAM_LIMIT = 4`). Các luồng đang chạy CPU **tự chuyển dần
   sang GPU theo cơ chế governor hiện tại**, dựa trên tải GPU đo được.

⇒ Bản 3 **giữ nguyên kiến trúc governor hiện có** (promote/demote từng luồng, một token chuyển đổi, EMA, hysteresis),
chỉ mở rộng nó ra nhiều GPU và sửa phần đo. Bỏ phần "capacity model tự học / admission thay thế" của bản 2.

---

## 1. Hiện trạng liên quan (đọc code + đo `C:\tmp\vms_bench\report.md`)

| Thành phần | Hiện trạng | Vấn đề với quyết định đã chốt |
|---|---|---|
| `gpu_probe.c` | Chỉ đo adapter **đã có player gắn vào** (`gpu_probe_attach`); `decode_pct` = engine videodecode bận nhất; `render_pct` = max của 3d + **videoprocessing** + copy + compute gộp; bộ nhớ chỉ đọc segment LOCAL | GPU chưa có luồng nào → không có số đo → governor không bao giờ nâng luồng lên đó. Gộp VP vào render làm hiểu sai (vùng sụp VP ~45 % mà ô 6–13 fps). iGPU: LOCAL có thể không phản ánh bộ nhớ dùng chung |
| `backend_governor.c` | Trạng thái theo từng adapter (`loads[8]`), nhưng `claim(p, adapter, …)` nâng luồng lên **đúng adapter của luồng đó** (adapter ngoài của Qt hoặc shared device) | Không chọn được GPU tốt nhất; không có khái niệm "GPU thứ hai" |
| `hw_decoder.c` | `D3D11VA_QT` (device của Qt, zero-copy) hoặc `D3D11VA_SHARED` (`av_hwdevice_ctx_create(…, NULL)` = adapter mặc định của DXGI, frame tải về RAM nguyên 4K) | Shared device không chọn adapter; tải nguyên 4K về RAM rất đắt |
| `planetexture.cpp` | Frame GPU: `VideoProcessorBlt` → texture BGRA → `bgra.frag` | Intel: engine VP bão hoà ~4–5 ô 4K; ô ≤ 470 px sụp |
| `decode_scheduler.c` | `GPU_INITIAL_STREAM_LIMIT = 4` cho lúc mở; runtime promotion vượt 4 bằng permission một lần | **Giữ nguyên** (quyết định 4) |
| `RenderClock` | `maxRenderFps=30` thực ra ~21 fps | Làm sai số đo fps khi kiểm chứng |

## 2. Thiết kế

### 2.1 Đường vẽ: shader cho Intel (quyết định 1)

`plugin/render/planetexture.cpp`, nhánh frame `PLAYER_PIX_D3D11_NV12`:

- Giữ texture đích BGRA + `QRhiTexture::createFrom` + `bgra.frag` (phần Qt không đổi). Thay `VideoProcessorBlt`
  bằng **một lần vẽ pixel shader D3D11** đọc thẳng slice NV12 của decoder, ghi vào texture BGRA (RTV).
- Port `present_shader.c` của player-sample sang C++ (`plugin/render/nv12shader.cpp/.h`): view theo **từng slice**,
  ma trận BT.601/709/2020 + full/limited (gộp với `makeColorMatrix`), lọc thu nhỏ tự chọn (≤ 2× → 1 mẫu, > 2× → 2 mẫu),
  kẹp uv vào vùng ảnh thật, unbind SRV/RTV sau khi vẽ. Shader biên dịch sẵn lúc build bằng `fxc`/`dxc` (plugin build
  bằng MSVC) — không cần `d3dcompiler_47.dll` lúc chạy.
- Pool decode cần `D3D11_BIND_SHADER_RESOURCE`: tự tạo frames pool trong get_format của `hw_decoder.c` (kích thước
  mirror FFmpeg: `avcodec_get_hw_frames_parameters` + 3); driver từ chối → tạo lại không cờ, luồng đó dùng VP.
- **Chọn đường:** `vendor == 0x8086` (Intel) → SHADER; hãng khác → VP như hiện tại; ghi đè được qua
  `VideoItem.renderPath` (AUTO/VP/SHADER) để chẩn đoán. HDR (PQ/HLG) → VP. Lý do giữ VP cho NVIDIA: đo được VP trên
  NVIDIA chạy trên engine 3D, không bão hoà, không vách.
- Đồng bộ: vẽ trên render thread của Qt cùng immediate context mà FFmpeg dùng — trong cùng cơ chế khoá mà blt đang dùng
  (kiểm tra `create_qt_device` bật `SetMultithreadProtected` / lock của `AVD3D11VADeviceContext`).

### 2.2 Đo tải từng GPU (quyết định 3)

Viết lại `gpu_probe` thành **đo mọi GPU của máy**, độc lập với việc có luồng nào hay chưa:

- **Liệt kê tất cả adapter lúc khởi động** (DXGI `EnumAdapters1`, bỏ adapter software), định danh bằng LUID; giữ
  `gpu_probe_attach(device)` để map device → index. Lưu `vendor_id`, `device_id`, VRAM riêng, cờ iGPU, màn hình nối.
- **Tách tải theo engine** (một query PDH `\GPU Engine(*)\Utilization Percentage` như hiện tại, chỉ phân loại kỹ hơn):

  | Trường mới trong `GpuSample` | Engine | Dùng để |
  |---|---|---|
  | `decode_pct` | `videodecode` (max theo engine vật lý; Intel có 2) | quá tải decode → demote sang CPU |
  | `render3d_pct` | `3d` (+ `compute`) | quá tải vẽ khi dùng shader |
  | `vp_pct` | `videoprocessing` | quá tải vẽ khi dùng VP (Intel) |
  | `copy_pct` | `copy` | thông tin (vận chuyển giữa GPU / về RAM) |
  | `render_pct` (giữ để tương thích) | = max(render3d, vp) | governor hiện tại |

- **Bộ nhớ:** GPU rời đọc segment LOCAL (như hiện tại); **iGPU** đọc NON_LOCAL, nếu budget = 0 thì LOCAL (bài học
  player-sample: Intel UMA báo NON_LOCAL budget 0), để `used/budget` có ý nghĩa với iGPU.
- **Phát hiện "fps sụp" mà counter không thấy** (vùng sụp VP ~45 % nhưng ô 6–13 fps): thêm tín hiệu từ player —
  tỉ lệ luồng GPU trên adapter có `video_decode_fps` hoặc fps hiển thị < 90 % fps nguồn liên tục ≥ 3 s. Governor coi
  tín hiệu này như "decode/render nóng" để demote. (Với Intel dùng shader sẽ hiếm xảy ra; giữ để bảo vệ hãng/driver khác.)
- Log `[load-control]` in số đo **từng adapter** (đã có một phần), thêm các engine mới.

### 2.3 Governor đa GPU (quyết định 2 + 4)

Giữ nguyên luật promote/demote hiện tại (EMA 3 s, khoẻ 5 s để promote, nóng 3 s/2 s để demote, một token chuyển đổi
toàn cục, `GPU_INITIAL_STREAM_LIMIT = 4` lúc mở). Mở rộng:

1. **Chọn GPU đích khi promote** (thay vì adapter cố định của luồng):
   `backend_governor_claim` duyệt mọi adapter "khoẻ" (đủ điều kiện promote hiện tại: decode/render EMA < 70 %, tức thời
   < 85 %, bộ nhớ < 80 % và còn ≥ 256 MiB sau khi cộng ước lượng luồng) **và hỗ trợ codec của luồng**; chọn theo thứ tự:
   (a) GPU của Qt (zero-copy) nếu khoẻ, (b) GPU khác có headroom lớn nhất (`100 − max(decode_ema, render_ema)`).
   Trả về adapter đích cho player.
2. **Demote theo đúng GPU đang chạy luồng:** luồng chạy trên adapter nào thì xét tải adapter đó (decode, vẽ theo đường
   vẽ thực tế, bộ nhớ, tín hiệu fps sụp). Demote → CPU (như hiện tại). Không chuyển thẳng GPU→GPU trong bản này.
3. **Lúc khởi động (4 luồng GPU đầu):** `decode_scheduler_reserve_gpu_slot` giữ trần 4 và **4 luồng này luôn ở GPU
   của Qt** (quyết định 5.2). GPU phụ chỉ nhận luồng qua runtime promotion.
4. Trạng thái `loads[]` đã theo từng adapter — giữ, chỉ thêm các trường engine mới.

### 2.4 Decode trên GPU không phải GPU của Qt (đường "GPU phụ")

Qt chỉ vẽ trên một device, nên luồng trên GPU khác không zero-copy được. Thay đường `D3D11VA_SHARED` hiện tại (tải
nguyên 4K về RAM) bằng:

- **Device decode theo adapter** (không dùng adapter mặc định nữa): pool device theo LUID, tạo `ID3D11Device` trên đúng
  adapter (`D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, VIDEO_SUPPORT|BGRA_SUPPORT)` + gán vào
  `AVD3D11VADeviceContext`, như `gpu_manager.c` của player-sample). `gpu_probe_attach` map device → index.
- **Thu nhỏ ngay trên GPU phụ về kích thước ô** (shader hoặc VP của GPU đó; trên NVIDIA VP chạy trên 3D), tải ảnh
  **cỡ ô** về RAM (~0.3–1 MB/frame thay vì 12 MB), đưa vào đường software hiện có (`setPlane` → `yuv_nv12.frag`
  hoặc BGRA). Kích thước ô do `VideoItem` báo xuống player (đã có `renderSize`).
- Ô phóng to toàn màn hình mà đang ở GPU phụ: chấp nhận ảnh cỡ ô lớn (đắt hơn); governor có thể demote nếu quá tải.

### 2.5 GPU nào chạy Qt

Đường zero-copy chỉ có trên GPU của Qt, nên Qt nên chạy trên GPU decode mạnh nhất.

- Plugin cung cấp `player_recommended_render_adapter()` trả LUID: GPU có **nhiều engine videodecode nhất**, hoà thì
  GPU có nhiều bộ nhớ khả dụng hơn — chỉ dùng thông tin dò được (2.2), không bảng theo hãng.
- App (VMS) gọi trước khi tạo cửa sổ: `QQuickWindow.setGraphicsDevice(QQuickGraphicsDevice.fromAdapter(low, high))`
  (đã kiểm tra có trong PySide6 6.11). Cho phép cấu hình ghi đè.
- Máy chỉ 1 GPU: không đổi gì.

### 2.6 Sửa nhỏ đi kèm

- `RenderClock`: dung sai nửa chu kỳ (`now − last + interval/2 ≥ minGap`) để `maxRenderFps=30` ra ~30 fps.
- Ước lượng bộ nhớ khi promote (`GPU_ESTIMATED_SURFACE_COUNT 32 × 4 B/px`): giữ hằng số hiện tại (thận trọng) ở bản này;
  chỉ đổi nếu đo thấy quá chặt.

## 3. Lộ trình

| GĐ | Nội dung | Cổng đo |
|---|---|---|
| **1** | Shader cho Intel (2.1) + sửa `RenderClock` | Intel, 4 ô GPU, ô 800×500 và 400×333: VP ≈ 0 %, mọi ô ≥ 29 fps, không còn vách ô nhỏ; màu lệch ≤ 6/255 với VP; NVIDIA không đổi |
| **2** | Đo tải từng GPU (2.2) | Log đủ số liệu cả 2 GPU kể cả GPU chưa có luồng; iGPU có used/budget hợp lý; tín hiệu fps sụp bật khi ép VP ở ô nhỏ |
| **3** | Governor đa GPU + GPU phụ (2.3, 2.4) | Mở 4 luồng GPU + N luồng CPU: luồng CPU lần lượt được promote lên GPU khoẻ (cả GPU thứ 2); khi một GPU quá tải → luồng trên GPU đó bị demote về CPU, GPU kia không bị ảnh hưởng |
| **4** | Chọn GPU cho Qt (2.5) | Qt tự chạy trên GPU decode mạnh nhất; cửa sổ ở màn hình GPU khác vẫn đúng |

Mỗi GĐ: spec ngắn → plan → triển khai có test + review → đo theo cổng → ghi kết quả vào `player-plugin/docs`. Làm trên
một nhánh riêng của player-plugin; không đụng nhánh đang dùng cho tới khi chủ dự án duyệt.

**Kỳ vọng trên máy hiện tại (suy từ player-sample, chưa đo trên plugin):** Intel (Qt) ~20+ luồng 4K30 sau GĐ1–2 khi
governor promote dần; thêm ~8–9 luồng trên GTX 1650 sau GĐ3 (giới hạn VRAM 4 GB). Trên máy khác: số tự điều chỉnh theo
tải đo được — không cần cấu hình.

## 4. Rủi ro

| Rủi ro | Kiểm soát |
|---|---|
| Driver từ chối pool có `SHADER_RESOURCE` / view theo slice | Tạo lại không cờ → VP; ghi `fallbackReason` |
| Perf counter GPU không có/ bị tắt trên máy khác | Probe báo `valid=0` → governor coi là "không biết" (hiện đã chặn promote) → chỉ 4 luồng GPU ban đầu; ghi log rõ |
| Promote lên GPU phụ tốn CPU (copy cỡ ô) | Ước lượng + đo; GPU của Qt luôn được ưu tiên |
| Một token chuyển đổi toàn cục → promote chậm khi nhiều luồng chờ | Giữ như hiện tại (an toàn); nếu cần, cho mỗi adapter một token ở bản sau |
| Ô phóng to trên GPU phụ | Đắt hơn; governor demote nếu quá tải; có thể ưu tiên kéo ô phóng to về GPU của Qt ở bản sau |

## 5. Quyết định bổ sung (chủ dự án, 2026-10-14)

1. Khi GPU của Qt và GPU phụ đều khoẻ: **luôn ưu tiên GPU của Qt**.
2. 4 luồng GPU lúc khởi động: **chỉ dùng GPU của Qt** (GPU phụ chỉ nhận luồng qua runtime promotion).
3. Phạm vi: **làm hết GĐ1–4**.
4. Làm trên nhánh mới `feature/gpu-multi-adapter` của player-plugin.
