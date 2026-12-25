/* Numpad logic: turns touchpad events into keys. Does no I/O of its own. */
#ifndef NUMPAD_H
#define NUMPAD_H

#include <stdbool.h>
#include <stdint.h>

#define NP_MAX_SLOTS 10
#define NP_LEVELS 4

struct np_config {
	int percent_key;      /* evdev code of the key carrying '%' */
	bool percent_shift;   /* whether '%' needs Shift */
	int decimal_key;
	int toggle_ms;        /* long press on the NumLock icon */
	int hold_ms;          /* after this, a key is held down (auto-repeat) */
	int level;            /* initial brightness, 0..NP_LEVELS-1 */
};

/* Everything the logic asks of the outside world. */
struct np_ops {
	void (*key)(void *ctx, int code, bool down);
	/* The touchpad shown to the desktop while the real one is grabbed. */
	void (*pad_touch)(void *ctx, int slot, bool down, int x, int y);
	void (*pad_button)(void *ctx, bool down);
	void (*pad_sync)(void *ctx);
	void (*light)(void *ctx, bool on, int level);
	void (*numlock)(void *ctx, bool active);
	bool (*grab)(void *ctx, bool on);
};

enum np_touch_state {
	NP_NONE,      /* no finger */
	NP_DEAD,      /* finger ignored until lifted */
	NP_PENDING,   /* may become a tap, a held key or a movement */
	NP_HELD,      /* key currently down */
	NP_FORWARDED, /* handed over to the desktop's touchpad */
	NP_TOGGLE,    /* on the NumLock icon, waiting for the long press */
	NP_ICON,      /* on the top-left icon */
};

struct np_touch {
	enum np_touch_state state;
	bool down, began, ended, palm;
	bool dimmed;  /* this touch already changed the brightness */
	int x, y, x0, y0;
	int key;
	int64_t t0;
};

struct numpad {
	struct np_config cfg;
	const struct np_ops *ops;
	void *ctx;
	int max_x, max_y;
	struct np_touch touch[NP_MAX_SLOTS];
	int slot;
	bool active;          /* numpad lit */
	bool grabbed;         /* touchpad hidden from the desktop */
	bool btn, btn_event;  /* physical click */
	bool btn_forwarded;
	bool pad_dirty;       /* pad_sync() is due */
	int level;
};

void np_init(struct numpad *np, const struct np_config *cfg,
	     const struct np_ops *ops, void *ctx, int max_x, int max_y);
void np_event(struct numpad *np, int type, int code, int value, int64_t now);
/* Fire elapsed long presses. */
void np_tick(struct numpad *np, int64_t now);
/* Milliseconds until np_tick() is needed, or -1. */
int np_timeout(const struct numpad *np, int64_t now);
void np_set_active(struct numpad *np, bool active);
/* Resynchronise after lost events: down[i] says whether slot i is touched. */
void np_resync(struct numpad *np, const bool *down, int slot, bool btn);

#endif
