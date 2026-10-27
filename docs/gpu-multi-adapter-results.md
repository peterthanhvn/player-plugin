# GPU multi-adapter: kết quả cổng đo

> **Đã cũ (2026-10-27):** tài liệu này mô tả runtime governor / load monitor, đã bị gỡ ở commit 90f17bb và thay bằng allocator chọn GPU lúc mở luồng — xem `docs/superpowers/specs/2026-10-21-open-time-gpu-allocator-design.md`. Dòng log `[load-control] PROBE` nay là `[gpu-probe]`. Giữ lại làm lịch sử.

Harness: `tools/gpu_bench/` (`run.ps1 -Vendor intel|nvidia` → `bench.py` + `grid.qml`; `color_diff.py`;
`adapters.py` liệt kê DXGI). SDK: `cmake --install build/windows --config Release --prefix dist/player-plugin`.
Số liệu thô (JSON/log/PNG): `build/gpu_bench/` (không commit). Mốc so sánh: `C:\tmp\vms_bench\report.md`.

## Tổng kết (cập nhật 2026-10-16, sau GĐ4)

| Giai đoạn | Kết luận | Ghi chú |
|---|---|---|
| GĐ1 — Shader Intel + RenderClock | **ĐẠT** (sau 7b, HEAD 19e043f) | Intel VP 0 %, `shader`; NVIDIA `vp`, VDec ~74 % |
| GĐ2 — Tải theo GPU + fps-collapse | **ĐẠT** (HEAD 962af4d) | còn vòng promote/demote khi nút thắt nằm ở cửa sổ |
| GĐ3 — Governor đa GPU | **ĐẠT** sau Task 16b (HEAD 6a25d0b) | Intel 12–14 ô Q, NVIDIA 6 ô X; RAM giới hạn ~24 ô 4K trên máy 16 GB |
| GĐ4 — Chọn GPU render cho Qt | **ĐẠT một phần** (HEAD cb5a222; Bước 2 chạy lại ở HEAD 1bf42be; Bước 1 chạy lại ở HEAD 21ac521) | Bước 1, 2, 3 đạt. Bước 1 (NVIDIA = DXGI 0, màn hình chính): không đặt env thì chọn Intel và đặt `QT_D3D_ADAPTER_INDEX=1`, tức là **đổi Qt khỏi mặc định** (lượt `off` cho thấy mặc định là NVIDIA); 8 Q `shader`, disp min/avg 29.4/29.7, Intel VP 0 %. Bước 2: Qt trên Intel, cửa sổ trên màn hình NVIDIA (DISPLAY1), cả mở sẵn lẫn kéo sang giữa lượt: không ô đen, fps ô −2 % (min) / −1.6 % (avg); chi phí chép chéo: NVIDIA 3d ~11 %, Intel copy 0–12 %. Bước 4 chỉ kiểm bằng test + giả lập 1 GPU |

## GĐ1 — Shader cho Intel + RenderClock (2026-10-14, HEAD 817edef)

Máy: Core Ultra 5 250K Plus (Intel Graphics, LUID `0x0000b0d4`) + GTX 1650 (LUID `0x0000979a`), 2 màn hình
1080p60; DXGI lúc đo: #0 NVIDIA, #1 Intel (`adapters.py` dò, `run.ps1` đặt `QT_D3D_ADAPTER_INDEX`).
Clip `hevc_4k30_120s.mp4` / `_360s.mp4` (HEVC 4K30), `HARDWARE_ONLY`, warm 5 s, đo 25 s, counter PDH 3 mẫu
lúc giây 15 (max một engine). Trước mỗi lượt: RAM trống ≥ 4 GB, NVIDIA < 1.5 GB (đạt mọi lượt).

### Kết quả theo tiêu chí

| Bước | Tiêu chí | Đo được | Kết quả |
|---|---|---|---|
| 1 | Intel 800×500, N=4, mrf 30: VP ≤ 2 % | VP 0.0 % (3D 16.9–17.2 %, VDec 33–34 %) | **Đạt** |
| 1 | — `presentPath` toàn `"shader"` | `shader` ×4, không fallback | **Đạt** |
| 1 | — ô fps min ≥ 29 | **19.8–19.9** (avg 20.7–21.0; decode 29.7–30) | **Không đạt** (RenderClock, xem dưới) |
| 1 | Intel 400×333, N=4, mrf 30: VP ≤ 2 % | VP 0.0 % (3D 11–15 %) | **Đạt** |
| 1 | — `presentPath` toàn `"shader"` | `shader` ×4 | **Đạt** |
| 1 | — ô fps min ≥ 29, không còn sụp (trước 12.8/13.6) | **20.8–21.0** (cùng trần ~21 của RenderClock) | **Không đạt** (trần RenderClock); vách VP đã hết |
| 2 | Màu VP vs Shader p99 \|Δ\| ≤ 6/255 mọi kênh | R 6, G 3, **B 9** (max 55–59); vùng phẳng R/G/B 1/1/1 | **Không đạt** (B), do viền thanh màu |
| 3 | NVIDIA N=4/8/16 `presentPath "vp"` | `vp` ở mọi ô GPU | **Đạt** |
| 3 | — ô GPU fps min ≥ 29 (mrf 60, như report §5) | 28.7 / 29.4 / 28.0 | **Không đạt sát ngưỡng** (trước 29.7 / 29.9 / 29.0) |
| 3 | — VDec ~74 % ± 5 | 74.2 / 75.4 / 74.4 % | **Đạt** |
| 4 | RenderClock N=1 mrf 30 → ≈ 30 fps (trước ~21) | Intel 19.8, NVIDIA 20.9 | **Không đạt** |

**Cổng GĐ1: KHÔNG ĐẠT** (bước 1 fps, bước 2 kênh B, bước 4; bước 3 fps sát ngưỡng). Mục tiêu chính của shader
— bỏ engine VP và vách thu nhỏ > 8× trên Intel — **đã đạt** (bảng phụ).

### Bảng phụ: shader so với VP trên Intel (mrf 60, để tách khỏi trần RenderClock)

| Ô | Đường | Cửa sổ fps | Ô fps min/avg | Intel VP % | Intel 3D % | Ghi chú |
|---|---|---|---|---|---|---|
| 800×500 | shader (Auto) | 58.1 / 52.9 | 27.9/29.3, 30.0/30.1 | 0.0 | 26.0 / 24.9 | 2 lượt |
| 800×500 | VP (report §3, trước) | 47.5 | 23.8/24.5 | 86.8 | 19.6 | mốc |
| 400×333 | shader (Auto) | 55.0 | 30.0/30.0 | 0.0 | 18.8 | |
| 400×333 | shader (renderPath=2) | 59.4 | 29.7/29.9 | 0.0 | 18.1 | lượt thử debug layer |
| 400×333 | VP ép (renderPath=1) | 29.2 | 14.9/15.9 | 46.2 | 6.2 | vách VP vẫn còn, cùng build |
| 400×333 | VP (report §3, trước) | 21.6 | 12.8/13.6 | 50.3 | 6.2 | mốc |

### Nguyên nhân không đạt

1. **Trần ~21 fps với `maxRenderFps=30` (bước 1, 4): chưa sửa.** `RenderClock` dùng `QTimer` mặc định
   (`Qt::CoarseTimer`). Trên Windows, interval 33 ms bị gom theo tick hệ thống: đo PySide6 6.11.1 trên máy này,
   CoarseTimer 33 ms → **48.1 ms (20.8 Hz)**, PreciseTimer 33 ms → 33.0 ms; CoarseTimer 16 ms → 15.9 ms. Luật
   hạn chót mới (`renderpacing.h`) đúng, nhưng tick chỉ đến mỗi ~48 ms nên mỗi tick vẽ đúng một frame → ~21 fps.
   Với mrf 60 (timer 16 ms) mọi ô đạt 30 fps. Hướng sửa (ngoài phạm vi task đo): `m_timer.setTimerType(Qt::PreciseTimer)`
   trong `RenderClock`, và thêm test thời gian thực cho N=1.
2. **Kênh B p99 = 9 (bước 2).** Vùng phẳng giống nhau (p99 1/1/1, ví dụ thanh vàng 190/203/7 với 190/203/8). Phần
   chênh nằm ở 8 % điểm ảnh sát viền thanh màu (≤ 2 px quanh bậc > 8): bộ lọc thu nhỏ 4.8× của shader (2 mẫu) khác
   bộ lọc của VP Intel, viền mềm/cứng khác nhau, sai số tới 55–59. Ngoài ra một ô đen PLUGE: VP 7/7/7, shader 1/1/1
   (VP Intel có thể kẹp mức dưới đen khác). Đây là khác biệt lọc chứ không phải ma trận màu; tiêu chí "p99 toàn ảnh"
   trên ảnh thanh màu thu nhỏ 4.8× nhạy với viền. Controller quyết định: nới tiêu chí (đo vùng phẳng) hay sửa lọc.
3. **NVIDIA fps min 28.0–29.4 (bước 3).** Không đổi đường vẽ trên NVIDIA (`vp`, VDec 74–75 % như trước), avg 28.8–29.7;
   chênh ~1 fps so với report nằm trong dao động giữa các lượt (Intel 800×500 mrf 60 cũng 27.9 rồi 30.0 ở lượt 2).
   Chỉ đo một lượt mỗi N.

### Ghi chú đo

- `HARDWARE_ONLY` chỉ cấp GPU cho 4 ô (`GPU_INITIAL_STREAM_LIMIT`); N=8/16 các ô còn lại ở Error, không có fps.
  Như report.md, fps NVIDIA tính trên các ô GPU (`hw_disp` trong SUMMARY).
- Bước 3 đo ở mrf 60 (report §5 cũng mrf 60). Ở mrf 30 NVIDIA cũng chỉ ~21 fps/ô (trần RenderClock).
- D3D11 debug layer (`QSG_RHI_DEBUG_LAYER=1`): **không chạy được**. Qt báo
  `Debug layer was requested but is not available` vì máy chưa cài Graphics Tools (`d3d11sdklayers.dll` không có;
  cài cần admin). Không có kết luận về RTV/SRV hazard từ debug layer.
- Một instance PDH thứ ba (LUID `0x0000b0a9`) không có adapter DXGI tương ứng, luôn 0 %. Có thể là adapter hiển thị
  gián tiếp hoặc ảo.

### Chạy lại sau PreciseTimer (2026-10-14, commit 6d7cf94) — CHƯA XONG (BLOCKED)

Thay đổi: `RenderClock` dùng `Qt::PreciseTimer` (test `test_render_pacing` chạy timer thật: 30.3 Hz; CoarseTimer 21.2 Hz).
Tiêu chí màu theo quyết định controller: p99 \|Δ\| tính trên điểm **phẳng** (5×5 lân cận trong ảnh VP dao động ≤ 2
mọi kênh); p99 toàn ảnh và tỉ lệ điểm viền chỉ để tham khảo; liệt kê mảng phẳng có trung bình lệch > 3.

| Bước | Tiêu chí | Đo được (1 lượt trừ khi ghi khác) | Kết quả |
|---|---|---|---|
| 1 | Intel 800×500 N=4 mrf 30: VP ≤ 2 % / presentPath / ô fps min ≥ 29 | 0.0 % / shader ×4 / **28.4** (avg 29.1, cửa sổ 30.0) | VP đạt, path đạt, **fps không đạt sát ngưỡng** |
| 1 | Intel 400×333 N=4 mrf 30: như trên | 0.0 % / shader ×4 / **22.6** (avg 26.1, cửa sổ 30.3) | VP đạt, path đạt, **fps không đạt** |
| 2 | Màu: p99 \|Δ\| điểm phẳng ≤ 6 | R 0 / G 0 / B 1 (toàn ảnh 6/3/9, viền 9.9 %); không mảng nào lệch > 3 | **Đạt** |
| 3 | NVIDIA N=4/8/16 mrf 60, 3 lượt, trung vị ô GPU fps min | lượt 1: 29.4 / 30.0 / 29.6, VDec 72.4 / 73.9 / 72.3 %, `vp` | **BLOCKED** (chỉ 1/3 lượt; mrf 30 chưa đo) |
| 4 | RenderClock N=1 mrf 30 ≈ 30 | Intel **29.0**, NVIDIA **22.8** | Intel đạt, **NVIDIA không đạt** |

**BLOCKED:** sau lượt NVIDIA 1, RAM trống của máy tụt và nằm ở 3.4–3.9 GB trong hơn 10 phút (dưới ngưỡng 4 GB;
NVIDIA 0.87–0.99 GB vẫn ổn), không có process nào của harness còn chạy. Còn thiếu: NVIDIA lượt 2–3 ở mrf 60,
NVIDIA 3 lượt ở mrf 30. Trong các lượt đã chạy, RAM trống lúc kết thúc chỉ còn 3.1–3.3 GB. Kết quả fps ở bước 1/4
có thể bị ảnh hưởng bởi thiếu RAM: chỉ 1 lượt, chưa lặp lại.

Nhận xét:
- PreciseTimer gỡ trần ~21: cửa sổ đạt 30 fps ở mọi lượt mrf 30 (trước 21.0), Intel N=1 29.0 (trước 19.8).
  Nhưng ô 400×333 (min 22.6) và NVIDIA N=1 (22.8) vẫn thấp hơn 29 dù decode 29.4–30: nghi ngờ đồng hồ timer và
  nhịp frame nguồn (cả hai 30 Hz) lệch pha. Mỗi tick vẽ tối đa 1 frame mới, nên tick rơi giữa hai frame bị bỏ.
  Cần lặp 3 lượt để tách khỏi nhiễu.
- **Mảng đen PLUGE** (lần đầu báo VP 7/7/7 vs shader 1/1/1): đó là **một điểm viền** (x≈700, chỗ chuyển đen→xám
  38), không phải mảng phẳng — khác bộ lọc thu nhỏ. Mảng dưới-đen thật của clip (Y = 12, kiểm từ frame giải mã
  bằng ffmpeg) ra **0/0/0 ở cả VP lẫn shader**. Đúng theo chuyển limited→full: (12 − 16)·255/219 = −4.7 → kẹp 0.
  Mảng +4 % (Y ≈ 25 → 10.5): VP 11, shader 10 — chỉ khác làm tròn. Không sửa shader.

### Chạy lại sau tick 2× (HEAD dfa36ab: PreciseTimer + timer 2× maxFps) — lượt cuối

SDK `dist/player-plugin` khớp HEAD (`playerqml.dll` giống bản build). Mỗi cấu hình 3 lượt. Trước mỗi lượt
RAM ≥ 4 GB và NVIDIA < 1.5 GB; không lượt nào phải chờ. Giá trị là **trung vị qua 3 lượt của fps nhỏ nhất
trong các ô GPU**, kèm 3 giá trị từng lượt. Bộ đếm theo ô (mới trong `bench.py`, dòng `CELL`), tính theo giây
trong cửa sổ đo:
- `dec`: frame giải mã;
- `pub`: frame core publish vào `frame_slot` (stats `frames_displayed`);
- `acq`: frame VideoItem nhận trong `updatePaintNode` (đếm `playbackPositionChanged`).

| Bước | Tiêu chí | Đo được (trung vị; từng lượt) | Kết quả |
|---|---|---|---|
| 1 | Intel 800×500 N=4 mrf 30: VP ≤ 2 % | 0.0 % ở cả 3 lượt (3D 23–27 %) | **Đạt** |
| 1 | — presentPath | `shader` ×4 ở cả 3 lượt | **Đạt** |
| 1 | — ô fps min ≥ 29 | **28.8** (28.8 / 29.4 / 26.6) | **Không đạt** (sát ngưỡng) |
| 1 | Intel 400×333 N=4 mrf 30: VP ≤ 2 % | 0.0 % (3D 16–18 %) | **Đạt** |
| 1 | — presentPath | `shader` ×4 | **Đạt** |
| 1 | — ô fps min ≥ 29 | **28.5** (26.8 / 29.9 / 28.5) | **Không đạt** (sát ngưỡng); không còn sụp (trước 12.8) |
| 2 | Màu: p99 điểm phẳng ≤ 6 | 0/0/1 (lượt trước, không đo lại) | **Đạt** |
| 3 | NVIDIA mrf 60: presentPath | `vp` | **Đạt** |
| 3 | — VDec 74 ± 5 % | 72.9–74.8 %; một mẫu 58.3 % (N=16 lượt 3) | **Đạt** |
| 3 | — N=4 fps min ≥ 29 | **29.7** (29.7 / 29.9 / 29.7) | **Đạt** |
| 3 | — N=8 fps min ≥ 29 | **29.8** (29.9 / 29.8 / 29.7) | **Đạt** |
| 3 | — N=16 fps min ≥ 29 | **28.6** (28.5 / 29.9 / 28.6) | **Không đạt** (sát ngưỡng) |
| 3 | NVIDIA mrf 30: VDec | 73.2–74.8 % | **Đạt** |
| 3 | — N=4 fps min ≥ 29 | **28.7** (28.7 / 28.4 / 28.9) | **Không đạt** (sát ngưỡng) |
| 3 | — N=8 fps min ≥ 29 | **28.7** (29.6 / 27.6 / 28.7) | **Không đạt** (sát ngưỡng) |
| 3 | — N=16 fps min ≥ 29 | **28.9** (27.4 / 29.0 / 28.9) | **Không đạt** (sát ngưỡng) |
| 4 | RenderClock N=1 mrf 30, Intel | **29.4** (29.4 / 29.4 / 28.0); trước sửa 19.8 | **Đạt** |
| 4 | RenderClock N=1 mrf 30, NVIDIA | **29.8** (29.8 / 28.9 / 29.8); trước sửa 20.9 | **Đạt** |

**Kết luận GĐ1: KHÔNG ĐẠT theo đúng ngưỡng ≥ 29**, nhưng các ô hụt chỉ thiếu 0.1–0.5 fps theo trung vị. Đã đạt:
- Intel: VP = 0 %, toàn bộ ô đi đường shader.
- Vách thu nhỏ của VP biến mất: ô 400×333 lên 28.5 fps, trước là 12.8 fps.
- Trần ~21 fps của RenderClock đã gỡ: N=1 lên 29.4–29.8 fps.
- Màu đạt.
- Đường NVIDIA không đổi (`vp`, VDec ~74 %).

Còn hụt: fps nhỏ nhất của ô khi chạy nhiều ô (N ≥ 4), ở cả hai GPU, rơi vào khoảng 26.6–29.0 fps.

**Phân tích các ô hụt bằng bộ đếm:**
- Mọi ô decode 30.1–30.3 fps.
- `pub` thấp ngang ô hụt: 27.1 / 27.6 / 28.3 khi ô ra 26.8 / 26.6 / 27.6.
- `acq` ≈ `pub` (chênh 0.1–0.3).
- `drops_early/late/queue` = 0.
- Cửa sổ vẽ 30–57 fps, GPU 3D ≤ 27 %.

Vậy frame bị mất **trong core, ở cổng publish**, không phải do render chậm, cũng không phải do tick không có
frame mới.

**Giả thuyết:** `frame_slot_should_publish()` chỉ cho publish khi renderer đã acquire frame trước đó
(`acquired_seq >= latest->seq`), nếu không thì `deliver_video_frame` **bỏ** frame đến hạn. Frame chỉ được acquire
trong `updatePaintNode`. Đường đi: tick (GUI thread) → `update()` → frame kế của scene graph → sync. Đường này phụ
thuộc lịch vẽ của cửa sổ (vsync 60 Hz, 4 ô cùng chung một lần sync). Khi độ trễ từ lúc publish đến lúc acquire
vượt ~33 ms, frame kế đến hạn bị bỏ thay vì thay thế frame chưa acquire. N=1 ít bị: một ô, cửa sổ chỉ vẽ ~30 fps.
Hướng sửa (GĐ sau, không làm ở vòng này): publish đè frame chưa acquire (latest-wins) thay vì bỏ frame mới, hoặc
cho cổng publish có dung sai một frame. Cần đo lại sau khi sửa.

Lưu ý: RAM trống lúc kết thúc các lượt Intel chỉ còn 3.3–3.9 GB, do chính bench dùng RAM. Lúc bắt đầu luôn ≥ 4 GB.

### Sau latest-wins (7b) — HEAD 19e043f

Sửa (commit `19e043f`): `deliver_video_frame` không còn bỏ frame đến hạn khi renderer chưa acquire frame trước.
- Frame D3D11 (passthrough) luôn publish, đè frame chưa acquire (latest wins); frame cũ được release ngay.
- Frame scale bằng phần mềm publish khi renderer chậm tối đa một frame. Ring 3 frame của `output_scaler`
  cấp buffer mới cho slot còn bị tham chiếu (`av_frame_is_writable`), nên không bao giờ ghi đè frame đã publish.
- Bộ đếm mới `frames_superseded`: frame đã publish nhưng bị frame mới hơn thay trước khi renderer lấy.
  `frames_displayed` vẫn đếm mọi frame publish.

Cùng điều kiện đo như lượt trước: SDK khớp HEAD, mỗi cấu hình 3 lượt, `HARDWARE_ONLY`, clip `hevc_4k30_120s`
(Intel) / `hevc_4k30_360s` (NVIDIA). Trước mỗi lượt RAM ≥ 4 GB và NVIDIA < 1.5 GB; không lượt nào phải chờ.
Dữ liệu thô: `build/gpu_bench/*_7b{1,2,3}.json`, `gate7b.out`.

Hai cột fps:
- **fps ô (tiêu chí)**: `hw_disp min` như các lượt trước (stats `video_display_fps`, tức frame publish/giây).
  Sau 7b số này **gồm cả frame bị thay**, nên nó lạc quan hơn trước.
- **acq**: frame renderer thật sự nhận/giây (đếm trong QML). Đây là số chặt hơn, gần với số frame lên màn hình.

Cả hai cột là trung vị qua 3 lượt của ô thấp nhất; từng lượt trong ngoặc.

| Tiêu chí | fps ô (tiêu chí) | acq | VP / 3D / VDec | Kết quả |
|---|---|---|---|---|
| Intel 800×500 N=4 mrf 30 | **29.8** (29.9 / 29.4 / 29.8) | 29.4 (27.4 / 29.4 / 29.9) | VP 0.0 %, 3D 24–26 %, shader ×4 | **Đạt** (trước 28.8) |
| Intel 400×333 N=4 mrf 30 | **29.5** (29.5 / 29.7 / 29.4) | 29.7 (29.7 / 27.7 / 29.8) | VP 0.0 %, 3D 18–22 %, shader ×4 | **Đạt** (trước 28.5) |
| NVIDIA mrf 60 N=4 | **29.8** (29.8 / 29.6 / 30.0) | 30.0 (30.0 / 30.0 / 29.6) | `vp`, VDec 73.0–74.6 % | **Đạt** |
| NVIDIA mrf 60 N=8 | **29.4** (29.4 / 29.8 / 29.4) | 30.0 (30.0 / 30.0 / 30.0) | `vp`, VDec 72.6–74.0 % | **Đạt** |
| NVIDIA mrf 60 N=16 | **29.7** (29.4 / 29.7 / 30.0) | 29.7 (30.0 / 29.7 / 29.6) | `vp`, VDec 73.3–74.9 % | **Đạt** (trước 28.6) |
| NVIDIA mrf 30 N=4 | **29.4** (29.4 / 30.6 / 29.4) | 29.1 (29.3 / 28.3 / 29.1) | `vp`, VDec 73.2–74.5 % | **Đạt** (trước 28.7) |
| NVIDIA mrf 30 N=8 | **29.5** (29.5 / 29.4 / 29.6) | 29.4 (28.8 / 29.4 / 29.4) | `vp`, VDec 73.5–74.3 % | **Đạt** (trước 28.7) |
| NVIDIA mrf 30 N=16 | **29.7** (30.6 / 29.7 / 29.7) | 28.6 (28.6 / 29.9 / 28.6) | `vp`, VDec 74.6–74.8 % | **Đạt** theo tiêu chí (trước 28.9); acq hụt 0.4 |

Ghi chú: presentPath `''` ở NVIDIA N=8/16 là các ô 5..N, kết thúc ở Error trong `HARDWARE_ONLY`. Các ô đó không
nằm trong phép đo.

Bộ đếm theo ô, tính trên mọi ô GPU của mọi lượt:
- `dec`: 30.2–30.4.
- `pub`: 30.2–30.3. Trước 7b là 27.1–28.3 trên ô hụt; nay không còn frame nào bị bỏ ở cổng publish.
- `sup` (bị thay):
  - Intel 800×500: 0.0–2.7, trung bình 0.67.
  - Intel 400×333: 0.0–2.4, trung bình 0.43.
  - NVIDIA mrf 60: ≤ 0.5, trung bình ≤ 0.18.
  - NVIDIA mrf 30: ≤ 1.8, trung bình 0.5–0.9.
- `acq`: 27.4–30.0.
- drops early/late/queue = 0 ở cả 192 dòng `CELL`.

**Kết luận GĐ1 (sau 7b): ĐẠT** theo đúng tiêu chí đã định (trung vị fps ô nhỏ nhất ≥ 29). Tổng hợp:
- Intel: VP 0 %, shader.
- NVIDIA: `vp`, VDec ~74 %.
- Màu và RenderClock N=1 đã đạt từ lượt trước, không đo lại.

Còn lại:
- Theo `acq`, NVIDIA mrf 30 N=16 còn 28.6, hụt 0.4 so với 29.
- Lượt xấu nhất của mỗi cấu hình vẫn có thể xuống 27.4–28.3 `acq`. Trong các lượt này renderer không lấy kịp:
  frame bị thay (`sup` cao), không phải bị bỏ ở core.
- Phần còn lại là độ trễ sync của scene graph khi nhiều ô cùng chung một lần sync, nằm ngoài core.

## GĐ2 — Đo tải theo từng GPU + tín hiệu fps-collapse (2026-10-14, HEAD 962af4d)

SDK `dist/player-plugin` cài lại từ HEAD (`player.dll`, `playerqml.dll` giống bản build). Trên lần khởi động này DXGI
xếp Intel = adapter 0, NVIDIA = adapter 1. Qt chạy trên Intel (`run.ps1 -Vendor intel`). Bench mới có thêm:
- `BENCH_LOG`: xuất log native (INFO) ra file, để lấy dòng `[load-control]`/`[gpu-governor]`.
- `BENCH_MEAS`: độ dài cửa sổ đo.
- `BENCH_TRACE`: dòng `TRACE` mỗi k giây, mỗi ô dạng `idx:B disp/acq`:
  - `B`: `G` = giải mã GPU, `S` = phần mềm;
  - `disp`: stats `video_display_fps`;
  - `acq`: frame renderer thật sự nhận/giây kể từ dòng TRACE trước.

Trước mỗi lượt RAM trống ≥ 4 GB và NVIDIA < 1.5 GB (4.7–4.9 GB / 719 MiB); không phải chờ.
Dữ liệu thô: `build/gpu_bench/g2s*` (`*.player.log`, `*.json`, `*.log`).

### Bước 1 — Intel, N=4, `HARDWARE_ONLY`, 800×500, mrf 30, 60 s

| Tiêu chí | Đo được | Kết quả |
|---|---|---|
| Dòng `[load-control]` cho **cả hai** adapter | 11 cặp dòng (17:26:03 → 17:26:53, mỗi 5 s), adapter 0 và 1 | **Đạt** |
| `probe=valid` (kể cả NVIDIA không có luồng) | 22/22 dòng `valid` | **Đạt** |
| decode/render3d/vp/copy tách riêng | Intel decode 32.5–33.8, render3d 35.1–37.1, vp 0.0, copy 0.0; NVIDIA 0.0/≤0.1/0/0 | **Đạt** |
| `mem=used/budget`, iGPU budget ≈ bộ nhớ chia sẻ (GB) | Intel `392/8312` (8.1 GB, NON_LOCAL); NVIDIA `0/3345` | **Đạt** |
| (phụ) fps ô | hw_disp min/avg 29.7/29.9, acq 28.8–29.6, shader ×4 | — |

```
[load-control] PROBE adapter=0 luid=0x00000000:0000b0d4 vendor=0x8086 igpu=1 vdec_engines=2 name=Intel(R) Graphics
[load-control] PROBE adapter=1 luid=0x00000000:0000979a vendor=0x10de igpu=0 vdec_engines=1 name=NVIDIA GeForce GTX 1650
[load-control] adapter=0 probe=valid decode=33.8 render=36.7 render3d=36.7 vp=0.0 copy=0.0 mem=392/8312 fps_collapse=0
[load-control] adapter=1 probe=valid decode=0.0 render=0.1 render3d=0.1 vp=0.0 copy=0.0 mem=0/3345 fps_collapse=0
```

### Bước 2 — Ép VP ở ô nhỏ: Intel, N=12 (lưới 4×3, ô 400×333), `AUTO`, `BENCH_RENDER_PATH=1`, mrf 30, 90 s

Hai lượt (`g2s2`, `g2s2r2`), kết quả giống nhau về hình dạng.

| Tiêu chí | Lượt 1 | Lượt 2 | Kết quả |
|---|---|---|---|
| Demote đầu tiên ≤ 10 s sau khi sụp | begin `target=CPU` lúc +8.0 s sau khi mở luồng (17:27:19.6 → 17:27:27.6) | +8.0 s (17:29:40.1 → 17:29:48.1) | **Đạt** |
| Lý do `fps-collapse` | suy ra, xem dưới | suy ra | **Đạt (suy ra)** |
| Một luồng mỗi lần giữ | demote 27.6 / 31.6 / 35.6 s (cách 4 s) | 48.1 / 52.2 / 56.1 s | **Đạt** |
| Ô GPU còn lại ≥ 25 fps sau 60 s, theo `hw_disp` (cùng thước đo GĐ1) | 2 ô GPU, 30.4/30.4 | 2 ô GPU, 29.9/30.3 | **Đạt** |
| — theo `acq` (frame renderer nhận) | 22.4 / 22.8 | 21.5 / 24.2 | **Không đạt** (xem phân tích) |

**Về lý do.** Dòng `[gpu-governor] begin` **không ghi lý do**. Lý do được suy ra từ telemetry cùng lúc:
- `fps_collapse=1` trên adapter 0 ở mẫu log ngay trước mỗi demote.
- decode 8–16 % (ngưỡng demote decode là EMA > 90 %).
- mem 168–527/8312 (ngưỡng 90 %).

Chỉ còn nhánh collapse có thể kích hoạt `down`. Muốn tiêu chí đọc thẳng từ log thì cần thêm trường `reason=` vào
dòng `begin` (đề xuất cho GĐ3, chưa làm).

Log lượt 1 (rút gọn):
```
17:27:19.572 [lifecycle] stateChanged=1 ... (12 luồng mở)
17:27:24.574 [load-control] adapter=0 probe=valid decode=15.3 render=37.0 render3d=13.5 vp=37.0 copy=0.0 mem=527/8312 fps_collapse=1
17:27:27.603 [gpu-governor] begin player=...E17080 adapter=0 target=CPU origin=AUTO result=0
17:27:31.629 [gpu-governor] begin player=...485080 adapter=0 target=CPU origin=AUTO result=0
17:27:35.631 [gpu-governor] begin player=...BF6080 adapter=0 target=CPU origin=AUTO result=0
17:27:39.582 [load-control] adapter=0 probe=valid decode=12.1 render=35.5 render3d=24.0 vp=35.5 copy=0.0 mem=233/8312 fps_collapse=0
17:27:43.604 [gpu-governor] begin player=...14D080 adapter=0 target=GPU origin=AUTO result=0
17:27:49.586 [load-control] adapter=0 probe=valid decode=9.3 render=42.2 render3d=17.0 vp=42.2 copy=0.0 mem=335/8312 fps_collapse=1
17:27:50.613 [gpu-governor] begin player=...14D080 adapter=0 target=CPU origin=AUTO result=0
```
Cả 90 s: lượt 1 có 7 demote và 5 promote; lượt 2 cũng 7 demote và 5 promote. Mọi `confirmed ... success=1`, không có
cảnh báo `waiting for confirmation`. Mọi dòng adapter `probe=valid`. NVIDIA (adapter 1) luôn ~0.

**Quỹ đạo theo ô (lượt 1, `TRACE`; `G`/`S` = backend, số = disp/acq):**

| t | Ô GPU | disp ô GPU | acq (mọi ô) | Ghi chú |
|---|---|---|---|---|
| 5 s | 4 (ô 4, 6, 10, 11) | 29.5–30.6 | 9.2–9.8 | đang sụp: ô phần mềm disp 19–23 |
| 10 s | 3 (ô 4, 10, 11) | 29.6–30.0 | 13.4–15.0 | sau demote đầu tiên |
| 30 s | 2 (ô 3, 10) | 29.5–30.6 | 19.2–21.8 | sau 3 demote + 1 promote |
| 60 s | 1 (ô 3) | 30.4 | 18.0–22.4 | |
| 90 s | 2 (ô 2, 3) | 30.4 | 20.2–21.6 | |

Lượt 2 tương tự: t=10 có 3 ô GPU, acq 15.0–17.2; t=30 có 2 ô GPU, acq 16.8–19.6; t=60 có 2 ô GPU (disp 29.4/30.7),
acq 17.4–20.2.

Cửa sổ vẽ 46.0 fps (lượt 1) và 39.2 fps (lượt 2). VP engine Intel 34–35 %, 3D 18–24 %. CPU 43–50 % của máy.
Mọi ô decode 28.9–30.3 và publish 28.2–30.2, nhưng `sup` 5.9–8.2/s: renderer không kịp lấy.

### So với `report.md` §4 (cùng N=12, 400×333, mrf 30, AUTO, trước GĐ2)

| | Trước (report §4) | GĐ2 lượt 1 / 2 |
|---|---|---|
| Ô GPU / phần mềm | 12/0: governor còn nâng thêm | 2/10 cuối lượt (dao động 1–3 sau t=10 s) |
| Cửa sổ fps | 6.9 | 46.0 / 39.2 |
| Ô fps min/avg (disp) | 2.9/4.2 | 28.9/29.7 và 26.9/28.6 |
| VP % | 40.8 | 34.4 / 35.3 |

Hướng đúng như mong đợi: governor không còn đẩy thêm luồng vào vách VP, mà rút về phần mềm. Cửa sổ thoát khỏi mức
7–8 fps.

### Phân tích và giả thuyết (chưa kiểm chứng)

1. **Vòng promote/demote.** Cứ khoảng 14 s governor promote một luồng phần mềm (có thể là luồng khác mỗi lần; mỗi luồng
   bị demote có backoff 30 s), rồi 7 s sau demote lại vì `fps_collapse=1`. Collapse lặp lại ngay cả khi chỉ có 1–2 ô
   GPU, lúc VP chỉ 35 %.
   - Giả thuyết: khi đó collapse không do engine VP, mà do cửa sổ vẽ chậm (39–46 fps cho 12 ô, acq ≈ 21 ở **mọi** ô, kể
     cả ô phần mềm). Ô GPU thấy `shown < 0.9·expected` vì nút thắt nằm ở render loop/scene graph chung.
   - Tín hiệu fps-collapse hiện không tách được "GPU quá tải" với "cửa sổ/UI vẽ chậm". Hệ quả là luồng bị đẩy qua lại,
     tốn CPU cho mỗi lần dựng lại decoder (~50–90 ms mỗi lần).
   - Đề xuất cho GĐ3: chỉ tính collapse khi engine của adapter thật sự nóng, hoặc khi `shown` của ô GPU kém hơn ô phần
     mềm cùng cửa sổ. Nên đặt thêm hysteresis hoặc chặn promote lại sau một demote do collapse.
2. **acq ~21–24 thấp hơn ngưỡng 25** ở mọi ô, cả GPU lẫn phần mềm. Nó bị giới hạn bởi tốc độ vẽ của cửa sổ, không
   bởi decode. Theo thước đo của GĐ1 (`hw_disp`) thì đạt. Nếu tiêu chí muốn ý nghĩa "lên màn hình" thì không đạt, nhưng
   nguyên nhân nằm ngoài governor (12 ô với 10 ô scale phần mềm, `sup` ≈ 7/s).
3. **Thời điểm bắt đầu sụp** không có trong log: `adapter_health` cần 3 s giữ, governor thêm 3 s, log chỉ in mỗi 5 s.
   "≤ 10 s" được đo từ lúc mở luồng (giới hạn trên của thời gian từ khi sụp), nên tiêu chí vẫn chặt.

**Kết luận GĐ2: ĐẠT** theo các tiêu chí đã ghi:
- Telemetry theo từng GPU đầy đủ; iGPU budget 8.1 GB.
- Demote do collapse lần đầu sau 8 s, mỗi lần một luồng.
- Ô GPU còn lại 29.9–30.4 fps (`hw_disp`).

Lưu ý cho GĐ3:
- Lý do demote phải suy ra, vì log không có trường lý do.
- Có vòng promote/demote khi nút thắt nằm ở cửa sổ (giả thuyết 1).
- `acq` của mọi ô chỉ ~21–24.

## GĐ3 — Governor đa GPU + đường GPU phụ (2026-10-16, HEAD 51a9116)

SDK `dist/player-plugin` được cài lại từ HEAD; `player.dll` giống bản build. Lần khởi động này DXGI xếp NVIDIA là adapter 0, Intel là adapter 1. Qt chạy trên Intel (`run.ps1 -Vendor intel`), cửa sổ 1880×1020 trên màn hình nối Intel.
- **Clip:** `hevc_4k30_1080s.mp4`, ghép 3 lần `hevc_4k30_360s.mp4` bằng stream copy, vì player không lặp.
- **Máy:** 16 GB RAM, Core Ultra 5 250K Plus (Xe iGPU) + GTX 1650 4 GB.

Bench mới (commit `758fbbe`):
- `TRACE` ghi backend từng ô: `Q` = d3d11va-qt, `X` = d3d11va-shared (GPU phụ), `S` = phần mềm.
- Sau mỗi `TRACE` có dòng `DIST`, lưu trong JSON ở mục `timeline`. Dòng này gồm:
  - số ô theo backend;
  - CPU của tiến trình, tính theo core;
  - RAM trống;
  - fps min/avg theo backend.
- Log native được phân tích:
  - `[gpu-governor] begin/confirmed` vào JSON `governor`, in thành dòng `GOV`;
  - `[load-control]` vào `adapter_load`;
  - adapter được gắn nhãn vendor theo dòng `PROBE`.
- `BENCH_RAM_STOP_GB` (mặc định 1.0): khi RAM trống xuống dưới ngưỡng thì dừng, và báo cửa sổ `DIST` **trước** lúc dừng. Bench không đo trong lúc cạn RAM.
- `BENCH_LOAD=k:at:hold:after` ép tải NVDEC:
  - chạy k tiến trình `ffmpeg -hwaccel cuda` với `-threads 1 -extra_hw_frames 0`, không dùng `-re`;
  - chỉ kill các tiến trình do chính nó mở;
  - in các dòng `WINDOW_before/during/after`.
- `BENCH_ADD` thêm ô trong lúc chạy. Không dùng cho kết quả cuối (xem Bước 2).

Dữ liệu thô nằm ở `build/gpu_bench/g3s12*`, `g3s2*`, `g3s2b*`, `g3s2c*` (`*.log`, `*.json`, `*.player.log`).

### Bước 1 — N=24 4K30, `AUTO`, Qt trên Intel (`g3s12`)

Lúc mở có 4 ô GPU, cả 4 trên Intel (`d3d11va-qt`), và 20 ô phần mềm. Warm-up dự kiến 300 s, nhưng **bench dừng vì RAM ở t=245 s** (RAM trống 0.92 GB, xem mục RAM). Kết quả lấy từ các dòng `DIST` tới t=240 s.

| t | Intel (Q) | NVIDIA (X) | CPU (S) |
|---|---|---|---|
| 0 (mở) | 4 | 0 | 20 |
| 10 s | 5 | 0 | 19 |
| 60 s | 10 | 4 | 10 |
| 100–240 s | 12 | 6 | 6 (ổn định) |
| 300 s | không tới được (RAM) | | |

- **Promote:** 15 lần, mọi dòng `confirmed ... success=1`, không có demote.
  - 9 lần lên Intel (`choice=qt`) ở t=8–34 s, 65 s và 70 s.
  - 6 lần lên NVIDIA (`choice=headroom`) ở t=39–60 s và 87 s.
  - Intel được chọn trước; NVIDIA chỉ nhận luồng khi Intel không còn là ứng viên.
- **fps ở t=100–240 s**, min/avg của `video_display_fps` theo dòng `DIST`:
  - Intel 29.4/30.0, NVIDIA 29.4/30.1, CPU 29.2/29.7.
  - `acq` min: Intel 27.7, NVIDIA 28.6, CPU 26.8.
- **Tải lúc ổn định** (`[load-control]`, t=95–240 s), `fps_collapse=0` suốt:
  - Intel: decode 47–54 %, render3d 68–83 %, mem 3.6/8.3 GB.
  - NVIDIA: decode 70–76 %, 3D 6–9 %, mem 1.6/3.3 GB.
- **`SUMMARY` đo sau RAM_STOP không dùng.** Lúc đó ô chỉ 2 fps và acq ~0.8: đây là artifact của harness khi cạn RAM và đang tháo dỡ. Bench đã sửa để không đo sau RAM_STOP.

| Tiêu chí | Đo được | Kết quả |
|---|---|---|
| 4 luồng GPU lúc mở nằm trên GPU của Qt | 4/4 `d3d11va-qt` trên Intel | **Đạt** |
| Luồng CPU lần lượt lên GPU, Intel trước | 9 promote `qt`, rồi 6 promote `headroom` | **Đạt** |
| Khi Intel hết khoẻ thì có luồng `adapter=<NVIDIA>` `d3d11va-shared` | 6 luồng X trên adapter 0 (NVIDIA) | **Đạt** |
| Ô trên NVIDIA ≥ 25 fps | disp min 29.4, acq min 28.6 | **Đạt** |
| CPU của luồng phụ không hơn luồng Intel quá 1 core | < 0.1 core mỗi luồng X (xem mục CPU) | **Đạt** |

### Bước 2 — Ép quá tải NVIDIA

Thêm ô không ép được NVIDIA:
- Promote dừng ở ngưỡng 70 % EMA, nên `AUTO` không bao giờ đẩy NVIDIA qua ngưỡng demote 90 %.
- RAM cạn trước khi tới đó.

Vì vậy tải NVDEC được bơm từ ngoài bằng `ffmpeg -hwaccel cuda` (`BENCH_LOAD`).

| Lượt | Cấu hình | Phân bố trước tải | Kết quả |
|---|---|---|---|
| `g3s2` | N=16, 3 ffmpeg có `-re` | 12 Q / 4 X / 0 S, 0.25 core | RAM_STOP ở t=155 s (0.93 GB), 5 s sau khi bơm tải, nên không có số liệu |
| `g3s2b` | N=10, 2 ffmpeg không `-re`, tải t=120–240 s | 10 Q / 0 X / 0 S | NVIDIA decode 99–100 %, nhưng không có luồng X nào để demote |
| `g3s2c` | N=14, 2 ffmpeg không `-re`, tải t=150–270 s, hồi 180 s | 12 Q / 2 X / 0 S | NVIDIA decode 99.8–100.1 % từ 10:35:48 tới 10:37:35 (~2 phút); **không có dòng `target=CPU` nào** |

Dòng `WINDOW` của `g3s2b` và `g3s2c`:

| Lượt | Cửa sổ | Số ô Q (min–max) | Q disp min/avg | Số ô X (min–max) | X disp min/avg |
|---|---|---|---|---|---|
| g3s2b | trước (60–115 s) | 10–10 | 29.4/30.0 | 0 | — |
| g3s2b | trong tải (210–235 s) | 10–10 | 29.4/30.0 | 0 | — |
| g3s2b | sau (360–390 s) | 10–10 | 29.4/30.1 | 0 | — |
| g3s2c | trước (90–145 s) | 12–12 | 29.4/29.9 | 2–2 | 29.4/29.9 |
| g3s2c | trong tải (240–265 s) | 12–12 | 29.4/30.0 | 2–2 | 29.4/30.2 |
| g3s2c | sau (420–450 s) | 12–12 | 29.4/30.0 | 2–2 | 29.4/30.0 |

| Tiêu chí | Đo được | Kết quả |
|---|---|---|
| (a) Chỉ luồng trên NVIDIA bị demote (`target=CPU adapter=<NVIDIA>`, decode-hot) | `g3s2c`: NVIDIA decode ~100 % suốt ~2 phút, 0 dòng `target=CPU` | **KHÔNG ĐẠT** |
| (b) Số luồng `d3d11va-qt` trên Intel và fps của chúng không đổi (± 1 fps) | N=10: 10→10→10 ô, 30.0→30.0 fps. N=14: 12→12→12 ô, 29.9→30.0 fps | **Đạt** |
| (c) Luồng X được promote lại sau cooldown | không có demote nên không có gì để quay lại | **Không áp dụng** |

**Quan sát.** Hai luồng X vẫn giữ ~30 fps trong lúc NVDEC ở 100 %. NVDEC chia thời gian giữa các tiến trình, và 2 luồng 4K30 chỉ cần một phần nhỏ. Lần này người dùng không thấy ảnh hưởng, nhưng **luật governor như spec (demote decode-hot khi EMA decode > 90 % giữ 3 s) không tác động**. Đây là **lỗi cần điều tra trước GĐ4**; code thư viện chưa được sửa.

**Giả thuyết (chưa kiểm chứng).**
- `backend_governor_sample` coi một mẫu là không hợp lệ khi `decode_pct > 100`.
- Mẫu không hợp lệ xoá toàn bộ trạng thái tải của adapter (`memset`), gồm cả EMA và mốc `decode_hot`.
- PDH trả 100.1 % ở 5 trên 23 dòng log NVIDIA trong lúc tải. Log ghi 5 s một lần còn mẫu lấy mỗi 1 s, nên số mẫu vượt 100 % có thể nhiều hơn.
- Vì vậy mốc giữ 3 s có thể bị xoá liên tục.

Cách kiểm: log `why_down` và `decode_hot` ở mỗi mẫu, hoặc kẹp `decode_pct` về [0, 100] thay vì coi là không hợp lệ.

**RAM.** Tiến trình ffmpeg dùng để ép tải cũng tốn RAM hệ thống: bản gọn khoảng 221 MB RSS / 481 MB private mỗi tiến trình. Với N=16, 3 tiến trình là đủ đẩy RAM qua ngưỡng dừng.

### Bước 3 — Số luồng 4K30 tối đa trên máy này

| GPU | Tối đa đo được | Yếu tố giới hạn | Kỳ vọng spec |
|---|---|---|---|
| Intel (Qt, `d3d11va-qt`) | 12 | render3d EMA 68–83 %, chạm ngưỡng promote 70 % (decode chỉ 47–54 %) | ~20+ |
| NVIDIA (phụ, `d3d11va-shared`) | 6 | decode 70–76 %, chạm ngưỡng promote 70 % | thêm ~8–9 |
| CPU | 6 (ở N=24) | tổng N=24 bị RAM giới hạn (máy 16 GB, còn 0.9 GB trống) | — |

**Quan sát và gợi ý tinh chỉnh (GĐ3 không đổi ngưỡng).**
- Intel thiếu ~8 luồng so với spec. Nguyên nhân: ngưỡng promote 70 % EMA trên render3d chặn promote khi decode mới ~50 %. render3d ở đây là shader vẽ của cả cửa sổ 24 ô.
- Có thể xét một ngưỡng render riêng (ví dụ 80 %), hoặc dựa vào fps-collapse để phát hiện quá tải render.
- NVIDIA dừng ở 6 luồng vì cùng ngưỡng 70 %, áp lên decode. Ngưỡng demote là 90 %, nên khoảng 70–90 % đang bị bỏ trống.

### CPU: luồng phụ so với luồng Intel

CPU của tiến trình, lấy trung bình trên cửa sổ ổn định (`DIST`), khi không có luồng phần mềm:

| Lượt | Phân bố | CPU tiến trình |
|---|---|---|
| g3s2b | 10 Q / 0 X | 0.06 core |
| g3s2c | 12 Q / 2 X | 0.14 core |
| g3s2 | 12 Q / 4 X | 0.25 core |

- Từ bảng này: mỗi luồng X tốn ~0.05 core, mỗi luồng Q ~0.01 core. Luồng X thu nhỏ trên GPU phụ, tải NV12 cỡ ô về RAM, rồi scale phần mềm ra BGRA.
- Chênh lệch nhỏ hơn rất nhiều so với 1 core mỗi luồng: **Đạt**.
- Ở trạng thái 12/6/6 của Bước 1, tiến trình dùng trung bình 5.35 core, gần hết cho 6 luồng 4K giải mã phần mềm.

### RAM

- 24 luồng 4K: RAM trống giảm từ 5.9 GB xuống 0.92 GB trong 245 s; riêng tiến trình bench dùng hơn ~4 GB.
- Mỗi luồng promote lên Intel tốn thêm ~300 MB bộ nhớ chia sẻ (Intel mem 3.6/8.3 GB với 12 luồng).
- Trên máy 16 GB, khoảng 24 luồng 4K là trần thực tế, đến trước cả trần của GPU.

**Kết luận GĐ3: CHƯA ĐẠT.**
- Đạt: promote đa GPU đúng thứ tự; luồng trên GPU phụ ≥ 29 fps và tốn ít CPU; Intel không bị ảnh hưởng khi NVIDIA bão hoà.
- Không đạt: luồng trên NVIDIA **không bị demote** khi NVDEC ở 100 % suốt ~2 phút. Lỗi này phải điều tra trước GĐ4.

### Đo lại Bước 2 sau Task 16b (2026-10-16, HEAD 6a25d0b)

Sửa ở `6a25d0b`:
- `gpu_counters` kẹp tổng % theo engine về 100.
- Governor kẹp giá trị trong (100, 150] về 100.
- Mẫu không hợp lệ không còn xoá `decode_hot`/EMA khi mẫu hợp lệ cuối chưa quá 3 s.
- Log mới `demote-check` và `sample rejected`.

SDK được cài lại; `player.dll` trong `dist/player-plugin` giống bản build (SHA-256 `0A8FEE24…`). Cấu hình như `g3s2c`: Qt trên Intel, `AUTO`, `BENCH_LOAD=2:150:120:180` (2 ffmpeg CUDA gọn, không `-re`), RAM guard 1.0 GB, cửa sổ 1880×1020 trên màn hình Intel. DXGI: NVIDIA = 0, Intel = 1.

| Lượt | Cấu hình | Phân bố trước tải | Kết quả |
|---|---|---|---|
| `g3s2d` | N=14 | 14 Q / 0 X / 0 S | Cả 14 luồng lên Intel: render3d ~65–70 %, lần này không chạm ngưỡng 70 %. Không có luồng X để demote. NVIDIA 99.8–100.0 % từ 11:08:18 tới 11:10:15. (b) đạt: 14→14→14 ô, 30.0/29.9/29.9 fps |
| `g3s2e` | N=16 (để có luồng X) | 13 Q / 3 X / 0 S | Xem dưới |

`g3s2e`. Tải bắt đầu ở t=150 s (11:16:58); NVIDIA decode 99.6 % ở mẫu log đầu tiên (11:17:03).

| t (so với lúc bắt đầu tải) | Dòng log |
|---|---|
| +8.1 s | `[gpu-governor] adapter=0 demote-check decode_ema=96.7 hot_ms=3000 down=1 reason=decode-hot` |
| +8.2 / +9.2 / +10.2 s | 3× `begin ... target=CPU ... reason=decode-hot` → `confirmed ... actual=CPU success=1` (≈ 31 ms mỗi lần); đây là 3 luồng X trên NVIDIA |
| +120 s (tải dừng, 11:18:58) | `adapter=0 demote-check decode_ema=71.6 hot_ms=0 down=0 reason=none` |
| +126.2 / +131.3 / +136.3 s | 3× promote lại `target=GPU target_adapter=0(nvidia) choice=headroom reason=healthy success=1` |

| Tiêu chí | Đo được | Kết quả |
|---|---|---|
| (a) Chỉ luồng trên NVIDIA bị demote, lý do decode-hot | 3/3 luồng X demote ở +8–10 s, tức ~5 s sau khi bão hoà. Có 3 dòng `target=CPU`, cả 3 `decode-hot`; không có luồng Intel nào bị demote | **Đạt** |
| (b) Số ô Q trên Intel và fps không đổi | `WINDOW`: 13→13→13 ô, disp avg 30.0 → 29.9 → 30.0, min 29.4. Intel render3d tăng từ 71–72 % lên 74–80 %, vì 3 luồng S cũng vẽ trên Intel | **Đạt** |
| (c) Luồng X quay lại sau tải | 3/3 quay lại NVIDIA 6–16 s sau khi tải dừng, mỗi luồng cách nhau 5 s (`GPU_PROMOTE_OBSERVE_MS`) | **Đạt** |

- **Cooldown.** Demote kiểu decode-hot không đặt cooldown cho adapter. Backoff mỗi luồng `GPU_STREAM_RETRY_MS` (30 s) đã hết từ t≈190 s, trong khi tải còn chạy. Vì vậy thứ giữ luồng ở CPU là điều kiện "khoẻ" (EMA < 70 % suốt 5 s), không phải backoff.
- **CPU.** Trong tải, 3 luồng S tốn 1.77 core. Trước và sau tải là 0.19 / 0.17 core.
- **Log `sample rejected`.** Chỉ xuất hiện một lần, lúc khởi động (`reason=probe-unknown`, trước khi PDH có mẫu đầu). Lúc bão hoà không có lần nào, nên phép kẹp hoạt động đúng.

Dữ liệu thô: `build/gpu_bench/g3s2d*`, `g3s2e*`.

**Kết luận GĐ3 sau Task 16b: ĐẠT** cả (a), (b), (c) ở Bước 2. Bước 1 và Bước 3 giữ kết quả cũ. N=14 không còn tạo được luồng X, vì phân bố Intel/NVIDIA phụ thuộc render3d của Intel lúc chạy (12 ô ở g3s2c, 14 ô ở g3s2d). Do đó lượt đạt dùng N=16.

## GĐ4 — Chọn GPU render cho Qt (2026-10-16, HEAD cb5a222)

SDK `dist/player-plugin` được cài lại từ HEAD; `player.dll` giống bản build (SHA-256 `75FB496A…`). PATH không có
`C:\Qt`. Clip `hevc_4k30_360s.mp4` (HEVC 4K30), `AUTO`, mrf 30, N=8 (lưới 3×3, ô ~533×300), cửa sổ 1600×900.

**Cấu hình máy lúc đo khác giả định của plan.**
- `EnumDisplayDevices`: chỉ một màn hình đang bật, Dell P2722H (HDMI) trên `\.\DISPLAY5` = Intel, và nó là màn hình chính. Bốn đầu ra NVIDIA (`DISPLAY1`–`4`) đều không gắn desktop.
- `adapters.py` (nay in thêm `EnumOutputs`): `0 intel … \.\DISPLAY5[0, 0, 1920, 1080]`, `1 nvidia …` (không có output).
- Vì DXGI xếp theo màn hình chính, lần khởi động này **Intel = index 0, NVIDIA = index 1**, ngược với plan ("index 0 = NVIDIA").
- Không đổi cài đặt màn hình (ràng buộc của task).

Bench mới (commit `test(bench)` trước commit này):
- `BENCH_WIDGET=1`: đặt `grid.qml` trong `QQuickWidget` + `QMainWindow`, đúng đường của VMS/app. Đếm frame qua `quickWindow().afterFrameEnd`.
- `BENCH_SELECT_ADAPTER=1`: gọi `select_render_adapter()` trước `QApplication`, như `app/main.py`, và in dòng `RENDER_ADAPTER`.
- `BENCH_GRAB=s`: chụp điểm ảnh màn hình của vùng view bằng `QScreen.grabWindow(0, …)`. In độ lệch chuẩn luma theo ô (ô đen ≈ 0) và lưu PNG.
- `BENCH_MOCK_ADAPTER_COUNT`: giả số GPU mà `select_render_adapter()` thấy.
- `adapters.py`: liệt kê output (màn hình) của từng adapter, kèm `output_rect(vendor)`.

Mọi lượt đều chạy với `QT_LOGGING_RULES=qt.rhi.general=true`. Trước mỗi lượt: RAM trống 5.1–5.4 GB, NVIDIA 736–850 MiB (đạt).

### Bước 1 — Không đặt env (`g4s1`, 75 s, N=8)

| Bằng chứng | Giá trị |
|---|---|
| `app/main.py` (chạy 15 s, rồi tự kill tiến trình của mình) | `render adapter luid=0x00000000:0x0000b0cb QT_D3D_ADAPTER_INDEX=0` và `[qt.debug] Adapter 0: 'Intel(R) Graphics' … using this adapter` |
| Bench `RENDER_ADAPTER` | `luid=0x00000000:0x0000b0cb QT_D3D_ADAPTER_INDEX=0` |
| `qt.rhi.general` | `Adapter 0: 'Intel(R) Graphics' (vendor 0x8086 …)` / `using this adapter` |
| PROBE | `adapter=0 luid=…b0cb vendor=0x8086 igpu=1 vdec_engines=2`; `adapter=1 luid=…9701 vendor=0x10de vdec_engines=1` |
| 4 luồng đầu | 4× `VI_FIRST_FRAME … 3840x2160 backend=d3d11va-qt` (4 luồng còn lại: `software`); mọi `codec mask … qt_adapter=0` (Intel) |
| Promote | 4× `begin … target_adapter=0 choice=qt` → `confirmed success=1` (t≈8–23 s). Lúc đo: 8 Q / 0 X / 0 S |
| fps ô (cửa sổ 45 s) | disp min/avg **29.4/29.9**, acq min/avg 29.6/29.8, `shader` ×8, cửa sổ 59.9 fps, CPU 0.06 core |
| Tải | Intel videodecode 57.6 %, 3d 47.4 %, VP 0 %; NVIDIA 0 % |
| Ảnh | `GRAB` 8 ô: std luma 55.7–56.2 (thanh màu) |

Kết quả: **Đạt.** Lưu ý: ở cấu hình máy này Intel đã là index 0, nên `select_render_adapter` không đổi adapter so với
mặc định của Qt. Nó chỉ đặt `QT_D3D_ADAPTER_INDEX=0`. Trường hợp "phải đổi khỏi index 0" được kiểm ở Bước 3, qua
override LUID sang NVIDIA (index 1). Trường hợp này đã được đo trực tiếp ở lượt chạy lại bên dưới.

#### Chạy lại với NVIDIA = DXGI 0 (2026-10-16, HEAD 21ac521)

Người dùng đổi màn hình chính. Cấu hình máy lúc này (không đổi gì thêm):
- DXGI 0 = NVIDIA GTX 1650 (luid `…9701`), output `\.\DISPLAY1` [0,0,1920,1080], màn hình chính.
- DXGI 1 = Intel (luid `…b0cb`), output `\.\DISPLAY5` [-1920,0,0,1080].

Bench: `C:\tmp\g4run.ps1` không đặt `QT_D3D_ADAPTER_INDEX` / `PLAYER_RENDER_ADAPTER`, `BENCH_WIDGET=1`, `BENCH_SELECT_ADAPTER=1`,
`BENCH_TOPMOST=1`, N=8, `AUTO`, mrf 30, cửa sổ 1600×900 ở (60,60), tức là trên DISPLAY1 (NVIDIA). Warm 30 s, đo 45 s, `BENCH_GRAB=60`.
Trước mỗi lượt: RAM trống 6.1–6.6 GB, NVIDIA 856–926 MiB (đạt).

| Bằng chứng | `g4s1c` (không env) | `g4s3c_off` (đối chứng, `PLAYER_RENDER_ADAPTER=off`, warm 8 s / đo 15 s) |
|---|---|---|
| `RENDER_ADAPTER` | `luid=0x00000000:0x0000b0cb QT_D3D_ADAPTER_INDEX=1` | `luid=none QT_D3D_ADAPTER_INDEX=unset` |
| `qt.rhi.general` using | `Adapter 1: 'Intel(R) Graphics'` | `Adapter 0: 'NVIDIA GeForce GTX 1650'` (mặc định của Qt) |
| PROBE | `adapter=0 …9701 nvidia vdec_engines=1`; `adapter=1 …b0cb intel igpu=1 vdec_engines=2` | như cột trái |
| 4 luồng đầu | 4× `VI_FIRST_FRAME 3840x2160 backend=d3d11va-qt`; mọi `codec mask … qt_adapter=1` (Intel) | — |
| Promote | 4× `target_adapter=1 choice=qt` → 4× `confirmed success=1`; lúc đo 8 Q / 0 X / 0 S | 2× `target_adapter=0 choice=qt` + 2× `target_adapter=1 choice=headroom`; cuối lượt 6 Q (NVIDIA) + 2 X (Intel) |
| fps ô | disp min/avg **29.4/29.7**, acq 29.4/29.7, dec 30.4/30.7; cửa sổ 56.9 fps | disp min/avg 28.4/29.7 (2 ô X vừa promote trong cửa sổ đo); cửa sổ 59.1 |
| Đường vẽ | `shader` ×8 | `vp` ×6 (Q trên NVIDIA), 2 ô X |
| Tải Intel vdec / 3d / VP / copy | 44.8 / 44.4 / **0** / 9.1 | 16.4 / 2.0 / 27.2 / 0 |
| Tải NVIDIA vdec / 3d / VP / copy | 0 / 12.0 / 0 / 0.2 | 74.6 / 6.9 / 0 / 0.1 |
| Ảnh (`GRAB`, std luma 8 ô) | 55.7–56.2, thanh màu | 54.6–55.8 |

- `app/main.py` (app demo thật, `PLAYER_PLUGIN_ROOT=dist/player-plugin`, không env adapter; chạy 15 s rồi kill PID của chính mình): `render adapter luid=0x00000000:0x0000b0cb QT_D3D_ADAPTER_INDEX=1` và `[qt.debug] Adapter 1: 'Intel(R) Graphics' … using this adapter`.
  - Chạy không có `PLAYER_PLUGIN_ROOT` thì app dừng vì `qml/Player` trong source chưa đủ ("run cmake --install first"). Đây là cấu hình chạy, không phải lỗi chọn adapter.
- Cửa sổ trên màn hình NVIDIA trong khi Qt render trên Intel tạo chi phí chép chéo: Intel copy 9.1 %, NVIDIA 3d 12.0 %. Render loop của cửa sổ đạt 56.9 fps (mốc khi cửa sổ cùng GPU là 59.8–59.9). Khớp với Bước 2.
- Log: chỉ có loạt `Could not find ref with POC` lúc promote software → `d3d11va-qt`. Không có `0x887A…`, không có demote.

Kết quả: **Đạt.** `select_render_adapter` thật sự đổi Qt khỏi mặc định (NVIDIA, index 0) sang Intel (index 1).

### Bước 2 — Cửa sổ trên màn hình của GPU kia

**Chạy lại 2026-10-16, HEAD 1bf42be, bench `d07b655`.** Cấu hình máy lúc này:
- DXGI 0 = Intel (luid `…b0cb`), output `\.\DISPLAY5` [0,0,1920,1080], màn hình chính.
- DXGI 1 = NVIDIA GTX 1650 (luid `…9701`), output `\.\DISPLAY1` [1920,0,3840,1080], đang bật, không phải màn hình chính. `adapters.output_rect('nvidia')` = `[1920, 0, 3840, 1080]`.
- Cả hai màn hình chạy 60 Hz. Không đổi cài đặt màn hình.

Không đặt env, nên `select_render_adapter` chọn Intel. Mọi lượt in `RENDER_ADAPTER luid=0x00000000:0x0000b0cb QT_D3D_ADAPTER_INDEX=0`, và
`qt.rhi.general` in `Adapter 0: 'Intel(R) Graphics' (vendor 0x8086 …)` / `using this adapter`. Bench `BENCH_WIDGET=1`, N=8, `AUTO`, mrf 30,
cửa sổ 1600×900, warm 30 s, đo 45 s, `BENCH_GRAB=60`.

Bench mới:
- `BENCH_MOVE=at:x:y[:g…]`: dời cửa sổ giữa lượt (`QMainWindow.move`), in `MOVE` kèm màn hình trước/sau, rồi `GRAB` lại sau g giây.
- `BENCH_TOPMOST=1`: giữ cửa sổ trên cùng để `GRAB` chụp đúng cửa sổ bench. Lượt `g4s2b_nvmon` đầu tiên chưa có cờ này: ảnh chụp bị cửa sổ VS Code che, nên ảnh đó bị loại (fps vẫn khớp, xem dưới).

Trước mỗi lượt: RAM trống 6.9–7.4 GB, NVIDIA 793–805 MiB (đạt).

| Lượt | Vị trí cửa sổ | disp min/avg | acq min/avg | Cửa sổ (fps) | Intel vdec / 3d / VP / copy | NVIDIA 3d / copy | Ảnh (std luma 8 ô) |
|---|---|---|---|---|---|---|---|
| `g4s2b_intel` (mốc) | DISPLAY5 (Intel), (60,60) | **30.0/30.5** | 28.5/29.2 | 59.8 | 52.9 / 44.8 / 0 / 0 | 0 / 0 | 55.7–56.2 |
| `g4s2b_nvmon` | DISPLAY1 (NVIDIA), (1980,60), mở sẵn ở đó | **29.4/30.0** | 29.7/29.7 | 51.2 | 60.0 / 47.7 / 0 / **11.8** | **11.3** / 0.1 | 55.7–56.3 |
| `g4s2b_move` | DISPLAY5, dời sang DISPLAY1 lúc t=32 s (trong cửa sổ đo) | **29.9/29.9** | 29.4/29.4 | 51.0 | 58.4 / 51.0 / 0 / 0.0 | 10.6 / 0.0 | sau dời 0.5/1/2/5/15 s và t=60: 55.1–56.2 |
| `g4s2b_nvmon` lượt đầu (ảnh bị che) | DISPLAY1 | 29.9/29.9 | 29.0/29.3 | 52.1 | 54.8 / 47.9 / 0 / 12.4 | 12.8 / 0.2 | bị loại |

Mọi lượt: 8/8 `d3d11va-qt` trên Intel, `shader` ×8, ổn định cả cửa sổ đo; drops 0.

- **Ảnh.** Không có ô đen ở cả hai cách. Lượt dời: `MOVE t=32.0 … screen DELL P2722H (2) -> DELL P2722H (1)`. Ảnh chụp từ 0.5 s sau khi dời đã có thanh màu (std 55.4–56.0, mean ~127), giống mốc.
- **fps ô so với mốc.** disp min −2.0 % (30.0 → 29.4), avg −1.6 % (30.5 → 30.0). acq không giảm (29.2 → 29.7). Đạt ngưỡng ≤ 10 %.
  - Lượt dời: dòng TRACE t=40, gồm cả lúc dời, có acq 28.6–28.8, so với 29.4–29.9 ở các dòng trước và sau. Hụt khoảng 1 fps trong 10 s rồi hồi.
- **Chi phí chép chéo adapter.**
  - Không lượt nào dùng VP của Intel (0 %), và engine copy của NVIDIA ≈ 0 %.
  - Khi cửa sổ mở sẵn trên DISPLAY1, chi phí là Intel copy 11.8–12.4 % (chép swapchain ra khỏi Intel) và NVIDIA 3d 11.3–12.8 % (DWM của NVIDIA dựng lại).
  - Lượt dời giữa chừng có NVIDIA 3d 10.6 % nhưng Intel copy 0 %. PDH lấy mẫu ở t≈40–43 s, sau khi dời. Có thể sau khi dời, DWM chọn đường khác (NVIDIA tự đọc bề mặt Intel). Chưa kiểm chứng.
- **Cửa sổ (render loop của `QQuickWidget`) giảm từ 59.8 xuống 51.0–52.1 fps** khi cửa sổ ở màn hình NVIDIA. Ô vẫn đủ 30 fps vì mrf 30 thấp hơn nhiều.
  - Giả thuyết (chưa kiểm chứng): Qt/DXGI canh nhịp theo vblank của Intel trong khi DWM trình chiếu trên màn hình NVIDIA, hoặc bước chép chéo kéo dài mỗi lần present.
  - Hệ quả: mrf 60 trên màn hình NVIDIA sẽ không đạt 60.
  - Cấu hình ngược (Qt NVIDIA, màn hình Intel, bên dưới) chỉ giảm còn 59.3.
- **Log.** Chỉ có loạt `Could not find ref with POC` / `hardware accelerator failed to decode picture` / `Failed to execute` lúc promote software → `d3d11va-qt` (t≈7 s và 17 s, như Bước 1 và GĐ3).
  - Không có lỗi nào lúc dời cửa sổ.
  - Không có device lost / `0x887A…` và không có demote.
  - `qt.rhi` không báo lỗi.

Kết quả: **Đạt.**

#### Cấu hình ngược (đo lần đầu, HEAD cb5a222)


Lần đo đầu (HEAD cb5a222) không có màn hình nào nối NVIDIA đang bật, nên chỉ đo được **cấu hình ngược**, cùng đường sao chép chéo adapter: Qt trên NVIDIA (`QT_D3D_ADAPTER_INDEX=1`),
cửa sổ trên màn hình Intel. Lượt `g4s2_xadapter`, 75 s, N=8.

| | Bước 1 (Qt = GPU màn hình) | Qt khác GPU màn hình | Chênh |
|---|---|---|---|
| fps ô disp min/avg | 29.4/29.9 | 29.4/30.0 | 0 % |
| acq min/avg | 29.6/29.8 | Q 29.7/29.8, X 29.8/29.8 | 0 % |
| Cửa sổ (fps) | 59.9 | 59.3 | −1 % |
| Phân bố | 8 Q | 5 Q (NVIDIA, `vp`) + 3 X (Intel = GPU phụ, đường tải về) | |
| Ảnh | std 55.7–56.2 | std 55.6–56.1, không ô đen | |
| Tải | Intel VP 0 % | NVIDIA videodecode 74.9 %, 3d 23.7 %, copy 5.4 %; Intel VP 50.3 % (thu nhỏ của 3 luồng X) | |

- Chi phí trình chiếu chéo adapter: engine copy của NVIDIA 5.4 % (Bước 1: 0 %), do DWM chép swapchain sang GPU của màn hình. fps không đổi.
- Kết quả: **Đạt cho cấu hình ngược**: hình đúng, fps giảm ≤ 10 %.
- Giả thuyết lúc đó: chiều Intel → NVIDIA sẽ tốn engine copy của Intel. Lượt chạy lại bên dưới xác nhận điều này (Intel copy 11.8 %).

### Bước 3 — Ghi đè

| Lượt (20 s) | Env | `RENDER_ADAPTER` | `qt.rhi.general` using | Kết quả |
|---|---|---|---|---|
| `g4s3_off` | `PLAYER_RENDER_ADAPTER=off` | `luid=none QT_D3D_ADAPTER_INDEX=unset` | Adapter 0 Intel (mặc định của Qt) | **Đạt**: không đặt env, Qt theo mặc định. 8/8 `d3d11va-qt`, disp min 29.4 |
| `g4s3_preset` | `QT_D3D_ADAPTER_INDEX=1` | `luid=none QT_D3D_ADAPTER_INDEX=1` | Adapter 1 NVIDIA | **Đạt**: giá trị đặt sẵn được giữ, dù khuyến nghị là Intel. 5 Q + 3 X, disp min 29.0 |
| `g4s3_luid` | `PLAYER_RENDER_ADAPTER=0x00000000:0x00009701` | `luid=…9701 QT_D3D_ADAPTER_INDEX=1` | Adapter 1 NVIDIA | **Đạt** (thêm): LUID → index 1 tới được `QQuickWidget` qua env |

Ở cấu hình này "mặc định = index 0" là Intel, nên lượt `off` không phân biệt được với lượt tự chọn về adapter.
Khác biệt nằm ở env: `unset` thay vì `0`.

### Bước 4 — Máy 1 GPU

Không đo vật lý được: máy có 2 GPU, và task cấm tắt thiết bị trong Device Manager. Đã kiểm:

- (a) `test_python_sdk.RenderAdapterTests.test_single_gpu_noop` đạt (19/19 test OK), cùng `test_gpu_counters` `single_gpu` (ctest đạt).
- (b) Lượt `g4s4_mock1`: `BENCH_MOCK_ADAPTER_COUNT=1` thay `player_gpu_adapter_count()` mà `select_render_adapter` thấy. Kết quả: `RENDER_ADAPTER luid=none QT_D3D_ADAPTER_INDEX=unset`, Qt dùng mặc định (Adapter 0). 8/8 `d3d11va-qt`, disp min/avg 27.5/29.6.
  - Lượt chỉ 15 s; 3 ô vừa promote trong cửa sổ, nên min thấp hơn.
  - Core vẫn thấy 2 GPU, nên đây chỉ kiểm nhánh no-op của Python, không kiểm toàn bộ máy 1 GPU.

Kết quả: **Không đo vật lý**. Logic no-op đạt ở test và lượt giả lập.

### Kết luận GĐ4

**ĐẠT một phần.**
- Bước 1, 2 và 3 đạt. Bước 1 và Bước 3: chọn Intel theo số engine, `qt.rhi.general` xác nhận, 4 luồng đầu `d3d11va-qt` trên Intel, ô 29.4–30 fps; `off`, index đặt sẵn và override LUID đều đúng.
- Bước 2 (chạy lại ở HEAD 1bf42be): Qt trên Intel, cửa sổ trên DISPLAY1 nối NVIDIA, cả mở sẵn lẫn kéo sang giữa lượt. Không đen; fps ô −2 % min / −1.6 % avg; Intel copy ~12 %, NVIDIA 3d ~11 %. Render loop của cửa sổ chỉ đạt ~51 fps trên màn hình NVIDIA (ghi nhận, chưa ảnh hưởng ô mrf 30). Cấu hình ngược: không đen, fps −0 %, copy NVIDIA +5.4 %.
- Bước 4 chưa đo trên máy 1 GPU thật.

- Bước 1 chạy lại ở HEAD 21ac521 với NVIDIA = DXGI 0 (màn hình chính): không đặt env thì chọn Intel, `QT_D3D_ADAPTER_INDEX=1`, `qt.rhi.general` dùng Adapter 1 Intel; lượt đối chứng `off` cho Qt về NVIDIA (index 0, `vp`). 8 Q `shader`, disp min/avg 29.4/29.7, Intel VP 0 %. `app/main.py` cũng in index 1 / Intel.

Còn mở: Bước 4 trên máy 1 GPU thật.

Dữ liệu thô: `build/gpu_bench/g4s1*` (gồm `g4s1c*`), `g4s2_xadapter*`, `g4s2b_*`, `g4s3_*`, `g4s3c_off*`, `g4s4_mock1*` (`*.log`, `*.json`, `*_grab.png`,
`*.player.log`).
