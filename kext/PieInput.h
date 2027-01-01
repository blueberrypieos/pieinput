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
#include "../core/pieinput_mux.h"
#include "../core/pieinput_sampler.h"
#include "../core/pieinput_state.h"
#include "../core/pieinput_uart.h"

#define PI_TREE_NODES 2048
#define PI_INPUT_NODES 16
#define PI_INPUT_OIDS (19 + 7 * PI_MAX_AXES)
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

class PieInputADC : public IOService
{
	OSDeclareAbstractStructors(PieInputADC);
public:
	struct Timing { uint32_t firstUs, retryUs, timeoutUs; };
	static PieInputADC *copyController(uint32_t);
	virtual IOReturn begin(uint32_t channel) = 0;
	virtual IOReturn finish(int32_t *raw) = 0;
	virtual void cancel(bool timedOut) = 0;
	virtual Timing timing(void) = 0;
	IOReturn convert(uint32_t channel, int32_t *raw);
	void statistics(uint64_t *timeouts, uint64_t *maximum, uint64_t *minimum);
protected:
	IOLock *fLock;
	bool fBusy;
	uint64_t fBegan, fTimeouts, fMaxNs, fMinNs;
	void finished(bool converted, bool timedOut);
};

class PieInputSARADC : public PieInputADC
{
	OSDeclareDefaultStructors(PieInputSARADC);
public:
	bool start(IOService *) APPLE_KEXT_OVERRIDE;
	void stop(IOService *) APPLE_KEXT_OVERRIDE;
	void free(void) APPLE_KEXT_OVERRIDE;
	IOReturn begin(uint32_t channel) APPLE_KEXT_OVERRIDE;
	IOReturn finish(int32_t *raw) APPLE_KEXT_OVERRIDE;
	void cancel(bool timedOut) APPLE_KEXT_OVERRIDE;
	Timing timing(void) APPLE_KEXT_OVERRIDE;
private:
	IOMemoryMap *fMap;
	volatile uint32_t *fRegs;
	bool fPowered, fResetAsserted, fPins;
	char fConsumer[32];
	void idle(void);
	void powerDown(void);
	uint32_t readReg(unsigned);
	void writeReg(unsigned, uint32_t);
};

class PieInputGPADC : public PieInputADC
{
	OSDeclareDefaultStructors(PieInputGPADC);
public:
	bool start(IOService *) APPLE_KEXT_OVERRIDE;
	void stop(IOService *) APPLE_KEXT_OVERRIDE;
	void free(void) APPLE_KEXT_OVERRIDE;
	IOReturn begin(uint32_t channel) APPLE_KEXT_OVERRIDE;
	IOReturn finish(int32_t *raw) APPLE_KEXT_OVERRIDE;
	void cancel(bool timedOut) APPLE_KEXT_OVERRIDE;
	Timing timing(void) APPLE_KEXT_OVERRIDE;
private:
	IOMemoryMap *fMap;
	volatile uint32_t *fRegs;
	bool fPowered, fResetAsserted, fPins;
	char fConsumer[32];
	void idle(void);
	void powerDown(void);
	uint32_t readReg(unsigned);
	void writeReg(unsigned, uint32_t);
};

class PieInputUART : public IOService
{
	OSDeclareDefaultStructors(PieInputUART);
public:
	IOService *probe(IOService *, SInt32 *) APPLE_KEXT_OVERRIDE;
	bool start(IOService *) APPLE_KEXT_OVERRIDE;
	void stop(IOService *) APPLE_KEXT_OVERRIDE;
	void free(void) APPLE_KEXT_OVERRIDE;
	bool configure(IOService *, const struct pi_uart &);
	bool snapshot(int32_t [4], int32_t [4]);
	void statistics(uint64_t [4]);
	void quiesce(void);
private:
	IOLock *fLock;
	IOMemoryMap *fMap;
	volatile uint32_t *fRegs;
	struct pi_uart_decoder fDecoder;
	uint64_t fOverruns, fFraming;
	uint32_t fHandle, fClockSelect, fClockGates, fRoute;
	bool fPowered, fRestore, fPins, fStarted;
	char fConsumer[32];
	uint32_t readReg(unsigned);
	void writeReg(unsigned, uint32_t);
};

class PieInputHub;

class PieInputMCU
{
public:
	bool start(PieInputHub *hub, unsigned node, IOService *device, const struct pi_mcu *config, const char *consumer);
	bool stop(void);
	void setOpen(bool open, bool watch);
	void statistics(uint64_t *reports, uint64_t *errors, uint64_t *restarts);
private:
	PieInputHub *fHub;
	IOService *fDevice;
	const struct pi_mcu *fConfig;
	const char *fConsumer;
	unsigned fNode;
	IOLock *fLock;
	bool fQuit, fRunning, fOpen, fWatch, fButtonsReady, fAxesReady;
	uint64_t fReports, fErrors, fRestarts;
	struct Ready {
		IOService *controller;
		uint32_t line;
		bool activeLow;
	} fLines[2];
	uint16_t fButtons, fAxes[PI_MCU_CHANNELS];
	unsigned fKnown, fBad, fResting, fTold;
	uint64_t fBadAt[PI_MCU_CHANNELS], fWaitNs;
	bool setLine(const uint8_t *cells, bool value);
	bool powerOn(void);
	int begin(void);
	void count(uint64_t *counter);
	bool watchLine(Ready &, const uint8_t *cells, PieGPIOEdgeFn);
	bool lineActive(const Ready &);
	bool releaseLines(void);
	bool readButtons(void);
	void restChannels(unsigned known);
	bool readAxes(void);
	void run(void);
	static void threadEntry(void *, wait_result_t);
	static void buttonsEdge(void *, uint32_t, bool);
	static void axesEdge(void *, uint32_t, bool);
	static int write(void *, uint16_t);
	static int read(void *, uint16_t *);
	static void pause(void *, unsigned);
	static const struct pi_mcu_ops ops;
};

class PieInputHub
{
public:
	bool init(void);
	void free(void);
	bool acceptsUART(uint32_t);
	bool startNode(IOService *, PieInputUART * = NULL);
	void stopNode(uint32_t);
	void shutdown(void);
	unsigned bindings(void);
	int control(int, struct sysctl_req *);
	int opened(bool);
	bool describeADC(uint32_t, struct pi_saradc *);
	bool describeGPADC(uint32_t, struct pi_gpadc *);
	bool addADC(PieInputADC *);
	void removeADC(PieInputADC *);
	void mcuButtons(unsigned node, uint16_t buttons);
	void mcuAxes(unsigned node, const uint16_t axes[PI_MCU_CHANNELS], unsigned known);
	void mcuRest(unsigned node, unsigned channels);
	void mcuLost(unsigned node);
	void mcuTick(void);
	bool quiet(void);
private:
	enum Kind { GPIOKeys, ADCKeys, Joystick, Controller, UARTJoystick };
	enum Phase { Pending, Starting, Ready, Failed, Stopped };
#ifdef kPieGPIOGetWriter
	struct MuxWriter {
		IOService *controller;
		PieGPIOWriter writer;
	};
#endif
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
		struct pi_mcu mcuConfig;
		PieInputMCU *mcu;
		struct pi_uart uartConfig;
		PieInputUART *uart;
		bool uartReady;
		unsigned buttonBase, axisBase, buttonCount, axisCount;
		struct pi_mux_line muxLines[2 * PI_MAX_AXES];
		IOService *muxControllers[2 * PI_MAX_AXES];
		unsigned muxCount;
#ifdef kPieGPIOGetWriter
		MuxWriter writers[2 * PI_MAX_AXES];
		unsigned writerCount;
#endif
		PieInputADC *keyADC;
		uint32_t keyThresholds[PI_MAX_NODE_BUTTONS];
		int keyIndex;
	};
	struct MuxCall {
		PieInputHub *hub;
		Node *node;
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
		PieInputADC *adc;
		struct pi_calibration calibration;
		int32_t raw, flat, fuzz;
		int centerPending;
		bool treeInverse, trigger;
	};
	struct Slot {
		bool axis;
		unsigned index;
		PieInputADC *adc;
		uint32_t channel;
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
	PieInputADC *fADCs[PI_INPUT_NODES];
	unsigned fADCCount;
	unsigned fNodeCount, fButtonCount, fAxisCount, fBindings;
	unsigned fAxisOrder[PI_MAX_AXES], fActiveAxes;
	Node *fUART;
	uint64_t fNextUART;
	struct pi_sampler fSampler;
	Slot fSlots[PI_SAMPLER_SLOTS];
	unsigned fAxisSlots;
	IOWorkLoop *fLoop;
	OSData *fContext;
	IOCommandGate *fGate;
	const OSSymbol *fSetOutput;
	IOInterruptEventSource *fEdges;
	IOTimerEventSource *fAssemblyTimer, *fPollTimer, *fDebounceTimer;
	IOEventSource *fSources[5];
	unsigned fAdded;
	IOLock *fLifecycle;
	IOSimpleLock *fEdgeLock;
	bool fAcceptEdges, fStopping, fSealed, fOpen, fConsole;
	bool fGamepadRegistered, fKeysRegistered, fConsoleRegistered;
	uint64_t fAssemblyDeadline, fRateStart, fRateCount, fStepMaxNs;
	int32_t fSettleUs, fPollHz;
	char fModel[64];
	struct evdev_dev *fGamepad, *fKeysDevice, *fConsoleDevice;
	uint8_t fKeyDown[KEY_CNT], fSwitchState[SW_CNT];
	uint32_t fConsoleMask;
	Control fControls[PI_INPUT_OIDS];
	unsigned fControlCount;
	bool collect(void);
	bool setUp(Node &, IOService *, PieInputUART *);
	unsigned keyCount(const Node &);
	uint32_t keyType(const Node &, unsigned);
	uint32_t keyCode(const Node &, unsigned);
	static int32_t scaled(const Axis &);
	void calibrate(const Node &, unsigned);
	void countRate(void);
	void watchControllers(void);
	bool stopController(Node &);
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
	void armPoll(void);
	void sampleUART(Node &, bool startup);
	void configureSampler(bool, uint64_t);
	void stopSampler(void);
	void setSettle(void);
	IOReturn selectAxis(Axis &);
	void setUpWriters(Node &);
	static const struct pi_mux_ops muxOps;
	static int muxWrite(void *, int, uint64_t, uint64_t);
	static int muxSet(void *, unsigned, int);
	IOReturn sampleAxis(Axis &, unsigned);
	void sampled(const int32_t *, uint32_t, bool);
	void adcStatistics(uint64_t *, uint64_t *, uint64_t *);
	static uint64_t samplerClock(void *);
	static int samplerSelect(void *, unsigned);
	static int samplerStart(void *, unsigned);
	static int samplerFinish(void *, unsigned, int32_t *);
	static void samplerCancel(void *, unsigned, int);
	static void samplerReport(void *, const int32_t *, uint32_t, int);
	static const struct pi_sampler_ops samplerOps;
	static void edge(void *, uint32_t, bool);
	static PieInputHub *fromOwner(OSObject *);
	static void edgeAction(OSObject *, IOInterruptEventSource *, int);
	static void assemblyAction(OSObject *, IOTimerEventSource *);
	static void pollAction(OSObject *, IOTimerEventSource *);
	static void debounceAction(OSObject *, IOTimerEventSource *);
};

extern PieInputHub *gPieInputHub;
extern IOLock *gPieInputLightsLock;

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
