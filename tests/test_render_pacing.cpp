// Luật nhịp của RenderClock: renderDue()/nextRenderDue() là hàm thuần nên mô
// phỏng được timer có jitter mà không cần event loop.
#include "render/renderpacing.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTimer>

#include <cstdio>

static int failures = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
      ++failures;                                                            \
    }                                                                        \
  } while (0)

/* Jitter kiểu timer Windows: tick lệch vài ms quanh mốc danh nghĩa. */
static const int kJitter[] = {-2, +2, -1, +1};

/* Đếm số lần vẽ của một item maxFps trong durationMs khi timer chạy với chu kỳ
 * timerIntervalMs (chu kỳ của item nhanh nhất). Ticks trong [stallFrom,
 * stallTo) bị bỏ (timer nghẽn); minGapOut nhận khoảng cách nhỏ nhất giữa hai
 * lần vẽ sau stallTo. */
static int countRenders(int maxFps, int timerIntervalMs, int durationMs,
                        int stallFrom = -1, int stallTo = -1,
                        qint64 *minGapOut = nullptr) {
  qint64 nextDue = 0, last = -1, minGap = 1 << 30;
  int    count   = 0;
  for (int k = 1;; ++k) {
    const qint64 now = qint64(timerIntervalMs) * k + kJitter[k % 4];
    if (now > durationMs)
      break;
    if (now >= stallFrom && now < stallTo)
      continue;
    if (renderDue(now, nextDue, timerIntervalMs)) {
      nextDue = nextRenderDue(now, nextDue, maxFps, timerIntervalMs);
      if (stallTo >= 0 && last >= stallTo && now - last < minGap)
        minGap = now - last;
      last = now;
      ++count;
    }
  }
  if (minGapOut)
    *minGapOut = minGap;
  return count;
}

/* Nguồn 30 fps có jitter ±3 ms đổ vào một ô "frame mới nhất" (frame chưa vẽ
 * bị frame sau ghi đè, như frame_slot). Item vẽ ở tick khi renderDue và có
 * frame mới — giống RenderClock::tick + VideoItem::maybeUpdate. Trả số frame
 * nguồn được hiển thị trong durationMs. */
static int framesShown(int maxFps, int timerIntervalMs, int durationMs,
                       int *sourceFramesOut, int jitterMs = 3) {
  /* LCG cố định: kết quả lặp lại được. */
  unsigned rng = 12345u;
  auto jitter = [&rng](int amp) {
    rng = rng * 1103515245u + 12345u;
    return int((rng >> 16) % unsigned(2 * amp + 1)) - amp;
  };
  qint64 nextDue = 0;
  int latest = -1, shown = -1, shownCount = 0, sources = 0;
  qint64 nextFrameUs = 1000; /* frame k đến ở 1 ms + k·33.333 ms ± 3 ms */
  qint64 frameJitterUs = qint64(jitter(jitterMs)) * 1000;
  for (int k = 1;; ++k) {
    const qint64 now = qint64(timerIntervalMs) * k + kJitter[k % 4];
    if (now > durationMs)
      break;
    while (nextFrameUs + frameJitterUs <= now * 1000) {
      ++latest;
      ++sources;
      nextFrameUs += 1000000 / 30;
      frameJitterUs = qint64(jitter(jitterMs)) * 1000;
    }
    if (!renderDue(now, nextDue, timerIntervalMs) || latest == shown)
      continue;
    shown = latest;
    ++shownCount;
    nextDue = nextRenderDue(now, nextDue, maxFps, timerIntervalMs);
  }
  if (sourceFramesOut)
    *sourceFramesOut = sources;
  return shownCount;
}

static void report(const char *name, int n) {
  std::printf("%s: %d renders / 10 s\n", name, n);
}

/* RenderClock gọi m_timer.setTimerType(kRenderTimerType). Chạy thật một
 * QTimer cùng loại, 33 ms trong ~1 s (31 tick): CoarseTimer trên Windows chỉ ~20.8 Hz
 * (bắn mỗi ~48 ms) → maxRenderFps=30 ra ~21 fps. Ngưỡng 26 Hz chừa jitter. */
static double timerRateHz(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  QTimer timer;
  timer.setTimerType(kRenderTimerType);
  timer.setInterval(33);
  int ticks = 0;
  QElapsedTimer clock;
  QObject::connect(&timer, &QTimer::timeout, [&] {
    if (++ticks == 31)
      app.quit();
  });
  clock.start();
  timer.start();
  QTimer::singleShot(3000, &app, &QCoreApplication::quit); /* chặn treo */
  app.exec();
  return ticks * 1000.0 / qMax<qint64>(1, clock.elapsed());
}

int main(int argc, char **argv) {
  CHECK(kRenderTimerType == Qt::PreciseTimer);
  const double hz = timerRateHz(argc, argv);
  std::printf("render_timer_33ms: %.1f Hz\n", hz);
  CHECK(hz >= 26.0);

  /* Timer RenderClock = 1× maxFps nhanh nhất (renderTimerIntervalMs). Mỗi tick
   * có ô đến hạn làm cả cửa sổ Qt Quick vẽ lại, nên tick 2× (16 ms) đẩy cửa
   * sổ lên ~60 lần vẽ/s với nguồn 30 fps và nhân đôi tải 3D (VMS, Intel). */
  CHECK(renderTimerIntervalMs(30) == 33);
  CHECK(renderTimerIntervalMs(25) == 40);
  CHECK(renderTimerIntervalMs(60) == 16);
  CHECK(renderTimerIntervalMs(240) == 4); /* sàn 4 ms */
  CHECK(renderTimerIntervalMs(0) == 1000);

  /* Timer 1× (33 ms, chu kỳ cũ): luật hạn chót vẫn giữ đúng 30. */
  const int at30 = countRenders(30, 33, 10000);
  report("30fps_timer33", at30);
  CHECK(at30 >= 295 && at30 <= 305);

  /* 30 fps, timer renderTimerIntervalMs(30) = 33 ms: mỗi tick một lần vẽ. */
  const int fast = countRenders(30, renderTimerIntervalMs(30), 10000);
  report("30fps_timer_default", fast);
  CHECK(fast >= 295 && fast <= 305);
  /* Số tick của cửa sổ trong 10 s (mỗi tick có ô đến hạn = một lần vẽ cả scene). */
  CHECK(10000 / renderTimerIntervalMs(30) <= 305);

  /* Giới hạn không được vẽ dư khi timer nhanh hơn (2× của chính nó, hoặc
   * item nhanh nhất là 45 fps → timer 11 ms). */
  const int at25 = countRenders(25, renderTimerIntervalMs(25), 10000);
  report("25fps_timer20", at25);
  CHECK(at25 <= 255);
  const int at25b = countRenders(25, 33, 10000);
  report("25fps_timer33", at25b);
  CHECK(at25b <= 255);
  const int at45 = countRenders(45, renderTimerIntervalMs(45), 10000);
  report("45fps_timer11", at45);
  CHECK(at45 <= 455);
  const int at30b = countRenders(30, renderTimerIntervalMs(60), 10000);
  report("30fps_timer8", at30b);
  CHECK(at30b >= 295 && at30b <= 305);

  /* 60 fps, timer 8 ms: hạn chót giữ trung bình ~600. */
  const int at60 = countRenders(60, renderTimerIntervalMs(60), 10000);
  report("60fps_timer8", at60);
  CHECK(at60 >= 590 && at60 <= 610);

  /* Phách tick/frame: nguồn 30 fps ±3 ms, maxFps 30. Tick 1× bỏ một ít frame
   * khi tick rơi ngay trước frame mới (đánh đổi chấp nhận để cửa sổ vẽ 30 lần/s
   * thay vì 60); vẫn phải hiện ≥ 94 %. Tick 16 ms chỉ in để so sánh. */
  int src1 = 0, src2 = 0;
  const int shown1 = framesShown(30, renderTimerIntervalMs(30), 10000, &src1);
  const int shown2 = framesShown(30, 16, 10000, &src2);
  std::printf("frames_shown 30fps src: timer1x(33ms) %d/%d = %.1f%%, "
              "timer16ms %d/%d = %.1f%%\n",
              shown1, src1, 100.0 * shown1 / src1, shown2, src2,
              100.0 * shown2 / src2);
  CHECK(shown1 * 100 >= src1 * 94);
  CHECK(shown1 <= src1);
  /* Thông tin (không CHECK): jitter nguồn lớn hơn (camera mạng, decode nghẽn). */
  for (int j : {6, 10}) {
    int s1 = 0, s2 = 0;
    const int a = framesShown(30, renderTimerIntervalMs(30), 10000, &s1, j);
    const int b = framesShown(30, 16, 10000, &s2, j);
    std::printf("frames_shown jitter +-%d ms: timer1x %.1f%%, timer16ms %.1f%%\n",
                j, 100.0 * a / s1, 100.0 * b / s2);
  }

  /* Sau khi timer nghẽn 500 ms không vẽ dồn để trả nợ: hai lần vẽ liền nhau
   * vẫn cách ít nhất minGap − interval/2. */
  qint64 gapAfterStall = 0;
  countRenders(30, renderTimerIntervalMs(30), 10000, 3000, 3500, &gapAfterStall);
  std::printf("30fps_timer_default min gap after stall: %lld ms\n",
              (long long)gapAfterStall);
  CHECK(gapAfterStall >= 33 - 17);

  /* Biên / sentinel (hạn chót tính bằng micro giây). */
  CHECK(renderDue(0, 0, 33));                  /* chưa vẽ → đến hạn */
  CHECK(renderDue(5, 0, 33));
  CHECK(nextRenderDue(1000, 0, 30, 33) == 1000000 + 33333);
  CHECK(!renderDue(1016, 1033333, 33));        /* 17.333 ms trước hạn */
  CHECK(renderDue(1017, 1033333, 33));         /* 16.333 ms ≤ nửa chu kỳ */
  CHECK(renderDue(1017, 1033500, 33));         /* đúng biên 16.5 ms */
  CHECK(!renderDue(1016, 1033500, 33));
  /* Vẽ sớm không dời hạn: hạn mới tính từ hạn cũ. */
  CHECK(nextRenderDue(1017, 1033333, 30, 33) == 1066666);
  /* Trễ xa: hạn mới = now + minGap − interval/2, không vẽ dồn. */
  CHECK(nextRenderDue(2000, 1033333, 30, 33) == 2000000 + 33333 - 16500);
  /* maxFps <= 0 được chặn về 1. */
  CHECK(nextRenderDue(1000, 0, 0, 33) == 2000000);

  if (failures) {
    std::printf("%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("all checks passed\n");
  return 0;
}
