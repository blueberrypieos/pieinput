/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <pie/rockchip.h>
#include "PieInput.h"

OSDefineMetaClassAndStructors(PieInputUART, IOService);

enum {
	CRU_SELECT = 0x1d0, CRU_SELECT_MASK = 3U << 12, CRU_OSCILLATOR = 2U << 12,
	CRU_GATES = 0x36c, CRU_UART_GATES = (1U << 15) | (1U << 12),
	GRF_ROUTE = 0x30c, GRF_UART1_ROUTE = 1U << 8
};

uint32_t
PieInputUART::readReg(unsigned offset)
{
	uint32_t value = fRegs[offset / 4];
	OSSynchronizeIO();
	return value;
}

void
PieInputUART::writeReg(unsigned offset, uint32_t value)
{
	fRegs[offset / 4] = value;
	OSSynchronizeIO();
}

IOService *
PieInputUART::probe(IOService *provider, SInt32 *score)
{
	uint32_t handle;
	if (gPieInputHub == NULL || !PieGPIOReadPHandle(provider, &handle) ||
	    !gPieInputHub->acceptsUART(handle)) { return NULL; }
	return IOService::probe(provider, score);
}

bool
PieInputUART::start(IOService *provider)
{
	if (!IOService::start(provider) || gPieInputHub == NULL || !PieGPIOReadPHandle(provider, &fHandle)) { return false; }
	fStarted = gPieInputHub->startNode(provider, this);
	if (fStarted) { registerService(); }
	return fStarted;
}

bool
PieInputUART::configure(IOService *provider, const struct pi_uart &description)
{
	fLock = IOLockAlloc();
	if (fLock == NULL) { return false; }
	fMap = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
	if (fMap == NULL || fMap->getLength() != description.size ||
	    fMap->getPhysicalAddress() != 0xfe650000ULL) { return false; }
	fRegs = (volatile uint32_t *)fMap->getVirtualAddress();
	if (pie_rk_read(PIE_RK_CRU, CRU_SELECT, &fClockSelect) != kIOReturnSuccess ||
	    pie_rk_read(PIE_RK_CRU, CRU_GATES, &fClockGates) != kIOReturnSuccess ||
	    pie_rk_read(PIE_RK_GRF, GRF_ROUTE, &fRoute) != kIOReturnSuccess) { return false; }
	fRestore = true;
	snprintf(fConsumer, sizeof(fConsumer), "pieinput-uart-%08x", fHandle);
	fPins = true;
	if (PieGPIOApplyPinctrl(provider, fConsumer, kPieGPIOWaitNs) != kIOReturnSuccess ||
	    pie_rk_update(PIE_RK_GRF, GRF_ROUTE, GRF_UART1_ROUTE, 0) != kIOReturnSuccess ||
	    pie_rk_update(PIE_RK_CRU, CRU_SELECT, CRU_SELECT_MASK, CRU_OSCILLATOR) != kIOReturnSuccess ||
	    pie_rk_update(PIE_RK_CRU, CRU_GATES, CRU_UART_GATES, 0) != kIOReturnSuccess) {
		return false;
	}
	fPowered = true;
	uint64_t deadline = mach_absolute_time() + PieInputInterval(10000);
	uint32_t divisor = pi_uart_divisor(PI_UART_CLOCK, description.speed);
	struct pi_uart_io io = {
		this,
		[](void *context, unsigned reg) { return ((PieInputUART *)context)->readReg(reg); },
		[](void *context, unsigned reg, uint32_t value) { ((PieInputUART *)context)->writeReg(reg, value); },
		[](void *) { return mach_absolute_time(); },
		[](void *, unsigned us) { if (us >= 1000) { IOSleep(us / 1000); } else { IODelay(us); } }
	};
	if (!pi_uart_configure(&io, divisor, deadline)) {
		IOLog("pieinput: UART1 line setup timed out\n");
		return false;
	}
	IOLog("pieinput: UART1 sticks ready, 9600 baud, 8N1\n");
	return true;
}

bool
PieInputUART::snapshot(int32_t raw[4], int32_t first[4])
{
	IOLockLock(fLock);
	if (!fPowered) { IOLockUnlock(fLock); return false; }
	for (unsigned i = 0; i < PI_UART_FIFO; i++) {
		uint32_t status = readReg(PI_UART_LSR);
		if (status & PI_UART_FE) { fFraming++; }
		if (status & PI_UART_OE) {
			fOverruns++;
			pi_uart_discard(&fDecoder);
			writeReg(PI_UART_FCR, PI_UART_FIFO_RESET);
			break;
		}
		bool error = (status & (PI_UART_FE | PI_UART_PE | PI_UART_BI)) != 0;
		if (error) { pi_uart_discard(&fDecoder); }
		if (!(status & PI_UART_DR)) { break; }
		uint8_t byte = (uint8_t)readReg(PI_UART_DATA);
		if (error) { continue; }
		pi_uart_decode(&fDecoder, &byte, 1);
	}
	bool ready = fDecoder.ready != 0;
	if (ready) {
		for (unsigned i = 0; i < 4; i++) { raw[i] = fDecoder.axes[i]; first[i] = fDecoder.first[i]; }
	}
	IOLockUnlock(fLock);
	return ready;
}

void
PieInputUART::statistics(uint64_t values[4])
{
	IOLockLock(fLock);
	values[0] = fOverruns;
	values[1] = fFraming;
	values[2] = fDecoder.broken;
	values[3] = fDecoder.good;
	IOLockUnlock(fLock);
}

void
PieInputUART::quiesce(void)
{
	if (fLock != NULL) { IOLockLock(fLock); }
	if (fPowered) {
		writeReg(PI_UART_SRR, PI_UART_RESET);
		IODelay(2);
		writeReg(PI_UART_IER, 0);
		writeReg(PI_UART_FCR, 0);
		fPowered = false;
	}
	if (fRestore) {
		IOReturn select = pie_rk_update(PIE_RK_CRU, CRU_SELECT, CRU_SELECT_MASK, fClockSelect);
		IOReturn gates = pie_rk_update(PIE_RK_CRU, CRU_GATES, CRU_UART_GATES, fClockGates);
		IOReturn route = pie_rk_update(PIE_RK_GRF, GRF_ROUTE, GRF_UART1_ROUTE, fRoute);
		fRestore = select != kIOReturnSuccess || gates != kIOReturnSuccess || route != kIOReturnSuccess;
		if (fRestore) { IOLog("pieinput: UART1 clock or route restore failed\n"); }
	}
	if (fLock != NULL) { IOLockUnlock(fLock); }
	if (fPins) { PieGPIOReleaseAll(fConsumer); fPins = false; }
}

void
PieInputUART::stop(IOService *provider)
{
	if (fStarted && gPieInputHub != NULL) { gPieInputHub->stopNode(fHandle); fStarted = false; }
	quiesce();
	IOService::stop(provider);
}

void
PieInputUART::free(void)
{
	quiesce();
	OSSafeReleaseNULL(fMap);
	if (fLock != NULL) { IOLockFree(fLock); fLock = NULL; }
	IOService::free();
}
