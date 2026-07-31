# Core AVFrame API + MSVC Port — Implementation Plan (Plan 1/3)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Chuyển core player từ "xuất RGB24 đã scale qua callback" sang "xuất AVFrame YUV qua handle đếm tham chiếu", đồng thời port từ pthread/MinGW sang Win32/MSVC, để tầng plugin C++ ở Plan 2 render thẳng lên GPU.

**Architecture:** Tách `player.c` (hiện 600 dòng làm mọi thứ) thành các unit nhỏ có ranh giới rõ: `thread_compat.h` (nguyên thủy đồng bộ Win32), `packet_queue.c` (hàng đợi read→decode), `pix_fmt_map.c` (ánh xạ AVPixelFormat → PlayerPixFmt), `frame_slot.c` (slot giữ frame mới nhất + `PlayerFrame` đếm tham chiếu), và `player.c` (chỉ còn pipeline + API công khai). Mỗi unit có test riêng chạy được mà không cần stream thật.

**Tech Stack:** C11, MSVC 2022 x64, FFmpeg 6.x (avcodec 60) tại `C:/ffmpeg`, CMake ≥ 3.21 với generator "Visual Studio 17 2022", CTest.

**Spec:** [2026-07-31-multi-camera-qml-demo-design.md](../specs/2026-07-31-multi-camera-qml-demo-design.md)

---

## Sai khác so với spec (có chủ ý)

Spec ghi bố cục core là `core/player.c, player.h`. Plan này tách thêm 4 file nội bộ
(`thread_compat.h`, `packet_queue.{h,c}`, `pix_fmt_map.{h,c}`, `frame_slot.{h,c}`).
Lý do: các unit này phải **unit-test được mà không cần mở stream thật** — đó chính
là điều kiện để chặng 1 tự chứng minh mình đúng như spec yêu cầu. API công khai
trong `player.h` không đổi so với spec.

Kéo theo đó, spec ghi một file test là `tests/test_queue.c`; plan này tách thành 4
file test theo đúng 4 unit, đặt tên khớp tên unit (`tests/test_packet_queue.c`,
`tests/test_frame_slot.c`, …) để khi một test đỏ thì biết ngay unit nào hỏng.

## Điều kiện trước khi bắt đầu

Working tree hiện có thay đổi chưa commit ở `player.c` (log số packet trong queue)
và `example/demo_multi_player.py`. Commit chúng trước, nếu không chúng sẽ bị trộn
vào các commit của plan này:

```bash
git add player.c example/demo_multi_player.py
git commit -m "chore: log packet queue depth"
```

Phần log queue đó **được giữ lại** khi chuyển `pq_*` sang `core/packet_queue.c` ở Task 3.

## File Structure

| File | Trách nhiệm |
|---|---|
| `CMakeLists.txt` | thay thế hoàn toàn: MSVC-only, target `player` + các test, CTest |
| `build.ps1` | thay `build.sh`; cấu hình + build bằng VS 2022 generator |
| `core/thread_compat.h` | mutex/cond/thread/atomic trên Win32 — header-only |
| `core/packet_queue.h` / `.c` | hàng đợi AVPacket giữa read thread và decode thread |
| `core/pix_fmt_map.h` / `.c` | AVPixelFormat → (`PlayerPixFmt`, `PlayerColorRange`) |
| `core/frame_slot.h` / `.c` | `PlayerFrame` đếm tham chiếu + slot giữ frame mới nhất |
| `core/player.h` | API công khai (C ABI, không lộ FFmpeg) |
| `core/player.c` | pipeline demux/decode + vòng đời + state |
| `tests/test_util.h` | macro `CHECK` dùng chung |
| `tests/test_thread_compat.c` | mutex, cond, thread |
| `tests/test_packet_queue.c` | push/pop/abort/đếm |
| `tests/test_pix_fmt_map.c` | ánh xạ format |
| `tests/test_frame_slot.c` | publish/acquire/seq/release sau destroy |
| `tools/probe_frame.c` | mở URL, lấy 1 frame, ghi PPM — kiểm chứng core không cần Qt |

Bị **xoá** ở Task 8: `player.c`, `player.h` (bản gốc ở thư mục gốc), `build.sh`,
`example/demo_simple_player.py`, `example/demo_multi_player.py`.

---

## Task 1: Bộ khung build MSVC + `thread_compat.h`

**Files:**
- Create: `core/thread_compat.h`
- Create: `tests/test_util.h`
- Create: `tests/test_thread_compat.c`
- Create: `build.ps1`
- Modify: `CMakeLists.txt` (thay thế toàn bộ nội dung)

- [ ] **Step 1: Viết test thất bại**

`tests/test_util.h`:

```c
#ifndef TEST_UTIL_H
#define TEST_UTIL_H

#include <stdio.h>

static int test_failures = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                 \
      test_failures++;                                                       \
    }                                                                        \
  } while (0)

#define TEST_MAIN_END()                                                      \
  do {                                                                       \
    if (test_failures) {                                                     \
      printf("%d check(s) failed\n", test_failures);                         \
      return 1;                                                              \
    }                                                                        \
    printf("all checks passed\n");                                           \
    return 0;                                                                \
  } while (0)

#endif /* TEST_UTIL_H */
```

`tests/test_thread_compat.c`:

```c
#include "test_util.h"
#include "thread_compat.h"

/* Một producer đơn giản: khoá mutex, đặt cờ, báo cond. */
typedef struct {
  mutex_t mutex;
  cond_t  cond;
  int     ready;
  int     counter;
} Ctx;

static unsigned __stdcall worker(void *arg) {
  Ctx *c = (Ctx *)arg;
  for (int i = 0; i < 1000; i++)
    atom_inc32(&c->counter);

  MUTEX_LOCK(&c->mutex);
  c->ready = 1;
  COND_SIGNAL(&c->cond);
  MUTEX_UNLOCK(&c->mutex);
  return 0;
}

static void test_thread_and_cond(void) {
  Ctx c;
  MUTEX_INIT(&c.mutex);
  COND_INIT(&c.cond);
  c.ready = 0;
  c.counter = 0;

  thread_t t;
  CHECK(thread_create(&t, worker, &c) == 0);

  MUTEX_LOCK(&c.mutex);
  while (!c.ready)
    COND_WAIT(&c.cond, &c.mutex);
  MUTEX_UNLOCK(&c.mutex);

  thread_join(t);

  CHECK(c.ready == 1);
  CHECK(c.counter == 1000);
}

static void test_atomic64(void) {
  volatile int64_t v = 0;
  atom_store64(&v, 42);
  CHECK(atom_load64(&v) == 42);
  atom_store64(&v, 0x1FFFFFFFFLL); /* > 32 bit */
  CHECK(atom_load64(&v) == 0x1FFFFFFFFLL);
}

int main(void) {
  test_thread_and_cond();
  test_atomic64();
  TEST_MAIN_END();
}
```

- [ ] **Step 2: Chạy test để xác nhận nó fail**

Chưa có `CMakeLists.txt` mới nên chưa build được — đó chính là trạng thái fail mong đợi. Xác nhận file chưa tồn tại:

Run: `ls core/thread_compat.h`
Expected: `ls: cannot access 'core/thread_compat.h': No such file or directory`

- [ ] **Step 3: Viết `core/thread_compat.h`**

```c
/*
 * Nguyên thủy đồng bộ trên Win32 — thay cho pthread.
 * SRWLOCK và CONDITION_VARIABLE không cần destroy tường minh.
 */
#ifndef THREAD_COMPAT_H
#define THREAD_COMPAT_H

#include <stdint.h>
#include <windows.h>
#include <process.h>

typedef SRWLOCK            mutex_t;
typedef CONDITION_VARIABLE cond_t;
typedef HANDLE             thread_t;

#define MUTEX_INIT(m)    InitializeSRWLock(m)
#define MUTEX_LOCK(m)    AcquireSRWLockExclusive(m)
#define MUTEX_UNLOCK(m)  ReleaseSRWLockExclusive(m)
#define MUTEX_DESTROY(m) ((void)(m))

#define COND_INIT(c)      InitializeConditionVariable(c)
#define COND_WAIT(c, m)   SleepConditionVariableSRW((c), (m), INFINITE, 0)
#define COND_SIGNAL(c)    WakeConditionVariable(c)
#define COND_BROADCAST(c) WakeAllConditionVariable(c)
#define COND_DESTROY(c)   ((void)(c))

/* Thread func trả unsigned và dùng __stdcall (yêu cầu của _beginthreadex). */
typedef unsigned(__stdcall *thread_func_t)(void *);

static __inline int thread_create(thread_t *t, thread_func_t fn, void *arg) {
  uintptr_t h = _beginthreadex(NULL, 0, fn, arg, 0, NULL);
  if (!h)
    return -1;
  *t = (thread_t)h;
  return 0;
}

static __inline void thread_join(thread_t t) {
  if (!t)
    return;
  WaitForSingleObject(t, INFINITE);
  CloseHandle(t);
}

/* ---- Atomic ----
 * MSVC chưa hỗ trợ <stdatomic.h> ổn định ở chế độ C, nên dùng Interlocked.
 * atom_load64 dùng CompareExchange với giá trị so sánh 0: nếu *p == 0 thì ghi 0
 * (không đổi gì), và trong mọi trường hợp nó trả về giá trị cũ — tức là một
 * phép đọc 64-bit nguyên tử.
 */
static __inline int32_t atom_inc32(volatile int32_t *p) {
  return (int32_t)InterlockedIncrement((volatile LONG *)p);
}
static __inline int32_t atom_dec32(volatile int32_t *p) {
  return (int32_t)InterlockedDecrement((volatile LONG *)p);
}
static __inline int32_t atom_load32(volatile int32_t *p) {
  return (int32_t)InterlockedCompareExchange((volatile LONG *)p, 0, 0);
}
static __inline void atom_store32(volatile int32_t *p, int32_t v) {
  InterlockedExchange((volatile LONG *)p, (LONG)v);
}
static __inline int64_t atom_load64(volatile int64_t *p) {
  return (int64_t)InterlockedCompareExchange64((volatile LONG64 *)p, 0, 0);
}
static __inline void atom_store64(volatile int64_t *p, int64_t v) {
  InterlockedExchange64((volatile LONG64 *)p, (LONG64)v);
}

#endif /* THREAD_COMPAT_H */
```

- [ ] **Step 4: Viết `CMakeLists.txt` mới (thay thế toàn bộ file cũ)**

```cmake
cmake_minimum_required(VERSION 3.21)
project(player_sample VERSION 2.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT MSVC)
    message(FATAL_ERROR
        "Project này chỉ build bằng MSVC. Plugin Qt phải khớp ABI với Qt trong "
        "PySide6 (bản MSVC). Dùng: cmake -G \"Visual Studio 17 2022\" -A x64")
endif()

# ============================================================================
# FFmpeg — dùng import lib .lib của MSVC
# ============================================================================

set(FFMPEG_ROOT "C:/ffmpeg" CACHE PATH "FFmpeg install prefix (có include/ và lib/)")

find_path(FFMPEG_INCLUDE_DIR libavcodec/avcodec.h
    HINTS "${FFMPEG_ROOT}/include" NO_DEFAULT_PATH)
find_library(AVCODEC_LIB  avcodec  HINTS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(AVFORMAT_LIB avformat HINTS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(AVUTIL_LIB   avutil   HINTS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)
find_library(SWSCALE_LIB  swscale  HINTS "${FFMPEG_ROOT}/lib" NO_DEFAULT_PATH)

if(NOT FFMPEG_INCLUDE_DIR OR NOT AVCODEC_LIB OR NOT AVFORMAT_LIB
   OR NOT AVUTIL_LIB OR NOT SWSCALE_LIB)
    message(FATAL_ERROR
        "Không tìm thấy FFmpeg. Truyền -DFFMPEG_ROOT=<path> trỏ tới thư mục có "
        "include/ và lib/ (cần các file .lib của MSVC, không phải .dll.a).")
endif()

message(STATUS "FFmpeg include: ${FFMPEG_INCLUDE_DIR}")

add_library(ffmpeg INTERFACE)
target_include_directories(ffmpeg INTERFACE ${FFMPEG_INCLUDE_DIR})
target_link_libraries(ffmpeg INTERFACE
    ${AVCODEC_LIB} ${AVFORMAT_LIB} ${AVUTIL_LIB} ${SWSCALE_LIB})

# ============================================================================
# core — thư viện chia sẻ, C ABI thuần
# ============================================================================

# Các unit khác được thêm vào target này ở Task 3, 4, 5.
add_library(player SHARED
    core/player.c
)
target_compile_definitions(player PRIVATE PLAYER_EXPORTS)
target_include_directories(player PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_link_libraries(player PRIVATE ffmpeg ws2_32)

# ============================================================================
# tests — biên dịch thẳng file nguồn (pq_*/frame_slot_* không được export)
# ============================================================================

enable_testing()

# Helper: mỗi test là một exe nhỏ, PLAYER_STATIC để PLAYER_API rỗng
function(add_core_test name)
    add_executable(${name} tests/${name}.c ${ARGN})
    target_compile_definitions(${name} PRIVATE PLAYER_STATIC)
    target_include_directories(${name} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/core
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(${name} PRIVATE ffmpeg)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

add_core_test(test_thread_compat)

# ============================================================================
# tools
# ============================================================================

# (probe_frame được thêm ở Task 7)
```

- [ ] **Step 5: Viết `build.ps1`**

```powershell
<#
.SYNOPSIS
  Build libplayer + tests bằng MSVC 2022.

.EXAMPLE
  .\build.ps1
  .\build.ps1 -Clean
  .\build.ps1 -FfmpegRoot D:/ffmpeg
#>
param(
    [switch]$Clean,
    [ValidateSet("Debug", "Release")] [string]$Config = "Release",
    [string]$FfmpegRoot = "C:/ffmpeg"
)

$ErrorActionPreference = "Stop"
$root  = $PSScriptRoot
$build = Join-Path $root "build"

if ($Clean -and (Test-Path $build)) {
    Write-Host "Cleaning $build"
    Remove-Item -Recurse -Force $build
}

cmake -G "Visual Studio 17 2022" -A x64 -S $root -B $build "-DFFMPEG_ROOT=$FfmpegRoot"
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }

cmake --build $build --config $Config --parallel
if ($LASTEXITCODE -ne 0) { throw "cmake build failed" }

Write-Host ""
Write-Host "Built: $build\$Config\player.dll"
Write-Host "Run tests: ctest --test-dir $build -C $Config --output-on-failure"
```

- [ ] **Step 6: Chuyển `player.c` / `player.h` vào `core/`**

```bash
mkdir -p core
git mv player.c core/player.c
git mv player.h core/player.h
```

Lúc này `core/player.c` vẫn là bản pthread cũ nên target `player` **sẽ không
compile** — đó là dự kiến, nó được viết lại ở Task 6. Task này chỉ cần target
`test_thread_compat` build và chạy được.

- [ ] **Step 7: Build và chạy test**

```powershell
cmake -G "Visual Studio 17 2022" -A x64 -S . -B build "-DFFMPEG_ROOT=C:/ffmpeg"
cmake --build build --config Release --target test_thread_compat
ctest --test-dir build -C Release -R test_thread_compat --output-on-failure
```

Expected: `1/1 Test #1: test_thread_compat ... Passed`, stdout có `all checks passed`.

- [ ] **Step 8: Commit**

```bash
git add CMakeLists.txt build.ps1 core/thread_compat.h core/player.c core/player.h \
        tests/test_util.h tests/test_thread_compat.c
git commit -m "build: switch to MSVC toolchain, add Win32 thread_compat"
```

---

## Task 2: API công khai mới trong `core/player.h`

Viết header trước các phần cài đặt, vì `frame_slot.h` và test đều phụ thuộc vào các kiểu khai báo ở đây.

**Files:**
- Modify: `core/player.h` (thay thế toàn bộ nội dung)

- [ ] **Step 1: Thay toàn bộ `core/player.h`**

```c
/*
 * Simple Player Library — Public API
 *
 * Video-only. Xuất AVFrame dạng YUV qua handle đếm tham chiếu; người dùng tự
 * upload lên GPU. Header này KHÔNG include và KHÔNG lộ bất kỳ kiểu FFmpeg nào.
 */

#ifndef PLAYER_H
#define PLAYER_H

#include <stdint.h>

/* Export macros */
#ifdef PLAYER_STATIC
#define PLAYER_API
#elif defined(_WIN32)
#ifdef PLAYER_EXPORTS
#define PLAYER_API __declspec(dllexport)
#else
#define PLAYER_API __declspec(dllimport)
#endif
#else
#define PLAYER_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque handles */
typedef struct Player      Player;
typedef struct PlayerFrame PlayerFrame;

typedef enum {
  PLAYER_PIX_NONE = 0,
  PLAYER_PIX_I420, /* 3 plane: Y, U, V — U/V nửa cỡ mỗi chiều */
  PLAYER_PIX_NV12  /* 2 plane: Y, UV xen kẽ — UV nửa cỡ mỗi chiều */
} PlayerPixFmt;

typedef enum {
  PLAYER_RANGE_LIMITED = 0, /* MPEG, 16-235 */
  PLAYER_RANGE_FULL         /* JPEG, 0-255 (nguồn YUVJ*) */
} PlayerColorRange;

typedef enum {
  PLAYER_STATE_IDLE = 0, /* chưa mở, hoặc đã đóng */
  PLAYER_STATE_OPENING,  /* player_open đang chạy */
  PLAYER_STATE_PLAYING,  /* read/decode thread đang chạy */
  PLAYER_STATE_ENDED,    /* read thread thoát do EOF */
  PLAYER_STATE_ERROR     /* mở thất bại, hoặc read/decode lỗi */
} PlayerState;

typedef struct {
  int              width, height;
  PlayerPixFmt     format;
  PlayerColorRange range;
  const uint8_t   *plane[3];
  int              linesize[3];
  uint64_t         seq; /* số thứ tự frame, tăng dần từ 1 */
} PlayerFrameInfo;

/**
 * Tạo/hủy player. player_destroy tự gọi player_close.
 */
PLAYER_API Player *player_create(void);
PLAYER_API void    player_destroy(Player *p);

/**
 * Mở một URL và bắt đầu decode. Trả 0 nếu thành công, âm nếu lỗi.
 * CHẶN: có thể mất tới 5 giây do timeout kết nối. Gọi từ thread nền.
 * Hai tham số id/index hiện chưa dùng, giữ để tương thích chữ ký cũ.
 */
PLAYER_API int  player_open(Player *p, const char *url, const char *id, int index);

/**
 * Dừng decode và đóng stream.
 * CHẶN: join các thread nội bộ, có thể mất vài giây nếu mạng treo.
 */
PLAYER_API void player_close(Player *p);

/**
 * Lấy frame mới nhất nếu nó mới hơn last_seq.
 * Trả 1 nếu có frame mới (đã giữ ref, người gọi PHẢI gọi player_frame_release),
 * 0 nếu chưa có gì mới (*out được đặt NULL).
 *
 * PlayerFrame sống độc lập với Player: giữ ref rồi gọi player_destroy(p) là
 * hợp lệ, frame vẫn dùng được tới khi release.
 */
PLAYER_API int      player_acquire_frame(Player *p, uint64_t last_seq, PlayerFrame **out);
PLAYER_API void     player_frame_info(const PlayerFrame *f, PlayerFrameInfo *info);
PLAYER_API void     player_frame_release(PlayerFrame *f);

/** Số thứ tự frame mới nhất. Đọc nguyên tử, rất rẻ. 0 nếu chưa có frame nào. */
PLAYER_API uint64_t player_latest_seq(Player *p);

/** Trạng thái hiện tại. Đọc nguyên tử, an toàn từ mọi luồng. */
PLAYER_API PlayerState player_get_state(Player *p);

/**
 * Sao chép mô tả lỗi (khi state == PLAYER_STATE_ERROR) vào buf. Luôn kết thúc
 * bằng '\0' nếu bufsize > 0; cắt bớt nếu không đủ chỗ. Trả về độ dài chuỗi đã
 * chép, 0 nếu không có lỗi.
 *
 * An toàn gọi đồng thời từ nhiều luồng, kể cả song song với player_open hoặc
 * với luồng decode đang ghi lỗi — bản cài đặt chép dưới khoá. Đây chính là lý
 * do hàm chép ra buffer của người gọi thay vì trả con trỏ vào bộ đệm nội bộ:
 * con trỏ đó không thể an toàn khi luồng khác ghi đè bộ đệm.
 */
PLAYER_API size_t player_get_error(Player *p, char *buf, size_t bufsize);

/** Kích thước nguồn và fps. Hợp lệ sau khi player_open thành công. */
PLAYER_API int    player_get_width(Player *p);
PLAYER_API int    player_get_height(Player *p);
PLAYER_API double player_get_fps(Player *p);

#ifdef __cplusplus
}
#endif

#endif /* PLAYER_H */
```

- [ ] **Step 2: Xác nhận header tự đứng được (không kéo theo FFmpeg)**

```powershell
cl /nologo /c /TC /DPLAYER_STATIC /Fo:NUL /I core core\player.h
```

Expected: biên dịch thành công, không có lỗi "cannot open include file". (Cờ `/TC` ép MSVC coi file `.h` như nguồn C.)

- [ ] **Step 3: Commit**

```bash
git add core/player.h
git commit -m "feat(core): new AVFrame-based public API"
```

---

## Task 3: `packet_queue` — tách hàng đợi ra file riêng

**Files:**
- Create: `core/packet_queue.h`
- Create: `core/packet_queue.c`
- Create: `tests/test_packet_queue.c`
- Modify: `CMakeLists.txt` (thêm nguồn vào target `player` + 1 dòng test)

- [ ] **Step 1: Viết test thất bại**

`tests/test_packet_queue.c`:

```c
#include "test_util.h"
#include "packet_queue.h"

#include <libavcodec/packet.h>

/* Tạo một AVPacket có buffer thật, đánh dấu bằng giá trị byte đầu tiên. */
static AVPacket *make_pkt(uint8_t tag) {
  AVPacket *pkt = av_packet_alloc();
  av_new_packet(pkt, 16);
  pkt->data[0] = tag;
  return pkt;
}

static void test_push_pop_order(void) {
  PacketQueue q;
  pq_init(&q, 8);

  for (uint8_t i = 0; i < 3; i++) {
    AVPacket *pkt = make_pkt(i);
    CHECK(pq_push(&q, pkt) == 0);
    av_packet_free(&pkt);
  }

  int total_in = 0, total_out = 0;
  CHECK(pq_count(&q, &total_in, &total_out) == 3);
  CHECK(total_in == 3);
  CHECK(total_out == 0);

  AVPacket *out = av_packet_alloc();
  for (uint8_t i = 0; i < 3; i++) {
    CHECK(pq_pop(&q, out) == 0);      /* FIFO: ra đúng thứ tự vào */
    CHECK(out->data[0] == i);
    av_packet_unref(out);
  }
  av_packet_free(&out);

  CHECK(pq_count(&q, &total_in, &total_out) == 0);
  CHECK(total_out == 3);

  pq_destroy(&q);
}

static void test_abort_unblocks_pop(void) {
  PacketQueue q;
  pq_init(&q, 8);

  pq_abort(&q); /* abort trước, pop không được chặn */

  AVPacket *out = av_packet_alloc();
  CHECK(pq_pop(&q, out) == -1);
  av_packet_free(&out);

  /* push sau khi abort cũng phải trả -1, không rò rỉ packet */
  AVPacket *pkt = make_pkt(9);
  CHECK(pq_push(&q, pkt) == -1);
  av_packet_free(&pkt);

  pq_destroy(&q);
}

static void test_flush_drops_everything(void) {
  PacketQueue q;
  pq_init(&q, 8);

  for (uint8_t i = 0; i < 4; i++) {
    AVPacket *pkt = make_pkt(i);
    pq_push(&q, pkt);
    av_packet_free(&pkt);
  }
  pq_flush(&q);

  CHECK(pq_count(&q, NULL, NULL) == 0);
  pq_destroy(&q);
}

int main(void) {
  test_push_pop_order();
  test_abort_unblocks_pop();
  test_flush_drops_everything();
  TEST_MAIN_END();
}
```

Sửa `CMakeLists.txt` ở hai chỗ — thêm nguồn vào target `player`:

```cmake
add_library(player SHARED
    core/player.c
    core/packet_queue.c
)
```

và thêm test, ngay sau dòng `add_core_test(test_thread_compat)`:

```cmake
add_core_test(test_packet_queue core/packet_queue.c)
```

- [ ] **Step 2: Chạy test để xác nhận nó fail**

Run: `cmake --build build --config Release --target test_packet_queue`
Expected: FAIL — `fatal error C1083: Cannot open include file: 'packet_queue.h'`

- [ ] **Step 3: Viết `core/packet_queue.h`**

```c
/*
 * Hàng đợi AVPacket thread-safe giữa read thread và decode thread.
 * Một producer, một consumer.
 */
#ifndef PACKET_QUEUE_H
#define PACKET_QUEUE_H

#include <libavcodec/packet.h>

#include "thread_compat.h"

typedef struct PacketNode {
  AVPacket          *pkt;
  struct PacketNode *next;
} PacketNode;

typedef struct {
  PacketNode *head, *tail;
  int         count;
  int         max_count;
  int         abort;
  int         total_in, total_out; /* cumulative packets pushed / popped */
  mutex_t     mutex;
  cond_t      cond;
} PacketQueue;

void pq_init(PacketQueue *q, int max_count);
void pq_destroy(PacketQueue *q);
void pq_flush(PacketQueue *q);
void pq_abort(PacketQueue *q);

/* Đẩy một packet (chuyển quyền sở hữu nội dung qua av_packet_move_ref).
 * Chặn khi hàng đầy. Trả -1 nếu đã abort. */
int pq_push(PacketQueue *q, AVPacket *pkt);

/* Lấy một packet. Chặn khi hàng rỗng. Trả -1 nếu abort và hàng đã cạn. */
int pq_pop(PacketQueue *q, AVPacket *pkt);

/* Số packet đang nằm trong hàng. Điền thêm bộ đếm tích lũy nếu con trỏ khác NULL. */
int pq_count(PacketQueue *q, int *total_in, int *total_out);

#endif /* PACKET_QUEUE_H */
```

- [ ] **Step 4: Viết `core/packet_queue.c`**

Chuyển nguyên logic `pq_*` từ `core/player.c`, thay pthread bằng macro của `thread_compat.h`:

```c
#include "packet_queue.h"

#include <stdlib.h>
#include <string.h>

void pq_init(PacketQueue *q, int max_count) {
  memset(q, 0, sizeof(*q));
  q->max_count = max_count;
  MUTEX_INIT(&q->mutex);
  COND_INIT(&q->cond);
}

void pq_flush(PacketQueue *q) {
  MUTEX_LOCK(&q->mutex);
  PacketNode *node = q->head;
  while (node) {
    PacketNode *next = node->next;
    av_packet_free(&node->pkt);
    free(node);
    node = next;
  }
  q->head = q->tail = NULL;
  q->count = 0;
  COND_BROADCAST(&q->cond); /* producer đang chờ chỗ trống phải được đánh thức */
  MUTEX_UNLOCK(&q->mutex);
}

void pq_destroy(PacketQueue *q) {
  pq_flush(q);
  MUTEX_DESTROY(&q->mutex);
  COND_DESTROY(&q->cond);
}

void pq_abort(PacketQueue *q) {
  MUTEX_LOCK(&q->mutex);
  q->abort = 1;
  COND_BROADCAST(&q->cond);
  MUTEX_UNLOCK(&q->mutex);
}

int pq_count(PacketQueue *q, int *total_in, int *total_out) {
  MUTEX_LOCK(&q->mutex);
  int count = q->count;
  if (total_in)
    *total_in = q->total_in;
  if (total_out)
    *total_out = q->total_out;
  MUTEX_UNLOCK(&q->mutex);
  return count;
}

int pq_push(PacketQueue *q, AVPacket *pkt) {
  PacketNode *node = malloc(sizeof(PacketNode));
  if (!node)
    return -1;
  node->pkt = av_packet_alloc();
  av_packet_move_ref(node->pkt, pkt);
  node->next = NULL;

  MUTEX_LOCK(&q->mutex);

  while (q->count >= q->max_count && !q->abort)
    COND_WAIT(&q->cond, &q->mutex);

  if (q->abort) {
    MUTEX_UNLOCK(&q->mutex);
    av_packet_free(&node->pkt);
    free(node);
    return -1;
  }

  if (!q->tail)
    q->head = q->tail = node;
  else {
    q->tail->next = node;
    q->tail = node;
  }
  q->count++;
  q->total_in++;

  COND_SIGNAL(&q->cond);
  MUTEX_UNLOCK(&q->mutex);
  return 0;
}

int pq_pop(PacketQueue *q, AVPacket *pkt) {
  MUTEX_LOCK(&q->mutex);

  while (q->count == 0 && !q->abort)
    COND_WAIT(&q->cond, &q->mutex);

  if (q->count == 0) { /* chỉ xảy ra khi abort */
    MUTEX_UNLOCK(&q->mutex);
    return -1;
  }

  PacketNode *node = q->head;
  q->head = node->next;
  if (!q->head)
    q->tail = NULL;
  q->count--;
  q->total_out++;

  av_packet_move_ref(pkt, node->pkt);
  av_packet_free(&node->pkt);
  free(node);

  COND_SIGNAL(&q->cond);
  MUTEX_UNLOCK(&q->mutex);
  return 0;
}
```

Ba khác biệt so với bản cũ, đều có lý do:
- `pq_push` khi abort: unlock **trước khi** `av_packet_free` — không giữ khoá khi làm việc có thể chậm.
- `pq_flush`: thêm `COND_BROADCAST` — bản cũ thiếu, nên producer đang chờ chỗ trống có thể ngủ mãi sau khi flush.
- `pq_pop`: điều kiện thoát đổi từ `q->abort && q->count == 0` thành `q->count == 0`. Tương đương (chỉ thoát vòng `while` khi có packet hoặc đã abort) nhưng đọc rõ hơn.

- [ ] **Step 5: Chạy test để xác nhận nó pass**

Run: `cmake --build build --config Release --target test_packet_queue; ctest --test-dir build -C Release -R test_packet_queue --output-on-failure`
Expected: PASS, stdout `all checks passed`

- [ ] **Step 6: Commit**

```bash
git add core/packet_queue.h core/packet_queue.c tests/test_packet_queue.c CMakeLists.txt
git commit -m "refactor(core): extract packet queue into its own unit"
```

---

## Task 4: `pix_fmt_map` — ánh xạ pixel format

**Files:**
- Create: `core/pix_fmt_map.h`
- Create: `core/pix_fmt_map.c`
- Create: `tests/test_pix_fmt_map.c`
- Modify: `CMakeLists.txt` (thêm nguồn vào target `player` + 1 dòng test)

- [ ] **Step 1: Viết test thất bại**

`tests/test_pix_fmt_map.c`:

```c
#include "test_util.h"
#include "pix_fmt_map.h"

static void test_native_formats(void) {
  PlayerColorRange range;

  CHECK(pix_fmt_map(AV_PIX_FMT_YUV420P, &range) == PLAYER_PIX_I420);
  CHECK(range == PLAYER_RANGE_LIMITED);

  /* YUVJ420P cùng layout nhưng full range */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUVJ420P, &range) == PLAYER_PIX_I420);
  CHECK(range == PLAYER_RANGE_FULL);

  CHECK(pix_fmt_map(AV_PIX_FMT_NV12, &range) == PLAYER_PIX_NV12);
  CHECK(range == PLAYER_RANGE_LIMITED);
}

static void test_formats_needing_conversion(void) {
  PlayerColorRange range;

  /* Các format này phải trả NONE để decode thread biết cần sws_scale */
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV422P, &range) == PLAYER_PIX_NONE);
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV444P, &range) == PLAYER_PIX_NONE);
  CHECK(pix_fmt_map(AV_PIX_FMT_YUV420P10LE, &range) == PLAYER_PIX_NONE);
  CHECK(pix_fmt_map(AV_PIX_FMT_RGB24, &range) == PLAYER_PIX_NONE);
  CHECK(pix_fmt_map(AV_PIX_FMT_NONE, &range) == PLAYER_PIX_NONE);
}

static void test_plane_count(void) {
  CHECK(pix_fmt_plane_count(PLAYER_PIX_I420) == 3);
  CHECK(pix_fmt_plane_count(PLAYER_PIX_NV12) == 2);
  CHECK(pix_fmt_plane_count(PLAYER_PIX_NONE) == 0);
}

int main(void) {
  test_native_formats();
  test_formats_needing_conversion();
  test_plane_count();
  TEST_MAIN_END();
}
```

Sửa `CMakeLists.txt` ở hai chỗ — thêm nguồn vào target `player`:

```cmake
add_library(player SHARED
    core/player.c
    core/packet_queue.c
    core/pix_fmt_map.c
)
```

và thêm test, sau dòng `add_core_test(test_packet_queue ...)`:

```cmake
add_core_test(test_pix_fmt_map core/pix_fmt_map.c)
```

- [ ] **Step 2: Chạy test để xác nhận nó fail**

Run: `cmake --build build --config Release --target test_pix_fmt_map`
Expected: FAIL — `Cannot open include file: 'pix_fmt_map.h'`

- [ ] **Step 3: Viết `core/pix_fmt_map.h`**

```c
/*
 * Ánh xạ AVPixelFormat của FFmpeg sang tập format hẹp mà GPU shader hiểu.
 * Tách riêng để unit-test được mà không cần decoder.
 */
#ifndef PIX_FMT_MAP_H
#define PIX_FMT_MAP_H

#include <libavutil/pixfmt.h>

#include "player.h"

/* Trả PLAYER_PIX_NONE nếu format cần sws_scale sang I420 trước.
 *
 * range_in là frame->color_range của AVFrame nguồn. Cần tham số này vì không
 * phải nguồn full-range nào cũng có format YUVJ tương ứng: HEVC Main10 full
 * range ra yuv420p10le + color_range = AVCOL_RANGE_JPEG, không có "YUVJ420P10".
 *
 * *range_out LUÔN phản ánh dải màu thật của NGUỒN, kể cả khi trả về
 * PLAYER_PIX_NONE. Người gọi phải truyền giá trị đó vào sws_setColorspaceDetails
 * khi convert, nếu không swscale sẽ không hề đổi thang giá trị mẫu. */
PlayerPixFmt pix_fmt_map(enum AVPixelFormat fmt, enum AVColorRange range_in,
                         PlayerColorRange *range_out);

/* Số plane hợp lệ của một PlayerPixFmt: I420 = 3, NV12 = 2, NONE = 0. */
int pix_fmt_plane_count(PlayerPixFmt fmt);

#endif /* PIX_FMT_MAP_H */
```

- [ ] **Step 4: Viết `core/pix_fmt_map.c`**

```c
#include "pix_fmt_map.h"

/* Họ YUVJ* luôn là full range theo định nghĩa. Vẫn kiểm tra riêng bên cạnh
 * range_in vì đây là tín hiệu độc lập, không phụ thuộc decoder có set
 * color_range hay không. */
static int is_yuvj_format(enum AVPixelFormat fmt) {
  switch (fmt) {
  case AV_PIX_FMT_YUVJ420P:
  case AV_PIX_FMT_YUVJ422P:
  case AV_PIX_FMT_YUVJ444P:
  case AV_PIX_FMT_YUVJ440P:
  case AV_PIX_FMT_YUVJ411P:
    return 1;
  default:
    return 0;
  }
}

PlayerPixFmt pix_fmt_map(enum AVPixelFormat fmt, enum AVColorRange range_in,
                         PlayerColorRange *range_out) {
  *range_out = (range_in == AVCOL_RANGE_JPEG || is_yuvj_format(fmt))
                   ? PLAYER_RANGE_FULL
                   : PLAYER_RANGE_LIMITED;

  switch (fmt) {
  case AV_PIX_FMT_YUV420P:
  case AV_PIX_FMT_YUVJ420P: /* cùng layout, chỉ khác dải màu (đã xử lý ở trên) */
    return PLAYER_PIX_I420;

  case AV_PIX_FMT_NV12:
    return PLAYER_PIX_NV12;

  default:
    return PLAYER_PIX_NONE;
  }
}

int pix_fmt_plane_count(PlayerPixFmt fmt) {
  /* Không dùng `default:` để MSVC cảnh báo nếu PlayerPixFmt có thêm giá trị. */
  switch (fmt) {
  case PLAYER_PIX_I420: return 3;
  case PLAYER_PIX_NV12: return 2;
  case PLAYER_PIX_NONE: break;
  }
  return 0;
}
```

- [ ] **Step 5: Chạy test để xác nhận nó pass**

Run: `cmake --build build --config Release --target test_pix_fmt_map; ctest --test-dir build -C Release -R test_pix_fmt_map --output-on-failure`
Expected: PASS

- [ ] **Step 6: Commit**

```bash
git add core/pix_fmt_map.h core/pix_fmt_map.c tests/test_pix_fmt_map.c CMakeLists.txt
git commit -m "feat(core): add pixel format mapping unit"
```

---

## Task 5: `frame_slot` — `PlayerFrame` đếm tham chiếu + slot frame mới nhất

Đây là unit quan trọng nhất của plan: quy tắc "frame sống độc lập với Player" nằm ở đây.

**Files:**
- Create: `core/frame_slot.h`
- Create: `core/frame_slot.c`
- Create: `tests/test_frame_slot.c`
- Modify: `CMakeLists.txt` (thêm nguồn vào target `player` + 1 dòng test)

- [ ] **Step 1: Viết test thất bại**

`tests/test_frame_slot.c`:

```c
#include "test_util.h"
#include "frame_slot.h"

#include <libavutil/frame.h>
#include <string.h>

/* AVFrame YUV420P 64x64 với plane Y tô toàn giá trị `tag`. */
static AVFrame *make_frame(uint8_t tag) {
  AVFrame *f = av_frame_alloc();
  f->format = AV_PIX_FMT_YUV420P;
  f->width  = 64;
  f->height = 64;
  av_frame_get_buffer(f, 32);
  memset(f->data[0], tag, (size_t)f->linesize[0] * f->height);
  return f;
}

static void test_publish_then_acquire(void) {
  FrameSlot s;
  frame_slot_init(&s);

  CHECK(frame_slot_seq(&s) == 0);

  PlayerFrame *got = NULL;
  CHECK(frame_slot_acquire(&s, 0, &got) == 0); /* chưa có frame nào */
  CHECK(got == NULL);

  AVFrame *src = make_frame(0xAB);
  CHECK(frame_slot_publish(&s, src, PLAYER_PIX_I420, PLAYER_RANGE_LIMITED) == 0);
  av_frame_free(&src); /* slot đã giữ ref riêng */

  CHECK(frame_slot_seq(&s) == 1);
  CHECK(frame_slot_acquire(&s, 0, &got) == 1);
  CHECK(got != NULL);

  PlayerFrameInfo info;
  player_frame_info(got, &info);
  CHECK(info.width == 64);
  CHECK(info.height == 64);
  CHECK(info.format == PLAYER_PIX_I420);
  CHECK(info.range == PLAYER_RANGE_LIMITED);
  CHECK(info.seq == 1);
  CHECK(info.plane[0] != NULL);
  CHECK(info.linesize[0] >= 64);
  CHECK(info.plane[0][0] == 0xAB);

  player_frame_release(got);
  frame_slot_destroy(&s);
}

static void test_acquire_skips_stale_seq(void) {
  FrameSlot s;
  frame_slot_init(&s);

  AVFrame *src = make_frame(0x11);
  frame_slot_publish(&s, src, PLAYER_PIX_I420, PLAYER_RANGE_LIMITED);
  av_frame_free(&src);

  PlayerFrame *got = NULL;
  CHECK(frame_slot_acquire(&s, 1, &got) == 0); /* đã thấy seq 1 rồi */
  CHECK(got == NULL);

  src = make_frame(0x22);
  frame_slot_publish(&s, src, PLAYER_PIX_I420, PLAYER_RANGE_LIMITED);
  av_frame_free(&src);

  CHECK(frame_slot_acquire(&s, 1, &got) == 1); /* seq 2 là mới */
  PlayerFrameInfo info;
  player_frame_info(got, &info);
  CHECK(info.seq == 2);
  CHECK(info.plane[0][0] == 0x22);

  player_frame_release(got);
  frame_slot_destroy(&s);
}

/* Quy tắc 1 của spec: frame phải sống sót sau khi slot bị hủy. */
static void test_frame_outlives_slot(void) {
  FrameSlot s;
  frame_slot_init(&s);

  AVFrame *src = make_frame(0x5C);
  frame_slot_publish(&s, src, PLAYER_PIX_I420, PLAYER_RANGE_LIMITED);
  av_frame_free(&src);

  PlayerFrame *got = NULL;
  CHECK(frame_slot_acquire(&s, 0, &got) == 1);

  frame_slot_destroy(&s); /* mô phỏng player_destroy khi consumer còn cầm frame */

  PlayerFrameInfo info;
  player_frame_info(got, &info);
  CHECK(info.plane[0][0] == 0x5C); /* dữ liệu vẫn đọc được */

  player_frame_release(got); /* không được crash, không rò rỉ */
}

static void test_nv12_reports_two_planes(void) {
  FrameSlot s;
  frame_slot_init(&s);

  AVFrame *f = av_frame_alloc();
  f->format = AV_PIX_FMT_NV12;
  f->width = 32;
  f->height = 32;
  av_frame_get_buffer(f, 32);
  frame_slot_publish(&s, f, PLAYER_PIX_NV12, PLAYER_RANGE_LIMITED);
  av_frame_free(&f);

  PlayerFrame *got = NULL;
  frame_slot_acquire(&s, 0, &got);

  PlayerFrameInfo info;
  player_frame_info(got, &info);
  CHECK(info.plane[0] != NULL);
  CHECK(info.plane[1] != NULL);
  CHECK(info.plane[2] == NULL); /* plane thứ 3 phải rỗng với NV12 */

  player_frame_release(got);
  frame_slot_destroy(&s);
}

int main(void) {
  test_publish_then_acquire();
  test_acquire_skips_stale_seq();
  test_frame_outlives_slot();
  test_nv12_reports_two_planes();
  TEST_MAIN_END();
}
```

Sửa `CMakeLists.txt` ở hai chỗ — thêm nguồn vào target `player` (đây là danh sách
nguồn cuối cùng của plan này):

```cmake
add_library(player SHARED
    core/player.c
    core/packet_queue.c
    core/pix_fmt_map.c
    core/frame_slot.c
)
```

và thêm test, sau dòng `add_core_test(test_pix_fmt_map ...)`:

```cmake
add_core_test(test_frame_slot core/frame_slot.c core/pix_fmt_map.c)
```

- [ ] **Step 2: Chạy test để xác nhận nó fail**

Run: `cmake --build build --config Release --target test_frame_slot`
Expected: FAIL — `Cannot open include file: 'frame_slot.h'`

- [ ] **Step 3: Viết `core/frame_slot.h`**

```c
/*
 * PlayerFrame: bọc một AVFrame kèm bộ đếm tham chiếu nguyên tử.
 * FrameSlot: giữ đúng MỘT frame mới nhất; frame cũ bị thay thế, không xếp hàng.
 *
 * Quy tắc bất biến: PlayerFrame KHÔNG trỏ ngược về Player hay FrameSlot. Nhờ vậy
 * consumer có thể giữ ref sau khi Player đã bị hủy.
 */
#ifndef FRAME_SLOT_H
#define FRAME_SLOT_H

#include <stdint.h>

#include <libavutil/frame.h>

#include "player.h"
#include "thread_compat.h"

struct PlayerFrame {
  AVFrame          *frame;
  volatile int32_t  refcount;
  PlayerPixFmt      format;
  PlayerColorRange  range;
  uint64_t          seq;
};

typedef struct {
  struct PlayerFrame *latest; /* slot giữ 1 ref; NULL khi chưa có frame */
  volatile int64_t    seq;    /* = latest->seq, đọc được không cần khoá */
  mutex_t             mutex;
} FrameSlot;

void frame_slot_init(FrameSlot *s);

/* Thả frame đang giữ. An toàn khi consumer vẫn còn ref của frame đó. */
void frame_slot_destroy(FrameSlot *s);

/* Tạo PlayerFrame mới tham chiếu tới src (av_frame_ref, không copy pixel) và
 * đặt làm frame mới nhất. Trả 0 nếu thành công, -1 nếu hết bộ nhớ. */
int frame_slot_publish(FrameSlot *s, AVFrame *src, PlayerPixFmt fmt,
                       PlayerColorRange range);

/* Trả 1 và giữ ref nếu frame mới nhất có seq > last_seq, ngược lại trả 0. */
int frame_slot_acquire(FrameSlot *s, uint64_t last_seq, struct PlayerFrame **out);

uint64_t frame_slot_seq(FrameSlot *s);

#endif /* FRAME_SLOT_H */
```

- [ ] **Step 4: Viết `core/frame_slot.c`**

```c
#include "frame_slot.h"
#include "pix_fmt_map.h"

#include <stdlib.h>
#include <string.h>

void frame_slot_init(FrameSlot *s) {
  s->latest = NULL;
  s->seq    = 0;
  MUTEX_INIT(&s->mutex);
}

static void frame_free(struct PlayerFrame *f) {
  av_frame_free(&f->frame);
  free(f);
}

void player_frame_release(PlayerFrame *f) {
  if (!f)
    return;
  if (atom_dec32(&f->refcount) == 0)
    frame_free(f);
}

void frame_slot_destroy(FrameSlot *s) {
  MUTEX_LOCK(&s->mutex);
  struct PlayerFrame *old = s->latest;
  s->latest = NULL;
  MUTEX_UNLOCK(&s->mutex);

  player_frame_release(old); /* consumer còn ref thì frame vẫn sống */
  MUTEX_DESTROY(&s->mutex);
}

int frame_slot_publish(FrameSlot *s, AVFrame *src, PlayerPixFmt fmt,
                       PlayerColorRange range) {
  struct PlayerFrame *pf = calloc(1, sizeof(*pf));
  if (!pf)
    return -1;

  pf->frame = av_frame_alloc();
  if (!pf->frame) {
    free(pf);
    return -1;
  }
  if (av_frame_ref(pf->frame, src) < 0) {
    av_frame_free(&pf->frame);
    free(pf);
    return -1;
  }

  pf->refcount = 1; /* ref này thuộc về slot */
  pf->format   = fmt;
  pf->range    = range;

  MUTEX_LOCK(&s->mutex);
  pf->seq = (uint64_t)s->seq + 1;
  struct PlayerFrame *old = s->latest;
  s->latest = pf;
  atom_store64(&s->seq, (int64_t)pf->seq);
  MUTEX_UNLOCK(&s->mutex);

  player_frame_release(old); /* thả ngoài khoá: có thể kéo theo av_frame_free */
  return 0;
}

int frame_slot_acquire(FrameSlot *s, uint64_t last_seq, struct PlayerFrame **out) {
  *out = NULL;

  MUTEX_LOCK(&s->mutex);
  struct PlayerFrame *f = s->latest;
  if (f && f->seq > last_seq) {
    atom_inc32(&f->refcount);
    *out = f;
  }
  MUTEX_UNLOCK(&s->mutex);

  return *out ? 1 : 0;
}

uint64_t frame_slot_seq(FrameSlot *s) {
  return (uint64_t)atom_load64(&s->seq);
}

void player_frame_info(const PlayerFrame *f, PlayerFrameInfo *info) {
  memset(info, 0, sizeof(*info));
  if (!f || !f->frame)
    return;

  info->width  = f->frame->width;
  info->height = f->frame->height;
  info->format = f->format;
  info->range  = f->range;
  info->seq    = f->seq;

  int planes = pix_fmt_plane_count(f->format);
  for (int i = 0; i < planes; i++) {
    info->plane[i]    = f->frame->data[i];
    info->linesize[i] = f->frame->linesize[i];
  }
}
```

- [ ] **Step 5: Chạy test để xác nhận nó pass**

Run: `cmake --build build --config Release --target test_frame_slot; ctest --test-dir build -C Release -R test_frame_slot --output-on-failure`
Expected: PASS, stdout `all checks passed`

- [ ] **Step 6: Commit**

```bash
git add core/frame_slot.h core/frame_slot.c tests/test_frame_slot.c CMakeLists.txt
git commit -m "feat(core): add ref-counted frame slot"
```

---

## Task 6: Viết lại `core/player.c`

Thay toàn bộ pipeline: bỏ đường RGB24, publish AVFrame vào slot, thêm state machine.

**Files:**
- Modify: `core/player.c` (thay thế toàn bộ nội dung)

- [ ] **Step 1: Thay toàn bộ `core/player.c`**

```c
/*
 * Simple Player Library — Implementation
 *
 * Pipeline:
 *   player_open(url)
 *       ↓
 *   avformat_open_input → find video stream → open decoder
 *       ↓
 *   [Read Thread]   → av_read_frame()       → Packet Queue
 *       ↓
 *   [Decode Thread] → avcodec_send/receive  → chuẩn hoá format → Frame Slot
 *       ↓
 *   player_acquire_frame() (consumer tự upload lên GPU)
 */

#include "player.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>

#include "frame_slot.h"
#include "packet_queue.h"
#include "pix_fmt_map.h"
#include "thread_compat.h"

#define PACKET_QUEUE_MAX 64
#define ERROR_BUF_SIZE   192

/* ============================================================================
 * PLAYER STRUCT
 * ============================================================================
 */

struct Player {
  /* FFmpeg contexts */
  AVFormatContext *fmt_ctx;
  int              video_stream_idx;
  AVCodecContext  *codec_ctx;

  /* Đường chuyển đổi cho các pixel format lạ → I420 */
  struct SwsContext *sws_ctx;
  AVFrame           *conv_frame;
  int                sws_src_w, sws_src_h, sws_src_fmt;
  PlayerColorRange   sws_src_range; /* dải màu context hiện tại được tạo cho */

  /* Video info */
  int    width, height; /* kích thước nguồn */
  double fps;

  /* Threads */
  thread_t         read_tid;
  thread_t         decode_tid;
  volatile int     running; /* 1 khi thread đã được tạo và chưa join */
  volatile int32_t state;   /* PlayerState, đọc/ghi nguyên tử */

  /* Bộ đệm lỗi bị luồng decode/read ghi trong khi GUI thread đọc, nên mọi truy
   * cập phải nằm dưới error_mutex. Đây là lý do player_get_error chép ra buffer
   * của người gọi thay vì trả con trỏ vào đây. */
  char             error[ERROR_BUF_SIZE];
  mutex_t          error_mutex;

  PacketQueue pkt_queue;
  FrameSlot   slot;
};

static void set_state(Player *p, PlayerState st) {
  atom_store32(&p->state, (int32_t)st);
}

/* Đặt chuỗi lỗi dưới khoá rồi chuyển state sang ERROR. */
static void set_error_str(Player *p, const char *msg) {
  MUTEX_LOCK(&p->error_mutex);
  snprintf(p->error, sizeof(p->error), "%s", msg);
  MUTEX_UNLOCK(&p->error_mutex);
  set_state(p, PLAYER_STATE_ERROR);
  fprintf(stderr, "[player] %s\n", msg);
}

static void set_error(Player *p, const char *prefix, int averr) {
  char errbuf[128];
  char msg[ERROR_BUF_SIZE];
  av_strerror(averr, errbuf, sizeof(errbuf));
  snprintf(msg, sizeof(msg), "%s: %s", prefix, errbuf);
  set_error_str(p, msg);
}

static void clear_error(Player *p) {
  MUTEX_LOCK(&p->error_mutex);
  p->error[0] = '\0';
  MUTEX_UNLOCK(&p->error_mutex);
}

/* Interrupt callback — unblocks av_read_frame when player is closing */
static int decode_interrupt_cb(void *ctx) {
  Player *p = (Player *)ctx;
  return p->running ? 0 : 1;
}

/* ============================================================================
 * FORMAT CONVERSION — chỉ dùng cho pixel format mà GPU shader không hiểu
 * ============================================================================
 */

/* sws_scale frame → p->conv_frame (I420). Trả 0 nếu thành công.
 *
 * src_range là dải màu THẬT của nguồn, lấy từ pix_fmt_map. Bắt buộc phải truyền
 * vào sws_setColorspaceDetails: swscale chỉ tự suy ra dải màu từ TÊN format
 * (YUVJ* → full), nên với nguồn full-range mang tên thường — ví dụ HEVC Main10
 * cho yuv420p10le + color_range=JPEG — nó sẽ không đổi thang giá trị mẫu, và
 * frame ra vẫn là 0-255 trong khi ta lại gán nhãn LIMITED. */
static int convert_to_i420(Player *p, AVFrame *frame, PlayerColorRange src_range) {
  int w = frame->width;
  int h = frame->height;

  if (!p->sws_ctx || p->sws_src_w != w || p->sws_src_h != h ||
      p->sws_src_fmt != frame->format || p->sws_src_range != src_range) {
    if (p->sws_ctx)
      sws_freeContext(p->sws_ctx);

    p->sws_ctx = sws_getContext(w, h, frame->format, w, h, AV_PIX_FMT_YUV420P,
                                SWS_BILINEAR, NULL, NULL, NULL);
    if (!p->sws_ctx) {
      char msg[ERROR_BUF_SIZE];
      snprintf(msg, sizeof(msg), "sws_getContext failed for fmt %d", frame->format);
      set_error_str(p, msg);
      return -1;
    }
    /* Ép srcRange theo dải màu thật, dstRange = 0 (limited). Nhờ vậy nhãn
     * PLAYER_RANGE_LIMITED gán cho frame sau khi convert mới là sự thật. */
    sws_setColorspaceDetails(p->sws_ctx,
                             sws_getCoefficients(SWS_CS_DEFAULT),
                             src_range == PLAYER_RANGE_FULL ? 1 : 0,
                             sws_getCoefficients(SWS_CS_DEFAULT),
                             0, /* dstRange: limited */
                             0, 1 << 16, 1 << 16);

    p->sws_src_w     = w;
    p->sws_src_h     = h;
    p->sws_src_fmt   = frame->format;
    p->sws_src_range = src_range;

    av_frame_free(&p->conv_frame);
    p->conv_frame = av_frame_alloc();
    p->conv_frame->format = AV_PIX_FMT_YUV420P;
    p->conv_frame->width  = w;
    p->conv_frame->height = h;
    if (av_frame_get_buffer(p->conv_frame, 32) < 0) {
      av_frame_free(&p->conv_frame);
      set_error_str(p, "conv frame alloc failed");
      return -1;
    }
    printf("[player] format conversion enabled: %d -> yuv420p (%dx%d)\n",
           frame->format, w, h);
  }

  /* Consumer có thể đang giữ ref của lần convert trước; make_writable sẽ cấp
   * buffer mới khi cần, tránh ghi đè lên frame người ta đang đọc. */
  if (av_frame_make_writable(p->conv_frame) < 0)
    return -1;

  sws_scale(p->sws_ctx, (const uint8_t *const *)frame->data, frame->linesize, 0,
            h, p->conv_frame->data, p->conv_frame->linesize);
  return 0;
}

/* ============================================================================
 * READ THREAD — reads packets from the demuxer and pushes to the queue
 * ============================================================================
 */

static unsigned __stdcall read_thread_func(void *arg) {
  Player *p = (Player *)arg;
  AVPacket *pkt = av_packet_alloc();

  int64_t last_log = av_gettime_relative();
  int     last_in = 0, last_out = 0;

  printf("[player] read thread started\n");

  while (p->running) {
    int ret = av_read_frame(p->fmt_ctx, pkt);
    if (ret < 0) {
      if (ret == AVERROR_EOF)
        set_state(p, PLAYER_STATE_ENDED);
      else if (p->running) /* running == 0 nghĩa là đang đóng chủ động */
        set_error(p, "read failed", ret);
      break;
    }

    if (pkt->stream_index == p->video_stream_idx) {
      if (pq_push(&p->pkt_queue, pkt) < 0) {
        av_packet_unref(pkt);
        break;
      }

      int64_t now = av_gettime_relative();
      if (now - last_log >= 1000000) {
        int total_in, total_out;
        int count = pq_count(&p->pkt_queue, &total_in, &total_out);
        printf("[player] queue: %d/%d packets  (in=%d out=%d per sec)\n", count,
               PACKET_QUEUE_MAX, total_in - last_in, total_out - last_out);
        last_in  = total_in;
        last_out = total_out;
        last_log = now;
      }
    } else {
      av_packet_unref(pkt);
    }
  }

  pq_abort(&p->pkt_queue);
  av_packet_free(&pkt);
  printf("[player] read thread exited\n");
  return 0;
}

/* ============================================================================
 * DECODE THREAD — decodes packets and publishes frames to the slot
 * ============================================================================
 */

static unsigned __stdcall decode_thread_func(void *arg) {
  Player  *p     = (Player *)arg;
  AVPacket *pkt  = av_packet_alloc();
  AVFrame  *frame = av_frame_alloc();

  printf("[player] decode thread started\n");

  while (p->running) {
    if (pq_pop(&p->pkt_queue, pkt) < 0)
      break;

    int ret = avcodec_send_packet(p->codec_ctx, pkt);
    av_packet_unref(pkt);
    if (ret < 0)
      continue;

    while (ret >= 0) {
      ret = avcodec_receive_frame(p->codec_ctx, frame);
      if (ret < 0)
        break;

      p->width  = frame->width;
      p->height = frame->height;

      PlayerColorRange range;
      PlayerPixFmt     fmt = pix_fmt_map(frame->format, frame->color_range, &range);

      AVFrame *out = frame;
      if (fmt == PLAYER_PIX_NONE) {
        /* convert_to_i420 đã ép srcRange theo `range` và dstRange = limited,
         * nên frame ra thật sự là limited — nhãn dưới đây không phải giả định. */
        if (convert_to_i420(p, frame, range) < 0) {
          av_frame_unref(frame);
          continue;
        }
        out   = p->conv_frame;
        fmt   = PLAYER_PIX_I420;
        range = PLAYER_RANGE_LIMITED;
      }

      frame_slot_publish(&p->slot, out, fmt, range);
      av_frame_unref(frame);
    }
  }

  av_packet_free(&pkt);
  av_frame_free(&frame);
  printf("[player] decode thread exited\n");
  return 0;
}

/* ============================================================================
 * PUBLIC API
 * ============================================================================
 */

PLAYER_API Player *player_create(void) {
  Player *p = calloc(1, sizeof(Player));
  if (!p)
    return NULL;
  frame_slot_init(&p->slot);
  MUTEX_INIT(&p->error_mutex);
  set_state(p, PLAYER_STATE_IDLE);
  return p;
}

PLAYER_API void player_destroy(Player *p) {
  if (!p)
    return;
  player_close(p);
  frame_slot_destroy(&p->slot);
  MUTEX_DESTROY(&p->error_mutex);
  free(p);
}

PLAYER_API int player_open(Player *p, const char *url, const char *id, int index) {
  (void)id;
  (void)index;

  if (!p) {
    fprintf(stderr, "[player] player_open: p is NULL\n");
    return -1;
  }
  if (!url) {
    fprintf(stderr, "[player] player_open: url is NULL\n");
    return -1;
  }

  if (p->running)
    player_close(p);

  clear_error(p);
  set_state(p, PLAYER_STATE_OPENING);
  printf("[player] opening: %s\n", url);

  AVFormatContext *fmt_ctx = avformat_alloc_context();
  fmt_ctx->interrupt_callback.callback = decode_interrupt_cb;
  fmt_ctx->interrupt_callback.opaque   = p;

  AVDictionary *opts = NULL;
  av_dict_set(&opts, "rtsp_transport", "tcp", 0);
  av_dict_set(&opts, "stimeout", "5000000", 0); /* 5 s */

  p->running = 1; /* phải là 1 trước khi mở để interrupt_cb trả 0 */

  int ret = avformat_open_input(&fmt_ctx, url, NULL, &opts);
  av_dict_free(&opts);
  if (ret < 0) {
    set_error(p, "avformat_open_input failed", ret);
    p->running = 0;
    avformat_free_context(fmt_ctx);
    return ret;
  }

  ret = avformat_find_stream_info(fmt_ctx, NULL);
  if (ret < 0) {
    set_error(p, "avformat_find_stream_info failed", ret);
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return ret;
  }

  int video_idx = av_find_best_stream(fmt_ctx, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
  if (video_idx < 0) {
    set_error_str(p, "no video stream found");
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return -1;
  }

  AVCodecParameters *codecpar = fmt_ctx->streams[video_idx]->codecpar;
  const AVCodec     *codec    = avcodec_find_decoder(codecpar->codec_id);
  if (!codec) {
    char msg[ERROR_BUF_SIZE];
    snprintf(msg, sizeof(msg), "decoder not found for codec_id %d",
             codecpar->codec_id);
    set_error_str(p, msg);
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return -1;
  }

  AVCodecContext *codec_ctx = avcodec_alloc_context3(codec);
  avcodec_parameters_to_context(codec_ctx, codecpar);
  codec_ctx->thread_count = 2;

  ret = avcodec_open2(codec_ctx, codec, NULL);
  if (ret < 0) {
    set_error(p, "avcodec_open2 failed", ret);
    avcodec_free_context(&codec_ctx);
    p->running = 0;
    avformat_close_input(&fmt_ctx);
    return ret;
  }

  AVStream *st  = fmt_ctx->streams[video_idx];
  double    fps = 0.0;
  if (st->avg_frame_rate.den && st->avg_frame_rate.num)
    fps = av_q2d(st->avg_frame_rate);
  else if (st->r_frame_rate.den && st->r_frame_rate.num)
    fps = av_q2d(st->r_frame_rate);

  p->fmt_ctx          = fmt_ctx;
  p->video_stream_idx = video_idx;
  p->codec_ctx        = codec_ctx;
  p->width            = codec_ctx->width;
  p->height           = codec_ctx->height;
  p->fps              = fps;
  p->sws_ctx          = NULL;
  p->conv_frame       = NULL;
  p->sws_src_w        = 0;
  p->sws_src_h        = 0;
  p->sws_src_fmt      = AV_PIX_FMT_NONE;

  printf("[player] codec opened: %s, %dx%d @ %.2f fps\n", codec->name, p->width,
         p->height, fps);

  pq_init(&p->pkt_queue, PACKET_QUEUE_MAX);
  set_state(p, PLAYER_STATE_PLAYING);

  if (thread_create(&p->read_tid, read_thread_func, p) != 0) {
    set_error_str(p, "read thread_create failed");
    p->running = 0;
    pq_destroy(&p->pkt_queue);
    avcodec_free_context(&p->codec_ctx);
    avformat_close_input(&p->fmt_ctx);
    return -1;
  }

  if (thread_create(&p->decode_tid, decode_thread_func, p) != 0) {
    /* read thread đã chạy — phải gỡ nó xuống trước khi giải phóng context,
     * nếu không nó sẽ đọc trên fmt_ctx đã bị free. */
    p->running = 0;
    pq_abort(&p->pkt_queue);
    thread_join(p->read_tid);
    p->read_tid = NULL;
    pq_destroy(&p->pkt_queue);
    avcodec_free_context(&p->codec_ctx);
    avformat_close_input(&p->fmt_ctx);
    /* Đặt sau cùng: read thread vừa join có thể đã ghi một lỗi khác vào đây. */
    set_error_str(p, "decode thread_create failed");
    return -1;
  }

  printf("[player] started\n");
  return 0;
}

PLAYER_API void player_close(Player *p) {
  if (!p || !p->running)
    return;

  printf("[player] closing...\n");

  /* running = 0 khiến decode_interrupt_cb trả 1, gỡ kẹt av_read_frame. */
  p->running = 0;
  pq_abort(&p->pkt_queue);

  thread_join(p->read_tid);
  thread_join(p->decode_tid);
  p->read_tid   = NULL;
  p->decode_tid = NULL;

  int total_in, total_out;
  int left = pq_count(&p->pkt_queue, &total_in, &total_out);
  printf("[player] queue: %d packets left at close (in=%d out=%d)\n", left,
         total_in, total_out);

  pq_destroy(&p->pkt_queue);

  if (p->sws_ctx) {
    sws_freeContext(p->sws_ctx);
    p->sws_ctx = NULL;
  }
  av_frame_free(&p->conv_frame);
  if (p->codec_ctx)
    avcodec_free_context(&p->codec_ctx);
  if (p->fmt_ctx)
    avformat_close_input(&p->fmt_ctx);

  /* Giữ nguyên ERROR/ENDED để tầng trên còn đọc được lý do dừng. */
  if (player_get_state(p) == PLAYER_STATE_PLAYING)
    set_state(p, PLAYER_STATE_IDLE);

  printf("[player] closed\n");
}

PLAYER_API int player_acquire_frame(Player *p, uint64_t last_seq, PlayerFrame **out) {
  if (!p || !out) {
    if (out)
      *out = NULL;
    return 0;
  }
  return frame_slot_acquire(&p->slot, last_seq, out);
}

PLAYER_API uint64_t player_latest_seq(Player *p) {
  return p ? frame_slot_seq(&p->slot) : 0;
}

PLAYER_API PlayerState player_get_state(Player *p) {
  return p ? (PlayerState)atom_load32(&p->state) : PLAYER_STATE_IDLE;
}

PLAYER_API size_t player_get_error(Player *p, char *buf, size_t bufsize) {
  if (!buf || bufsize == 0)
    return 0;
  buf[0] = '\0';
  if (!p)
    return 0;

  MUTEX_LOCK(&p->error_mutex);
  size_t len = strlen(p->error);
  if (len >= bufsize)
    len = bufsize - 1;
  memcpy(buf, p->error, len);
  MUTEX_UNLOCK(&p->error_mutex);

  buf[len] = '\0';
  return len;
}

PLAYER_API int    player_get_width(Player *p)  { return p ? p->width  : 0;   }
PLAYER_API int    player_get_height(Player *p) { return p ? p->height : 0;   }
PLAYER_API double player_get_fps(Player *p)    { return p ? p->fps    : 0.0; }
```

`player_frame_info` và `player_frame_release` **không** nằm ở file này — chúng đã
được cài trong `core/frame_slot.c` ở Task 5.

- [ ] **Step 2: Build thư viện**

Run: `cmake --build build --config Release --target player`
Expected: build thành công, tạo `build/Release/player.dll` và `build/Release/player.lib`, không có warning C4013 (implicit declaration).

- [ ] **Step 3: Chạy lại toàn bộ test để chắc không phá vỡ gì**

Run: `ctest --test-dir build -C Release --output-on-failure`
Expected: `100% tests passed, 0 tests failed out of 4`

- [ ] **Step 4: Commit**

```bash
git add core/player.c
git commit -m "feat(core): publish AVFrame to slot, drop RGB24 path"
```

---

## Task 7: `tools/probe_frame.c` — kiểm chứng core không cần Qt

**Files:**
- Create: `tools/probe_frame.c`
- Modify: `CMakeLists.txt` (thêm target `probe_frame`)

- [ ] **Step 1: Viết `tools/probe_frame.c`**

```c
/*
 * probe_frame — mở một URL, chờ frame đầu tiên, ghi ra file PPM.
 *
 * Dùng để chứng minh core đúng mà không cần Qt: nếu ảnh PPM đúng màu và đúng
 * tỉ lệ thì lỗi hiển thị về sau nằm ở tầng shader, không phải ở core.
 *
 * Usage: probe_frame <url> <out.ppm> [timeout_ms]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libavutil/imgutils.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>

#include "player.h"

static enum AVPixelFormat to_av_fmt(PlayerPixFmt fmt, PlayerColorRange range) {
  if (fmt == PLAYER_PIX_NV12)
    return AV_PIX_FMT_NV12;
  return range == PLAYER_RANGE_FULL ? AV_PIX_FMT_YUVJ420P : AV_PIX_FMT_YUV420P;
}

static int write_ppm(const char *path, const uint8_t *rgb, int w, int h, int stride) {
  FILE *f = fopen(path, "wb");
  if (!f) {
    fprintf(stderr, "cannot open %s for writing\n", path);
    return -1;
  }
  fprintf(f, "P6\n%d %d\n255\n", w, h);
  for (int y = 0; y < h; y++)
    fwrite(rgb + (size_t)y * stride, 1, (size_t)w * 3, f);
  fclose(f);
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: probe_frame <url> <out.ppm> [timeout_ms]\n");
    return 2;
  }
  const char *url        = argv[1];
  const char *out_path   = argv[2];
  int         timeout_ms = argc > 3 ? atoi(argv[3]) : 10000;

  Player *p = player_create();
  if (!p) {
    fprintf(stderr, "player_create failed\n");
    return 1;
  }

  char errbuf[256];

  if (player_open(p, url, "", 0) < 0) {
    player_get_error(p, errbuf, sizeof(errbuf));
    fprintf(stderr, "open failed: %s\n", errbuf);
    player_destroy(p);
    return 1;
  }

  /* Chờ frame đầu tiên. */
  PlayerFrame *frame    = NULL;
  int64_t      deadline = av_gettime_relative() + (int64_t)timeout_ms * 1000;
  while (av_gettime_relative() < deadline) {
    if (player_acquire_frame(p, 0, &frame))
      break;
    PlayerState st = player_get_state(p);
    if (st == PLAYER_STATE_ERROR || st == PLAYER_STATE_ENDED) {
      player_get_error(p, errbuf, sizeof(errbuf));
      fprintf(stderr, "stream stopped before first frame: state=%d %s\n", st,
              errbuf);
      player_destroy(p);
      return 1;
    }
    av_usleep(10000);
  }

  if (!frame) {
    fprintf(stderr, "timed out after %d ms waiting for a frame\n", timeout_ms);
    player_destroy(p);
    return 1;
  }

  PlayerFrameInfo info;
  player_frame_info(frame, &info);
  printf("frame: %dx%d fmt=%d range=%d seq=%llu linesize=[%d,%d,%d]\n",
         info.width, info.height, info.format, info.range,
         (unsigned long long)info.seq, info.linesize[0], info.linesize[1],
         info.linesize[2]);

  /* YUV -> RGB24 để ghi PPM. Đây là việc của tool, không phải của core. */
  struct SwsContext *sws =
      sws_getContext(info.width, info.height, to_av_fmt(info.format, info.range),
                     info.width, info.height, AV_PIX_FMT_RGB24, SWS_BILINEAR,
                     NULL, NULL, NULL);
  if (!sws) {
    fprintf(stderr, "sws_getContext failed\n");
    player_frame_release(frame);
    player_destroy(p);
    return 1;
  }

  int      rgb_stride = info.width * 3;
  uint8_t *rgb        = malloc((size_t)rgb_stride * info.height);

  const uint8_t *src[4]      = {info.plane[0], info.plane[1], info.plane[2], NULL};
  int            src_ls[4]   = {info.linesize[0], info.linesize[1], info.linesize[2], 0};
  uint8_t       *dst[4]      = {rgb, NULL, NULL, NULL};
  int            dst_ls[4]   = {rgb_stride, 0, 0, 0};

  sws_scale(sws, src, src_ls, 0, info.height, dst, dst_ls);

  int rc = write_ppm(out_path, rgb, info.width, info.height, rgb_stride);
  if (rc == 0)
    printf("wrote %s\n", out_path);

  free(rgb);
  sws_freeContext(sws);

  /* Cố ý destroy player TRƯỚC khi release frame: kiểm chứng quy tắc
   * "PlayerFrame sống độc lập với Player" trên đường chạy thật. */
  player_destroy(p);
  player_frame_release(frame);

  return rc == 0 ? 0 : 1;
}
```

Thêm vào cuối `CMakeLists.txt` (thay dòng comment `# (probe_frame được thêm ở Task 7)`):

```cmake
add_executable(probe_frame tools/probe_frame.c)
target_link_libraries(probe_frame PRIVATE player ffmpeg)
```

- [ ] **Step 2: Build**

Run: `cmake --build build --config Release --target probe_frame`
Expected: build thành công, tạo `build/Release/probe_frame.exe`

- [ ] **Step 3: Chạy với một file video local**

Cần một file mp4 bất kỳ. Nếu chưa có, tạo bằng FFmpeg (thanh màu chuẩn, rất tiện để soi màu sai):

```powershell
C:\ffmpeg\bin\ffmpeg.exe -f lavfi -i smptebars=size=640x360:rate=25 -t 3 -pix_fmt yuv420p test_bars.mp4
$env:PATH = "C:\ffmpeg\bin;$env:PATH"
.\build\Release\probe_frame.exe test_bars.mp4 bars.ppm
```

Expected stdout:
```
[player] opening: test_bars.mp4
[player] codec opened: h264, 640x360 @ 25.00 fps
frame: 640x360 fmt=1 range=0 seq=... linesize=[640,320,320]
wrote bars.ppm
```

`fmt=1` là `PLAYER_PIX_I420`, `range=0` là LIMITED. Nếu `linesize[0]` khác 640 thì
cũng bình thường (align) — chính đó là lý do Plan 2 phải dùng `setDataStride`.

- [ ] **Step 4: Kiểm tra ảnh bằng mắt**

Mở `bars.ppm` (IrfanView, GIMP, hoặc convert bằng `ffmpeg -i bars.ppm bars.png`).
Expected: thanh màu SMPTE đúng thứ tự **trắng, vàng, cyan, lục, tím, đỏ, lam** từ
trái sang phải, không bị xé chéo, không lệch màu.

Nếu ảnh bị xé chéo → sai xử lý `linesize`. Nếu màu bị hoán vị → sai thứ tự plane.

- [ ] **Step 5: Chạy với RTSP thật (nếu có camera trong tầm)**

```powershell
.\build\Release\probe_frame.exe "rtsp://192.168.1.28:8554/live/cam1" cam.ppm 15000
```

Expected: in ra thông tin frame và `wrote cam.ppm`. Nếu không có camera thì bỏ qua bước này — bước 3-4 đã đủ chứng minh core.

- [ ] **Step 6: Commit**

```bash
git add tools/probe_frame.c CMakeLists.txt
git commit -m "feat(tools): add probe_frame for Qt-free core verification"
```

---

## Task 8: Dọn dẹp phần cũ

**Files:**
- Delete: `build.sh`, `example/demo_simple_player.py`, `example/demo_multi_player.py`
- Modify: `README.md`

- [ ] **Step 1: Xoá file cũ**

```bash
git rm build.sh example/demo_simple_player.py example/demo_multi_player.py
```

Hai demo này dùng `player_set_frame_callback` và `player_get_frame` — các API đã bị
xoá ở Task 2, nên chúng không thể chạy được nữa. App thay thế sẽ được viết ở Plan 3.

- [ ] **Step 2: Ghi phần Build vào `README.md`**

Chèn ngay sau dòng tiêu đề `# player-sample` (giữ nguyên phần còn lại của file):

```markdown
Thư viện player video tối giản trên nền FFmpeg. Core xuất AVFrame dạng YUV qua
handle đếm tham chiếu; consumer tự upload lên GPU.

## Build

Yêu cầu: MSVC 2022 x64, CMake ≥ 3.21, FFmpeg (shared, có file .lib) tại `C:/ffmpeg`.

```powershell
.\build.ps1                       # Release
.\build.ps1 -Clean -Config Debug
.\build.ps1 -FfmpegRoot D:/ffmpeg
```

Kết quả: `build/Release/player.dll`.

## Test

```powershell
ctest --test-dir build -C Release --output-on-failure
```

## Kiểm chứng nhanh không cần Qt

```powershell
$env:PATH = "C:\ffmpeg\bin;$env:PATH"
.\build\Release\probe_frame.exe <url-hoặc-file> out.ppm
```

Ghi frame đầu tiên ra file PPM. Ảnh đúng nghĩa là core chạy đúng.
```

- [ ] **Step 3: Xác nhận build và test vẫn sạch từ đầu**

```powershell
.\build.ps1 -Clean
ctest --test-dir build -C Release --output-on-failure
```

Expected: build thành công, `100% tests passed, 0 tests failed out of 4`

- [ ] **Step 4: Commit**

```bash
git add -A README.md build.sh example/
git commit -m "chore: remove ctypes demos and MinGW build script"
```

---

## Hoàn thành Plan 1 khi

- [ ] `.\build.ps1 -Clean` chạy sạch, không warning từ file của project
- [ ] `ctest --test-dir build -C Release` → 4/4 pass
- [ ] `probe_frame` ghi ra ảnh PPM đúng màu từ một file mp4 local
- [ ] `core/player.h` không include header FFmpeg nào
- [ ] Không còn tham chiếu tới `player_get_frame`, `player_set_frame_callback`,
      `player_set_display_size` ở bất kỳ đâu trong repo:
      `git grep -n "player_get_frame\|set_frame_callback\|set_display_size"` không ra kết quả

Sau đó chuyển sang **Plan 2 — Plugin QML VideoItem**.
