/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <dev/evdev/input.h>
#include "common.h"

struct trial {
	const char *name;
	unsigned type, code;
	int direction, keys;
};

static const struct trial trials[] = {
	{ "A", EV_KEY, BTN_EAST, 0, 0 }, { "B", EV_KEY, BTN_SOUTH, 0, 0 },
	{ "X", EV_KEY, BTN_NORTH, 0, 0 }, { "Y", EV_KEY, BTN_WEST, 0, 0 },
	{ "D-pad up", EV_KEY, BTN_DPAD_UP, 0, 0 }, { "D-pad down", EV_KEY, BTN_DPAD_DOWN, 0, 0 },
	{ "D-pad left", EV_KEY, BTN_DPAD_LEFT, 0, 0 }, { "D-pad right", EV_KEY, BTN_DPAD_RIGHT, 0, 0 },
	{ "L1", EV_KEY, BTN_TL, 0, 0 }, { "L2", EV_KEY, BTN_TL2, 0, 0 },
	{ "R1", EV_KEY, BTN_TR, 0, 0 }, { "R2", EV_KEY, BTN_TR2, 0, 0 },
	{ "L3", EV_KEY, BTN_THUMBL, 0, 0 }, { "R3", EV_KEY, BTN_THUMBR, 0, 0 },
	{ "Start", EV_KEY, BTN_START, 0, 0 }, { "Select", EV_KEY, BTN_SELECT, 0, 0 },
	{ "MODE", EV_KEY, BTN_MODE, 0, 0 },
	{ "Volume up", EV_KEY, KEY_VOLUMEUP, 0, 1 }, { "Volume down", EV_KEY, KEY_VOLUMEDOWN, 0, 1 },
	{ "left stick left", EV_ABS, ABS_X, -1, 0 }, { "left stick right", EV_ABS, ABS_X, 1, 0 },
	{ "left stick up", EV_ABS, ABS_Y, -1, 0 }, { "left stick down", EV_ABS, ABS_Y, 1, 0 },
	{ "right stick left", EV_ABS, ABS_RX, -1, 0 }, { "right stick right", EV_ABS, ABS_RX, 1, 0 },
	{ "right stick up", EV_ABS, ABS_RY, -1, 0 }, { "right stick down", EV_ABS, ABS_RY, 1, 0 },
};

static void
drain(int fd)
{
	struct input_event events[64];
	while (read(fd, events, sizeof(events)) > 0) { }
}

static int
same_stick(unsigned a, unsigned b)
{
	int sa = a == ABS_X || a == ABS_Y ? 1 : a == ABS_RX || a == ABS_RY ? 2 : 0;
	int sb = b == ABS_X || b == ABS_Y ? 1 : b == ABS_RX || b == ABS_RY ? 2 : 0;
	return sa != 0 && sa == sb;
}

static int
at_rest(int pad, int keys)
{
	static const unsigned axes[] = { ABS_X, ABS_Y, ABS_RX, ABS_RY };
	int fds[2] = { pad, keys };
	for (unsigned i = 0; i < 2; i++) {
		uint8_t down[PI_BITS(KEY_CNT)] = { 0 };
		if (ioctl(fds[i], EVIOCGKEY(sizeof(down)), down) < 0) { return 0; }
		for (unsigned b = 0; b < sizeof(down); b++) {
			if (down[b] != 0) { return 0; }
		}
	}
	for (unsigned i = 0; i < sizeof(axes) / sizeof(axes[0]); i++) {
		struct input_absinfo info;
		if (ioctl(pad, EVIOCGABS(axes[i]), &info) < 0) { continue; }
		if (info.value < -4096 || info.value > 4096) { return 0; }
	}
	return 1;
}

static void
settle(int pad, int keys)
{
	uint64_t end = pi_now_ms() + 10000;
	if (!at_rest(pad, keys)) {
		puts("Release all controls and centre the sticks.");
		fflush(stdout);
	}
	while (!at_rest(pad, keys) && pi_now_ms() < end) {
		drain(pad);
		drain(keys);
		usleep(50000);
	}
	usleep(300000);
	drain(pad);
	drain(keys);
}

static int
wait_event(struct pollfd *fds, const struct trial *t, int release, char *why, size_t length)
{
	uint64_t end = pi_now_ms() + 10000;
	while (pi_now_ms() < end) {
		int remaining = (int)(end - pi_now_ms());
		if (remaining <= 0) { break; }
		int ready = poll(fds, 2, remaining);
		if (ready < 0 && errno == EINTR) { continue; }
		if (ready < 0) { snprintf(why, length, "poll: %s", strerror(errno)); return 0; }
		if (ready == 0) { break; }
		for (unsigned i = 0; i < 2; i++) {
			if (fds[i].revents & (POLLHUP | POLLERR | POLLNVAL)) {
				snprintf(why, length, "device disconnected"); return 0;
			}
			if (!(fds[i].revents & POLLIN)) { continue; }
			struct input_event ev;
			ssize_t size = read(fds[i].fd, &ev, sizeof(ev));
			if (size < 0 && (errno == EAGAIN || errno == EINTR)) { continue; }
			if (size != (ssize_t)sizeof(ev)) { snprintf(why, length, "event read failed"); return 0; }
			if (ev.type == EV_SYN && ev.code == SYN_DROPPED) { snprintf(why, length, "events dropped"); return 0; }
			if (ev.type == EV_KEY && ev.value == 2) { continue; }
			if (ev.type == t->type && ev.code == t->code && i == (unsigned)t->keys) {
				if (t->type == EV_KEY) {
					if (ev.value == (release ? 0 : 1)) { return 1; }
				} else if (release ? (ev.value >= -4096 && ev.value <= 4096) :
				    (t->direction < 0 ? ev.value <= -16384 : ev.value >= 16384)) { return 1; }
			} else if (!release && ((ev.type == EV_KEY && ev.value == 1) ||
			    (ev.type == EV_ABS && !same_stick(ev.code, t->code) &&
			    (ev.value < -16384 || ev.value > 16384)))) {
				snprintf(why, length, "wrong control: type %u code %u value %d", ev.type, ev.code, ev.value);
				return 0;
			}
		}
	}
	snprintf(why, length, "%s timed out after 10 s", release ? "release/return" : "press/move");
	return 0;
}

int
main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "-l") == 0) {
		if (pi_list_devices() < 0) { perror("gamepadtest"); return 1; }
		return 0;
	}
	int sticks = argc == 2 && strcmp(argv[1], "-s") == 0;
	if (argc != 1 && !sticks) { fprintf(stderr, "usage: gamepadtest [-l | -s]\n"); return 2; }
	int pad = pi_open_device(PI_PRODUCT_GAMEPAD), keys = pi_open_device(PI_PRODUCT_KEYS);
	if (pad < 0 || keys < 0) {
		fprintf(stderr, "gamepadtest: one PIE Gamepad and one PIE Keys device are required\n");
		if (pad >= 0) { close(pad); }
		if (keys >= 0) { close(keys); }
		return 1;
	}
	if (ioctl(pad, EVIOCGRAB, 1) < 0) { perror("gamepadtest: grab gamepad"); close(pad); close(keys); return 1; }
	struct pollfd fds[2] = { { pad, POLLIN, 0 }, { keys, POLLIN, 0 } };
	char results[sizeof(trials) / sizeof(trials[0])][128];
	int passed[sizeof(trials) / sizeof(trials[0])] = { 0 }, failures = 0;
	puts("Release each control after pressing it. Return each stick to centre.");
	for (unsigned n = 0; n < sizeof(trials) / sizeof(trials[0]); n++) {
		const struct trial *t = &trials[n];
		int fd = t->keys ? keys : pad;
		uint8_t bits[PI_BITS(KEY_CNT)] = { 0 };
		int supported;
		if (t->type == EV_KEY) {
			supported = ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bits)), bits) >= 0 && pi_bit(bits, t->code);
		} else {
			uint8_t axes[PI_BITS(ABS_CNT)] = { 0 };
			supported = ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(axes)), axes) >= 0 && pi_bit(axes, t->code);
		}
		if (sticks && t->type != EV_ABS) { snprintf(results[n], sizeof(results[n]), "not run"); passed[n] = -1; continue; }
		if (!supported) { snprintf(results[n], sizeof(results[n]), "missing capability"); failures++; continue; }
		settle(pad, keys);
		printf("%s %s, then %s.\n", t->type == EV_KEY ? "Press" : "Move the", t->name,
		    t->type == EV_KEY ? "release it" : "let go");
		fflush(stdout);
		int ok = wait_event(fds, t, 0, results[n], sizeof(results[n]));
		if (ok) { ok = wait_event(fds, t, 1, results[n], sizeof(results[n])); }
		passed[n] = ok;
		if (ok) { snprintf(results[n], sizeof(results[n]), "code, value and release matched"); }
		else { failures++; }
		printf("  %s: %s\n", ok ? "PASS" : "FAIL", results[n]);
	}
	ioctl(pad, EVIOCGRAB, 0);
	close(pad);
	close(keys);
	printf("\n%-23s %-6s %s\n", "Control", "Result", "Check");
	for (unsigned n = 0; n < sizeof(trials) / sizeof(trials[0]); n++) {
		if (passed[n] < 0) { continue; }
		printf("%-23s %-6s %s\n", trials[n].name, passed[n] ? "PASS" : "FAIL", results[n]);
	}
	return failures ? 1 : 0;
}
