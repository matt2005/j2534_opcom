# Supported features

This describes what the driver does in v0.0.1 and how well each part is verified. It is a prerelease, and it has been run against one OP-COM cable on the bench and on one running vehicle, reads only. Host tests
and the simulator show that the driver follows the documented adapter protocol. They do not show that the adapter, the
FTDI cable, bus timing or a vehicle behaves that way. See [bring-up.md](docs/bring-up.md) for the hardware record and
[opcom-protocol.md](docs/opcom-protocol.md) for the protocol and its evidence.

## Platforms and API

| Item | Supported | Notes |
| --- | --- | --- |
| J2534-1 API | 05.00 and 04.04 | The 04.04 library loads the 05.00 one and translates. |
| Windows | x86 and x64 packages | `install.cmd` (32-bit) and `install-x64.cmd` (64-bit) from an administrator prompt. |
| Linux | x64, armhf and arm64 packages | Copy the `.so` files, set the config path, and install the udev rule for port access and latency. Not validated on hardware: the code is inferred from the Windows build and has only run in host tests. |
| macOS | Not built or packaged | Platform code is inherited but not compiled. |
| Adapter | OP-COM USB cable (PIC18F458 behind an FTDI bridge) | Firmware 1.99 is the version tested. |

**Linux is not validated on hardware.** The Linux build has only been tested in host tests against the simulator. It has not
been run against an OP-COM cable on Linux. The Linux code is inferred from the Windows version. D2XX is not available on
Linux.

## Buses and protocols

| Bus | OBD pins | Speed | Receive | Transmit |
| --- | --- | --- | --- | --- |
| HS-CAN | 6 and 14 | 500 kbit/s, 11-bit IDs | Verified on a vehicle (reads only) and on the bench | Bench loopback only |
| MS-CAN | 3 and 11 | 95200 baud | Verified on a vehicle (reads only) | Not tested |
| Single-wire CAN | 1 | 33333 baud | Verified on a vehicle (reads only) | Not tested |
| CH-CAN | 12 and 13 | Unknown setup | Refused | Refused |

- The pins and the rate choose the bus. A mismatch is refused before any command reaches the adapter.
- Bit timing for MS-CAN and single-wire CAN is not proven (item C2). It has not been measured on a scope.
- 11-bit IDs only. A 29-bit ID is refused, and so is a connect flag other than `CAN_ID_BOTH` (`ERR_FLAG_NOT_SUPPORTED`).

## Message handling

- `CAN` and `ISO15765` logical channels on HS-CAN.
- `PassThruQueueMsgs`, periodic messages and `ECHO_PHYSICAL_CHANNEL_TX`.
- `TX_INDICATION` for frames the adapter accepted. This means the adapter took the frame, not that a bus acknowledged it.
- `PassThruSelect` and `PassThruReadMsgs` with a wait, with one receive queue per channel.
- `GET_CONFIG` and `SET_CONFIG` for the parameters in the table below.
- `GET_DEVICE_INFO` and `GET_PROTOCOL_INFO`.
- `CLEAR_TX_QUEUE`, `CLEAR_RX_QUEUE`, `CLEAR_PERIODIC_MSGS` and `CLEAR_MSG_FILTERS`. These clear the host side only. The
  hardware filter is set at connect (see the open item in [opcom-protocol.md](docs/opcom-protocol.md)).
- `BUS_ON` is accepted as a no-op, because the bus is live from connect.

| Parameter | Behaviour |
| --- | --- |
| `BS`, `STMIN`, `BS_TX`, `STMIN_TX` | ISO 15765 block size and separation time, both directions |
| `WAIT_LIMIT` | ISO 15765 wait frame limit |
| `PAD_VALUE` | Padding byte for ISO 15765 frames |
| `N_BS_MAX`, `N_CR_MAX` | ISO 15765 timeouts, default 1 s. Not checked against the J2534-1 05.00 defaults. |

## ISO 15765-2

- Segmentation, flow control, block size, STmin, wait frames, timeouts, extended addressing and padding.
- Implemented on the host over raw `90` and `91` frames. The adapter has no transport layer.
- Timing runs over a serial link with USB and FTDI latency. STmin and flow-control response times can be missed by
  margins that a device-side implementation would not miss. Measure before relying on them.

## Filters

- Pass and block filters, evaluated on the host.
- Up to six exact IDs set in the adapter with `HwFilterIds` (the adapter has six filters and two masks).
- On HS-CAN, a connect with `HwFilterIds` empty sets `7E8` to `7ED`. `HwFilterIds=all` lets every ID through.
- The OBD response range `7E8` to `7EF` does not fit in six filters, so `7EE` and `7EF` are not received unless listed.
- MS-CAN and single-wire CAN get no filter unless IDs are listed.
- A filter that asks for an ID outside the hardware filter gets a trace warning, because those frames will not arrive.

## Safety guards

- **`AllowTransmit=0` is the default.** With it off, `PassThruQueueMsgs`, periodic messages and the ISO 15765 flow-control
  frames are refused. Set `AllowTransmit=1` under `[opcom]` to send.
- The driver does not flash, erase, reset or clear anything on a vehicle. The programming voltage and the bootloader
  protocol are not implemented.
- The guard is for the driver. Applications still need their own checks before they send.

## Robustness and recovery

- **Byte-paced writes.** The cable rejects a frame whose bytes arrive back to back. The driver writes one byte per write,
  with `ByteGapUs` between bytes (default 500, range 0 to 5000).
- **Bad-frame report.** A `7F 7F xx` reply from the adapter is traced and not retried, so a repeated transmit cannot
  send a second frame on the bus.
- **First command after power-up.** The first command after a replug can be lost. The driver waits 300 ms and asks
  once more before failing the open.
- **Receive-rate warning.** A trace line once per second above 250 frames per second, with the peak at the end of the
  session.
- **Lock-up watchdog.** If frames stop for 2 s after a rate of 50 per second or more, the driver sends `AA`. An
  unanswered `AA` declares the adapter locked up. The next call returns `ERR_DEVICE_NOT_CONNECTED`, and
  `PassThruGetLastError` says `adapter locked up: unplug it from USB and the car, replug, reopen`.
- **Recovery is physical.** The driver cannot reset the adapter. Unplug the cable from USB and the vehicle, plug both back
  in, then close and reopen the device.
- **Latency timer.** On the D2XX transport, the driver sets the FTDI latency timer on every open (`D2xxLatencyMs`, default
  2 ms).

## Hardware limit

- **About 300 frames per second on HS-CAN is the ceiling.** Above it the adapter damages its output, and at about 500 per
  second it locks up. One 325 per second run also locked up.
- Keep `HwFilterIds` to at most six exact IDs whose rates add up to well under 300 per second.
- This is a property of the adapter, not of the driver. The driver cannot work around it on the host.

## Configuration

Settings are in `opcom.ini` (Windows: `%ProgramData%\OpCom\opcom.ini`; Linux: `/etc/opcom/opcom.ini`, or the path in
`OPCOM_DRIVER_CONFIG`).

| Setting | Default | Purpose |
| --- | --- | --- |
| `Transport` | `com` | `com` for a serial port, `d2xx` for the FTDI D2XX driver (Windows). |
| `COM` | | Serial port for the cable (`com` transport). |
| `D2xxSerial` | | Cable serial number when more than one is attached (`d2xx` transport). |
| `D2xxLatencyMs` | `2` | FTDI latency timer, 1 to 255 ms (`d2xx` transport). |
| `ByteGapUs` | `500` | Pause between bytes of a frame, 0 to 5000 µs. |
| `HwFilterIds` | empty | Up to six exact hardware filter IDs, or `all`. |
| `AllowTransmit` | `0` | Allows the driver to send frames. |
| `[logging] Enabled` | `0` | Writes the frames log. |
| `[logging] BusFrames` | `0` | Also logs the payload of every received bus frame. This writes one file per frame. |

## Logging

- With logging on, the frames log holds every command as `dir=TX` (the whole frame, with length and checksum) and every
  reply, rejection and unmatched frame as `dir=RX`. Received bus frames are not logged unless `BusFrames=1`.
- Logs go to `%LOCALAPPDATA%\OpCom\logs\` on Windows and `$HOME/.local/state/opcom/` on Linux.

## Tools

| Tool | Purpose | Hardware |
| --- | --- | --- |
| `opcom-probe` | Read-only query of the adapter. Sends only `3E`, `AA` and `AB`. | Cable on the PC, no bus |
| `opcom-loopback` | Sends test frames through the adapter's loopback mode. Not in the packages. | Cable on the PC, no bus. Never on a vehicle. |
| `tools/test_app.py` | Runs the J2534 steps against the simulator or a live cable. Transmit is off unless `--allow-transmit` is given. | Simulator, or cable |
| `sim/opcom_sim.py` | Simulated adapter with a simulated bus. Models the protocol, not hardware timing. | None |

The simulator also has an ECU model for ISO 14229 programming services, fault and bus-traffic options, and a six-unit
fleet. These are simulator features for testing the driver. They are not driver features, and the values in them are
samples, not a vehicle's. See [simulator.md](docs/simulator.md).

## Verification

- **Host tests** (`make test`): unit tests for framing, commands and the ISO 15765 state machines, and end-to-end tests
  that load the built libraries through `ctypes` against the simulator. Run in Docker.
- **Line coverage** of the new sources (`driver/`, `opcom/`) is 95.8% (gcovr 5.2). The CI threshold is 90%.
- **Bench**: one cable, firmware 1.99, Windows 10 x64, D2XX. Reads and the init sequence were run; the only transmit was
  bench loopback.
- **Vehicle**: one running vehicle, reads only. HS-CAN, MS-CAN and single-wire CAN all received traffic.
- **Not verified**: transmit onto a bus, bit timing on a scope, other cables and firmware, runs longer than 150 s, and the
  32-bit DLL against a cable.

## Not supported

Each of these returns an error, never a fake success.

- K-line: `ISO9141` and `ISO14230` (5-baud and fast init). Blocked on bench results. See [opcom-protocol.md](docs/opcom-protocol.md).
- J1850 PWM and VPW.
- 29-bit IDs and 29-bit transmit.
- Single-wire CAN at 83.33 kbit/s, and its wake-up mode.
- CH-CAN (pins 12 and 13). The setup is not known, so the driver refuses those pins.
- Repeat messages (`START_REPEAT_MESSAGE`, `QUERY_REPEAT_MESSAGE`, `STOP_REPEAT_MESSAGE`).
- Programming voltage, voltage readings and the adapter's firmware update (bootloader) protocol.
- A GUI configuration tool. Configuration is the text file.
