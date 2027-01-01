/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
#include <dev/evdev/input.h>
#include "common.h"

int
pi_bit(const uint8_t *bits, unsigned n)
{
	return (bits[n / 8] >> (n % 8)) & 1;
}

uint64_t
pi_now_ms(void)
{
	struct timespec now;
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) { perror("clock_gettime"); exit(1); }
	return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static int
event_filter(const struct dirent *entry)
{
	if (strncmp(entry->d_name, "event", 5) != 0 || entry->d_name[5] == 0) { return 0; }
	for (const char *p = entry->d_name + 5; *p; p++) {
		if (*p < '0' || *p > '9') { return 0; }
	}
	return 1;
}

static int
event_order(const struct dirent **a, const struct dirent **b)
{
	unsigned long na = strtoul((*a)->d_name + 5, NULL, 10), nb = strtoul((*b)->d_name + 5, NULL, 10);
	return na < nb ? -1 : na > nb;
}

static int
scan_devices(unsigned product, const char *wanted, int listing)
{
	struct dirent **entries = NULL;
	int count = scandir("/dev/input", &entries, event_filter, event_order);
	if (count < 0) { return -1; }
	int found = -1, failed = 0, matches = 0;
	for (int i = 0; i < count; i++) {
		char path[512], name[256] = { 0 };
		int len = snprintf(path, sizeof(path), "/dev/input/%s", entries[i]->d_name);
		int fd = len > 0 && (size_t)len < sizeof(path) ? open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC) : -1;
		if (fd < 0 && len > 0 && (size_t)len < sizeof(path)) { fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC); }
		if (fd < 0) {
			if (listing) { fprintf(stderr, "%s: %s\n", path, strerror(errno)); failed = 1; }
		} else {
			struct input_id id;
			if (ioctl(fd, EVIOCGID, &id) < 0 || ioctl(fd, EVIOCGNAME(sizeof(name)), name) < 0) {
				if (listing) { fprintf(stderr, "%s: cannot read device identity\n", path); failed = 1; }
			} else if (listing) {
				name[sizeof(name) - 1] = 0;
				printf("%s: %s\n  ID %04x:%04x:%04x:%04x\n", path, name, id.bustype, id.vendor, id.product, id.version);
				uint8_t keys[PI_BITS(KEY_CNT)] = { 0 }, axes[PI_BITS(ABS_CNT)] = { 0 }, events[PI_BITS(EV_CNT)] = { 0 };
				uint8_t switches[PI_BITS(SW_CNT)] = { 0 }, switch_state[PI_BITS(SW_CNT)] = { 0 };
				if (ioctl(fd, EVIOCGBIT(0, sizeof(events)), events) < 0 ||
				    ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) < 0 ||
				    ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(axes)), axes) < 0) {
					fprintf(stderr, "%s: cannot read capabilities\n", path);
					failed = 1;
				} else {
					printf("  events:");
					for (unsigned c = 0; c < EV_CNT; c++) { if (pi_bit(events, c)) { printf(" %u", c); } }
					printf("\n  keys:");
					for (unsigned c = 0; c < KEY_CNT; c++) {
						if (pi_bit(keys, c)) { printf(" %s[%u]", pi_key_name(c), c); }
					}
					putchar('\n');
					if (pi_bit(events, EV_SW)) {
						if (ioctl(fd, EVIOCGBIT(EV_SW, sizeof(switches)), switches) < 0 ||
						    ioctl(fd, EVIOCGSW(sizeof(switch_state)), switch_state) < 0) {
							fprintf(stderr, "%s: cannot read switches\n", path);
							failed = 1;
						} else {
							printf("  switches:");
							for (unsigned c = 0; c < SW_CNT; c++) {
								if (pi_bit(switches, c)) {
									printf(" %s[%u]=%d", c == SW_LID ? "SW_LID" : "SW", c, pi_bit(switch_state, c));
								}
							}
							putchar('\n');
						}
					}
					for (unsigned c = 0; c < ABS_CNT; c++) {
						if (!pi_bit(axes, c)) { continue; }
						struct input_absinfo abs;
						if (ioctl(fd, EVIOCGABS(c), &abs) < 0) { failed = 1; continue; }
						printf("  %s[%u]: %d..%d value=%d flat=%d fuzz=%d\n", pi_axis_name(c), c,
						    abs.minimum, abs.maximum, abs.value, abs.flat, abs.fuzz);
					}
				}
			} else if (id.bustype == BUS_HOST && (wanted != NULL ? strncmp(name, wanted, sizeof(name)) == 0 :
			    id.vendor == PI_VENDOR && id.product == product)) {
				matches++;
				if (found == -1) { found = fd; fd = -1; }
			}
			if (fd >= 0) { close(fd); }
		}
		free(entries[i]);
	}
	free(entries);
	if (listing) { return failed ? -1 : 0; }
	if (matches != 1) {
		if (found >= 0) { close(found); }
		errno = matches > 1 ? EEXIST : ENODEV;
		return -1;
	}
	return found;
}

int
pi_open_device(unsigned product)
{
	return scan_devices(product, NULL, 0);
}

int
pi_open_named(const char *name)
{
	return scan_devices(0, name, 0);
}

int
pi_list_devices(void)
{
	return scan_devices(0, NULL, 1);
}

int
pi_read_raw(int32_t *raw, unsigned *count)
{
	size_t size = PI_TOOL_MAX_AXES * sizeof(*raw);
	if (sysctlbyname("hw.pieinput.raw", raw, &size, NULL, 0) < 0) { return -1; }
	if (size % sizeof(*raw) != 0 || size > PI_TOOL_MAX_AXES * sizeof(*raw)) { errno = EINVAL; return -1; }
	*count = (unsigned)(size / sizeof(*raw));
	return 0;
}

static int
read_axis(unsigned axis, const char *field, int32_t *value)
{
	char name[64];
	snprintf(name, sizeof(name), "hw.pieinput.axis%u.%s", axis, field);
	size_t size = sizeof(*value);
	if (sysctlbyname(name, value, &size, NULL, 0) < 0) { return -1; }
	if (size != sizeof(*value)) { errno = EINVAL; return -1; }
	return 0;
}

int
pi_read_calibration(struct pi_calibration *c, unsigned count)
{
	for (unsigned i = 0; i < count; i++) {
		if (read_axis(i, "min", &c[i].min) < 0 || read_axis(i, "center", &c[i].center) < 0 ||
		    read_axis(i, "max", &c[i].max) < 0) { return -1; }
	}
	return 0;
}

int
pi_read_flats(int32_t *flat, unsigned count)
{
	for (unsigned i = 0; i < count; i++) {
		if (read_axis(i, "flat", &flat[i]) < 0) { return -1; }
	}
	return 0;
}

int
pi_write_axis(unsigned axis, const char *field, int32_t value)
{
	char name[64];
	snprintf(name, sizeof(name), "hw.pieinput.axis%u.%s", axis, field);
	return sysctlbyname(name, NULL, NULL, &value, sizeof(value));
}

static int
write_calibration_field(void *context, enum pi_calibration_field field, int32_t value)
{
	static const char *names[] = { "min", "center", "max" };
	unsigned axis = *(unsigned *)context;
	return pi_write_axis(axis, names[field], value) < 0 ? errno : 0;
}

int
pi_read_invert(unsigned axis, int32_t *invert)
{
	return read_axis(axis, "invert", invert);
}

int
pi_set_invert(unsigned axis, int32_t invert)
{
	return pi_write_axis(axis, "invert", invert);
}

int
pi_read_trigger(unsigned axis, int32_t *trigger)
{
	if (read_axis(axis, "trigger", trigger) == 0) { return 0; }
	*trigger = 0;
	return errno == ENOENT ? 0 : -1;
}

int
pi_board_target(char *target, size_t length)
{
	size_t size = length;
	if (sysctlbyname("hw.target", target, &size, NULL, 0) < 0) {
		if (errno == EINVAL) { errno = ENOENT; }
		return -1;
	}
	if (size == 0 || size > length || target[size - 1] != '\0' || target[0] == '\0' || target[0] == '.') {
		errno = ENOENT;
		return -1;
	}
	for (const char *p = target; *p != '\0'; p++) {
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
		    *p == ',' || *p == '.' || *p == '_' || *p == '-')) { errno = ENOENT; return -1; }
	}
	return 0;
}

static int
flip_direction(void *context)
{
	unsigned axis = *(unsigned *)context;
	int32_t invert;
	if (pi_read_invert(axis, &invert) < 0 || pi_set_invert(axis, !invert) < 0) { return errno; }
	return 0;
}

int
pi_apply_calibration(const struct pi_calibration *c, unsigned count)
{
	struct pi_calibration current[PI_TOOL_MAX_AXES];
	if (count == 0 || count > PI_TOOL_MAX_AXES) { errno = EINVAL; return -1; }
	if (pi_read_calibration(current, count) < 0) { return -1; }
	for (unsigned i = 0; i < count; i++) {
		if (!pi_calibration_valid(&c[i]) || !pi_calibration_valid(&current[i])) { errno = EINVAL; return -1; }
	}
	for (unsigned i = 0; i < count; i++) {
		int error = pi_apply_axis(&current[i], &c[i], flip_direction, write_calibration_field, &i);
		if (error != 0) { errno = error > 0 ? error : EINVAL; return -1; }
	}
	return 0;
}

const char *
pi_key_name(unsigned c)
{
	switch (c) {
	case BTN_EAST: return "A";
	case BTN_SOUTH: return "B";
	case BTN_NORTH: return "X";
	case BTN_WEST: return "Y";
	case BTN_DPAD_UP: return "D-pad up";
	case BTN_DPAD_DOWN: return "D-pad down";
	case BTN_DPAD_LEFT: return "D-pad left";
	case BTN_DPAD_RIGHT: return "D-pad right";
	case BTN_TL: return "L1";
	case BTN_TL2: return "L2";
	case BTN_TR: return "R1";
	case BTN_TR2: return "R2";
	case BTN_THUMBL: return "L3";
	case BTN_THUMBR: return "R3";
	case BTN_START: return "Start";
	case BTN_SELECT: return "Select";
	case BTN_MODE: return "MODE";
	case KEY_VOLUMEUP: return "Volume up";
	case KEY_VOLUMEDOWN: return "Volume down";
	case KEY_UP: return "KEY_UP";
	case KEY_DOWN: return "KEY_DOWN";
	case KEY_LEFT: return "KEY_LEFT";
	case KEY_RIGHT: return "KEY_RIGHT";
	case KEY_ENTER: return "KEY_ENTER";
	case KEY_BACKSPACE: return "KEY_BACKSPACE";
	case KEY_TAB: return "KEY_TAB";
	case KEY_LEFTCTRL: return "KEY_LEFTCTRL";
	case KEY_C: return "KEY_C";
	default: return "code";
	}
}

const char *
pi_axis_name(unsigned c)
{
	switch (c) {
	case ABS_X: return "ABS_X";
	case ABS_Y: return "ABS_Y";
	case ABS_Z: return "ABS_Z";
	case ABS_RZ: return "ABS_RZ";
	case ABS_RX: return "ABS_RX";
	case ABS_RY: return "ABS_RY";
	default: return "ABS";
	}
}
