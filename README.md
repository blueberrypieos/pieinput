# pieinput

pieinput.kext turns device-tree buttons and analogue sticks into evdev input
devices for PIE. It matches gpio-keys, adc-keys, adc-joystick and
rockchip,rk3568-saradc. GPIO access uses piegpio.

## Build and install

Use pietoolchain and a kernel-dev package with the evdev and Rockchip exports.
The build checks the kext against the BCM2711, BCM2712 and RK3566 kernels.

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
- `<DT model> Keys` combines KEY codes.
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
node has `autorepeat`.
ADC keys select the nearest press threshold or keyup voltage. A change
needs to pass their midpoint by 5% of the gap. Only one key on each ADC
channel is selected at a time.
Button and mux controllers are resolved at start and retained until stop.
Sampling and debounce use those controllers directly. Mux lines are written
only when their physical values change.

## Calibration and timing

Axes report -32768 through 32767 in their DT direction, unless
`axisN.invert` is 1.
The centre is captured at start. A sample outside the middle third of the
DT range falls back to its midpoint. Axis slots follow DT channel indices.
For the RG353V, slots 0 through 3 are X, RX, Y and RY.

| Sysctl | Access | Meaning |
| --- | --- | --- |
| `hw.pieinput.axisN.min` | root write | Raw endpoint for the negative output |
| `hw.pieinput.axisN.center` | root write | Raw centre |
| `hw.pieinput.axisN.max` | root write | Raw endpoint for the positive output |
| `hw.pieinput.axisN.flat` | read | Advertised scaled flat |
| `hw.pieinput.axisN.invert` | root write | 1 when the axis runs opposite to its DT direction |
| `hw.pieinput.settle_us` | root write | Mux settle delay, 0 through 1000, default from DT |
| `hw.pieinput.poll_hz` | read | Observed open-cycle rate, zero while closed |
| `hw.pieinput.raw` | read | Array of signed 32-bit raw axis values |
| `hw.pieinput.adc_timeouts` | read | Conversion timeouts |
| `hw.pieinput.adc_max_ns` | read | Longest successful conversion observation |
| `hw.pieinput.cycle_max_ns` | read | Longest complete poll callback |

Flat and fuzz are computed once from the DT range. Calibration changes
only the raw mapping. Writing `invert` swaps the endpoints in one step and
keeps the centre. Min and max writes keep the current direction. Readers may inspect every sysctl. Writes require root.
Mux settling defaults to `settle-time-us`, or 50 microseconds when absent.
It is 100 microseconds on the RG353V. With several contributing muxes, the
default is their largest delay. The sysctl overrides the shared poll delay.
Initial centre capture uses each mux's own DT delay.

The SARADC clock is inferred to be the 24 MHz oscillator. The CRU exposes
its gates and reset, without a documented divider. Each conversion has a
100-microsecond deadline. Timing counters support hardware verification.
Completion is checked once more after that deadline to allow for preemption.
Stopping a converter powers it down and leaves its clocks enabled. It stops
the input group only when a started input node uses that converter.

## Tools

`gamepadtest -l` lists evdev devices and capabilities. `gamepadtest` guides
27 button and stick checks, and `gamepadtest -s` only the 8 stick checks.
Every check needs a press or movement followed by a release or return.
Before each check it waits up to ten seconds for all controls to be at
rest. Movement on the other axis of the stick under test is ignored.
It grabs the gamepad during testing.

`joycal` opens the gamepad, samples raw extrema and captures the centre.
It preserves direction, applies the values and saves them atomically in
`/etc/pie/gamepad.conf`. The file holds min, center and max for each axis.
`joycal -a` applies that file. It waits up to sixty seconds for input sysctls.
It sets each axis direction to match the file before writing the values.
Without that file, it applies the board default
`/usr/share/pieinput/boards/TARGET.conf`, where TARGET is `hw.target`.
A board default holds only `axisN.invert=0` or `axisN.invert=1` lines, so each
unit keeps the centre captured at start. The RG353V default inverts both Y
axes, so up reports negative values on both sticks.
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
Reordered DT children must retain axis slot order.
The startup check runs joycal with simulated sysctls and time. It checks
missing files, no axes, delayed registration, the sixty-second deadline, interrupted
waits and errors. It does not need input hardware or root.

Failure codes are 10 for maths, 20 for ADC keys, 30 for FDT structure,
40 for FDT properties, 50 for native properties, 60 for state transitions,
70 for config parsing and 80 for calibration write order.
Startup behavior failures use code 90.
The source package excludes host tests and build outputs.
