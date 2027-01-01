/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PIEINPUT_DT_H
#define PIEINPUT_DT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "pieinput_mcu.h"

#define PI_MAX_BUTTONS 64
#define PI_MAX_AXES 16
#define PI_MAX_NODE_BUTTONS 32

typedef uintptr_t pi_node;

struct pi_dt {
	void *context;
	const void *(*property)(void *, pi_node, const char *, size_t *);
	pi_node (*child)(void *, pi_node, unsigned);
	pi_node (*parent)(void *, pi_node);
	pi_node (*find)(void *, uint32_t);
	int native;
};

enum pi_dt_error {
	PI_DT_OK = 0, PI_DT_PROPERTY = 1, PI_DT_RANGE = 2, PI_DT_PROVIDER = 3,
	PI_DT_CAPACITY = 4, PI_DT_DUPLICATE = 5
};

struct pi_gpio_button {
	uint32_t type, code, debounce_ms;
	uint8_t cells[16];
	unsigned cell_bytes;
};

struct pi_gpio_keys {
	unsigned count;
	int autorepeat;
	struct pi_gpio_button buttons[PI_MAX_NODE_BUTTONS];
};

struct pi_adc_keys {
	uint32_t adc, channel, release_uv, poll_ms, reference_uv;
	unsigned count;
	struct { uint32_t code, press_uv; } buttons[PI_MAX_NODE_BUTTONS];
};

struct pi_adc_route {
	uint32_t adc, channel, mux_channel;
	uint8_t mux_cells[32];
	unsigned mux_bytes[2];
	uint32_t settle_us, reference_uv, raw_max;
	pi_node mux_node, gpio_mux_node;
};

struct pi_axis_spec {
	uint32_t index, code, min, max, flat, fuzz;
	int trigger;
	struct pi_adc_route route;
};

struct pi_joystick {
	unsigned count;
	struct pi_axis_spec axes[PI_MAX_AXES];
	unsigned output_count;
	struct { uint8_t cells[16]; uint32_t value; } outputs[PI_MAX_AXES];
};

#define PI_MCU_POWER 4

struct pi_mcu {
	unsigned button_count, power_count;
	uint32_t codes[PI_MCU_BUTTONS];
	uint8_t power[PI_MCU_POWER][16], boot[2][16], reset[16];
	uint8_t buttons_ready[16], axes_ready[16];
};

struct pi_uart {
	uint64_t address, size;
	uint32_t speed;
};

struct pi_saradc {
	uint32_t phandle, reference_uv, interrupt_id;
	uint32_t clock_provider[2], clock_id[2], reset_provider, reset_id;
	uint64_t address, size;
};

struct pi_gpadc {
	uint32_t phandle, reference_uv, interrupt_id;
	uint32_t clock_provider, clock_id, reset_provider, reset_id;
	uint64_t address, size;
};

static inline uint32_t
pi_be32(const void *data)
{
	const uint8_t *p = (const uint8_t *)data;
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline uint32_t
pi_le32(const void *data)
{
	const uint8_t *p = (const uint8_t *)data;
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static inline uint64_t
pi_le64(const void *data)
{
	const uint8_t *p = (const uint8_t *)data;
	return (uint64_t)pi_le32(p + 4) << 32 | pi_le32(p);
}

static inline const uint8_t *
pi_property(const struct pi_dt *dt, pi_node n, const char *key, size_t *length)
{
	*length = 0;
	return (const uint8_t *)dt->property(dt->context, n, key, length);
}

static inline int
pi_cell(const struct pi_dt *dt, pi_node n, const char *key, uint32_t *value)
{
	size_t len;
	const uint8_t *p = pi_property(dt, n, key, &len);
	if (p == NULL || len != 4) { return 0; }
	*value = pi_be32(p);
	return 1;
}

static inline int
pi_compatible(const struct pi_dt *dt, pi_node n, const char *value)
{
	size_t len;
	const uint8_t *p = pi_property(dt, n, "compatible", &len);
	size_t want = strlen(value);
	for (size_t at = 0; p != NULL && at < len;) {
		size_t size = 0;
		while (at + size < len && p[at + size] != 0) { size++; }
		if (at + size == len) { return 0; }
		if (size == want && memcmp(p + at, value, want) == 0) { return 1; }
		at += size + 1;
	}
	return 0;
}

static inline int
pi_enabled(const struct pi_dt *dt, pi_node n)
{
	unsigned depth = 0;
	while (n != 0 && depth++ < 64) {
		size_t len;
		const uint8_t *p = pi_property(dt, n, "status", &len);
		if (p != NULL && !((len == 5 && memcmp(p, "okay", 5) == 0) ||
		    (len == 3 && memcmp(p, "ok", 3) == 0))) { return 0; }
		n = dt->parent(dt->context, n);
	}
	return n == 0;
}

static inline int
pi_phandle(const struct pi_dt *dt, pi_node n, uint32_t *value)
{
	size_t len;
	const uint8_t *p = pi_property(dt, n, "AAPL,phandle", &len);
	if (p != NULL) {
		if (len != 4) { return 0; }
		*value = pi_le32(p);
		return *value != 0;
	}
	return pi_cell(dt, n, "phandle", value) && *value != 0;
}

static inline int
pi_axis_index(const struct pi_dt *dt, pi_node n, uint32_t *value)
{
	size_t len;
	const uint8_t *p = pi_property(dt, n, dt->native ? "fdt,reg" : "reg", &len);
	if (p != NULL) {
		if (len != 4) { return 0; }
		*value = pi_be32(p);
		return 1;
	}
	if (!dt->native) { return 0; }
	p = pi_property(dt, n, "pieboot,bus-reg", &len);
	if (p == NULL) { p = pi_property(dt, n, "reg", &len); }
	if (p == NULL || len != 16 || pi_le64(p) > UINT32_MAX || pi_le64(p + 8) != 0) { return 0; }
	*value = (uint32_t)pi_le64(p);
	return 1;
}

static inline unsigned
pi_gpio_bytes(const struct pi_dt *dt, const uint8_t *cells, size_t length)
{
	uint32_t count;
	if (cells == NULL || length < 4) { return 0; }
	pi_node provider = dt->find(dt->context, pi_be32(cells));
	return provider != 0 && pi_cell(dt, provider, "#gpio-cells", &count) &&
	    (count == 2 || count == 3) ? 4 * (count + 1) : 0;
}

static inline int
pi_gpio_spec(const struct pi_dt *dt, const uint8_t *cells, size_t length)
{
	uint32_t count, lines;
	if (cells == NULL || length < 4) { return PI_DT_PROPERTY; }
	pi_node provider = dt->find(dt->context, pi_be32(cells));
	if (provider == 0 || !pi_enabled(dt, provider) ||
	    !pi_cell(dt, provider, "#gpio-cells", &count) || (count != 2 && count != 3)) { return PI_DT_PROVIDER; }
	if (length != 4 * (count + 1)) { return PI_DT_PROPERTY; }
	uint32_t line = pi_be32(cells + 4 * (count - 1));
	if ((pi_be32(cells + 4 * count) & ~1U) != 0 || line >= (count == 2 ? 1024U : 32U) ||
	    (count == 3 && pi_be32(cells + 4) >= 32)) { return PI_DT_RANGE; }
	if (pi_cell(dt, provider, "ngpios", &lines) && line >= lines) { return PI_DT_RANGE; }
	return PI_DT_OK;
}

static inline int
pi_validate_pinctrl(const struct pi_dt *dt, pi_node n)
{
	size_t len;
	const uint8_t *p = pi_property(dt, n, "pinctrl-0", &len);
	if (p == NULL) { return PI_DT_OK; }
	if (len == 0 || len % 4 != 0) { return PI_DT_PROPERTY; }
	for (size_t i = 0; i < len; i += 4) {
		pi_node config = dt->find(dt->context, pi_be32(p + i));
		if (config == 0 || !pi_enabled(dt, config)) { return PI_DT_PROVIDER; }
	}
	return PI_DT_OK;
}

static inline int
pi_parse_gpio_keys(const struct pi_dt *dt, pi_node n, struct pi_gpio_keys *out)
{
	memset(out, 0, sizeof(*out));
	int pins = pi_validate_pinctrl(dt, n);
	if (pins != 0) { return pins; }
	uint32_t fallback = 5;
	size_t len;
	out->autorepeat = pi_property(dt, n, "autorepeat", &len) != NULL;
	if (pi_property(dt, n, "debounce-interval", &len) != NULL &&
	    !pi_cell(dt, n, "debounce-interval", &fallback)) { return PI_DT_PROPERTY; }
	for (unsigned i = 0; ; i++) {
		pi_node child = dt->child(dt->context, n, i);
		if (child == 0) { break; }
		if (!pi_enabled(dt, child)) { continue; }
		if (out->count == PI_MAX_NODE_BUTTONS) { return PI_DT_CAPACITY; }
		struct pi_gpio_button *b = &out->buttons[out->count];
		const uint8_t *p = pi_property(dt, child, "gpios", &len);
		if (p == NULL || (len != 12 && len != 16) || !pi_cell(dt, child, "linux,code", &b->code)) {
			return PI_DT_PROPERTY;
		}
		int error = pi_gpio_spec(dt, p, len);
		if (error != 0) { return error; }
		b->cell_bytes = (unsigned)len;
		memcpy(b->cells, p, len);
		b->type = 1;
		if (pi_property(dt, child, "linux,input-type", &len) != NULL &&
		    !pi_cell(dt, child, "linux,input-type", &b->type)) { return PI_DT_PROPERTY; }
		if (b->type != 1 && b->type != 5) { return PI_DT_RANGE; }
		if (b->type == 1 ? b->code == 0 || b->code > 0x2ff : b->code > 0x11) { return PI_DT_RANGE; }
		b->debounce_ms = fallback;
		if (pi_property(dt, child, "debounce-interval", &len) != NULL &&
		    !pi_cell(dt, child, "debounce-interval", &b->debounce_ms)) { return PI_DT_PROPERTY; }
		if (b->debounce_ms > 1000) { return PI_DT_RANGE; }
		for (unsigned j = 0; j < out->count; j++) {
			const struct pi_gpio_button *other = &out->buttons[j];
			if ((other->type == b->type && other->code == b->code) ||
			    (other->cell_bytes == b->cell_bytes && memcmp(other->cells, b->cells, b->cell_bytes - 4) == 0)) {
				return PI_DT_DUPLICATE;
			}
		}
		out->count++;
	}
	return out->count != 0 ? PI_DT_OK : PI_DT_PROPERTY;
}

static inline int
pi_adc_reference(const struct pi_dt *dt, pi_node adc, uint32_t *value)
{
	uint32_t supply, low, high;
	if (pi_compatible(dt, adc, "allwinner,sun50i-h616-gpadc") && pi_enabled(dt, adc)) {
		*value = 1800000;
		return PI_DT_OK;
	}
	if (!pi_compatible(dt, adc, "rockchip,rk3568-saradc") || !pi_enabled(dt, adc) ||
	    !pi_cell(dt, adc, "vref-supply", &supply)) { return PI_DT_PROVIDER; }
	pi_node n = dt->find(dt->context, supply);
	if (n == 0 || !pi_enabled(dt, n) || !pi_cell(dt, n, "regulator-min-microvolt", &low) ||
	    !pi_cell(dt, n, "regulator-max-microvolt", &high) || low != high || low == 0 || low > 5000000) {
		return PI_DT_PROVIDER;
	}
	*value = low;
	return PI_DT_OK;
}

static inline int
pi_adc_pair(const struct pi_dt *dt, pi_node n, uint32_t *handle, uint32_t *channel)
{
	size_t len;
	const uint8_t *p = pi_property(dt, n, "io-channels", &len);
	if (p == NULL || len != 8) { return PI_DT_PROPERTY; }
	*handle = pi_be32(p);
	*channel = pi_be32(p + 4);
	uint32_t count;
	pi_node provider = dt->find(dt->context, *handle);
	if (provider == 0 || !pi_cell(dt, provider, "#io-channel-cells", &count) || count != 1) {
		return PI_DT_PROVIDER;
	}
	return PI_DT_OK;
}

static inline int
pi_parse_adc_keys(const struct pi_dt *dt, pi_node n, struct pi_adc_keys *out)
{
	memset(out, 0, sizeof(*out));
	int pins = pi_validate_pinctrl(dt, n);
	if (pins != 0) { return pins; }
	int error = pi_adc_pair(dt, n, &out->adc, &out->channel);
	if (error != 0) { return error; }
	if (!pi_compatible(dt, dt->find(dt->context, out->adc), "rockchip,rk3568-saradc")) { return PI_DT_PROVIDER; }
	if (out->channel >= 6 || !pi_cell(dt, n, "keyup-threshold-microvolt", &out->release_uv)) {
		return PI_DT_PROPERTY;
	}
	error = pi_adc_reference(dt, dt->find(dt->context, out->adc), &out->reference_uv);
	if (error != 0) { return error; }
	if (out->release_uv > out->reference_uv) { return PI_DT_RANGE; }
	out->poll_ms = 50;
	size_t len;
	if (pi_property(dt, n, "poll-interval", &len) != NULL &&
	    !pi_cell(dt, n, "poll-interval", &out->poll_ms)) { return PI_DT_PROPERTY; }
	if (out->poll_ms == 0 || out->poll_ms > 60000) { return PI_DT_RANGE; }
	for (unsigned i = 0; ; i++) {
		pi_node child = dt->child(dt->context, n, i);
		if (child == 0) { break; }
		if (!pi_enabled(dt, child)) { continue; }
		if (out->count == PI_MAX_NODE_BUTTONS) { return PI_DT_CAPACITY; }
		unsigned b = out->count;
		if (!pi_cell(dt, child, "linux,code", &out->buttons[b].code) ||
		    !pi_cell(dt, child, "press-threshold-microvolt", &out->buttons[b].press_uv)) {
			return PI_DT_PROPERTY;
		}
		if (out->buttons[b].code == 0 || out->buttons[b].code > 0x2ff ||
		    out->buttons[b].press_uv > out->reference_uv || out->buttons[b].press_uv == out->release_uv) {
			return PI_DT_RANGE;
		}
		for (unsigned j = 0; j < b; j++) {
			if (out->buttons[j].code == out->buttons[b].code ||
			    out->buttons[j].press_uv == out->buttons[b].press_uv) { return PI_DT_DUPLICATE; }
		}
		out->count++;
	}
	return out->count != 0 ? PI_DT_OK : PI_DT_PROPERTY;
}

static inline int
pi_parse_route(const struct pi_dt *dt, uint32_t handle, uint32_t channel, struct pi_adc_route *out)
{
	memset(out, 0, sizeof(*out));
	pi_node mux = dt->find(dt->context, handle);
	if (mux == 0 || !pi_enabled(dt, mux) || !pi_compatible(dt, mux, "io-channel-mux") || channel >= 4) {
		return PI_DT_PROVIDER;
	}
	out->mux_node = mux;
	out->mux_channel = channel;
	int error = pi_adc_pair(dt, mux, &out->adc, &out->channel);
	if (error != 0 || out->channel >= 6) { return error != 0 ? error : PI_DT_RANGE; }
	pi_node adc = dt->find(dt->context, out->adc);
	int gpadc = pi_compatible(dt, adc, "allwinner,sun50i-h616-gpadc");
	if (gpadc && out->channel != 0) { return PI_DT_RANGE; }
	out->raw_max = gpadc ? 4096 : 1023;
	error = pi_adc_reference(dt, adc, &out->reference_uv);
	if (error != 0) { return error; }
	size_t len;
	const uint8_t *p = pi_property(dt, mux, "mux-controls", &len);
	if (p == NULL || len != 4) { return PI_DT_PROPERTY; }
	pi_node gm = dt->find(dt->context, pi_be32(p));
	uint32_t cells;
	if (gm == 0 || !pi_enabled(dt, gm) || !pi_compatible(dt, gm, "gpio-mux") ||
	    !pi_cell(dt, gm, "#mux-control-cells", &cells) || cells != 0) { return PI_DT_PROVIDER; }
	out->gpio_mux_node = gm;
	error = pi_validate_pinctrl(dt, mux);
	if (error == 0) { error = pi_validate_pinctrl(dt, gm); }
	if (error != 0) { return error; }
	p = pi_property(dt, gm, "mux-gpios", &len);
	if (p == NULL || len < 24 || len > sizeof(out->mux_cells)) { return PI_DT_PROPERTY; }
	out->mux_bytes[0] = pi_gpio_bytes(dt, p, len);
	if (out->mux_bytes[0] == 0) { return PI_DT_PROVIDER; }
	if (out->mux_bytes[0] > len) { return PI_DT_PROPERTY; }
	out->mux_bytes[1] = pi_gpio_bytes(dt, p + out->mux_bytes[0], len - out->mux_bytes[0]);
	if (out->mux_bytes[1] == 0) { return PI_DT_PROVIDER; }
	if (out->mux_bytes[0] + out->mux_bytes[1] != len) { return PI_DT_PROPERTY; }
	error = pi_gpio_spec(dt, p, out->mux_bytes[0]);
	if (error == 0) { error = pi_gpio_spec(dt, p + out->mux_bytes[0], out->mux_bytes[1]); }
	if (error != 0) { return error; }
	if (out->mux_bytes[0] == out->mux_bytes[1] &&
	    memcmp(p, p + out->mux_bytes[0], out->mux_bytes[0] - 4) == 0) { return PI_DT_DUPLICATE; }
	memcpy(out->mux_cells, p, len);
	out->settle_us = 50;
	if (pi_property(dt, mux, "settle-time-us", &len) != NULL &&
	    !pi_cell(dt, mux, "settle-time-us", &out->settle_us)) { return PI_DT_PROPERTY; }
	if (out->settle_us > 1000) { return PI_DT_RANGE; }
	return PI_DT_OK;
}

static inline int
pi_parse_joystick_outputs(const struct pi_dt *dt, pi_node n, struct pi_joystick *out)
{
	size_t length;
	const uint8_t *list = pi_property(dt, n, "pinctrl-0", &length);
	for (size_t i = 0; list != NULL && i < length; i += 4) {
		pi_node config = dt->find(dt->context, pi_be32(list + i));
		pi_node provider = dt->parent(dt->context, config);
		uint32_t cells, handle;
		if ((!pi_compatible(dt, provider, "allwinner,sun50i-h616-pinctrl") &&
		    !pi_compatible(dt, provider, "allwinner,sun50i-h616-r-pinctrl")) ||
		    !pi_cell(dt, provider, "#gpio-cells", &cells) || cells != 3) { continue; }
		size_t len;
		const uint8_t *function = pi_property(dt, config, "function", &len);
		if (function == NULL || len != 9 || memcmp(function, "gpio_out", 9) != 0) { continue; }
		if (!pi_phandle(dt, provider, &handle)) { return PI_DT_PROVIDER; }
		int high = pi_property(dt, config, "output-high", &len) != NULL;
		if (high && len != 0) { return PI_DT_PROPERTY; }
		int low = pi_property(dt, config, "output-low", &len) != NULL;
		if (low && len != 0) { return PI_DT_PROPERTY; }
		if (high && low) { return PI_DT_PROPERTY; }
		const uint8_t *names = pi_property(dt, config, "pins", &len);
		if (names == NULL || len == 0) { return PI_DT_PROPERTY; }
		for (size_t at = 0; at < len;) {
			size_t end = at;
			while (end < len && names[end] != 0) { end++; }
			if (end == len || end - at < 3 || end - at > 4 || names[at] != 'P' ||
			    names[at + 1] < 'A' || names[at + 1] > 'L') { return PI_DT_PROPERTY; }
			uint32_t bank = names[at + 1] - 'A', pin = 0;
			for (size_t d = at + 2; d < end; d++) {
				if (names[d] < '0' || names[d] > '9') { return PI_DT_PROPERTY; }
				pin = pin * 10 + names[d] - '0';
			}
			if (pi_compatible(dt, provider, "allwinner,sun50i-h616-r-pinctrl")) {
				if (bank != 11) { return PI_DT_RANGE; }
				bank = 0;
			} else if (bank > 8) { return PI_DT_RANGE; }
			if (pin >= 32) { return PI_DT_RANGE; }
			if (out->output_count == PI_MAX_AXES) { return PI_DT_CAPACITY; }
			uint8_t *dest = out->outputs[out->output_count].cells;
			for (unsigned b = 0; b < 4; b++) { dest[b] = (uint8_t)(handle >> (24 - 8 * b)); }
			dest[7] = (uint8_t)bank;
			dest[11] = (uint8_t)pin;
			out->outputs[out->output_count++].value = low ? 0 : 1;
			at = end + 1;
		}
	}
	return PI_DT_OK;
}

static inline int
pi_parse_axis(const struct pi_dt *dt, pi_node child, unsigned channels, struct pi_joystick *out)
{
	if (out->count == PI_MAX_AXES) { return PI_DT_CAPACITY; }
	struct pi_axis_spec *axis = &out->axes[out->count];
	if (!pi_axis_index(dt, child, &axis->index) || !pi_cell(dt, child, "linux,code", &axis->code)) {
		return PI_DT_PROPERTY;
	}
	if (axis->index >= channels || axis->code >= 0x40) { return PI_DT_RANGE; }
	size_t len;
	const uint8_t *range = pi_property(dt, child, "abs-range", &len);
	if (range == NULL || len != 8) { return PI_DT_PROPERTY; }
	axis->min = pi_be32(range);
	axis->max = pi_be32(range + 4);
	axis->flat = 0;
	axis->fuzz = 0;
	if (pi_property(dt, child, "abs-flat", &len) != NULL && !pi_cell(dt, child, "abs-flat", &axis->flat)) {
		return PI_DT_PROPERTY;
	}
	if (pi_property(dt, child, "abs-fuzz", &len) != NULL && !pi_cell(dt, child, "abs-fuzz", &axis->fuzz)) {
		return PI_DT_PROPERTY;
	}
	axis->trigger = pi_property(dt, child, "pie,trigger", &len) != NULL;
	uint32_t span = axis->min > axis->max ? axis->min - axis->max : axis->max - axis->min;
	if (span < 3 || axis->flat >= span || axis->fuzz >= span) { return PI_DT_RANGE; }
	for (unsigned j = 0; j < out->count; j++) {
		if (out->axes[j].code == axis->code || out->axes[j].index == axis->index) { return PI_DT_DUPLICATE; }
	}
	return PI_DT_OK;
}

static inline void
pi_sort_axes(struct pi_joystick *out)
{
	for (unsigned i = 1; i < out->count; i++) {
		struct pi_axis_spec axis = out->axes[i];
		unsigned j = i;
		while (j != 0 && out->axes[j - 1].index > axis.index) { out->axes[j] = out->axes[j - 1]; j--; }
		out->axes[j] = axis;
	}
}

static inline int
pi_parse_joystick(const struct pi_dt *dt, pi_node n, struct pi_joystick *out)
{
	memset(out, 0, sizeof(*out));
	int pins = pi_validate_pinctrl(dt, n);
	if (pins != 0) { return pins; }
	pins = pi_parse_joystick_outputs(dt, n, out);
	if (pins != 0) { return pins; }
	size_t len;
	const uint8_t *channels = pi_property(dt, n, "io-channels", &len);
	if (channels == NULL || len == 0 || len % 8 != 0 || len > 8 * PI_MAX_AXES) { return PI_DT_PROPERTY; }
	unsigned count = (unsigned)(len / 8);
	for (unsigned i = 0; ; i++) {
		pi_node child = dt->child(dt->context, n, i);
		if (child == 0) { break; }
		if (!pi_enabled(dt, child)) { continue; }
		int error = pi_parse_axis(dt, child, count, out);
		if (error != 0) { return error; }
		struct pi_axis_spec *axis = &out->axes[out->count];
		error = pi_parse_route(dt, pi_be32(channels + axis->index * 8), pi_be32(channels + axis->index * 8 + 4),
		    &axis->route);
		if (error != 0) { return error; }
		if (axis->min > axis->route.raw_max || axis->max > axis->route.raw_max) { return PI_DT_RANGE; }
		out->count++;
	}
	if (out->count != count) { return PI_DT_PROPERTY; }
	pi_sort_axes(out);
	return PI_DT_OK;
}

static inline int
pi_parse_flip_sticks(const struct pi_dt *dt, pi_node n, struct pi_joystick *out, struct pi_uart *uart)
{
	memset(out, 0, sizeof(*out));
	memset(uart, 0, sizeof(*uart));
	pi_node parent = dt->parent(dt->context, n);
	if (!pi_enabled(dt, n) || !pi_compatible(dt, n, "miyoo,flip-sticks") || parent == 0 ||
	    !pi_compatible(dt, parent, "rockchip,rk3568-uart") ||
	    !pi_compatible(dt, parent, "snps,dw-apb-uart")) { return PI_DT_PROVIDER; }
	int error = pi_validate_pinctrl(dt, parent);
	if (error == 0) { error = pi_validate_pinctrl(dt, n); }
	if (error != 0) { return error; }
	uint32_t shift, width;
	if (!pi_cell(dt, parent, "reg-shift", &shift) || !pi_cell(dt, parent, "reg-io-width", &width) ||
	    !pi_cell(dt, n, "current-speed", &uart->speed)) { return PI_DT_PROPERTY; }
	if (shift != 2 || width != 4 || uart->speed != 9600) { return PI_DT_RANGE; }
	size_t len;
	const uint8_t *p = pi_property(dt, parent, "reg", &len);
	if (p == NULL || len != 16) { return PI_DT_PROPERTY; }
	uart->address = dt->native ? pi_le64(p) : (uint64_t)pi_be32(p) << 32 | pi_be32(p + 4);
	uart->size = dt->native ? pi_le64(p + 8) : (uint64_t)pi_be32(p + 8) << 32 | pi_be32(p + 12);
	if ((!dt->native && uart->address != 0xfe650000ULL) || uart->size != 0x100) { return PI_DT_RANGE; }
	p = pi_property(dt, parent, "pinctrl-0", &len);
	if (p == NULL || len == 0) { return PI_DT_PROPERTY; }
	for (unsigned i = 0; ; i++) {
		pi_node child = dt->child(dt->context, parent, i);
		if (child == 0) { break; }
		if (child != n && pi_enabled(dt, child) && pi_compatible(dt, child, "miyoo,flip-sticks")) {
			return PI_DT_DUPLICATE;
		}
	}
	for (unsigned i = 0; ; i++) {
		pi_node child = dt->child(dt->context, n, i);
		if (child == 0) { break; }
		if (!pi_enabled(dt, child)) { continue; }
		if (out->count == 4) { return PI_DT_CAPACITY; }
		error = pi_parse_axis(dt, child, 4, out);
		if (error != 0) { return error; }
		struct pi_axis_spec *axis = &out->axes[out->count];
		axis->route.raw_max = UINT8_MAX;
		if (axis->min > UINT8_MAX || axis->max > UINT8_MAX || axis->trigger) { return PI_DT_RANGE; }
		out->count++;
	}
	if (out->count != 4) { return PI_DT_PROPERTY; }
	pi_sort_axes(out);
	return PI_DT_OK;
}

static inline int
pi_parse_gpadc(const struct pi_dt *dt, pi_node n, struct pi_gpadc *out)
{
	memset(out, 0, sizeof(*out));
	uint32_t cells;
	if (!pi_compatible(dt, n, "allwinner,sun50i-h616-gpadc") || !pi_enabled(dt, n) ||
	    !pi_cell(dt, n, "#io-channel-cells", &cells) || cells != 1) { return PI_DT_PROVIDER; }
	int error = pi_validate_pinctrl(dt, n);
	if (error != 0) { return error; }
	error = pi_adc_reference(dt, n, &out->reference_uv);
	if (error != 0) { return error; }
	if (!pi_phandle(dt, n, &out->phandle)) { return PI_DT_PROPERTY; }
	size_t len;
	const uint8_t *p = pi_property(dt, n, "reg", &len);
	if (p == NULL || len != (dt->native ? 16U : 8U)) { return PI_DT_PROPERTY; }
	out->address = dt->native ? pi_le64(p) : pi_be32(p);
	out->size = dt->native ? pi_le64(p + 8) : pi_be32(p + 4);
	if (out->size < 0x84) { return PI_DT_RANGE; }
	p = pi_property(dt, n, "clocks", &len);
	if (p == NULL || len != 8) { return PI_DT_PROPERTY; }
	out->clock_provider = pi_be32(p);
	out->clock_id = pi_be32(p + 4);
	pi_node provider = dt->find(dt->context, out->clock_provider);
	if (!pi_compatible(dt, provider, "allwinner,sun50i-h616-ccu") || !pi_enabled(dt, provider) ||
	    !pi_cell(dt, provider, "#clock-cells", &cells) || cells != 1) { return PI_DT_PROVIDER; }
	p = pi_property(dt, n, "resets", &len);
	if (p == NULL || len != 8) { return PI_DT_PROPERTY; }
	out->reset_provider = pi_be32(p);
	out->reset_id = pi_be32(p + 4);
	provider = dt->find(dt->context, out->reset_provider);
	if (out->reset_provider != out->clock_provider ||
	    !pi_cell(dt, provider, "#reset-cells", &cells) || cells != 1) { return PI_DT_PROVIDER; }
	p = pi_property(dt, n, "interrupts", &len);
	if (p == NULL || len != (dt->native ? 4U : 12U)) { return PI_DT_PROPERTY; }
	if (!dt->native && (pi_be32(p) != 0 || pi_be32(p + 8) != 4)) { return PI_DT_RANGE; }
	out->interrupt_id = dt->native ? pi_le32(p) : pi_be32(p + 4) + 32;
	return PI_DT_OK;
}

static inline int
pi_parse_saradc(const struct pi_dt *dt, pi_node n, struct pi_saradc *out)
{
	memset(out, 0, sizeof(*out));
	if (!pi_compatible(dt, n, "rockchip,rk3568-saradc")) { return PI_DT_PROVIDER; }
	int pins = pi_validate_pinctrl(dt, n);
	if (pins != 0) { return pins; }
	int error = pi_adc_reference(dt, n, &out->reference_uv);
	if (error != 0) { return error; }
	if (!pi_phandle(dt, n, &out->phandle)) { return PI_DT_PROPERTY; }
	size_t len;
	const uint8_t *p = pi_property(dt, n, "reg", &len);
	if (p == NULL || len != 16) { return PI_DT_PROPERTY; }
	out->address = dt->native ? pi_le64(p) : (uint64_t)pi_be32(p) << 32 | pi_be32(p + 4);
	out->size = dt->native ? pi_le64(p + 8) : (uint64_t)pi_be32(p + 8) << 32 | pi_be32(p + 12);
	if (out->size < 16) { return PI_DT_RANGE; }
	p = pi_property(dt, n, "clocks", &len);
	if (p == NULL || len != 16) { return PI_DT_PROPERTY; }
	for (unsigned i = 0; i < 2; i++) {
		out->clock_provider[i] = pi_be32(p + i * 8);
		out->clock_id[i] = pi_be32(p + i * 8 + 4);
		pi_node provider = dt->find(dt->context, out->clock_provider[i]);
		uint32_t cells;
		if (!pi_compatible(dt, provider, "rockchip,rk3568-cru") ||
		    !pi_cell(dt, provider, "#clock-cells", &cells) || cells != 1) { return PI_DT_PROVIDER; }
	}
	p = pi_property(dt, n, "resets", &len);
	if (p == NULL || len != 8) { return PI_DT_PROPERTY; }
	out->reset_provider = pi_be32(p);
	out->reset_id = pi_be32(p + 4);
	uint32_t cells;
	pi_node reset = dt->find(dt->context, out->reset_provider);
	if (!pi_compatible(dt, reset, "rockchip,rk3568-cru") ||
	    !pi_cell(dt, reset, "#reset-cells", &cells) || cells != 1) { return PI_DT_PROVIDER; }
	p = pi_property(dt, n, "interrupts", &len);
	if (p == NULL || len != (dt->native ? 4U : 12U)) { return PI_DT_PROPERTY; }
	if (!dt->native && (pi_be32(p) != 0 || pi_be32(p + 8) != 4)) { return PI_DT_RANGE; }
	out->interrupt_id = dt->native ? pi_le32(p) : pi_be32(p + 4) + 32;
	return PI_DT_OK;
}

static inline int
pi_gpio_list(const struct pi_dt *dt, pi_node n, const char *key, unsigned least, unsigned most,
    uint8_t (*cells)[16], unsigned *count)
{
	size_t len;
	const uint8_t *p = pi_property(dt, n, key, &len);
	*count = 0;
	for (size_t at = 0; p != NULL && at < len;) {
		unsigned bytes = pi_gpio_bytes(dt, p + at, len - at);
		if (bytes == 0) { return PI_DT_PROVIDER; }
		if (bytes > len - at) { return PI_DT_PROPERTY; }
		if (*count == most) { return PI_DT_CAPACITY; }
		int error = pi_gpio_spec(dt, p + at, bytes);
		if (error != 0) { return error; }
		memcpy(cells[(*count)++], p + at, bytes);
		at += bytes;
	}
	return *count >= least ? PI_DT_OK : PI_DT_PROPERTY;
}

static inline int
pi_mcu_lines(const struct pi_dt *dt, const struct pi_mcu *mcu)
{
	const uint8_t *lines[PI_MCU_POWER + 5];
	unsigned count = 0;
	for (unsigned i = 0; i < mcu->power_count; i++) { lines[count++] = mcu->power[i]; }
	lines[count++] = mcu->boot[0];
	lines[count++] = mcu->boot[1];
	lines[count++] = mcu->reset;
	unsigned outputs = count;
	lines[count++] = mcu->buttons_ready;
	lines[count++] = mcu->axes_ready;
	for (unsigned i = 0; i < count; i++) {
		unsigned number = pi_gpio_bytes(dt, lines[i], 16) - 4;
		if (i < outputs && pi_be32(lines[i] + number) != 0) { return PI_DT_RANGE; }
		for (unsigned j = 0; j < i; j++) {
			if (memcmp(lines[i], lines[j], number) == 0) { return PI_DT_DUPLICATE; }
		}
	}
	return PI_DT_OK;
}

static inline int
pi_parse_mcu(const struct pi_dt *dt, pi_node n, struct pi_mcu *out, struct pi_joystick *axes)
{
	memset(out, 0, sizeof(*out));
	memset(axes, 0, sizeof(*axes));
	int error = pi_validate_pinctrl(dt, n);
	if (error != 0) { return error; }
	unsigned count;
	uint8_t ready[2][16] = { { 0 } };
	if ((error = pi_gpio_list(dt, n, "power-gpios", 1, PI_MCU_POWER, out->power, &out->power_count)) != 0 ||
	    (error = pi_gpio_list(dt, n, "boot-gpios", 2, 2, out->boot, &count)) != 0 ||
	    (error = pi_gpio_list(dt, n, "reset-gpios", 1, 1, &out->reset, &count)) != 0 ||
	    (error = pi_gpio_list(dt, n, "ready-gpios", 2, 2, ready, &count)) != 0) { return error; }
	memcpy(out->buttons_ready, ready[0], sizeof(ready[0]));
	memcpy(out->axes_ready, ready[1], sizeof(ready[1]));
	if ((error = pi_mcu_lines(dt, out)) != 0) { return error; }
	size_t len;
	const uint8_t *codes = pi_property(dt, n, "linux,keycodes", &len);
	if (codes == NULL || len == 0 || len % 4 != 0) { return PI_DT_PROPERTY; }
	if (len / 4 > PI_MCU_BUTTONS) { return PI_DT_CAPACITY; }
	out->button_count = (unsigned)(len / 4);
	for (unsigned i = 0; i < out->button_count; i++) {
		out->codes[i] = pi_be32(codes + 4 * i);
		if (out->codes[i] > 0x2ff) { return PI_DT_RANGE; }
		for (unsigned j = 0; j < i && out->codes[i] != 0; j++) {
			if (out->codes[j] == out->codes[i]) { return PI_DT_DUPLICATE; }
		}
	}
	for (unsigned i = 0; ; i++) {
		pi_node child = dt->child(dt->context, n, i);
		if (child == 0) { break; }
		if (!pi_enabled(dt, child)) { continue; }
		if ((error = pi_parse_axis(dt, child, PI_MCU_CHANNELS, axes)) != 0) { return error; }
		struct pi_axis_spec *axis = &axes->axes[axes->count];
		axis->route.raw_max = PI_MCU_RAW_MAX;
		if (axis->min > PI_MCU_RAW_MAX || axis->max > PI_MCU_RAW_MAX) { return PI_DT_RANGE; }
		axes->count++;
	}
	pi_sort_axes(axes);
	return PI_DT_OK;
}

#endif
