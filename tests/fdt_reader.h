/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PI_TEST_FDT_READER_H
#define PI_TEST_FDT_READER_H

#include "../core/pieinput_dt.h"

#define TEST_MAX_NODES 2048
#define TEST_MAX_PROPS 16384

struct test_prop {
	const char *name;
	const uint8_t *data;
	size_t length;
	unsigned next;
};

struct test_node {
	const char *name;
	unsigned parent, first, last, next, props;
	uint8_t native_phandle[4], native_reg[16], native_interrupt[4];
};

struct test_tree {
	unsigned nodes, props;
	int native;
	struct test_node node[TEST_MAX_NODES];
	struct test_prop prop[TEST_MAX_PROPS];
};

int test_fdt_read(struct test_tree *, const uint8_t *, size_t);
struct pi_dt test_dt(struct test_tree *);
pi_node test_find_compatible(struct pi_dt *, const char *, unsigned);
struct test_prop *test_property(struct test_tree *, pi_node, const char *);

#endif
