/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PIEINPUT_AW20036_H
#define PIEINPUT_AW20036_H

#include <stdint.h>

#define PI_AW_LEDS 36
#define PI_AW_MAX_DIMMER 0x80

enum {
	PI_AW_PAGE = 0xf0, PI_AW_CONTROL = 0xc0, PI_AW_COLOURS = 0xc1, PI_AW_DIMMERS = 0xc2,
	PI_AW_ID = 0x00, PI_AW_ID_VALUE = 0x18,
	PI_AW_SLEEP = 0x01, PI_AW_ASLEEP = 0x80,
	PI_AW_RESET = 0x02,
	PI_AW_CURRENT = 0x03, PI_AW_CURRENT_STEP = 1 << 4, PI_AW_ENABLE = 1 << 3,
	PI_AW_ROWS = 0x80, PI_AW_ALL_ROWS = 2
};

struct pi_aw_ops {
	int (*read)(void *, uint8_t reg, uint8_t *);
	int (*write)(void *, uint8_t reg, uint8_t);
	void (*pause)(void *, unsigned us);
};

static inline int
pi_aw_fill(const struct pi_aw_ops *ops, void *context, uint8_t page, const uint8_t value[3])
{
	int error = ops->write(context, PI_AW_PAGE, page);
	for (unsigned i = 0; i < PI_AW_LEDS && error == 0; i++) { error = ops->write(context, (uint8_t)i, value[i % 3]); }
	return error;
}

static inline int
pi_aw_show(const struct pi_aw_ops *ops, void *context, uint32_t colour, uint8_t dimmer)
{
	if (dimmer > PI_AW_MAX_DIMMER) { dimmer = PI_AW_MAX_DIMMER; }
	const uint8_t parts[3] = { (uint8_t)(colour >> 2 & 63), (uint8_t)(colour >> 10 & 63), (uint8_t)(colour >> 18 & 63) };
	const uint8_t dimmers[3] = { dimmer, dimmer, dimmer };
	int dark = dimmer == 0 || (parts[0] | parts[1] | parts[2]) == 0, error = 0;
	error = pi_aw_fill(ops, context, PI_AW_DIMMERS, dimmers);
	if (error == 0) { error = pi_aw_fill(ops, context, PI_AW_COLOURS, parts); }
	if (error == 0) { error = ops->write(context, PI_AW_PAGE, PI_AW_CONTROL); }
	if (error == 0) { error = ops->write(context, PI_AW_SLEEP, dark ? PI_AW_ASLEEP : 0); }
	return error;
}

static inline int
pi_aw_begin(const struct pi_aw_ops *ops, void *context)
{
	uint8_t id;
	int error = ops->write(context, PI_AW_PAGE, PI_AW_CONTROL);
	if (error == 0) { error = ops->read(context, PI_AW_ID, &id); }
	if (error != 0) { return error; }
	if (id != PI_AW_ID_VALUE) { return 1; }
	error = ops->write(context, PI_AW_RESET, 1);
	ops->pause(context, 2500);
	if (error == 0) { error = ops->write(context, PI_AW_PAGE, PI_AW_CONTROL); }
	if (error == 0) { error = ops->write(context, PI_AW_SLEEP, PI_AW_ASLEEP); }
	if (error == 0) { error = ops->write(context, PI_AW_CURRENT, PI_AW_CURRENT_STEP | PI_AW_ENABLE); }
	if (error == 0) { error = ops->write(context, PI_AW_ROWS, PI_AW_ALL_ROWS); }
	return error != 0 ? error : pi_aw_show(ops, context, 0, 0);
}

#endif
