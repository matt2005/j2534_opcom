# OpCom J2534 driver

A J2534 host driver for the OP-COM USB cable (PIC18F458 behind an FTDI serial bridge). It provides the
SAE J2534-1 **05.00** API and an adapter for the older **04.04** API, on Windows (x86 and x64) and Linux (x64,
armhf, arm64; not validated on hardware). It is built on the structure of the OpenDIAG J2534 driver (`opendiag-firmware/j2534_driver`).

> **Status: run against a real adapter and a vehicle, reads only.** One OP-COM USB cable (firmware 1.99) was run on the
> bench and on one running vehicle. The driver receives bus traffic on HS-CAN, MS-CAN and single-wire CAN. Nothing has
> been transmitted onto a bus, bit timing is not proven, and other cables, firmware and vehicles are untested. The
> adapter's wire protocol comes from research (decompiled PC application, firmware disassembly, a simulator and a Python
> model). Several details are unverified. See [docs/opcom-protocol.md](docs/opcom-protocol.md) for each item and its
> evidence, and [docs/bring-up.md](docs/bring-up.md) for the bench and vehicle results and the stages still open.

> [!NOTE]
> **Linux is not validated on hardware.** The Linux build has only been tested in host tests against the simulator. It has
> not been run against an OP-COM cable on Linux. The Linux code is inferred from the Windows version. D2XX on Linux needs a
> `make D2XX=1` build and FTDI's library; it is not validated either.

> [!WARNING]
> **No warranty. Use at your own risk.** This software is provided as-is, and everything it does to a vehicle is your
> responsibility. See [Disclaimer](#disclaimer).

> [!CAUTION]
> **Transmit is off by default.** `AllowTransmit=1` lets the driver send frames onto a bus. Transmit onto a bus is not
> tested on this cable. Use it on a bench bus only, never on a vehicle.

> [!CAUTION]
> **Receive rate can lock the adapter.** Above about 300 frames per second on HS-CAN the adapter can stop answering until
> it is unplugged from USB and the vehicle. Set `HwFilterIds` to a few exact IDs whose rates add up to well under that.

## What it does

The OP-COM firmware moves raw CAN frames. It has no ISO 15765 transport, message filters beyond six exact IDs and two masks,
periodic messages, timestamps or transmit confirmation. The OpenDIAG driver is a thin client because its firmware
does that work. This driver cannot be, so it carries a host-side J2534 engine ([driver/engine.cpp](driver/engine.cpp),
[driver/isotp.cpp](driver/isotp.cpp)) on top of the adapter protocol ([opcom/](opcom/)):

| Layer | Source | Does |
| --- | --- | --- |
| 05.00 / 04.04 API | `driver/api.cpp`, `driver/exports.cpp`, `legacy/` | The exported J2534 functions. The 04.04 library loads the 05.00 one and translates, as in the OpenDIAG driver. |
| Engine | `driver/engine.cpp` | Channels, pass and block filters, receive queues, transmit with `TX_INDICATION`, periodic messages, `SET_CONFIG`/`GET_CONFIG`, select, wait wake-up. |
| ISO 15765-2 | `driver/isotp.cpp` | Segmentation, flow control, block size, STmin, wait frames, timeouts, extended addressing, padding. Pure code with the time passed in. |
| Adapter protocol | `opcom/protocol.cpp`, `opcom/session.cpp` | Framing, command builders, reply matching, one reader thread, one command in flight. |
| Platform | `platform/` | Serial port, TCP socket, threads, mutexes, files, for Windows and POSIX. |

### Supported

- `CAN` on HS-CAN (OBD pins 6 and 14, 500 kbit/s, 11-bit IDs) and ISO 15765 logical channels on it.
- The `CAN_ID_BOTH` connect flag (what Caruspex sends). The cable is 11-bit only, so the flag changes nothing on the bus;
  29-bit transmit is still refused, and any other connect flag is refused with `ERR_FLAG_NOT_SUPPORTED`.
- **MS-CAN** (pins 3 and 11, 95200 baud) and **single-wire CAN** (pin 1, 33333 baud, no 83.33 kbit/s mode, no wake-up).
  Both have received steady traffic on a vehicle (reads only); their bit timing is not proven. They use the
  same `CAN` protocol ID; the pins choose the bus. See "The pattern in the three setups" in [docs/opcom-protocol.md](docs/opcom-protocol.md).
- Pass and block filters (host evaluated), up to six exact IDs also set in the adapter (`HwFilterIds`; the adapter has six filters and two masks). HS-CAN connects with an initial filter, `7E8` to `7ED`, unless `HwFilterIds` lists others or says `all`.
- `PassThruQueueMsgs`, periodic messages, `ECHO_PHYSICAL_CHANNEL_TX`, ISO 15765 `BS`, `STMIN`, `BS_TX`,
  `STMIN_TX`, `WAIT_LIMIT`, `PAD_VALUE`, `N_BS_MAX`, `N_CR_MAX`.
- 04.04 `ISO15765` connections with flow control filters, through the 04.04 library.

### Not supported (returns an error, never a fake success)

single-wire CAN's 83.33 kbit/s and wake-up modes, CH-CAN (pins 12 and 13; the one bus still unverified, and the driver refuses those pins), K-line (`ISO9141`, `ISO14230`, 5-baud and fast
init), J1850, 29-bit IDs, repeat messages, programming voltage, voltage readings, the adapter's firmware update
protocol. The research gives no verified commands or bus routing for most of these. The table in
[docs/opcom-protocol.md](docs/opcom-protocol.md) gives each one's research status and the open item that blocks it.

### Transmit is off by default

With `AllowTransmit=0` (the default) the driver only listens: `PassThruQueueMsgs`, periodic messages and the ISO 15765
flow control frames it would answer a multi-frame response with are all refused. Set `AllowTransmit=1` under `[opcom]`
in `opcom.ini` when you mean to send frames. This is a guard for an unverified driver, not a substitute for the
application's own checks. Nothing in this driver flashes, erases, resets or clears anything on a vehicle.

## Install and configure

Packages: `opcom-j2534-driver-windows-x86.zip`, `opcom-j2534-driver-windows-x64.zip`,
`opcom-j2534-driver-linux-x64.zip`, `-armhf.zip`, `-arm64.zip` (see the CI artifacts or a release).

- Windows: run `install.cmd` (or `install-x64.cmd`) from an administrator prompt, then edit
  `%ProgramData%\OpCom\opcom.ini`. The two packages can be installed together. Set the FTDI port's latency timer to
  1 or 2 ms in Device Manager (the default is 16 ms; at 16 ms every adapter command takes about 16 ms, three times as long as at 1 or 2 ms, bench). If Device Manager shows no COM port for the cable, Windows has no
  driver for its USB ID. The OP-COM USB V2 seen during bring-up reports `0403:4F50`, which the stock FTDI driver does not
  bind. Install the cable's own driver, or add the ID with FTDI's CDM tool, then replug the cable. If the driver is
  installed but still creates no COM port (the cable's driver can leave "Load VCP" off), set `Transport=d2xx` in
  `opcom.ini` instead. That needs the `opcom-j2534-driver-d2xx-windows-*.zip` package (built with `D2XX=1`); the
  default package refuses `Transport=d2xx`. Install one Windows package only: the default, D2XX and WinUSB packages all contain the same
  DLL names. The driver then opens the cable through `ftd2xx.dll` from the system folder, so no port is
  needed; set `D2xxSerial=` to the cable's serial number when more than one is attached. The latency timer is set to
  2 ms by the driver on this path (`D2xxLatencyMs` under `[opcom]`, 1 to 255). The d2xx transport was run on the cable on the bench and on a running vehicle, reads only (the x64
  package; see docs/bring-up.md); transmit onto a bus is not tested.
- Windows, WinUSB (optional, not in the release workflow): use this only when the FTDI driver is not wanted for the cable.
  Build with `OPCOM_WINUSB=1` (`docker compose run`, see `tools/docker_build.sh`), which gives
  `opcom-j2534-driver-winusb-windows-x86.zip` and `-x64.zip`, and install that package as above. The zip also holds the
  install guide and test scripts in its `winusb` folder (`winusb\README.txt`), which are the steps to follow on a
  machine. From the repo, the same scripts are in `packaging/winusb`. Then, from an elevated PowerShell in that folder,
  with the cable plugged in: run `make-catalog.ps1` (needs the Windows SDK's `makecat`),
  then `install-test.ps1`. It trusts the self-signed test certificate on this machine, installs `opcom-winusb.inf` and
  restarts the cable so WinUSB binds to it. Set `Transport=winusb` in `opcom.ini`. While WinUSB is bound, the cable has no
  COM port and D2XX cannot open it. `uninstall-test.ps1` (elevated) removes the package and the certificate and restarts
  the cable so FTDI's driver binds again. To check, read the cable's `DEVPKEY_Device_Service` property with `Get-PnpDeviceProperty`: it reads `WinUSB` when bound.
- Loopback bench tool: `make loopback` builds `opcom-loopback`, which sets the HS-CAN filter (`82 02`, masks `7FF`, up to six IDs), asks the CAN module for loopback mode (`82 03`) and sends test frames that return through the filters, so the transmit path, the filter and both ID byte orders can be checked with no bus. It sends nothing until `82 03` is answered `C2 03 00` and the adapter still answers. Run it only with the cable off any vehicle. Not part of the packages.
- Read-only probe: `make probe` (cross-compile as for the driver) builds `opcom-probe`, which opens the cable,
  listens for 300 ms, sends only the `0xAA` firmware version query (and `0xAB` identity with `--identity`) and prints
  every byte sent and received. It sends no init sequence, bus setup, filter or transmit command. `--command` sends one query instead and accepts only `3E` (what the original software sends first), `AA` or `AB`. The frame always goes out one byte per write, which this cable needs (a burst gets a `7F 7F` error); `--byte-gap-us` sets the pause between bytes (default 500, the driver's `ByteGapUs`). `--repeat N` (with `--command`) sends the query N times in one open session, traces the first and prints the totals. Example:
  `opcom-probe.exe --transport d2xx --serial <cable serial>`. `--checksum payload` tries the other framing (item C9). Not
  part of the release packages.
- Frame writing: the cable rejects a frame whose bytes arrive back to back, so the driver (and the probe) write each frame
  one byte at a time with `ByteGapUs` microseconds between bytes (`[opcom]`, default 500, range 0 to 5000, all transports).
  A 14-byte frame costs about 7 ms at the default. Measured on one cable only; see `docs/opcom-protocol.md`.
- Linux (not validated on hardware): copy `libopcom.so` and `libopcom0404.so` somewhere the application can load them (the 04.04 library loads the
  05.00 one from its own folder), copy `opcom.ini` to `/etc/opcom/opcom.ini` or set `OPCOM_DRIVER_CONFIG`, set `COM=` to
  the cable (`ls /dev/serial/by-id/`), and install `99-opcom.rules` for the latency timer and port access. The rule matches `0403:6001` only. A cable with another
  ID needs its own line in the rules file.
- Linux D2XX (optional, not validated on hardware): use the `opcom-j2534-driver-d2xx-linux-*.zip` package (or build
  with `make D2XX=1`), install FTDI's `libftd2xx.so` (the loader tries `libftd2xx.so`, then `libftd2xx.so.1`), and set
  `Transport=d2xx`. Use the D2XX package or the default one on a machine, not both: they contain the same file names. The FTDI library is not in this repository and
  is not bundled. The same transport code serves Windows, so the two platforms share one implementation.
- Linux, cable on `ftdi_sio` (optional, not validated on hardware): a package built with `FTDI_SIO_4F50=1` (see
  `tools/package_unix.sh`) also ships `99-opcom-4f50.rules`, which binds the V2 cable (`0403:4F50`) to `ftdi_sio` so it
  appears as a serial port. Use it or D2XX for a given cable, not both: while `ftdi_sio` holds the cable, D2XX cannot
  open it.

Settings are described in [opcom.ini](opcom.ini). Logs are off by default (`[logging] Enabled=1`); the frames log then holds every command and reply, and `BusFrames=1` also holds the raw payload of every received bus frame (off by default: one file write per frame).

| Platform | System configuration | User log directory |
| --- | --- | --- |
| Windows Vista and later | `%ProgramData%\OpCom\opcom.ini` | `%LOCALAPPDATA%\OpCom\logs\` |
| Windows XP SP3 | `%ALLUSERSPROFILE%\Application Data\OpCom\opcom.ini` | `%USERPROFILE%\Local Settings\Application Data\OpCom\logs\` |
| Linux | `/etc/opcom/opcom.ini` | `$HOME/.local/state/opcom/` |

`OPCOM_DRIVER_CONFIG` selects another file, which must exist.

## Build and test

Build and test in Docker. On Windows, run the commands inside WSL (`wsl -d Debian`); the Windows `docker` command is not
used.

```sh
# Windows packages (x86 and x64), built twice and compared; also runs the host tests
mkdir -p build/docker
docker compose run --rm --build opcom-driver            # add --arch x86 or --arch x64 for one

# Linux packages (x64, armhf, arm64); the x64 stage runs the host tests
# The commit time goes into the ZIP entries. Outside a git checkout, use a fixed time instead
# (1767225600 is 2026-01-01 UTC) and say in the release notes which one you used.
T=$(git log -1 --format=%ct 2>/dev/null); SOURCE_DATE_EPOCH=${T:-1767225600}
docker build -f Dockerfile.unix --target export \
  --build-arg SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH \
  --output type=local,dest=build/dist/unix .

# Inside a Linux build environment
make test                 # unit tests, then tests/run_tests.py against the built libraries
make test COVERAGE=1      # instrumented, then report with gcovr
make test D2XX=1          # also builds the D2XX transport; d2xx_test runs against tests/fake_ftd2xx.c
```

`D2XX=1` is off by default on both platforms. With it, the build includes the FTDI D2XX transport
(`platform/d2xx.cpp`), which loads FTDI's library at run time and has no link-time dependency on it. Without it,
`Transport=d2xx` is refused with "not built into this driver". `WINUSB=1` (Windows only, also off by default) builds
`Transport=winusb`, which opens the cable through `winusb.dll` and `setupapi.dll` loaded at run time. It needs a WinUSB
driver bound to the cable through an INF that declares the interface GUID in `platform/winusb.cpp`. The test package is
`packaging/winusb/` (INF, catalog script, install and uninstall scripts): it is signed with a self-signed test certificate,
not a Microsoft or FTDI signature, and its install trusts that certificate machine-wide. On the bench (one cable, one PC), the driver DLL
(`opcom64.dll`, `WINUSB=1`) opens the cable, reads its firmware version and closes it, and the probe (`opcom-probe --transport winusb`) reads the firmware version over this path. Closing the device clears the cable's DTR and RTS lines, so the LED goes off after a session; before that change the LED stayed on and the next open could go unanswered until a replug. A vehicle over WinUSB and transmit over WinUSB have not been run. The FT232R protocol it uses (`platform/ftdi_usb.cpp`) is
built everywhere and covered by the host tests. The Linux package adds `99-opcom-4f50.rules` only when
built with `FTDI_SIO_4F50=1`; see the Linux notes under Install and configure.

The tests are of three kinds, and none touches hardware:

- `tests/unit_test.cpp`: framing, commands, and the ISO 15765 machines, with no port or clock.
- `tests/run_tests.py`: loads the real `.so` files through `ctypes` and drives them against `sim/opcom_sim.py`, a
  software adapter that follows [docs/opcom-protocol.md](docs/opcom-protocol.md). It includes a 04.04 round trip.
- `tests/test_wincompat.py` and `tools/check_wincompat.py`: static checks of the Windows DLLs (machine type, loader
  version, imports against a curated XP and Windows 7 list, exports). The Windows DLLs are **not run** in CI. The 64-bit
  package was run on Windows against the cable (bench, PC only); the 32-bit package was not.

The peer is an emulation of what the research says, so a pass shows the driver agrees with that document. It does not
show the adapter, the FTDI cable, bus timing or a vehicle behave that way.

## Try it without hardware

`sim/opcom_sim.py` is a simulated OP-COM adapter with one ECU on the simulated bus. `tools/test_app.py` runs the same
J2534 steps against it, or against a live cable with `--target live`:

```sh
python3 sim/opcom_sim.py --port 23200                              # the simulated adapter
python3 tools/test_app.py --native build/linux/release/libopcom.so  # the test app, against its own sim
```

Live runs keep transmit off unless `--allow-transmit` is given. The docs site (built from `mkdocs.yml`) has the full
description: [simulator](docs/simulator.md) and [test app](docs/test-app.md).

### As a bench sender

The OP-COM cable can send numbered CAN frames to test another adapter's receive path. Any J2534 application that transmits
numbered frames can do this: point it at this driver with `OPCOM_DRIVER_CONFIG=<an opcom.ini with AllowTransmit=1>` and
select the `OpCom` device. It is for a bench bus only,
never a vehicle. The cable takes a frame as a 17-byte write with a pause between bytes, so it sends about 100 frames a
second at the default `ByteGapUs` (about 230 at best with none): 2% to 5% of a 500 kbit/s bus, not a 30, 60 or 90% load.
Transmit onto a real bus is untested on this cable.

## Documentation

The docs site is built from `docs/` with Zensical, as the OpenDIAG firmware site is:

```sh
pip install "zensical~=0.1.1"
zensical build --strict        # writes build/github-site
```

## Layout

```
driver/    05.00 API, engine, ISO 15765, settings
opcom/     adapter protocol: framing, commands, session
legacy/    04.04 adapter (from the OpenDIAG driver)
platform/  serial, TCP, threads, files (Windows, Linux, macOS)
common/    API call tracing
include/   J2534 headers
tools/     build, packaging, Windows compatibility checks and the test app
sim/       simulated adapter and bus, and the J2534 ctypes binding shared by the tests
tests/     unit tests and end-to-end tests against the simulator
docs/      the docs site: simulator, test app, protocol notes and the bench bring-up checklist
packaging/ install scripts, udev rule
```

## Known limits

- **Hardware limit: about 300 received frames per second on HS-CAN.** Above it the OP-COM cable damages its output and then stops
  answering until it is unplugged from USB and the vehicle (bench and vehicle runs, firmware 1.99). Keep `HwFilterIds` to
  at most six IDs whose rates add up to well under 300 per second; do not receive an unfiltered busy bus. Details and the measurements:
  [docs/opcom-protocol.md](docs/opcom-protocol.md#hardware-limit-receive-rate-on-hs-can-about-300-frames-per-second). The driver
  traces a warning above 250 per second and, if the adapter locks up, reports it with the recovery step (unplug the cable from USB
  and from the vehicle, plug both back in, reopen): `adapter locked up: unplug it from USB and the car, replug, reopen`.
- On hardware, `82 01` is answered `C2 01 00` and `82 03` `C2 03 00`; the driver still accepts silence for them.
- Host-side ISO 15765 timing runs over a serial link with USB and FTDI latency. STmin and flow control response times can
  be missed by margins a device-side implementation does not have. Measure before relying on it. The default
  `N_BS_MAX` and `N_CR_MAX` are 1 s (ISO 15765-2 values); they were not checked against the J2534-1 05.00 defaults.
- macOS code exists in `platform/` (inherited) but is not built or packaged.
- The configuration is a text file. There is no GUI configuration tool (the OpenDIAG one is not ported).
- Line coverage of the new sources (`driver/`, `opcom/`) was 95.8% when measured (host run in Docker, gcovr 5.2; `session.cpp` and `protocol.cpp` 100%, `engine.cpp` 94%, `exports.cpp` 86%); the inherited shim, platform and trace
  code is exercised mostly by tests that live in the OpenDIAG repository. CI fails below 90% for the new sources.

## Licence and provenance

GPL-3.0-only (see `LICENSE`, copied from the OpenDIAG firmware repository). `platform/`, `common/`, `legacy/`, `include/`, `tools/` and the Windows packaging started as copies from
`opendiag-firmware/j2534_driver` and were renamed. Fixes there that apply here need to be ported by hand.

## Disclaimer

This software is provided **as-is, without warranty of any kind**, express or implied, including but not limited to
warranties of merchantability and fitness for a particular purpose, as set out in sections 15 and 16 of the
[GNU General Public License](LICENSE). **You use it entirely at your own risk.**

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
  receive-rate limit in [features.md](features.md)). Work on a stationary vehicle, and keep the cable clear of the
  driver's controls while it is connected.
