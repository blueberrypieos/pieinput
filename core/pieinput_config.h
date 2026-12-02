/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PIEINPUT_CONFIG_H
#define PIEINPUT_CONFIG_H

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "pieinput_math.h"

static inline int
pi_config_line(const char *line, struct pi_calibration *values, uint8_t *seen, unsigned count)
{
	if (line[0] == '#' || strcmp(line, "\n") == 0) { return 0; }
	if (strncmp(line, "axis", 4) != 0 || line[4] < '0' || line[4] > '9') { return 1; }
	char *end;
	errno = 0;
	unsigned long axis = strtoul(line + 4, &end, 10);
	if (errno || axis >= count || *end != '.') { return 1; }
	const char *field = end + 1, *number;
	unsigned bit;
	int32_t *dest;
	if (strncmp(field, "min=", 4) == 0) { bit = 1; dest = &values[axis].min; number = field + 4; }
	else if (strncmp(field, "center=", 7) == 0) { bit = 2; dest = &values[axis].center; number = field + 7; }
	else if (strncmp(field, "max=", 4) == 0) { bit = 4; dest = &values[axis].max; number = field + 4; }
	else { return 1; }
	if (seen[axis] & bit) { return 1; }
	errno = 0;
	long value = strtol(number, &end, 10);
	if (errno || end == number || value < INT32_MIN || value > INT32_MAX || strcmp(end, "\n") != 0) { return 1; }
	*dest = (int32_t)value;
	seen[axis] |= bit;
	return 0;
}

static inline int
pi_board_line(const char *line, int32_t *invert, uint8_t *seen, unsigned count)
{
	if (line[0] == '#' || strcmp(line, "\n") == 0) { return 0; }
	if (strncmp(line, "axis", 4) != 0 || line[4] < '0' || line[4] > '9') { return 1; }
	char *end;
	errno = 0;
	unsigned long axis = strtoul(line + 4, &end, 10);
	if (errno || axis >= count || strncmp(end, ".invert=", 8) != 0 || seen[axis]) { return 1; }
	if ((end[8] != '0' && end[8] != '1') || strcmp(end + 9, "\n") != 0) { return 1; }
	invert[axis] = end[8] - '0';
	seen[axis] = 1;
	return 0;
}

static inline int
pi_config_complete(const struct pi_calibration *values, const uint8_t *seen, unsigned count)
{
	if (count == 0) { return 0; }
	for (unsigned i = 0; i < count; i++) {
		if (seen[i] != 7 || !pi_calibration_valid(&values[i])) { return 0; }
	}
	return 1;
}

#endif
