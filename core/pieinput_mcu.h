/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PIEINPUT_MCU_H
#define PIEINPUT_MCU_H

#include <stdint.h>

#define PI_MCU_CHANNELS 6
#define PI_MCU_BUTTONS 16
#define PI_MCU_RAW_MAX 4095

enum {
	PI_MCU_GET_BUTTONS = 1,
	PI_MCU_GET_AXES = 2,
	PI_MCU_SET_INTERVAL = 8,
	PI_MCU_RUN = 9,
	PI_MCU_HELLO = 14,

	PI_MCU_INTERVAL_MS = 2,
	PI_MCU_ANSWER_US = 200,
	PI_MCU_WORD_US = 100,
	PI_MCU_TRIES = 3
};

struct pi_mcu_ops {
	int (*write)(void *, uint16_t);
	int (*read)(void *, uint16_t *);
	void (*pause)(void *, unsigned us);
};

static inline int
pi_mcu_ask(const struct pi_mcu_ops *ops, void *context, uint16_t command, uint16_t *answer, unsigned count)
{
	int error = ops->write(context, command);
	ops->pause(context, PI_MCU_ANSWER_US);
	for (unsigned i = 0; i < count && error == 0; i++) {
		error = ops->read(context, &answer[i]);
		ops->pause(context, PI_MCU_WORD_US);
	}
	return error;
}

static inline int
pi_mcu_buttons(const struct pi_mcu_ops *ops, void *context, uint16_t *buttons)
{
	uint16_t value = 0;
	if (pi_mcu_ask(ops, context, PI_MCU_GET_BUTTONS, &value, 1) != 0) { return -1; }
	if (value == 0xffff) { return 0; }
	*buttons = value;
	return 1;
}

static inline int
pi_mcu_axes(const struct pi_mcu_ops *ops, void *context, uint16_t axes[PI_MCU_CHANNELS], unsigned *known)
{
	uint16_t values[PI_MCU_CHANNELS] = { 0 };
	if (pi_mcu_ask(ops, context, PI_MCU_GET_AXES, values, PI_MCU_CHANNELS) != 0) { return -1; }
	int sense = 0;
	for (unsigned i = 0; i < PI_MCU_CHANNELS; i++) { sense |= values[i] != 0 && values[i] <= PI_MCU_RAW_MAX; }
	if (!sense) { return 0; }
	for (unsigned i = 0; i < PI_MCU_CHANNELS; i++) {
		if (values[i] > PI_MCU_RAW_MAX) { continue; }
		axes[i] = values[i];
		*known |= 1U << i;
	}
	return values[0] == 0 ? 2 : 1;
}

static inline int
pi_mcu_begin(const struct pi_mcu_ops *ops, void *context)
{
	uint16_t hello = 0;
	if (pi_mcu_ask(ops, context, PI_MCU_HELLO, &hello, 1) != 0) { return -1; }
	if (hello != 1) { return 0; }
	static const uint16_t words[] = { PI_MCU_SET_INTERVAL, PI_MCU_INTERVAL_MS, PI_MCU_RUN };
	for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
		if (ops->write(context, words[i]) != 0) { return -1; }
		ops->pause(context, PI_MCU_ANSWER_US);
	}
	return 1;
}

#endif
