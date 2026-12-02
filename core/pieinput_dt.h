/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PIEINPUT_DT_H
#define PIEINPUT_DT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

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
	uint32_t code, debounce_ms;
	uint8_t cells[12];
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
	uint8_t mux_cells[24];
	uint32_t settle_us, reference_uv;
	pi_node mux_node, gpio_mux_node;
};

struct pi_axis_spec {
	uint32_t index, code, min, max, flat, fuzz;
	struct pi_adc_route route;
};

struct pi_joystick {
	unsigned count;
	struct pi_axis_spec axes[PI_MAX_AXES];
};

struct pi_saradc {
	uint32_t phandle, reference_uv, interrupt_id;
	uint32_t clock_provider[2], clock_id[2], reset_provider, reset_id;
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

static inline int
pi_gpio_spec(const struct pi_dt *dt, const uint8_t *cells)
{
	uint32_t count, lines;
	pi_node provider = dt->find(dt->context, pi_be32(cells));
	if (provider == 0 || !pi_enabled(dt, provider) ||
	    !pi_cell(dt, provider, "#gpio-cells", &count) || count != 2) { return PI_DT_PROVIDER; }
	if ((pi_be32(cells + 8) & ~1U) != 0 || pi_be32(cells + 4) >= 1024) { return PI_DT_RANGE; }
	if (pi_cell(dt, provider, "ngpios", &lines) && pi_be32(cells + 4) >= lines) { return PI_DT_RANGE; }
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
		if (p == NULL || len != 12 || !pi_cell(dt, child, "linux,code", &b->code)) {
			return PI_DT_PROPERTY;
		}
		if (b->code == 0 || b->code > 0x2ff) { return PI_DT_RANGE; }
		int error = pi_gpio_spec(dt, p);
		if (error != 0) { return error; }
		memcpy(b->cells, p, 12);
		b->debounce_ms = fallback;
		if (pi_property(dt, child, "debounce-interval", &len) != NULL &&
		    !pi_cell(dt, child, "debounce-interval", &b->debounce_ms)) { return PI_DT_PROPERTY; }
		if (b->debounce_ms > 1000) { return PI_DT_RANGE; }
		for (unsigned j = 0; j < out->count; j++) {
			if (out->buttons[j].code == b->code || memcmp(out->buttons[j].cells, b->cells, 8) == 0) {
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
	error = pi_adc_reference(dt, dt->find(dt->context, out->adc), &out->reference_uv);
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
	if (p == NULL || len != 24) { return PI_DT_PROPERTY; }
	error = pi_gpio_spec(dt, p);
	if (error == 0) { error = pi_gpio_spec(dt, p + 12); }
	if (error != 0) { return error; }
	if (memcmp(p, p + 12, 8) == 0) { return PI_DT_DUPLICATE; }
	memcpy(out->mux_cells, p, 24);
	out->settle_us = 50;
	if (pi_property(dt, mux, "settle-time-us", &len) != NULL &&
	    !pi_cell(dt, mux, "settle-time-us", &out->settle_us)) { return PI_DT_PROPERTY; }
	if (out->settle_us > 1000) { return PI_DT_RANGE; }
	return PI_DT_OK;
}

static inline int
pi_parse_joystick(const struct pi_dt *dt, pi_node n, struct pi_joystick *out)
{
	memset(out, 0, sizeof(*out));
	int pins = pi_validate_pinctrl(dt, n);
	if (pins != 0) { return pins; }
	size_t len;
	const uint8_t *channels = pi_property(dt, n, "io-channels", &len);
	if (channels == NULL || len == 0 || len % 8 != 0 || len > 8 * PI_MAX_AXES) { return PI_DT_PROPERTY; }
	unsigned count = (unsigned)(len / 8);
	for (unsigned i = 0; ; i++) {
		pi_node child = dt->child(dt->context, n, i);
		if (child == 0) { break; }
		if (!pi_enabled(dt, child)) { continue; }
		if (out->count == PI_MAX_AXES) { return PI_DT_CAPACITY; }
		unsigned a = out->count;
		if (!pi_axis_index(dt, child, &out->axes[a].index) || !pi_cell(dt, child, "linux,code", &out->axes[a].code)) {
			return PI_DT_PROPERTY;
		}
		uint32_t index = out->axes[a].index;
		if (index >= count || out->axes[a].code >= 0x40) { return PI_DT_RANGE; }
		const uint8_t *range = pi_property(dt, child, "abs-range", &len);
		if (range == NULL || len != 8) { return PI_DT_PROPERTY; }
		out->axes[a].min = pi_be32(range);
		out->axes[a].max = pi_be32(range + 4);
		out->axes[a].flat = 0;
		out->axes[a].fuzz = 0;
		if (pi_property(dt, child, "abs-flat", &len) != NULL &&
		    !pi_cell(dt, child, "abs-flat", &out->axes[a].flat)) { return PI_DT_PROPERTY; }
		if (pi_property(dt, child, "abs-fuzz", &len) != NULL &&
		    !pi_cell(dt, child, "abs-fuzz", &out->axes[a].fuzz)) { return PI_DT_PROPERTY; }
		uint32_t min = out->axes[a].min, max = out->axes[a].max, span = min > max ? min - max : max - min;
		if (min > 1023 || max > 1023 || span < 3 || out->axes[a].flat >= span || out->axes[a].fuzz >= span) {
			return PI_DT_RANGE;
		}
		for (unsigned j = 0; j < a; j++) {
			if (out->axes[j].code == out->axes[a].code || out->axes[j].index == index) { return PI_DT_DUPLICATE; }
		}
		int error = pi_parse_route(dt, pi_be32(channels + index * 8), pi_be32(channels + index * 8 + 4),
		    &out->axes[a].route);
		if (error != 0) { return error; }
		out->count++;
	}
	if (out->count != count) { return PI_DT_PROPERTY; }
	for (unsigned i = 1; i < out->count; i++) {
		struct pi_axis_spec axis = out->axes[i];
		unsigned j = i;
		while (j != 0 && out->axes[j - 1].index > axis.index) { out->axes[j] = out->axes[j - 1]; j--; }
		out->axes[j] = axis;
	}
	return PI_DT_OK;
}

static inline int
pi_parse_saradc(const struct pi_dt *dt, pi_node n, struct pi_saradc *out)
{
	memset(out, 0, sizeof(*out));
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

#endif
