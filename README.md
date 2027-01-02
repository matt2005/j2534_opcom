# OpCom J2534 driver

A J2534 driver for the OP-COM USB cable (PIC18F458 behind an FTDI bridge). It provides the SAE J2534-1 **05.00** API and
the older **04.04** API, on Windows (x86 and x64) and Linux (x64, armhf, arm64).

**Status: prerelease, reads only.** One cable (firmware 1.99) has been run on the bench and on one running vehicle. The
driver receives HS-CAN, MS-CAN and single-wire CAN traffic. Nothing has been transmitted onto a bus, and Linux has not
been run against a cable. [features.md](features.md) says what is verified and what is not.

> [!CAUTION]
> **Transmit is off by default.** `AllowTransmit=0` stops the driver sending frames. Transmit has been tried only in
> bench loopback, never onto a bus. Do not use it on a vehicle.

> [!CAUTION]
> **The adapter can lock up.** Above about 300 frames per second on HS-CAN it stops answering until it is unplugged from
> USB and the vehicle. Keep `HwFilterIds` to a few exact IDs. [Details](features.md#hardware-limit).

## Get started

1. **Install the driver.** On Windows, run `install-x64.cmd` (64-bit applications) or `install.cmd` (32-bit) from an
   administrator prompt. The default transport is WinUSB, which needs the cable bound to WinUSB. The package's `winusb`
   folder has the steps. Other transports and Linux: [install and configure](docs/install.md).
2. **Choose the transport.** `Transport` in `%ProgramData%\OpCom\opcom.ini` picks `winusb` (default), `d2xx` or `com`.
   The x64 package's `opcom_config64.exe` sets it with the COM port and cable serial.
3. **Check it.** Select the `OpCom` device in your J2534 application. With no cable, try the simulator:

   ```sh
   python3 sim/opcom_sim.py --port 23200                              # the simulated adapter
   python3 tools/test_app.py --native build/linux/release/libopcom.so  # the test app, in another terminal
   ```

## What it supports

- CAN on HS-CAN (OBD pins 6 and 14, 500 kbit/s), MS-CAN (pins 3 and 11) and single-wire CAN (pin 1), with ISO 15765
  logical channels on HS-CAN.
- Pass and block filters, up to six exact IDs in the adapter, periodic messages, the ISO 15765 options and transmit with
  `TX_INDICATION`.
- The 04.04 API, through the 05.00 library.

Not supported. These return an error, never a fake success: K-line, J1850, 29-bit IDs, CH-CAN (the fourth bus button, pins not established), programming
voltage and the adapter's firmware update. The full list is in [features.md](features.md#not-supported).

## Documentation

| Read | For |
| --- | --- |
| [Features](features.md) | What works and how well each part is verified, the hardware limit, configuration settings, tools |
| [Install and configure](docs/install.md) | Windows packages, WinUSB, the transports, Linux, config file locations |
| [Build and test](docs/build.md) | Docker builds, transport flags, the host tests, the source layout |
| [Adapter protocol](docs/opcom-protocol.md) | The OP-COM command set, with the evidence for each item |
| [Bench bring-up](docs/bring-up.md) | Bench and vehicle results, and the stages still open |
| [Simulator](docs/simulator.md) and [test app](docs/test-app.md) | Testing without a vehicle |

The docs site is built from `docs/` by GitHub Pages (`.github/workflows/docs.yml`).

## Build

```sh
mkdir -p build/docker
docker compose run --rm --build opcom-driver     # Windows packages for x86 and x64; runs the host tests
```

Run it inside WSL on Windows. Linux packages and the test targets are in [build and test](docs/build.md).

## Licence and disclaimer

GPL-3.0-only; see [LICENSE](LICENSE). `platform/`, `common/`, `legacy/`, `include/`, `tools/` and the Windows packaging
started as copies from `opendiag-firmware/j2534_driver`, and fixes there need porting by hand.

This software comes with no warranty, and everything it does to a vehicle is your responsibility. Only connect it to
vehicles you own or are authorised to work on. The [full disclaimer](https://github.com/matt2005/j2534_opcom/blob/main/docs/index.md#disclaimer)
is on the docs site.
