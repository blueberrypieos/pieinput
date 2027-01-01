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

enum { PAD, KEYS, KERNEL_KEYS, DEVICES };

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
	{ "Home (MODE)", EV_KEY, BTN_MODE, 0, 0 }, { "Back", EV_KEY, KEY_BACK, 0, 1 },
	{ "Volume up", EV_KEY, KEY_VOLUMEUP, 0, 1 }, { "Volume down", EV_KEY, KEY_VOLUMEDOWN, 0, 1 },
	{ "left stick left", EV_ABS, ABS_X, -1, 0 }, { "left stick right", EV_ABS, ABS_X, 1, 0 },
	{ "left stick up", EV_ABS, ABS_Y, -1, 0 }, { "left stick down", EV_ABS, ABS_Y, 1, 0 },
	{ "right stick left", EV_ABS, ABS_RX, -1, 0 }, { "right stick right", EV_ABS, ABS_RX, 1, 0 },
	{ "right stick up", EV_ABS, ABS_RY, -1, 0 }, { "right stick down", EV_ABS, ABS_RY, 1, 0 },
};

static const struct trial triggers[] = {
	{ "L2", EV_ABS, ABS_Z, 1, 0 }, { "R2", EV_ABS, ABS_RZ, 1, 0 },
};

static int
has(int fd, unsigned type, unsigned code)
{
	uint8_t bits[PI_BITS(KEY_CNT)] = { 0 };
	return ioctl(fd, EVIOCGBIT(type, sizeof(bits)), bits) >= 0 && pi_bit(bits, code);
}

static int
watch_lid(void)
{
	int fd = pi_open_device(PI_PRODUCT_KEYS);
	if (fd < 0) { perror("gamepadtest: Keys device"); return 1; }
	uint8_t state[PI_BITS(SW_CNT)] = { 0 };
	if (!has(fd, EV_SW, SW_LID) ||
	    ioctl(fd, EVIOCGSW(sizeof(state)), state) < 0) {
		fprintf(stderr, "gamepadtest: cannot read SW_LID on Keys device\n");
		close(fd);
		return 1;
	}
	printf("SW_LID=%d %s\n", pi_bit(state, SW_LID), pi_bit(state, SW_LID) ? "closed" : "open");
	puts(pi_bit(state, SW_LID) ? "Open and close the lid within 60 seconds." :
	    "Close and open the lid within 60 seconds.");
	fflush(stdout);
	uint64_t deadline = pi_now_ms() + 60000;
	unsigned seen = 0;
	int failed = 0;
	while (seen != 3) {
		uint64_t now = pi_now_ms();
		if (now >= deadline) { fprintf(stderr, "gamepadtest: lid timed out after 60 s\n"); failed = 1; break; }
		struct pollfd p = { fd, POLLIN, 0 };
		int ready = poll(&p, 1, (int)(deadline - now));
		if (ready < 0 && errno == EINTR) { continue; }
		if (ready < 0 || (p.revents & (POLLHUP | POLLERR | POLLNVAL))) {
			fprintf(stderr, "gamepadtest: lid device read failed\n"); failed = 1; break;
		}
		if (!(p.revents & POLLIN)) { continue; }
		struct input_event ev;
		ssize_t size = read(fd, &ev, sizeof(ev));
		if (size < 0 && (errno == EAGAIN || errno == EINTR)) { continue; }
		if (size != (ssize_t)sizeof(ev) || (ev.type == EV_SYN && ev.code == SYN_DROPPED)) {
			fprintf(stderr, "gamepadtest: lid events lost\n"); failed = 1; break;
		}
		if (ev.type != EV_SW || ev.code != SW_LID) { continue; }
		if (ev.value != 0 && ev.value != 1) {
			fprintf(stderr, "gamepadtest: invalid lid value %d\n", ev.value); failed = 1; break;
		}
		printf("SW_LID=%d %s\n", ev.value, ev.value ? "closed" : "open");
		fflush(stdout);
		seen |= 1U << ev.value;
	}
	close(fd);
	if (!failed) { puts("PASS: lid closed and opened on the Keys device"); }
	return failed;
}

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
at_rest(const struct pollfd *fds)
{
	static const unsigned axes[] = { ABS_X, ABS_Y, ABS_RX, ABS_RY, ABS_Z, ABS_RZ };
	for (unsigned i = 0; i < DEVICES; i++) {
		if (fds[i].fd < 0) { continue; }
		uint8_t down[PI_BITS(KEY_CNT)] = { 0 };
		if (ioctl(fds[i].fd, EVIOCGKEY(sizeof(down)), down) < 0) { return 0; }
		for (unsigned b = 0; b < sizeof(down); b++) {
			if (down[b] != 0) { return 0; }
		}
	}
	for (unsigned i = 0; i < sizeof(axes) / sizeof(axes[0]); i++) {
		struct input_absinfo info;
		if (ioctl(fds[PAD].fd, EVIOCGABS(axes[i]), &info) < 0) { continue; }
		if (info.value < -4096 || info.value > 4096) { return 0; }
	}
	return 1;
}

static void
drain_all(const struct pollfd *fds)
{
	for (unsigned i = 0; i < DEVICES; i++) {
		if (fds[i].fd >= 0) { drain(fds[i].fd); }
	}
}

static void
settle(const struct pollfd *fds)
{
	uint64_t end = pi_now_ms() + 10000;
	if (!at_rest(fds)) {
		puts("Release all controls and centre the sticks.");
		fflush(stdout);
	}
	while (!at_rest(fds) && pi_now_ms() < end) {
		drain_all(fds);
		usleep(50000);
	}
	usleep(300000);
	drain_all(fds);
}

static int
wait_event(struct pollfd *fds, const struct trial *t, unsigned device, int release, char *why, size_t length)
{
	uint64_t end = pi_now_ms() + 10000;
	while (pi_now_ms() < end) {
		int remaining = (int)(end - pi_now_ms());
		if (remaining <= 0) { break; }
		int ready = poll(fds, DEVICES, remaining);
		if (ready < 0 && errno == EINTR) { continue; }
		if (ready < 0) { snprintf(why, length, "poll: %s", strerror(errno)); return 0; }
		if (ready == 0) { break; }
		for (unsigned i = 0; i < DEVICES; i++) {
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
			if (ev.type == t->type && ev.code == t->code && i == device) {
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

static int
rumble(void)
{
	static const struct { const char *name; uint16_t strong, weak, length, wait; } steps[] = {
		{ "weak, for a second", 0, 0x4000, 1000, 1600 }, { "medium, for a second", 0xa000, 0, 1000, 1600 },
		{ "strong, for a second", 0xffff, 0, 1000, 1600 },
		{ "medium, stopped after a fifth of a second", 0xa000, 0, 5000, 200 },
	};
	int pad = pi_open_device(PI_PRODUCT_GAMEPAD), failed = 0;
	if (pad < 0) { fprintf(stderr, "gamepadtest: there is no PIE Gamepad\n"); return 1; }
	if (!has(pad, EV_FF, FF_RUMBLE)) { fprintf(stderr, "gamepadtest: the gamepad has no motor\n"); close(pad); return 1; }
	struct ff_effect effect = { .type = FF_RUMBLE, .id = -1 };
	for (unsigned n = 0; n < sizeof(steps) / sizeof(steps[0]) && !failed; n++) {
		effect.u.rumble.strong_magnitude = steps[n].strong;
		effect.u.rumble.weak_magnitude = steps[n].weak;
		effect.replay.length = steps[n].length;
		if (ioctl(pad, EVIOCSFF, &effect) < 0) { perror("gamepadtest: effect"); failed = 1; break; }
		struct input_event ev = { .type = EV_FF, .code = (uint16_t)effect.id, .value = 1 };
		printf("%s\n", steps[n].name);
		fflush(stdout);
		failed |= write(pad, &ev, sizeof(ev)) != (ssize_t)sizeof(ev);
		usleep(steps[n].wait * 1000U);
		ev.value = 0;
		failed |= write(pad, &ev, sizeof(ev)) != (ssize_t)sizeof(ev);
	}
	if (effect.id >= 0 && ioctl(pad, EVIOCRMFF, (int)effect.id) < 0) { perror("gamepadtest: erase"); failed = 1; }
	close(pad);
	puts(failed ? "FAIL" : "Did you feel three, each stronger than the last, and then a short one?");
	return failed;
}

int
main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "-r") == 0) { return rumble(); }
	if (argc == 2 && strcmp(argv[1], "-l") == 0) {
		if (pi_list_devices() < 0) { perror("gamepadtest"); return 1; }
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "-w") == 0) { return watch_lid(); }
	int sticks = argc == 2 && strcmp(argv[1], "-s") == 0;
	if (argc != 1 && !sticks) { fprintf(stderr, "usage: gamepadtest [-l | -r | -s | -w]\n"); return 2; }
	int pad = pi_open_device(PI_PRODUCT_GAMEPAD), keys = pi_open_device(PI_PRODUCT_KEYS);
	if (pad < 0 || keys < 0) {
		fprintf(stderr, "gamepadtest: one PIE Gamepad and one PIE Keys device are required\n");
		if (pad >= 0) { close(pad); }
		if (keys >= 0) { close(keys); }
		return 1;
	}
	if (ioctl(pad, EVIOCGRAB, 1) < 0) { perror("gamepadtest: grab gamepad"); close(pad); close(keys); return 1; }
	int kernel_keys = pi_open_named("Power and Volume Keys");
	struct pollfd fds[DEVICES] = { { pad, POLLIN, 0 }, { keys, POLLIN, 0 }, { kernel_keys, POLLIN, 0 } };
	char results[sizeof(trials) / sizeof(trials[0])][128];
	int passed[sizeof(trials) / sizeof(trials[0])] = { 0 }, failures = 0;
	puts("Release each control after pressing it. Return each stick to centre.");
	for (unsigned n = 0; n < sizeof(trials) / sizeof(trials[0]); n++) {
		const struct trial *t = &trials[n];
		unsigned device = t->keys ? KEYS : PAD;
		if (device == KEYS && !has(keys, t->type, t->code) && kernel_keys >= 0) { device = KERNEL_KEYS; }
		int supported = has(fds[device].fd, t->type, t->code);
		if (sticks && t->type != EV_ABS) { snprintf(results[n], sizeof(results[n]), "not run"); passed[n] = -1; continue; }
		for (unsigned i = 0; !supported && i < sizeof(triggers) / sizeof(triggers[0]); i++) {
			if (strcmp(triggers[i].name, t->name) != 0 || !has(pad, EV_ABS, triggers[i].code)) { continue; }
			t = &triggers[i];
			supported = 1;
		}
		if (!supported && t->code == KEY_BACK) { snprintf(results[n], sizeof(results[n]), "not on this board"); passed[n] = -1; continue; }
		if (!supported) { snprintf(results[n], sizeof(results[n]), "missing capability"); failures++; continue; }
		settle(fds);
		int press = t->type == EV_KEY || t->code == ABS_Z || t->code == ABS_RZ;
		printf("%s %s, then %s.\n", press ? "Press" : "Move the", t->name, press ? "release it" : "let go");
		fflush(stdout);
		int ok = wait_event(fds, t, device, 0, results[n], sizeof(results[n]));
		if (ok) { ok = wait_event(fds, t, device, 1, results[n], sizeof(results[n])); }
		passed[n] = ok;
		if (ok) { snprintf(results[n], sizeof(results[n]), "code, value and release matched"); }
		else { failures++; }
		printf("  %s: %s\n", ok ? "PASS" : "FAIL", results[n]);
	}
	ioctl(pad, EVIOCGRAB, 0);
	close(pad);
	close(keys);
	if (kernel_keys >= 0) { close(kernel_keys); }
	printf("\n%-23s %-6s %s\n", "Control", "Result", "Check");
	for (unsigned n = 0; n < sizeof(trials) / sizeof(trials[0]); n++) {
		if (passed[n] < 0) { continue; }
		printf("%-23s %-6s %s\n", trials[n].name, passed[n] ? "PASS" : "FAIL", results[n]);
	}
	return failures ? 1 : 0;
}
