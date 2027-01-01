# pieinput

pieinput.kext turns device-tree buttons and analogue sticks into evdev input
devices for PIE. It matches gpio-keys, adc-keys, adc-joystick,
rockchip,rk3568-saradc, allwinner,sun50i-h616-gpadc, mangmi,air-x-pro-gamepad
and awinic,aw20036. It also matches UART1 with an enabled
`miyoo,flip-sticks` child. GPIO access uses piegpio.

## Build and install

Use pietoolchain and a kernel-dev package with evdev, Rockchip and sunxi exports
with `<pie/spi.h>` and `<pie/i2c.h>`. The build checks the kext against the
BCM2711, BCM2712, RK3566 and H700 kernels. The kext loads only on a kernel that
exports `pie_spi_transfer` and `pie_i2c_transfer`, 12377.121.6+pie31 or later.

```
make PIETOOLCHAIN=/usr/lib/pietoolchain KERNEL_DEV=kdev O=out
make install DESTDIR=stage PIETOOLCHAIN=/usr/lib/pietoolchain KERNEL_DEV=kdev O=out
```

The package installs the kext under `/Library/Extensions`, the two tools
under `/usr/bin` and their manuals in section 1. RK3566 controls need
kernel version 12377.121.6+pie13 or later for piegpio's Rockchip backend.
The package also installs a one-shot calibration job under
`/Library/LaunchDaemons`.

## Devices

All enabled input nodes feed one coordinator. It registers devices once
every node finishes starting, or ten seconds after the first successful
node. Failed or late nodes are omitted and logged. Capabilities stay fixed
until the kext is reloaded. Stopping a contributing node stops the group.

- `<DT model> Gamepad` combines BTN codes and absolute axes.
- `<DT model> Keys` combines KEY codes and EV_SW switches.
- `<DT model> Console Keys` exists when `pieinput.console=1` is set and
  a gamepad registered. The d-pad gives arrows. A gives Enter, B gives
  Backspace and Start gives Tab. Select with A gives Ctrl-C. Grabbing
  the gamepad suppresses this mapping and releases held console keys on
  the next key update or open-gamepad poll.

IDs use BUS_HOST, vendor `0x5049`, version `0x0001`, and products `0x0001`
for Gamepad, `0x0002` for Keys and `0x0003` for Console Keys.
These IDs are local to PIE's host input devices.

GPIO edges extend software debounce deadlines. The default is 5 ms.
The driver reads initial levels and later accepts a line read only if
no newer edge arrived. Sticks are sampled at a target 250 cycles per second
while the gamepad is open. ADC keys are sampled every 50 ms while it is closed.
Reports use evdev's change and fuzz filtering.
The Keys device supports software repeat when a contributing gpio-keys
node has `autorepeat` and supplies a key. A GPIO child defaults to EV_KEY.
A `linux,input-type` of 5 selects EV_SW. Switch codes run from 0 through
SW_MAX. A key and a switch may share a number. Switches never repeat.
ADC keys select the nearest press threshold or keyup voltage. A change
needs to pass their midpoint by 5% of the gap. Only one key on each ADC
channel is selected at a time.
Button and mux controllers are resolved at start and retained until stop.
Sampling and debounce use those controllers directly. Mux lines are written
only when their physical values change.
Where the controller gives writers for held outputs (kPieGPIOGetWriter),
the mux lines of an axis on one bank are set with one masked write. Otherwise
each changed line is one kPieGPIOSetOutput call.
Two-cell GPIO providers use line and flags. Three-cell providers use bank,
line and flags. The kernel resolves the shared provider handle to its bank.
On the RG40XX H, joystick pinctrl owns PI0. The driver drives it high before
sampling. An explicit pinctrl output-low or output-high overrides that default.
The active-low mux select lines are PI1 and PI2.

## Miyoo Flip V2

The sticks and the lid need the Flip's device tree from rk3566-firmware
1.26+git20260626.3e288fe.1+ds1-2 or newer.

The lid switch on GPIO0 PC6 is active low. The Keys device reports SW_LID
at start and on changes. Zero means open and one means closed.

The sticks send six bytes per frame on UART1, `ff Y X RY RX fe`. Slots 0
through 3 follow that order. Either marker can occur inside the four data
bytes. A partial frame waits for the next read. A bad end byte leaves any
overlapping start in place. A framing error, a parity error or a break
drops the byte and the partial frame. An overrun also clears the FIFO. Only a complete frame changes the
four axes.

The reader binds to the UART parent of `miyoo,flip-sticks`. It checks the
register layout, the mapping at 0xfe650000, the speed of 9600 and four
distinct channels and ABS codes. It selects the M0 pins and the 24 MHz
clock. It resets the UART and checks the divisor of 156 and 8N1 by reading
them back. It retries failed setup for up to 10 ms. A verified setup
succeeds even if it finished late. Failure and stop reset the UART and
restore the clock and route settings.

Each poll takes at most 64 bytes without waiting. The work loop drains
the FIFO every 4 ms with the gamepad open and every 16 ms while closed
or waiting for other nodes. The FIFO takes about 67 ms to fill. A long
stall can still lose data. These read-only 64-bit totals appear only when
the UART reader starts. `hw.pieinput.poll_hz` counts polls on the Flip, also
without data. A growing `uart_good_frames` shows that the sticks send.

| Sysctl | Meaning |
| --- | --- |
| `hw.pieinput.uart_overruns` | FIFO overruns observed |
| `hw.pieinput.uart_framing_errors` | Framing errors observed |
| `hw.pieinput.uart_broken_frames` | Bad end bytes and discarded partial frames |
| `hw.pieinput.uart_good_frames` | Complete frames accepted |

UART values run from 0 through 255. All four axes follow their DT
directions, so the Flip needs no board file. The current DT gives a range
of 40 through 215 and a flat of 4 raw units, which scales to 1498.
Each unit keeps its own startup centres unless you apply a calibration
saved with `joycal`.

Leave both sticks at rest when the driver starts. It waits up to 250 ms
for the first frame outside the work loop. For each axis it takes a value
in the middle third as the centre. With the current DT that is 99 through
156. Otherwise it uses the midpoint of 127. A partly held stick can set
a false centre. Releasing it does not reset the centre.

Even a silent controller registers all four axes. They rest at the current
centres until data arrives. A late first frame can set a centre only within
the raw DT flat of the midpoint, currently 123 through 131. A min, center
or max write cancels that capture for the axis. Later frames never change
the centres.

## MANGMI Air X Pro

A microcontroller on SPI reads the buttons, sticks and triggers
(`core/pieinput_mcu.h`). Its node is `mangmi,air-x-pro-gamepad`, a child of
the SPI controller's:

| Property | Meaning |
| --- | --- |
| `linux,keycodes` | A code for each button, from bit 0. 0 is a bit without a button |
| `power-gpios` | The supplies of the controller, the sticks and the triggers |
| `boot-gpios` | Its two mode pins. The driver holds them at 1 and 0, its own firmware |
| `reset-gpios` | Its reset |
| `ready-gpios` | Goes active for a change of the buttons, and for new axes |
| `axis@N` | Channel N, with the properties of an adc-joystick's axis |
| `pie,trigger` | On an axis that rests at one end |

Select, Start, Home and Back are not on the controller. They have pins of
their own, and are ordinary `gpio-keys`. The kernel reads the volume and
power keys.

The driver never puts the controller into its update mode. It refuses a node
in which two of the lines are the same, or a supply, mode pin or reset is
active low.

It asks for the buttons when their line says so, and every 100 ms while one
is down, the line stays active or the last answer was not valid. A release
counts when two answers in a row show it. It asks for the axes while the
gamepad is open, at most every 4 ms, and with `pieinput.console=1` at most
every second while it is closed. They are reported when they move, and about
every two seconds when they do not. A channel above 4095 keeps its last
value, and after five seconds its stick rests in the centre or its trigger is let
go until it is valid again. An answer of zeros, or without any valid channel, is not a report.

After five seconds without a valid report of the axes, or of failed answers
for the buttons, all buttons are released, the sticks centred and the triggers
let go. Then the controller is reset, and both are read again. The wait doubles
up to a minute. It is five seconds again once the axes and the buttons are both
valid.

A trigger reports 0 at rest through 32767. Its `min` is where it starts, a
little past where it rests at start, its `max` is fully pressed, and its
`center` is where it gives half. On this board a pressed trigger reads less
than one at rest, so `min` is above `max`. Until joycal has run, `max` is the end of
the DT range, which a pressed trigger may not reach.

| Sysctl | Access | Meaning |
| --- | --- | --- |
| `hw.pieinput.mcu_reports` | read | Axis reports read |
| `hw.pieinput.mcu_errors` | read | Answers that were not valid, each asked again |
| `hw.pieinput.mcu_restarts` | read | Resets after silence |

### Vibration

The gamepad takes FF_RUMBLE effects where the kernel drives a motor. The
kernel plays them (`evdev_ff.c`) and ends each at its length, at the latest
after ten seconds, or when the program that started it closes the gamepad.

### Stick lights

`kext/PieInputLights.cpp` drives the ring of lights under each stick, an
AW20036 on I2C (`core/pieinput_aw20036.h`). The rings are dark at start. Its
node is `awinic,aw20036`:

| Property | Meaning |
| --- | --- |
| `reg` | Its address |
| `label` | The sysctl's name: `left` or `right` |
| `power-gpios` | The supply, which both share |
| `enable-gpios` | Its enable line |

`hw.lights.left` and `hw.lights.right` hold a colour each, 0xRRGGBB, and 0
turns the ring off. The driver never sets more current or brightness than the
board's own software does. When it stops, or its start fails, it switches the
enable line off, and the supply with the last ring.

## Calibration and timing

Axes report -32768 through 32767 in their DT direction, unless
`axisN.invert` is 1.
The centre is captured at start. A sample outside the middle third of the
DT range falls back to its midpoint. Axis slots follow DT channel indices.
For the RG353V, slots 0 through 3 are X, RX, Y and RY.
For the RG40XX H, they are X, Y, RX and RY. Its GPADC supplies twelve-bit
raw values from 0 through 4095. The DT endpoint 4096 is kept for scaling.
RK3566 SARADC axes retain their ten-bit limit of 1023.

| Sysctl | Access | Meaning |
| --- | --- | --- |
| `hw.pieinput.axisN.min` | root write | Raw endpoint for the negative output |
| `hw.pieinput.axisN.center` | root write | Raw centre |
| `hw.pieinput.axisN.max` | root write | Raw endpoint for the positive output |
| `hw.pieinput.axisN.flat` | read | Advertised scaled flat |
| `hw.pieinput.axisN.invert` | root write | 1 when the axis runs opposite to its DT direction |
| `hw.pieinput.axisN.trigger` | read | 1 for an axis that rests at one end |
| `hw.pieinput.settle_us` | root write | Mux settle delay, 0 through 1000, default from DT |
| `hw.pieinput.poll_hz` | read | Observed open-cycle rate, zero while closed |
| `hw.pieinput.raw` | read | Array of signed 32-bit raw axis values |
| `hw.pieinput.adc_timeouts` | read | Conversion timeouts |
| `hw.pieinput.adc_max_ns` | read | Longest successful conversion observation |
| `hw.pieinput.adc_min_ns` | read | Shortest successful conversion observation |
| `hw.pieinput.cycle_max_ns` | read | Longest sampling cycle, first mux to report |
| `hw.pieinput.step_max_ns` | read | Longest single sampling step on the work loop |
| `hw.pieinput.overruns` | read | Cycles cut at the end of their period |
| `hw.pieinput.conversions` | read | Successful polled conversions |
| `hw.pieinput.checks` | read | Completion checks for polled conversions |

Flat and fuzz are computed once from the DT range. Calibration changes
only the raw mapping. Writing `invert` swaps the endpoints in one step and
keeps the centre. Min and max writes keep the current direction. Readers may inspect every sysctl. Writes require root.
Mux settling defaults to `settle-time-us`, or 50 microseconds when absent.
It is 100 microseconds on the RG353V. With several contributing muxes, the
default is their largest delay. The sysctl overrides the shared poll delay.
Initial centre capture uses each mux's own DT delay.

Timed ADC sampling never waits on the CPU. While the gamepad is open,
a cycle starts every 4 ms. ADC keys alone are sampled every 50 ms. Each axis in turn sets
its mux, waits the settle time on a timer, starts a conversion and checks
for completion on a timer. ADC keys follow the axes without a settle time.
Each step runs for a few microseconds on the work loop. A cycle that is
still running at the end of its period reports the values it has. It counts
as an overrun, and the next cycle starts with the first axis it missed.
A conversion still running at its deadline is cancelled and the cycle goes
on with the next axis. Closing the gamepad or stopping the driver cancels a
running conversion. Initial centre capture at start converts while waiting.

The SARADC clock is inferred to be the 24 MHz oscillator. The CRU exposes
its gates and reset, without a documented divider. Each conversion has a
100-microsecond deadline. Completion is first checked after 5 microseconds,
then every 5 microseconds. Timing counters support hardware verification.
Completion is checked once more at the deadline to allow for preemption.
Stopping a converter powers it down and leaves its clocks enabled. It stops
the input group only when a started input node uses that converter.

The H616 GPADC uses channel zero in single conversion mode with automatic
calibration. Its bus gate and reset are controlled through the kernel's
sunxi interface. Each conversion clears stale status and starts the ADC.
Completion is first checked after 30 microseconds, then every 20
microseconds, up to 2 ms. Conversion is powered down afterwards. The sample
rate register keeps its reset value, which the start message prints. The
same timing counters cover both converters.

## Tools

`gamepadtest -l` lists evdev devices, capabilities and current switch states.
`gamepadtest -w` prints the current lid state on the Keys device. It waits
up to sixty seconds for both an open event and a close event.
`gamepadtest` guides 27 button and stick checks, and one more on a board
with a Back button.
`gamepadtest -s` runs only the 8 stick checks. The volume buttons can also
be on the kernel's own device for them.
`gamepadtest -r` runs the vibration motor at three strengths.
Every check needs a press or movement followed by a release or return.
Before each check it waits up to ten seconds for all controls to be at
rest. Movement on the other axis of the stick under test is ignored.
It grabs the gamepad during testing. L2 and R2 are checked as axes on a
gamepad without buttons for them.

`joycal` opens the gamepad, samples raw extrema and captures the centre.
For a trigger it captures the rest and the pressed end, whichever way it runs.
It preserves the sticks' direction, applies the values and saves them atomically in
`/etc/pie/gamepad.conf`. The file holds min, center and max for each axis.
`joycal -a` applies that file. It waits up to sixty seconds for input sysctls.
It sets each axis direction to match the file before writing the values.
Without that file, it applies the board default
`/usr/share/pieinput/boards/TARGET.conf`, where TARGET is `hw.target`.
A board default holds only `axisN.invert=0` or `axisN.invert=1` lines, so each
unit keeps the centre captured at start. The RG353V default inverts both Y
axes, so up reports negative values on both sticks.
The RG40XX H default keeps all four DT directions. Its names, physical
button layout and axis codes come from the DT. A is east, B south, X north
and Y west. Check direction on the device before saving calibration.
If an axis is reversed, set its invert sysctl before running joycal.
If neither file exists, or the board has no `hw.target`, it exits
successfully without output.
If there are no axes, it reports that calibration was skipped and exits
successfully.
`joycal -s` prints calibration and read-only
flat values. Calibration writes require root.

The `com.blueberrypieos.pieinput.joycal` launch job runs `joycal -a` once
at load. It uses RunAtLoad and does not keep the process alive.

## Host checks

The tests use the host C compiler and the board's DTB. Keep the DTB outside
the source tree.

```
make check DTB=board.dtb
```

The FDT reader and native property view share the kernel's parsing logic.
Tests compare all RG353V controls, mux routes, pinctrl, ADC properties,
calibration, hysteresis, debounce races, console mapping and config parsing.
The RG40XX H DTB adds three-cell GPIOs, both mux lines, the PI0 output,
GPADC properties and twelve-bit calibration. Run the command once per DTB.
Reordered DT children must retain axis slot order.
The startup check runs joycal with simulated sysctls and time. It checks
missing files, no axes, delayed registration, the sixty-second deadline, interrupted
waits and errors. It does not need input hardware or root.

Failure codes are 10 for maths, 20 for ADC keys, 30 for FDT structure,
40 for FDT properties, 50 for native properties, 60 for state transitions,
70 for config parsing and 80 for calibration write order.
Startup behavior failures use code 90.
The source package excludes host tests and build outputs.
