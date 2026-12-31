/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PIEINPUT_MATH_H
#define PIEINPUT_MATH_H

#include <stdint.h>

#define PI_RAW_MAX 4096

struct pi_calibration {
	int32_t min, center, max;
};

enum pi_calibration_field { PI_CAL_MIN, PI_CAL_CENTER, PI_CAL_MAX };

static inline int32_t
pi_low(int32_t a, int32_t b)
{
	return a < b ? a : b;
}

static inline int32_t
pi_high(int32_t a, int32_t b)
{
	return a > b ? a : b;
}

static inline int
pi_calibration_valid(const struct pi_calibration *c)
{
	return c->min >= 0 && c->min <= PI_RAW_MAX && c->max >= 0 && c->max <= PI_RAW_MAX &&
	    c->center > pi_low(c->min, c->max) && c->center < pi_high(c->min, c->max);
}

static inline int
pi_program_axis(const struct pi_calibration *current, const struct pi_calibration *next,
    int (*write_value)(void *, enum pi_calibration_field, int32_t), void *context)
{
	if (!pi_calibration_valid(current) || !pi_calibration_valid(next) ||
	    (current->min < current->max) != (next->min < next->max)) { return -1; }
	int inverse = next->min > next->max, error;
	int32_t limit = pi_high(pi_high(current->min, current->max), pi_high(next->min, next->max));
	if (limit < 1023) { limit = 1023; }
	if ((error = write_value(context, PI_CAL_MIN, inverse ? limit : 0)) != 0 ||
	    (error = write_value(context, PI_CAL_MAX, inverse ? 0 : limit)) != 0 ||
	    (error = write_value(context, PI_CAL_CENTER, next->center)) != 0 ||
	    (error = write_value(context, PI_CAL_MIN, next->min)) != 0 ||
	    (error = write_value(context, PI_CAL_MAX, next->max)) != 0) { return error; }
	return 0;
}

static inline int
pi_apply_axis(struct pi_calibration *current, const struct pi_calibration *next, int (*flip)(void *),
    int (*write_value)(void *, enum pi_calibration_field, int32_t), void *context)
{
	if (!pi_calibration_valid(current) || !pi_calibration_valid(next)) { return -1; }
	if ((current->min < current->max) != (next->min < next->max)) {
		int error = flip(context);
		if (error != 0) { return error; }
		int32_t swap = current->min;
		current->min = current->max;
		current->max = swap;
	}
	return pi_program_axis(current, next, write_value, context);
}

static inline int32_t
pi_initial_center(int32_t min, int32_t max, int32_t raw)
{
	int32_t low = pi_low(min, max), high = pi_high(min, max);
	int64_t span = (int64_t)high - low;
	return ((int64_t)raw - low) * 3 >= span && ((int64_t)high - raw) * 3 >= span ?
	    raw : low + (high - low) / 2;
}

static inline int32_t
pi_scale(const struct pi_calibration *c, int32_t raw)
{
	int32_t low = pi_low(c->min, c->max), high = pi_high(c->min, c->max);
	if (!pi_calibration_valid(c)) { return 0; }
	if (raw < low) { raw = low; }
	if (raw > high) { raw = high; }
	int64_t delta = (int64_t)raw - c->center;
	if (c->min > c->max) { delta = -delta; }
	if (delta < 0) {
		int64_t span = c->min < c->max ? c->center - c->min : c->min - c->center;
		return (int32_t)(delta * 32768 / span);
	}
	int64_t span = c->min < c->max ? c->max - c->center : c->center - c->max;
	return (int32_t)(delta * 32767 / span);
}

static inline int32_t
pi_scale_trigger(const struct pi_calibration *c, int32_t raw)
{
	return pi_calibration_valid(c) ? (int32_t)(((int64_t)pi_scale(c, raw) + 32768) / 2) : 0;
}

static inline struct pi_calibration
pi_initial_trigger(int32_t min, int32_t max, int32_t raw, int32_t margin)
{
	struct pi_calibration c = { min, 0, max };
	int32_t low = pi_low(min, max), high = pi_high(min, max), half = low + (high - low) / 2;
	int32_t rest = min < max ? raw + margin : raw - margin;
	if (raw >= low && raw <= high && (min < max ? rest < half : rest > half)) { c.min = rest; }
	c.center = c.min + (c.max - c.min) / 2;
	return c;
}

static inline struct pi_calibration
pi_trigger_range(int32_t low, int32_t high, int32_t rest)
{
	int32_t pressed = high - rest >= rest - low ? high : low, margin = (pressed - rest) / 32;
	struct pi_calibration c = { rest + margin, 0, pressed - margin };
	c.center = c.min + (c.max - c.min) / 2;
	return c;
}

static inline int32_t
pi_scale_width(const struct pi_calibration *c, int32_t width)
{
	int32_t span = pi_high(c->min, c->max) - pi_low(c->min, c->max);
	if (span <= 0 || width <= 0) { return 0; }
	int64_t scaled = ((int64_t)width * 65535 + span / 2) / span;
	return scaled > 32767 ? 32767 : (int32_t)scaled;
}

static inline uint32_t
pi_microvolts(uint32_t raw, uint32_t reference)
{
	if (raw > 1023) { raw = 1023; }
	return (uint32_t)(((uint64_t)raw * reference) / 1023);
}

static inline uint64_t
pi_adc_distance(uint32_t a, uint32_t b)
{
	return a > b ? (uint64_t)a - b : (uint64_t)b - a;
}

static inline int
pi_adc_key(int current, uint32_t microvolts, const uint32_t *press, unsigned count, uint32_t release)
{
	if (press == 0 || count == 0) { return -1; }
	if (current < 0 || (unsigned)current >= count) { current = -1; }
	int nearest = -1;
	uint64_t distance = pi_adc_distance(microvolts, release);
	for (unsigned i = 0; i < count; i++) {
		uint64_t next = pi_adc_distance(microvolts, press[i]);
		if (next < distance || (next == distance && (int)i == current)) {
			nearest = (int)i;
			distance = next;
		}
	}
	if (nearest == current) { return current; }
	uint32_t old = current < 0 ? release : press[current];
	uint32_t next = nearest < 0 ? release : press[nearest];
	uint64_t improvement = pi_adc_distance(microvolts, old) - distance;
	return improvement * 10 >= pi_adc_distance(old, next) ? nearest : current;
}

static inline int
pi_is_button(uint32_t code)
{
	return (code >= 0x100 && code <= 0x15f) || (code >= 0x220 && code <= 0x223) ||
	    (code >= 0x2c0 && code <= 0x2e7);
}

#endif
