/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PI_TOOLS_COMMON_H
#define PI_TOOLS_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include "../core/pieinput_ids.h"
#include "../core/pieinput_math.h"

#define PI_TOOL_MAX_AXES 16
#define PI_BITS(n) (((n) + 7) / 8)

int pi_bit(const uint8_t *, unsigned);
int pi_open_device(unsigned);
int pi_open_named(const char *);
int pi_list_devices(void);
uint64_t pi_now_ms(void);
int pi_read_raw(int32_t *, unsigned *);
int pi_read_calibration(struct pi_calibration *, unsigned);
int pi_read_flats(int32_t *, unsigned);
int pi_write_axis(unsigned, const char *, int32_t);
int pi_apply_calibration(const struct pi_calibration *, unsigned);
int pi_read_invert(unsigned, int32_t *);
int pi_set_invert(unsigned, int32_t);
int pi_read_trigger(unsigned, int32_t *);
int pi_board_target(char *, size_t);
const char *pi_key_name(unsigned);
const char *pi_axis_name(unsigned);

#endif
