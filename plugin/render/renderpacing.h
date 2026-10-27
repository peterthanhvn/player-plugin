#pragma once

#include <QtGlobal>
#include <QtCore/qnamespace.h>

/*
 * Luật nhịp của RenderClock, tách ra thành hàm thuần để test được.
 *
 * Timer chạy theo chu kỳ của item nhanh nhất và luôn lệch vài ms. So nguyên
 * `now − last ≥ 1000/maxFps` thì một tick sớm 1 ms bị bỏ và phải chờ cả chu kỳ
 * kế tiếp: maxRenderFps=30 với timer 33 ms thực ra chỉ ra ~21 fps. Còn cho phép
 * sớm nửa chu kỳ so với LẦN VẼ TRƯỚC thì vẽ dư, vì mỗi lần sớm cộng dồn:
 * 25 fps cạnh item 30 fps ra 30 fps, 45 cạnh 60 ra ~62.
 *
 * Vì vậy mỗi item giữ một hạn chót (nextDueUs, micro giây) cộng thêm đúng
 * 1e6/maxFps sau mỗi lần vẽ — tính từ HẠN CHÓT cũ chứ không từ lúc vẽ — nên
 * trung bình dài hạn đúng bằng maxFps và không vượt. Tick được nhận khi đã tới
 * cách hạn chót tối đa nửa chu kỳ timer: tick gần hạn nhất được vẽ.
 *
 * Bị trễ (timer nghẽn, ô ẩn, chưa có frame mới) thì không vẽ dồn để "trả nợ":
 * hạn kế tiếp ít nhất là now + minGap − interval/2, tức lần vẽ sau vẫn cách
 * lần này gần một minGap.
 *
 * nextDueUs == 0: item chưa vẽ lần nào → đến hạn ngay.
 */

/* true khi tick lúc nowMs nên vẽ item có hạn chót nextDueUs. */
inline bool renderDue(qint64 nowMs, qint64 nextDueUs, int timerIntervalMs) {
  if (nextDueUs == 0)
    return true;
  return nowMs * 1000 >= nextDueUs - qint64(timerIntervalMs) * 500;
}

/* Hạn chót mới sau khi item vừa vẽ ở nowMs. */
inline qint64 nextRenderDue(qint64 nowMs, qint64 nextDueUs, int maxFps,
                            int timerIntervalMs) {
  const qint64 nowUs = nowMs * 1000;
  const qint64 gapUs = 1000000 / qMax(1, maxFps);
  if (nextDueUs == 0)
    return nowUs + gapUs;
  const qint64 halfUs = qint64(timerIntervalMs) * 500;
  return qMax(nextDueUs + gapUs, nowUs + gapUs - halfUs);
}

/* Chu kỳ timer của RenderClock: 1× maxRenderFps lớn nhất, tối thiểu 4 ms.
 * Mỗi tick có ít nhất một ô đến hạn làm CẢ cửa sổ Qt Quick vẽ lại (mọi ô +
 * giao diện, MSAA nếu bật). Tick 2× (16 ms, bỏ ngày 2026-10-20) tránh được
 * "phách" tick/frame (tick rơi ngay trước frame mới → frame đó chờ thêm một
 * chu kỳ) nhưng đẩy cửa sổ lên ~60 lần vẽ/s với nguồn 30 fps, gấp đôi tải 3D
 * của GPU Qt (VMS: Intel 3D 74-78 % ở 13 ô). Tick 1× gom các ô
 * đến hạn vào cùng một lần vẽ; đổi lại một ít frame bị bỏ khi pha lệch
 * (test_render_pacing: ≥ 94 % frame hiện với nguồn ±3 ms). */
inline int renderTimerIntervalMs(int fastestMaxFps) {
  return qMax(4, 1000 / qMax(1, fastestMaxFps));
}

/* Loại timer của RenderClock. Qt::CoarseTimer (mặc định của QTimer) trên
 * Windows bị gom theo tick hệ thống: interval 33 ms thực tế bắn mỗi ~48 ms
 * (20.8 Hz, đo PySide6 6.11.1), nên maxRenderFps=30 chỉ ra ~21 fps dù luật
 * hạn chót ở trên đúng. PreciseTimer bắn đúng 33 ms. */
constexpr Qt::TimerType kRenderTimerType = Qt::PreciseTimer;
