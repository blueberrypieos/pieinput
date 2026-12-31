/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

static FILE *test_fopen(const char *, const char *);
static int test_fclose(FILE *);
static uid_t test_geteuid(void);
static int test_nanosleep(const struct timespec *, struct timespec *);
static void test_perror(const char *);
static int test_printf(const char *, ...);
static int test_fprintf(FILE *, const char *, ...);
static int test_puts(const char *);

#define main joycal_main
#define fopen test_fopen
#define fclose test_fclose
#define geteuid test_geteuid
#define nanosleep test_nanosleep
#define perror test_perror
#define printf test_printf
#define fprintf test_fprintf
#define puts test_puts
#include "../tools/joycal.c"
#undef main
#undef fopen
#undef fclose
#undef geteuid
#undef nanosleep
#undef perror
#undef printf
#undef fprintf
#undef puts

#define CHECK(condition) do { if (!(condition)) { \
	fprintf(stderr, "joycal startup: failed line %d: %s\n", __LINE__, #condition); return 90; \
} } while (0)

static uint64_t now_ms, raw_ready, calibration_ready;
static unsigned opens, closes, reads, calibration_reads, applies, sleeps, output, diagnostics;
static int file_error, read_error, last_error, interrupt_sleep, zero_axes, said_no_axes;
static int target_error, board_error, invert_error, inverts, invert_axis, invert_value;
static int invert_fail_axis, invert_read_error, axis_invert[4];
static unsigned axes;
static const char *board_text;
static uid_t effective_uid;
static struct pi_calibration applied;

static void
reset(void)
{
	now_ms = raw_ready = calibration_ready = 0;
	opens = closes = reads = calibration_reads = applies = sleeps = output = diagnostics = 0;
	file_error = read_error = last_error = interrupt_sleep = zero_axes = said_no_axes = 0;
	target_error = ENOENT;
	board_error = invert_error = inverts = 0;
	invert_axis = invert_value = -1;
	invert_fail_axis = -1;
	axes = 1;
	invert_read_error = 0;
	memset(axis_invert, 0, sizeof(axis_invert));
	board_text = "axis0.invert=1\n";
	effective_uid = 0;
	memset(&applied, 0, sizeof(applied));
}

static FILE *
test_fopen(const char *path, const char *mode)
{
	opens++;
	int board = strcmp(path, PI_BOARD_DIR "/test,board.conf") == 0;
	if ((!board && strcmp(path, PI_CONFIG) != 0) || strcmp(mode, "r") != 0) { errno = EINVAL; return NULL; }
	if (board ? board_error : file_error) { errno = board ? board_error : file_error; return NULL; }
	FILE *file = tmpfile();
	if (file == NULL) { return NULL; }
	const char *text = board ? board_text : "axis0.min=20\naxis0.center=520\naxis0.max=1000\n";
	if (fputs(text, file) < 0 || fseek(file, 0, SEEK_SET) != 0) {
		fclose(file);
		return NULL;
	}
	return file;
}

static int
test_fclose(FILE *file)
{
	closes++;
	return fclose(file);
}

static uid_t
test_geteuid(void)
{
	return effective_uid;
}

static int
test_nanosleep(const struct timespec *request, struct timespec *remainder)
{
	(void)remainder;
	sleeps++;
	uint64_t delay = (uint64_t)request->tv_sec * 1000 + (uint64_t)request->tv_nsec / 1000000;
	if (interrupt_sleep) {
		interrupt_sleep = 0;
		now_ms += delay / 2;
		errno = EINTR;
		return -1;
	}
	now_ms += delay;
	return 0;
}

static void
test_perror(const char *message)
{
	(void)message;
	diagnostics++;
	last_error = errno;
}

static int
test_printf(const char *format, ...)
{
	va_list args;
	va_start(args, format);
	int size = vsnprintf(NULL, 0, format, args);
	va_end(args);
	if (size > 0) { output += (unsigned)size; }
	return size;
}

static int
test_fprintf(FILE *file, const char *format, ...)
{
	(void)file;
	va_list args;
	va_start(args, format);
	int size = vsnprintf(NULL, 0, format, args);
	va_end(args);
	diagnostics++;
	return size;
}

static int
test_puts(const char *message)
{
	if (strstr(message, "no axes") != NULL) { said_no_axes = 1; }
	output += (unsigned)strlen(message) + 1;
	return 0;
}

uint64_t
pi_now_ms(void)
{
	return now_ms;
}

int
pi_read_raw(int32_t *raw, unsigned *count)
{
	reads++;
	if (read_error || now_ms < raw_ready) { errno = read_error ? read_error : ENOENT; return -1; }
	for (unsigned i = 0; i < axes; i++) { raw[i] = 519; }
	*count = zero_axes ? 0 : axes;
	return 0;
}

int
pi_read_calibration(struct pi_calibration *calibration, unsigned count)
{
	calibration_reads++;
	if (now_ms < calibration_ready) { errno = ENOENT; return -1; }
	if (count != axes) { errno = EINVAL; return -1; }
	for (unsigned i = 0; i < count; i++) { calibration[i] = (struct pi_calibration){ 15, 519, 1023 }; }
	return 0;
}

int
pi_read_flats(int32_t *flat, unsigned count)
{
	if (count != 1) { errno = EINVAL; return -1; }
	flat[0] = 2080;
	return 0;
}

int
pi_apply_calibration(const struct pi_calibration *calibration, unsigned count)
{
	applies++;
	if (count != 1 || !pi_calibration_valid(calibration)) { errno = EINVAL; return -1; }
	applied = calibration[0];
	return 0;
}

int
pi_board_target(char *target, size_t length)
{
	if (target_error) { errno = target_error; return -1; }
	snprintf(target, length, "test,board");
	return 0;
}

int
pi_read_invert(unsigned axis, int32_t *invert)
{
	if (invert_read_error) { errno = invert_read_error; return -1; }
	*invert = axis_invert[axis];
	return 0;
}

int
pi_read_trigger(unsigned axis, int32_t *trigger)
{
	(void)axis;
	*trigger = 0;
	return 0;
}

int
pi_set_invert(unsigned axis, int32_t invert)
{
	inverts++;
	if (invert_error || (int)axis == invert_fail_axis) { errno = invert_error ? invert_error : EIO; return -1; }
	axis_invert[axis] = invert;
	invert_axis = (int)axis;
	invert_value = invert;
	return 0;
}

int
pi_open_device(unsigned product)
{
	(void)product;
	errno = ENODEV;
	return -1;
}

int
main(void)
{
	char program[] = "joycal", apply[] = "-a", status[] = "-s";
	char *args[] = { program, apply, NULL };
	reset();
	file_error = ENOENT;
	effective_uid = 501;
	CHECK(joycal_main(2, args) == 0);
	CHECK(opens == 1 && closes == 0 && reads == 0 && applies == 0 && sleeps == 0);
	CHECK(output == 0 && diagnostics == 0);
	reset();
	file_error = EACCES;
	CHECK(joycal_main(2, args) == 1 && last_error == EACCES);
	CHECK(reads == 0 && sleeps == 0 && applies == 0);
	reset();
	raw_ready = 700;
	calibration_ready = 1100;
	CHECK(joycal_main(2, args) == 0);
	CHECK(now_ms == 1100 && sleeps == 11 && reads == 12 && applies == 1 && diagnostics == 0);
	CHECK(opens == 1 && closes == 1 && applied.min == 20 && applied.center == 520 && applied.max == 1000);
	reset();
	zero_axes = 1;
	CHECK(joycal_main(2, args) == 0 && said_no_axes && output != 0 && diagnostics == 0);
	CHECK(reads == 1 && calibration_reads == 0 && applies == 0 && sleeps == 0 && closes == 1);
	reset();
	raw_ready = 45000;
	calibration_ready = 46000;
	CHECK(joycal_main(2, args) == 0 && now_ms == 46000 && applies == 1 && closes == 1);
	reset();
	raw_ready = UINT64_MAX;
	CHECK(joycal_main(2, args) == 1 && last_error == ETIMEDOUT);
	CHECK(now_ms == 60000 && sleeps == 600 && applies == 0 && closes == 1);
	reset();
	calibration_ready = UINT64_MAX;
	CHECK(joycal_main(2, args) == 1 && last_error == ETIMEDOUT);
	CHECK(now_ms == 60000 && sleeps == 600 && applies == 0 && closes == 1);
	reset();
	read_error = EACCES;
	CHECK(joycal_main(2, args) == 1 && last_error == EACCES);
	CHECK(now_ms == 0 && sleeps == 0 && applies == 0 && closes == 1);
	reset();
	interrupt_sleep = 1;
	raw_ready = 250;
	CHECK(joycal_main(2, args) == 0);
	CHECK(now_ms == 250 && sleeps == 3 && applies == 1 && closes == 1);
	reset();
	effective_uid = 501;
	CHECK(joycal_main(2, args) == 1 && diagnostics == 1);
	CHECK(reads == 0 && sleeps == 0 && applies == 0 && closes == 1);
	reset();
	file_error = ENOENT;
	target_error = 0;
	board_error = ENOENT;
	CHECK(joycal_main(2, args) == 0 && opens == 2 && reads == 0 && inverts == 0 && output == 0 && diagnostics == 0);
	reset();
	file_error = ENOENT;
	target_error = 0;
	CHECK(joycal_main(2, args) == 0 && opens == 2 && closes == 1 && applies == 0 && diagnostics == 0);
	CHECK(inverts == 1 && invert_axis == 0 && invert_value == 1 && calibration_reads == 1 && output != 0);
	reset();
	file_error = ENOENT;
	target_error = EIO;
	CHECK(joycal_main(2, args) == 1 && last_error == EIO && opens == 1 && reads == 0 && inverts == 0);
	reset();
	file_error = ENOENT;
	target_error = 0;
	board_text = "axis0.min=15\n";
	CHECK(joycal_main(2, args) == 1 && last_error == EINVAL && inverts == 0 && closes == 1);
	reset();
	file_error = ENOENT;
	target_error = 0;
	board_text = "axis1.invert=1\n";
	CHECK(joycal_main(2, args) == 1 && last_error == EINVAL && inverts == 0);
	reset();
	axes = 2;
	file_error = ENOENT;
	target_error = 0;
	board_text = "axis0.invert=1\naxis1.invert=1\n";
	invert_fail_axis = 1;
	CHECK(joycal_main(2, args) == 1 && last_error == EIO && inverts == 3 && axis_invert[0] == 0 && axis_invert[1] == 0);
	reset();
	axes = 2;
	file_error = ENOENT;
	target_error = 0;
	board_text = "axis1.invert=1\n";
	CHECK(joycal_main(2, args) == 0 && inverts == 1 && axis_invert[0] == 0 && axis_invert[1] == 1);
	reset();
	file_error = ENOENT;
	target_error = 0;
	invert_read_error = EIO;
	CHECK(joycal_main(2, args) == 1 && last_error == EIO && inverts == 0);
	reset();
	file_error = ENOENT;
	target_error = 0;
	invert_error = EPERM;
	CHECK(joycal_main(2, args) == 1 && last_error == EPERM && inverts == 1);
	reset();
	file_error = ENOENT;
	target_error = 0;
	board_error = EACCES;
	CHECK(joycal_main(2, args) == 1 && last_error == EACCES && reads == 0 && inverts == 0);
	reset();
	file_error = ENOENT;
	target_error = 0;
	effective_uid = 501;
	CHECK(joycal_main(2, args) == 1 && reads == 0 && inverts == 0 && closes == 1);
	reset();
	args[1] = status;
	raw_ready = UINT64_MAX;
	CHECK(joycal_main(2, args) == 1 && last_error == ENOENT);
	CHECK(opens == 0 && sleeps == 0 && applies == 0);
	puts("joycal startup: quiet missing files; board directions applied without a saved file, earlier axes restored after a failed write, target lookup errors reported, with bad lines, unknown axes, read, write, open and root errors rejected; successful no-axis skip; delayed raw and calibration sysctls beyond 30 seconds; 60-second deadlines, permanent errors, interrupted sleep, root checks and immediate status errors: passed");
	return 0;
}
