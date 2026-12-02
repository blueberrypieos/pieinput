/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <limits.h>
#include "fdt_reader.h"

static int
region(size_t offset, size_t size, size_t total)
{
	return offset <= total && size <= total - offset;
}

int
test_fdt_read(struct test_tree *t, const uint8_t *data, size_t length)
{
	memset(t, 0, sizeof(*t));
	if (length < 40 || pi_be32(data) != 0xd00dfeed || pi_be32(data + 4) > length ||
	    pi_be32(data + 4) < 40 || pi_be32(data + 20) < 17 || pi_be32(data + 24) > 17) { return 1; }
	size_t total = pi_be32(data + 4), off = pi_be32(data + 8), strings = pi_be32(data + 12);
	size_t string_size = pi_be32(data + 32), size = pi_be32(data + 36);
	if ((off & 3) || off < 40 || !region(off, size, total) || !region(strings, string_size, total)) { return 2; }
	size_t end = off + size;
	unsigned current = 0, depth = 0;
	while (region(off, 4, end)) {
		uint32_t token = pi_be32(data + off);
		off += 4;
		if (token == 1) {
			if (depth++ == 64 || t->nodes + 1 == TEST_MAX_NODES || (current == 0 && t->nodes != 0)) { return 3; }
			const uint8_t *zero = memchr(data + off, 0, end - off);
			if (zero == NULL) { return 4; }
			unsigned n = ++t->nodes;
			t->node[n].name = (const char *)data + off;
			t->node[n].parent = current;
			if (current) {
				if (t->node[current].last) { t->node[t->node[current].last].next = n; }
				else { t->node[current].first = n; }
				t->node[current].last = n;
			}
			current = n;
			off = ((size_t)(zero - data) + 4) & ~(size_t)3;
		} else if (token == 2) {
			if (current == 0 || depth == 0) { return 5; }
			current = t->node[current].parent;
			depth--;
		} else if (token == 3) {
			if (current == 0 || !region(off, 8, end) || t->props + 1 == TEST_MAX_PROPS) { return 6; }
			size_t len = pi_be32(data + off), name = pi_be32(data + off + 4);
			off += 8;
			if (name >= string_size || memchr(data + strings + name, 0, string_size - name) == NULL ||
			    !region(off, len, end) || len > SIZE_MAX - off - 3) { return 7; }
			const char *key = (const char *)data + strings + name;
			if (test_property(t, current, key) != NULL) { return 8; }
			struct test_prop *p = &t->prop[++t->props];
			p->name = key;
			p->data = data + off;
			p->length = len;
			p->next = t->node[current].props;
			t->node[current].props = t->props;
			off = (off + len + 3) & ~(size_t)3;
		} else if (token == 9) {
			return current == 0 && depth == 0 && t->nodes != 0 ? 0 : 9;
		} else if (token != 4) { return 10; }
	}
	return 11;
}

struct test_prop *
test_property(struct test_tree *t, pi_node n, const char *name)
{
	if (n == 0 || n > t->nodes) { return NULL; }
	for (unsigned i = t->node[n].props; i; i = t->prop[i].next) {
		if (strcmp(t->prop[i].name, name) == 0) { return &t->prop[i]; }
	}
	return NULL;
}

static void
write_le32(uint8_t *p, uint32_t value)
{
	for (unsigned i = 0; i < 4; i++) { p[i] = (uint8_t)(value >> (8 * i)); }
}

static void
write_le64(uint8_t *p, uint64_t value)
{
	write_le32(p, (uint32_t)value);
	write_le32(p + 4, (uint32_t)(value >> 32));
}

static const void *
property(void *context, pi_node n, const char *name, size_t *len)
{
	struct test_tree *t = context;
	*len = 0;
	if (n == 0 || n > t->nodes) { return NULL; }
	struct test_prop *p = test_property(t, n, name);
	if (t->native) {
		struct test_prop *reg = test_property(t, n, "reg");
		if (strcmp(name, "AAPL,phandle") == 0) {
			struct test_prop *ph = test_property(t, n, "phandle");
			write_le32(t->node[n].native_phandle, ph != NULL ? pi_be32(ph->data) : 0x10000U + (unsigned)n);
			*len = 4;
			return t->node[n].native_phandle;
		}
		if (strcmp(name, "fdt,reg") == 0 && reg != NULL && reg->length == 4) {
			*len = reg->length;
			return reg->data;
		}
		if (strcmp(name, "reg") == 0 && reg != NULL && reg->length == 16) {
			uint64_t addr = (uint64_t)pi_be32(reg->data) << 32 | pi_be32(reg->data + 4);
			uint64_t size = (uint64_t)pi_be32(reg->data + 8) << 32 | pi_be32(reg->data + 12);
			write_le64(t->node[n].native_reg, addr - 0xfd000000U);
			write_le64(t->node[n].native_reg + 8, size);
			*len = 16;
			return t->node[n].native_reg;
		}
		if (strcmp(name, "interrupts") == 0 && p != NULL && p->length == 12 && pi_be32(p->data) == 0) {
			write_le32(t->node[n].native_interrupt, pi_be32(p->data + 4) + 32);
			*len = 4;
			return t->node[n].native_interrupt;
		}
	}
	if (p == NULL) { return NULL; }
	*len = p->length;
	return p->data;
}

static pi_node
child(void *context, pi_node n, unsigned index)
{
	struct test_tree *t = context;
	if (n == 0 || n > t->nodes) { return 0; }
	unsigned c = t->node[n].first;
	while (c && index--) { c = t->node[c].next; }
	return c;
}

static pi_node
parent(void *context, pi_node n)
{
	struct test_tree *t = context;
	return n && n <= t->nodes ? t->node[n].parent : 0;
}

static pi_node
find(void *context, uint32_t handle)
{
	struct test_tree *t = context;
	for (unsigned i = 1; i <= t->nodes; i++) {
		struct test_prop *ph = test_property(t, i, "phandle");
		uint32_t value = ph != NULL && ph->length == 4 ? pi_be32(ph->data) : 0x10000U + i;
		if (value == handle && (ph != NULL || t->native)) { return i; }
	}
	return 0;
}

struct pi_dt
test_dt(struct test_tree *t)
{
	struct pi_dt dt = { t, property, child, parent, find, t->native };
	return dt;
}

pi_node
test_find_compatible(struct pi_dt *dt, const char *value, unsigned index)
{
	struct test_tree *t = dt->context;
	for (unsigned n = 1; n <= t->nodes; n++) {
		if (pi_compatible(dt, n, value) && index-- == 0) { return n; }
	}
	return 0;
}
