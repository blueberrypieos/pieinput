/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PIEINPUT_STATE_H
#define PIEINPUT_STATE_H

#include <stdint.h>

struct pi_debounce {
	uint64_t deadline, sequence;
};

static inline void
pi_edge(struct pi_debounce *state, uint64_t now, uint64_t interval)
{
	state->deadline = now + (interval != 0 ? interval : 1);
	state->sequence++;
}

static inline int
pi_debounce_complete(struct pi_debounce *state, struct pi_debounce snapshot, uint64_t now)
{
	if (snapshot.deadline == 0 || snapshot.deadline > now || snapshot.sequence != state->sequence ||
	    snapshot.deadline != state->deadline) { return 0; }
	state->deadline = 0;
	return 1;
}

enum pi_control {
	PI_UP = 1U << 0, PI_DOWN = 1U << 1, PI_LEFT = 1U << 2, PI_RIGHT = 1U << 3,
	PI_A = 1U << 4, PI_B = 1U << 5, PI_START = 1U << 6, PI_SELECT = 1U << 7
};

enum pi_console_key {
	PI_CON_UP = 1U << 0, PI_CON_DOWN = 1U << 1, PI_CON_LEFT = 1U << 2, PI_CON_RIGHT = 1U << 3,
	PI_CON_ENTER = 1U << 4, PI_CON_BACKSPACE = 1U << 5, PI_CON_TAB = 1U << 6,
	PI_CON_CTRL = 1U << 7, PI_CON_C = 1U << 8
};

static inline uint32_t
pi_console_mask(uint32_t controls, int grabbed)
{
	if (grabbed) { return 0; }
	uint32_t result = controls & (PI_UP | PI_DOWN | PI_LEFT | PI_RIGHT);
	if (controls & PI_B) { result |= PI_CON_BACKSPACE; }
	if (controls & PI_START) { result |= PI_CON_TAB; }
	if (controls & PI_A) {
		result |= controls & PI_SELECT ? PI_CON_CTRL | PI_CON_C : PI_CON_ENTER;
	}
	return result;
}

#endif
