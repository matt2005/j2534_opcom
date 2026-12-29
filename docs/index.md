# OpCom J2534 driver

A J2534 host driver for the OP-COM USB cable (PIC18F458 behind an FTDI serial bridge). It provides the SAE J2534-1
**05.00** API and an adapter for the older **04.04** API, on Windows (x86 and x64) and Linux (x64, armhf, arm64). It is
built on the structure of the OpenDIAG J2534 driver.

!!! warning "Not tested on a real adapter or a vehicle"
    The adapter's wire protocol comes from research: a decompiled PC application, firmware disassembly, a simulator and
    a Python model. Several details are unverified. Each item and its evidence is in
    [Adapter protocol](opcom-protocol.md). Run the [bench bring-up](bring-up.md) before pointing this at a car.

## Try it without hardware

The simulated adapter in `sim/opcom_sim.py` answers the adapter protocol and simulates one ECU on the bus. The test app
in `tools/test_app.py` runs the same J2534 steps against it, or against a live cable.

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
| 05.00 / 04.04 API | `driver/api.cpp`, `driver/exports.cpp`, `legacy/` | The exported J2534 functions. The 04.04 library loads the 05.00 one and translates. |
| Engine | `driver/engine.cpp` | Channels, pass and block filters, receive queues, transmit with `TX_INDICATION`, periodic messages, `SET_CONFIG`/`GET_CONFIG`, select, wait wake-up. |
| ISO 15765-2 | `driver/isotp.cpp` | Segmentation, flow control, block size, STmin, wait frames, timeouts, extended addressing, padding. |
| Adapter protocol | `opcom/protocol.cpp`, `opcom/session.cpp` | Framing, command builders, reply matching, one reader thread, one command in flight. |
| Platform | `platform/` | Serial port, TCP socket, threads, mutexes and files, for Windows and POSIX. |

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

With `AllowTransmit=0` (the default) the driver only listens. Set `AllowTransmit=1` under `[opcom]` when you mean to send
frames. The driver does not flash, erase, reset or clear anything on a vehicle.

To use the cable as a bench sender for testing another adapter's receive path, send numbered frames from a J2534 application
pointed at this driver's configuration (`OPCOM_DRIVER_CONFIG`, `AllowTransmit=1`). The cable
sends about 100 frames a second at the default byte gap, so it cannot make a 30 to 90% load. Bench only.

## Platforms and status

| Platform | Built | Run |
| --- | --- | --- |
| Windows x86 and x64 | Docker, reproducible packages with XP and Windows 7 import checks | Not run in CI |
| Linux x64, armhf, arm64 | Docker, reproducible packages | Host tests only |
| Simulator | Linux, in `make test` | Yes, against the sim |
| Live adapter | Windows x64, one OP-COM USB V2 cable (firmware 1.99) | Bench and vehicle runs, reads only; see [Bench bring-up](bring-up.md). Nothing was transmitted onto a bus |

**Hardware limit:** the adapter cannot be relied on to receive more than about 300 frames per second on HS-CAN; above that it damages its output and then stops answering until it is power cycled. Use `HwFilterIds` to keep the rate well under it ([protocol notes](opcom-protocol.md#hardware-limit-receive-rate-on-hs-can-about-300-frames-per-second)).

Host tests show that the driver follows the documented adapter protocol. They do not show that an adapter, the FTDI
cable, bus timing or a vehicle behaves that way.

## Licence

GPL-3.0-only (see `LICENSE`). Code under `platform/`, `common/`,
`legacy/`, `include/`, `tools/` and the Windows packaging started as copies from the OpenDIAG J2534 driver.
