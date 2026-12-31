/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <kern/thread.h>
#include <pie/spi.h>
#include "PieInput.h"

enum {
	AXES_US = 4000, IDLE_US = 1000000, HELD_US = 100000,
	QUIET_US = 5000000, QUIET_MAX_US = 60000000,
	SETTLE_US = 20000, RESET_US = 5000, BOOT_US = 100000, RELEASE_US = 10000,
	STARTS = 3, FIRST_READS = 50, RELEASES = 10
};

const struct pi_mcu_ops PieInputMCU::ops = { write, read, pause };

int
PieInputMCU::write(void *context, uint16_t word)
{
	PieInputMCU *self = (PieInputMCU *)context;
	return pie_spi_transfer((struct pie_spi_device *)self->fDevice, &word, NULL, 1, 16);
}

int
PieInputMCU::read(void *context, uint16_t *word)
{
	PieInputMCU *self = (PieInputMCU *)context;
	return pie_spi_transfer((struct pie_spi_device *)self->fDevice, NULL, word, 1, 16);
}

void
PieInputMCU::pause(void *context, unsigned us)
{
	assert_wait_deadline((event_t)context, THREAD_UNINT, mach_absolute_time() + PieInputInterval(us));
	thread_block(THREAD_CONTINUE_NULL);
}

bool
PieInputMCU::setLine(const uint8_t *cells, bool value)
{
	return PieGPIOSetLine(cells, value, fConsumer, fWaitNs) == kIOReturnSuccess;
}

bool
PieInputMCU::powerOn(void)
{
	bool good = setLine(fConfig->boot[0], true) && setLine(fConfig->boot[1], false) && setLine(fConfig->reset, false);
	for (unsigned i = 0; i < fConfig->power_count && good; i++) { good = setLine(fConfig->power[i], false); }
	pause(this, SETTLE_US);
	for (unsigned i = 0; i < fConfig->power_count && good; i++) { good = setLine(fConfig->power[i], true); }
	pause(this, SETTLE_US);
	return good;
}

int
PieInputMCU::begin(void)
{
	if (!setLine(fConfig->reset, true)) { return -1; }
	pause(this, RESET_US);
	if (!setLine(fConfig->reset, false)) { return -1; }
	pause(this, BOOT_US);
	return pi_mcu_begin(&ops, this);
}

void
PieInputMCU::count(uint64_t *counter)
{
	IOLockLock(fLock);
	(*counter)++;
	IOLockUnlock(fLock);
}

bool
PieInputMCU::watchLine(Ready &ready, const uint8_t *cells, PieGPIOEdgeFn fn)
{
	ready.controller = PieGPIOCopyLineController(cells, &ready.line, &ready.activeLow, kPieGPIOWaitNs);
	if (ready.controller == NULL) { return false; }
	PieGPIOKernelEdges request = { ready.line, ready.activeLow, true, false, fConsumer, fn, this };
	return PieGPIOCall(ready.controller, kPieGPIORequestEdges, &request, NULL, NULL) == kIOReturnSuccess;
}

bool
PieInputMCU::lineActive(const Ready &ready)
{
	uint32_t pin = 0;
	return PieGPIOCall(ready.controller, kPieGPIOGetValue, (void *)(uintptr_t)ready.line, &pin, NULL) ==
	    kIOReturnSuccess && (pin != 0) != ready.activeLow;
}

bool
PieInputMCU::releaseLines(void)
{
	bool done = true;
	for (Ready &ready : fLines) {
		if (ready.controller == NULL) { continue; }
		bool released = false;
		for (unsigned i = 0; i < RELEASES && !released; i++) {
			if (i != 0) { pause(this, RELEASE_US); }
			IOReturn result = PieGPIOCall(ready.controller, kPieGPIORelease, (void *)fConsumer, NULL, NULL);
			released = result == kIOReturnSuccess || (result == kIOReturnNotReady && ready.controller->isInactive());
		}
		if (released) {
			ready.controller->release();
			ready.controller = NULL;
		} else { done = false; }
	}
	return done;
}

bool
PieInputMCU::start(PieInputHub *hub, unsigned node, IOService *device, const struct pi_mcu *config, const char *consumer)
{
	fHub = hub;
	fNode = node;
	fDevice = device;
	fConfig = config;
	fConsumer = consumer;
	fWaitNs = kPieGPIOWaitNs;
	fLock = IOLockAlloc();
	if (fLock == NULL) { return false; }
	const char *problem = powerOn() ? NULL : "its pins are not there";
	int result = 0;
	for (unsigned i = 0; i < STARTS && problem == NULL && (result = begin()) != 1; i++) { }
	if (problem == NULL && result != 1) { problem = result < 0 ? "its bus does not work" : "it does not answer"; }
	bool buttons = false, axes = false;
	for (unsigned i = 0; i < FIRST_READS && problem == NULL && !(buttons && axes); i++) {
		if (i != 0) { pause(this, SETTLE_US); }
		buttons = buttons || readButtons();
		axes = axes || readAxes();
	}
	if (problem == NULL && !buttons) { problem = "it has no buttons"; }
	if (problem == NULL && !axes) { IOLog("pieinput: gamepad controller: %s\n", "no axes yet"); }
	if (problem == NULL && (!watchLine(fLines[0], fConfig->buttons_ready, buttonsEdge) ||
	    !watchLine(fLines[1], fConfig->axes_ready, axesEdge))) { problem = "its lines give no edges"; }
	IOLockLock(fLock);
	fButtonsReady = fAxesReady = true;
	IOLockUnlock(fLock);
	fWaitNs = 0;
	thread_t thread;
	if (problem == NULL) {
		fRunning = true;
		if (kernel_thread_start(threadEntry, this, &thread) == KERN_SUCCESS) { thread_deallocate(thread); }
		else {
			fRunning = false;
			problem = "no thread";
		}
	}
	if (problem != NULL) {
		IOLog("pieinput: gamepad controller: %s\n", problem);
		(void)stop();
		return false;
	}
	return true;
}

bool
PieInputMCU::stop(void)
{
	if (fLock == NULL) { return true; }
	IOLockLock(fLock);
	fQuit = true;
	IOLockWakeup(fLock, &fQuit, false);
	while (fRunning) { IOLockSleep(fLock, &fRunning, THREAD_UNINT); }
	IOLockUnlock(fLock);
	for (unsigned i = 0; i < fConfig->power_count; i++) { (void)setLine(fConfig->power[i], false); }
	pause(this, SETTLE_US);
	if (!releaseLines()) {
		IOLog("pieinput: gamepad controller: %s\n", "its lines are not released, its memory stays");
		return false;
	}
	PieGPIOReleaseAll(fConsumer);
	IOLockFree(fLock);
	fLock = NULL;
	return true;
}

void
PieInputMCU::setOpen(bool open, bool watch)
{
	IOLockLock(fLock);
	fOpen = open;
	fWatch = watch;
	IOLockWakeup(fLock, &fQuit, false);
	IOLockUnlock(fLock);
}

void
PieInputMCU::statistics(uint64_t *reports, uint64_t *errors, uint64_t *restarts)
{
	IOLockLock(fLock);
	*reports = fReports;
	*errors = fErrors;
	*restarts = fRestarts;
	IOLockUnlock(fLock);
}

void
PieInputMCU::buttonsEdge(void *context, uint32_t, bool)
{
	PieInputMCU *self = (PieInputMCU *)context;
	IOLockLock(self->fLock);
	self->fButtonsReady = true;
	IOLockWakeup(self->fLock, &self->fQuit, false);
	IOLockUnlock(self->fLock);
}

void
PieInputMCU::axesEdge(void *context, uint32_t, bool)
{
	PieInputMCU *self = (PieInputMCU *)context;
	IOLockLock(self->fLock);
	self->fAxesReady = true;
	if (self->fOpen || self->fWatch) { IOLockWakeup(self->fLock, &self->fQuit, false); }
	IOLockUnlock(self->fLock);
}

void
PieInputMCU::threadEntry(void *context, wait_result_t)
{
	PieInputMCU *self = (PieInputMCU *)context;
	self->run();
	IOLockLock(self->fLock);
	self->fRunning = false;
	IOLockWakeup(self->fLock, &self->fRunning, false);
	IOLockUnlock(self->fLock);
	thread_terminate(current_thread());
}

bool
PieInputMCU::readButtons(void)
{
	for (unsigned i = 0; i < PI_MCU_TRIES; i++) {
		uint16_t value, again;
		if (pi_mcu_buttons(&ops, this, &value) == 1 && ((fButtons & ~value) == 0 ||
		    (pi_mcu_buttons(&ops, this, &again) == 1 && again == value))) {
			fButtons = value;
			fHub->mcuButtons(fNode, value);
			return true;
		}
		count(&fErrors);
	}
	return false;
}

void
PieInputMCU::restChannels(unsigned known)
{
	uint64_t now = mach_absolute_time();
	unsigned rest = 0;
	for (unsigned a = 0; a < PI_MCU_CHANNELS; a++) {
		unsigned bit = 1U << a;
		if (known & bit) {
			fBad &= ~bit;
			fResting &= ~bit;
		} else if ((fBad & bit) == 0) {
			fBad |= bit;
			fBadAt[a] = now;
		} else if ((fResting & bit) == 0 && now - fBadAt[a] >= PieInputInterval(QUIET_US)) { rest |= bit; }
	}
	if (rest == 0) { return; }
	fResting |= rest;
	fKnown &= ~rest;
	fHub->mcuRest(fNode, rest);
	if (rest & ~fTold) { IOLog("pieinput: gamepad controller: %s\n", "a channel is out of range, its axis rests"); }
	fTold |= rest;
}

bool
PieInputMCU::readAxes(void)
{
	bool doubt = false;
	for (unsigned i = 0; i < PI_MCU_TRIES; i++) {
		uint16_t axes[PI_MCU_CHANNELS];
		unsigned known = 0;
		int result = pi_mcu_axes(&ops, this, axes, &known);
		if (result == 1 || (result == 2 && doubt)) {
			for (unsigned a = 0; a < PI_MCU_CHANNELS; a++) { if (known & (1U << a)) { fAxes[a] = axes[a]; } }
			fKnown |= known;
			count(&fReports);
			fHub->mcuAxes(fNode, fAxes, fKnown);
			restChannels(known);
			return true;
		}
		doubt = result == 2;
		if (!doubt) { count(&fErrors); }
	}
	return false;
}

void
PieInputMCU::run(void)
{
	const uint64_t held = PieInputInterval(HELD_US);
	uint64_t axesAt = 0, buttonsAt = 0, tickAt = 0, heardAt = 0, failedAt = 0, quiet = PieInputInterval(QUIET_US);
	bool wasOpen = false, wasWatched = false, again = false, failing = false, down = false;
	for (;;) {
		IOLockLock(fLock);
		bool buttons = false, axes = false, silent = false, tick = false;
		while (!fQuit) {
			uint64_t now = mach_absolute_time(), next = UINT64_MAX;
			bool watched = fOpen || fWatch;
			if (fOpen != wasOpen || watched != wasWatched) {
				if ((fOpen && !wasOpen) || (watched && !wasWatched)) { fButtonsReady = fAxesReady = true; }
				if (watched && !wasWatched) { heardAt = now; }
				wasOpen = fOpen;
				wasWatched = watched;
			}
			uint64_t axesDue = watched && fAxesReady && !down ?
			    axesAt + PieInputInterval(fOpen ? AXES_US : IDLE_US) : UINT64_MAX;
			uint64_t buttonsDue = down ? UINT64_MAX : fButtonsReady ? now : again ? buttonsAt + held : UINT64_MAX;
			uint64_t tickDue = fOpen && fWatch ? tickAt + held : UINT64_MAX;
			uint64_t silentDue = watched ? heardAt + quiet : UINT64_MAX;
			if ((failing || down) && failedAt + quiet < silentDue) { silentDue = failedAt + quiet; }
			silent = now >= silentDue;
			buttons = !silent && now >= buttonsDue;
			axes = !silent && now >= axesDue;
			tick = now >= tickDue;
			if (silent || buttons || axes || tick) { break; }
			const uint64_t dues[] = { axesDue, buttonsDue, tickDue, silentDue };
			for (uint64_t due : dues) { next = due < next ? due : next; }
			if (next != UINT64_MAX) { IOLockSleepDeadline(fLock, &fQuit, next, THREAD_UNINT); }
			else { IOLockSleep(fLock, &fQuit, THREAD_UNINT); }
		}
		if (buttons) { fButtonsReady = false; }
		if (axes) { fAxesReady = false; }
		if (silent) { fRestarts++; }
		bool quit = fQuit;
		IOLockUnlock(fLock);
		if (quit) { return; }
		if (silent) {
			fHub->mcuLost(fNode);
			fButtons = 0;
			fKnown = 0;
			int result = begin();
			IOLog("pieinput: gamepad controller was silent, restarted: %s\n", result == 1 ? "runs" : "no answer");
			heardAt = failedAt = mach_absolute_time();
			quiet = 2 * quiet < PieInputInterval(QUIET_MAX_US) ? 2 * quiet : PieInputInterval(QUIET_MAX_US);
			down = result != 1;
			again = failing = false;
			IOLockLock(fLock);
			fButtonsReady = fAxesReady = true;
			IOLockUnlock(fLock);
		}
		if (buttons) {
			bool good = readButtons();
			buttonsAt = mach_absolute_time();
			if (!good && !failing) { failedAt = buttonsAt; }
			if (good && failing && !wasWatched) { quiet = PieInputInterval(QUIET_US); }
			failing = !good;
			again = !good || fButtons != 0 || lineActive(fLines[0]);
		}
		if (axes) {
			axesAt = mach_absolute_time();
			if (readAxes()) {
				heardAt = mach_absolute_time();
				if (!failing) { quiet = PieInputInterval(QUIET_US); }
			}
			if (lineActive(fLines[1])) {
				IOLockLock(fLock);
				fAxesReady = true;
				IOLockUnlock(fLock);
			}
		}
		if (tick) {
			tickAt = mach_absolute_time();
			fHub->mcuTick();
		}
	}
}
