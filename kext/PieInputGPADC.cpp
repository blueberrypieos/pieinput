/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <pie/sunxi.h>
#include "PieInput.h"

OSDefineMetaClassAndStructors(PieInputGPADC, PieInputADC);

enum {
	GP_SAMPLE_RATE = 0x00, GP_CONTROL = 0x04, GP_CHANNELS = 0x08, GP_FIFO_IRQ = 0x0c,
	GP_LOW_IRQ = 0x20, GP_HIGH_IRQ = 0x24, GP_DATA_IRQ = 0x28,
	GP_STATUS = 0x38, GP_DATA = 0x80,
	GP_CALIBRATE = 1U << 23, GP_ENABLE = 1U << 16, GP_CHANNEL0 = 1,
	CCU_GPADC = 0x9ec, CCU_GATE = 1, CCU_RESET_RELEASE = 1U << 16,
	GP_FIRST_US = 30, GP_RETRY_US = 20, GP_TIMEOUT_US = 2000
};

uint32_t
PieInputGPADC::readReg(unsigned offset)
{
	uint32_t value = fRegs[offset / 4];
	OSSynchronizeIO();
	return value;
}

void
PieInputGPADC::writeReg(unsigned offset, uint32_t value)
{
	fRegs[offset / 4] = value;
	OSSynchronizeIO();
}

bool
PieInputGPADC::start(IOService *provider)
{
	if (!IOService::start(provider)) { return false; }
	uint32_t handle;
	struct pi_gpadc description;
	if (!PieGPIOReadPHandle(provider, &handle) || gPieInputHub == NULL ||
	    !gPieInputHub->describeGPADC(handle, &description)) { return false; }
	snprintf(fConsumer, sizeof(fConsumer), "pieinput-adc-%08x", handle);
	fLock = IOLockAlloc();
	if (fLock == NULL) { return false; }
	if (provider->getProperty("pinctrl-0") != NULL) {
		fPins = true;
		if (PieGPIOApplyPinctrl(provider, fConsumer, kPieGPIOWaitNs) != kIOReturnSuccess) { return false; }
	}
	fMap = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
	if (fMap == NULL || fMap->getLength() < 0x84) {
		IOLog("pieinput: GPADC register map failed\n");
		return false;
	}
	fRegs = (volatile uint32_t *)fMap->getVirtualAddress();
	if (pie_sunxi_update(PIE_SUNXI_CCU, CCU_GPADC, CCU_GATE, CCU_GATE) != kIOReturnSuccess ||
	    pie_sunxi_update(PIE_SUNXI_CCU, CCU_GPADC, CCU_RESET_RELEASE, 0) != kIOReturnSuccess) {
		IOLog("pieinput: GPADC clock/reset failed\n");
		return false;
	}
	fResetAsserted = true;
	IODelay(2);
	if (pie_sunxi_update(PIE_SUNXI_CCU, CCU_GPADC, CCU_RESET_RELEASE, CCU_RESET_RELEASE) != kIOReturnSuccess) {
		IOLog("pieinput: GPADC reset release failed\n");
		return false;
	}
	fResetAsserted = false;
	IODelay(2);
	fPowered = true;
	writeReg(GP_CONTROL, GP_CALIBRATE);
	writeReg(GP_CHANNELS, 0);
	writeReg(GP_FIFO_IRQ, 0);
	writeReg(GP_LOW_IRQ, 0);
	writeReg(GP_HIGH_IRQ, 0);
	writeReg(GP_DATA_IRQ, 0);
	writeReg(GP_STATUS, GP_CHANNEL0);
	if (!setProperty(PI_ADC_HANDLE, handle, 32) || !gPieInputHub->addADC(this)) { return false; }
	registerService();
	IOLog("pieinput: GPADC %08x ready, rate %08x, timeout %u us\n", handle, readReg(GP_SAMPLE_RATE), GP_TIMEOUT_US);
	return true;
}

IOReturn
PieInputGPADC::begin(uint32_t channel)
{
	if (channel != 0 || fLock == NULL) { return kIOReturnBadArgument; }
	IOLockLock(fLock);
	IOReturn result = fBusy ? kIOReturnBusy : !fPowered ? kIOReturnOffline : kIOReturnSuccess;
	if (result == kIOReturnSuccess) {
		writeReg(GP_CONTROL, GP_CALIBRATE);
		writeReg(GP_STATUS, GP_CHANNEL0);
		writeReg(GP_CHANNELS, GP_CHANNEL0);
		writeReg(GP_DATA_IRQ, GP_CHANNEL0);
		fBusy = true;
		fBegan = mach_absolute_time();
		writeReg(GP_CONTROL, GP_CALIBRATE | GP_ENABLE);
	}
	IOLockUnlock(fLock);
	return result;
}

IOReturn
PieInputGPADC::finish(int32_t *raw)
{
	if (raw == NULL || fLock == NULL) { return kIOReturnBadArgument; }
	IOLockLock(fLock);
	IOReturn result = kIOReturnSuccess;
	if (!fBusy) { result = kIOReturnNotOpen; }
	else if (!fPowered) { result = kIOReturnOffline; finished(false, false); }
	else if ((readReg(GP_STATUS) & GP_CHANNEL0) == 0) { result = kIOReturnNotReady; }
	else {
		*raw = (int32_t)(readReg(GP_DATA) & 0xfff);
		idle();
		finished(true, false);
	}
	IOLockUnlock(fLock);
	return result;
}

void
PieInputGPADC::cancel(bool timedOut)
{
	if (fLock == NULL) { return; }
	IOLockLock(fLock);
	if (fBusy) {
		if (fPowered) { idle(); }
		finished(false, timedOut);
	}
	IOLockUnlock(fLock);
}

PieInputADC::Timing
PieInputGPADC::timing(void)
{
	return { GP_FIRST_US, GP_RETRY_US, GP_TIMEOUT_US };
}

void
PieInputGPADC::idle(void)
{
	writeReg(GP_CONTROL, GP_CALIBRATE);
	writeReg(GP_DATA_IRQ, 0);
	writeReg(GP_CHANNELS, 0);
	writeReg(GP_STATUS, GP_CHANNEL0);
}

void
PieInputGPADC::powerDown(void)
{
	if (fLock != NULL) { IOLockLock(fLock); }
	if (fPowered) {
		writeReg(GP_CONTROL, 0);
		writeReg(GP_DATA_IRQ, 0);
		writeReg(GP_CHANNELS, 0);
		writeReg(GP_STATUS, GP_CHANNEL0);
		fPowered = false;
	}
	if (fResetAsserted) {
		pie_sunxi_update(PIE_SUNXI_CCU, CCU_GPADC, CCU_RESET_RELEASE, CCU_RESET_RELEASE);
		fResetAsserted = false;
	}
	if (fLock != NULL) { IOLockUnlock(fLock); }
}

void
PieInputGPADC::stop(IOService *provider)
{
	if (gPieInputHub != NULL) { gPieInputHub->removeADC(this); }
	powerDown();
	if (fPins) { PieGPIOReleaseAll(fConsumer); fPins = false; }
	IOService::stop(provider);
}

void
PieInputGPADC::free(void)
{
	powerDown();
	if (fPins) { PieGPIOReleaseAll(fConsumer); fPins = false; }
	OSSafeReleaseNULL(fMap);
	if (fLock != NULL) { IOLockFree(fLock); fLock = NULL; }
	IOService::free();
}
