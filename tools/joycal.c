/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "common.h"
#include "../core/pieinput_config.h"

static void
show(const struct pi_calibration *c, const int32_t *flat, unsigned count)
{
	for (unsigned i = 0; i < count; i++) {
		printf("axis%u.min=%d\naxis%u.center=%d\naxis%u.max=%d\n",
		    i, c[i].min, i, c[i].center, i, c[i].max);
		if (flat != NULL) { printf("# axis%u.flat=%d\n", i, flat[i]); }
	}
}

static int
load(FILE *f, struct pi_calibration *c, unsigned count)
{
	uint8_t seen[PI_TOOL_MAX_AXES] = { 0 };
	char line[256];
	int error = 0;
	while (fgets(line, sizeof(line), f) != NULL) {
		if (pi_config_line(line, c, seen, count)) { error = EINVAL; break; }
	}
	if (ferror(f)) { error = EIO; }
	if (fclose(f) < 0 && !error) { error = errno; }
	if (!error && !pi_config_complete(c, seen, count)) { error = EINVAL; }
	if (error) { errno = error; return -1; }
	return 0;
}

static int
load_board(FILE *f, int32_t *invert, uint8_t *seen, unsigned count)
{
	char line[256];
	int error = 0;
	while (fgets(line, sizeof(line), f) != NULL) {
		if (pi_board_line(line, invert, seen, count)) { error = EINVAL; break; }
	}
	if (ferror(f)) { error = EIO; }
	if (fclose(f) < 0 && !error) { error = errno; }
	if (error) { errno = error; return -1; }
	return 0;
}

static int
read_current(struct pi_calibration *c, unsigned *count, int wait)
{
	uint64_t deadline = wait ? pi_now_ms() + 60000 : 0;
	for (;;) {
		if (wait && pi_now_ms() >= deadline) { errno = ETIMEDOUT; return -1; }
		int32_t raw[PI_TOOL_MAX_AXES];
		if (pi_read_raw(raw, count) == 0 && (*count == 0 || pi_read_calibration(c, *count) == 0)) { return 0; }
		if (!wait || (errno != ENOENT && errno != ENXIO)) { return -1; }
		uint64_t now = pi_now_ms();
		if (now >= deadline) { errno = ETIMEDOUT; return -1; }
		uint64_t delay = deadline - now;
		if (delay > 100) { delay = 100; }
		struct timespec pause = { 0, (long)delay * 1000000 };
		if (nanosleep(&pause, NULL) < 0 && errno != EINTR) { return -1; }
	}
}

static int
save(const struct pi_calibration *c, unsigned count)
{
	if (mkdir("/etc/pie", 0755) < 0 && errno != EEXIST) { return -1; }
	char temp[] = "/etc/pie/.gamepad.conf.XXXXXX";
	int fd = mkstemp(temp);
	if (fd < 0) { return -1; }
	int error = 0;
	if (fchmod(fd, 0644) < 0) { error = errno; }
	FILE *f = fdopen(fd, "w");
	if (f == NULL) { error = errno; close(fd); unlink(temp); errno = error; return -1; }
	for (unsigned i = 0; i < count && !error; i++) {
		if (fprintf(f, "axis%u.min=%d\naxis%u.center=%d\naxis%u.max=%d\n",
		    i, c[i].min, i, c[i].center, i, c[i].max) < 0) { error = EIO; }
	}
	if (!error && (fflush(f) < 0 || fsync(fd) < 0)) { error = errno; }
	if (fclose(f) < 0 && !error) { error = errno; }
	if (!error && rename(temp, PI_CONFIG) < 0) { error = errno; }
	if (error) { unlink(temp); errno = error; return -1; }
	return 0;
}

static int
compare_int(const void *a, const void *b)
{
	int32_t aa = *(const int32_t *)a, bb = *(const int32_t *)b;
	return aa < bb ? -1 : aa > bb;
}

static int
calibrate(struct pi_calibration *c, unsigned count)
{
	int32_t trigger[PI_TOOL_MAX_AXES];
	int triggers = 0;
	for (unsigned i = 0; i < count; i++) {
		if (pi_read_trigger(i, &trigger[i]) < 0) { return -1; }
		triggers |= trigger[i] != 0;
	}
	int fd = pi_open_device(PI_PRODUCT_GAMEPAD);
	if (fd < 0) { return -1; }
	int32_t low[PI_TOOL_MAX_AXES], high[PI_TOOL_MAX_AXES], raw[PI_TOOL_MAX_AXES];
	for (unsigned i = 0; i < count; i++) { low[i] = PI_RAW_MAX; high[i] = 0; }
	puts(triggers ? "Move both sticks around fully and press both triggers fully, then let go. Press Enter when done." :
	    "Move both sticks around fully, then let go. Press Enter when done.");
	fflush(stdout);
	struct pollfd input = { STDIN_FILENO, POLLIN, 0 };
	int error = 0;
	for (;;) {
		unsigned got;
		if (pi_read_raw(raw, &got) < 0) { error = errno; break; }
		if (got != count) { error = ENODEV; break; }
		for (unsigned i = 0; i < count; i++) {
			if (raw[i] < 0 || raw[i] > PI_RAW_MAX) { error = ERANGE; break; }
			if (raw[i] < low[i]) { low[i] = raw[i]; }
			if (raw[i] > high[i]) { high[i] = raw[i]; }
		}
		if (error) { break; }
		int ready = poll(&input, 1, 10);
		if (ready < 0 && errno == EINTR) { continue; }
		if (ready < 0) { error = errno; break; }
		if (input.revents & (POLLHUP | POLLERR | POLLNVAL)) { error = EIO; break; }
		if (ready && (input.revents & POLLIN)) {
			char ch;
			ssize_t n = read(STDIN_FILENO, &ch, 1);
			if (n != 1) { error = EIO; break; }
			if (ch == '\n') { break; }
		}
	}
	int32_t samples[PI_TOOL_MAX_AXES][17];
	if (!error) { puts(triggers ? "Leave the sticks and triggers alone." : "Leave both sticks centred."); }
	for (unsigned sample = 0; sample < 17 && !error; sample++) {
		struct timespec pause = { 0, 10000000 };
		while (nanosleep(&pause, &pause) < 0 && errno == EINTR) { }
		unsigned got;
		if (pi_read_raw(raw, &got) < 0) { error = errno; break; }
		if (got != count) { error = ENODEV; break; }
		for (unsigned i = 0; i < count; i++) { samples[i][sample] = raw[i]; }
	}
	close(fd);
	for (unsigned i = 0; i < count && !error; i++) {
		qsort(samples[i], 17, sizeof(int32_t), compare_int);
		if (trigger[i]) {
			c[i] = pi_trigger_range(low[i], high[i], samples[i][8]);
			if (high[i] - low[i] < 200 || !pi_calibration_valid(&c[i])) { error = ERANGE; }
			continue;
		}
		int inverse = c[i].min > c[i].max;
		c[i].min = inverse ? high[i] : low[i];
		c[i].max = inverse ? low[i] : high[i];
		c[i].center = samples[i][8];
		if (!pi_calibration_valid(&c[i])) { error = ERANGE; }
	}
	if (error) { errno = error; return -1; }
	return 0;
}

int
main(int argc, char **argv)
{
	int apply = argc == 2 && strcmp(argv[1], "-a") == 0;
	int status = argc == 2 && strcmp(argv[1], "-s") == 0;
	if (argc != 1 && !apply && !status) { fprintf(stderr, "usage: joycal [-a | -s]\n"); return 2; }
	FILE *file = apply ? fopen(PI_CONFIG, "r") : NULL;
	int board = 0;
	if (apply && file == NULL) {
		if (errno != ENOENT) { perror("joycal: " PI_CONFIG); return 1; }
		char target[128], path[sizeof(PI_BOARD_DIR) + sizeof(target) + 8], message[sizeof(path) + 8];
		if (pi_board_target(target, sizeof(target)) < 0) {
			if (errno == ENOENT) { return 0; }
			perror("joycal: hw.target");
			return 1;
		}
		snprintf(path, sizeof(path), "%s/%s.conf", PI_BOARD_DIR, target);
		file = fopen(path, "r");
		if (file == NULL) {
			if (errno == ENOENT) { return 0; }
			snprintf(message, sizeof(message), "joycal: %s", path);
			perror(message);
			return 1;
		}
		board = 1;
	}
	if (!status && geteuid() != 0) {
		if (file != NULL) { fclose(file); }
		fprintf(stderr, "joycal: calibration requires root\n");
		return 1;
	}
	unsigned count;
	struct pi_calibration old[PI_TOOL_MAX_AXES], next[PI_TOOL_MAX_AXES];
	if (read_current(old, &count, apply) < 0) {
		int error = errno;
		if (file != NULL) { fclose(file); }
		errno = error;
		perror("joycal");
		return 1;
	}
	if (count == 0) {
		if (file != NULL) { fclose(file); }
		if (apply) { puts("joycal: no axes; saved calibration was not applied"); return 0; }
		if (status) { puts("joycal: no axes"); return 0; }
		fprintf(stderr, "joycal: no axes to calibrate\n");
		return 1;
	}
	if (status) {
		int32_t flat[PI_TOOL_MAX_AXES];
		if (pi_read_flats(flat, count) < 0) { perror("joycal"); return 1; }
		show(old, flat, count);
		return 0;
	}
	if (board) {
		int32_t invert[PI_TOOL_MAX_AXES] = { 0 }, previous[PI_TOOL_MAX_AXES] = { 0 };
		uint8_t seen[PI_TOOL_MAX_AXES] = { 0 };
		if (load_board(file, invert, seen, count) < 0) { perror("joycal"); return 1; }
		for (unsigned i = 0; i < count; i++) {
			if (seen[i] && pi_read_invert(i, &previous[i]) < 0) { perror("joycal: reading direction"); return 1; }
		}
		for (unsigned i = 0; i < count; i++) {
			if (seen[i] && pi_set_invert(i, invert[i]) < 0) {
				int error = errno;
				while (i-- > 0) {
					if (seen[i] && pi_set_invert(i, previous[i]) < 0) { perror("joycal: restoring direction"); }
				}
				errno = error;
				perror("joycal: setting direction");
				return 1;
			}
		}
		memcpy(next, old, count * sizeof(*next));
		for (unsigned i = 0; i < count; i++) {
			if (seen[i] && (invert[i] != 0) != (previous[i] != 0)) {
				int32_t swap = next[i].min;
				next[i].min = next[i].max;
				next[i].max = swap;
			}
		}
		show(next, NULL, count);
		return 0;
	}
	memcpy(next, old, count * sizeof(*next));
	if (apply ? load(file, next, count) < 0 : calibrate(next, count) < 0) { perror("joycal"); return 1; }
	if (pi_apply_calibration(next, count) < 0) {
		int error = errno;
		if (pi_apply_calibration(old, count) < 0) { perror("joycal: restoring calibration"); }
		errno = error;
		perror("joycal: applying calibration");
		return 1;
	}
	if (!apply && save(next, count) < 0) {
		int error = errno;
		if (pi_apply_calibration(old, count) < 0) { perror("joycal: restoring calibration"); }
		errno = error;
		perror("joycal: saving " PI_CONFIG);
		return 1;
	}
	show(next, NULL, count);
	return 0;
}
