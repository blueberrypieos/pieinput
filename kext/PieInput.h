/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef PIEINPUT_KERNEL_H
#define PIEINPUT_KERNEL_H

#include <IOKit/IOCommandGate.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <sys/sysctl.h>
#include <dev/evdev/evdev.h>
#include <pie/PieGPIOKernel.h>
#include "../core/pieinput_dt.h"
#include "../core/pieinput_ids.h"
#include "../core/pieinput_math.h"
#include "../core/pieinput_state.h"

#define PI_TREE_NODES 2048
#define PI_INPUT_NODES 16
#define PI_INPUT_OIDS (7 + 6 * PI_MAX_AXES)
#define PI_ADC_HANDLE "PieInputADCHandle"

uint64_t PieInputInterval(uint32_t us);
uint64_t PieInputNanoseconds(uint64_t ticks);

class PieInputTree
{
public:
	OSArray *entries;
	uint32_t parents[PI_TREE_NODES];
	struct pi_dt api;
	bool load(void);
	void clear(void);
	IORegistryEntry *entry(pi_node n) const;
	static const void *property(void *, pi_node, const char *, size_t *);
	static pi_node child(void *, pi_node, unsigned);
	static pi_node parent(void *, pi_node);
	static pi_node find(void *, uint32_t);
};

class PieInputSARADC : public IOService
{
	OSDeclareDefaultStructors(PieInputSARADC);
public:
	bool start(IOService *) APPLE_KEXT_OVERRIDE;
	void stop(IOService *) APPLE_KEXT_OVERRIDE;
	void free(void) APPLE_KEXT_OVERRIDE;
	static PieInputSARADC *copyController(uint32_t);
	IOReturn convert(uint32_t channel, int32_t *raw);
	void statistics(uint64_t *timeouts, uint64_t *maximum);
private:
	IOLock *fLock;
	IOMemoryMap *fMap;
	volatile uint32_t *fRegs;
	bool fPowered, fResetAsserted, fPins;
	char fConsumer[32];
	uint64_t fTimeouts, fMaxNs;
	void powerDown(void);
	uint32_t readReg(unsigned);
	void writeReg(unsigned, uint32_t);
};

class PieInputHub
{
public:
	bool init(void);
	void free(void);
	bool startNode(IOService *);
	void stopNode(uint32_t);
	void shutdown(void);
	unsigned bindings(void);
	int control(int, struct sysctl_req *);
	int opened(bool);
	bool describeADC(uint32_t, struct pi_saradc *);
	bool addADC(PieInputSARADC *);
	void removeADC(PieInputSARADC *);
private:
	enum Kind { GPIOKeys, ADCKeys, Joystick };
	enum Phase { Pending, Starting, Ready, Failed, Stopped };
	struct MuxLine {
		IOService *controller;
		uint32_t phandle, line;
		bool valid, value;
	};
	struct Node {
		pi_node treeNode;
		uint32_t handle;
		Kind kind;
		Phase phase;
		bool bound, pins;
		char consumer[32];
		struct pi_gpio_keys gpio;
		struct pi_adc_keys keys;
		struct pi_joystick joy;
		unsigned buttonBase, axisBase, buttonCount, axisCount;
		MuxLine muxLines[2 * PI_MAX_AXES];
		unsigned muxCount;
		PieInputSARADC *keyADC;
		uint32_t keyThresholds[PI_MAX_NODE_BUTTONS];
		int keyIndex;
	};
	struct Button {
		PieInputHub *hub;
		unsigned node;
		struct pi_gpio_button config;
		struct pi_debounce debounce;
		IOService *controller;
		uint32_t line;
		bool activeLow, accepting, value;
	};
	struct Axis {
		unsigned node, local;
		unsigned muxLines[2];
		bool muxActiveLow[2];
		PieInputSARADC *adc;
		struct pi_calibration calibration;
		int32_t raw, flat, fuzz;
		bool treeInverse;
	};
	struct Control {
		struct sysctl_oid oid;
		struct sysctl_oid_list children;
		char name[24];
	};
	PieInputTree fTree;
	Node fNodes[PI_INPUT_NODES];
	Button fButtons[PI_MAX_BUTTONS];
	Axis fAxes[PI_MAX_AXES];
	PieInputSARADC *fADCs[PI_INPUT_NODES];
	unsigned fADCCount;
	unsigned fNodeCount, fButtonCount, fAxisCount, fBindings;
	unsigned fAxisOrder[PI_MAX_AXES], fActiveAxes;
	IOWorkLoop *fLoop;
	OSData *fContext;
	IOCommandGate *fGate;
	IOInterruptEventSource *fEdges;
	IOTimerEventSource *fAssemblyTimer, *fPollTimer, *fDebounceTimer;
	IOEventSource *fSources[5];
	unsigned fAdded;
	IOLock *fLifecycle;
	IOSimpleLock *fEdgeLock;
	bool fAcceptEdges, fStopping, fSealed, fOpen, fConsole;
	bool fGamepadRegistered, fKeysRegistered, fConsoleRegistered;
	uint64_t fAssemblyDeadline, fNextCycle, fRateStart, fRateCount, fCycleMaxNs;
	int32_t fSettleUs, fPollHz;
	char fModel[64];
	struct evdev_dev *fGamepad, *fKeysDevice, *fConsoleDevice;
	uint8_t fKeyDown[KEY_CNT];
	uint32_t fConsoleMask;
	Control fControls[PI_INPUT_OIDS];
	unsigned fControlCount;
	bool collect(void);
	bool setUp(Node &);
	static IOReturn readButton(Button &, bool *);
	void releaseNode(Node &);
	void clearNodeEdges(Node &);
	void drainGPIO(Node &);
	void assemble(void);
	void registerControls(void);
	unsigned addControl(struct sysctl_oid_list *, const char *, int, int, const char *);
	void reportKeys(void);
	void reportConsole(void);
	void armDebounce(void);
	void debounce(void);
	void poll(void);
	void sampleKeys(Node &);
	IOReturn sampleAxis(Axis &, unsigned);
	void adcStatistics(uint64_t *, uint64_t *);
	static void edge(void *, uint32_t, bool);
	static PieInputHub *fromOwner(OSObject *);
	static void edgeAction(OSObject *, IOInterruptEventSource *, int);
	static void assemblyAction(OSObject *, IOTimerEventSource *);
	static void pollAction(OSObject *, IOTimerEventSource *);
	static void debounceAction(OSObject *, IOTimerEventSource *);
};

extern PieInputHub *gPieInputHub;

class PieInputNode : public IOService
{
	OSDeclareDefaultStructors(PieInputNode);
public:
	bool start(IOService *) APPLE_KEXT_OVERRIDE;
	void stop(IOService *) APPLE_KEXT_OVERRIDE;
private:
	uint32_t fHandle;
	bool fStarted;
};

#endif
