/*
 * zenbook-numpad: driver for the NumberPad built into the touchpad of the
 * Asus ZenBook UX325 (and siblings sharing the 04F3:3134 touchpad).
 *
 * Touches are read from evdev, keys are sent through uinput. The backlight is
 * driven by HID feature report 0x0D, which the touchpad declares in its own
 * report descriptor, so the kernel keeps sole control of the I2C bus.
 */
#include "numpad.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <glob.h>
#include <limits.h>
#include <linux/hidraw.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/signalfd.h>
#include <time.h>
#include <unistd.h>

#ifndef SYSCONFDIR
#define SYSCONFDIR "/etc"
#endif
#define DEFAULT_CONFIG SYSCONFDIR "/zenbook-numpad.conf"
#define EXIT_NO_DEVICE 2
#define FIND_ATTEMPTS 30

#define LONG_BITS (8 * sizeof(long))
#define TEST_BIT(a, n) (((a)[(n) / LONG_BITS] >> ((n) % LONG_BITS)) & 1)

struct driver {
	int touch_fd, hid_fd, kbd_fd, pad_fd;
	struct { bool down; int x, y; } pad[NP_MAX_SLOTS];
	int pad_id;
	bool numlock_changed;
	bool dry_run;
};

static bool verbose;

static void debug(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void debug(const char *fmt, ...)
{
	va_list ap;

	if (!verbose)
		return;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

static int64_t clock_ms(clockid_t id)
{
	struct timespec ts;

	clock_gettime(id, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- Finding the touchpad ------------------------------------------------ */

static bool read_line(const char *path, char *buf, size_t len)
{
	FILE *f = fopen(path, "re");
	bool ok = f && fgets(buf, (int)len, f);

	if (f)
		fclose(f);
	if (ok)
		buf[strcspn(buf, "\n")] = 0;
	return ok;
}

/* Does the report descriptor declare feature report 0x0D (usage 0xC4)? */
static bool has_light_report(const char *hid_dir)
{
	static const unsigned char want[] = { 0x85, 0x0d, 0x09, 0xc4 };
	unsigned char desc[HID_MAX_DESCRIPTOR_SIZE];
	char path[PATH_MAX];

	snprintf(path, sizeof(path), "%.4000s/report_descriptor", hid_dir);
	FILE *f = fopen(path, "re");
	if (!f)
		return false;
	size_t n = fread(desc, 1, sizeof(desc), f);
	fclose(f);
	return memmem(desc, n, want, sizeof(want)) != NULL;
}

static bool find_touchpad(char *event, char *hidraw, size_t len)
{
	bool found = false;
	glob_t g;

	if (glob("/sys/class/input/event*", 0, NULL, &g))
		return false;
	for (size_t i = 0; i < g.gl_pathc && !found; i++) {
		char path[PATH_MAX], hid_dir[PATH_MAX], name[128], vendor[16];
		glob_t h;

		snprintf(path, sizeof(path), "%s/device/id/vendor", g.gl_pathv[i]);
		if (!read_line(path, vendor, sizeof(vendor)) || strcmp(vendor, "04f3"))
			continue;
		snprintf(path, sizeof(path), "%s/device/name", g.gl_pathv[i]);
		if (!read_line(path, name, sizeof(name)) || !strstr(name, "Touchpad"))
			continue;
		snprintf(hid_dir, sizeof(hid_dir), "%s/device/device", g.gl_pathv[i]);
		if (!has_light_report(hid_dir))
			continue;
		snprintf(path, sizeof(path), "%.4000s/hidraw/hidraw*", hid_dir);
		if (glob(path, 0, NULL, &h))
			continue;
		snprintf(event, len, "/dev/input/%s", strrchr(g.gl_pathv[i], '/') + 1);
		snprintf(hidraw, len, "/dev/%s", strrchr(h.gl_pathv[0], '/') + 1);
		globfree(&h);
		fprintf(stderr, "Touchpad: %s (%s, %s)\n", name, event, hidraw);
		found = true;
	}
	globfree(&g);
	return found;
}

/* ---- Backlight ------------------------------------------------------------ */

static bool light_command(struct driver *d, unsigned char value)
{
	unsigned char report[] = { 0x0d, 0x14, 0x03, value, 0xad };

	debug("light: 0x%02x", value);
	if (d->dry_run)
		return true;
	if (ioctl(d->hid_fd, HIDIOCSFEATURE(sizeof(report)), report) < 0) {
		perror("Backlight command failed");
		return false;
	}
	return true;
}

static bool light(struct driver *d, bool on, int level)
{
	static const unsigned char levels[NP_LEVELS] = { 0x41, 0x43, 0x45, 0x48 };

	if (!on)
		return light_command(d, 0x00);
	return light_command(d, 0x01) && light_command(d, levels[level]);
}

/* ---- Virtual devices ------------------------------------------------------- */

static void emit(int fd, int type, int code, int value)
{
	struct input_event ev = { .type = type, .code = code, .value = value };

	if (write(fd, &ev, sizeof(ev)) != sizeof(ev))
		perror("uinput write");
}

static int uinput_open(void)
{
	int fd = open("/dev/uinput", O_RDWR | O_NONBLOCK | O_CLOEXEC);

	if (fd < 0)
		perror("/dev/uinput");
	return fd;
}

static int uinput_create(int fd, const char *name, struct input_id id)
{
	struct uinput_setup setup = { .id = id };

	snprintf(setup.name, sizeof(setup.name), "%s", name);
	if (ioctl(fd, UI_DEV_SETUP, &setup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
		perror("uinput device creation");
		close(fd);
		return -1;
	}
	return fd;
}

static int create_keyboard(const struct np_config *cfg)
{
	const int keys[] = {
		KEY_KP0, KEY_KP1, KEY_KP2, KEY_KP3, KEY_KP4, KEY_KP5, KEY_KP6,
		KEY_KP7, KEY_KP8, KEY_KP9, KEY_KPSLASH, KEY_KPASTERISK,
		KEY_KPMINUS, KEY_KPPLUS, KEY_KPENTER, KEY_KPEQUAL, KEY_KPDOT,
		KEY_BACKSPACE, KEY_LEFTSHIFT, KEY_NUMLOCK, KEY_CALC,
		cfg->percent_key, cfg->decimal_key,
	};
	int fd = uinput_open();

	if (fd < 0)
		return -1;
	ioctl(fd, UI_SET_EVBIT, EV_KEY);
	for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); i++)
		ioctl(fd, UI_SET_KEYBIT, keys[i]);
	/* With a NumLock LED, the desktop reports the NumLock state to us. */
	ioctl(fd, UI_SET_EVBIT, EV_LED);
	ioctl(fd, UI_SET_LEDBIT, LED_NUML);
	return uinput_create(fd, "ZenBook NumberPad",
			     (struct input_id){ .bustype = BUS_VIRTUAL, .vendor = 0x04f3 });
}

static const int finger_tools[] = {
	BTN_TOOL_FINGER, BTN_TOOL_DOUBLETAP, BTN_TOOL_TRIPLETAP,
	BTN_TOOL_QUADTAP, BTN_TOOL_QUINTTAP,
};
#define TOOLS (int)(sizeof(finger_tools) / sizeof(*finger_tools))

/*
 * A copy of the real touchpad: same identity, size and resolution, so the
 * desktop applies the same speed, scrolling and settings to it.
 */
static int create_pad(int touch_fd)
{
	static const int axes[] = {
		ABS_X, ABS_Y, ABS_MT_SLOT, ABS_MT_POSITION_X, ABS_MT_POSITION_Y,
		ABS_MT_TRACKING_ID,
	};
	unsigned long props[INPUT_PROP_MAX / LONG_BITS + 1] = { 0 };
	struct input_id id;
	int fd;

	if (ioctl(touch_fd, EVIOCGID, &id) < 0 ||
	    ioctl(touch_fd, EVIOCGPROP(sizeof(props)), props) < 0) {
		perror("Touchpad identity");
		return -1;
	}
	fd = uinput_open();
	if (fd < 0)
		return -1;
	for (int i = 0; i <= INPUT_PROP_MAX; i++)
		if (TEST_BIT(props, i))
			ioctl(fd, UI_SET_PROPBIT, i);
	ioctl(fd, UI_SET_EVBIT, EV_KEY);
	ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
	ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH);
	for (int i = 0; i < TOOLS; i++)
		ioctl(fd, UI_SET_KEYBIT, finger_tools[i]);
	ioctl(fd, UI_SET_EVBIT, EV_ABS);
	for (size_t i = 0; i < sizeof(axes) / sizeof(*axes); i++) {
		struct uinput_abs_setup abs = { .code = axes[i] };

		if (ioctl(touch_fd, EVIOCGABS(axes[i]), &abs.absinfo) < 0 ||
		    ioctl(fd, UI_ABS_SETUP, &abs) < 0) {
			perror("Touchpad axis");
			close(fd);
			return -1;
		}
	}
	return uinput_create(fd, "ZenBook NumberPad Touchpad", id);
}

/* Keypad digits need NumLock; ask any keyboard LED whether it is on. */
static bool numlock_is_on(void)
{
	bool known = false, on = false;
	char value[16];
	glob_t g;

	if (glob("/sys/class/leds/input*::numlock/brightness", 0, NULL, &g))
		return true;
	for (size_t i = 0; i < g.gl_pathc; i++)
		if (read_line(g.gl_pathv[i], value, sizeof(value))) {
			known = true;
			on |= atoi(value) > 0;
		}
	globfree(&g);
	return on || !known;
}

/* ---- Callbacks from the logic ---------------------------------------------- */

static void on_key(void *ctx, int code, bool down)
{
	struct driver *d = ctx;

	debug("key %d %s", code, down ? "down" : "up");
	if (d->dry_run)
		return;
	emit(d->kbd_fd, EV_KEY, code, down);
	emit(d->kbd_fd, EV_SYN, SYN_REPORT, 0);
}

static void on_pad_touch(void *ctx, int slot, bool down, int x, int y)
{
	struct driver *d = ctx;
	bool changed = d->pad[slot].down != down;

	if (changed)
		debug("finger %d %s", slot, down ? "forwarded" : "lifted");
	d->pad[slot].down = down;
	d->pad[slot].x = x;
	d->pad[slot].y = y;
	if (d->dry_run)
		return;
	emit(d->pad_fd, EV_ABS, ABS_MT_SLOT, slot);
	if (changed) {
		d->pad_id = (d->pad_id + 1) & 0xffff;
		emit(d->pad_fd, EV_ABS, ABS_MT_TRACKING_ID, down ? d->pad_id : -1);
	}
	if (down) {
		emit(d->pad_fd, EV_ABS, ABS_MT_POSITION_X, x);
		emit(d->pad_fd, EV_ABS, ABS_MT_POSITION_Y, y);
	}
}

static void on_pad_button(void *ctx, bool down)
{
	struct driver *d = ctx;

	debug("click %s", down ? "down" : "up");
	if (!d->dry_run)
		emit(d->pad_fd, EV_KEY, BTN_LEFT, down);
}

static void on_pad_sync(void *ctx)
{
	struct driver *d = ctx;
	int count = 0, first = -1;

	if (d->dry_run)
		return;
	for (int i = 0; i < NP_MAX_SLOTS; i++)
		if (d->pad[i].down && count++ == 0)
			first = i;
	emit(d->pad_fd, EV_KEY, BTN_TOUCH, count > 0);
	for (int i = 0; i < TOOLS; i++)
		emit(d->pad_fd, EV_KEY, finger_tools[i], count == i + 1);
	if (first >= 0) {
		emit(d->pad_fd, EV_ABS, ABS_X, d->pad[first].x);
		emit(d->pad_fd, EV_ABS, ABS_Y, d->pad[first].y);
	}
	emit(d->pad_fd, EV_SYN, SYN_REPORT, 0);
}

static void on_light(void *ctx, bool on, int level)
{
	light(ctx, on, level);
}

static void on_numlock(void *ctx, bool active)
{
	struct driver *d = ctx;
	bool press = active ? !numlock_is_on() : d->numlock_changed && numlock_is_on();

	debug("numpad %s", active ? "on" : "off");
	if (press) {
		on_key(ctx, KEY_NUMLOCK, true);
		on_key(ctx, KEY_NUMLOCK, false);
	}
	d->numlock_changed = active && press;
}

static bool on_grab(void *ctx, bool on)
{
	struct driver *d = ctx;

	debug("grab %s", on ? "on" : "off");
	if (!d->dry_run && ioctl(d->touch_fd, EVIOCGRAB, on ? 1 : 0) < 0) {
		perror("EVIOCGRAB");
		return false;
	}
	return true;
}

static const struct np_ops ops = {
	.key = on_key,
	.pad_touch = on_pad_touch, .pad_button = on_pad_button, .pad_sync = on_pad_sync,
	.light = on_light, .numlock = on_numlock, .grab = on_grab,
};

/* ---- Configuration ---------------------------------------------------------- */

static bool load_config(const char *path, struct np_config *c)
{
	FILE *f = fopen(path, "re");
	char line[256];
	bool ok = true;

	if (!f) {
		if (errno == ENOENT)
			return true;
		perror(path);
		return false;
	}
	for (int n = 1; fgets(line, sizeof(line), f); n++) {
		char key[64], extra;
		double v;

		line[strcspn(line, "#\n")] = 0;
		if (!line[strspn(line, " \t\r")])
			continue;
		bool good = sscanf(line, " %63[a-z_] = %lf %c", key, &v, &extra) == 2;

		if (good && !strcmp(key, "percent_key") && v >= 1 && v < 248)
			c->percent_key = (int)v;
		else if (good && !strcmp(key, "percent_shift") && (v == 0 || v == 1))
			c->percent_shift = v == 1;
		else if (good && !strcmp(key, "decimal_key") && v >= 1 && v < 248)
			c->decimal_key = (int)v;
		else if (good && !strcmp(key, "toggle_ms") && v >= 100 && v <= 5000)
			c->toggle_ms = (int)v;
		else if (good && !strcmp(key, "hold_ms") && v >= 100 && v <= 5000)
			c->hold_ms = (int)v;
		else if (good && !strcmp(key, "brightness") && v >= 1 && v <= NP_LEVELS)
			c->level = (int)v - 1;
		else {
			fprintf(stderr, "%s:%d: invalid setting\n", path, n);
			ok = false;
		}
	}
	fclose(f);
	return ok;
}

/* ---- Main loop ---------------------------------------------------------------- */

static void resync(struct driver *d, struct numpad *np)
{
	struct { __u32 code; __s32 id[NP_MAX_SLOTS]; } req = { .code = ABS_MT_TRACKING_ID };
	unsigned long keys[KEY_MAX / LONG_BITS + 1] = { 0 };
	struct input_absinfo slot = { 0 };
	bool down[NP_MAX_SLOTS] = { false };

	for (int i = 0; i < NP_MAX_SLOTS; i++)
		req.id[i] = -1;
	ioctl(d->touch_fd, EVIOCGMTSLOTS(sizeof(req)), &req);
	ioctl(d->touch_fd, EVIOCGABS(ABS_MT_SLOT), &slot);
	ioctl(d->touch_fd, EVIOCGKEY(sizeof(keys)), keys);
	/* The kernel fills only the slots that exist and leaves the rest alone. */
	for (int i = 0; i < NP_MAX_SLOTS; i++)
		down[i] = req.id[i] >= 0;
	np_resync(np, down, slot.value, TEST_BIT(keys, BTN_LEFT));
}

/* Handle all queued touch events. False if the touchpad is gone. */
static bool read_touches(struct driver *d, struct numpad *np)
{
	static bool dropped;
	struct input_event ev[64];
	ssize_t n;

	while ((n = read(d->touch_fd, ev, sizeof(ev))) > 0) {
		for (size_t i = 0; i < (size_t)n / sizeof(*ev); i++) {
			if (ev[i].type == EV_SYN && ev[i].code == SYN_DROPPED) {
				dropped = true;
			} else if (!dropped) {
				np_event(np, ev[i].type, ev[i].code, ev[i].value,
					 clock_ms(CLOCK_MONOTONIC));
			} else if (ev[i].type == EV_SYN && ev[i].code == SYN_REPORT) {
				dropped = false;
				resync(d, np);
			}
		}
	}
	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return true;
	perror("Touchpad lost");
	return false;
}

static int run(struct driver *d, struct numpad *np)
{
	int ret = EXIT_FAILURE;
	sigset_t set;

	sigemptyset(&set);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGTERM);
	sigprocmask(SIG_BLOCK, &set, NULL);

	struct pollfd fds[] = {
		{ .fd = d->touch_fd, .events = POLLIN },
		{ .fd = signalfd(-1, &set, SFD_CLOEXEC), .events = POLLIN },
		{ .fd = d->kbd_fd, .events = POLLIN },
	};
	int64_t asleep = clock_ms(CLOCK_BOOTTIME) - clock_ms(CLOCK_MONOTONIC);

	resync(d, np);
	fprintf(stderr, "Ready: hold the top-right icon to toggle the numpad\n");
	for (;;) {
		int timeout = np_timeout(np, clock_ms(CLOCK_MONOTONIC));

		/* Fully idle when off; when on, also look out for a suspend. */
		if (np->active && (timeout < 0 || timeout > 2000))
			timeout = 2000;
		if (poll(fds, 3, timeout) < 0 && errno != EINTR) {
			perror("poll");
			break;
		}
		if (fds[1].revents) {
			ret = EXIT_SUCCESS;
			break;
		}

		/* The touchpad forgets its backlight in suspend: start again off. */
		int64_t s = clock_ms(CLOCK_BOOTTIME) - clock_ms(CLOCK_MONOTONIC);
		if (s - asleep > 1000)
			np_set_active(np, false);
		asleep = s;

		if (fds[2].revents & POLLIN) {   /* LED feedback, unused */
			struct input_event ev[16];
			while (read(d->kbd_fd, ev, sizeof(ev)) > 0)
				;
		}
		if (fds[0].revents && !read_touches(d, np))
			break;
		np_tick(np, clock_ms(CLOCK_MONOTONIC));
	}
	np_set_active(np, false);
	return ret;
}

static void usage(FILE *f)
{
	fputs("Usage: zenbook-numpad [-c FILE] [-v] [--dry-run | --test-light]\n"
	      "  -c, --config FILE  configuration (default " DEFAULT_CONFIG ")\n"
	      "  -v, --verbose      log every action, including typed keys\n"
	      "      --dry-run      read the touchpad but send nothing\n"
	      "      --test-light   light up the numpad at each level, then exit\n", f);
}

int main(int argc, char **argv)
{
	enum { OPT_DRY = 256, OPT_LIGHT };
	static const struct option options[] = {
		{ "config", required_argument, NULL, 'c' },
		{ "verbose", no_argument, NULL, 'v' },
		{ "help", no_argument, NULL, 'h' },
		{ "dry-run", no_argument, NULL, OPT_DRY },
		{ "test-light", no_argument, NULL, OPT_LIGHT },
		{ 0 },
	};
	struct np_config cfg = {
		.percent_key = KEY_5, .percent_shift = true, .decimal_key = KEY_KPDOT,
		.toggle_ms = 400, .hold_ms = 400, .level = 0,
	};
	struct driver d = { .touch_fd = -1, .hid_fd = -1, .kbd_fd = -1, .pad_fd = -1 };
	const char *config = DEFAULT_CONFIG;
	char event[64], hidraw[64];
	bool test_light = false;
	int c;

	while ((c = getopt_long(argc, argv, "c:vh", options, NULL)) != -1) {
		switch (c) {
		case 'c': config = optarg; break;
		case 'v': verbose = true; break;
		case OPT_DRY: d.dry_run = verbose = true; break;
		case OPT_LIGHT: test_light = verbose = true; break;
		case 'h': usage(stdout); return EXIT_SUCCESS;
		default: usage(stderr); return EXIT_FAILURE;
		}
	}
	if (!load_config(config, &cfg))
		return EXIT_FAILURE;

	/* At boot the touchpad may show up a little after us. */
	for (int i = 0; !find_touchpad(event, hidraw, sizeof(event)); i++) {
		if (i == FIND_ATTEMPTS || d.dry_run || test_light) {
			fprintf(stderr, "No supported NumberPad touchpad found\n");
			return EXIT_NO_DEVICE;
		}
		sleep(1);
	}

	if (!d.dry_run) {
		d.hid_fd = open(hidraw, O_RDWR | O_CLOEXEC);
		if (d.hid_fd < 0) {
			perror(hidraw);
			return EXIT_FAILURE;
		}
	}
	if (test_light) {
		bool ok = true;

		for (int i = 0; i < NP_LEVELS && ok; i++) {
			ok = light(&d, true, i);
			sleep(1);
		}
		return light(&d, false, 0) && ok ? EXIT_SUCCESS : EXIT_FAILURE;
	}

	d.touch_fd = open(event, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	struct input_absinfo x, y;
	if (d.touch_fd < 0 ||
	    ioctl(d.touch_fd, EVIOCGABS(ABS_MT_POSITION_X), &x) < 0 ||
	    ioctl(d.touch_fd, EVIOCGABS(ABS_MT_POSITION_Y), &y) < 0) {
		perror(event);
		return EXIT_FAILURE;
	}
	if (x.maximum <= 0 || y.maximum <= 0) {
		fprintf(stderr, "%s: bad dimensions\n", event);
		return EXIT_FAILURE;
	}

	if (!d.dry_run) {
		d.kbd_fd = create_keyboard(&cfg);
		d.pad_fd = create_pad(d.touch_fd);
		if (d.kbd_fd < 0 || d.pad_fd < 0)
			return EXIT_FAILURE;
		light(&d, false, 0);   /* known starting state */
	}

	struct numpad np;
	np_init(&np, &cfg, &ops, &d, x.maximum, y.maximum);
	/* Closing the descriptors removes the grab and the virtual devices. */
	return run(&d, &np);
}
