/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <pie/i2c.h>
#include "PieInput.h"
#include "../core/pieinput_aw20036.h"

enum { POWER_US = 10000 };

SYSCTL_DECL(_hw);
SYSCTL_NODE(_hw, OID_AUTO, lights, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_NOAUTO, NULL, "coloured lights");

IOLock *gPieInputLightsLock;
static unsigned sLights;
static uint8_t sPower[16];
static bool sPowered;

class PieInputLights : public IOService
{
	OSDeclareDefaultStructors(PieInputLights);
public:
	bool start(IOService *) APPLE_KEXT_OVERRIDE;
	void stop(IOService *) APPLE_KEXT_OVERRIDE;
	void free(void) APPLE_KEXT_OVERRIDE;
	int control(struct sysctl_req *);
private:
	IOService *fDevice;
	IOLock *fLock;
	uint32_t fColour;
	bool fLines, fWorks, fCounted;
	char fConsumer[32], fName[16];
	struct sysctl_oid fControl;
	const char *setUp(void);
	bool cells(const char *property, uint8_t line[16]);
	bool raise(void);
	bool enable(bool value);
	static int read(void *, uint8_t, uint8_t *);
	static int write(void *, uint8_t, uint8_t);
	static void pause(void *, unsigned);
	static const struct pi_aw_ops ops;
};

OSDefineMetaClassAndStructors(PieInputLights, IOService);

const struct pi_aw_ops PieInputLights::ops = { read, write, pause };
static const char kPower[] = "pieinput-lights";

static int
lightsControl SYSCTL_HANDLER_ARGS
{
	return ((PieInputLights *)arg1)->control(req);
}

static const struct sysctl_oid controlTemplate = SYSCTL_STRUCT_INIT(_hw_lights, OID_AUTO, colour,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_NOAUTO, NULL, 0, lightsControl, "I", "a colour, 0xRRGGBB");

int
PieInputLights::read(void *context, uint8_t reg, uint8_t *value)
{
	return pie_i2c_transfer((struct pie_i2c_device *)((PieInputLights *)context)->fDevice, &reg, 1, value, 1);
}

int
PieInputLights::write(void *context, uint8_t reg, uint8_t value)
{
	const uint8_t message[2] = { reg, value };
	return pie_i2c_transfer((struct pie_i2c_device *)((PieInputLights *)context)->fDevice, message, 2, NULL, 0);
}

void
PieInputLights::pause(void *, unsigned us)
{
	IOSleep((us + 999) / 1000);
}

int
PieInputLights::control(struct sysctl_req *req)
{
	int32_t wanted = 0;
	IOLockLock(fLock);
	int32_t now = (int32_t)fColour;
	IOLockUnlock(fLock);
	int error = SYSCTL_OUT(req, &now, sizeof(now));
	if (error != 0 || req->newptr == 0) { return error; }
	if (req->newlen != sizeof(wanted)) { return EINVAL; }
	if ((error = SYSCTL_IN(req, &wanted, sizeof(wanted))) != 0) { return error; }
	if (wanted < 0 || wanted > 0xffffff) { return EINVAL; }
	IOLockLock(fLock);
	error = fWorks ? pi_aw_show(&ops, this, (uint32_t)wanted, PI_AW_MAX_DIMMER) : ENXIO;
	if (error == 0) { fColour = (uint32_t)wanted; }
	IOLockUnlock(fLock);
	return error;
}

bool
PieInputLights::cells(const char *property, uint8_t line[16])
{
	OSData *data = OSDynamicCast(OSData, fDevice->getProperty(property));
	if (data == NULL || (data->getLength() != 12 && data->getLength() != 16)) { return false; }
	bzero(line, 16);
	memcpy(line, data->getBytesNoCopy(), data->getLength());
	return true;
}

bool
PieInputLights::raise(void)
{
	uint8_t line[16];
	if (!cells("power-gpios", line)) { return false; }
	IOLockLock(gPieInputLightsLock);
	bool done = !sPowered || memcmp(line, sPower, sizeof(line)) == 0;
	if (done) {
		memcpy(sPower, line, sizeof(line));
		sPowered = true;
		done = PieGPIOSetLine(line, true, kPower, kPieGPIOWaitNs) == kIOReturnSuccess;
	}
	IOLockUnlock(gPieInputLightsLock);
	pause(this, POWER_US);
	return done;
}

bool
PieInputLights::enable(bool value)
{
	uint8_t line[16];
	if (!cells("enable-gpios", line)) { return false; }
	bool done = PieGPIOSetLine(line, value, fConsumer, value ? kPieGPIOWaitNs : 0) == kIOReturnSuccess;
	pause(this, POWER_US);
	return done;
}

const char *
PieInputLights::setUp(void)
{
	OSData *label = OSDynamicCast(OSData, fDevice->getProperty("label"));
	if (label == NULL || label->getLength() < 2 || label->getLength() > sizeof(fName)) { return "they have no name"; }
	snprintf(fName, sizeof(fName), "%.*s", (int)label->getLength(), (const char *)label->getBytesNoCopy());
	fLines = true;
	if (PieGPIOApplyPinctrl(fDevice, fConsumer, kPieGPIOWaitNs) != kIOReturnSuccess ||
	    !raise() || !enable(true)) { return "their pins are not there"; }
	int error = pi_aw_begin(&ops, this);
	return error == 0 ? NULL : error == 1 ? "it is another chip" : "the chip does not answer";
}

bool
PieInputLights::start(IOService *provider)
{
	uint32_t handle;
	if (!IOService::start(provider)) { return false; }
	if (!PieGPIOReadPHandle(provider, &handle)) {
		IOService::stop(provider);
		return false;
	}
	fDevice = provider;
	snprintf(fConsumer, sizeof(fConsumer), "pieinput-%08x", handle);
	fLock = IOLockAlloc();
	IOLockLock(gPieInputLightsLock);
	if (sLights++ == 0) { sysctl_register_oid(&sysctl__hw_lights); }
	IOLockUnlock(gPieInputLightsLock);
	fCounted = true;
	const char *problem = fLock != NULL ? setUp() : "no memory";
	if (problem != NULL) {
		IOLog("pieinput: lights: %s\n", problem);
		stop(provider);
		return false;
	}
	fWorks = true;
	fControl = controlTemplate;
	fControl.oid_name = fName;
	fControl.oid_arg1 = this;
	sysctl_register_oid(&fControl);
	IOLog("pieinput: lights %s ready\n", fName);
	registerService();
	return true;
}

void
PieInputLights::stop(IOService *provider)
{
	if (fWorks) {
		sysctl_unregister_oid(&fControl);
		(void)pi_aw_show(&ops, this, 0, 0);
		fWorks = false;
	}
	if (fLines) {
		if (!enable(false)) { IOLog("pieinput: lights %s are not switched off\n", fName); }
		PieGPIOReleaseAll(fConsumer);
	}
	if (fCounted) {
		IOLockLock(gPieInputLightsLock);
		if (--sLights == 0) {
			if (sPowered && PieGPIOSetLine(sPower, false, kPower, 0) != kIOReturnSuccess) {
				IOLog("pieinput: the lights keep their power\n");
			}
			sPowered = false;
			PieGPIOReleaseAll(kPower);
			sysctl_unregister_oid(&sysctl__hw_lights);
		}
		IOLockUnlock(gPieInputLightsLock);
		fCounted = false;
	}
	fLines = false;
	IOService::stop(provider);
}

void
PieInputLights::free(void)
{
	if (fLock != NULL) { IOLockFree(fLock); fLock = NULL; }
	IOService::free();
}
