# Test app

[`tools/test_app.py`](https://github.com/matt2005/j2534_opcom/blob/main/tools/test_app.py) is a J2534 application. It loads the driver the way a real application does, and runs one fixed
sequence of steps. The same steps run against the [simulated adapter](simulator.md) or against a live OP-COM cable.
Only the transport changes.

## Run it against the simulator

No hardware is needed. The app starts the simulator itself on a free loopback port.

```sh
python3 tools/test_app.py --native build/linux/release/libopcom.so
```

Output from a run:

```text
Target: simulated adapter, no hardware (127.0.0.1:37253)
[PASS] sim open
[PASS] sim read version: OP-COM 1.70; DLL OpCom unknown, API 05.00
[PASS] sim connect HS-CAN: pins 6/14 at 500000 baud
[INFO] sim listen: 0 received frames in 3 s (the simulator sends no traffic of its own)
[PASS] sim tester present: 7e 00
[PASS] sim read identification: 62 f1 90 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 10 11
5 passed, 0 failed, 1 for information, 0 skipped
```

Use the library built for your platform: `libopcom.so` on Linux, `opcom32.dll` for a 32-bit Python on Windows, or
`opcom64.dll` for a 64-bit one. The app's Python must match the DLL's bitness.

## Run it against a live cable

```sh
python3 tools/test_app.py --native opcom64.dll --target live --port COM3 --listen 5
```

`--port` is the COM port on Windows (`COM3`) or the serial device on Linux (`/dev/ttyUSB0`, or the path under
`/dev/serial/by-id/`). The app writes its own [`opcom.ini`](https://github.com/matt2005/j2534_opcom/blob/main/opcom.ini) for the run, so the installed configuration is not used.

Before you run it, read [Bench bring-up](bring-up.md). Stages 1 to 3 settle the adapter-level items. The app adds no
checks of its own beyond the steps below.

### Transmit is off unless you allow it

On a live cable, transmit is off by default. The app then runs only the listen step, and it reports the two ECU steps as
skipped. Add `--allow-transmit` to send the two requests. The simulator always allows transmit.

The app sends only two services, and neither writes anything:

| Service | Request | Expected reply |
| --- | --- | --- |
| `3E` tester present | `3E 00` | `7E 00` |
| `22` read data by identifier | `22 F1 90` | `62 F1 90` and the identification data |

It never sets the programming voltage, never sends a write, session, reset or clear service, and never reaches the
bootloader. Adding a service means editing [`tools/test_app.py`](https://github.com/matt2005/j2534_opcom/blob/main/tools/test_app.py): the app refuses any other service in code.

For a sustained, numbered frame source instead of two requests (testing another adapter's receive path), use a separate
transmit tool. This app sends only the requests above.

## The steps

| Step | What it does | Sim result | Live result |
| --- | --- | --- | --- |
| open | `PassThruOpen` on `J2534-1:OpCom` | must pass | must pass |
| read version | `PassThruReadVersion` | firmware must be 1.70 | the firmware the adapter reports |
| connect HS-CAN | `PassThruConnect` on pins 6 and 14 at 500000 baud | must pass | must pass |
| listen | pass-all filter, then count frames for `--listen` seconds | information | information |
| tester present | ISO 15765 request `3E 00` on `7E0` | must reply `7E 00` | a reply, or "no ECU answered" |
| read identification | ISO 15765 request `22 F1 90` on `7E0` | must match the simulated ECU's answer | the bytes the ECU returned |

## How to read the output

Each line starts with a status and the target:

- `PASS` means the check met its expectation.
- `FAIL` means the driver or the simulator did not behave as the expectation says. The app exits with status 1.
- `INFO` reports what the adapter or the vehicle returned, without a pass or fail. On a live cable, a missing ECU reply is
  `INFO`, because the bus may have no module on it.
- `SKIP` means the step did not run, and says why.

A `sim` line checks the driver against the simulated replies. A `live` line reports what came back. The target is named
on every line so the two are never confused.

## Options

| Option | Default | What it does |
| --- | --- | --- |
| `--native PATH` | required | The 05.00 library: `libopcom.so`, `opcom32.dll` or `opcom64.dll`. |
| `--target` | `sim` | `sim` or `live`. |
| `--port` | none | Live only: the COM port or serial device. |
| `--listen SECONDS` | `3` | How long to listen for traffic. |
| `--allow-transmit` | off | Live only: send the two requests. The simulator always allows transmit. |

## Run it in the build

`make test` builds the libraries, runs the driver's tests and the simulator's tests, and then runs the app against the
simulator. A failure in the app stops the build. Only the simulator target runs in `make test`. A live cable is never
opened by the build or by CI.
