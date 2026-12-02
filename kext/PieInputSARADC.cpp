/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <IOKit/IODeviceMemory.h>
#include <kern/clock.h>
#include <pie/rockchip.h>
#include "PieInput.h"

OSDefineMetaClassAndStructors(PieInputSARADC, IOService);

enum {
	ADC_DATA = 0, ADC_CONTROL = 8, ADC_DELAY = 12,
	ADC_POWER = 1U << 3, ADC_INTERRUPT_ENABLE = 1U << 5, ADC_COMPLETE = 1U << 6,
	CRU_GATES = 0x368, CRU_ADC_GATES = (1U << 8) | (1U << 7),
	CRU_RESET = 0x460, CRU_ADC_RESET = 1U,
	ADC_TIMEOUT_US = 100, ADC_START_DELAY = 8
};

uint32_t
PieInputSARADC::readReg(unsigned offset)
{
	uint32_t value = fRegs[offset / 4];
	OSSynchronizeIO();
	return value;
}

void
PieInputSARADC::writeReg(unsigned offset, uint32_t value)
{
	fRegs[offset / 4] = value;
	OSSynchronizeIO();
}

bool
PieInputSARADC::start(IOService *provider)
{
	if (!IOService::start(provider)) { return false; }
	uint32_t handle;
	if (!PieGPIOReadPHandle(provider, &handle)) { return false; }
	struct pi_saradc description;
	if (gPieInputHub == NULL || !gPieInputHub->describeADC(handle, &description)) { return false; }
	snprintf(fConsumer, sizeof(fConsumer), "pieinput-adc-%08x", handle);
	fLock = IOLockAlloc();
	if (fLock == NULL) { return false; }
	if (provider->getProperty("pinctrl-0") != NULL) {
		fPins = true;
		if (PieGPIOApplyPinctrl(provider, fConsumer, kPieGPIOWaitNs) != kIOReturnSuccess) { return false; }
	}
	fMap = provider->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
	if (fMap == NULL || fMap->getLength() < 16) { return false; }
	fRegs = (volatile uint32_t *)fMap->getVirtualAddress();
	if (pie_rk_update(PIE_RK_CRU, CRU_GATES, CRU_ADC_GATES, 0) != kIOReturnSuccess ||
	    pie_rk_update(PIE_RK_CRU, CRU_RESET, CRU_ADC_RESET, CRU_ADC_RESET) != kIOReturnSuccess) { return false; }
	fResetAsserted = true;
	IODelay(2);
	if (pie_rk_update(PIE_RK_CRU, CRU_RESET, CRU_ADC_RESET, 0) != kIOReturnSuccess) { return false; }
	fResetAsserted = false;
	IODelay(2);
	writeReg(ADC_CONTROL, 0);
	writeReg(ADC_DELAY, ADC_START_DELAY);
	fPowered = true;
	if (!gPieInputHub->addADC(this)) { return false; }
	setProperty(PI_ADC_HANDLE, handle, 32);
	registerService();
	IOLog("pieinput: SARADC %08x ready, oscillator clock inferred as 24 MHz\n", handle);
	return true;
}

PieInputSARADC *
PieInputSARADC::copyController(uint32_t handle)
{
	const OSSymbol *key = OSSymbol::withCStringNoCopy(PI_ADC_HANDLE);
	OSNumber *number = OSNumber::withNumber(handle, 32);
	OSDictionary *match = key != NULL && number != NULL ? IOService::propertyMatching(key, number) : NULL;
	IOService *found = match != NULL ? IOService::waitForMatchingService(match, kPieGPIOWaitNs) : NULL;
	PieInputSARADC *adc = OSDynamicCast(PieInputSARADC, found);
	if (adc == NULL) { OSSafeReleaseNULL(found); }
	OSSafeReleaseNULL(match);
	OSSafeReleaseNULL(number);
	OSSafeReleaseNULL(key);
	return adc;
}

IOReturn
PieInputSARADC::convert(uint32_t channel, int32_t *raw)
{
	if (channel >= 6 || raw == NULL || fLock == NULL) { return kIOReturnBadArgument; }
	IOLockLock(fLock);
	if (!fPowered) { IOLockUnlock(fLock); return kIOReturnNotReady; }
	writeReg(ADC_CONTROL, 0);
	uint64_t start = mach_absolute_time(), deadline = start + PieInputInterval(ADC_TIMEOUT_US);
	writeReg(ADC_CONTROL, channel | ADC_POWER | ADC_INTERRUPT_ENABLE);
	bool done = false;
	for (;;) {
		uint64_t now = mach_absolute_time();
		if (now >= deadline) { break; }
		if (readReg(ADC_CONTROL) & ADC_COMPLETE) { done = true; break; }
		IODelay(1);
	}
	if (!done) { done = (readReg(ADC_CONTROL) & ADC_COMPLETE) != 0; }
	uint64_t elapsed = PieInputNanoseconds(mach_absolute_time() - start);
	if (done) {
		*raw = (int32_t)(readReg(ADC_DATA) & 1023);
		if (elapsed > fMaxNs) { fMaxNs = elapsed; }
	} else { fTimeouts++; }
	writeReg(ADC_CONTROL, 0);
	IOLockUnlock(fLock);
	return done ? kIOReturnSuccess : kIOReturnTimeout;
}

void
PieInputSARADC::statistics(uint64_t *timeouts, uint64_t *maximum)
{
	IOLockLock(fLock);
	*timeouts = fTimeouts;
	*maximum = fMaxNs;
	IOLockUnlock(fLock);
}

void
PieInputSARADC::powerDown(void)
{
	if (fLock != NULL) { IOLockLock(fLock); }
	if (fPowered) { writeReg(ADC_CONTROL, 0); fPowered = false; }
	if (fResetAsserted) {
		pie_rk_update(PIE_RK_CRU, CRU_RESET, CRU_ADC_RESET, 0);
		fResetAsserted = false;
	}
	if (fLock != NULL) { IOLockUnlock(fLock); }
}

void
PieInputSARADC::stop(IOService *provider)
{
	if (gPieInputHub != NULL) { gPieInputHub->removeADC(this); }
	if (fPins) { PieGPIOReleaseAll(fConsumer); fPins = false; }
	powerDown();
	IOService::stop(provider);
}

void
PieInputSARADC::free(void)
{
	if (fPins) { PieGPIOReleaseAll(fConsumer); fPins = false; }
	powerDown();
	OSSafeReleaseNULL(fMap);
	if (fLock != NULL) { IOLockFree(fLock); fLock = NULL; }
	IOService::free();
}
