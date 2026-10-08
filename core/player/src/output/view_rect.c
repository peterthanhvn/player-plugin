/*
 * Zoom Detail view math (public declarations in player.h).
 *
 * Pure functions over PlayerViewRect: no allocation, no I/O, no threading —
 * callers own synchronisation. See docs/zoom-detail-view.md.
 *
 * Gestures arrive in coordinates of the picture CURRENTLY SHOWN, so both zoom
 * functions map them through the current view first. Their result is again a
 * PlayerViewRect: region and wheel gestures can be mixed in any order.
 */
#include "player.h"

#include <math.h>
#include <stddef.h>

/* Zoom factor of one wheel notch (angleDelta 120). */
#define VIEW_WHEEL_STEP 1.25
/* A view this close to the whole frame is the whole frame. */
#define VIEW_FULL_EPSILON 1e-6
/* Never zoom further than 1/32 of the frame, whatever the caller asks. */
#define VIEW_MIN_SIZE (1.0 / 32.0)

static double clamp(double value, double low, double high) {
  return value < low ? low : (value > high ? high : value);
}

static void set_whole_frame(PlayerViewRect *view) {
  view->active = 0;
  view->cx = 0.5;
  view->cy = 0.5;
  view->size = 1.0;
}

/* NULL, an inactive view, or a malformed one all mean the whole frame. */
static PlayerViewRect normalized(const PlayerViewRect *view) {
  PlayerViewRect current;
  if (view && view->active && isfinite(view->cx) && isfinite(view->cy) &&
      isfinite(view->size) && view->size > 0.0 &&
      view->size < 1.0 - VIEW_FULL_EPSILON)
    current = *view;
  else
    set_whole_frame(&current);
  return current;
}

static double effective_min_size(double min_size) {
  if (!isfinite(min_size) || min_size < VIEW_MIN_SIZE)
    return VIEW_MIN_SIZE;
  return min_size > 1.0 ? 1.0 : min_size;
}

/* Fall back to the whole frame, or keep the view inside it. */
static void settle(PlayerViewRect *view, double cx, double cy, double size) {
  if (size >= 1.0 - VIEW_FULL_EPSILON) {
    set_whole_frame(view);
    return;
  }
  view->active = 1;
  view->size = size;
  view->cx = clamp(cx, size / 2.0, 1.0 - size / 2.0);
  view->cy = clamp(cy, size / 2.0, 1.0 - size / 2.0);
}

void player_view_reset(PlayerViewRect *view) {
  if (view)
    set_whole_frame(view);
}

void player_view_zoom_region(PlayerViewRect *view, double cx, double cy,
                             double w, double h, double min_size) {
  if (!view || !isfinite(cx) || !isfinite(cy) || !isfinite(w) ||
      !isfinite(h) || w <= 0.0 || h <= 0.0)
    return;
  const PlayerViewRect current = normalized(view);
  const double left = current.cx - current.size / 2.0;
  const double top = current.cy - current.size / 2.0;
  /* The larger side decides, so the whole drawn rectangle stays visible. */
  const double size = clamp((w > h ? w : h) * current.size,
                            effective_min_size(min_size), 1.0);
  settle(view, left + cx * current.size, top + cy * current.size, size);
}

void player_view_zoom_wheel(PlayerViewRect *view, double cx, double cy,
                            double notches, double min_size) {
  if (!view || !isfinite(cx) || !isfinite(cy) || !isfinite(notches) ||
      notches == 0.0)
    return;
  const PlayerViewRect current = normalized(view);
  const double left = current.cx - current.size / 2.0;
  const double top = current.cy - current.size / 2.0;
  const double anchor_x = left + cx * current.size;
  const double anchor_y = top + cy * current.size;
  /* Clamp before anchoring: the anchor must use the size actually applied. */
  const double size = clamp(current.size / pow(VIEW_WHEEL_STEP, notches),
                            effective_min_size(min_size), 1.0);
  settle(view, anchor_x - cx * size + size / 2.0,
         anchor_y - cy * size + size / 2.0, size);
}

void player_view_set(PlayerViewRect *view, int active, double cx, double cy,
                     double size) {
  if (!view)
    return;
  if (!active || !isfinite(cx) || !isfinite(cy) || !isfinite(size) ||
      size <= 0.0) {
    set_whole_frame(view);
    return;
  }
  /* Only the absolute floor: the sender already applied its own limit, and
   * applying this surface's limit would show a different picture. */
  settle(view, cx, cy, clamp(size, VIEW_MIN_SIZE, 1.0));
}

int player_view_equal(const PlayerViewRect *a, const PlayerViewRect *b) {
  const PlayerViewRect x = normalized(a);
  const PlayerViewRect y = normalized(b);
  return x.active == y.active && x.cx == y.cx && x.cy == y.cy &&
         x.size == y.size;
}

void player_view_source_rect(const PlayerViewRect *view, int frame_width,
                             int frame_height, int *x, int *y, int *width,
                             int *height) {
  int left = 0, top = 0, w = frame_width, h = frame_height;
  const PlayerViewRect current = normalized(view);

  if (current.active && frame_width >= 4 && frame_height >= 4) {
    w = (int)floor(current.size * frame_width + 0.5) & ~1;
    h = (int)floor(current.size * frame_height + 0.5) & ~1;
    if (w < 2)
      w = 2;
    if (h < 2)
      h = 2;
    if (w > frame_width)
      w = frame_width & ~1;
    if (h > frame_height)
      h = frame_height & ~1;

    /* Round to the nearest pixel before aligning: 0.325 * 1920 is 623.99... */
    left = (int)floor((current.cx - current.size / 2.0) * frame_width + 0.5) & ~1;
    top = (int)floor((current.cy - current.size / 2.0) * frame_height + 0.5) & ~1;
    if (left < 0)
      left = 0;
    if (top < 0)
      top = 0;
    if (left > frame_width - w)
      left = (frame_width - w) & ~1;
    if (top > frame_height - h)
      top = (frame_height - h) & ~1;
  }

  if (x)
    *x = left;
  if (y)
    *y = top;
  if (width)
    *width = w;
  if (height)
    *height = h;
}
