# OpCom J2534 driver

A J2534 host driver for the OP-COM USB cable (PIC18F458 behind an FTDI serial bridge). It provides the SAE J2534-1
**05.00** API and an adapter for the older **04.04** API, on Windows (x86 and x64) and Linux (x64, armhf, arm64; not validated on hardware). It is
built on the structure of the OpenDIAG J2534 driver.

!!! warning "Run on a real adapter and a vehicle, reads only"
    One OP-COM USB cable (firmware 1.99) was run on the bench and on one running vehicle. The driver receives bus traffic
    on HS-CAN, MS-CAN and single-wire CAN. Nothing has been transmitted onto a bus, bit timing is not proven, and other
    cables, firmware and vehicles are untested. The adapter's wire protocol comes from research: a decompiled PC
    application, firmware disassembly, a simulator and a Python model. Several details are unverified. Each item and its
    evidence is in [Adapter protocol](opcom-protocol.md). The [bench bring-up](bring-up.md) has the results and the stages
    still open.

!!! warning "No warranty. Use at your own risk."
    This software is provided as-is, and everything it does to a vehicle is your responsibility. See the GPL-3.0-only
    licence (`LICENSE`, sections 15 and 16).

## Try it without hardware

The simulated adapter in [`sim/opcom_sim.py`](https://github.com/matt2005/j2534_opcom/blob/main/sim/opcom_sim.py) answers the adapter protocol and simulates one ECU on the bus. The test app
in [`tools/test_app.py`](https://github.com/matt2005/j2534_opcom/blob/main/tools/test_app.py) runs the same J2534 steps against it, or against a live cable.

```sh
python3 sim/opcom_sim.py --port 23200                              # terminal 1: the simulated adapter
python3 tools/test_app.py --native build/linux/release/libopcom.so  # terminal 2: start and run the app
```

See [Try it without hardware](simulator.md) and [Test app](test-app.md).

## What it does

The OP-COM firmware moves raw CAN frames. It has no ISO 15765 transport, no message filters beyond six exact IDs and two masks, no
periodic messages, no timestamps and no transmit confirmation. The OpenDIAG driver is a thin client because its firmware
does that work. This driver cannot be, so it carries a host-side J2534 engine on top of the adapter protocol:

| Layer | Source | Does |
| --- | --- | --- |
| 05.00 / 04.04 API | [`driver/api.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/driver/api.cpp), [`driver/exports.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/driver/exports.cpp), [`legacy/`](https://github.com/matt2005/j2534_opcom/tree/main/legacy) | The exported J2534 functions. The 04.04 library loads the 05.00 one and translates. |
| Engine | [`driver/engine.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/driver/engine.cpp) | Channels, pass and block filters, receive queues, transmit with `TX_INDICATION`, periodic messages, `SET_CONFIG`/`GET_CONFIG`, select, wait wake-up. |
| ISO 15765-2 | [`driver/isotp.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/driver/isotp.cpp) | Segmentation, flow control, block size, STmin, wait frames, timeouts, extended addressing, padding. |
| Adapter protocol | [`opcom/protocol.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/opcom/protocol.cpp), [`opcom/session.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/opcom/session.cpp) | Framing, command builders, reply matching, one reader thread, one command in flight. |
| Platform | [`platform/`](https://github.com/matt2005/j2534_opcom/tree/main/platform) | Serial port, TCP socket, threads, mutexes and files, for Windows and POSIX. |

### Supported

- `CAN` on HS-CAN (OBD pins 6 and 14, 500 kbit/s, 11-bit IDs) and ISO 15765 logical channels on it.
- **MS-CAN** (pins 3 and 11, 95200 baud) and **single-wire CAN** (pin 1, 33333 baud): receive verified on a vehicle
  (reads only). Their bit timing is not proven.
- Pass and block filters, evaluated on the host, and up to six exact IDs also set in the adapter (`HwFilterIds`; the adapter has six filters and two masks). HS-CAN connects with an initial filter, `7E8` to `7ED`, unless `HwFilterIds` lists others or says `all`.
- `PassThruQueueMsgs`, periodic messages, and the ISO 15765 settings `BS`, `STMIN`, `BS_TX`, `STMIN_TX`, `WAIT_LIMIT`,
  `PAD_VALUE`, `N_BS_MAX` and `N_CR_MAX`.
- 04.04 `ISO15765` connections, through the 04.04 library.

### Not supported

An error is returned, never a fake success. K-line (`ISO9141`, `ISO14230`), J1850, 29-bit IDs, repeat messages,
programming voltage, voltage readings and the adapter's firmware update protocol are not implemented. The
[protocol page](opcom-protocol.md#protocols-not-implemented) gives each one's research status and the open item that
blocks it.

### Transmit is off by default

!!! danger "Caution: transmit"
    `AllowTransmit=1` lets the driver send frames onto a bus. Transmit onto a bus is not tested on this cable. Use it on a
    bench bus only, never on a vehicle.
With `AllowTransmit=0` (the default) the driver only listens. Set `AllowTransmit=1` under `[opcom]` when you mean to send
frames. The driver does not flash, erase, reset or clear anything on a vehicle.

To use the cable as a bench sender for testing another adapter's receive path, send numbered frames from a J2534 application
pointed at this driver's configuration (`OPCOM_DRIVER_CONFIG`, `AllowTransmit=1`). The cable
sends about 100 frames a second at the default byte gap, so it cannot make a 30 to 90% load. Bench only.

## Platforms and status

| Platform | Built | Run |
| --- | --- | --- |
| Windows x86 and x64 | Docker, reproducible packages with XP and Windows 7 import checks | Not run in CI |
| Linux x64, armhf, arm64 | Docker, reproducible packages | Host tests only. Not validated on hardware |
| Simulator | Linux, in `make test` | Yes, against the sim |
| Live adapter | Windows x64, one OP-COM USB V2 cable (firmware 1.99), through D2XX or WinUSB | D2XX: bench and vehicle runs, reads only. WinUSB: bench open, version and close only, no vehicle. See [Bench bring-up](bring-up.md). Nothing was transmitted onto a bus |

!!! warning "Linux is not validated on hardware"
    The Linux build has only been tested in host tests against the simulator. It has not been run against an OP-COM cable
    on Linux. The Linux code is inferred from the Windows version. D2XX on Linux needs a `D2XX=1` build and FTDI's library; it is not validated either.

!!! danger "Caution: receive rate"
    The adapter cannot be relied on to receive more than about 300 frames per second on HS-CAN. Above that it damages its
    output and then stops answering until it is power cycled. Use `HwFilterIds` to keep the rate well under it ([protocol
    notes](opcom-protocol.md#hardware-limit-receive-rate-on-hs-can-about-300-frames-per-second)).

Host tests show that the driver follows the documented adapter protocol. They do not show that an adapter, the FTDI
cable, bus timing or a vehicle behaves that way.

## Disclaimer

This software is provided **as-is, without warranty of any kind**, express or implied, including but not limited to
warranties of merchantability and fitness for a particular purpose, as set out in sections 15 and 16 of the
[GNU General Public License](https://github.com/matt2005/j2534_opcom/blob/main/LICENSE). **You use it entirely at your own risk.**

- **No liability.** In no event shall the authors or contributors be liable for any claim, damage, or other loss arising
  from the use of this software, including a vehicle left unable to run, a bus or ECU disturbed, repair costs, lost data,
  personal injury, or anything else, whether in contract, tort, or otherwise.
- **You are responsible for what you send onto a bus.** Transmit is off by default (`AllowTransmit=0`). Transmit onto a
  bus is not tested on this cable, so it is for a bench bus only, not a vehicle. Check the bus, the frames and the
  addresses yourself.
- **Only connect it to vehicles you own or are authorised to work on.** Reading or sending traffic on a vehicle you do
  not have permission to access may be unlawful.
- **Check your local law.** Diagnostic tools and the traffic they put on a vehicle's buses may be regulated in your
  jurisdiction. This project takes no position on that. It is yours to establish.
- **Safety.** The adapter can stop answering, and only unplugging it from USB and the vehicle recovers it (see the
  [receive-rate limit](opcom-protocol.md#hardware-limit-receive-rate-on-hs-can-about-300-frames-per-second)). Work on a
  stationary vehicle, and keep the cable clear of the driver's controls while it is connected.

## Licence

GPL-3.0-only (see `LICENSE`). Code under [`platform/`](https://github.com/matt2005/j2534_opcom/tree/main/platform), [`common/`](https://github.com/matt2005/j2534_opcom/tree/main/common),
[`legacy/`](https://github.com/matt2005/j2534_opcom/tree/main/legacy), [`include/`](https://github.com/matt2005/j2534_opcom/tree/main/include), [`tools/`](https://github.com/matt2005/j2534_opcom/tree/main/tools) and the Windows packaging started as copies from the OpenDIAG J2534 driver.
