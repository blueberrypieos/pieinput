/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PIEINPUT_SAMPLER_H
#define PIEINPUT_SAMPLER_H

#include <stdint.h>

#define PI_SAMPLER_SLOTS 32

enum pi_sample_result { PI_SAMPLE_DONE = 0, PI_SAMPLE_PENDING = 1, PI_SAMPLE_FAILED = -1 };

struct pi_sampler_ops {
	uint64_t (*clock)(void *context);
	int (*select)(void *context, unsigned slot);
	int (*start)(void *context, unsigned slot);
	int (*finish)(void *context, unsigned slot, int32_t *raw);
	void (*cancel)(void *context, unsigned slot, int timed_out);
	void (*report)(void *context, const int32_t *raw, uint32_t sampled, int complete);
};

struct pi_sampler_slot {
	uint64_t settle, first, retry, timeout;
};

enum pi_sampler_phase { PI_SAMPLER_IDLE, PI_SAMPLER_SELECT, PI_SAMPLER_SETTLE, PI_SAMPLER_CONVERT };

struct pi_sampler {
	struct pi_sampler_slot slots[PI_SAMPLER_SLOTS];
	int32_t raw[PI_SAMPLER_SLOTS];
	unsigned count, first, position;
	enum pi_sampler_phase phase;
	int running;
	uint32_t sampled;
	uint64_t period, next_cycle, cycle_start, deadline, step_start, wake;
	uint64_t cycles, overruns, failures, timeouts, checks, conversions, longest_cycle;
};

static inline unsigned
pi_sampler_current(const struct pi_sampler *s)
{
	return (s->first + s->position) % s->count;
}

static inline void
pi_sampler_configure(struct pi_sampler *s, unsigned count, uint64_t period)
{
	s->count = count > PI_SAMPLER_SLOTS ? PI_SAMPLER_SLOTS : count;
	s->period = period != 0 ? period : 1;
	s->first = s->position = 0;
	s->phase = PI_SAMPLER_IDLE;
	s->running = 0;
	s->sampled = 0;
	s->wake = 0;
}

static inline uint64_t
pi_sampler_start(struct pi_sampler *s, uint64_t at)
{
	if (s->count == 0) { return 0; }
	s->running = 1;
	s->phase = PI_SAMPLER_IDLE;
	s->next_cycle = s->wake = at != 0 ? at : 1;
	return s->wake;
}

static inline void
pi_sampler_stop(struct pi_sampler *s, const struct pi_sampler_ops *ops, void *context)
{
	if (s->running && s->phase == PI_SAMPLER_CONVERT) { ops->cancel(context, pi_sampler_current(s), 0); }
	s->running = 0;
	s->phase = PI_SAMPLER_IDLE;
	s->wake = 0;
}

static inline void
pi_sampler_end_cycle(struct pi_sampler *s, const struct pi_sampler_ops *ops, void *context, uint64_t now, int complete)
{
	if (now - s->cycle_start > s->longest_cycle) { s->longest_cycle = now - s->cycle_start; }
	s->cycles++;
	if (complete) { s->first = 0; }
	else {
		s->overruns++;
		s->first = pi_sampler_current(s);
	}
	s->phase = PI_SAMPLER_IDLE;
	s->next_cycle = s->cycle_start + s->period;
	ops->report(context, s->raw, s->sampled, complete);
}

static inline uint64_t
pi_sampler_due(struct pi_sampler *s, uint64_t at)
{
	s->wake = at < s->deadline ? at : s->deadline;
	return s->wake;
}

static inline uint64_t
pi_sampler_run(struct pi_sampler *s, const struct pi_sampler_ops *ops, void *context)
{
	if (!s->running || s->count == 0) { return 0; }
	uint64_t now = ops->clock(context);
	if (now < s->wake) { return s->wake; }
	for (;;) {
		if (s->phase != PI_SAMPLER_IDLE && now >= s->deadline) {
			if (s->phase == PI_SAMPLER_CONVERT) { ops->cancel(context, pi_sampler_current(s), 0); }
			pi_sampler_end_cycle(s, ops, context, now, 0);
			if (!s->running) { return 0; }
		}
		if (s->phase == PI_SAMPLER_IDLE) {
			if (now < s->next_cycle) { s->wake = s->next_cycle; return s->wake; }
			s->cycle_start = now - s->next_cycle < s->period ? s->next_cycle : now;
			s->deadline = s->cycle_start + s->period;
			s->position = 0;
			s->sampled = 0;
			s->phase = PI_SAMPLER_SELECT;
		}
		unsigned slot = pi_sampler_current(s);
		const struct pi_sampler_slot *timing = &s->slots[slot];
		int advance = 0;
		if (s->phase == PI_SAMPLER_SELECT) {
			if (ops->select(context, slot) != 0) { s->failures++; advance = 1; }
			else {
				now = ops->clock(context);
				s->step_start = now;
				s->wake = now + timing->settle;
				s->phase = PI_SAMPLER_SETTLE;
				if (timing->settle != 0) { return pi_sampler_due(s, s->wake); }
			}
		} else if (s->phase == PI_SAMPLER_SETTLE) {
			if (now < s->wake) { return pi_sampler_due(s, s->wake); }
			if (ops->start(context, slot) != 0) { s->failures++; advance = 1; }
			else {
				now = ops->clock(context);
				s->step_start = now;
				s->phase = PI_SAMPLER_CONVERT;
				return pi_sampler_due(s, now + timing->first);
			}
		} else {
			if (now < s->wake) { return pi_sampler_due(s, s->wake); }
			int32_t value = 0;
			s->checks++;
			int result = ops->finish(context, slot, &value);
			now = ops->clock(context);
			if (result == PI_SAMPLE_DONE) {
				s->raw[slot] = value;
				s->sampled |= 1U << slot;
				s->conversions++;
				advance = 1;
			} else if (result != PI_SAMPLE_PENDING) { s->failures++; advance = 1; }
			else if (now - s->step_start >= timing->timeout) {
				ops->cancel(context, slot, 1);
				s->timeouts++;
				advance = 1;
			} else {
				uint64_t next = now + (timing->retry != 0 ? timing->retry : 1), limit = s->step_start + timing->timeout;
				return pi_sampler_due(s, next < limit ? next : limit);
			}
		}
		if (advance) {
			s->position++;
			s->phase = PI_SAMPLER_SELECT;
			if (s->position == s->count) {
				s->position = 0;
				pi_sampler_end_cycle(s, ops, context, now, 1);
				if (!s->running) { return 0; }
			}
		}
	}
}

#endif
