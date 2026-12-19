/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PIEINPUT_MUX_H
#define PIEINPUT_MUX_H

#include <stdint.h>

#define PI_MUX_NO_WRITER (-1)

struct pi_mux_line {
	uint32_t line;
	int writer;
	int valid, value;
};

struct pi_mux_ops {
	int (*write)(void *context, int writer, uint64_t mask, uint64_t levels);
	int (*set)(void *context, unsigned index, int value);
};

struct pi_mux_write {
	int writer;
	uint64_t mask, levels;
};

static inline unsigned
pi_mux_group(struct pi_mux_line *lines, const uintptr_t *keys, unsigned count, uintptr_t *groups, uint64_t *masks)
{
	unsigned n = 0;
	for (unsigned i = 0; i < count; i++) {
		lines[i].writer = PI_MUX_NO_WRITER;
		if (lines[i].line >= 64) { continue; }
		unsigned g = 0;
		while (g < n && groups[g] != keys[i]) { g++; }
		if (g == n) {
			groups[n] = keys[i];
			masks[n++] = 0;
		}
		masks[g] |= 1ULL << lines[i].line;
		lines[i].writer = (int)g;
	}
	return n;
}

static inline void
pi_mux_drop(struct pi_mux_line *lines, unsigned count, int writer)
{
	for (unsigned i = 0; i < count; i++) {
		if (lines[i].writer == writer) { lines[i].writer = PI_MUX_NO_WRITER; }
	}
}

static inline int
pi_mux_plan(const struct pi_mux_line *lines, const unsigned index[2], const int value[2], const int changed[2],
    struct pi_mux_write plan[2])
{
	int count = 0;
	for (unsigned k = 0; k < 2; k++) {
		if (!changed[k]) { continue; }
		const struct pi_mux_line *pin = &lines[index[k]];
		if (pin->writer < 0 || pin->line >= 64) { return -1; }
		int slot = 0;
		while (slot < count && plan[slot].writer != pin->writer) { slot++; }
		if (slot == count) {
			plan[count].writer = pin->writer;
			plan[count].mask = plan[count].levels = 0;
			count++;
		}
		plan[slot].mask |= 1ULL << pin->line;
		if (value[k]) { plan[slot].levels |= 1ULL << pin->line; }
		else { plan[slot].levels &= ~(1ULL << pin->line); }
	}
	return count;
}

static inline int
pi_mux_select(struct pi_mux_line *lines, unsigned count, const unsigned index[2], const int value[2],
    const struct pi_mux_ops *ops, void *context)
{
	int changed[2];
	for (unsigned k = 0; k < 2; k++) {
		changed[k] = !lines[index[k]].valid || lines[index[k]].value != (value[k] != 0);
	}
	if (!changed[0] && !changed[1]) { return 0; }
	struct pi_mux_write plan[2];
	int writes = pi_mux_plan(lines, index, value, changed, plan);
	int k = 0;
	while (k < writes && ops->write(context, plan[k].writer, plan[k].mask, plan[k].levels) == 0) { k++; }
	if (writes > 0 && k == writes) {
		for (unsigned i = 0; i < 2; i++) {
			if (!changed[i]) { continue; }
			lines[index[i]].value = value[i] != 0;
			lines[index[i]].valid = 1;
		}
		return 0;
	}
	if (writes > 0) { pi_mux_drop(lines, count, plan[k].writer); }
	for (unsigned i = 0; i < 2; i++) {
		if (!changed[i]) { continue; }
		struct pi_mux_line *pin = &lines[index[i]];
		pin->valid = 0;
		int result = ops->set(context, index[i], value[i] != 0);
		if (result != 0) { return result; }
		pin->value = value[i] != 0;
		pin->valid = 1;
	}
	return 0;
}

#endif
