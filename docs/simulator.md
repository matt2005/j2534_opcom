# Try it without hardware

[`sim/opcom_sim.py`](https://github.com/matt2005/j2534_opcom/blob/main/sim/opcom_sim.py) is a simulated OP-COM adapter. It speaks the adapter protocol over TCP, so the driver can run on a
PC with no cable, no vehicle and no FTDI driver. The driver connects to it with `Transport=tcp`, the same way the
driver's own tests do.

!!! note "A simulation, not hardware"
    The simulator follows [Adapter protocol](opcom-protocol.md). It has no timing, no CAN controller and no bus. A run
    shows that the driver agrees with that document. It does not show that an adapter, a cable or a vehicle behaves the
    same way.

## Run it

From the repository root:

```sh
python3 sim/opcom_sim.py --port 23200
```

The banner names the simulator, so nobody mistakes it for a cable. It listens on `127.0.0.1` and takes one client at a
time. Each client gets a fresh adapter with the fleet of six control units on the simulated bus (`--ecus engine` gives the
engine alone).

Point the driver at it in [`opcom.ini`](https://github.com/matt2005/j2534_opcom/blob/main/opcom.ini):

```ini
[device]
Name=OpCom
Transport=tcp
Host=127.0.0.1
Port=23200

[opcom]
ChecksumMode=length
AllowTransmit=1
```

`Port=23200` is the driver's default, so the simulator's default port needs no change. Set `AllowTransmit=1` to send
frames. A real J2534 application can then open the driver as usual: `PassThruOpen` with `J2534-1:OpCom`, then
`PassThruConnect` on HS-CAN.

## Options

| Option | Default | What it changes |
| --- | --- | --- |
| `--host` | `127.0.0.1` | Address to listen on. |
| `--port` | `23200` | TCP port. |
| `--version` | `1.70` | Firmware version reported by the `AA` command. |
| `--checksum` | `length` | Framing the adapter accepts: `length` (the checksum covers the length bytes, as the bench cable does, C9) or `payload` (an earlier decompile reading, which the cable does not speak). |
| `--rx-id` | `be` | Byte order of the four ID bytes in received frames: `be` or `le`. `be` is what the bench cable sends (C1, settled). |
| `--silent-mode-requests` | off | Do not reply to `82 01` and `82 03`. The cable replies `C2 01 00` and `C2 03 00` (bench); the 1.70 firmware simulator never did, so this reproduces that. |
| `--silent` | off | Send nothing, as a dead adapter would. Tests the driver's open-time check. |
| `--drop-acks` | off | Accept transmitted frames but never confirm them. Tests `TX_FAILED` handling. |
| `--no-ecu` | off | Leave the simulated bus empty, so requests get no reply. |
| `--ecus` | `fleet` | `fleet`: the six control units of the table below. `engine`: the engine ECU alone, as before the fleet. |
| `--no-broadcast` | off | The control units send no status frames on HS-CAN. |
| `--bus-traffic` | off | Steady sample traffic on MS-CAN (63 frames a second over 30 IDs, `200` to `21D`) and single-wire CAN (65 a second over 31 IDs, `300` to `31E`) while the adapter is set to that bus. The rates are the vehicle's; the IDs and data are sample values. Frames are sent only in normal mode, and a pause in another mode is skipped, not sent later. |

The options that were open in the research (`--checksum`, `--rx-id`, `--silent-mode-requests`) are settings here, so a run
states which assumption it makes. On the bench cable, `length` (C9) and `be` (C1) are settled, and `--silent-mode-requests` is off because the cable answers `82 01` and `82 03`. Match the driver's `ChecksumMode` and `RxIdByteOrder` to the simulator's options.

## What the simulator does

- **Framing:** `[length u16 LE][payload][checksum]`, with checksum errors answered `7F 7F 7F` and counted.
- **Replies:** the reply rule from [Adapter protocol](opcom-protocol.md#reply-rule). The init sequence, the version
  request, bus selection, CAN mode requests, filter slots and the `3E` command all get replies. Every reply row in the
  command table of [Adapter protocol](opcom-protocol.md) is pinned by `DocumentedRepliesTests`. A command the firmware
  does not handle gets `7F <command> 12`.
- **Transmit:** a `90` frame is acknowledged with `D0` and then goes onto the simulated bus.
- **Receive:** frames the simulated ECU sends come back as `91` frames.
- **Services of each unit (the engine is at `7E0` / `7E8`), with the functional address `7DF`:** the services Caruspex sends on CAN. The values are sample
  values made up for the simulator, not a vehicle's data.
    - OBD-II mode `01` (supported-PID bitmaps and ten PIDs), `02` (the engine's one freeze frame, frame 0, stored for P0301),
      `03` and `07` (stored and pending codes), `04` (clears the
      stored codes), `06` (no supported TIDs), `09` (supported IDs, VIN, calibration ID, CVN and ECU name) and `0A`
      (permanent codes). A functional request the ECU cannot answer gets no reply, as on a vehicle.
    - UDS services, each in the order ISO 14229-1 gives its checks:
        - `10` session control (`01`, `02` programming, `03` extended), `11` ECU reset (`01` to `03`), `3E` tester present
          (with or without the suppress bit), `14` clear codes (`FF FF FF`), `19 02` codes matching a status mask, `1A 80`.
        - `22` read identifiers (several in one request; `F187`, `F18C`, `F190`, `F191`, `F195`) and `23` read memory
          by address (only inside a region that was written).
        - `27` security access: a seed (odd sub-function) and a key (even sub-function). The key rule is XOR with a sample
          mask. The first two wrong keys give `35`, the third `36`. A seed is used once.
        - `28` communication control and `85` DTC setting: the state is recorded and nothing is switched on the bus.
        - `2E` write identifier: every write is accepted and kept in `received`. The simulator has no write protection.
        - Programming: `31` routines (`FF00` erase, which needs security and clears memory; `0203` dependency check, which
          needs only the programming session), `34` request download (programming session and security), `36` transfer
          data (the block counter must be the next one; it wraps after `FF`), `37` transfer exit (every byte must be in),
          and `3D` write memory by address (programming session and security). The positive replies carry the ECU's
          maximum block length, `0020`.
    - Any other service on `7E0` gets `7F <sid> 11`. The services the model does not cover are `24`, `29`, `2A`, `2C`,
      `2F`, `35`, `38`, `83`, `84`, `86` and `87`, and any id not listed above. A functional request gets no negative response, so an unsupported service
      is silent there. Each negative response that a modelled service gives (`12`, `13`, `22`, `24`, `31`, `33`, `35`,
      `36`, `73`, `7F`) comes from the check named in the service list above.
    - `22 F1 90` gets a 20-byte multi-frame response, `62 F1 90` followed by bytes `01` to `11`. The ECU waits for the
      driver's flow control and sends the block size the driver asks for. It sends no STmin delay. A multi-frame request is
      reassembled, so a long transfer block arrives whole.

The programming model's seed, key rule, block length and memory are sample values for the simulator. They are not any
vehicle's, and a run against the simulator says nothing about a real control unit's security or programming.

The ECU and bus are in [`sim/opcom_sim.py`](https://github.com/matt2005/j2534_opcom/blob/main/sim/opcom_sim.py) as `EcuStub` and `Adapter`, so a test can add nodes of its own. `EcuStub` takes
`dtcs` and `permanent` lists to give the simulated ECU stored, pending and permanent codes.

**The fleet** (`FLEET`, `build_fleet`). Six control units, at the request addresses Caruspex uses, each answering on
request + 8. Only the engine answers OBD-II. Each unit answers `22` with its own part, serial, hardware and software
numbers (`F187`, `F18C`, `F191`, `F195`; the engine also has `F190`). Each sends a status frame on HS-CAN with a counter
byte:

| Unit | Request / reply | OBD-II | Status frame, frames a second |
| --- | --- | --- | --- |
| engine | `7E0` / `7E8` | yes | `0F0`, 40 |
| gearbox | `7E1` / `7E9` | no | `1A0`, 20 |
| ABS | `760` / `768` | no | `1B0`, 20 |
| airbag | `737` / `73F` | no | `2C0`, 10 |
| instruments | `720` / `728` | no | `3D0`, 10 |
| climate | `744` / `74C` | no | `4A0`, 5 |

The engine also stores P0301 (confirmed) and P0420 (pending), and has one freeze frame for P0301, with the same sample
values as mode 01. The other units store no codes.

The status frames add up to about 105 a second, under the cable's 300 a second receive limit. The default hardware filter
(`7E8` to `7ED`) drops them, so the driver sees them only with `HwFilterIds=all`. The identities and rates are sample
values, not a vehicle's.

The UDS reply layouts were written from ISO 14229-1 as remembered. They are not checked against the standard text, which
is not in this workspace. The driver test (`programming sequence through the driver`) uses the same layouts, so it cannot
catch a mistake in them.

## What it does not do

- No timing: replies are immediate, so STmin, flow-control timing and the `78` response-pending exchange are not tested.
- No state across connections: each client gets a new adapter and a new fleet, so a clear (mode 04 or UDS 14) in one run
  is not seen by the next run. A clear is checked by the simulator's tests, not by a clear-then-read run through the CLI.
- No bus: frames are not arbitrated. The fleet's status frames are fixed-rate sample traffic, not a module's real schedule,
  and the units do not react to each other or to the driver's frames except through their own replies.
- No K-line or J1850 traffic. MS-CAN and single-wire CAN carry only the sample traffic of `--bus-traffic`, and no module answers
  a request there. None of this checks that the bus setup matches a real module.
- No firmware update, no bootloader, and no real programming: the simulated download only keeps the bytes in memory.
- The ECU's data is made up. The engine's codes and freeze frame are listed in the fleet section; any other fault state
  comes from a test. A run of `caruspex_cli` against the simulator reports the sample VIN and identification, and the
  engine's P0301 and P0420.

## Run the simulator's tests

```sh
python3 sim/test_sim.py
```

These test the simulator against the documented wire rules: framing, the checksum modes, the reply rules, the ECU and
the TCP server. They say nothing about the driver. The driver's own tests and the [test app](test-app.md) do that, and
`make test` runs all three.
