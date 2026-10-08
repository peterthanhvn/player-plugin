#include "player.h"
#include "test_util.h"

#include <math.h>

/* Value-style wrappers keep the scenarios below readable. */
typedef struct Pixels {
  int x, y, width, height;
} Pixels;

static PlayerViewRect identity(void) {
  PlayerViewRect view;
  player_view_reset(&view);
  return view;
}

static PlayerViewRect region(PlayerViewRect view, double cx, double cy,
                             double w, double h, double min_size) {
  player_view_zoom_region(&view, cx, cy, w, h, min_size);
  return view;
}

static PlayerViewRect wheel(PlayerViewRect view, double cx, double cy,
                            double notches, double min_size) {
  player_view_zoom_wheel(&view, cx, cy, notches, min_size);
  return view;
}

static Pixels pixels(PlayerViewRect view, int frame_width, int frame_height) {
  Pixels p;
  player_view_source_rect(&view, frame_width, frame_height, &p.x, &p.y,
                          &p.width, &p.height);
  return p;
}

static int equal(PlayerViewRect a, PlayerViewRect b) {
  return player_view_equal(&a, &b);
}

/* The floor documented in player.h. */
#define ABSOLUTE_MIN_SIZE (1.0 / 32.0)

#define NEAR(a, b) (fabs((a) - (b)) < 1e-9)
#define VIEW_IS(v, x, y, s)                                                  \
  ((v).active == 1 && NEAR((v).cx, (x)) && NEAR((v).cy, (y)) &&              \
   NEAR((v).size, (s)))
#define PIXELS_ARE(p, px, py, pw, ph)                                        \
  ((p).x == (px) && (p).y == (py) && (p).width == (pw) && (p).height == (ph))

static const double kMin = ABSOLUTE_MIN_SIZE;

int main(void) {
  const PlayerViewRect full = identity();
  CHECK(full.active == 0 && NEAR(full.size, 1.0));
  CHECK(PIXELS_ARE(pixels(full, 1920, 1080), 0, 0, 1920, 1080));

  /* Two regions in a row: the second is drawn on the already zoomed picture,
   * so it must be mapped through the first (docs/zoom-detail-view.md). */
  PlayerViewRect view = region(full, 0.5, 0.5, 0.5, 0.5, kMin);
  CHECK(VIEW_IS(view, 0.5, 0.5, 0.5));
  CHECK(PIXELS_ARE(pixels(view, 1920, 1080), 480, 270, 960, 540));
  view = region(view, 0.75, 0.25, 0.5, 0.5, kMin);
  CHECK(VIEW_IS(view, 0.625, 0.375, 0.25));
  CHECK(PIXELS_ARE(pixels(view, 1920, 1080), 960, 270, 480, 270));
  /* The same view on the sub stream covers the same part of the picture. */
  CHECK(PIXELS_ARE(pixels(view, 640, 360), 320, 90, 160, 90));

  /* Region, wheel, region, then wheel out: gestures mix in any order. */
  view = region(full, 0.5, 0.5, 0.5, 0.5, kMin);
  view = wheel(view, 0.75, 0.25, 1.0, kMin);
  CHECK(VIEW_IS(view, 0.525, 0.475, 0.4));
  CHECK(PIXELS_ARE(pixels(view, 1920, 1080), 624, 296, 768, 432));
  view = region(view, 0.5, 0.5, 0.5, 0.5, kMin);
  CHECK(VIEW_IS(view, 0.525, 0.475, 0.2));
  CHECK(PIXELS_ARE(pixels(view, 1920, 1080), 816, 404, 384, 216));
  view = wheel(view, 0.3, 0.9, -8.0, kMin);
  CHECK(view.active == 0);

  /* Wheel first, then a region. */
  view = wheel(full, 0.5, 0.5, 1.0, kMin);
  CHECK(VIEW_IS(view, 0.5, 0.5, 0.8));
  view = region(view, 0.25, 0.25, 0.5, 0.25, kMin);
  CHECK(VIEW_IS(view, 0.3, 0.3, 0.4));

  /* The source point under the cursor does not move when the wheel turns. */
  view = region(full, 0.4, 0.6, 0.5, 0.5, kMin);
  {
    const double before = view.cx - view.size / 2.0 + 0.2 * view.size;
    const PlayerViewRect zoomed = wheel(view, 0.2, 0.7, 2.0, kMin);
    const double after = zoomed.cx - zoomed.size / 2.0 + 0.2 * zoomed.size;
    CHECK(NEAR(before, after));
    /* In then out by the same amount at the same point returns to the start. */
    const PlayerViewRect back = wheel(zoomed, 0.2, 0.7, -2.0, kMin);
    CHECK(VIEW_IS(back, view.cx, view.cy, view.size));
  }
  /* Fractional notches from a touchpad add up to whole ones. */
  {
    PlayerViewRect smooth = full;
    for (int i = 0; i < 40; ++i)
      smooth = wheel(smooth, 0.5, 0.5, 0.025, kMin);
    CHECK(smooth.active == 1 && fabs(smooth.size - 0.8) < 1e-9);
  }

  /* The larger side of a non-square region decides the zoom. */
  view = region(full, 0.5, 0.5, 0.2, 0.6, kMin);
  CHECK(VIEW_IS(view, 0.5, 0.5, 0.6));

  /* A view that would leave the frame is pushed back inside, not shrunk. */
  view = region(full, 0.95, 0.05, 0.4, 0.4, kMin);
  CHECK(VIEW_IS(view, 0.8, 0.2, 0.4));
  view = wheel(full, 1.0, 1.0, 3.0, kMin);
  CHECK(view.active == 1 && NEAR(view.cx + view.size / 2.0, 1.0) &&
        NEAR(view.cy + view.size / 2.0, 1.0));

  /* Zoom-in stops at the caller's limit and never below the absolute one. */
  view = wheel(full, 0.5, 0.5, 100.0, 0.25);
  CHECK(VIEW_IS(view, 0.5, 0.5, 0.25));
  view = region(full, 0.5, 0.5, 0.001, 0.001, 0.0);
  CHECK(VIEW_IS(view, 0.5, 0.5, ABSOLUTE_MIN_SIZE));
  view = wheel(full, 0.5, 0.5, 100.0, NAN);
  CHECK(VIEW_IS(view, 0.5, 0.5, ABSOLUTE_MIN_SIZE));

  /* A region as large as the picture, or zooming out of the whole frame,
   * is not a zoom. */
  CHECK(region(full, 0.5, 0.5, 1.0, 0.3, kMin).active == 0);
  CHECK(wheel(full, 0.5, 0.5, -3.0, kMin).active == 0);

  /* Invalid gestures leave the view untouched. */
  view = region(full, 0.5, 0.5, 0.5, 0.5, kMin);
  CHECK(VIEW_IS(region(view, NAN, 0.5, 0.5, 0.5, kMin), 0.5, 0.5, 0.5));
  CHECK(VIEW_IS(region(view, 0.5, 0.5, 0.0, 0.5, kMin), 0.5, 0.5, 0.5));
  CHECK(VIEW_IS(region(view, 0.5, 0.5, 0.5, -1.0, kMin), 0.5, 0.5, 0.5));
  CHECK(VIEW_IS(wheel(view, 0.5, 0.5, 0.0, kMin), 0.5, 0.5, 0.5));
  CHECK(VIEW_IS(wheel(view, 0.5, INFINITY, 1.0, kMin), 0.5, 0.5, 0.5));

  /* Pixel rectangles are even-aligned, at least 2x2 and inside the frame. */
  {
    PlayerViewRect odd;
    odd.active = 1;
    odd.cx = 0.9;
    odd.cy = 0.9;
    odd.size = 0.333;
    const Pixels p = pixels(odd, 1281, 721);
    CHECK(p.x % 2 == 0 && p.y % 2 == 0 && p.width % 2 == 0 && p.height % 2 == 0);
    CHECK(p.width >= 2 && p.height >= 2);
    CHECK(p.x >= 0 && p.y >= 0 && p.x + p.width <= 1281 && p.y + p.height <= 721);

    odd.size = 0.001;
    const Pixels tiny = pixels(odd, 640, 360);
    CHECK(tiny.width == 2 && tiny.height == 2);
    CHECK(tiny.x + tiny.width <= 640 && tiny.y + tiny.height <= 360);

    /* A malformed active view is treated as the whole frame. */
    odd.size = NAN;
    CHECK(PIXELS_ARE(pixels(odd, 640, 360), 0, 0, 640, 360));
    CHECK(PIXELS_ARE(pixels(view, 2, 2), 0, 0, 2, 2));
  }

  /* A zero-initialised view, and NULL, are the whole frame. */
  {
    PlayerViewRect zero = {0};
    CHECK(equal(zero, full));
    CHECK(player_view_equal(NULL, &zero) && player_view_equal(&zero, NULL));
    CHECK(PIXELS_ARE(pixels(zero, 640, 360), 0, 0, 640, 360));
    int w = 0, h = 0;
    player_view_source_rect(NULL, 640, 360, NULL, NULL, &w, &h);
    CHECK(w == 640 && h == 360);
    zero = region(zero, 0.5, 0.5, 0.5, 0.5, kMin);
    CHECK(VIEW_IS(zero, 0.5, 0.5, 0.5));
    /* NULL targets are ignored rather than dereferenced. */
    player_view_reset(NULL);
    player_view_zoom_region(NULL, 0.5, 0.5, 0.5, 0.5, kMin);
    player_view_zoom_wheel(NULL, 0.5, 0.5, 1.0, kMin);
  }

  /* player_view_set is absolute: same values, same view, whatever was there. */
  {
    PlayerViewRect a = region(full, 0.2, 0.2, 0.3, 0.3, kMin);
    PlayerViewRect b = full;
    player_view_set(&a, 1, 0.625, 0.375, 0.25);
    player_view_set(&b, 1, 0.625, 0.375, 0.25);
    CHECK(VIEW_IS(a, 0.625, 0.375, 0.25));
    CHECK(equal(a, b));
    /* A view produced by the zoom functions survives the round trip exactly. */
    const PlayerViewRect sent = wheel(region(full, 0.5, 0.5, 0.5, 0.5, kMin), 0.75, 0.25, 1.0, kMin);
    PlayerViewRect received = full;
    player_view_set(&received, sent.active, sent.cx, sent.cy, sent.size);
    CHECK(received.cx == sent.cx && received.cy == sent.cy && received.size == sent.size);
    /* No caller-specific zoom limit: only the absolute floor applies. */
    player_view_set(&a, 1, 0.5, 0.5, 0.05);
    CHECK(VIEW_IS(a, 0.5, 0.5, 0.05));
    player_view_set(&a, 1, 0.5, 0.5, 0.0001);
    CHECK(VIEW_IS(a, 0.5, 0.5, ABSOLUTE_MIN_SIZE));
    /* The centre is moved so the view stays inside the frame. */
    player_view_set(&a, 1, 0.95, 0.02, 0.4);
    CHECK(VIEW_IS(a, 0.8, 0.2, 0.4));
    /* Inactive, whole-frame or malformed values all mean the whole frame. */
    player_view_set(&a, 0, 0.3, 0.3, 0.2);
    CHECK(a.active == 0);
    player_view_set(&a, 1, 0.5, 0.5, 1.0);
    CHECK(a.active == 0);
    a = region(full, 0.5, 0.5, 0.5, 0.5, kMin);
    player_view_set(&a, 1, NAN, 0.5, 0.2);
    CHECK(a.active == 0);
    a = region(full, 0.5, 0.5, 0.5, 0.5, kMin);
    player_view_set(&a, 1, 0.5, 0.5, -1.0);
    CHECK(a.active == 0);
    player_view_set(NULL, 1, 0.5, 0.5, 0.5);
  }

  CHECK(equal(full, identity()));
  CHECK(!equal(full, view));
  {
    /* Inactive views are equal whatever their stale coordinates say. */
    PlayerViewRect stale = view;
    stale.active = 0;
    CHECK(equal(stale, full));
  }

  TEST_MAIN_END();
}
