# GPU multi-adapter Implementation Plan

> **Đã cũ (2026-10-27):** tài liệu này mô tả runtime governor / load monitor, đã bị gỡ ở commit 90f17bb và thay bằng allocator chọn GPU lúc mở luồng — xem `docs/superpowers/specs/2026-10-21-open-time-gpu-allocator-design.md`. Dòng log `[load-control] PROBE` nay là `[gpu-probe]`. Giữ lại làm lịch sử.

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Trên mọi máy, plugin tự khai thác hết GPU có sẵn để mở nhiều camera 4K30 nhất: Intel vẽ frame GPU bằng pixel shader thay `VideoProcessorBlt`, đo tải từng GPU (kể cả GPU chưa có luồng), governor promote luồng CPU lên GPU khoẻ (ưu tiên GPU của Qt, rồi GPU phụ), và app chạy Qt trên GPU decode mạnh nhất.

**Architecture:** Giữ nguyên governor hiện có (EMA, hysteresis, một token chuyển đổi, `GPU_INITIAL_STREAM_LIMIT`). `gpu_probe` liệt kê mọi adapter DXGI theo LUID và tách tải theo engine; `adapter_health` gom tín hiệu "fps sụp" từ các luồng; `backend_governor_claim` chọn adapter đích; `gpu_device_pool` tạo device decode trên đúng adapter; luồng trên GPU phụ thu nhỏ bằng VP của GPU đó và chỉ tải ảnh cỡ ô về RAM, đi tiếp đường software hiện có. Phía plugin, `Nv12Shader` vẽ slice NV12 của decoder vào texture BGRA mà `QRhiTexture::createFrom` đang bọc.

**Tech Stack:** C11 (core, MSVC 2022), C++17 (plugin), D3D11/DXGI 1.4/PDH/D3DKMT (gdi32), HLSL `vs_4_0`/`ps_4_0` biên dịch lúc build bằng `fxc.exe` (Windows SDK 10.0.26100.0), FFmpeg (submodule `3rdparty/FFmpeg`), Qt 6.11.1 msvc2022_64, PySide6 6.11.1 (`C:\source\video-management-system\env`), CTest.

**Spec:** [2026-10-14-gpu-multi-adapter-design.md](../specs/2026-10-14-gpu-multi-adapter-design.md) — bản 3 + mục 0 và mục 5 (quyết định của chủ dự án) là ràng buộc.
**Tham khảo (không chép file):** `C:\source\player-sample` — `present_shader.c/.h`, `hw_decode.c` (`new_frames_ctx`/`make_frames_ctx`), `gpu_manager.c`, `d3d_present.c`. Số đo gốc: `C:\tmp\vms_bench\report.md`.

## Global Constraints

- Nhánh `feature/gpu-multi-adapter`. **Không bao giờ stage `3rdparty/FFmpeg`** (submodule đang modified, không liên quan): luôn `git add <đường dẫn cụ thể>`, không `git add -A`/`.`.
- Build: `cmake --build build/windows --config Release --parallel 4`; test: `ctest --test-dir build/windows -C Release --output-on-failure` (generator "Visual Studio 17 2022", x64). Test cần GPU thật trả mã 77 khi không có phần cứng phù hợp (`SKIP_RETURN_CODE 77`).
- Ngưỡng governor **giữ nguyên** (`load_control_config.h`): promote khi decode EMA < 70 % và tức thời < 85 %, render EMA < 70 % và tức thời < 85 %, bộ nhớ < 0.80 và còn ≥ 256 MiB sau khi cộng ước lượng luồng (dự báo < 0.85); khoẻ liên tục 5000 ms; quan sát 5000 ms sau mỗi chuyển đổi; demote khi decode EMA > 90 % giữ 3000 ms, bộ nhớ > 0.90 giữ 2000 ms, khẩn cấp ≥ 0.95; EMA hằng số thời gian 3000 ms; mẫu quá 3000 ms là cũ; thử lại sau thất bại 30000 ms.
- `GPU_INITIAL_STREAM_LIMIT = 4`; **4 luồng GPU lúc mở luôn ở GPU của Qt** (5.2). GPU phụ chỉ nhận luồng qua runtime promotion.
- Promote chọn đích theo thứ tự: (a) GPU của Qt **của chính luồng đó** nếu khoẻ và decode được codec — **luôn ưu tiên khi khoẻ** (5.1); (b) GPU khoẻ khác có headroom lớn nhất `100 − max(decode_ema, render_ema)`. Demote luôn → CPU, xét tải đúng adapter đang chạy luồng; không chuyển GPU→GPU.
- Đường vẽ frame `PLAYER_PIX_D3D11_NV12`: `AUTO` = SHADER **iff** `VendorId == 0x8086`, ngược lại VP; ghi đè qua `VideoItem.renderPath` (`Auto`/`VideoProcessor`/`Shader`). Transfer PQ (SMPTE 2084) hoặc HLG (ARIB STD-B67) → VP cho frame đó. Pool không có `D3D11_BIND_SHADER_RESOURCE` → VP.
- Shader: SRV theo **từng slice** (Texture2DArray, ArraySize 1), ma trận BT.601/709/2020 × limited/full (cùng nguồn với `makeColorMatrix`; nguồn không khai báo: cao ≥ 720 → 709, ngược lại 601), lọc thu nhỏ tự chọn (tỉ lệ ≤ 2× → 1 mẫu, > 2× → 2 mẫu), kẹp uv vào vùng ảnh thật, unbind SRV/RTV/shader sau khi vẽ. Blob biên dịch sẵn lúc build — không phụ thuộc `d3dcompiler_47.dll` lúc chạy.
- Pool decode trên device của Qt: tự tạo trong `get_format`, kích thước = `avcodec_get_hw_frames_parameters` + 3 (mirror FFmpeg `ff_decode_get_hw_frames_ctx`), `BindFlags |= D3D11_BIND_SHADER_RESOURCE`; driver từ chối → tạo lại không cờ (luồng đó dùng VP), ghi `fallbackReason`.
- Bộ nhớ: GPU rời đọc segment LOCAL; iGPU đọc NON_LOCAL, budget NON_LOCAL = 0 → LOCAL. iGPU = `DedicatedVideoMemory < 512 MiB`.
- Tín hiệu fps sụp: luồng GPU có fps decode hoặc fps hiển thị < 90 % fps kỳ vọng liên tục ≥ 3000 ms; adapter "sụp" khi tỉ lệ luồng GPU sụp trên adapter ≥ 0.5 (hằng số mới — spec không định lượng, xem Rủi ro).
- `RenderClock`: một item đến hạn khi `now − last + interval/2 ≥ minGap`.
- Ước lượng bộ nhớ promote giữ `GPU_ESTIMATED_SURFACE_COUNT 32 × GPU_ESTIMATED_BYTES_PER_PIXEL 4`.
- `player_recommended_render_adapter()`: GPU có nhiều engine videodecode nhất, hoà → nhiều bộ nhớ khả dụng hơn; chỉ dùng số dò được, không bảng theo hãng. Máy 1 GPU: không đổi gì. Ghi đè được bằng cấu hình.
- Mỗi giai đoạn kết thúc bằng một task cổng đo; kết quả ghi vào `docs/gpu-multi-adapter-results.md`.

## Quy tắc khoá trên device của Qt (đọc trước GĐ1)

Hiện trạng đã kiểm tra trong code:

- `create_qt_device()` (`hw_decoder.c`) gói `ID3D11Device` của Qt vào một `AVHWDeviceContext` **mới cho mỗi `HwDecoder`**, bật `ID3D10Multithread::SetMultithreadProtected(TRUE)` trên immediate context của Qt, và để `lock` = NULL nên `av_hwdevice_ctx_init` cài mutex mặc định **riêng cho từng decoder**. FFmpeg (`ff_dxva2_lock`) chỉ khoá mutex đó. Render thread của Qt không khoá gì.
- `VideoProcessorBlt` hiện tại chạy trong `PlaneTexture::commitTextureOperations`, gọi từ `YuvShader::updateSampledImage` lúc `prepareRenderPass` — **trước** khi QRhi thực thi command list của frame (QRhi D3D11 ghi lệnh rồi mới `executeCommandBuffer` ở cuối frame). Nó chỉ dựa vào critical section theo-từng-lệnh của `SetMultithreadProtected`.
- Decode thread của FFmpeg chỉ gọi `ID3D11VideoContext` (DecoderBeginFrame/SubmitDecoderBuffers/EndFrame) và `CopySubresourceRegion`/`Map` khi transfer — không đụng IA/VS/PS/RS/OM.

**Quy tắc (bắt buộc cho `Nv12Shader::draw`):**

1. Chỉ vẽ trên render thread của scene graph (với `QQuickWidget` là GUI thread), **đúng chỗ blt đang chạy**: trong `PlaneTexture::commitTextureOperations`. Không vẽ từ thread khác, không vẽ trong `VideoItem`/`VideoNode`.
2. **Không** lấy lock của `AVD3D11VADeviceContext` (lock theo decoder, không loại trừ được gì và tạo nguy cơ đảo thứ tự khoá với critical section multithread của D3D). Không `Flush`, không `Map` trên immediate context của Qt.
3. Không dựa vào state QRhi để lại: tự đặt đủ IA (topology, layout NULL), VS/PS, CB, sampler, SRV, RS/blend/depth = NULL (mặc định), viewport, RTV. Trước khi trả về **unbind** mọi thứ đã bind: `PSSetShaderResources(0,2,NULL)`, `PSSetSamplers(0,1,NULL)`, `PSSetConstantBuffers(0,1,NULL)`, `VSSetShader/PSSetShader(NULL)`, `OMSetRenderTargets(0,NULL,NULL)`. Không cần save/restore: QRhi đặt lại toàn bộ pipeline state khi thực thi command buffer của nó, và texture đích không còn là RTV khi QRhi bind nó làm SRV.
4. Slice đang vẽ được giữ sống bởi `PlayerFrame` mà `YuvMaterial::m_pendingFrame` giữ tới `setFrame` kế tiếp — không có tái sử dụng surface khi đang sample.
5. Device decode của GPU phụ (GĐ3) **là của plugin**, một `AVHWDeviceContext` dùng chung cho mọi player trên adapter đó: mọi lệnh immediate-context của đường tải về (VP blt, `CopyResource`, `Map`/`Unmap`) chạy trên decode thread **trong** `hwctx->lock/unlock` của context đó.

## Review Focus

1. **GPU thứ hai không có instance PDH nào** (chưa process nào dùng, không màn hình) bị coi là "unknown" → `block_open` → **tạm dừng cả 4 luồng GPU lúc mở** trên GPU của Qt. Kỳ vọng: không có instance = rảnh (0 %), hợp lệ; chỉ adapter của Qt mới chặn mở ban đầu. Test: `no_instances_is_idle` (Task 8) + `idle_secondary_does_not_pause_initial_open` (Task 13).
2. **Shader để lại state trên immediate context của Qt** → ô đen/nhấp nháy, debug layer báo RTV/SRV hazard khi ô shader, ô VP và ô software trộn trong cùng frame. Kỳ vọng: sau `draw()` mọi slot đã dùng đều NULL. Test: `draw_unbinds_state` (Task 5).
3. **Camera đổi độ phân giải (main/sub stream) → pool decoder tạo lại**, SRV cache còn trỏ texture cũ (ABA địa chỉ) → crash hoặc hình rác. Kỳ vọng: SRV cache giữ AddRef và nhận ra texture mới. Test: `srv_cache_follows_texture_replacement` (Task 5).
4. **Ô bị ẩn, thu nhỏ, hoặc `maxRenderFps` < fps nguồn** bị đếm là "fps sụp" → governor demote hàng loạt. Kỳ vọng: ô ẩn bị loại khỏi phép đo; fps kỳ vọng = min(fps nguồn, giới hạn hiển thị). Test: `capped_and_hidden_streams_never_collapse` (Task 10).
5. **Zoom Detail / ô phóng to trên luồng GPU phụ**: ảnh tải về quá nhỏ → mờ, hoặc crop sai vùng. Kỳ vọng: kích thước tải về = cỡ ô ÷ `view.size` (chặn bởi nguồn), crop vẫn do `output_scaler` làm trên CPU. Test: `download_size_grows_with_zoom` (Task 15).

---

## File Structure

| File | Trách nhiệm |
|---|---|
| `plugin/render/renderpacing.h` (mới) | Hàm thuần `renderDue()` — luật nhịp của `RenderClock` |
| `plugin/render/renderclock.cpp` | Dùng `renderDue()` |
| `plugin/shaders/nv12_present.hlsl` (mới) | VS full-screen triangle + PS NV12→BGRA (taps, clamp, matrix) |
| `plugin/render/nv12shader.h/.cpp` (mới) | Device objects, SRV cache theo slice, `draw()`, `choosePresentPath()` — không phụ thuộc Qt |
| `plugin/render/planetexture.*`, `yuvmaterial.*`, `videonode.*`, `qml/videoitem.*` | Chọn đường vẽ, property `renderPath`/`presentPath`, đặt colour space cho VP |
| `core/player/include/player.h`, `player_types.h` | `player_frame_color`, `player_set_display_rate_hint`, `player_recommended_render_adapter`, `player_render_adapter_dxgi_index` |
| `core/player/src/decode/hw_decoder.c/.h` | Pool có SRV bind, adapter đích, đường GPU phụ |
| `core/player/src/decode/gpu_counters.c/.h` (mới) | Thuần: phân loại instance PDH theo engine, chọn segment bộ nhớ, chọn adapter cho Qt |
| `core/player/src/decode/gpu_probe.c/.h`, `gpu_probe_none.c` | Liệt kê mọi adapter, thông tin adapter, mẫu theo engine |
| `core/player/src/decode/adapter_health.c/.h` (mới) | Tín hiệu fps sụp theo luồng → theo adapter |
| `core/player/src/decode/backend_governor.c/.h` | Chọn adapter đích, adapter của Qt, tín hiệu sụp |
| `core/player/src/decode/gpu_device_pool.c/.h` (mới) | Device D3D11 + `AVHWDeviceContext` theo LUID, mask hỗ trợ codec |
| `core/player/src/decode/secondary_scaler.c/.h` (mới) | VP thu nhỏ NV12 trên GPU phụ + staging → frame NV12 RAM |
| `core/player/src/output/output_scaler.c/.h` | `output_download_size()` |
| `core/player/src/engine/player_video.c` | Nối claim → adapter đích, cửa sổ fps |
| `python/player_plugin/render_adapter.py` (mới), `app/main.py` | Chọn adapter cho Qt trước khi tạo `QApplication` |
| `tools/gpu_bench/` (mới) | Harness cổng đo (port từ `C:\tmp\vms_bench`) |
| `docs/gpu-multi-adapter-results.md` (mới), `docs/runtime-gpu-governor.md` | Kết quả cổng đo, mô tả governor đa GPU |

---

## GĐ1 — Shader cho Intel + sửa RenderClock

### Task 1: RenderClock dung sai nửa chu kỳ

**Files:**
- Create: `plugin/render/renderpacing.h`, `tests/test_render_pacing.cpp`
- Modify: `plugin/render/renderclock.cpp:56-68`, `plugin/CMakeLists.txt` (test target)

**Interfaces:**
- Produces: `inline bool renderDue(qint64 nowMs, qint64 lastMs, int maxFps, int timerIntervalMs)` — true khi `now − last + timerIntervalMs/2 ≥ 1000/maxFps`; `lastMs == 0` luôn đến hạn.

- [ ] **Step 1: Viết test** — `tests/test_render_pacing.cpp` (chỉ Qt6::Core), mô phỏng timer có jitter:

```cpp
// tick_30_with_jitter: interval 33, ticks at 33k + {-2,+2,-1,+1,...}, 10 s
CHECK(countRenders(30, 33, jitter, 10000) >= 295);   // trước: ~210
// fast_timer_does_not_overrun: fastest item 60 fps (interval 16), item 30 fps
CHECK(countRenders(30, 16, jitter, 10000) <= 305 && countRenders(30, 16, jitter, 10000) >= 295);
CHECK(renderDue(0, 0, 30, 33));
```

- [ ] **Step 2: Chạy, kỳ vọng FAIL** — `ctest --test-dir build/windows -C Release -R test_render_pacing --output-on-failure` → build lỗi "renderpacing.h not found".
- [ ] **Step 3: Implement** `renderDue()` và dùng trong `RenderClock::tick()` với `m_timer.interval()`. Không đổi `retune()`.
- [ ] **Step 4: Chạy lại** → PASS.
- [ ] **Step 5: Commit**

```bash
git add plugin/render/renderpacing.h plugin/render/renderclock.cpp plugin/CMakeLists.txt tests/test_render_pacing.cpp
git commit -m "fix(render): half-interval tolerance so maxRenderFps=30 renders ~30 fps

Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>"
```

### Task 2: Thông tin màu của frame + VP đặt colour space

**Files:**
- Modify: `core/player/include/player_types.h`, `core/player/include/player.h`, `core/player/src/output/frame_slot.c`, `plugin/render/yuvmaterial.cpp` (`makeColorMatrix` nhận `PlayerFrameColor`), `plugin/render/planetexture.cpp` (VP stream/output colour space)
- Test: `tests/test_frame_slot.c`

**Interfaces:**
- Produces (thêm, không đổi `PlayerFrameInfo` để giữ ABI):

```c
typedef enum PlayerColorMatrix { PLAYER_MATRIX_BT601 = 0, PLAYER_MATRIX_BT709, PLAYER_MATRIX_BT2020 } PlayerColorMatrix;
typedef enum PlayerTransfer { PLAYER_TRANSFER_SDR = 0, PLAYER_TRANSFER_PQ, PLAYER_TRANSFER_HLG } PlayerTransfer;
typedef struct PlayerFrameColor { PlayerColorMatrix matrix; PlayerColorRange range; PlayerTransfer transfer; } PlayerFrameColor;
PLAYER_API void player_frame_color(const PlayerFrame *frame, PlayerFrameColor *out);
```
- Luật: `AVCOL_SPC_BT709`→709; `BT470BG/SMPTE170M/FCC`→601; `BT2020_NCL/CL`→2020; không khai báo → cao ≥ 720 ? 709 : 601. `AVCOL_TRC_SMPTE2084`→PQ, `ARIB_STD_B67`→HLG. `QMatrix4x4 makeColorMatrix(const PlayerFrameColor &c)` thêm hệ số BT.2020 (Kr 0.2627, Kb 0.0593) limited/full.

- [ ] **Step 1: Test** trong `test_frame_slot.c`: `test_frame_color_tags` — publish frame 3840×2160 `colorspace=BT2020_NCL, trc=SMPTE2084` → `matrix==PLAYER_MATRIX_BT2020 && transfer==PLAYER_TRANSFER_PQ`; frame 1920×1080 không khai báo → 709/SDR; 720×576 không khai báo → 601; `color_range=JPEG` → `PLAYER_RANGE_FULL`.
- [ ] **Step 2: Chạy** `-R test_frame_slot` → FAIL (link: `player_frame_color` chưa có).
- [ ] **Step 3: Implement** — lưu `colorspace`/`color_trc` vào `PlayerFrame` lúc `frame_slot_publish`. Trong `PlaneTexture` (VP): gọi `ID3D11VideoContext1::VideoProcessorSetStreamColorSpace1` với `DXGI_COLOR_SPACE_YCBCR_{STUDIO|FULL}_G22_LEFT_P{601|709|2020}` và `VideoProcessorSetOutputColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709)`; thiếu `ID3D11VideoContext1` → `VideoProcessorSetStreamColorSpace` (YCbCr_Matrix, Nominal_Range). Lý do: hiện VP không đặt colour space → driver mặc định BT.601, nên so màu shader-vs-VP ở cổng GĐ1 sẽ sai với nguồn 709.
- [ ] **Step 4: Chạy** → PASS; build plugin xanh.
- [ ] **Step 5: Commit** `feat(color): expose frame colour tags; video processor uses the stream colour space` + Co-Authored-By.

### Task 3: HLSL biên dịch lúc build

**Files:**
- Create: `plugin/shaders/nv12_present.hlsl`
- Modify: `plugin/CMakeLists.txt`

**Interfaces:**
- Produces: header sinh ra `${CMAKE_CURRENT_BINARY_DIR}/generated/nv12_present_vs.h` (`g_nv12_present_vs[]`) và `nv12_present_ps.h` (`g_nv12_present_ps[]`), thư mục này nằm trong include path của `playerqml` và test của Task 5.
- HLSL: `Texture2DArray<float> texY : t0`, `Texture2DArray<float2> texC : t1`, `SamplerState smp : s0` (linear, clamp), `cbuffer CB : b0 { float4x4 yuvToRgb; float4 srcRect; /* uv x,y,w,h trong texture */ float4 uvClampY; float4 uvClampC; float2 texel; int taps; }`. VS: full-screen triangle từ `SV_VertexID`. PS: `taps==1` một mẫu; `taps==2` hai mẫu lệch ±¼ texel nguồn theo trục thu nhỏ mạnh hơn; mọi uv `clamp` vào `uvClamp*` (nửa texel bên trong vùng ảnh thật) trước khi sample.

- [ ] **Step 1: CMake** — `find_program(PLAYER_FXC fxc HINTS "$ENV{WindowsSdkVerBinPath}/x64" "C:/Program Files (x86)/Windows Kits/10/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64")`; WIN32 + plugin mà không thấy → `FATAL_ERROR`. Hai `add_custom_command`: `fxc /nologo /T vs_4_0 /E vs /O3 /Vn g_nv12_present_vs /Fh <out>` và tương tự `ps_4_0`/`ps`; `DEPENDS` file `.hlsl`.
- [ ] **Step 2: Build** `cmake --build build/windows --config Release --target playerqml` → kỳ vọng 2 header sinh ra, không warning X3xxx. (Đã kiểm: `C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe` có trên máy.)
- [ ] **Step 3: Commit** `build(plugin): compile NV12 present HLSL with fxc at build time` + Co-Authored-By.

### Task 4: Pool decode trên device của Qt có `SHADER_RESOURCE`

**Files:**
- Modify: `core/player/src/decode/hw_decoder.c` (`select_format`), `hw_decoder.h`
- Test: `tests/test_hw_decoder.c`

**Interfaces:**
- Produces: `int hw_decoder_pool_has_srv(HwDecoder *hw)` (1/0, cho log + chẩn đoán); test hook nội bộ `void hw_decoder_debug_refuse_srv_pool(int refuse)` (không export, chỉ dùng từ test `PLAYER_STATIC`).
- Render side không cần API: `PlaneTexture` đọc `D3D11_TEXTURE2D_DESC::BindFlags` của texture input.

- [ ] **Step 1: Test** (`#ifdef _WIN32`, tạo `ID3D11Device` phần cứng với `VIDEO_SUPPORT`; không có → bỏ qua phần này, in "SKIP"):
  - `test_qt_pool_has_srv_bind`: `hw_decoder_set_d3d11_device(hw, dev)`, configure H.264 640×360, `get_format({D3D11, YUV420P})` → `context->hw_frames_ctx != NULL`; `((AVD3D11VAFramesContext*)fc->hwctx)->BindFlags & D3D11_BIND_SHADER_RESOURCE` và `& D3D11_BIND_DECODER`; `fc->initial_pool_size == params_size + 3` (params lấy bằng `avcodec_get_hw_frames_parameters` riêng trong test).
  - `test_srv_refusal_falls_back_to_decoder_pool`: `hw_decoder_debug_refuse_srv_pool(1)` → vẫn trả `AV_PIX_FMT_D3D11`, `BindFlags` không có SRV, `hw_decoder_pool_has_srv(hw)==0`, `hw_decoder_fallback_reason` chứa `"shader-resource pool refused"`.
- [ ] **Step 2: Chạy** `-R test_hw_decoder` → FAIL (`hw_frames_ctx == NULL`).
- [ ] **Step 3: Implement** `static int make_frames_ctx(AVCodecContext *ctx, enum AVPixelFormat fmt, int srv)` — đúng thuật toán `new_frames_ctx`/`make_frames_ctx` của player-sample: `avcodec_get_hw_frames_parameters` → `initial_pool_size += 3` nếu khác 0 → `BindFlags |= SHADER_RESOURCE` → `av_hwframe_ctx_init`; lỗi → thử lại `srv=0`; lỗi nữa → để FFmpeg tự tạo (trả `fmt`, không set `hw_frames_ctx`). Chỉ áp dụng khi `configured_backend == D3D11VA_QT`; gọi lại ở mọi lần `get_format` (đổi độ phân giải). Lý do của `srv` luôn bật trên device Qt (cả NVIDIA): player-sample đo không tốn bộ nhớ, và cho phép ghi đè `renderPath=Shader` để chẩn đoán.
- [ ] **Step 4: Chạy** → PASS.
- [ ] **Step 5: Commit** `feat(hwdecode): Qt-device decoder pool with shader-resource bind and fallback` + Co-Authored-By.

### Task 5: `Nv12Shader` — port present_shader sang C++

**Files:**
- Create: `plugin/render/nv12shader.h`, `plugin/render/nv12shader.cpp`, `tests/test_nv12_shader.cpp`
- Modify: `plugin/CMakeLists.txt` (thêm nguồn vào `playerqml`; target `test_nv12_shader` link `d3d11 dxgi`, không Qt; `SKIP_RETURN_CODE 77`)

**Interfaces:**
- Consumes: header blob của Task 3; `PlayerFrameColor` của Task 2.
- Produces:

```cpp
enum class PresentPath { VideoProcessor, Shader };
enum class RenderPathSetting { Auto = 0, VideoProcessor = 1, Shader = 2 };
PresentPath choosePresentPath(RenderPathSetting s, unsigned vendorId, bool inputHasSrv, PlayerTransfer t);
int  pickTaps(double scale);                          // scale ≤ 2 → 1, > 2 → 2
class Nv12Shader {
public:
  static Nv12Shader *create(ID3D11Device *dev);       // nullptr + log khi lỗi
  ~Nv12Shader();
  // Vẽ slice `slice` của `input` (NV12 array) vào `rtv` (w×h). src: vùng nguồn tính theo pixel
  // (rỗng = cả ảnh thật), picture: kích thước ảnh thật (≤ texture). Theo "Quy tắc khoá".
  bool draw(ID3D11DeviceContext *ctx, ID3D11RenderTargetView *rtv, int w, int h,
            ID3D11Texture2D *input, unsigned slice, QSizeLike picture, RectLike src,
            const PlayerFrameColor &color);
  int lastTaps() const;
};
```
(`QSizeLike`/`RectLike` = struct `{int w,h}` / `{int x,y,w,h}` tự định nghĩa để file không phụ thuộc Qt.)

- Luật `choosePresentPath`: transfer PQ/HLG → VP; `!inputHasSrv` → VP; `Shader` → Shader; `VideoProcessor` → VP; `Auto` → `vendorId == 0x8086 ? Shader : VP`.
- SRV cache: map nhỏ (≤ 64 mục) khoá `(texture, slice)`, **giữ `AddRef` trên texture**; khi `input` khác texture đang cache → release toàn bộ cache cũ trước khi tạo mới.

- [ ] **Step 1: Test** (device phần cứng, không có → WARP; WARP không tạo được NV12 SRV → `return 77`):
  - `choose_path_table`: `(Auto,0x8086,true,SDR)→Shader`, `(Auto,0x10DE,true,SDR)→VP`, `(Auto,0x8086,false,SDR)→VP`, `(Auto,0x8086,true,PQ)→VP`, `(Shader,0x10DE,true,HLG)→VP`, `(VideoProcessor,0x8086,true,SDR)→VP`, `(Shader,0x1002,true,SDR)→Shader`.
  - `pick_taps`: `pickTaps(1.0)==1`, `pickTaps(2.0)==1`, `pickTaps(2.01)==2`, `pickTaps(8.0)==2`.
  - `colors_match_cpu_reference`: NV12 array 2 slice 64×48, slice 1 là các khối màu (Y/U/V cố định); vẽ vào BGRA 64×36 với `picture={64,36}`, BT.709 limited → đọc lại qua staging, mọi pixel giữa khối lệch ≤ 2/255 so với công thức CPU từ cùng ma trận.
  - `uv_clamp_ignores_padding`: hàng 36..47 của texture điền Y=255, U=V=255; vẽ 16×9 (thu nhỏ 4×, 2 taps) → hàng cuối không sáng hơn khối màu thật > 2/255.
  - `draw_unbinds_state`: sau `draw()`: `PSGetShaderResources(0,2)` cả hai NULL, `OMGetRenderTargets` NULL, `PSGetShader`/`VSGetShader` NULL, `PSGetSamplers(0,1)` NULL.
  - `srv_cache_follows_texture_replacement`: vẽ từ texture A (màu đỏ), `Release` A, tạo B (màu xanh, cùng desc) → vẽ ra xanh; lặp 50 lần không rò (đếm `AddRef/Release` qua `Release()` trả về 0 khi test giải phóng).
  - `zoom_source_rect`: `src={32,0,32,36}` trên ảnh nửa trái đỏ / nửa phải xanh → toàn bộ output xanh.
- [ ] **Step 2: Chạy** `-R test_nv12_shader` → FAIL (chưa có `nv12shader.h`).
- [ ] **Step 3: Implement** `Nv12Shader` theo `present_shader.c` (VS/PS từ blob, sampler linear clamp, CB dynamic `Map(WRITE_DISCARD)` — CB là buffer của mình, không phải immediate-context Map trên tài nguyên Qt chia sẻ nên không vi phạm quy tắc 2), viewport = RTV, `Draw(3,0)`, unbind theo Quy tắc khoá. Ma trận màu dùng chung với `makeColorMatrix` (tách hàm sang `render/colormatrix.h` để cả hai dùng).
- [ ] **Step 4: Chạy** → PASS (hoặc 77 trên máy không có GPU — CI ghi "skipped").
- [ ] **Step 5: Commit** `feat(render): NV12 pixel-shader present (per-slice SRV, adaptive taps, uv clamp, unbind)` + Co-Authored-By.

### Task 6: Nối shader vào `PlaneTexture` + `VideoItem.renderPath`

**Files:**
- Modify: `plugin/render/planetexture.h/.cpp`, `plugin/render/yuvmaterial.h/.cpp`, `plugin/render/videonode.h/.cpp`, `plugin/qml/videoitem.h/.cpp`
- Test: `tests/test_qml_shutdown.py`-style offscreen không vẽ được D3D11 → test tự động là `test_nv12_shader` + kiểm thủ công ở Task 7; thêm test QML property: `tests/test_render_path_property.py`

**Interfaces:**
- Consumes: `choosePresentPath`, `Nv12Shader` (Task 5), `player_frame_color` (Task 2).
- Produces:
  - `VideoItem`: `Q_PROPERTY(RenderPath renderPath READ renderPath WRITE setRenderPath NOTIFY renderPathChanged)` với `enum RenderPath { RenderAuto = 0, RenderVideoProcessor = 1, RenderShader = 2 }`; `Q_PROPERTY(QString presentPath READ presentPath NOTIFY presentPathChanged)` = `"shader"`, `"vp"` hoặc `""` (frame không phải D3D11).
  - Giá trị `presentPath` (quyết định fix round 1): `"shader"` | `"vp"` | `"software"` (frame CPU) | `""` (chưa có frame); thêm `presentFallbackReason` (chỉ khác rỗng khi muốn shader mà VP vẽ).
  - `PlaneTexture::setNativeNv12(void *texture, unsigned slice, const QSize &source, const QSize &output, const PlayerFrameColor &color, RenderPathSetting setting)`; `PresentPath PlaneTexture::lastPresentPath() const`.
  - `VideoNode::setRenderPath(RenderPathSetting)`; render thread đọc giá trị `renderPath` do GUI thread ghi bằng `std::atomic<int>` (cùng kiểu `m_d3d11Device`).

- [ ] **Step 1: Test** `tests/test_render_path_property.py` (offscreen, `QSG_RHI_BACKEND=software`, dùng SDK đã install): tạo `VideoItem`, `renderPath` mặc định `0`; đặt `2` → `renderPathChanged` phát một lần; đặt giá trị ngoài 0..2 → giữ nguyên; `presentPath == ""` khi chưa có frame.
- [ ] **Step 2: Chạy** `python -B tests/test_render_path_property.py` → FAIL (không có property).
- [ ] **Step 3: Implement** — `commitTextureOperations` nhánh native:
  - Lần đầu (hoặc khi output size đổi): tạo texture BGRA `RENDER_TARGET|SHADER_RESOURCE` như hiện tại + RTV; `createFrom` không đổi. Vendor lấy một lần từ `device → IDXGIDevice → GetAdapter → GetDesc`.
  - `inputHasSrv` = `input->GetDesc().BindFlags & D3D11_BIND_SHADER_RESOURCE`.
  - Shader: `Nv12Shader::draw` với `immediate context` của device. `draw` thất bại → log một lần, chuyển texture này sang VP vĩnh viễn (lazy tạo VP objects). Frame PQ/HLG: VP cho frame đó, giữ shader.
  - VP objects và shader objects tạo **lười** — ô Intel không bao giờ tạo `ID3D11VideoProcessor`.
  - `presentPath` báo lên GUI thread qua `QMetaObject::invokeMethod(Qt::QueuedConnection)` chỉ khi đổi.
- [ ] **Step 4: Chạy** test Python → PASS; `test_nv12_shader` vẫn PASS; mở `app/harness.py` trên Intel với `QT_D3D_ADAPTER_INDEX` trỏ Intel: `presentPath == "shader"`, hình đúng màu; `renderPath: VideoItem.RenderVideoProcessor` → `"vp"`.
- [ ] **Step 5: Commit** `feat(render): shader present for Intel D3D11 frames, renderPath override` + Co-Authored-By.

### Task 7: Cổng đo GĐ1

**Files:**
- Create: `tools/gpu_bench/bench.py`, `tools/gpu_bench/grid.qml`, `tools/gpu_bench/adapters.py`, `tools/gpu_bench/run.ps1`, `tools/gpu_bench/color_diff.py`, `docs/gpu-multi-adapter-results.md`

**Interfaces:**
- Port từ `C:\tmp\vms_bench\bench.py` + `grid.qml` (nhỏ, ~140 dòng), sửa: SDK lấy từ `PLAYER_PLUGIN_SDK` (mặc định `dist/player-plugin`); **không** hardcode LUID — `adapters.py` liệt kê DXGI bằng `ctypes` (`CreateDXGIFactory1` → `EnumAdapters1`/`GetDesc1`) và in `index, vendor, LUID, name`; `run.ps1 -Vendor intel|nvidia` đặt `QT_D3D_ADAPTER_INDEX` theo vendor ngay trước khi chạy (thứ tự DXGI đổi theo màn hình chính). Thêm env `BENCH_RENDER_PATH` (0/1/2) → `renderPath` của mọi ô; JSON ghi `presentPath` từng ô; SUMMARY in engine theo **từng LUID** (decode/3d/videoprocessing/copy).
- `color_diff.py`: clip thanh màu `ffmpeg -f lavfi -i smptehdbars=size=3840x2160:rate=30 -t 20 -c:v libx265 -pix_fmt yuv420p bars_4k30.mp4`, 1 ô 800×500, pause tại 2.0 s, `grabWindow()` với `renderPath` VP rồi Shader → in p99 |Δ| theo kênh.

- [ ] **Step 1: Đo Intel** (`run.ps1 -Vendor intel`, `HARDWARE_ONLY`, `BENCH_MAXFPS=30`, N=4): cửa sổ 1600×1000 (ô 800×500) và 1200×666 (ô 400×333).
  Kỳ vọng: Intel `videoprocessing` ≈ 0 % (≤ 2), mọi ô `cell_display_fps_min ≥ 29`, `presentPath` toàn `"shader"`; ô 400×333 không còn sụp (so `report.md` §3: 12.8/13.6).
- [ ] **Step 2: Màu** `color_diff.py` → p99 |Δ| ≤ 6/255 mọi kênh.
- [ ] **Step 3: NVIDIA** (`-Vendor nvidia`, N=4/8/16 như `report.md` §5) → `presentPath "vp"`, ô fps min ≥ 29, VDec ~74 % ± 5 — không đổi so với báo cáo.
- [ ] **Step 4: RenderClock** N=1 `BENCH_MAXFPS=30` → ô ≈ 30 fps (trước: ~21).
- [ ] **Step 5: Ghi kết quả** bảng số vào `docs/gpu-multi-adapter-results.md` § GĐ1 (đạt/không đạt từng tiêu chí). Không đạt → dừng, không sang GĐ2.
- [ ] **Step 6: Commit** `test(bench): GPU bench harness and stage 1 gate results` + Co-Authored-By.

---

## GĐ2 — Đo tải từng GPU

### Task 8: `gpu_counters` — phân loại engine và chọn segment bộ nhớ (thuần)

**Files:**
- Create: `core/player/src/decode/gpu_counters.h`, `gpu_counters.c`, `tests/test_gpu_counters.c`
- Modify: `CMakeLists.txt` (test), `core/player/CMakeLists.txt` (nguồn, WIN32)

**Interfaces:**
- Produces:

```c
typedef struct GpuCounterItem { const wchar_t *name; double value; int valid; } GpuCounterItem;
typedef struct GpuEngineLoad { double decode, render3d, vp, copy; int matched, malformed; } GpuEngineLoad;
/* name so khớp không phân biệt hoa thường; cộng các process trong CÙNG engine vật lý
 * (phys,eng), rồi lấy engine bận nhất mỗi loại. 3d và compute gộp vào render3d. */
void gpu_counters_classify(const GpuCounterItem *items, int n, uint32_t luid_low,
                           int32_t luid_high, GpuEngineLoad *out);
typedef struct GpuMemorySegment { uint64_t budget, usage; } GpuMemorySegment;
void gpu_memory_pick(int integrated, GpuMemorySegment local, GpuMemorySegment non_local,
                     double *used_mib, double *budget_mib);
```

- [ ] **Step 1: Test** `test_gpu_counters.c`:
  - `split_engines`: các instance `pid_1_luid_0x00000000_0x0000b0ad_phys_0_eng_3_engtype_VideoDecode` 30 + cùng engine pid 2 = 20, `eng_4 videodecode` 10, `eng_0 3D` 40, `eng_5 VideoProcessing` 45, `eng_2 Copy` 5, `eng_1 Compute` 60 → `decode==50`, `render3d==60`, `vp==45`, `copy==5`.
  - `other_luid_ignored`: instance của LUID khác không ảnh hưởng.
  - `no_instances_is_idle`: n = 0 hoặc không instance khớp → mọi trường 0, `matched==0`, `malformed==0`.
  - `malformed_flagged`: thiếu `_phys_` → `malformed==1`.
  - `invalid_value_skipped`: `valid=0` hoặc giá trị NaN/âm bị bỏ.
  - `igpu_memory`: `integrated=1, local{8 GiB,1 GiB}, non_local{6 GiB,2 GiB}` → budget 6144, used 2048; `integrated=1, non_local.budget=0` → dùng local; `integrated=0` → luôn local.
- [ ] **Step 2: Chạy** `-R test_gpu_counters` → FAIL (chưa có file).
- [ ] **Step 3: Implement** — chuyển vòng lặp phân loại khỏi `gpu_probe_poll` (giữ đúng luật "cộng trong cùng engine vật lý, lấy engine bận nhất"), không sửa chuỗi tại chỗ (copy lowercase vào buffer cục bộ 256 wchar).
- [ ] **Step 4: Chạy** → PASS.
- [ ] **Step 5: Commit** `refactor(gpu-probe): pure per-engine counter classification and memory segment choice` + Co-Authored-By.

### Task 9: `gpu_probe` liệt kê mọi adapter

**Files:**
- Modify: `core/player/src/decode/gpu_probe.h/.c`, `gpu_probe_none.c`, `load_monitor.c` (log), `core/player/CMakeLists.txt` (link `gdi32`)
- Create: `tests/test_gpu_probe.c`

**Interfaces:**
- Consumes: Task 8.
- Produces:

```c
typedef struct GpuSample {               /* 6 trường đầu giữ nguyên thứ tự */
  int valid; int64_t at_ms;
  double decode_pct, render_pct, used_mib, budget_mib;  /* render_pct = max(render3d, vp) */
  double render3d_pct, vp_pct, copy_pct;
  int fps_collapse;                      /* do load_monitor điền (Task 10) */
} GpuSample;
typedef struct GpuAdapterInfo {
  uint32_t luid_low; int32_t luid_high; unsigned vendor_id, device_id;
  double dedicated_mib, shared_mib; int integrated, decode_engines, outputs;
  char name[128];                        /* UTF-8 */
} GpuAdapterInfo;
int  gpu_probe_enumerate(void);                     /* idempotent, an toàn đa luồng; trả số adapter */
int  gpu_probe_adapter_info(int adapter, GpuAdapterInfo *out);
int  gpu_probe_adapter_dxgi(int adapter, void **dxgi_adapter1);   /* AddRef */
int  gpu_probe_find_luid(uint32_t luid_low, int32_t luid_high);    /* -1 nếu không có */
int  gpu_probe_attach(void *device);   /* giữ: map device → index đã liệt kê */
```
- Index = thứ tự **lần đầu thấy** LUID trong process (append-only), không phải index DXGI. Bỏ `DXGI_ADAPTER_FLAG_SOFTWARE` và VendorId `0x1414`. `decode_engines` = số node `DXGK_ENGINE_TYPE_VIDEO_DECODE` qua `D3DKMTOpenAdapterFromLuid` + `D3DKMTQueryAdapterInfo(KMTQAITYPE_NODEMETADATA)` cho node 0..63 tới khi lỗi; lỗi D3DKMT → 0 (không chặn gì). `outputs` = số `EnumOutputs`.
- **Hợp lệ:** `valid = have && !malformed && budget > 0` — **không** còn đòi `seen` (adapter không có instance PDH = rảnh).

- [ ] **Step 1: Test** `test_gpu_probe.c` (cần ≥ 1 GPU phần cứng, không có → 77):
  - `enumerates_without_attach`: `gpu_probe_enumerate() >= 1`; mỗi index có `vendor_id != 0x1414`, `budget` qua poll > 0.
  - `attach_maps_to_enumerated_index`: tạo device trên adapter DXGI 0 → `gpu_probe_attach(dev) == gpu_probe_find_luid(luid)`; gọi lại cho cùng LUID → cùng index, số adapter không tăng.
  - `poll_gives_valid_sample_for_unused_adapter`: `gpu_probe_poll()` hai lần (baseline PDH) → mọi adapter `valid==1` kể cả adapter chưa có device nào của test; `render_pct == max(render3d_pct, vp_pct)`.
  - `igpu_budget_sane`: adapter `integrated` có `budget_mib > 1024`.
- [ ] **Step 2: Chạy** `-R test_gpu_probe` → FAIL.
- [ ] **Step 3: Implement** — `gpu_probe_enumerate` dùng `CreateDXGIFactory1` + `EnumAdapters1`; `gpu_probe_poll` gọi `enumerate` ở lần đầu, đọc bộ nhớ qua `gpu_memory_pick`. Log `[load-control] PROBE adapter=%d luid=0x%08x:%08x vendor=0x%04x igpu=%d vdec_engines=%d name=%s` một lần mỗi adapter; dòng định kỳ thêm `render3d=%.1f vp=%.1f copy=%.1f`.
- [ ] **Step 4: Chạy** test mới + `test_backend_governor`, `test_hw_decoder` → PASS.
- [ ] **Step 5: Commit** `feat(gpu-probe): sample every adapter by LUID, split engines, iGPU shared memory` + Co-Authored-By.

### Task 10: Tín hiệu "fps sụp"

**Files:**
- Create: `core/player/src/decode/adapter_health.h/.c`, `tests/test_adapter_health.c`
- Modify: `core/player/include/player.h`, `core/player/src/output/frame_slot.c/.h` (đếm acquire), `core/player/src/engine/player_video.c` (cửa sổ 1 s), `core/player/src/engine/player_private.h`, `core/player/src/decode/load_monitor.c`, `core/player/src/decode/backend_governor.c`, `core/player/src/decode/load_control_config.h`, `plugin/playback/playerhandle.h/.cpp`, `plugin/qml/videoitem.cpp`
- Test: `tests/test_adapter_health.c`, `tests/test_backend_governor.c`

**Interfaces:**
- Produces:

```c
/* load_control_config.h */
#define GPU_FPS_WINDOW_MS                 1000
#define GPU_FPS_COLLAPSE_RATIO            0.90
#define GPU_FPS_COLLAPSE_HOLD_MS          3000
#define GPU_FPS_COLLAPSE_STREAM_RATIO     0.50
/* player.h: giới hạn hiển thị của ô; <= 0 = ô không hiển thị (loại khỏi phép đo) */
PLAYER_API void player_set_display_rate_hint(Player *player, double max_fps);
/* adapter_health.h */
typedef struct FpsWindow { int64_t below_since; } FpsWindow;
/* -1 loại trừ, 0 ổn, 1 sụp. expected = min(source_fps, display_cap); source_fps <= 0 → dùng decode_fps */
int  fps_collapse_step(FpsWindow *w, double decode_fps, double shown_fps,
                       double source_fps, double display_cap, int64_t now);
void adapter_health_update(const void *stream, int adapter, int state, int64_t now); /* state -1 = rời */
int  adapter_health_collapsed(int adapter, int64_t now);  /* mục > 3000 ms không cập nhật bị bỏ */
void adapter_health_reset(void);
uint64_t frame_slot_acquired(FrameSlot *slot);            /* tổng số lần renderer lấy frame */
```
- Luật luồng: sụp khi `decode_fps < 0.9·source` **hoặc** `shown_fps < 0.9·expected`, liên tục ≥ 3000 ms. Luật adapter: `collapsed_streams / fresh_gpu_streams ≥ 0.5` và ≥ 1 luồng.
- Governor: `Load.collapse_hot` = mốc đầu tiên thấy `fps_collapse` **sau `completed`**; `down |= collapse_hot && now − collapse_hot ≥ GPU_FPS_COLLAPSE_HOLD_MS`; `fps_collapse` cũng bật `block_open` và chặn promote lên adapter đó.

- [ ] **Step 1: Test** `test_adapter_health.c`:
  - `collapse_needs_hold`: 30 fps nguồn, cap 30, shown 10 tại t=0,1000,2000 → 0,0,0; t=3000 → 1; shown 29 tại t=4000 → 0 và bộ đếm reset.
  - `capped_and_hidden_streams_never_collapse`: nguồn 30, cap 15, shown 15 suốt 10 s → luôn 0; cap 0 (ẩn) với shown 0 → luôn -1.
  - `decode_collapse_counts`: decode 12 / nguồn 30, shown 12, cap 30 → 1 sau 3000 ms.
  - `adapter_ratio`: 4 luồng trên adapter 0, 2 sụp → `adapter_health_collapsed(0)==1`; 1 sụp → 0; luồng sụp ở adapter 1 không ảnh hưởng adapter 0; luồng không cập nhật > 3000 ms bị bỏ.
  Trong `test_backend_governor.c`:
  - `collapse_demotes_hardware_stream`: mẫu khoẻ decode 20/render 45 nhưng `fps_collapse=1` liên tục → `claim(hw=1)` trả 2 sau 3000 ms, không trước.
  - `collapse_demotes_one_stream_per_hold`: sau `finish` thành công, mẫu kế tiếp vẫn `fps_collapse=1` → luồng thứ hai **không** demote trước khi đủ 3000 ms kể từ `completed`.
  - `collapse_blocks_promotion`: `fps_collapse=1` → `claim(hw=0)==0` dù decode/render thấp.
- [ ] **Step 2: Chạy** `-R "test_adapter_health|test_backend_governor"` → FAIL.
- [ ] **Step 3: Implement** — `video_thread`: mỗi ≥ `GPU_FPS_WINDOW_MS` khi `hardware`, tính `decode_fps` (frame ra khỏi decoder), `shown_fps` (delta `frame_slot_acquired`), `source_fps` (`av_guess_frame_rate`), `display_cap` (đọc atomic do `player_set_display_rate_hint` ghi) → `fps_collapse_step` → `adapter_health_update(is, hw_decoder_adapter(..), state)`; khi software hoặc thoát thread → `update(is, -1, -1, now)`. `load_monitor`: `gpu.fps_collapse = adapter_health_collapsed(adapter, now)` trước `backend_governor_sample`. Plugin: `PlayerHandle::setDisplayRateHint(double)` lưu và áp lại cho Player mới (cùng cách `setOutputSize`); `VideoItem` gọi với `isVisible() && width()>0 && height()>0 ? maxRenderFps : 0` khi đổi visible/kích thước/`maxRenderFps`.
- [ ] **Step 4: Chạy** → PASS; toàn bộ ctest xanh.
- [ ] **Step 5: Commit** `feat(load-control): per-adapter fps-collapse signal drives demotion` + Co-Authored-By.

### Task 11: Cổng đo GĐ2

**Files:** Modify `docs/gpu-multi-adapter-results.md`, `docs/runtime-gpu-governor.md` (mục đo mới)

- [ ] **Step 1:** Máy 2 GPU, Qt trên Intel, N=4 `HARDWARE_ONLY`, log `[load-control]` 60 s → có dòng cho **cả hai** adapter (NVIDIA chưa có luồng) với `probe=valid`, decode/render3d/vp/copy, `mem=used/budget`; Intel (iGPU) `budget` ≈ bộ nhớ chia sẻ (GB), không phải ~128 MiB.
- [ ] **Step 2:** Ép VP ở ô nhỏ (`BENCH_RENDER_PATH=1`, N=12, ô 400×333, `AUTO`) → log `[gpu-governor]` có demote với lý do `fps-collapse` trong ≤ 10 s, ô GPU còn lại ≥ 25 fps sau 60 s. (Đối chiếu `report.md` §4: trước đây governor còn nâng thêm.)
- [ ] **Step 3:** Ghi kết quả § GĐ2; không đạt → dừng.
- [ ] **Step 4: Commit** `docs: stage 2 gate results (per-GPU telemetry)` + Co-Authored-By.

---

## GĐ3 — Governor đa GPU + đường GPU phụ

### Task 12: `gpu_device_pool` — device decode theo adapter

**Files:**
- Create: `core/player/src/decode/gpu_device_pool.h/.c`, `tests/test_gpu_device_pool.c`
- Modify: `core/player/CMakeLists.txt`, `CMakeLists.txt`, `core/player/src/decode/load_monitor.c` (shutdown)

**Interfaces:**
- Consumes: `gpu_probe_adapter_dxgi`, `gpu_probe_adapter_info` (Task 9).
- Produces:

```c
int  gpu_device_pool_acquire(int adapter, AVBufferRef **device_ctx);   /* av_buffer_ref của context cache */
/* bit a = adapter a có profile DXVA cho codec/profile/bit depth và kích thước này */
uint32_t gpu_device_pool_codec_mask(enum AVCodecID codec, int profile, int bit_depth, int width, int height);
void gpu_device_pool_shutdown(void);   /* gọi sau backend_governor_reset trong load_monitor_stop */
```
- Device: `D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, VIDEO_SUPPORT|BGRA_SUPPORT, NULL,0, …)`, `SetMultithreadProtected(TRUE)`, gán `device`/`device_context` vào `AVD3D11VADeviceContext`, `av_hwdevice_ctx_init` (lock mặc định = **một mutex cho cả adapter**). Cache theo index, tạo một lần dưới `SRWLOCK`.
- Codec mask: `ID3D11VideoDevice::GetVideoDecoderProfile*` + `CheckVideoDecoderFormat(NV12 | P010)` với GUID H.264 VLD_NOFGT, HEVC MAIN/MAIN10, VP9 profile 0/2, AV1 profile 0; `GetVideoDecoderConfigCount` với desc kích thước thật để loại 4K trên phần cứng chỉ hỗ trợ 1080p. Cache theo `(codec, profile, bit_depth, width≥3840?, adapter)`.

- [ ] **Step 1: Test** (≥ 1 GPU, không → 77):
  - `acquire_is_cached_per_adapter`: hai lần `acquire(0)` → cùng `hwctx->device`; device nằm trên đúng LUID của `gpu_probe_adapter_info(0)`.
  - `hevc_main_supported_somewhere`: `codec_mask(HEVC, MAIN, 8, 3840, 2160) != 0`.
  - `bogus_codec_masks_zero`: `codec_mask(AV_CODEC_ID_PNG, …) == 0`.
  - `invalid_adapter_rejected`: `acquire(99) < 0`.
- [ ] **Step 2: Chạy** `-R test_gpu_device_pool` → FAIL.
- [ ] **Step 3: Implement** theo `gpu_manager.c` (`create_d3d11`), chỉ phần D3D11 (không CUDA).
- [ ] **Step 4: Chạy** → PASS.
- [ ] **Step 5: Commit** `feat(hwdecode): per-adapter D3D11 decode devices and codec support mask` + Co-Authored-By.

### Task 13: Governor chọn adapter đích

**Files:**
- Modify: `core/player/src/decode/backend_governor.h/.c`, `docs/runtime-gpu-governor.md`
- Test: `tests/test_backend_governor.c`

**Interfaces:**
- Produces (thay chữ ký `claim`):

```c
typedef struct BackendClaimInput {
  int hardware;              /* luồng đang chạy GPU */
  int current_adapter;       /* adapter của phiên GPU hiện tại, -1 nếu software */
  int qt_adapter;            /* adapter của device Qt của CHÍNH luồng này, -1 nếu không có */
  uint32_t codec_adapters;   /* từ gpu_device_pool_codec_mask */
  int eligible, blocked, manual;
} BackendClaimInput;
/* trả 0/1 (promote)/2 (demote); *target_adapter = adapter đích khi trả 1, -1 khi khác */
int  backend_governor_claim(BackendParticipant *p, const BackendClaimInput *in,
                            int64_t now, int *target_adapter);
void backend_governor_mark_qt_adapter(int adapter);   /* gọi khi một VideoItem gắn device Qt */
```
- Promote (`!hardware`): ứng viên = adapter `a` có bit trong `codec_adapters`, mẫu tươi (`sampled > completed`), `up`, `!fps_collapse`, dự báo bộ nhớ đạt (`used + estimated < budget·0.85` và còn ≥ 256 MiB). Chọn `qt_adapter` nếu là ứng viên; ngược lại ứng viên có `100 − max(decode, render)` lớn nhất (hoà → index nhỏ). Giữ điều kiện chung hiện có (`promote_after`, `last_frame` ≤ 3000 ms, `retry_after`, `!blocked`).
- Demote (`hardware`): chỉ xét `loads[current_adapter].down`.
- Manual lên GPU: đích = `qt_adapter` nếu có bit codec, không thì ứng viên tốt nhất, không có → `qt_adapter` (hành vi cũ).
- `admission()`: tạm dừng mở ban đầu khi `stopping || owner || block_open` **của một adapter đã `mark_qt_adapter`** (adapter phụ không chặn 4 luồng đầu).

- [ ] **Step 1: Test** (sửa helper `claim()` sang struct; các case cũ giữ nguyên ý nghĩa với `qt_adapter=0, codec_adapters=1`). Mới:
  - `prefers_qt_adapter_when_both_healthy`: adapter 0 (Qt) decode 60, adapter 1 decode 5, cả hai khoẻ → `target_adapter==0`.
  - `uses_secondary_when_qt_unhealthy`: adapter 0 decode 80 → đích 1.
  - `picks_largest_headroom_among_secondaries`: Qt nóng; adapter 1 max 40, adapter 2 max 20 → 2.
  - `codec_mask_excludes_adapter`: Qt khoẻ nhưng `codec_adapters = 0b10` → 1; `= 0` → 0 (không promote).
  - `prefers_streams_own_qt_adapter`: hai luồng `qt_adapter` 0 và 1, cả hai adapter khoẻ → mỗi luồng về adapter Qt của mình.
  - `demote_only_on_running_adapter`: luồng chạy adapter 1, adapter 0 `down` → không demote; adapter 1 `down` → 2.
  - `idle_secondary_does_not_pause_initial_open`: `mark_qt_adapter(0)`; adapter 1 mẫu invalid → `decode_scheduler_reserve_gpu_slot()==1`; adapter 0 invalid → 0.
  - `unknown_secondary_never_target`: adapter 1 invalid, Qt nóng → không promote.
- [ ] **Step 2: Chạy** `-R test_backend_governor` → FAIL (chữ ký mới).
- [ ] **Step 3: Implement**; log `[gpu-governor] claim player=%p target=%s adapter=%d reason=qt|headroom|manual`. Cập nhật `docs/runtime-gpu-governor.md` mục Policy.
- [ ] **Step 4: Chạy** → PASS.
- [ ] **Step 5: Commit** `feat(governor): choose target adapter on promotion, Qt GPU first` + Co-Authored-By.

### Task 14: `hw_decoder` mở trên adapter đích; 4 luồng đầu chỉ ở GPU của Qt

**Files:**
- Modify: `core/player/src/decode/hw_decoder.h/.c`, `core/player/src/engine/player_video.c`, `core/player/src/engine/player_stream.c`, `plugin/qml/videoitem.cpp` (gọi mark qua core — xem dưới)
- Test: `tests/test_hw_decoder.c`, `tests/test_backend_governor.c` không đổi

**Interfaces:**
- Consumes: Task 12, Task 13.
- Produces:

```c
void hw_decoder_set_target_adapter(HwDecoder *hw, int adapter); /* một lần, cho configure kế tiếp; -1 = device Qt */
int  hw_decoder_qt_adapter(HwDecoder *hw);   /* adapter của device Qt, -1 nếu không có */
int  hw_decoder_adapter(HwDecoder *hw);      /* adapter phiên GPU đang chạy, -1 nếu software */
void hw_decoder_debug_fail_qt_device(int fail);   /* test hook, chỉ build PLAYER_STATIC */
```
- `hw_decoder_set_d3d11_device` gọi `backend_governor_mark_qt_adapter(adapter)`.
- `configure`: đích `-1` hoặc `== qt_adapter` → `create_qt_device` (`D3D11VA_QT`); đích khác → `gpu_device_pool_acquire` (`D3D11VA_SHARED`, tên giữ `"d3d11va-shared"` để không vỡ QML/Python). **Mở ban đầu** (không có runtime permission): chỉ device Qt; device Qt lỗi → software với lý do (không còn rơi sang shared). Không có device Qt (RHI không phải D3D11): giữ hành vi cũ bằng pool device của adapter `gpu_probe_find_luid` của adapter DXGI 0. Xoá `acquire_shared_device`/`shared_adapter`.
- `video_thread`: dựng `BackendClaimInput` (codec mask tính một lần mỗi stream, lưu trong `Player`), khi `request==1` gọi `hw_decoder_set_target_adapter(hw, target)` trước `player_switch_video_decoder`. Log `begin` in `adapter=%d`.

- [ ] **Step 1: Test** `test_hw_decoder.c` (≥ 2 GPU cho case 2, không → in SKIP case đó):
  - `initial_open_never_uses_secondary`: device Qt giả lỗi (truyền `ID3D11Device` của một adapter rồi `hw_decoder_debug_fail_qt_device(1)`) → `configure` trả 0, backend `SOFTWARE`, reason chứa `"d3d11va-qt"`.
  - `runtime_target_secondary`: `decode_scheduler_runtime_gpu_permission(1)`, `set_target_adapter(hw, other)` → `configure==0`, `hw_decoder_adapter(hw)==other`, `hw_decoder_qt_adapter(hw)` = adapter Qt.
  - `target_equal_qt_uses_qt_device`: đích = adapter Qt → `get_format` cho backend `D3D11VA_QT`.
  - `target_is_one_shot`: configure lần hai không đặt đích → device Qt.
- [ ] **Step 2: Chạy** `-R test_hw_decoder` → FAIL.
- [ ] **Step 3: Implement** như trên.
- [ ] **Step 4: Chạy** toàn bộ ctest + `test_runtime_backend <file h264>` (thủ công, theo `docs/runtime-gpu-governor.md`) → PASS.
- [ ] **Step 5: Commit** `feat(hwdecode): open on the governor's target adapter; initial streams stay on Qt's GPU` + Co-Authored-By.

### Task 15: Đường GPU phụ — thu nhỏ trên GPU phụ, tải ảnh cỡ ô

**Files:**
- Create: `core/player/src/decode/secondary_scaler.h/.c`
- Modify: `core/player/src/output/output_scaler.h/.c`, `core/player/src/decode/hw_decoder.h/.c`, `core/player/src/engine/player_video.c`
- Test: `tests/test_output_scaler.c`, `tests/test_hw_decoder.c`

**Interfaces:**
- Produces:

```c
/* output_scaler.h — kích thước ảnh tải từ GPU phụ (chẵn). req 0 → nguồn;
 * w = min(src, ceil(req_w / view_size)) (view không active → size 1); không nhỏ hơn ceil(src/8)
 * (tránh vách thu nhỏ > 8× của VP Intel). Tương tự cho h. */
void output_download_size(int src_w, int src_h, int req_w, int req_h,
                          const PlayerViewRect *view, int *w, int *h);
void output_scaler_download_size(PlayerOutputScaler *s, int src_w, int src_h, int *w, int *h);
/* secondary_scaler.h */
typedef struct SecondaryScaler SecondaryScaler;
SecondaryScaler *secondary_scaler_create(void);
void secondary_scaler_destroy(SecondaryScaler *s);
/* frame: AV_PIX_FMT_D3D11 trên device của pool. out: NV12 RAM w×h, copy props.
 * Lấy hwctx->lock quanh VP blt + CopyResource + Map/Unmap (Quy tắc khoá 5). */
int secondary_scaler_download(SecondaryScaler *s, const AVFrame *frame, int w, int h, AVFrame *out);
/* hw_decoder.h — thêm kích thước tải về */
int hw_decoder_resolve_frame(HwDecoder *hw, AVFrame *frame, AVFrame **resolved,
                             int *native_nv12, int download_w, int download_h);
```
- VP NV12→NV12 (cả GPU NVIDIA lẫn Intel làm GPU phụ), output texture `DEFAULT` + staging `STAGING|CPU_READ` theo kích thước, tạo lại khi kích thước/nguồn đổi. `w,h ≥` nguồn → `av_hwframe_transfer_data` như cũ. VP lỗi → log một lần, `av_hwframe_transfer_data` cỡ đầy đủ. Crop Zoom Detail **không** làm trên GPU — `output_scaler` vẫn crop/scale như frame software khác.

- [ ] **Step 1: Test**
  - `test_output_scaler.c`: `download_size_cell` `(3840,2160, 960,540, inactive)` → 960×540; `download_size_grows_with_zoom` view size 0.25 → 3840×2160, size 0.5 → 1920×1080; `download_size_floor_8x` req 320×180 → 480×270; `download_size_no_request` req 0 → 3840×2160; kết quả luôn chẵn.
  - `test_hw_decoder.c` (GPU, không → SKIP): `secondary_download_scales`: frames ctx 1280×720 NV12 trên `gpu_device_pool_acquire(0)`, upload ảnh Y=200/UV=90,160 bằng `av_hwframe_transfer_data`, `secondary_scaler_download(.., 320, 180, out)` → `out->format==NV12`, 320×180, Y trung tâm 200 ± 2, U/V ± 2; `color_range` giữ nguyên.
- [ ] **Step 2: Chạy** `-R "test_output_scaler|test_hw_decoder"` → FAIL.
- [ ] **Step 3: Implement**; `get_video_frame` gọi `output_scaler_download_size` rồi truyền vào `hw_decoder_resolve_frame`. Nhánh `D3D11VA_QT` không đổi.
- [ ] **Step 4: Chạy** → PASS.
- [ ] **Step 5: Commit** `feat(hwdecode): secondary-GPU streams downscale on their GPU and download cell-sized NV12` + Co-Authored-By.

### Task 16: Cổng đo GĐ3

**Files:** Modify `tools/gpu_bench/bench.py` (đếm `decodeBackend`/adapter từng ô từ log `[gpu-governor]`), `docs/gpu-multi-adapter-results.md`

- [ ] **Step 1:** Qt trên Intel, `AUTO`, N=24 4K30 (4 GPU + 20 CPU lúc mở), warm-up 300 s, log `[gpu-governor] confirmed` theo thời gian → các luồng CPU lần lượt lên GPU, Intel trước; khi Intel hết khoẻ, có luồng `adapter=<NVIDIA>` `backend d3d11va-shared`. Ô trên NVIDIA ≥ 25 fps; CPU process không tăng > 1 core/luồng phụ so với luồng Intel.
- [ ] **Step 2:** Ép quá tải NVIDIA (mở thêm luồng tới khi `[gpu-governor] … target=CPU adapter=<NVIDIA>`) → chỉ luồng trên NVIDIA bị demote; số luồng `d3d11va-qt` trên Intel và fps của chúng không đổi (± 1 fps).
- [ ] **Step 3:** Ghi số luồng 4K30 tối đa (Intel / NVIDIA / CPU) vào § GĐ3 — kỳ vọng spec: Intel ~20+, NVIDIA ~8–9 thêm.
- [ ] **Step 4: Commit** `docs: stage 3 gate results (multi-GPU governor)` + Co-Authored-By.

---

## GĐ4 — Chọn GPU cho Qt

### Task 17: API `player_recommended_render_adapter`

**Files:**
- Modify: `core/player/include/player.h`, `core/player/src/decode/gpu_counters.h/.c`, `core/player/src/engine/player_query.c`
- Test: `tests/test_gpu_counters.c`

**Interfaces:**
- Produces:

```c
/* 0 = OK (LUID trong out), <0 = không có GPU phần cứng. Không cần player_global_init. */
PLAYER_API int player_recommended_render_adapter(uint32_t *luid_low, int32_t *luid_high);
/* Index DXGI hiện tại của LUID (để đặt QT_D3D_ADAPTER_INDEX), -1 nếu không thấy. */
PLAYER_API int player_render_adapter_dxgi_index(uint32_t luid_low, int32_t luid_high);
/* thuần, trong gpu_counters.c */
typedef struct GpuRenderCandidate { int decode_engines; double available_mib; } GpuRenderCandidate;
int gpu_pick_render_adapter(const GpuRenderCandidate *c, int n);   /* index, -1 nếu n==0 */
```
- `available_mib` = `budget − used` của segment đã chọn bằng `gpu_memory_pick`.

- [ ] **Step 1: Test** `pick_most_decode_engines` `{1, 3000},{2, 1500}` → 1; `tie_breaks_on_memory` `{1,1000},{1,3000}` → 1; `single_gpu` → 0; `zero_engines_info` `{0,500},{0,4000}` → 1 (D3DKMT lỗi trên cả hai vẫn chọn được); `empty` → -1.
- [ ] **Step 2: Chạy** `-R test_gpu_counters` → FAIL.
- [ ] **Step 3: Implement** — `player_recommended_render_adapter` gọi `gpu_probe_enumerate` + một lần đọc bộ nhớ DXGI (không cần PDH). `player_render_adapter_dxgi_index` duyệt `EnumAdapters1` **gồm cả adapter software** (đúng cách Qt đếm index).
- [ ] **Step 4: Chạy** → PASS.
- [ ] **Step 5: Commit** `feat(api): recommend the render adapter with the most video-decode engines` + Co-Authored-By.

### Task 18: Python SDK + app chọn adapter cho Qt

**Files:**
- Create: `python/player_plugin/render_adapter.py`
- Modify: `python/player_plugin/__init__.py`, `app/main.py`, `app/harness.py`, `sdk/README.md` (đoạn hướng dẫn cho VMS)
- Test: `tests/test_python_sdk.py`

**Interfaces:**
- Consumes: Task 17 qua `_native.bind(..., library="core")`.
- Produces:

```python
def recommended_render_adapter() -> tuple[int, int] | None: ...          # (luid_low, luid_high)
def select_render_adapter() -> tuple[int, int] | None:
    """Gọi TRƯỚC QApplication. Thứ tự: QT_D3D_ADAPTER_INDEX đã đặt → không làm gì;
    PLAYER_RENDER_ADAPTER="off" → không làm gì; "0x<high>:0x<low>" → LUID đó; còn lại → recommended.
    Máy < 2 GPU → không làm gì. Đặt os.environ["QT_D3D_ADAPTER_INDEX"] = index DXGI hiện tại."""
def graphics_device_for(luid: tuple[int, int]):  # QQuickGraphicsDevice.fromAdapter(low, high)
```
- Lý do đặt env thay vì chỉ `setGraphicsDevice`: app demo và VMS dùng **`QQuickWidget`**, mà `QQuickWidget` lấy QRhi của top-level widget (`QBackingStoreRhiSupport`, không nhận adapter) và tự gọi `setGraphicsDevice(fromRhi(...))` — `QQuickGraphicsDevice.fromAdapter` chỉ áp dụng cho `QQuickWindow`/`QQuickView`. Index tính ngay trước khi tạo `QApplication` nên không bị lệch thứ tự DXGI giữa các phiên.

- [ ] **Step 1: Test** (mock `_native.bind`, không nạp DLL):
  - `respects_existing_qt_index`: `QT_D3D_ADAPTER_INDEX="1"` → không gọi bind, env giữ "1".
  - `override_off`: `PLAYER_RENDER_ADAPTER="off"` → None, env không đổi.
  - `override_luid`: `"0x00000000:0x0000b0ad"` → gọi `player_render_adapter_dxgi_index(0xb0ad, 0)`; trả 2 → env "2".
  - `recommended_sets_index`: recommended trả LUID, dxgi index 0 → env "0".
  - `single_gpu_noop`: số adapter < 2 → env không đặt.
  - `bad_override_falls_back`: `"garbage"` → dùng recommended, log cảnh báo.
- [ ] **Step 2: Chạy** `C:\source\video-management-system\env\Scripts\python.exe -B tests/test_python_sdk.py` → FAIL (`render_adapter` chưa có).
- [ ] **Step 3: Implement**; thêm `player_gpu_adapter_count()` nếu cần cho `single_gpu_noop` (export trong `player.h`, trả `gpu_probe_enumerate()`). `app/main.py`/`harness.py`: gọi `select_render_adapter()` ngay đầu `main()` trước `QApplication`, in adapter đã chọn.
- [ ] **Step 4: Chạy** → PASS.
- [ ] **Step 5: Commit** `feat(sdk): pick Qt's render adapter before QApplication; wire demo app` + Co-Authored-By.

### Task 19: Cổng đo GĐ4

**Files:** Modify `docs/gpu-multi-adapter-results.md`, `docs/runtime-gpu-governor.md`

- [ ] **Step 1:** Không đặt env, màn hình chính trên NVIDIA (DXGI index 0 = NVIDIA): `app/main.py` in adapter Intel (2 engine videodecode), log Qt `qt.rhi.general` xác nhận adapter Intel; 4 luồng đầu `d3d11va-qt` trên LUID Intel.
- [ ] **Step 2:** Cửa sổ app kéo sang màn hình nối NVIDIA → hình đúng, không đen, fps ô không giảm > 10 %.
- [ ] **Step 3:** `PLAYER_RENDER_ADAPTER=off` → Qt theo mặc định (index 0); `QT_D3D_ADAPTER_INDEX` đặt sẵn → được tôn trọng.
- [ ] **Step 4:** Máy/VM 1 GPU (hoặc tắt NVIDIA trong Device Manager): không đặt env, chạy như trước.
- [ ] **Step 5:** Ghi § GĐ4, cập nhật tổng kết đầu file kết quả.
- [ ] **Step 6: Commit** `docs: stage 4 gate results (render adapter selection)` + Co-Authored-By.

---

## Rủi ro và câu hỏi mở (phát hiện khi đọc code, spec chưa lường)

1. **`fromAdapter` không áp dụng cho `QQuickWidget`** — VMS dùng `QQuickWidget` khắp nơi; chỉ đường env `QT_D3D_ADAPTER_INDEX` (tính theo LUID ngay trước `QApplication`) có hiệu lực. Task 18 làm cả hai.
2. **VP hiện không đặt colour space** → driver mặc định BT.601 cho cả nguồn HD; tiêu chí "màu lệch ≤ 6/255 với VP" chỉ có nghĩa sau Task 2.
3. **"GPU của Qt" có thể không duy nhất**: mỗi top-level window có QRhi/device riêng; plan định nghĩa ưu tiên theo device Qt **của từng luồng**.
4. **Ngưỡng tỉ lệ luồng sụp** (0.5) spec không định lượng — cần chủ dự án xác nhận. Tín hiệu sụp có thể bật khi cả cửa sổ chậm vì lý do khác (CPU) → demote dồn tải sang CPU; giới hạn bởi một token + chờ 3 s sau mỗi chuyển đổi.
5. **Frame HEVC Main10 (P010) trên device Qt** đã bị `hw_decoder_resolve_frame` tải về RAM (không phải đường native) — shader chỉ phục vụ NV12; luật HDR→VP gần như chỉ áp cho NV12 gắn tag PQ/HLG.
6. **Lock mỗi decoder một mutex** trên device Qt: không loại trừ lẫn nhau giữa các player; hiện an toàn chỉ nhờ `SetMultithreadProtected` và việc decode không đụng pipeline 3D. Shader giữ đúng giả định đó (Quy tắc khoá).
7. **Không có device Qt** (RHI OpenGL/software): mở ban đầu dùng pool device của adapter DXGI 0 (hành vi cũ) — lệch nhẹ với 5.2 nhưng 5.2 giả định có GPU Qt.
8. `Map` staging ngay sau `CopyResource` trên decode thread làm chậm luồng GPU phụ (giống `av_hwframe_transfer_data` hiện tại); nếu cổng GĐ3 cho thấy nghẽn, dùng 2 staging xoay vòng (trễ 1 frame) ở bản sau.
