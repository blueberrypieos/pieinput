/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#include <kern/clock.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include "PieInput.h"

PieInputHub *gPieInputHub;

static int
inputOpen(struct evdev_dev *device)
{
	return ((PieInputHub *)evdev_get_softc(device))->opened(true);
}

static int
inputClose(struct evdev_dev *device)
{
	return ((PieInputHub *)evdev_get_softc(device))->opened(false);
}

static const struct evdev_methods inputMethods = {
	.ev_open = inputOpen, .ev_close = inputClose,
};

static int
inputControl SYSCTL_HANDLER_ARGS
{
	return ((PieInputHub *)arg1)->control(arg2, req);
}

SYSCTL_DECL(_hw);
static const struct sysctl_oid nodeTemplate = SYSCTL_STRUCT_INIT(_hw, OID_AUTO, pieinput,
    CTLTYPE_NODE | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_NOAUTO, NULL, 0, NULL, "N", "PIE input");
static const struct sysctl_oid valueTemplate = SYSCTL_STRUCT_INIT(_hw, OID_AUTO, value,
    CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_NOAUTO, NULL, 0, inputControl, "I", "PIE input value");

enum {
	CTL_SETTLE, CTL_POLL, CTL_RAW, CTL_ADC_TIMEOUTS, CTL_ADC_MAX, CTL_CYCLE_MAX, CTL_ADC_MIN, CTL_STEP_MAX,
	CTL_OVERRUNS, CTL_CONVERSIONS, CTL_CHECKS,
	CTL_MCU_REPORTS, CTL_MCU_ERRORS, CTL_MCU_RESTARTS,
	CTL_UART_OVERRUNS, CTL_UART_FRAMING, CTL_UART_BROKEN, CTL_UART_GOOD, CTL_AXIS = 256
};
enum { AXIS_MIN, AXIS_CENTER, AXIS_MAX, AXIS_FLAT, AXIS_INVERT, AXIS_TRIGGER, AXIS_FIELDS };
static_assert(PI_INPUT_OIDS == 2 + CTL_UART_GOOD + (1 + AXIS_FIELDS) * PI_MAX_AXES, "root, counters and axes");
static_assert(EV_KEY == 1 && EV_SW == 5 && SW_MAX == 0x11, "DT input types and switch limit match evdev");

PieInputHub *
PieInputHub::fromOwner(OSObject *owner)
{
	return *(PieInputHub *const *)((OSData *)owner)->getBytesNoCopy();
}

bool
PieInputHub::init(void)
{
	fSettleUs = 50;
	fAcceptEdges = true;
	int console = 0;
	fConsole = PE_parse_boot_argn("pieinput.console", &console, sizeof(console)) && console == 1;
	fLifecycle = IOLockAlloc();
	fEdgeLock = IOSimpleLockAlloc();
	PieInputHub *self = this;
	fContext = OSData::withBytes(&self, sizeof(self));
	fLoop = IOWorkLoop::workLoop();
	fSetOutput = OSSymbol::withCStringNoCopy(kPieGPIOSetOutput);
	if (fLifecycle == NULL || fEdgeLock == NULL || fContext == NULL || fLoop == NULL || fSetOutput == NULL) { return false; }
	fGate = IOCommandGate::commandGate(fContext);
	fEdges = IOInterruptEventSource::interruptEventSource(fContext, edgeAction);
	fAssemblyTimer = IOTimerEventSource::timerEventSource(fContext, assemblyAction);
	fPollTimer = IOTimerEventSource::timerEventSource(fContext, pollAction);
	fDebounceTimer = IOTimerEventSource::timerEventSource(fContext, debounceAction);
	fSources[0] = fGate;
	fSources[1] = fEdges;
	fSources[2] = fAssemblyTimer;
	fSources[3] = fPollTimer;
	fSources[4] = fDebounceTimer;
	for (unsigned i = 0; i < 5; i++) {
		if (fSources[i] == NULL || fLoop->addEventSource(fSources[i]) != kIOReturnSuccess) { return false; }
		fAdded |= 1U << i;
	}
	return fTree.load() && collect();
}

bool
PieInputHub::collect(void)
{
	strlcpy(fModel, "PIE", sizeof(fModel));
	size_t len;
	const uint8_t *model = pi_property(&fTree.api, 1, "model", &len);
	if (model != NULL && len != 0) {
		size_t count = strnlen((const char *)model, len);
		if (count >= sizeof(fModel)) { count = sizeof(fModel) - 1; }
		if (count != 0) { memcpy(fModel, model, count); fModel[count] = 0; }
	}
	for (unsigned i = 1; i <= fTree.entries->getCount(); i++) {
		if (!pi_enabled(&fTree.api, i)) { continue; }
		Kind kind;
		if (pi_compatible(&fTree.api, i, "gpio-keys")) { kind = GPIOKeys; }
		else if (pi_compatible(&fTree.api, i, "adc-keys")) { kind = ADCKeys; }
		else if (pi_compatible(&fTree.api, i, "adc-joystick")) { kind = Joystick; }
		else if (pi_compatible(&fTree.api, i, "miyoo,flip-sticks")) { kind = UARTJoystick; }
		else if (pi_compatible(&fTree.api, i, "mangmi,air-x-pro-gamepad")) { kind = Controller; }
		else { continue; }
		if (fNodeCount == PI_INPUT_NODES) { return false; }
		unsigned nodeIndex = fNodeCount++;
		Node &node = fNodes[nodeIndex];
		node.treeNode = i;
		node.kind = kind;
		pi_node binding = kind == UARTJoystick ? fTree.api.parent(fTree.api.context, i) : i;
		if (!pi_phandle(&fTree.api, binding, &node.handle)) { return false; }
		snprintf(node.consumer, sizeof(node.consumer), "pieinput-%08x", node.handle);
		int error = kind == GPIOKeys ? pi_parse_gpio_keys(&fTree.api, i, &node.gpio) :
		    kind == ADCKeys ? pi_parse_adc_keys(&fTree.api, i, &node.keys) :
		    kind == Joystick ? pi_parse_joystick(&fTree.api, i, &node.joy) :
		    kind == UARTJoystick ? pi_parse_flip_sticks(&fTree.api, i, &node.joy, &node.uartConfig) :
		    pi_parse_mcu(&fTree.api, i, &node.mcuConfig, &node.joy);
		if (error != 0) {
			node.phase = Failed;
			IOLog("pieinput: DT node %08x rejected, parse error %d\n", node.handle, error);
			continue;
		}
		if (kind == GPIOKeys) {
			if (fButtonCount + node.gpio.count > PI_MAX_BUTTONS) { return false; }
			node.buttonBase = fButtonCount;
			node.buttonCount = node.gpio.count;
			for (unsigned b = 0; b < node.gpio.count; b++) {
				Button &button = fButtons[fButtonCount++];
				button.hub = this;
				button.node = nodeIndex;
				button.config = node.gpio.buttons[b];
			}
		} else if (kind == Joystick || kind == Controller || kind == UARTJoystick) {
			if (fButtonCount + node.mcuConfig.button_count > PI_MAX_BUTTONS) { return false; }
			if (fAxisCount + node.joy.count > PI_MAX_AXES) { return false; }
			bool duplicate = false;
			for (unsigned a = 0; a < node.joy.count; a++) {
				for (unsigned old = 0; old < fAxisCount; old++) {
					const Axis &axis = fAxes[old];
					duplicate |= node.joy.axes[a].code == fNodes[axis.node].joy.axes[axis.local].code;
				}
			}
			if (duplicate) {
				node.phase = Failed;
				IOLog("pieinput: DT node %08x has duplicate merged ABS codes\n", node.handle);
				continue;
			}
			node.axisBase = fAxisCount;
			node.axisCount = node.joy.count;
			for (unsigned a = 0; a < node.joy.count; a++) {
				Axis &axis = fAxes[fAxisCount++];
				axis.node = nodeIndex;
				axis.local = a;
				axis.calibration = { (int32_t)node.joy.axes[a].min, 0, (int32_t)node.joy.axes[a].max };
				axis.calibration.center = pi_initial_center(axis.calibration.min, axis.calibration.max, -1);
				if (kind == UARTJoystick) { axis.centerPending = PI_UART_CAPTURE_STARTUP; }
				axis.treeInverse = axis.calibration.min > axis.calibration.max;
				axis.flat = pi_scale_width(&axis.calibration, (int32_t)node.joy.axes[a].flat);
				axis.fuzz = pi_scale_width(&axis.calibration, (int32_t)node.joy.axes[a].fuzz);
				axis.trigger = node.joy.axes[a].trigger != 0;
				if (axis.trigger) {
					axis.flat = 0;
					axis.fuzz /= 2;
				}
			}
			node.buttonBase = fButtonCount;
			node.buttonCount = node.mcuConfig.button_count;
			for (unsigned b = 0; b < node.buttonCount; b++) {
				Button &button = fButtons[fButtonCount++];
				button.hub = this;
				button.node = nodeIndex;
				button.config.type = EV_KEY;
				button.config.code = node.mcuConfig.codes[b];
			}
		}
	}
	return true;
}

bool
PieInputHub::acceptsUART(uint32_t handle)
{
	return fGate->runActionBlock(^IOReturn {
		if (fStopping || fSealed || fUART != NULL) { return kIOReturnNotReady; }
		for (unsigned n = 0; n < fNodeCount; n++) {
			const Node &node = fNodes[n];
			if (node.kind == UARTJoystick && node.handle == handle && node.phase == Pending) {
				return kIOReturnSuccess;
			}
		}
		return kIOReturnNotFound;
	}) == kIOReturnSuccess;
}

bool
PieInputHub::describeADC(uint32_t handle, struct pi_saradc *description)
{
	pi_node n = fTree.api.find(fTree.api.context, handle);
	return n != 0 && pi_parse_saradc(&fTree.api, n, description) == 0;
}

bool
PieInputHub::describeGPADC(uint32_t handle, struct pi_gpadc *description)
{
	pi_node n = fTree.api.find(fTree.api.context, handle);
	return n != 0 && pi_parse_gpadc(&fTree.api, n, description) == 0;
}

bool
PieInputHub::addADC(PieInputADC *adc)
{
	IOReturn result = fGate->runActionBlock(^IOReturn {
		if (!fStopping && fADCCount < PI_INPUT_NODES) {
			adc->retain();
			fADCs[fADCCount++] = adc;
			return kIOReturnSuccess;
		}
		return kIOReturnNoResources;
	});
	return result == kIOReturnSuccess;
}

void
PieInputHub::removeADC(PieInputADC *adc)
{
	IOLockLock(fLifecycle);
	if (fStopping) { IOLockUnlock(fLifecycle); return; }
	IOReturn result = fGate->runActionBlock(^IOReturn {
		for (unsigned n = 0; n < fNodeCount; n++) {
			const Node &node = fNodes[n];
			if (node.phase != Ready) { continue; }
			if (node.keyADC == adc) { return kIOReturnBusy; }
			for (unsigned a = 0; a < node.axisCount; a++) {
				if (fAxes[node.axisBase + a].adc == adc) { return kIOReturnBusy; }
			}
		}
		for (unsigned i = 0; i < fADCCount; i++) {
			if (fADCs[i] != adc) { continue; }
			fADCCount--;
			for (unsigned j = i; j < fADCCount; j++) { fADCs[j] = fADCs[j + 1]; }
			fADCs[fADCCount] = NULL;
			return kIOReturnSuccess;
		}
		return kIOReturnNotFound;
	});
	IOLockUnlock(fLifecycle);
	if (result == kIOReturnBusy) { shutdown(); }
	else if (result == kIOReturnSuccess) { adc->release(); }
}

unsigned
PieInputHub::keyCount(const Node &node)
{
	return node.kind == ADCKeys ? node.keys.count : node.buttonCount;
}

uint32_t
PieInputHub::keyType(const Node &node, unsigned b)
{
	return node.kind == ADCKeys ? EV_KEY : fButtons[node.buttonBase + b].config.type;
}

uint32_t
PieInputHub::keyCode(const Node &node, unsigned b)
{
	return node.kind == ADCKeys ? node.keys.buttons[b].code : fButtons[node.buttonBase + b].config.code;
}

int32_t
PieInputHub::scaled(const Axis &axis)
{
	return axis.trigger ? pi_scale_trigger(&axis.calibration, axis.raw) : pi_scale(&axis.calibration, axis.raw);
}

void
PieInputHub::calibrate(const Node &node, unsigned a)
{
	Axis &axis = fAxes[node.axisBase + a];
	struct pi_calibration &c = axis.calibration;
	if (axis.trigger) { c = pi_initial_trigger(c.min, c.max, axis.raw, (int32_t)node.joy.axes[a].flat); }
	else { c.center = pi_initial_center(c.min, c.max, axis.raw); }
}

bool
PieInputHub::setUp(Node &node, IOService *provider, PieInputUART *uart)
{
	if (node.kind == UARTJoystick) {
		node.uart = uart;
		uart->retain();
		if (!uart->configure(provider, node.uartConfig)) { return false; }
	}
	IORegistryEntry *dtNode = fTree.entry(node.treeNode);
	node.pins = (node.kind != ADCKeys && node.kind != UARTJoystick) || dtNode->getProperty("pinctrl-0") != NULL;
	if (PieGPIOApplyPinctrl(dtNode, node.consumer, kPieGPIOWaitNs) != kIOReturnSuccess) { return false; }
	if (node.kind == GPIOKeys) {
		for (unsigned b = 0; b < node.gpio.count; b++) {
			Button &button = fButtons[node.buttonBase + b];
			button.controller = PieGPIOCopyLineController(button.config.cells, &button.line,
			    &button.activeLow, kPieGPIOWaitNs);
			if (button.controller == NULL) { return false; }
			PieGPIOKernelEdges request = { button.line, button.activeLow, true, true, node.consumer, edge, &button };
			IOSimpleLockLock(fEdgeLock);
			button.accepting = true;
			IOSimpleLockUnlock(fEdgeLock);
			if (PieGPIOCall(button.controller, kPieGPIORequestEdges, &request, NULL, NULL) != kIOReturnSuccess ||
			    readButton(button, &button.value) != kIOReturnSuccess) { return false; }
		}
	} else if (node.kind == ADCKeys) {
		node.keyADC = PieInputADC::copyController(node.keys.adc);
		int32_t raw;
		if (node.keyADC == NULL || node.keyADC->convert(node.keys.channel, &raw) != kIOReturnSuccess) { return false; }
		uint32_t uv = pi_microvolts((uint32_t)raw, node.keys.reference_uv);
		for (unsigned b = 0; b < node.keys.count; b++) {
			node.keyThresholds[b] = node.keys.buttons[b].press_uv;
		}
		node.keyIndex = pi_adc_key(-1, uv, node.keyThresholds, node.keys.count, node.keys.release_uv);
	} else if (node.kind == UARTJoystick) {
		sampleUART(node, true);
	} else if (node.kind == Controller) {
		for (unsigned a = 0; a < node.axisCount; a++) {
			Axis &axis = fAxes[node.axisBase + a];
			axis.raw = axis.trigger ? axis.calibration.min : (axis.calibration.min + axis.calibration.max) / 2;
		}
		node.mcu = (PieInputMCU *)IOMallocZero(sizeof(PieInputMCU));
		if (node.mcu == NULL || !node.mcu->start(this, (unsigned)(&node - fNodes), provider, &node.mcuConfig,
		    node.consumer)) { return false; }
		for (unsigned a = 0; a < node.axisCount; a++) { calibrate(node, a); }
	} else {
		for (unsigned i = 0; i < node.joy.output_count; i++) {
			const uint8_t *cells = node.joy.outputs[i].cells;
			if (PieGPIOSetLine(cells, node.joy.outputs[i].value != 0, node.consumer,
			    kPieGPIOWaitNs) != kIOReturnSuccess) { return false; }
			IOLog("pieinput: joystick pin bank %u line %u output %s\n", pi_be32(cells + 4),
			    pi_be32(cells + 8), node.joy.outputs[i].value != 0 ? "high" : "low");
		}
		for (unsigned a = 0; a < node.joy.count; a++) {
			const struct pi_adc_route &route = node.joy.axes[a].route;
			if (PieGPIOApplyPinctrl(fTree.entry(route.mux_node), node.consumer, kPieGPIOWaitNs) != kIOReturnSuccess ||
			    PieGPIOApplyPinctrl(fTree.entry(route.gpio_mux_node), node.consumer, kPieGPIOWaitNs) != kIOReturnSuccess) {
				return false;
			}
			Axis &axis = fAxes[node.axisBase + a];
			for (unsigned line = 0; line < 2; line++) {
				const uint8_t *cells = route.mux_cells + (line == 0 ? 0 : route.mux_bytes[0]);
				uint32_t number;
				bool activeLow;
				IOService *controller = PieGPIOCopyLineController(cells, &number, &activeLow, kPieGPIOWaitNs);
				if (controller == NULL) { return false; }
				unsigned index = 0;
				while (index < node.muxCount &&
				    (node.muxControllers[index] != controller || node.muxLines[index].line != number)) { index++; }
				if (index == node.muxCount) {
					node.muxLines[index] = { number, PI_MUX_NO_WRITER, 0, 0 };
					node.muxControllers[index] = controller;
					node.muxCount++;
				} else { controller->release(); }
				axis.muxLines[line] = index;
				axis.muxActiveLow[line] = activeLow;
			}
			axis.adc = PieInputADC::copyController(route.adc);
			if (axis.adc == NULL) { return false; }
		}
		for (unsigned a = 0; a < node.axisCount; a++) {
			Axis &axis = fAxes[node.axisBase + a];
			if (sampleAxis(axis, node.joy.axes[a].route.settle_us) != kIOReturnSuccess) { return false; }
			calibrate(node, a);
		}
		setUpWriters(node);
	}
	return true;
}

IOReturn
PieInputHub::readButton(Button &button, bool *value)
{
	uint32_t pin = 0;
	IOReturn result = PieGPIOCall(button.controller, kPieGPIOGetValue, (void *)(uintptr_t)button.line, &pin, NULL);
	if (result == kIOReturnSuccess) { *value = (pin != 0) != button.activeLow; }
	return result;
}

bool
PieInputHub::stopController(Node &node)
{
	if (node.mcu == NULL) { return true; }
	if (!node.mcu->stop()) { return false; }
	IOFree(node.mcu, sizeof(PieInputMCU));
	node.mcu = NULL;
	return true;
}

bool
PieInputHub::quiet(void)
{
	shutdown();
	bool done = true;
	if (fLifecycle != NULL) { IOLockLock(fLifecycle); }
	for (unsigned n = 0; n < fNodeCount; n++) { done = stopController(fNodes[n]) && done; }
	if (fLifecycle != NULL) { IOLockUnlock(fLifecycle); }
	return done;
}

void
PieInputHub::watchControllers(void)
{
	for (unsigned n = 0; n < fNodeCount; n++) {
		if (fNodes[n].phase == Ready && fNodes[n].mcu != NULL) { fNodes[n].mcu->setOpen(fOpen, fConsoleRegistered); }
	}
}

void
PieInputHub::drainGPIO(Node &node)
{
	for (unsigned b = 0; b < node.buttonCount; b++) {
		IOService *controller = fButtons[node.buttonBase + b].controller;
		if (controller != NULL) { PieGPIOCall(controller, kPieGPIORelease, node.consumer, NULL, NULL); }
	}
	for (unsigned line = 0; line < node.muxCount; line++) {
		IOService *controller = node.muxControllers[line];
		if (controller != NULL) { PieGPIOCall(controller, kPieGPIORelease, node.consumer, NULL, NULL); }
	}
}

void
PieInputHub::clearNodeEdges(Node &node)
{
	if (node.kind != GPIOKeys || fEdgeLock == NULL) { return; }
	IOSimpleLockLock(fEdgeLock);
	for (unsigned b = 0; b < node.buttonCount; b++) {
		Button &button = fButtons[node.buttonBase + b];
		button.accepting = false;
		button.debounce.deadline = 0;
	}
	IOSimpleLockUnlock(fEdgeLock);
}

void
PieInputHub::releaseNode(Node &node)
{
	stopController(node);
	if (node.uart != NULL) { node.uart->quiesce(); OSSafeReleaseNULL(node.uart); }
	if (node.pins) { PieGPIOReleaseAll(node.consumer); node.pins = false; }
	drainGPIO(node);
	clearNodeEdges(node);
	for (unsigned b = 0; b < node.buttonCount; b++) { OSSafeReleaseNULL(fButtons[node.buttonBase + b].controller); }
#ifdef kPieGPIOGetWriter
	while (node.writerCount != 0) { node.writers[--node.writerCount] = {}; }
#endif
	while (node.muxCount != 0) {
		node.muxCount--;
		OSSafeReleaseNULL(node.muxControllers[node.muxCount]);
		node.muxLines[node.muxCount] = { 0, PI_MUX_NO_WRITER, 0, 0 };
	}
	OSSafeReleaseNULL(node.keyADC);
	if (node.kind == Joystick) {
		for (unsigned a = 0; a < node.axisCount; a++) { OSSafeReleaseNULL(fAxes[node.axisBase + a].adc); }
	}
}

bool
PieInputHub::startNode(IOService *provider, PieInputUART *uart)
{
	uint32_t handle;
	if (!PieGPIOReadPHandle(provider, &handle)) { return false; }
	IOLockLock(fLifecycle);
	Node *node = NULL;
	for (unsigned n = 0; n < fNodeCount; n++) { if (fNodes[n].handle == handle) { node = &fNodes[n]; break; } }
	IOReturn begin = fGate->runActionBlock(^IOReturn {
		if (!fStopping && !fSealed && node != NULL && node->phase == Pending &&
		    (node->kind == UARTJoystick) == (uart != NULL) && (uart == NULL || fUART == NULL)) {
			node->phase = Starting;
			return kIOReturnSuccess;
		}
		return kIOReturnNotReady;
	});
	if (begin != kIOReturnSuccess) { IOLockUnlock(fLifecycle); return false; }
	bool ready = setUp(*node, provider, uart);
	IOReturn activation = fGate->runActionBlock(^IOReturn {
		if (ready && !fStopping && !fSealed) {
			node->phase = Ready;
			node->bound = true;
			fBindings++;
			if (uart != NULL) {
				fUART = node;
				fNextUART = mach_absolute_time() + PieInputInterval(PI_UART_CLOSED_US);
				armPoll();
			}
			if (fAssemblyDeadline == 0) {
				fAssemblyDeadline = mach_absolute_time() + PieInputInterval(10000000);
				fAssemblyTimer->wakeAtTime(fAssemblyDeadline);
			}
			return kIOReturnSuccess;
		}
		return kIOReturnNotReady;
	});
	bool accepted = activation == kIOReturnSuccess;
	if (!accepted) {
		releaseNode(*node);
		fGate->runActionBlock(^IOReturn { node->phase = Failed; return kIOReturnSuccess; });
		IOLog("pieinput: DT node %08x did not start%s\n", handle, ready ? " before assembly closed" : "");
	}
	fGate->runActionBlock(^IOReturn {
		bool finished = true;
		for (unsigned n = 0; n < fNodeCount; n++) {
			if (fNodes[n].phase == Pending || fNodes[n].phase == Starting) { finished = false; }
		}
		if (finished) { assemble(); }
		armDebounce();
		return kIOReturnSuccess;
	});
	IOLockUnlock(fLifecycle);
	return accepted;
}

void
PieInputHub::stopNode(uint32_t handle)
{
	shutdown();
	IOLockLock(fLifecycle);
	for (unsigned n = 0; n < fNodeCount; n++) {
		if (fNodes[n].handle == handle && fNodes[n].bound) { fNodes[n].bound = false; fBindings--; }
	}
	IOLockUnlock(fLifecycle);
}

unsigned
PieInputHub::bindings(void)
{
	IOLockLock(fLifecycle);
	unsigned count = fBindings;
	IOLockUnlock(fLifecycle);
	return count;
}

void
PieInputHub::edge(void *context, uint32_t, bool)
{
	Button *button = (Button *)context;
	PieInputHub *self = button->hub;
	IOSimpleLockLock(self->fEdgeLock);
	if (self->fAcceptEdges && button->accepting) {
		pi_edge(&button->debounce, mach_absolute_time(), PieInputInterval(button->config.debounce_ms * 1000));
		self->fEdges->interruptOccurred(NULL, NULL, 0);
	}
	IOSimpleLockUnlock(self->fEdgeLock);
}

void
PieInputHub::edgeAction(OSObject *owner, IOInterruptEventSource *, int)
{
	fromOwner(owner)->armDebounce();
}

void
PieInputHub::assemblyAction(OSObject *owner, IOTimerEventSource *)
{
	fromOwner(owner)->assemble();
}

void
PieInputHub::pollAction(OSObject *owner, IOTimerEventSource *)
{
	fromOwner(owner)->poll();
}

void
PieInputHub::debounceAction(OSObject *owner, IOTimerEventSource *)
{
	fromOwner(owner)->debounce();
}

void
PieInputHub::armDebounce(void)
{
	if (fStopping) { return; }
	uint64_t first = 0;
	IOSimpleLockLock(fEdgeLock);
	for (unsigned b = 0; b < fButtonCount; b++) {
		const Button &button = fButtons[b];
		uint64_t deadline = button.debounce.deadline;
		if (fNodes[button.node].phase == Ready && deadline != 0 && (first == 0 || deadline < first)) { first = deadline; }
	}
	IOSimpleLockUnlock(fEdgeLock);
	if (first != 0) { fDebounceTimer->wakeAtTime(first); }
	else { fDebounceTimer->cancelTimeout(); }
}

void
PieInputHub::debounce(void)
{
	if (fStopping) { return; }
	for (unsigned b = 0; b < fButtonCount; b++) {
		Button &button = fButtons[b];
		if (fNodes[button.node].phase != Ready) { continue; }
		IOSimpleLockLock(fEdgeLock);
		struct pi_debounce reading = button.debounce;
		IOSimpleLockUnlock(fEdgeLock);
		if (reading.deadline == 0 || reading.deadline > mach_absolute_time()) { continue; }
		bool value;
		IOReturn result = readButton(button, &value);
		IOSimpleLockLock(fEdgeLock);
		bool valid = pi_debounce_complete(&button.debounce, reading, mach_absolute_time());
		IOSimpleLockUnlock(fEdgeLock);
		if (valid && result == kIOReturnSuccess) { button.value = value; }
	}
	reportKeys();
	armDebounce();
}

static struct evdev_dev *
inputDevice(const char *model, const char *suffix, unsigned product)
{
	struct evdev_dev *device = evdev_alloc();
	if (device == NULL) { return NULL; }
	char name[NAMELEN], phys[32];
	snprintf(name, sizeof(name), "%s %s", model, suffix);
	snprintf(phys, sizeof(phys), "pieinput/%u", product);
	evdev_set_name(device, name);
	evdev_set_phys(device, phys);
	evdev_set_id(device, BUS_HOST, PI_VENDOR, (uint16_t)product, PI_VERSION);
	evdev_support_event(device, EV_SYN);
	return device;
}

void
PieInputHub::assemble(void)
{
	if (fStopping || fSealed) { return; }
	fSealed = true;
	fAssemblyTimer->cancelTimeout();
	bool pad = false, keys = false, repeatKeys = false;
	unsigned started = 0;
	for (unsigned n = 0; n < fNodeCount; n++) {
		Node &node = fNodes[n];
		if (node.phase != Ready) {
			IOLog("pieinput: assembly omits DT node %08x, state %u\n", node.handle, (unsigned)node.phase);
			continue;
		}
		started++;
		for (unsigned a = 0; a < node.axisCount; a++) { fAxisOrder[fActiveAxes++] = node.axisBase + a; }
		pad |= node.axisCount != 0;
		for (unsigned b = 0; b < keyCount(node); b++) {
			uint32_t code = keyCode(node, b);
			if (keyType(node, b) == EV_SW) { keys = true; continue; }
			if (code == 0) { continue; }
			if (pi_is_button(code)) { pad = true; }
			else {
				keys = true;
				repeatKeys |= node.kind == GPIOKeys && node.gpio.autorepeat;
			}
		}
	}
	if (pad) { fGamepad = inputDevice(fModel, "Gamepad", PI_PRODUCT_GAMEPAD); }
	if (keys) { fKeysDevice = inputDevice(fModel, "Keys", PI_PRODUCT_KEYS); }
	if (fActiveAxes != 0) {
		fSettleUs = 0;
		for (unsigned a = 0; a < fActiveAxes; a++) {
			const Axis &axis = fAxes[fAxisOrder[a]];
			uint32_t settle = fNodes[axis.node].joy.axes[axis.local].route.settle_us;
			if (settle > (uint32_t)fSettleUs) { fSettleUs = (int32_t)settle; }
		}
	}
	if (fKeysDevice != NULL && repeatKeys) {
		evdev_support_event(fKeysDevice, EV_REP);
		evdev_set_flag(fKeysDevice, EVDEV_FLAG_SOFTREPEAT);
		evdev_set_repeat_params(fKeysDevice, REP_DELAY, 250);
		evdev_set_repeat_params(fKeysDevice, REP_PERIOD, 33);
	}
	if (fGamepad != NULL) { evdev_set_methods(fGamepad, this, &inputMethods); }
	if (fGamepad != NULL) { evdev_set_flag(fGamepad, EVDEV_FLAG_MOTOR); }
	for (unsigned n = 0; n < fNodeCount; n++) {
		Node &node = fNodes[n];
		if (node.phase != Ready) { continue; }
		for (unsigned b = 0; b < keyCount(node); b++) {
			uint32_t code = keyCode(node, b);
			if (keyType(node, b) == EV_SW) {
				if (fKeysDevice != NULL) {
					evdev_support_event(fKeysDevice, EV_SW);
					evdev_support_sw(fKeysDevice, (uint16_t)code);
					fSwitchState[code] = 0xff;
				}
				continue;
			}
			if (code == 0) { continue; }
			struct evdev_dev *device = pi_is_button(code) ? fGamepad : fKeysDevice;
			if (device != NULL) { evdev_support_event(device, EV_KEY); evdev_support_key(device, (uint16_t)code); }
		}
	}
	for (unsigned a = 0; a < fActiveAxes && fGamepad != NULL; a++) {
		Axis &axis = fAxes[fAxisOrder[a]];
		uint32_t code = fNodes[axis.node].joy.axes[axis.local].code;
		evdev_support_event(fGamepad, EV_ABS);
		evdev_support_abs(fGamepad, (uint16_t)code, axis.trigger ? 0 : -32768, 32767, axis.fuzz, axis.flat, 0);
	}
	if (fGamepad != NULL) {
		int error = evdev_register(fGamepad);
		if (error == 0) { fGamepadRegistered = true; }
		else { IOLog("pieinput: gamepad registration failed: %d\n", error); evdev_free(fGamepad); fGamepad = NULL; }
	}
	if (fKeysDevice != NULL) {
		int error = evdev_register(fKeysDevice);
		if (error == 0) { fKeysRegistered = true; }
		else { IOLog("pieinput: keys registration failed: %d\n", error); evdev_free(fKeysDevice); fKeysDevice = NULL; }
	}
	if (fConsole && fGamepadRegistered) {
		fConsoleDevice = inputDevice(fModel, "Console Keys", PI_PRODUCT_CONSOLE);
		if (fConsoleDevice != NULL) {
			const uint16_t codes[] = { KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_ENTER,
			    KEY_BACKSPACE, KEY_TAB, KEY_LEFTCTRL, KEY_C };
			evdev_support_event(fConsoleDevice, EV_KEY);
			for (unsigned i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) { evdev_support_key(fConsoleDevice, codes[i]); }
			evdev_support_event(fConsoleDevice, EV_REP);
			evdev_set_flag(fConsoleDevice, EVDEV_FLAG_SOFTREPEAT);
			evdev_set_repeat_params(fConsoleDevice, REP_DELAY, 250);
			evdev_set_repeat_params(fConsoleDevice, REP_PERIOD, 33);
			int error = evdev_register(fConsoleDevice);
			if (error == 0) { fConsoleRegistered = true; }
			else { IOLog("pieinput: console registration failed: %d\n", error); evdev_free(fConsoleDevice); fConsoleDevice = NULL; }
		}
	}
	bzero(fKeyDown, sizeof(fKeyDown));
	reportKeys();
	if (fGamepadRegistered) {
		for (unsigned a = 0; a < fActiveAxes; a++) {
			Axis &axis = fAxes[fAxisOrder[a]];
			evdev_push_abs(fGamepad, (uint16_t)fNodes[axis.node].joy.axes[axis.local].code,
			    scaled(axis));
		}
		evdev_sync(fGamepad);
	}
	registerControls();
	configureSampler(false, mach_absolute_time() + PieInputInterval(50000));
	watchControllers();
	IOLog("pieinput: assembly closed, %u/%u nodes, %u axes, %u evdev devices\n", started, fNodeCount,
	    fActiveAxes, (unsigned)fGamepadRegistered + fKeysRegistered + fConsoleRegistered);
}

void
PieInputHub::reportKeys(void)
{
	if (!fSealed) { return; }
	uint8_t states[KEY_CNT] = { 0 }, switches[SW_CNT] = { 0 };
	for (unsigned b = 0; b < fButtonCount; b++) {
		const Button &button = fButtons[b];
		if (fNodes[button.node].phase != Ready || !button.value) { continue; }
		if (button.config.type == EV_SW) { switches[button.config.code] = 1; }
		else { states[button.config.code] = 1; }
	}
	for (unsigned n = 0; n < fNodeCount; n++) {
		const Node &node = fNodes[n];
		if (node.phase != Ready || node.kind != ADCKeys) { continue; }
		for (unsigned b = 0; b < node.keys.count; b++) {
			if ((int)b == node.keyIndex) { states[node.keys.buttons[b].code] = 1; }
		}
	}
	bool padChanged = false, keysChanged = false;
	for (unsigned code = 0; code < SW_CNT; code++) {
		if (switches[code] == fSwitchState[code]) { continue; }
		fSwitchState[code] = switches[code];
		if (fKeysDevice != NULL) {
			evdev_push_sw(fKeysDevice, (uint16_t)code, switches[code]);
			keysChanged = true;
		}
	}
	for (unsigned code = 0; code < KEY_CNT; code++) {
		if (states[code] == fKeyDown[code]) { continue; }
		fKeyDown[code] = states[code];
		struct evdev_dev *device = pi_is_button(code) ? fGamepad : fKeysDevice;
		if (device != NULL) {
			evdev_push_key(device, (uint16_t)code, states[code]);
			if (pi_is_button(code)) { padChanged = true; } else { keysChanged = true; }
		}
	}
	if (padChanged) { evdev_sync(fGamepad); }
	if (keysChanged) { evdev_sync(fKeysDevice); }
	reportConsole();
}

void
PieInputHub::reportConsole(void)
{
	if (!fConsoleRegistered) { return; }
	uint32_t controls = 0;
	const uint16_t buttons[] = { BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT,
	    BTN_EAST, BTN_SOUTH, BTN_START, BTN_SELECT };
	const uint16_t codes[] = { KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_ENTER,
	    KEY_BACKSPACE, KEY_TAB, KEY_LEFTCTRL, KEY_C };
	for (unsigned i = 0; i < 8; i++) { if (fKeyDown[buttons[i]]) { controls |= 1U << i; } }
	uint32_t next = pi_console_mask(controls, fGamepad != NULL && evdev_is_grabbed(fGamepad));
	if (next == fConsoleMask) { return; }
	for (unsigned i = 9; i-- > 0;) {
		if ((fConsoleMask & (1U << i)) && !(next & (1U << i))) { evdev_push_key(fConsoleDevice, codes[i], 0); }
	}
	for (unsigned i = 0; i < 9; i++) {
		if (!(fConsoleMask & (1U << i)) && (next & (1U << i))) { evdev_push_key(fConsoleDevice, codes[i], 1); }
	}
	fConsoleMask = next;
	evdev_sync(fConsoleDevice);
}

void
PieInputHub::setUpWriters(Node &node)
{
#ifdef kPieGPIOGetWriter
	uintptr_t keys[2 * PI_MAX_AXES], groups[2 * PI_MAX_AXES];
	uint64_t masks[2 * PI_MAX_AXES];
	for (unsigned i = 0; i < node.muxCount; i++) { keys[i] = (uintptr_t)node.muxControllers[i]; }
	node.writerCount = pi_mux_group(node.muxLines, keys, node.muxCount, groups, masks);
	for (unsigned w = 0; w < node.writerCount; w++) {
		MuxWriter &entry = node.writers[w];
		entry = {};
		entry.controller = (IOService *)groups[w];
		IOReturn result = PieGPIOGetWriter(entry.controller, masks[w], node.consumer, &entry.writer);
		if (result == kIOReturnSuccess && entry.writer.write != NULL && entry.writer.lines == masks[w]) { continue; }
		IOLog("pieinput: mux lines %llx: no writer (%x)\n", masks[w], result);
		entry.writer = {};
		pi_mux_drop(node.muxLines, node.muxCount, (int)w);
	}
#else
	(void)node;
#endif
}

const struct pi_mux_ops PieInputHub::muxOps = { muxWrite, muxSet };

int
PieInputHub::muxWrite(void *context, int writer, uint64_t mask, uint64_t levels)
{
#ifdef kPieGPIOGetWriter
	const Node &node = *((MuxCall *)context)->node;
	if (writer < 0 || (unsigned)writer >= node.writerCount) { return kIOReturnBadArgument; }
	const PieGPIOWriter &entry = node.writers[writer].writer;
	return entry.write != NULL ? entry.write(&entry, mask, levels) : kIOReturnNotPermitted;
#else
	(void)context; (void)writer; (void)mask; (void)levels;
	return kIOReturnUnsupported;
#endif
}

int
PieInputHub::muxSet(void *context, unsigned index, int value)
{
	const MuxCall &call = *(MuxCall *)context;
	Node &node = *call.node;
	return node.muxControllers[index]->callPlatformFunction(call.hub->fSetOutput, false,
	    (void *)(uintptr_t)node.muxLines[index].line, (void *)(uintptr_t)(value != 0), node.consumer, NULL);
}

IOReturn
PieInputHub::selectAxis(Axis &axis)
{
	Node &node = fNodes[axis.node];
	const struct pi_adc_route &route = node.joy.axes[axis.local].route;
	int values[2];
	for (unsigned line = 0; line < 2; line++) {
		values[line] = ((route.mux_channel & (1U << line)) != 0) != axis.muxActiveLow[line];
	}
	MuxCall call = { this, &node };
	return pi_mux_select(node.muxLines, node.muxCount, axis.muxLines, values, &muxOps, &call);
}

IOReturn
PieInputHub::sampleAxis(Axis &axis, unsigned settle)
{
	IOReturn result = selectAxis(axis);
	if (result != kIOReturnSuccess) { return result; }
	if (settle != 0) { IODelay(settle); }
	const struct pi_adc_route &route = fNodes[axis.node].joy.axes[axis.local].route;
	return axis.adc != NULL ? axis.adc->convert(route.channel, &axis.raw) : kIOReturnNoDevice;
}

const struct pi_sampler_ops PieInputHub::samplerOps = {
	samplerClock, samplerSelect, samplerStart, samplerFinish, samplerCancel, samplerReport
};

uint64_t
PieInputHub::samplerClock(void *)
{
	return mach_absolute_time();
}

int
PieInputHub::samplerSelect(void *context, unsigned index)
{
	PieInputHub *self = (PieInputHub *)context;
	const Slot &slot = self->fSlots[index];
	if (!slot.axis) { return 0; }
	return self->selectAxis(self->fAxes[slot.index]) == kIOReturnSuccess ? 0 : -1;
}

int
PieInputHub::samplerStart(void *context, unsigned index)
{
	const Slot &slot = ((PieInputHub *)context)->fSlots[index];
	return slot.adc != NULL && slot.adc->begin(slot.channel) == kIOReturnSuccess ? 0 : -1;
}

int
PieInputHub::samplerFinish(void *context, unsigned index, int32_t *raw)
{
	const Slot &slot = ((PieInputHub *)context)->fSlots[index];
	IOReturn result = slot.adc != NULL ? slot.adc->finish(raw) : kIOReturnNoDevice;
	return result == kIOReturnSuccess ? PI_SAMPLE_DONE : result == kIOReturnNotReady ? PI_SAMPLE_PENDING : PI_SAMPLE_FAILED;
}

void
PieInputHub::samplerCancel(void *context, unsigned index, int timedOut)
{
	const Slot &slot = ((PieInputHub *)context)->fSlots[index];
	if (slot.adc != NULL) { slot.adc->cancel(timedOut != 0); }
}

void
PieInputHub::samplerReport(void *context, const int32_t *raw, uint32_t mask, int complete)
{
	((PieInputHub *)context)->sampled(raw, mask, complete != 0);
}

void
PieInputHub::sampled(const int32_t *raw, uint32_t mask, bool)
{
	bool axes = false;
	for (unsigned i = 0; i < fSampler.count; i++) {
		if ((mask & (1U << i)) == 0) { continue; }
		const Slot &slot = fSlots[i];
		if (slot.axis) {
			Axis &axis = fAxes[slot.index];
			axis.raw = raw[i];
			if (fGamepadRegistered) {
				evdev_push_abs(fGamepad, (uint16_t)fNodes[axis.node].joy.axes[axis.local].code,
				    scaled(axis));
				axes = true;
			}
		} else {
			Node &node = fNodes[slot.index];
			uint32_t uv = pi_microvolts((uint32_t)raw[i], node.keys.reference_uv);
			node.keyIndex = pi_adc_key(node.keyIndex, uv, node.keyThresholds, node.keys.count, node.keys.release_uv);
		}
	}
	if (axes) { evdev_sync(fGamepad); }
	if (fAxisSlots != 0) { countRate(); }
	reportKeys();
}

void
PieInputHub::countRate(void)
{
	uint64_t now = mach_absolute_time();
	fRateCount++;
	uint64_t span = PieInputNanoseconds(now - fRateStart);
	if (span >= 1000000000ULL) {
		fPollHz = (int32_t)(fRateCount * 1000000000ULL / span);
		fRateStart = now;
		fRateCount = 0;
	}
}

void
PieInputHub::mcuButtons(unsigned index, uint16_t buttons)
{
	fGate->runActionBlock(^IOReturn {
		if (fStopping) { return kIOReturnSuccess; }
		const Node &node = fNodes[index];
		for (unsigned b = 0; b < node.buttonCount; b++) {
			Button &button = fButtons[node.buttonBase + b];
			button.value = button.config.code != 0 && ((buttons >> b) & 1) != 0;
		}
		reportKeys();
		return kIOReturnSuccess;
	});
}

void
PieInputHub::mcuAxes(unsigned index, const uint16_t axes[PI_MCU_CHANNELS], unsigned known)
{
	fGate->runActionBlock(^IOReturn {
		if (fStopping) { return kIOReturnSuccess; }
		const Node &node = fNodes[index];
		for (unsigned a = 0; a < node.axisCount; a++) {
			Axis &axis = fAxes[node.axisBase + a];
			unsigned channel = node.joy.axes[a].index;
			if ((known & (1U << channel)) == 0) { continue; }
			axis.raw = axes[channel];
			if (fGamepadRegistered && node.phase == Ready) {
				evdev_push_abs(fGamepad, (uint16_t)node.joy.axes[a].code, scaled(axis));
			}
		}
		if (fGamepadRegistered && node.phase == Ready) { evdev_sync(fGamepad); }
		countRate();
		return kIOReturnSuccess;
	});
}

void
PieInputHub::mcuRest(unsigned index, unsigned channels)
{
	fGate->runActionBlock(^IOReturn {
		if (fStopping) { return kIOReturnSuccess; }
		const Node &node = fNodes[index];
		bool shown = fGamepadRegistered && node.phase == Ready;
		for (unsigned a = 0; a < node.axisCount; a++) {
			if ((channels & (1U << node.joy.axes[a].index)) == 0) { continue; }
			Axis &axis = fAxes[node.axisBase + a];
			axis.raw = axis.trigger ? axis.calibration.min : axis.calibration.center;
			if (shown) { evdev_push_abs(fGamepad, (uint16_t)node.joy.axes[a].code, scaled(axis)); }
		}
		if (shown) { evdev_sync(fGamepad); }
		return kIOReturnSuccess;
	});
}

void
PieInputHub::mcuLost(unsigned index)
{
	mcuRest(index, ~0U);
	mcuButtons(index, 0);
}

void
PieInputHub::mcuTick(void)
{
	fGate->runActionBlock(^IOReturn {
		if (!fStopping) { reportConsole(); }
		return kIOReturnSuccess;
	});
}

void
PieInputHub::setSettle(void)
{
	for (unsigned i = 0; i < fAxisSlots; i++) {
		fSampler.slots[i].settle = fSettleUs != 0 ? PieInputInterval((uint32_t)fSettleUs) : 0;
	}
}

void
PieInputHub::stopSampler(void)
{
	pi_sampler_stop(&fSampler, &samplerOps, this);
	if (fPollTimer != NULL) { fPollTimer->cancelTimeout(); }
}

void
PieInputHub::configureSampler(bool open, uint64_t at)
{
	pi_sampler_stop(&fSampler, &samplerOps, this);
	unsigned count = 0;
	fAxisSlots = 0;
	if (open && fGamepadRegistered) {
		for (unsigned a = 0; a < fActiveAxes && count < PI_SAMPLER_SLOTS; a++) {
			const Axis &axis = fAxes[fAxisOrder[a]];
			if (axis.adc == NULL) { continue; }
			fSlots[count++] = { true, fAxisOrder[a], axis.adc, fNodes[axis.node].joy.axes[axis.local].route.channel };
		}
		fAxisSlots = count;
	}
	for (unsigned n = 0; n < fNodeCount && count < PI_SAMPLER_SLOTS; n++) {
		const Node &node = fNodes[n];
		if (node.phase == Ready && node.kind == ADCKeys) { fSlots[count++] = { false, n, node.keyADC, node.keys.channel }; }
	}
	pi_sampler_configure(&fSampler, count, PieInputInterval(open ? 4000 : 50000));
	for (unsigned i = 0; i < count; i++) {
		PieInputADC::Timing limits = fSlots[i].adc != NULL ? fSlots[i].adc->timing() : PieInputADC::Timing{ 1, 1, 1 };
		fSampler.slots[i] = { 0, PieInputInterval(limits.firstUs), PieInputInterval(limits.retryUs),
		    PieInputInterval(limits.timeoutUs) };
	}
	setSettle();
	pi_sampler_start(&fSampler, at);
	if (fUART != NULL && open) { fNextUART = at; }
	armPoll();
}

void
PieInputHub::armPoll(void)
{
	uint64_t wake = fSampler.wake;
	if (fUART != NULL && (wake == 0 || fNextUART < wake)) { wake = fNextUART; }
	if (wake != 0) { fPollTimer->wakeAtTime(wake); }
	else { fPollTimer->cancelTimeout(); }
}

void
PieInputHub::sampleUART(Node &node, bool startup)
{
	int32_t raw[4] = {}, first[4] = {};
	if (startup) {
		uint64_t deadline = mach_absolute_time() + PieInputInterval(250000);
		while (mach_absolute_time() < deadline) {
			if (node.uart->snapshot(raw, first)) { node.uartReady = true; break; }
			IOSleep(1);
		}
		if (!node.uartReady) { IOLog("pieinput: UART1 waiting for first stick frame\n"); }
	} else { node.uartReady = node.uart->snapshot(raw, first); }
	bool report = !startup && fOpen && fGamepadRegistered;
	for (unsigned a = 0; a < node.axisCount; a++) {
		Axis &axis = fAxes[node.axisBase + a];
		const struct pi_axis_spec &spec = node.joy.axes[a];
		if (startup && !node.uartReady) { axis.centerPending = PI_UART_CAPTURE_LATE; }
		axis.raw = pi_uart_axis_sample(&axis.calibration, &axis.centerPending, node.uartReady,
		    first[spec.index], raw[spec.index], spec.flat);
		if (report) { evdev_push_abs(fGamepad, (uint16_t)spec.code, scaled(axis)); }
	}
	if (report) { evdev_sync(fGamepad); countRate(); reportConsole(); }
}

void
PieInputHub::poll(void)
{
	if (fStopping) { return; }
	uint64_t start = mach_absolute_time();
	if (fUART != NULL && start >= fNextUART) {
		sampleUART(*fUART, false);
		uint64_t period = PieInputInterval(fOpen ? 4000 : PI_UART_CLOSED_US);
		fNextUART += period;
		if (fNextUART <= start) { fNextUART = start + period; }
	}
	if (fSealed) { pi_sampler_run(&fSampler, &samplerOps, this); }
	armPoll();
	uint64_t elapsed = PieInputNanoseconds(mach_absolute_time() - start);
	if (elapsed > fStepMaxNs) { fStepMaxNs = elapsed; }
}

int
PieInputHub::opened(bool open)
{
	IOReturn result = fGate->runActionBlock(^IOReturn {
		if (fStopping) { return open ? kIOReturnNoDevice : kIOReturnSuccess; }
		fOpen = open;
		fPollHz = 0;
		fRateCount = 0;
		fRateStart = mach_absolute_time();
		if (fSealed) { configureSampler(open, fRateStart + PieInputInterval(open ? 1 : 50000)); }
		watchControllers();
		return kIOReturnSuccess;
	});
	return result == kIOReturnSuccess || !open ? 0 : ENXIO;
}

unsigned
PieInputHub::addControl(struct sysctl_oid_list *parent, const char *name, int kind, int selector, const char *format)
{
	unsigned index = fControlCount++;
	Control &c = fControls[index];
	c.oid = (kind & CTLTYPE) == CTLTYPE_NODE ? nodeTemplate : valueTemplate;
	strlcpy(c.name, name, sizeof(c.name));
	c.oid.oid_parent = parent;
	c.oid.oid_name = c.name;
	c.oid.oid_kind = kind | CTLFLAG_OID2 | CTLFLAG_NOAUTO | CTLFLAG_LOCKED;
	c.oid.oid_arg1 = (kind & CTLTYPE) == CTLTYPE_NODE ? (void *)&c.children : (void *)this;
	c.oid.oid_arg2 = selector;
	c.oid.oid_fmt = format;
	sysctl_register_oid(&c.oid);
	return index;
}

void
PieInputHub::registerControls(void)
{
	unsigned root = addControl(&sysctl__hw_children, "pieinput", CTLTYPE_NODE | CTLFLAG_RD, -1, "N");
	struct sysctl_oid_list *children = &fControls[root].children;
	addControl(children, "settle_us", CTLTYPE_INT | CTLFLAG_RW, CTL_SETTLE, "I");
	addControl(children, "poll_hz", CTLTYPE_INT | CTLFLAG_RD, CTL_POLL, "I");
	addControl(children, "raw", CTLTYPE_OPAQUE | CTLFLAG_RD, CTL_RAW, "I");
	addControl(children, "adc_timeouts", CTLTYPE_QUAD | CTLFLAG_RD, CTL_ADC_TIMEOUTS, "QU");
	addControl(children, "adc_max_ns", CTLTYPE_QUAD | CTLFLAG_RD, CTL_ADC_MAX, "QU");
	addControl(children, "cycle_max_ns", CTLTYPE_QUAD | CTLFLAG_RD, CTL_CYCLE_MAX, "QU");
	addControl(children, "adc_min_ns", CTLTYPE_QUAD | CTLFLAG_RD, CTL_ADC_MIN, "QU");
	addControl(children, "step_max_ns", CTLTYPE_QUAD | CTLFLAG_RD, CTL_STEP_MAX, "QU");
	addControl(children, "overruns", CTLTYPE_QUAD | CTLFLAG_RD, CTL_OVERRUNS, "QU");
	addControl(children, "conversions", CTLTYPE_QUAD | CTLFLAG_RD, CTL_CONVERSIONS, "QU");
	addControl(children, "checks", CTLTYPE_QUAD | CTLFLAG_RD, CTL_CHECKS, "QU");
	bool controller = false;
	for (unsigned n = 0; n < fNodeCount; n++) { controller |= fNodes[n].phase == Ready && fNodes[n].mcu != NULL; }
	if (controller) {
		addControl(children, "mcu_reports", CTLTYPE_QUAD | CTLFLAG_RD, CTL_MCU_REPORTS, "QU");
		addControl(children, "mcu_errors", CTLTYPE_QUAD | CTLFLAG_RD, CTL_MCU_ERRORS, "QU");
		addControl(children, "mcu_restarts", CTLTYPE_QUAD | CTLFLAG_RD, CTL_MCU_RESTARTS, "QU");
	}
	if (fUART != NULL) {
		addControl(children, "uart_overruns", CTLTYPE_QUAD | CTLFLAG_RD, CTL_UART_OVERRUNS, "QU");
		addControl(children, "uart_framing_errors", CTLTYPE_QUAD | CTLFLAG_RD, CTL_UART_FRAMING, "QU");
		addControl(children, "uart_broken_frames", CTLTYPE_QUAD | CTLFLAG_RD, CTL_UART_BROKEN, "QU");
		addControl(children, "uart_good_frames", CTLTYPE_QUAD | CTLFLAG_RD, CTL_UART_GOOD, "QU");
	}
	const char *fields[] = { "min", "center", "max", "flat", "invert", "trigger" };
	for (unsigned a = 0; a < fActiveAxes; a++) {
		char name[24];
		snprintf(name, sizeof(name), "axis%u", a);
		unsigned group = addControl(children, name, CTLTYPE_NODE | CTLFLAG_RD, -1, "N");
		for (unsigned field = 0; field < AXIS_FIELDS; field++) {
			addControl(&fControls[group].children, fields[field],
			    CTLTYPE_INT | (field == AXIS_FLAT || field == AXIS_TRIGGER ? CTLFLAG_RD : CTLFLAG_RW),
			    CTL_AXIS + (int)(a * AXIS_FIELDS + field), "I");
		}
	}
}

void
PieInputHub::adcStatistics(uint64_t *timeouts, uint64_t *maximum, uint64_t *minimum)
{
	*timeouts = *maximum = *minimum = 0;
	for (unsigned i = 0; i < fADCCount; i++) {
		uint64_t failures, longest, shortest;
		fADCs[i]->statistics(&failures, &longest, &shortest);
		*timeouts += failures;
		if (longest > *maximum) { *maximum = longest; }
		if (shortest != 0 && (*minimum == 0 || shortest < *minimum)) { *minimum = shortest; }
	}
}

int
PieInputHub::control(int selector, struct sysctl_req *req)
{
	bool write = req->newptr != 0;
	int32_t requested = 0;
	if (write) {
		if (req->newlen != sizeof(requested)) { return EINVAL; }
		if (selector != CTL_SETTLE && (selector < CTL_AXIS || (selector - CTL_AXIS) % AXIS_FIELDS == AXIS_FLAT ||
		    (selector - CTL_AXIS) % AXIS_FIELDS == AXIS_TRIGGER)) {
			return EPERM;
		}
		int error = SYSCTL_IN(req, &requested, sizeof(requested));
		if (error != 0) { return error; }
	}
	struct Reply {
		int error;
		int32_t scalar, raw[PI_MAX_AXES];
		uint64_t quad;
		size_t bytes;
	} reply = {};
	Reply *out = &reply;
	fGate->runActionBlock(^IOReturn {
		if (fStopping) { out->error = ENXIO; return kIOReturnSuccess; }
		out->bytes = sizeof(out->scalar);
		if (selector == CTL_SETTLE) {
			out->scalar = fSettleUs;
			if (write) {
				if (requested < 0 || requested > 1000) { out->error = EINVAL; }
				else { fSettleUs = requested; setSettle(); }
			}
		} else if (selector == CTL_POLL) { out->scalar = fPollHz; }
		else if (selector == CTL_RAW) {
			out->bytes = fActiveAxes * sizeof(int32_t);
			for (unsigned a = 0; a < fActiveAxes; a++) { out->raw[a] = fAxes[fAxisOrder[a]].raw; }
		} else if (selector == CTL_ADC_TIMEOUTS || selector == CTL_ADC_MAX || selector == CTL_ADC_MIN) {
			uint64_t failures, maximum, minimum;
			adcStatistics(&failures, &maximum, &minimum);
			out->quad = selector == CTL_ADC_TIMEOUTS ? failures : selector == CTL_ADC_MAX ? maximum : minimum;
			out->bytes = sizeof(out->quad);
		} else if (selector >= CTL_CYCLE_MAX && selector <= CTL_CHECKS) {
			out->quad = selector == CTL_CYCLE_MAX ? PieInputNanoseconds(fSampler.longest_cycle) :
			    selector == CTL_STEP_MAX ? fStepMaxNs : selector == CTL_OVERRUNS ? fSampler.overruns :
			    selector == CTL_CONVERSIONS ? fSampler.conversions : fSampler.checks;
			out->bytes = sizeof(out->quad);
		} else if (selector >= CTL_MCU_REPORTS && selector <= CTL_MCU_RESTARTS) {
			for (unsigned n = 0; n < fNodeCount; n++) {
				if (fNodes[n].phase != Ready || fNodes[n].mcu == NULL) { continue; }
				uint64_t values[3];
				fNodes[n].mcu->statistics(&values[0], &values[1], &values[2]);
				out->quad += values[selector - CTL_MCU_REPORTS];
			}
			out->bytes = sizeof(out->quad);
		} else if (selector >= CTL_UART_OVERRUNS && selector <= CTL_UART_GOOD && fUART != NULL) {
			uint64_t values[4];
			fUART->uart->statistics(values);
			out->quad = values[selector - CTL_UART_OVERRUNS];
			out->bytes = sizeof(out->quad);
		} else if (selector >= CTL_AXIS) {
			unsigned a = (unsigned)(selector - CTL_AXIS) / AXIS_FIELDS;
			unsigned field = (unsigned)(selector - CTL_AXIS) % AXIS_FIELDS;
			if (a >= fActiveAxes) { out->error = ENOENT; return kIOReturnSuccess; }
			Axis &axis = fAxes[fAxisOrder[a]];
			struct pi_calibration next = axis.calibration;
			if (field == AXIS_INVERT) {
				bool inverted = (next.min > next.max) != axis.treeInverse;
				out->scalar = inverted ? 1 : 0;
				if (write) {
					if (requested != 0 && requested != 1) { out->error = EINVAL; }
					else if ((requested == 1) != inverted) {
						axis.calibration.min = next.max;
						axis.calibration.max = next.min;
					}
				}
				return kIOReturnSuccess;
			}
			int32_t *value = field == AXIS_MIN ? &next.min : field == AXIS_CENTER ? &next.center : &next.max;
			out->scalar = field == AXIS_FLAT ? axis.flat : field == AXIS_TRIGGER ? axis.trigger : *value;
			if (write) {
				*value = requested;
				uint32_t limit = fNodes[axis.node].joy.axes[axis.local].route.raw_max;
				if (!pi_calibration_valid(&next) || next.min > (int32_t)limit || next.max > (int32_t)limit ||
				    (next.min < next.max) != (axis.calibration.min < axis.calibration.max)) {
					out->error = EINVAL;
				} else {
					axis.calibration = next;
					axis.centerPending = 0;
					const Node &node = fNodes[axis.node];
					if (node.kind == UARTJoystick && !node.uartReady) { axis.raw = next.center; }
				}
			}
		} else { out->error = ENOENT; }
		return kIOReturnSuccess;
	});
	if (reply.error != 0) { return reply.error; }
	const void *data = selector == CTL_RAW ? (const void *)reply.raw : reply.bytes == sizeof(uint64_t) ?
	    (const void *)&reply.quad : (const void *)&reply.scalar;
	return SYSCTL_OUT(req, data, reply.bytes);
}

void
PieInputHub::shutdown(void)
{
	if (fLifecycle != NULL) { IOLockLock(fLifecycle); }
	if (fStopping) { if (fLifecycle != NULL) { IOLockUnlock(fLifecycle); } return; }
	if (fAdded & 1U) {
		fGate->runActionBlock(^IOReturn { fStopping = true; fOpen = false; stopSampler(); return kIOReturnSuccess; });
	} else { fStopping = true; }
	if (fEdgeLock != NULL) {
		IOSimpleLockLock(fEdgeLock);
		fAcceptEdges = false;
		IOSimpleLockUnlock(fEdgeLock);
	}
	unsigned consumers = 0, lines = 0;
	for (unsigned n = 0; n < fNodeCount; n++) {
		Node &node = fNodes[n];
		stopController(node);
		if (node.pins) {
			PieGPIOReleaseAll(node.consumer);
			node.pins = false;
			consumers++;
			if (node.kind == GPIOKeys) { lines += node.buttonCount; }
		}
		drainGPIO(node);
		clearNodeEdges(node);
	}
	if (fAdded & 1U) {
		fGate->runActionBlock(^IOReturn {
			if (fAssemblyTimer != NULL) { fAssemblyTimer->disable(); }
			if (fPollTimer != NULL) { fPollTimer->disable(); }
			if (fDebounceTimer != NULL) { fDebounceTimer->disable(); }
			if (fEdges != NULL) { fEdges->disable(); }
			bool padChanged = false, keysChanged = false;
			for (unsigned code = 0; code < KEY_CNT; code++) {
				if (!fKeyDown[code]) { continue; }
				struct evdev_dev *device = pi_is_button(code) ? fGamepad : fKeysDevice;
				if (device != NULL) {
					evdev_push_key(device, (uint16_t)code, 0);
					if (pi_is_button(code)) { padChanged = true; } else { keysChanged = true; }
				}
				fKeyDown[code] = 0;
			}
			if (padChanged) { evdev_sync(fGamepad); }
			if (keysChanged) { evdev_sync(fKeysDevice); }
			reportConsole();
			return kIOReturnSuccess;
		});
	}
	if (fAssemblyTimer != NULL) { fAssemblyTimer->cancelTimeout(); }
	if (fPollTimer != NULL) { fPollTimer->cancelTimeout(); }
	if (fDebounceTimer != NULL) { fDebounceTimer->cancelTimeout(); }
	unsigned devices = (unsigned)fGamepadRegistered + fKeysRegistered + fConsoleRegistered;
	if (fGamepadRegistered) { evdev_unregister(fGamepad); fGamepadRegistered = false; }
	if (fKeysRegistered) { evdev_unregister(fKeysDevice); fKeysRegistered = false; }
	if (fConsoleRegistered) { evdev_unregister(fConsoleDevice); fConsoleRegistered = false; }
	if (fGamepad != NULL) { evdev_free(fGamepad); fGamepad = NULL; }
	if (fKeysDevice != NULL) { evdev_free(fKeysDevice); fKeysDevice = NULL; }
	if (fConsoleDevice != NULL) { evdev_free(fConsoleDevice); fConsoleDevice = NULL; }
	unsigned controls = fControlCount;
	while (fControlCount != 0) { sysctl_unregister_oid(&fControls[--fControlCount].oid); }
	for (unsigned n = 0; n < fNodeCount; n++) { fNodes[n].phase = Stopped; releaseNode(fNodes[n]); }
	while (fADCCount != 0) { fADCCount--; OSSafeReleaseNULL(fADCs[fADCCount]); }
	for (unsigned i = 5; i-- > 0;) {
		if (fAdded & (1U << i)) { fLoop->removeEventSource(fSources[i]); fAdded &= ~(1U << i); }
	}
	IOLog("pieinput: stopped, %u GPIO consumers, %u button lines, 3 timers, %u evdev devices, %u sysctls\n",
	    consumers, lines, devices, controls);
	if (fLifecycle != NULL) { IOLockUnlock(fLifecycle); }
}

void
PieInputHub::free(void)
{
	shutdown();
	OSSafeReleaseNULL(fDebounceTimer);
	OSSafeReleaseNULL(fPollTimer);
	OSSafeReleaseNULL(fAssemblyTimer);
	OSSafeReleaseNULL(fEdges);
	OSSafeReleaseNULL(fGate);
	OSSafeReleaseNULL(fLoop);
	OSSafeReleaseNULL(fContext);
	OSSafeReleaseNULL(fSetOutput);
	fTree.clear();
	if (fEdgeLock != NULL) { IOSimpleLockFree(fEdgeLock); fEdgeLock = NULL; }
	if (fLifecycle != NULL) { IOLockFree(fLifecycle); fLifecycle = NULL; }
}

OSDefineMetaClassAndStructors(PieInputNode, IOService);

bool
PieInputNode::start(IOService *provider)
{
	if (!IOService::start(provider) || gPieInputHub == NULL || !PieGPIOReadPHandle(provider, &fHandle)) { return false; }
	fStarted = gPieInputHub->startNode(provider);
	if (fStarted) { registerService(); }
	return fStarted;
}

void
PieInputNode::stop(IOService *provider)
{
	if (fStarted && gPieInputHub != NULL) { gPieInputHub->stopNode(fHandle); fStarted = false; }
	IOService::stop(provider);
}

extern "C" kern_return_t
pieinput_start(kmod_info_t *, void *)
{
	gPieInputLightsLock = IOLockAlloc();
	gPieInputHub = (PieInputHub *)IOMallocZero(sizeof(PieInputHub));
	if (gPieInputHub == NULL || gPieInputLightsLock == NULL) {
		if (gPieInputHub != NULL) { IOFree(gPieInputHub, sizeof(PieInputHub)); }
		gPieInputHub = NULL;
		if (gPieInputLightsLock != NULL) { IOLockFree(gPieInputLightsLock); gPieInputLightsLock = NULL; }
		return KERN_RESOURCE_SHORTAGE;
	}
	if (!gPieInputHub->init()) {
		gPieInputHub->free();
		IOFree(gPieInputHub, sizeof(PieInputHub));
		gPieInputHub = NULL;
		IOLockFree(gPieInputLightsLock);
		gPieInputLightsLock = NULL;
		return KERN_FAILURE;
	}
	return KERN_SUCCESS;
}

extern "C" kern_return_t
pieinput_stop(kmod_info_t *, void *)
{
	if (gPieInputHub != NULL) {
		if (gPieInputHub->bindings() != 0 || !gPieInputHub->quiet()) { return KERN_FAILURE; }
		gPieInputHub->free();
		IOFree(gPieInputHub, sizeof(PieInputHub));
		gPieInputHub = NULL;
		IOLockFree(gPieInputLightsLock);
		gPieInputLightsLock = NULL;
	}
	return KERN_SUCCESS;
}
