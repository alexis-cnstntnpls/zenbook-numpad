/* Logic tests: plays touch sequences and compares what the numpad emits. */
#include "numpad.h"

#include <linux/input.h>
#include <stdio.h>
#include <string.h>

#define W 3987
#define H 1972

static char out[4096];
static int failures;
static int64_t now;
static struct numpad np;

#define LOG(...) snprintf(out + strlen(out), sizeof(out) - strlen(out), __VA_ARGS__)
static void key(void *c, int code, bool d) { (void)c; LOG("%c%d ", d ? '+' : '-', code); }
static void touch(void *c, int s, bool d, int x, int y) { (void)c; if (d) LOG("T%d:%d,%d ", s, x, y); else LOG("T%d:up ", s); }
static void button(void *c, bool d) { (void)c; LOG("%cB ", d ? '+' : '-'); }
static void sync_pad(void *c) { (void)c; LOG("| "); }
static void light(void *c, bool on, int l) { (void)c; if (on) LOG("L%d ", l); else LOG("Loff "); }
static void numlock(void *c, bool a) { (void)c; (void)a; }
static bool grab(void *c, bool on) { (void)c; LOG("G%d ", on); return true; }
static const struct np_ops ops = { key, touch, button, sync_pad, light, numlock, grab };

static void ev(int type, int code, int v) { np_event(&np, type, code, v, now); }
static void syn(void) { ev(EV_SYN, SYN_REPORT, 0); }
static void at(int slot, int x, int y)
{
	ev(EV_ABS, ABS_MT_SLOT, slot);
	ev(EV_ABS, ABS_MT_POSITION_X, x);
	ev(EV_ABS, ABS_MT_POSITION_Y, y);
}
static void down(int slot, int x, int y)
{
	static int id;
	ev(EV_ABS, ABS_MT_SLOT, slot);
	ev(EV_ABS, ABS_MT_TRACKING_ID, ++id);
	at(slot, x, y);
	syn();
}
static void drag(int slot, int x, int y) { at(slot, x, y); syn(); }
static void up(int slot)
{
	ev(EV_ABS, ABS_MT_SLOT, slot);
	ev(EV_ABS, ABS_MT_TRACKING_ID, -1);
	syn();
}
static void wait_ms(int ms) { now += ms; np_tick(&np, now); }
static void tap(int x, int y) { down(0, x, y); wait_ms(60); up(0); wait_ms(60); }

static void expect(const char *name, const char *want)
{
	bool ok = !strcmp(out, want);

	printf("%s %s\n", ok ? "ok  " : "FAIL", name);
	if (!ok) {
		printf("     want: %s\n     got:  %s\n", want, out);
		failures++;
	}
	out[0] = 0;
}

static void start(bool active)
{
	struct np_config cfg = { KEY_APOSTROPHE, true, KEY_KPDOT, 700, 400, 0 };

	np_init(&np, &cfg, &ops, NULL, W, H);
	now = 1000;
	if (active)
		np_set_active(&np, true);
	out[0] = 0;
}

/* Centre of a cell */
static int cx(int col) { return 199 + (W - 398) * (2 * col + 1) / 10; }
static int cy(int row) { return 197 + (H - 275) * (2 * row + 1) / 8; }

int main(void)
{
	start(false);
	tap(cx(1), cy(1)); tap(W - 50, 50);
	expect("off: taps do nothing", "");
	down(0, W - 50, 50); wait_ms(699);
	expect("off: press too short", "");
	wait_ms(1);
	expect("long press lights up, grab waits for the lift", "L0 ");
	down(1, cx(0), cy(0)); up(1); up(0);
	expect("grab once every finger is lifted, nothing typed", "G1 ");
	tap(cx(0), cy(0));
	expect("then 7 works", "+71 -71 ");
	down(0, W - 50, 50); wait_ms(700); up(0);
	expect("long press turns off", "Loff G0 ");

	start(false);
	down(0, W - 50, 50); wait_ms(300); drag(0, W - 400, 50); wait_ms(900); up(0);
	expect("off: sliding from the icon does not toggle", "");
	down(0, cx(1), cy(1)); down(1, W - 50, 50); wait_ms(900); up(0); up(1);
	expect("off: second finger on the icon does not toggle", "");

	start(true);
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 5; c++)
			tap(cx(c), cy(r));
	expect("whole key grid",
	       "+71 -71 +72 -72 +73 -73 +98 -98 +14 -14 "
	       "+75 -75 +76 -76 +77 -77 +55 -55 +14 -14 "
	       "+79 -79 +80 -80 +81 -81 +74 -74 +42 +40 -40 -42 "
	       "+82 -82 +83 -83 +96 -96 +78 -78 +117 -117 ");
	tap(5, 1000);
	expect("margin types nothing", "");
	down(0, cx(0), cy(0)); down(1, cx(1), cy(0)); up(0); up(1);
	expect("overlapping fast typing", "+71 -71 +72 -72 ");
	down(0, cx(4), cy(0)); wait_ms(400);
	expect("held key goes down", "+14 ");
	wait_ms(900); up(0);
	expect("and up on lift", "-14 ");
	down(0, cx(2), cy(2)); drag(0, cx(2) + 100, cy(2)); drag(0, cx(2) + 110, cy(2) - 5); up(0);
	expect("a slide is forwarded from its start, types nothing",
	       "T0:1993,1257 | T0:2093,1257 | T0:2103,1252 | T0:up | ");
	down(0, 1500, 900); down(1, 2300, 900); at(0, 1500, 1000); at(1, 2300, 1000); syn(); up(0); up(1);
	expect("two-finger scroll is forwarded",
	       "T0:1500,900 | T0:1500,1000 T1:2300,900 | T1:2300,1000 | T1:2300,1000 T0:up | T1:up | ");
	down(0, cx(2), cy(2)); ev(EV_KEY, BTN_LEFT, 1); syn(); wait_ms(600);
	ev(EV_KEY, BTN_LEFT, 0); syn(); up(0);
	expect("physical click is a click, not a key", "T0:1993,1257 | T0:1993,1257 +B | T0:1993,1257 -B | T0:up | ");
	down(0, 1500, 900); down(1, 2300, 900); ev(EV_KEY, BTN_LEFT, 1); syn();
	ev(EV_KEY, BTN_LEFT, 0); syn(); up(0); up(1);
	expect("two-finger click shows both fingers before the button",
	       "T0:1500,900 | T0:1500,900 T1:2300,900 | T1:2300,900 +B | "
	       "T0:1500,900 T1:2300,900 -B | T1:2300,900 T0:up | T1:up | ");
	down(0, 1500, 900); drag(0, 1700, 900); out[0] = 0;
	np_set_active(&np, false); up(0);
	expect("stopping lifts forwarded fingers", "T0:up | Loff G0 ");
	np_set_active(&np, true); out[0] = 0;
	tap(50, 50); tap(50, 50); tap(50, 50); tap(50, 50);
	expect("top-left icon cycles brightness", "L1 L2 L3 L0 ");
	down(0, 50, 50); wait_ms(119);
	expect("brightness press not yet elapsed", "");
	wait_ms(1);
	expect("brightness changes without waiting for the lift", "L1 ");
	wait_ms(900); up(0);
	expect("and only once per press", "");
	down(0, 50, 50); drag(0, 700, 300); up(0);
	expect("swipe from top-left opens the calculator", "+140 -140 ");
	down(0, cx(0), cy(0)); ev(EV_ABS, ABS_MT_TOOL_TYPE, MT_TOOL_PALM); syn(); up(0);
	expect("palm ignored", "");
	down(0, cx(0), cy(0)); wait_ms(500); out[0] = 0;
	bool none[NP_MAX_SLOTS] = { false };
	np_resync(&np, none, 0, false);
	expect("lost events release the held key", "-71 ");
	down(0, cx(0), cy(0)); wait_ms(500); out[0] = 0;
	np_set_active(&np, false); up(0);
	expect("stopping releases the key, then the grab", "-71 Loff G0 ");

	printf("%d failure(s)\n", failures);
	return failures != 0;
}
