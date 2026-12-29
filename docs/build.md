# Build and test

Build and test in Docker. On Windows, run the commands inside WSL (`wsl -d Debian`). The Windows `docker` command is not
used.

## Windows packages

```sh
mkdir -p build/docker
docker compose run --rm --build opcom-driver            # both architectures; add --arch x86 or --arch x64 for one
```

The script builds each package twice from clean trees and fails if the two ZIPs differ. It runs the host tests first.
Each package carries both transports, D2XX and WinUSB. `Transport` in [`opcom.ini`](https://github.com/matt2005/j2534_opcom/blob/main/opcom.ini) picks one.

## Linux packages

```sh
# The commit time goes into the ZIP entries. Outside a git checkout, use a fixed time instead
# (1767225600 is 2026-01-01 UTC) and say in the release notes which one you used.
T=$(git log -1 --format=%ct 2>/dev/null); SOURCE_DATE_EPOCH=${T:-1767225600}
docker build -f Dockerfile.unix --target export \
  --build-arg SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH \
  --output type=local,dest=build/dist/unix .
```

The x64 stage runs the host tests. armhf and arm64 are compiled and linked only.

## Inside a Linux build environment

```sh
make test                 # unit tests, then tests/run_tests.py against the built libraries
make test COVERAGE=1      # instrumented, then report with gcovr
make test D2XX=1          # also builds the D2XX transport; d2xx_test runs against tests/fake_ftd2xx.c
```

## Transport flags

| Flag | Default | Effect |
| --- | --- | --- |
| `D2XX=1` | off | Builds the FTDI D2XX transport ([`platform/d2xx.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/platform/d2xx.cpp)). It loads FTDI's library at run time, so there is no link-time dependency. Without it, `Transport=d2xx` is refused with "not built into this driver". |
| `WINUSB=1` | off | Windows only. Builds `Transport=winusb`, which loads `winusb.dll` and `setupapi.dll` at run time. Without it, `Transport=winusb` is refused the same way. |

The Windows packages set both. The WinUSB test package in [`packaging/winusb/`](https://github.com/matt2005/j2534_opcom/tree/main/packaging/winusb) needs a WinUSB driver bound to the cable
through an INF that declares the interface GUID used in [`platform/winusb.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/platform/winusb.cpp). It is signed with a self-signed test
certificate, and its install trusts that certificate machine-wide. See [install.md](install.md#winusb).

The FT232R protocol code ([`platform/ftdi_usb.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/platform/ftdi_usb.cpp)) is built on every platform and covered by the host tests.

## Tests

None of these touches hardware.

- [`tests/unit_test.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/tests/unit_test.cpp): framing, commands and the ISO 15765 state machines, with no port or clock.
- [`tests/run_tests.py`](https://github.com/matt2005/j2534_opcom/blob/main/tests/run_tests.py): loads the built `.so` files through `ctypes` and drives them against [`sim/opcom_sim.py`](https://github.com/matt2005/j2534_opcom/blob/main/sim/opcom_sim.py), a
  software adapter that follows the [protocol notes](opcom-protocol.md). It includes a 04.04 round trip.
- [`tests/test_wincompat.py`](https://github.com/matt2005/j2534_opcom/blob/main/tests/test_wincompat.py) and [`tools/check_wincompat.py`](https://github.com/matt2005/j2534_opcom/blob/main/tools/check_wincompat.py): static checks of the Windows DLLs (machine type, loader
  version, imports against a curated XP and Windows 7 list, exports). The Windows DLLs are not run in CI.

The peer is an emulation of what the research says, so a pass shows the driver agrees with that document. It does not
show that the adapter, the FTDI cable, bus timing or a vehicle behave that way.

## Source layout

```
driver/    05.00 API, engine, ISO 15765, settings
opcom/     adapter protocol: framing, commands, session
legacy/    04.04 adapter (from the OpenDIAG driver)
platform/  serial, TCP, threads, files (Windows, Linux, macOS)
common/    API call tracing
include/   J2534 headers
tools/     build, packaging, Windows compatibility checks, config tool and the test app
sim/       simulated adapter and bus, and the J2534 ctypes binding shared by the tests
tests/     unit tests and end-to-end tests against the simulator
docs/      this site: simulator, test app, protocol notes and the bench bring-up checklist
packaging/ install scripts, WinUSB test package, udev rules
```

## This site

The docs site is built from [`docs/`](https://github.com/matt2005/j2534_opcom/tree/main/docs) with Zensical, as the OpenDIAG firmware site is:

```sh
pip install "zensical~=0.1.1"
zensical build --strict        # writes build/github-site
```

CI runs the same build in [`.github/workflows/docs.yml`](https://github.com/matt2005/j2534_opcom/blob/main/.github/workflows/docs.yml).
