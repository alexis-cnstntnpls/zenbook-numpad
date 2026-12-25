#include "numpad.h"

#include <linux/input.h>
#include <string.h>

#define COLS 5
#define ROWS 4
#define ICON_MS 120  /* press on the top-left icon; a swipe has moved by then */

/* Pseudo-codes resolved through the configuration. */
#define K_NONE    0
#define K_PERCENT -1
#define K_DECIMAL -2

static const int keymap[ROWS][COLS] = {
	{ KEY_KP7, KEY_KP8,   KEY_KP9,     KEY_KPSLASH,    KEY_BACKSPACE },
	{ KEY_KP4, KEY_KP5,   KEY_KP6,     KEY_KPASTERISK, KEY_BACKSPACE },
	{ KEY_KP1, KEY_KP2,   KEY_KP3,     KEY_KPMINUS,    K_PERCENT },
	{ KEY_KP0, K_DECIMAL, KEY_KPENTER, KEY_KPPLUS,     KEY_KPEQUAL },
};

/* Geometry, in thousandths of the touchpad's width or height. */
enum {
	MARGIN_X = 50, MARGIN_TOP = 100, MARGIN_BOTTOM = 40,
	ICON_W = 70, ICON_H = 140,
	MOVE_DIST = 18,    /* of the width: about 2 mm */
	SWIPE_DIST = 120,  /* of the width: about 15 mm */
};

static int per_mille(int size, int v) { return (int)((int64_t)size * v / 1000); }

static int key_at(const struct numpad *np, int x, int y)
{
	int left = per_mille(np->max_x, MARGIN_X);
	int top = per_mille(np->max_y, MARGIN_TOP);
	int w = np->max_x - 2 * left;
	int h = np->max_y - top - per_mille(np->max_y, MARGIN_BOTTOM);

	x -= left;
	y -= top;
	if (x < 0 || y < 0 || x >= w || y >= h)
		return K_NONE;
	return keymap[y * ROWS / h][x * COLS / w];
}

static bool on_icon(const struct numpad *np, const struct np_touch *t, bool right)
{
	int w = per_mille(np->max_x, ICON_W);

	return t->y < per_mille(np->max_y, ICON_H) &&
	       (right ? t->x > np->max_x - w : t->x < w);
}

static bool moved(const struct numpad *np, const struct np_touch *t, int dist)
{
	int64_t dx = t->x - t->x0, dy = t->y - t->y0;
	int64_t d = per_mille(np->max_x, dist);

	return dx * dx + dy * dy > d * d;
}

static int fingers(const struct numpad *np)
{
	int n = 0;

	for (int i = 0; i < NP_MAX_SLOTS; i++)
		n += np->touch[i].down;
	return n;
}

static void send_key(struct numpad *np, int key, bool down)
{
	if (key == K_NONE)
		return;
	if (key == K_DECIMAL)
		key = np->cfg.decimal_key;
	if (key != K_PERCENT) {
		np->ops->key(np->ctx, key, down);
		return;
	}
	if (down && np->cfg.percent_shift)
		np->ops->key(np->ctx, KEY_LEFTSHIFT, true);
	np->ops->key(np->ctx, np->cfg.percent_key, down);
	if (!down && np->cfg.percent_shift)
		np->ops->key(np->ctx, KEY_LEFTSHIFT, false);
}

static void tap(struct numpad *np, int key)
{
	send_key(np, key, true);
	send_key(np, key, false);
}

static void pad_touch(struct numpad *np, struct np_touch *t, bool down, int x, int y)
{
	np->ops->pad_touch(np->ctx, (int)(t - np->touch), down, x, y);
	np->pad_dirty = true;
}

static void pad_button(struct numpad *np, bool down)
{
	np->ops->pad_button(np->ctx, down);
	np->btn_forwarded = down;
	np->pad_dirty = true;
}

static void pad_sync(struct numpad *np)
{
	if (np->pad_dirty)
		np->ops->pad_sync(np->ctx);
	np->pad_dirty = false;
}

/* Undo what a finger has in progress, whatever becomes of it next. */
static void release(struct numpad *np, struct np_touch *t)
{
	if (t->state == NP_HELD)
		send_key(np, t->key, false);
	else if (t->state == NP_FORWARDED)
		pad_touch(np, t, false, 0, 0);
}

/* Drop whatever the fingers were doing and release anything still pressed. */
static void cancel_all(struct numpad *np)
{
	for (int i = 0; i < NP_MAX_SLOTS; i++) {
		struct np_touch *t = &np->touch[i];

		release(np, t);
		t->state = t->down ? NP_DEAD : NP_NONE;
	}
	if (np->btn_forwarded)
		pad_button(np, false);
	pad_sync(np);
}

/*
 * Grab or release the touchpad only while nothing touches it. Otherwise the
 * desktop would see a finger that never lifts, or one that appears midway.
 */
static void sync_grab(struct numpad *np)
{
	if (np->grabbed != np->active && !fingers(np) && !np->btn &&
	    np->ops->grab(np->ctx, np->active))
		np->grabbed = np->active;
}

void np_set_active(struct numpad *np, bool active)
{
	if (np->active == active)
		return;
	cancel_all(np);
	np->active = active;
	np->ops->light(np->ctx, active, np->level);
	np->ops->numlock(np->ctx, active);
	sync_grab(np);
}

static void next_level(struct numpad *np)
{
	np->level = (np->level + 1) % NP_LEVELS;
	np->ops->light(np->ctx, true, np->level);
}

static void begin(struct numpad *np, struct np_touch *t, int64_t now)
{
	t->x0 = t->x;
	t->y0 = t->y;
	t->t0 = now;
	t->dimmed = false;
	t->state = NP_DEAD;

	if (t->palm || np->active != np->grabbed)
		return;
	if (on_icon(np, t, true)) {
		if (fingers(np) == 1)
			t->state = NP_TOGGLE;
	} else if (np->active) {
		if (on_icon(np, t, false)) {
			t->state = NP_ICON;
		} else {
			t->state = NP_PENDING;
			t->key = key_at(np, t->x, t->y);
		}
	}
}

/*
 * Hand a finger over to the desktop. It lands where it really did, then moves
 * to where it is now, so the desktop sees a slide and not a tap.
 */
static void forward(struct numpad *np, struct np_touch *t)
{
	if (!np->grabbed) {
		t->state = NP_DEAD;
		return;
	}
	pad_touch(np, t, true, t->x0, t->y0);
	pad_sync(np);
	pad_touch(np, t, true, t->x, t->y);
	t->state = NP_FORWARDED;
}

static void update(struct numpad *np, struct np_touch *t)
{
	if (t->palm && t->state != NP_DEAD) {
		release(np, t);
		t->state = NP_DEAD;
	}

	switch (t->state) {
	case NP_TOGGLE:
		if (fingers(np) > 1)
			t->state = NP_DEAD;
		else if (moved(np, t, MOVE_DIST))
			forward(np, t);
		break;
	case NP_PENDING:
		if (moved(np, t, MOVE_DIST))
			forward(np, t);
		break;
	case NP_ICON:
		if (moved(np, t, SWIPE_DIST)) {
			tap(np, KEY_CALC);
			t->state = NP_DEAD;
		}
		break;
	case NP_FORWARDED:
		pad_touch(np, t, true, t->x, t->y);
		break;
	default:
		break;
	}
}

static void end(struct numpad *np, struct np_touch *t)
{
	if (t->state == NP_PENDING)
		tap(np, t->key);
	else if (t->state == NP_ICON && !t->dimmed && !moved(np, t, MOVE_DIST))
		next_level(np);
	else
		release(np, t);
	t->state = NP_NONE;
}

static void click(struct numpad *np)
{
	if (np->btn && np->grabbed && np->active) {
		/* A physical click is never a tap on a key. */
		for (int i = 0; i < NP_MAX_SLOTS; i++) {
			struct np_touch *t = &np->touch[i];

			if (t->state == NP_PENDING || t->state == NP_TOGGLE ||
			    t->state == NP_ICON)
				forward(np, t);
		}
		pad_button(np, true);
	} else if (!np->btn && np->btn_forwarded) {
		pad_button(np, false);
	}
}

static void frame(struct numpad *np, int64_t now)
{
	/* Long presses that elapsed before this frame come first. */
	np_tick(np, now);

	for (int i = 0; i < NP_MAX_SLOTS; i++) {
		struct np_touch *t = &np->touch[i];

		if (t->began)
			begin(np, t, now);
		else if (t->down)
			update(np, t);
	}
	if (np->btn_event)
		click(np);
	for (int i = 0; i < NP_MAX_SLOTS; i++) {
		struct np_touch *t = &np->touch[i];

		if (t->ended)
			end(np, t);
		t->began = t->ended = false;
	}
	np->btn_event = false;
	pad_sync(np);
	sync_grab(np);
}

void np_event(struct numpad *np, int type, int code, int value, int64_t now)
{
	struct np_touch *t = NULL;

	if (np->slot >= 0 && np->slot < NP_MAX_SLOTS)
		t = &np->touch[np->slot];

	if (type == EV_SYN && code == SYN_REPORT) {
		frame(np, now);
	} else if (type == EV_KEY && code == BTN_LEFT) {
		np->btn = value;
		np->btn_event = true;
	} else if (type == EV_ABS && code == ABS_MT_SLOT) {
		np->slot = value;
	} else if (type == EV_ABS && t) {
		switch (code) {
		case ABS_MT_TRACKING_ID:
			if (value >= 0) {
				t->down = t->began = true;
				t->ended = false;
				t->palm = false;
			} else {
				/* A finger that came and went in one frame is noise. */
				t->ended = t->down && !t->began;
				t->down = t->began = false;
			}
			break;
		case ABS_MT_POSITION_X: t->x = value; break;
		case ABS_MT_POSITION_Y: t->y = value; break;
		case ABS_MT_TOOL_TYPE:  t->palm = value == MT_TOOL_PALM; break;
		}
	}
}

/* When this touch's long press fires, or -1. */
static int64_t deadline(const struct numpad *np, const struct np_touch *t)
{
	if (t->state == NP_TOGGLE)
		return t->t0 + np->cfg.toggle_ms;
	if (t->state == NP_ICON && !t->dimmed && !moved(np, t, MOVE_DIST))
		return t->t0 + ICON_MS;
	if (t->state == NP_PENDING && t->key != K_NONE)
		return t->t0 + np->cfg.hold_ms;
	return -1;
}

void np_tick(struct numpad *np, int64_t now)
{
	for (int i = 0; i < NP_MAX_SLOTS; i++) {
		struct np_touch *t = &np->touch[i];
		int64_t when = deadline(np, t);

		if (when < 0 || now < when)
			continue;
		if (t->state == NP_TOGGLE) {
			np_set_active(np, !np->active);
			return;
		}
		if (t->state == NP_ICON) {
			t->dimmed = true;
			next_level(np);
			continue;
		}
		t->state = NP_HELD;
		send_key(np, t->key, true);
	}
}

int np_timeout(const struct numpad *np, int64_t now)
{
	int64_t best = -1;

	for (int i = 0; i < NP_MAX_SLOTS; i++) {
		int64_t when = deadline(np, &np->touch[i]);

		if (when >= 0 && (best < 0 || when < best))
			best = when;
	}
	if (best < 0)
		return -1;
	return best > now ? (int)(best - now) : 0;
}

void np_resync(struct numpad *np, const bool *down, int slot, bool btn)
{
	for (int i = 0; i < NP_MAX_SLOTS; i++) {
		np->touch[i].down = down[i];
		np->touch[i].began = np->touch[i].ended = false;
	}
	np->slot = slot;
	np->btn = btn;
	np->btn_event = false;
	cancel_all(np);
	sync_grab(np);
}

void np_init(struct numpad *np, const struct np_config *cfg,
	     const struct np_ops *ops, void *ctx, int max_x, int max_y)
{
	memset(np, 0, sizeof(*np));
	np->cfg = *cfg;
	np->ops = ops;
	np->ctx = ctx;
	np->max_x = max_x;
	np->max_y = max_y;
	np->level = cfg->level;
}
