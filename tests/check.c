/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <stdio.h>
#include <stdlib.h>
#include "fdt_reader.h"
#include "../core/pieinput_math.h"
#include "../core/pieinput_state.h"
#include "../core/pieinput_config.h"

enum { FAIL_MATH = 10, FAIL_KEYS = 20, FAIL_FDT = 30, FAIL_DT = 40, FAIL_NATIVE = 50, FAIL_STATE = 60, FAIL_CONFIG = 70, FAIL_CAL = 80 };

#define CHECK(test, kind) do { if (!(test)) { \
	fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #test); return kind; \
} } while (0)

static int
math_test(void)
{
	struct pi_calibration normal = { 15, 519, 1023 }, inverted = { 1023, 519, 15 };
	CHECK(pi_scale(&normal, 15) == -32768 && pi_scale(&normal, 519) == 0 && pi_scale(&normal, 1023) == 32767, FAIL_MATH);
	CHECK(pi_scale(&inverted, 15) == 32767 && pi_scale(&inverted, 519) == 0 && pi_scale(&inverted, 1023) == -32768, FAIL_MATH);
	CHECK(pi_initial_center(15, 1023, 600) == 600 && pi_initial_center(1023, 15, 600) == 600, FAIL_MATH);
	CHECK(pi_initial_center(15, 1023, 0) == 519 && pi_initial_center(1023, 15, 1023) == 519, FAIL_MATH);
	CHECK(pi_initial_center(15, 1023, 351) == 351 && pi_initial_center(15, 1023, 687) == 687, FAIL_MATH);
	CHECK(pi_initial_center(0, 1000, 333) == 500 && pi_initial_center(1000, 0, 334) == 334, FAIL_MATH);
	CHECK(pi_scale_width(&normal, 32) == 2080 && pi_scale_width(&inverted, 32) == 2080, FAIL_MATH);
	CHECK(pi_scale_width(&normal, 0) == 0 && pi_scale_width(&normal, 100000) == 32767, FAIL_MATH);
	for (int32_t center = 16; center <= 1022; center += 17) {
		normal.center = inverted.center = center;
		int32_t last = -32768, inv_last = 32767;
		for (int32_t raw = -2; raw <= 1026; raw++) {
			int32_t v = pi_scale(&normal, raw), inv = pi_scale(&inverted, raw);
			CHECK(v >= last && inv <= inv_last && v >= -32768 && v <= 32767 && inv >= -32768 && inv <= 32767, FAIL_MATH);
			last = v;
			inv_last = inv;
		}
		CHECK(pi_scale(&normal, center) == 0 && pi_scale(&inverted, center) == 0, FAIL_MATH);
		CHECK(pi_scale(&normal, -999) == -32768 && pi_scale(&normal, 9999) == 32767, FAIL_MATH);
	}
	normal.center = normal.min;
	CHECK(!pi_calibration_valid(&normal) && pi_scale(&normal, 10) == 0, FAIL_MATH);
	normal.center = 500;
	normal.max = normal.min;
	CHECK(!pi_calibration_valid(&normal), FAIL_MATH);
	puts("math: endpoints, centre fallback, middle-third boundaries, inverted ranges, monotonicity, clamping, flat/fuzz scaling and invalid calibration: passed");
	return 0;
}

static int
keys_test(void)
{
	CHECK(pi_microvolts(0, 1800000) == 0 && pi_microvolts(1023, 1800000) == 1800000, FAIL_KEYS);
	CHECK(pi_microvolts(1024, 1800000) == 1800000 && pi_microvolts(1, 1800000) == 1759, FAIL_KEYS);
	const uint32_t press[] = { 1750 };
	for (uint32_t raw = 1; raw <= 3; raw++) {
		CHECK(pi_adc_key(-1, pi_microvolts(raw, 1800000), press, 1, 1800000) == 0, FAIL_KEYS);
	}
	for (uint32_t raw = 1015; raw <= 1022; raw++) {
		CHECK(pi_adc_key(0, pi_microvolts(raw, 1800000), press, 1, 1800000) == -1, FAIL_KEYS);
	}
	CHECK(pi_adc_key(-1, 810963, press, 1, 1800000) == -1, FAIL_KEYS);
	CHECK(pi_adc_key(-1, 810962, press, 1, 1800000) == 0, FAIL_KEYS);
	CHECK(pi_adc_key(0, 990787, press, 1, 1800000) == 0, FAIL_KEYS);
	CHECK(pi_adc_key(0, 990788, press, 1, 1800000) == -1, FAIL_KEYS);
	CHECK(pi_adc_key(-1, 900875, press, 1, 1800000) == -1 &&
	    pi_adc_key(0, 900875, press, 1, 1800000) == 0, FAIL_KEYS);
	int state = 0, changes = 0;
	for (uint32_t raw = 0; raw <= 1023; raw++) {
		int next = pi_adc_key(state, pi_microvolts(raw, 1800000), press, 1, 1800000);
		changes += next != state;
		state = next;
		CHECK(state == (raw < 564 ? 0 : -1), FAIL_KEYS);
	}
	CHECK(changes == 1, FAIL_KEYS);
	changes = 0;
	for (int raw = 1023; raw >= 0; raw--) {
		int next = pi_adc_key(state, pi_microvolts((uint32_t)raw, 1800000), press, 1, 1800000);
		changes += next != state;
		state = next;
		CHECK(state == (raw > 460 ? -1 : 0), FAIL_KEYS);
	}
	CHECK(changes == 1, FAIL_KEYS);
	const uint32_t ladder[] = { 1200000, 200000, 700000 };
	CHECK(pi_adc_key(-1, 200000, ladder, 3, 1800000) == 1, FAIL_KEYS);
	CHECK(pi_adc_key(1, 474999, ladder, 3, 1800000) == 1 &&
	    pi_adc_key(1, 475000, ladder, 3, 1800000) == 2, FAIL_KEYS);
	CHECK(pi_adc_key(2, 425000, ladder, 3, 1800000) == 1 &&
	    pi_adc_key(2, 425001, ladder, 3, 1800000) == 2, FAIL_KEYS);
	CHECK(pi_adc_key(2, 974999, ladder, 3, 1800000) == 2 &&
	    pi_adc_key(2, 975000, ladder, 3, 1800000) == 0, FAIL_KEYS);
	CHECK(pi_adc_key(0, 1530000, ladder, 3, 1800000) == -1 &&
	    pi_adc_key(-1, 1470000, ladder, 3, 1800000) == 0, FAIL_KEYS);
	CHECK(pi_adc_key(-1, 200000, ladder, 3, 0) == 1 &&
	    pi_adc_key(1, 0, ladder, 3, 0) == -1, FAIL_KEYS);
	const uint32_t limits[] = { 0, UINT32_MAX };
	CHECK(pi_adc_key(-1, 0, limits, 2, UINT32_MAX - 1) == 0 &&
	    pi_adc_key(0, UINT32_MAX, limits, 2, UINT32_MAX - 1) == 1, FAIL_KEYS);
	CHECK(pi_adc_key(99, 1800000, press, 1, 1800000) == -1 &&
	    pi_adc_key(-1, 0, NULL, 0, 1800000) == -1, FAIL_KEYS);
	CHECK(pi_is_button(0x130) && pi_is_button(0x221) && !pi_is_button(0x72) && !pi_is_button(0x230), FAIL_KEYS);
	puts("adc-keys: nearest threshold, raw 1-3 pressed and 1015-1022 released, 5-percent midpoint hysteresis, full sweeps, unsorted multiple keys, zero-volt keyup and overflow limits: passed");
	return 0;
}

static int
state_test(void)
{
	struct pi_debounce d = { 0, 0 };
	pi_edge(&d, 100, 5);
	struct pi_debounce reading = d;
	CHECK(!pi_debounce_complete(&d, reading, 104), FAIL_STATE);
	pi_edge(&d, 103, 5);
	CHECK(!pi_debounce_complete(&d, reading, 110) && d.deadline == 108, FAIL_STATE);
	reading = d;
	CHECK(pi_debounce_complete(&d, reading, 108) && d.deadline == 0, FAIL_STATE);
	CHECK(!pi_debounce_complete(&d, reading, 109), FAIL_STATE);
	pi_edge(&d, 110, 0);
	CHECK(d.deadline == 111, FAIL_STATE);
	CHECK(pi_console_mask(PI_UP | PI_A | PI_B | PI_START, 0) ==
	    (PI_CON_UP | PI_CON_ENTER | PI_CON_BACKSPACE | PI_CON_TAB), FAIL_STATE);
	CHECK(pi_console_mask(PI_A | PI_SELECT, 0) == (PI_CON_CTRL | PI_CON_C), FAIL_STATE);
	CHECK(pi_console_mask(PI_SELECT, 0) == 0 && pi_console_mask(0xff, 1) == 0, FAIL_STATE);
	puts("state: debounce deadlines extend, stale reads cannot commit, zero-delay edges defer, console chord and grab suppression: passed");
	return 0;
}

static int
config_test(void)
{
	struct pi_calibration values[2] = { { 0, 0, 0 }, { 0, 0, 0 } };
	uint8_t seen[2] = { 0, 0 };
	CHECK(!pi_config_complete(values, seen, 2), FAIL_CONFIG);
	CHECK(!pi_config_line("axis0.min=1023\n", values, seen, 2), FAIL_CONFIG);
	CHECK(!pi_config_line("axis0.center=519\n", values, seen, 2), FAIL_CONFIG);
	CHECK(!pi_config_line("axis0.max=15\n", values, seen, 2), FAIL_CONFIG);
	CHECK(pi_config_line("axis0.flat=32\n", values, seen, 2), FAIL_CONFIG);
	CHECK(pi_config_complete(values, seen, 1) && !pi_config_complete(values, seen, 2), FAIL_CONFIG);
	CHECK(pi_config_line("axis0.min=1000\n", values, seen, 2), FAIL_CONFIG);
	CHECK(pi_config_line("axis1.min=99999999999999999999999999999\n", values, seen, 2), FAIL_CONFIG);
	CHECK(pi_config_line("axis2.min=0\n", values, seen, 2), FAIL_CONFIG);
	CHECK(pi_config_line("axis-1.min=0\n", values, seen, 2), FAIL_CONFIG);
	CHECK(pi_config_line("axis1.missing=0\n", values, seen, 2), FAIL_CONFIG);
	CHECK(pi_config_line("axis1.min=1 trailing\n", values, seen, 2), FAIL_CONFIG);
	CHECK(!pi_config_line("axis1.min=0\n", values, seen, 2), FAIL_CONFIG);
	CHECK(!pi_config_line("axis1.max=1023\n", values, seen, 2), FAIL_CONFIG);
	CHECK(!pi_config_line("axis1.center=500\n", values, seen, 2), FAIL_CONFIG);
	CHECK(pi_config_line("axis1.flat=0\n", values, seen, 2), FAIL_CONFIG);
	CHECK(pi_config_complete(values, seen, 2), FAIL_CONFIG);
	CHECK(pi_config_line("axis0.invert=1\n", values, seen, 2), FAIL_CONFIG);
	int32_t invert[4] = { -1, -1, -1, -1 };
	uint8_t board[4] = { 0, 0, 0, 0 };
	CHECK(!pi_board_line("# board\n", invert, board, 4) && !pi_board_line("\n", invert, board, 4), FAIL_CONFIG);
	CHECK(!pi_board_line("axis2.invert=1\n", invert, board, 4), FAIL_CONFIG);
	CHECK(!pi_board_line("axis3.invert=0\n", invert, board, 4), FAIL_CONFIG);
	CHECK(invert[2] == 1 && invert[3] == 0 && board[2] && board[3] && !board[0] && !board[1], FAIL_CONFIG);
	CHECK(pi_board_line("axis2.invert=0\n", invert, board, 4), FAIL_CONFIG);
	CHECK(pi_board_line("axis4.invert=1\n", invert, board, 4), FAIL_CONFIG);
	CHECK(pi_board_line("axis0.invert=2\n", invert, board, 4), FAIL_CONFIG);
	CHECK(pi_board_line("axis0.invert=1 \n", invert, board, 4), FAIL_CONFIG);
	CHECK(pi_board_line("axis0.invert=\n", invert, board, 4), FAIL_CONFIG);
	CHECK(pi_board_line("axis0.min=15\n", invert, board, 4), FAIL_CONFIG);
	CHECK(invert[0] == -1 && !board[0], FAIL_CONFIG);
	FILE *rg = fopen(SOURCE_DIR "/boards/anbernic,rg353v.conf", "r");
	CHECK(rg != NULL, FAIL_CONFIG);
	int32_t rg_invert[4] = { 0, 0, 0, 0 };
	uint8_t rg_seen[4] = { 0, 0, 0, 0 };
	char line[256];
	int rg_bad = 0;
	while (fgets(line, sizeof(line), rg) != NULL) { rg_bad |= pi_board_line(line, rg_invert, rg_seen, 4); }
	fclose(rg);
	CHECK(!rg_bad && !rg_seen[0] && !rg_seen[1] && rg_seen[2] && rg_seen[3] && rg_invert[2] == 1 && rg_invert[3] == 1, FAIL_CONFIG);
	puts("configuration: inverted calibration round trip; incomplete, duplicate, unknown, flat, invert, overflowing and trailing fields rejected; board directions parsed, RG353V inverts both Y axes: passed");
	return 0;
}

struct test_writer { struct pi_calibration current; int calls, fail_at, invalid; };

static int
calibration_writer(void *context, enum pi_calibration_field field, int32_t value)
{
	struct test_writer *w = context;
	if (++w->calls == w->fail_at) { return 123; }
	struct pi_calibration next = w->current;
	switch (field) {
	case PI_CAL_MIN: next.min = value; break;
	case PI_CAL_CENTER: next.center = value; break;
	case PI_CAL_MAX: next.max = value; break;
	}
	if (!pi_calibration_valid(&next)) { w->invalid++; return 124; }
	w->current = next;
	return 0;
}

struct test_kernel { struct pi_calibration cal; int invert, calls, fail_at, invalid; };

static int
kernel_write(void *context, enum pi_calibration_field field, int32_t value)
{
	struct test_kernel *k = context;
	if (++k->calls == k->fail_at) { return 123; }
	struct pi_calibration next = k->cal;
	switch (field) {
	case PI_CAL_MIN: next.min = value; break;
	case PI_CAL_CENTER: next.center = value; break;
	case PI_CAL_MAX: next.max = value; break;
	}
	if (!pi_calibration_valid(&next) || (next.min < next.max) != (k->cal.min < k->cal.max)) { k->invalid++; return 124; }
	k->cal = next;
	return 0;
}

static int
kernel_flip(void *context)
{
	struct test_kernel *k = context;
	if (++k->calls == k->fail_at) { return 125; }
	int32_t swap = k->cal.min;
	k->cal.min = k->cal.max;
	k->cal.max = swap;
	k->invert = !k->invert;
	return 0;
}

static int
same_calibration(const struct pi_calibration *a, const struct pi_calibration *b)
{
	return a->min == b->min && a->center == b->center && a->max == b->max;
}

static int
direction_test(void)
{
	const struct pi_calibration tree = { 15, 519, 1023 }, flipped = { 1010, 520, 20 };
	struct test_kernel k = { tree, 0, 0, 0, 0 };
	struct pi_calibration current = k.cal;
	CHECK(pi_apply_axis(&current, &flipped, kernel_flip, kernel_write, &k) == 0, FAIL_CAL);
	CHECK(same_calibration(&k.cal, &flipped) && k.invert == 1 && k.invalid == 0 && k.calls == 6, FAIL_CAL);
	current = k.cal;
	CHECK(pi_apply_axis(&current, &tree, kernel_flip, kernel_write, &k) == 0, FAIL_CAL);
	CHECK(same_calibration(&k.cal, &tree) && k.invert == 0 && k.invalid == 0, FAIL_CAL);
	current = k.cal;
	k.calls = 0;
	CHECK(pi_apply_axis(&current, &tree, kernel_flip, kernel_write, &k) == 0 && k.invert == 0 && k.calls == 5, FAIL_CAL);
	for (int fail = 1; fail <= 6; fail++) {
		k = (struct test_kernel){ tree, 0, 0, fail, 0 };
		current = k.cal;
		CHECK(pi_apply_axis(&current, &flipped, kernel_flip, kernel_write, &k) != 0 && k.calls == fail, FAIL_CAL);
		k.fail_at = 0;
		current = k.cal;
		CHECK(pi_apply_axis(&current, &tree, kernel_flip, kernel_write, &k) == 0, FAIL_CAL);
		CHECK(same_calibration(&k.cal, &tree) && k.invert == 0 && k.invalid == 0, FAIL_CAL);
	}
	struct pi_calibration bad = { 15, 10, 1023 };
	k = (struct test_kernel){ tree, 0, 0, 0, 0 };
	current = k.cal;
	CHECK(pi_apply_axis(&current, &bad, kernel_flip, kernel_write, &k) != 0 && k.calls == 0, FAIL_CAL);
	puts("direction: flips through invert before programming, back again, no flip when directions match, restore after a failure at every write, invalid targets untouched: passed");
	return 0;
}

static int
calibration_write_test(void)
{
	struct pi_calibration old = { 0, 20, 30 }, next = { 50, 500, 900 };
	struct test_writer w = { old, 0, 0, 0 };
	CHECK(pi_program_axis(&w.current, &next, calibration_writer, &w) == 0 && w.calls == 5 && w.invalid == 0 &&
	    w.current.min == 50 && w.current.center == 500 && w.current.max == 900, FAIL_CAL);
	struct pi_calibration inv_old = { 1023, 519, 15 }, inv_next = { 1000, 400, 30 };
	w = (struct test_writer){ inv_old, 0, 0, 0 };
	CHECK(pi_program_axis(&w.current, &inv_next, calibration_writer, &w) == 0 && w.calls == 5 && w.invalid == 0, FAIL_CAL);
	w = (struct test_writer){ old, 0, 5, 0 };
	CHECK(pi_program_axis(&w.current, &next, calibration_writer, &w) == 123 && w.calls == 5 && w.invalid == 0, FAIL_CAL);
	w.fail_at = 0;
	CHECK(pi_program_axis(&w.current, &old, calibration_writer, &w) == 0 && w.invalid == 0 &&
	    w.current.min == old.min && w.current.center == old.center && w.current.max == old.max, FAIL_CAL);
	w = (struct test_writer){ old, 0, 0, 0 };
	CHECK(pi_program_axis(&w.current, &inv_next, calibration_writer, &w) != 0 && w.calls == 0, FAIL_CAL);
	puts("calibration writes: every intermediate range remains valid, inverted direction preserved, failures stop writes and old calibration can be restored: passed");
	return 0;
}

static int
dt_test(struct test_tree *tree)
{
	struct pi_dt dt = test_dt(tree);
	int kind = tree->native ? FAIL_NATIVE : FAIL_DT;
	pi_node keys = test_find_compatible(&dt, "gpio-keys", 0), vol = test_find_compatible(&dt, "gpio-keys", 1);
	CHECK(keys && vol && !test_find_compatible(&dt, "gpio-keys", 2), kind);
	struct pi_gpio_keys g;
	CHECK(pi_parse_gpio_keys(&dt, keys, &g) == 0 && g.count == 16 && !g.autorepeat, kind);
	const uint32_t codes[] = { 0x130, 0x221, 0x136, 0x138, 0x13a, 0x13b, 0x220, 0x133,
	    0x131, 0x222, 0x223, 0x13d, 0x13e, 0x134, 0x137, 0x139 };
	const uint32_t pins[] = { 19, 4, 9, 10, 14, 13, 3, 16, 18, 6, 5, 1, 2, 17, 11, 12 };
	for (unsigned i = 0; i < 16; i++) {
		CHECK(g.buttons[i].code == codes[i] && pi_be32(g.buttons[i].cells + 4) == pins[i] &&
		    pi_be32(g.buttons[i].cells + 8) == 1 && g.buttons[i].debounce_ms == 5, kind);
		pi_node bank = dt.find(dt.context, pi_be32(g.buttons[i].cells));
		CHECK(pi_compatible(&dt, bank, "rockchip,gpio-bank"), kind);
	}
	CHECK(pi_parse_gpio_keys(&dt, vol, &g) == 0 && g.count == 2 && g.autorepeat, kind);
	CHECK(g.buttons[0].code == 0x72 && pi_be32(g.buttons[0].cells + 4) == 8 &&
	    g.buttons[1].code == 0x73 && pi_be32(g.buttons[1].cells + 4) == 7, kind);
	struct pi_adc_keys a;
	pi_node adc_keys = test_find_compatible(&dt, "adc-keys", 0);
	CHECK(pi_parse_adc_keys(&dt, adc_keys, &a) == 0 && a.count == 1, kind);
	CHECK(a.channel == 0 && a.reference_uv == 1800000 && a.release_uv == 1800000 && a.poll_ms == 60 &&
	    a.buttons[0].code == 0x13c && a.buttons[0].press_uv == 1750, kind);
	struct pi_joystick j;
	pi_node joy = test_find_compatible(&dt, "adc-joystick", 0);
	unsigned children[4], current = tree->node[joy].first;
	for (unsigned i = 0; i < 4; i++) { CHECK(current != 0, kind); children[i] = current; current = tree->node[current].next; }
	CHECK(current == 0, kind);
	tree->node[joy].first = children[3];
	for (unsigned i = 4; i-- > 0;) { tree->node[children[i]].next = i != 0 ? children[i - 1] : 0; }
	CHECK(pi_parse_joystick(&dt, joy, &j) == 0 && j.count == 4, kind);
	tree->node[joy].first = children[0];
	for (unsigned i = 0; i < 4; i++) { tree->node[children[i]].next = i + 1 < 4 ? children[i + 1] : 0; }
	const uint32_t axes[] = { 0, 3, 1, 4 };
	for (unsigned i = 0; i < 4; i++) {
		CHECK(j.axes[i].index == i && j.axes[i].code == axes[i] && j.axes[i].flat == 32 && j.axes[i].fuzz == 32, kind);
		CHECK(j.axes[i].min == (i == 0 || i == 3 ? 1023U : 15U) &&
		    j.axes[i].max == (i == 0 || i == 3 ? 15U : 1023U), kind);
		struct pi_adc_route *r = &j.axes[i].route;
		CHECK(r->adc == a.adc && r->channel == 3 && r->mux_channel == i && r->settle_us == 100 &&
		    r->reference_uv == 1800000, kind);
		CHECK(pi_be32(r->mux_cells + 4) == 14 && pi_be32(r->mux_cells + 16) == 15 &&
		    pi_be32(r->mux_cells + 8) == 1 && pi_be32(r->mux_cells + 20) == 1, kind);
		CHECK(pi_compatible(&dt, r->mux_node, "io-channel-mux") &&
		    pi_compatible(&dt, r->gpio_mux_node, "gpio-mux"), kind);
	}
	struct test_prop *settle = test_property(tree, j.axes[0].route.mux_node, "settle-time-us");
	const char *saved_name = settle->name;
	settle->name = "unused-settle-time";
	CHECK(pi_parse_joystick(&dt, joy, &j) == 0, kind);
	for (unsigned i = 0; i < 4; i++) { CHECK(j.axes[i].route.settle_us == 50, kind); }
	settle->name = saved_name;
	static const uint8_t zero[] = { 0, 0, 0, 0 };
	const uint8_t *saved_data = settle->data;
	settle->data = zero;
	CHECK(pi_parse_joystick(&dt, joy, &j) == 0, kind);
	for (unsigned i = 0; i < 4; i++) { CHECK(j.axes[i].route.settle_us == 0, kind); }
	settle->data = saved_data;
	CHECK(pi_parse_joystick(&dt, joy, &j) == 0 && j.axes[0].route.settle_us == 100, kind);
	struct test_prop *keyup = test_property(tree, adc_keys, "keyup-threshold-microvolt");
	saved_data = keyup->data;
	keyup->data = zero;
	CHECK(pi_parse_adc_keys(&dt, adc_keys, &a) == 0 && a.release_uv == 0, kind);
	keyup->data = saved_data;
	CHECK(pi_parse_adc_keys(&dt, adc_keys, &a) == 0 && a.release_uv == 1800000, kind);
	struct pi_saradc sar;
	CHECK(pi_parse_saradc(&dt, dt.find(dt.context, a.adc), &sar) == 0, kind);
	CHECK(sar.address == (tree->native ? 0x01720000ULL : 0xfe720000ULL) && sar.size == 0x100 &&
	    sar.reference_uv == 1800000 && sar.interrupt_id == 125 && sar.clock_id[0] == 275 &&
	    sar.clock_id[1] == 274 && sar.reset_id == 384, kind);
	struct test_prop *p = test_property(tree, tree->node[keys].first, "gpios");
	size_t saved = p->length;
	p->length = 8;
	CHECK(pi_parse_gpio_keys(&dt, keys, &g) == PI_DT_PROPERTY, kind);
	p->length = saved;
	uint32_t pinhandle;
	CHECK(pi_cell(&dt, test_find_compatible(&dt, "adc-joystick", 0), "pinctrl-0", &pinhandle), kind);
	pi_node pincfg = dt.find(dt.context, pinhandle);
	size_t pinlen;
	const uint8_t *pinbytes = pi_property(&dt, pincfg, "rockchip,pins", &pinlen);
	CHECK(pinbytes && pinlen == 16 && pi_be32(pinbytes) == 0 && pi_be32(pinbytes + 4) == 13 &&
	    pi_be32(pinbytes + 8) == 0, kind);
	pi_node bias = dt.find(dt.context, pi_be32(pinbytes + 12));
	CHECK(bias && pi_property(&dt, bias, "output-low", &pinlen) != NULL && pinlen == 0, kind);
	unsigned saved_props = tree->props, old_parent_props = tree->node[keys].props;
	unsigned child_node = tree->node[keys].first, old_child_props = tree->node[child_node].props;
	static const uint8_t parent_delay[] = { 0, 0, 0, 7 }, child_delay[] = { 0, 0, 0, 9 };
	struct test_prop *parent_prop = &tree->prop[++tree->props];
	*parent_prop = (struct test_prop){ "debounce-interval", parent_delay, 4, old_parent_props };
	tree->node[keys].props = tree->props;
	struct test_prop *child_prop = &tree->prop[++tree->props];
	*child_prop = (struct test_prop){ "debounce-interval", child_delay, 4, old_child_props };
	tree->node[child_node].props = tree->props;
	struct test_prop *repeat_prop = &tree->prop[++tree->props];
	*repeat_prop = (struct test_prop){ "autorepeat", zero, 0, tree->node[keys].props };
	tree->node[keys].props = tree->props;
	CHECK(pi_parse_gpio_keys(&dt, keys, &g) == 0 && g.buttons[0].debounce_ms == 9 &&
	    g.buttons[1].debounce_ms == 7 && g.autorepeat, kind);
	tree->node[keys].props = old_parent_props;
	tree->node[child_node].props = old_child_props;
	tree->props = saved_props;
	printf("%s: 16 gamepad GPIOs, 2 repeating volume GPIOs, MODE, 4 axis codes/ranges in reordered children, DT/absent/zero mux settle, active-low GPIO0 PB6/PB7, enable pinctrl, SARADC reg/IRQ/clocks/reset/vref, debounce overrides and malformed GPIO cells: passed\n",
	    tree->native ? "native DT adapter" : "real DTB");
	return 0;
}

int
main(int argc, char **argv)
{
	if (argc != 2) { fprintf(stderr, "usage: check DTB\n"); return FAIL_FDT; }
	int error = math_test();
	if (error) { return error; }
	error = keys_test();
	if (error) { return error; }
	error = state_test();
	if (error) { return error; }
	error = config_test();
	if (error) { return error; }
	error = calibration_write_test();
	if (error) { return error; }
	error = direction_test();
	if (error) { return error; }
	FILE *f = fopen(argv[1], "rb");
	CHECK(f != NULL, FAIL_FDT);
	CHECK(fseek(f, 0, SEEK_END) == 0, FAIL_FDT);
	long size = ftell(f);
	CHECK(size >= 40 && size <= 16 * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0, FAIL_FDT);
	uint8_t *data = malloc((size_t)size);
	struct test_tree *tree = calloc(1, sizeof(*tree));
	CHECK(data != NULL && tree != NULL, FAIL_FDT);
	CHECK(fread(data, 1, (size_t)size, f) == (size_t)size && fclose(f) == 0, FAIL_FDT);
	CHECK(test_fdt_read(tree, data, (size_t)size - 1) != 0, FAIL_FDT);
	CHECK(test_fdt_read(tree, data, (size_t)size) == 0, FAIL_FDT);
	unsigned nodes = tree->nodes, props = tree->props;
	size_t nameoff = (size_t)(tree->prop[1].data - data) - 4;
	uint8_t saved_name[4];
	memcpy(saved_name, data + nameoff, 4);
	memset(data + nameoff, 0xff, 4);
	CHECK(test_fdt_read(tree, data, (size_t)size) != 0, FAIL_FDT);
	memcpy(data + nameoff, saved_name, 4);
	uint8_t saved_offset[4];
	memcpy(saved_offset, data + 12, 4);
	memset(data + 12, 0xff, 4);
	CHECK(test_fdt_read(tree, data, (size_t)size) != 0, FAIL_FDT);
	memcpy(data + 12, saved_offset, 4);
	CHECK(test_fdt_read(tree, data, (size_t)size) == 0, FAIL_FDT);
	printf("FDT reader: %u nodes and %u properties; truncated blob, invalid string offset and invalid property name rejection: passed\n", nodes, props);
	error = dt_test(tree);
	if (error) { return error; }
	tree->native = 1;
	error = dt_test(tree);
	free(tree);
	free(data);
	if (error) { return error; }
	puts("all host checks passed");
	return 0;
}
