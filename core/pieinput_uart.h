/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PIEINPUT_UART_H
#define PIEINPUT_UART_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "pieinput_math.h"

#define PI_UART_CLOCK 24000000U
#define PI_UART_SPEED 9600U
#define PI_UART_FIFO 64U
#define PI_UART_CLOSED_US 16000U

enum {
	PI_UART_DATA = 0x00, PI_UART_IER = 0x04, PI_UART_FCR = 0x08, PI_UART_LCR = 0x0c,
	PI_UART_MCR = 0x10, PI_UART_LSR = 0x14, PI_UART_USR = 0x7c, PI_UART_SRR = 0x88,
	PI_UART_BUSY = 1U, PI_UART_DR = 1U, PI_UART_OE = 1U << 1, PI_UART_PE = 1U << 2,
	PI_UART_FE = 1U << 3, PI_UART_BI = 1U << 4, PI_UART_DLAB = 1U << 7,
	PI_UART_RESET = 7, PI_UART_FIFO_RESET = 7, PI_UART_8N1 = 3
};

enum { PI_UART_CAPTURE_STARTUP = 1, PI_UART_CAPTURE_LATE = 2 };

struct pi_uart_io {
	void *context;
	uint32_t (*read)(void *, unsigned);
	void (*write)(void *, unsigned, uint32_t);
	uint64_t (*now)(void *);
	void (*pause)(void *, unsigned);
};

struct pi_uart_decoder {
	uint8_t pending[6], axes[4], first[4];
	unsigned used;
	int ready;
	uint64_t good, broken;
};

static inline uint32_t
pi_uart_divisor(uint32_t clock, uint32_t speed)
{
	if (clock == 0 || speed == 0) { return 0; }
	uint64_t divisor = ((uint64_t)clock + (uint64_t)speed * 8) / ((uint64_t)speed * 16);
	return divisor != 0 && divisor <= 65535 ? (uint32_t)divisor : 0;
}

static inline int
pi_uart_configure(const struct pi_uart_io *io, uint32_t divisor, uint64_t deadline)
{
	do {
		io->write(io->context, PI_UART_SRR, PI_UART_RESET);
		io->pause(io->context, 2);
		if (!(io->read(io->context, PI_UART_USR) & PI_UART_BUSY)) {
			io->write(io->context, PI_UART_LCR, PI_UART_DLAB | PI_UART_8N1);
			if (io->read(io->context, PI_UART_LCR) == (PI_UART_DLAB | PI_UART_8N1)) {
				io->write(io->context, PI_UART_IER, divisor >> 8);
				io->write(io->context, PI_UART_DATA, divisor & 255);
				io->pause(io->context, 1);
				int valid = io->read(io->context, PI_UART_IER) == (divisor >> 8) &&
				    io->read(io->context, PI_UART_DATA) == (divisor & 255);
				io->write(io->context, PI_UART_LCR, PI_UART_8N1);
				if (valid && io->read(io->context, PI_UART_LCR) == PI_UART_8N1) {
					io->write(io->context, PI_UART_IER, 0);
					io->write(io->context, PI_UART_MCR, 0);
					io->write(io->context, PI_UART_FCR, PI_UART_FIFO_RESET);
					return 1;
				}
			}
		}
		if (io->now(io->context) < deadline) { io->pause(io->context, 1000); }
	} while (io->now(io->context) < deadline);
	io->write(io->context, PI_UART_SRR, PI_UART_RESET);
	io->pause(io->context, 2);
	return 0;
}

static inline int32_t
pi_uart_axis_sample(struct pi_calibration *c, int *capture, int ready, int32_t first, int32_t raw, uint32_t flat)
{
	if (!ready) { return c->center; }
	if (*capture) {
		if (*capture == PI_UART_CAPTURE_STARTUP) { c->center = pi_initial_center(c->min, c->max, first); }
		else {
			int32_t midpoint = pi_initial_center(c->min, c->max, -1);
			int64_t distance = (int64_t)first - midpoint;
			if (distance < 0) { distance = -distance; }
			c->center = distance <= (int64_t)flat ? pi_initial_center(c->min, c->max, first) : midpoint;
		}
		*capture = 0;
	}
	return raw;
}

static inline void
pi_uart_discard(struct pi_uart_decoder *d)
{
	if (d->used != 0) { d->broken++; }
	d->used = 0;
}

static inline void
pi_uart_decode(struct pi_uart_decoder *d, const uint8_t *bytes, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		if (d->used == 0 && bytes[i] != 0xff) { continue; }
		d->pending[d->used++] = bytes[i];
		if (d->used != 6) { continue; }
		if (d->pending[5] == 0xfe) {
			memcpy(d->axes, d->pending + 1, 4);
			if (!d->ready) { memcpy(d->first, d->axes, 4); }
			d->ready = 1;
			d->good++;
			d->used = 0;
		} else {
			d->broken++;
			unsigned next = 1;
			while (next < 6 && d->pending[next] != 0xff) { next++; }
			d->used = 6 - next;
			memmove(d->pending, d->pending + next, d->used);
		}
	}
}

#endif
