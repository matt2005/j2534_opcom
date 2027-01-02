# Bench bring-up

!!! danger "Caution: real hardware"
    These stages drive a real adapter. Stage 3 transmits onto a bench bus with a target module on a harness. Run a stage
    only when you have authorised it. Nothing here transmits onto a vehicle.

The driver was first run against a software peer and then against one cable (firmware 1.99, Windows x64, D2XX) on the bench and on a running vehicle, reads only. The stages below were the plan; the Results section records what the runs showed. These stages turn the unverified items in
[opcom-protocol.md](opcom-protocol.md) into recorded results. Do them in order, record each outcome next to its item id
in the research's open-items list, and stop at the first surprise.

Nothing here touches a car until stage 4 (and stage 4 here was passive). Do not run a stage the user has not authorised. Do not change the adapter's
firmware or use its bootloader protocol.


## Bench configuration

- The live driver config (`%ProgramData%\OpCom\opcom.ini`, see README) now has `Transport=d2xx` and `D2xxSerial=<cable serial>`.
  It was `Transport=com` with `COM=COM3`; the `COM` line is kept. This PC's cable has no COM port.
- With `D2xxSerial` empty, the installed x64 driver returned
  `PassThruOpen` status 8, "no OP-COM cable found through D2XX". In the same session, D2XX listed the cable with serial
  `<cable serial>`, ID `0x04034F50`, flags 0. The cause is not found. Setting the serial fixed it.
- With the serial set, `PassThruOpen` and `PassThruConnect` (HS-CAN, 500000) succeeded for a 20-second read-only
  capture through the logger's `j2534` backend, with `--filter 7DF,7E0,5E8,7E8`. It logged 0 frames, because there
  was no bus traffic. The OP-COM backend over `--port D2XX` also opened the cable, ran its init and set HS-CAN.
- Evidence: bench, cable on the PC, no vehicle, `AllowTransmit=0`.

## Where it stands

| Stage | Done | Evidence |
| --- | --- | --- |
| 0 probe | yes | `3E`, `AA`, `AB`: 949 of 950 queries answered, byte-per-write pacing required |
| 1 USB only | yes | `PassThruOpen`, 50 cycles, 150 opens at three gaps, latency 1, 2 and 16 ms |
| 2 known source | partly | there was no known CAN source; the car served as one: all three buses received, filters and masks confirmed, ID order settled, loopback on the bench |
| 3 target module | no | no transmit onto a bus was done (`AllowTransmit=0` throughout except the bench loopback) |
| 4 car | reads only | passive reception on HS-CAN, MS-CAN, single-wire CAN; nothing was sent to the vehicle |
| 5 K-line | no | not started |

Findings that change how the driver is used: a **receive-rate limit of about 300 frames per second on HS-CAN** (the cable damages its output, then locks up until it is power cycled), the **`83` slot layout** (two masks, six filters), the **initial HS-CAN filter** that results from it, and the **first command after a power-up** being lost (the open now asks once more). They are summarised in Results below and in [opcom-protocol.md](opcom-protocol.md).

## Results

Conditions: one OP-COM USB V2 cable (serial withheld, firmware 1.99, identity `OI123456-1234`), Windows 10, the x64 driver package, `Transport=d2xx`. `AllowTransmit=0` in every run except the bench loopback, and nothing was sent to a vehicle. **Bench** is the cable on the PC only; **vehicle** is the cable on a running vehicle's OBD connector, reads only. The raw vehicle captures are kept locally and are not committed.

### Adapter, framing and open (bench)

- **Framing:** the length bytes are in the checksum (C9). The cable needs one byte per write: a burst gets `7F 7F 00`. Gaps from 2000 us to separate writes with no pause all worked; the floor (between about 20 and 106 us) was not measured, and 500 us is a margin choice.
- **Queries (probe):** `3E` gives `7E 3F 00` (meaning unknown), `AA` gives `EA 01 99`, `AB` gives the identity string. 949 of 950 queries answered (`3E` 250 of 250, `AA` 50 of 50, `AB` 649 of 650) at 500, 0 and 2000 us; the one `AB` miss has no known cause.
- **Driver:** `PassThruOpen` runs the nine init commands and every reply is the documented one (`0x40 + command`, with `AB` and `AA` the exceptions). 150 opens at `ByteGapUs` 500, 0 and 2000 all passed. `PassThruConnect` on HS-CAN sends `20 22`, `20 23`, `8E 01`, `81 02` and gets `60 22 00`, `60 23 00`, `CE 01 00`, `C1 02 00`. 50 open, connect, disconnect, close cycles: 650 commands, 650 documented replies, nothing stray. An open takes about 60 to 70 ms.
- **After a power-up:** the cable sends one unsolicited byte, and the first command can be lost. Every first open after a replug failed (four of four) before the driver asked again; with the retry it succeeded once on a real replug (the second `AB` went out 0.8 s after the first and was answered in 6 ms).
- **Mode requests:** `82 02` gives `C2 02 00`, `82 01` gives `C2 01 00` (C7 settled), `82 03` gives `C2 03 00`.

### WinUSB transport (bench)

- **Binding:** the cable (`USB\VID_0403&PID_4F50\FTBJYCVL`) was bound to WinUSB with the test package in [`packaging/winusb`](https://github.com/matt2005/j2534_opcom/tree/main/packaging/winusb),
  installed from an elevated PowerShell. `DEVPKEY_Device_Service` read `WinUSB`, status `OK`. The cable is still bound to
  WinUSB: the D2XX baseline on the cable needs `uninstall-test.ps1` first, and that has not been run.
- **Open, version, close (driver DLL, `WINUSB=1`, `Transport=winusb`):** `PassThruOpen` runs the init sequence; no CAN channel
  is connected in these runs, and `AllowTransmit=0`. Before the close change, `opcom64.dll` (05.00) passed 30 of 30 and
  `odc40464.dll` (04.04) passed 10 of 10, all with `PassThruReadVersion` reading `OP-COM 1.99`. An earlier build failed
  3 of 20 with `PassThruReadVersion` status 8 after a good open. The cause was `FtdiCable::alive()` reading the IN pipe
  from the API thread, a second reader sharing the session's OVERLAPPED; `alive()` makes no transfer now.
- **Connect and disconnect (HS-CAN, 500000, pins 6 and 14):** passed on the DLL before the close change, every call status 0.
  The `82 02` reply that the disconnect sends was not checked: the driver log that would show it was not written.
- **LED:** after the open-only runs the LED stayed on and the next open went unanswered (`no reply from adapter`) until
  a physical replug. The LED went off after the same runs on `gm_logger` and on the D2XX driver. `FtdiCable::close()`
  now clears DTR and RTS and purges both buffers. After that change, three back-to-back opens passed (status 0,
  `OP-COM 1.99`), the LED came on during the runs and was off afterwards. The DTR and RTS link is the working explanation,
  not a confirmed one.
- **Evidence:** bench, one cable, one PC, Windows 10 x64. Not run: a vehicle over WinUSB, transmit, and the installer on a
  clean machine.

### FTDI latency timer (bench, D4)

| Timer | Median command round trip | `PassThruOpen` median | `PassThruConnect` median |
| --- | --- | --- | --- |
| 1 ms | 6 ms | 60 ms | 25 ms |
| 2 ms (driver default) | 6 ms | 67 ms | 26 ms |
| 16 ms (FTDI default) | 16 ms | 194 ms | 64 ms |

Five runs at 1 ms, six at 2 ms and two at 16 ms were repeatable. A slow tail (a few commands over 20 ms) came and went at 1 and 2 ms; twelve interleaved runs (six each, random order, CPU load sampled) showed 1 of 3900 commands over 20 ms at each, so it is not tied to the setting.

### Filters and loopback

- **Layout:** the eight `83` slots are the PIC's two receive masks (slots 1 and 2) and six filters (slots 3 to 8). Found by running FW 1.70 in the MPLAB X simulator and reading the CAN registers back; the model then predicted exactly the IDs that reached the host in the 20 s and 1.8 s vehicle runs, and no run showed an ID it rejects. A mask of 0 compares nothing, which is why zeros in unused slots let IDs through. Table and details: [opcom-protocol.md](opcom-protocol.md), Filters.
- **Loopback (bench, no bus, `82 03`):** 2840 frames of 2 and 8 bytes sent, all acknowledged `D0`; exactly the in-filter IDs came back, 1065 of 1065, with correct data, and none of 1775 others (including `124`, one bit from the filter `123`). A frame sent as `90 <id LE>` returns as `91 <id BE>`, so both ID byte orders are confirmed. 6000 frames at the fastest host pace (229 per second received, 26 s) did not lock the adapter; one frame was refused as a bad frame at gap 0 (none in the 2840 at 500 us). The first transmit on this cable.
- **Exact filter on the vehicle:** `HwFilterIds=300,301,440,510,530,531` (both masks `7FF`) passed exactly those six IDs, 25 frames per second, in two 60 s runs, adapter stable.

### Reception on the vehicle (reads only)

- **HS-CAN:** with no `82 02`, `83` and `82 01` sequence, 0 frames in 170 s (and a filter of IDs the car does not send gave none either). Receiving needs the sequence. The first frame ever received was ID `120`.
- **MS-CAN** (pins 3 and 11, 95200 baud) and **single-wire CAN** (pin 1, 33333 baud), verified for receive: both accepted (`60 22 00`, `60 24 00`, `CE 01 00`, `C1 08 00`; `60 21 00`, `C4 03 00`, `C1 08 00`) and each delivered steady-period traffic, about 63 and 65 frames per second, 30 and 31 IDs, in four 30 s runs with the adapter staying up. C2 (bit rate) is open: receive is verified, and the rate is not proven.
- **IDs:** the raw `91` payloads (`BusFrames=1`, about 3700 frames) are always `91 00 00 <id hi> <id lo> <dlc> <data>`: 11-bit, big endian, DLC 1 to 8 (C1 settled). No 29-bit ID was seen.

### Receive-rate limit (vehicle, HS-CAN)

| Frames per second reaching the host | Result |
| --- | --- |
| 25 to 65 (exact filter, MS-CAN, single-wire CAN); 229 (bench loopback) | clean in every run |
| 300 (`110,120,140`) | clean for 20 s, the highest rate with no damage seen |
| 325 | one run clean for 20 s, one locked up after 7.9 s |
| 400 (`110,120,140,180`) | stayed up 30 s, but 3 `7F 7F xx` reports, 6 resyncs, 1 bad checksum, about 0.04% of frames lost |
| 500 and up | locked up after 12.4 s (500), 1.8 s (546) and 65 ms (570) |

A lock-up means no byte at all for any command, `AA` included, until the cable is unplugged from USB and the vehicle; Windows still lists it. The rate dependence is established; the cause is not. The pattern (damaged reports before a stall) fits the firmware's 64-byte transmit ring being overrun, but a static burst-size estimate predicted a lock-up within a second at 500 per second and the run lasted 12.4 s, so the mechanism is not shown. Loopback cannot make a real burst (a frame needs a 17-byte host write of at least 2 ms), so it did not reproduce the lock-up. Documented as a hardware limit in [opcom-protocol.md](opcom-protocol.md) and the README.

### What the driver now does about it (verified on the cable)

- **Initial filter:** an HS-CAN connect with `HwFilterIds` empty programs `7E8` to `7ED` (masks `7FF`); `HwFilterIds=all` writes 0 everywhere. On the cable the whole sequence was answered and no frame arrived in 20 s (nothing sends those IDs unprompted). Connect takes about 208 ms with it (about 26 ms without), the cost of ten more paced frames.
- **Rate warning:** a trace line once per second above 250 bus frames per second; the session summary ends with the peak.
- **Lock-up watchdog:** frames at 50 per second or more that stop for 2 s make the engine send `AA`. On a real lock-up (five 100 Hz IDs, locked up 1.4 s in) it reported 2.54 s after the last frame: `PassThruReadMsgs` returned 8, `PassThruGetLastError` said `adapter locked up: unplug it from USB and the car, replug, reopen`, and `PassThruClose` returned in 24 ms. On a quiet bus (one 100 Hz ID, ignition off for 30 s, then off again with the key out) the adapter answered the check each time, the trace said quiet, there was no error, and frames resumed when the ignition came back. Recovery is physical: unplug the cable from USB and from the vehicle, plug both back in, reopen.
- **First command after a power-up:** asked once more after 300 ms (see above).

### Open or not done

- Any transmit onto a bus: only the bench loopback transmitted. The order of the acknowledgement and an ECU reply on a real bus is unobserved. The numbered-frame transmit test in Stage 2 is written for this and tested against fakes and mock peers only; it has not been run on the cable.
- Bit timing on a scope; MS-CAN and single-wire CAN at their own limits (they ran at about 65 per second).
- The cause of the lock-up; other cables and firmware versions; a soak longer than 150 s; the 32-bit DLL against the cable.
- `3E` / `7E 3F 00` (meaning unknown), the single `AB` miss, and the one `7F 7F xx` report in the ignition run (cause unknown).
- The adapter's mode cannot be read back, so the init sequence and bus setup are sent every time.
- The LED (deferred): what it signals, which cable line drives it, and whether the `82 02` sent on disconnect is answered.
  The close change is the working fix for the LED staying on; it is one cable on one PC. See
  [opcom-protocol.md](opcom-protocol.md), Close, the LED, and what is not known.


## Before you start

- Record the board (version, PIC marking, photo of both sides), the firmware version the driver reports, and the FTDI
  product ID.
- `AllowTransmit=0` for stages 1 and 2 unless a step says otherwise.
- Enable logging (`[logging] Enabled=1`). The frames log (`opcom-<api>-<pid>.frames.log`) shows every command as `dir=TX` (the whole frame, with length and checksum) and every reply, rejection and unmatched frame as `dir=RX` (the payload only). Received bus frames (`0x91`) are not logged. Earlier runs logged TX only.
- Set the FTDI latency timer to 1 ms, then measure at 1 ms and 16 ms (stage 1).


## Stage 0: read-only probe (no driver)

Before the driver opens the cable (its init sequence sets adapter modes), run `opcom-probe` (`make probe`, README): it sends only
`AA` and `AB`, one byte per write. A good run prints the firmware version and identity. Run it with `--command 3E` to compare with the
original software.


## Stage 1: USB only, no car

| Check | How | Settles |
| --- | --- | --- |
| Port and rate | Open the port at 500000 baud, run `PassThruOpen` | the rate and the stock FTDI driver on Windows and Linux (Linux not yet run on hardware) |
| Init replies | The trace should show every reply of the init sequence with the first byte `40 + command` | C8, version |
| Framing | Answered for `length` on the bench (see opcom-protocol.md); the `payload` form has no hardware support | **C9** (settled) |
| Round trip time | Time `PassThruOpen` init commands at latency timer 1 ms and 16 ms | D4 |
| Version | `PassThruReadVersion` must show the firmware the label says | the version floor |
| Registration | After `install-x64.cmd` (or `install.cmd`), `reg query` the `OpCom - OpCom` key under `PassThruSupport.04.04` and under `PassThruSupport.05.00`, in the 64-bit view for the x64 package. Both keys must have `CAN` and `ISO15765` = 1 and the other flags = 0 | the protocol flags an application reads (no adapter needed) |
| Connect with `CAN_ID_BOTH` | `PassThruConnect` on HS-CAN with flags `0x800` must succeed; flags `0x100` or other bits must fail with `ERR_FLAG_NOT_SUPPORTED` | the connect that Caruspex makes (adapter setup only, nothing transmitted on the bus) |

If the adapter answers neither framing, stop. Do not guess other byte layouts.

Results: see the Results section above (adapter and framing, latency timer).


## Stage 2: bench with a known CAN source, no car

| Check | How | Settles |
| --- | --- | --- |
| Receive ID byte order | Feed a known frame (for example `7DF` from another tool) and read it back | **C1** |
| `82 01` reply | Connect with `HwFilterIds` set and watch the trace for a reply to `82 01` | **C7** |
| Bit timing per bus | Scope each `0x81` record on a known bus, then check the bit rate against a module on that bus | C2, C3, B5 |
| Overflow | Feed HS-CAN traffic at its real rate with and without `HwFilterIds` | the adapter buffer limit. **Measured: about 300 frames per second, then damage and a wedge; see the hardware limit in opcom-protocol.md. Do not run this check unfiltered on a busy bus.** |

If received frames read as ID 0 (the trace says "received a frame with ID 0"), set `RxIdByteOrder=le` and repeat.

**Transmit onto a bus (not yet run).** A numbered-frame transmit test is how the `90` frame is first sent to a real two-node bench bus: numbered frames at a low rate (start at 10 a second for a few seconds), with a second adapter as the other node and a receiver counting them. It settles whether the adapter's `D0` acknowledgement, the bus acknowledgement and the receiver's count agree. It needs `AllowTransmit=1` in the configuration it is pointed at (`OPCOM_DRIVER_CONFIG`) and an explicit bench confirmation; never on a vehicle. It is also the source for cross-checking another adapter's receive path, up to about 100 frames a second.

Results: see the Results section above (filters, reception on the vehicle, the receive-rate limit).

## Stage 3: bench with a target module on a harness (not a car)

Set `AllowTransmit=1` for this stage only.

| Check | How | Settles |
| --- | --- | --- |
| Transmit and acknowledge | Queue one frame, scope the bus, check the adapter reply `D0` | `90` and `D0` |
| ISO 15765 single frame | A request the module answers with one frame | the engine against a real node |
| ISO 15765 multi-frame | A response longer than 7 bytes; check the flow control the driver sends | flow control timing over the link |
| STmin and block size | A module that sets them; compare frame spacing on the scope with the request | host timing limits |
| Periodic messages | A tester-present interval on the scope | jitter |

Record the measured jitter and the shortest STmin that held. Do not claim ISO 15765 compliance from the peer tests.


## Stage 4: car, last

Read-only first (OBD-II mode `01` and `09` on HS-CAN). Anything that writes, clears, resets or flashes is outside the
first release and needs its own authorisation.


## Stage 5: K-line and the other unimplemented protocols

These do not block the releases. They decide whether a K-line design is worth writing. Each step that drives an adapter
pin or the car connector needs explicit authorisation. The item ids are the ones in
[opcom-protocol.md](opcom-protocol.md).
| Step | Needs | What | Settles |
| --- | --- | --- | --- |
| 5a. Desk | nothing | Decode CONFIG1H (not yet done). The TRISA state of the `0x17`, `0x03` and `0x44` handlers is traced: RA0 is an output and RA4 an input for the whole run (static listing, 1.59 and 1.70). Finish the KW82 and KW9141 port callbacks (the KW9141 accept rule is decoded in part; the byte sent back is open). Find the fast-init waveform routine. Run the three-byte init frames in the simulator. | A6, A8, A9, A10, K4 to K8, W1, W2 |
| 5b. Board, unpowered | no power, no cable, multimeter | Read the PIC marking and package. Check continuity from the PIC pins 19 (RA0) and 23 (RA4) to the L9637D and the connector, and the relay drivers on PORTD. | B1 to B5 |
| 5c. Adapter on USB, no vehicle, no module | authorisation (drives a pin); scope on the pin | Send one `02 00 17`, one `03 00 44 05` and one `81` fast-init frame, with a known address (for example `0x33`). Scope the candidate pin and time the bit period. | K1, K14, A6, A8, K15 |
| 5d. Bench ECU or emulator, not a car | authorisation; module isolated from any vehicle | Run each init and record the reply bytes, including the key-byte answer. Then one read-only request, if the module accepts a session. | K5, A9, K14, K15 |
| 5e. Vendor app, COM mode | authorisation; a serial capture; the app only, not the adapter firmware | Set the app's COM selector in its settings file, run an init, and capture the bytes on the PC port. | K13, K3, W3 |

Gate: a K-line design is written only if 5c shows the waveform on a pin and 5d or 5e shows a way to send bytes after the
init. If 5d shows only the fixed init frames, K-line stays out of the J2534 driver and the driver keeps refusing
`ISO9141` and `ISO14230`.

For 5c to 5e, use a bench module or an emulator, never a car ECU. Send no write, security access, routine, download,
reset or clear service. Record which steps ran, and the evidence each result comes from (simulated, board, adapter on
the bench, or vehicle).


## Releases

Releases are marked prerelease until stages 1 to 3 are recorded. The release notes must say what was and was not tested.
