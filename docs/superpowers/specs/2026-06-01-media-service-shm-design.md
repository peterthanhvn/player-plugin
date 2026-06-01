# Media Service + Shared Memory — Design

**Date:** 2026-06-01
**Status:** Approved (design); pending implementation plan

## Goal

Tách việc decode khỏi app hiển thị. Một **media service** (1 process) mở N stream,
decode ra frame RGB24, ghi vào **named shared memory**. App demo (PySide6) chỉ đọc
frame từ shared memory và vẽ lên lưới — không còn tự decode trong process của nó.

## Decisions (chốt qua brainstorming)

| Vấn đề | Lựa chọn |
|---|---|
| Ngôn ngữ service | C, tái dùng `player.c` qua public API |
| Cơ chế shared memory | Named shared memory (CreateFileMapping, không backing file) |
| Đồng bộ writer/reader | Double-buffer + sequence counter (lock-free) |
| Kích thước frame | Scale về size cố định (cấu hình), RGB24 |
| Cấu hình & vòng đời | Đọc `config.json`, service chạy độc lập |

## Architecture

```
config.json  (frame_w, frame_h, danh sách N stream)
      │
      ▼
┌──────────────────────────────────────────────────┐
│  media_service.exe   — 1 process duy nhất          │
│                                                    │
│  Player 0     Player 1    ...   Player N-1         │
│  (read+decode pipeline, đã có trong player.c)      │
│     │ frame_cb   │ frame_cb        │ frame_cb      │
│     ▼            ▼                  ▼               │
│  ghi slot 0   ghi slot 1        ghi slot N-1       │
└─────┬──────────────────────────────────┬──────────┘
      │     Named Shared Memory           │
      ▼     Local\media_shm               ▼
   [ header | slot 0 | slot 1 | ... | slot N-1 ]
      ▲
      │ mmap read-only (tagname)
┌─────┴──────────────────────────────────────────────┐
│  demo_multi_player.py  — chỉ đọc                    │
│  QTimer 30fps → đọc từng slot → QImage → paint      │
└─────────────────────────────────────────────────────┘
```

**Nguyên tắc cốt lõi:** `player.c` / `player.h` **không sửa**. Service chỉ là một
consumer mới dùng public API có sẵn:
`player_create` → `player_set_display_size(w,h)` (ép sws_scale ra size cố định) →
`player_set_frame_callback(slot_writer)` → `player_open(url, id, index)`.
Thiết kế không phụ thuộc vào nguồn dữ liệu nội bộ của `player.c` (RTSP trực tiếp hay
custom client) — chỉ phụ thuộc API công khai. Vì vậy mỗi entry config mang đủ
`url`, `id`, `index` để khớp đúng chữ ký `player_open`.

## Shared Memory Layout

### Global header (đầu vùng nhớ)

| field | kiểu | ý nghĩa |
|---|---|---|
| magic | uint32 | nhận diện vùng nhớ hợp lệ (`0x4D454431` = "MED1") |
| version | uint32 | version layout |
| slot_count | uint32 | số stream N |
| frame_w | uint32 | width cố định mọi frame |
| frame_h | uint32 | height cố định mọi frame |
| frame_size | uint32 | = frame_w × frame_h × 3 (RGB24) |

### Mỗi slot (lặp N lần, sau header)

| field | kiểu | ý nghĩa |
|---|---|---|
| seq | uint32 (atomic) | bộ đếm thế hệ; reader dùng để phát hiện torn read |
| active_index | uint32 | buffer nào (0/1) đang giữ frame mới nhất |
| status | uint32 | 0=chưa có frame, 1=đang chạy, 2=lỗi |
| frame_no | uint64 | số frame đã ghi (app tính fps) |
| buffer[2][frame_size] | byte | double-buffer RGB24 |

Mọi field số nguyên căn theo alignment tự nhiên; header và slot có kích thước cố
định để C và Python tính offset giống hệt nhau. Tổng kích thước SHM =
`sizeof(header) + N × sizeof(slot)`.

### Giao thức double-buffer + sequence (lock-free)

**Writer (callback trong service):**
1. Xác định `back = 1 - active_index`.
2. `memcpy` frame mới vào `buffer[back]`.
3. Đặt `active_index = back`.
4. `seq++` (atomic), `frame_no++`.

**Reader (app):**
1. Đọc `seq0 = seq`.
2. Đọc `active_index`, copy `buffer[active_index]` ra buffer riêng.
3. Đọc `seq1 = seq`.
4. Nếu `seq0 == seq1` → frame toàn vẹn; nếu khác → thử lại (tối đa vài lần rồi bỏ qua frame).

Không cần mutex liên tiến trình. Một writer / nhiều reader.

## Components

### 1. `shm_layout.h`
Định nghĩa struct dùng chung (header + slot), macro tên SHM (`SHM_NAME`,
`SHM_MAGIC`, `SHM_VERSION`), helper tính offset slot. Đây là "hợp đồng" giữa C và
Python; Python mirror lại bằng `ctypes.Structure` đúng layout.

### 2. `media_service.c`
- Parse `config.json` (frame_w/h + list stream).
- `CreateFileMapping` tạo named SHM, ghi global header.
- Với mỗi stream: `player_create` → `player_set_display_size(w,h)` →
  `player_set_frame_callback(slot_writer, &slot_ctx)` → `player_open(url,id,index)`.
  Nếu open lỗi → `slot.status = 2`, log, tiếp tục stream khác.
- `slot_writer`: thực hiện giao thức writer ở trên, set `slot.status = 1`.
- Vòng lặp chính chờ tín hiệu thoát (SetConsoleCtrlHandler / Ctrl-C).
- Khi thoát: `player_destroy` tất cả, `UnmapViewOfFile` + `CloseHandle`.

### 3. `config.json`
```json
{
  "frame_w": 640,
  "frame_h": 360,
  "streams": [
    { "url": "rtsp://...", "id": "1", "index": 0 },
    { "url": "rtsp://...", "id": "2", "index": 0 }
  ]
}
```
Parse bằng cách tự viết tối giản trong C (không thêm dependency cJSON) — đủ cho cấu
trúc cố định này.

### 4. `demo_multi_player.py` (sửa)
- Bỏ phần nạp `player.dll` qua ctypes.
- Thêm `ShmReader`: `mmap.mmap(-1, size, tagname="Local\\media_shm")`, đọc header →
  `slot_count`, `frame_w/h`.
- Lưới tự suy ra từ `slot_count` (giữ logic `ceil(sqrt)` hiện có).
- QTimer 30fps: mỗi widget đọc slot theo giao thức seq → `QImage(Format_RGB888)` → paint.
- `status==2` hoặc `seq==0` → vẽ "NO SIGNAL".
- Nếu chưa mở được SHM (service chưa chạy) → retry mỗi 1s.

### 5. `CMakeLists.txt`
Thêm target executable `media_service` (link `player` + FFmpeg + Threads + ws2_32).
`player.c`/`player.h` giữ nguyên.

## Error Handling

- **Stream mở lỗi** (`player_open < 0`): `slot.status = 2`, log, các stream khác vẫn chạy. App hiện NO SIGNAL.
- **Stream rớt giữa chừng**: read thread trong `player.c` thoát khi đọc lỗi → frame ngừng cập nhật (`seq` đứng yên). Auto-reconnect KHÔNG nằm trong bản này (YAGNI) — để tính năng riêng sau.
- **App chạy trước service**: `OpenFileMapping` thất bại hoặc magic sai → app retry mỗi 1s tới khi service sẵn sàng.

## Testing

- **Unit test giao thức SHM** (không cần FFmpeg): ghi pattern đã biết vào slot theo giao thức writer, đọc lại bằng reader, kiểm tra `seq` chẵn + dữ liệu khớp + mô phỏng phát hiện torn read. Logic thuần, test độc lập.
- **Smoke test service**: config 1–2 nguồn (file video local hoặc RTSP đã biết tốt) → 1 reader nhỏ dump 1 frame ra PNG để xác nhận bằng mắt.
- **Integration**: chạy service + app, kiểm tra grid hiện hình.

## Out of scope (bản này)

- Auto-reconnect khi camera rớt.
- Điều khiển động (thêm/bớt stream lúc chạy) — config tĩnh lúc khởi động.
- Nhiều app reader đồng thời với size hiển thị khác nhau (service xuất 1 size cố định).
