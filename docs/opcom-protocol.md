# OP-COM adapter protocol

What this driver relies on, and how well each item is known. Most of it comes from research done in a previous private project (its protocol notes, open-items and protocol-gaps lists,
the research logger, and the FW 1.70 model, harness and simulator). A third-party script is cited where
it agrees with or conflicts with that research; see [Sources](#sources).
**No item here has been checked on a real adapter.** Evidence labels:

| Label | Meaning |
| --- | --- |
| model/sim | Reply seen in the Python model (105/105 vectors) and the MPLAB X simulator of FW 1.70 (104/104 vectors). Simulated, not hardware. |
| decompile | Read from the decompiled OP-COM 1.59 PC application. |
| inferred | Follows from code or the PIC18 datasheet, never seen on a wire. |
| unverified | Stated in a source but contradicted or untested. |
| needs hardware | Only a bench test settles it. Item ids (C1, C7 ...) are the research's open-item numbers. |
| script | Read from the third-party Python script in [Sources](#sources). Not run against a cable, so it agrees with the research but does not test it. |

## Hardware

- PIC18F458 with its integral CAN module behind a USB serial bridge. The stock case is an FT232R (`0403:6001`), but the
  OP-COM USB V2 seen during bring-up reports `0403:4F50`, which the stock FTDI driver does not bind. The bridge chip is
  not confirmed. Serial 500000 baud, 8N1 (model/sim says the
  firmware UART gives 500 kbaud only at 40 MHz; the clock is unchecked, item A6/A14). The PC application also probes
  115200 baud for an older USB board (decompile).
- Buses (vendor table and community clone schematic; **traffic seen on all three on a running vehicle**, see Bus setup): HS-CAN OBD pins 6/14, MS-CAN 3/11,
  SW/LS-CAN 1 (AU5790), K-line 7/15 through relays K2 to K8. The `0x81` records write no port in the traced firmware path. The relays are set by the `0x20` selects and the `0x82` and `0x84` handlers (static trace, `opcom_firmware/fw170_analysis/CONTROL_COMMANDS_TRACE.md` in the Zafirab_canbus repo). Which relay each bus uses is open (B5).
- Not available through the protocol as far as the sources show: SW-CAN 83.33 kbit/s, high-voltage wake-up (C5, C6),
  programming voltage, any 29-bit ID handling.
- FTDI latency timer: default 16 ms. The research recommends 1 to 2 ms. Bench (50 open/connect cycles each): the median command round trip was 6 ms at 2 ms and at 1 ms, and 16 ms at 16 ms (D4, docs/bring-up.md).

## Framing

```
[length u16 LE][payload ...][checksum u8]
checksum = (length low + length high + sum of payload bytes) & 0xFF
```

Example, command `74`: `01 00 74 75`. Reply `03 00 B4 75 00 2C`.

- model/sim: the firmware checks the length bytes and includes them in the checksum.
- script (Misek, [Sources](#sources)): the same formula, with the length bytes included.
- **C9, hardware (bench, OP-COM USB V2, firmware 1.99):** the length-inclusive form is right. The original
  OP-COM software sends `01 00 3E 3F` and the cable answers `03 00 7E 3F 00 C0`, both checksums covering the length bytes
  (shim capture, [`tools/capture`](https://github.com/matt2005/j2534_opcom/tree/main/tools/capture)). An earlier decompile reading (`00 00` length, payload-only checksum) was wrong: the application's builders write the payload length, and the checksum covers the length bytes (corrected in the research, 2027-01-02). This cable speaks the length-inclusive form;
  `ChecksumMode=payload` stays as a setting but has no hardware support.
- **One byte per write (hardware, same cable):** the cable rejects a frame whose bytes arrive back to back. A frame sent as one
  write, or any burst, is answered `7F 7F 00` (or `7F 7F 7F` for payload-only framing), whatever the command. The original software
  writes one byte at a time, 2 to 3 ms apart. Sent one byte per `FT_Write`, `3E`, `AA` and `AB` are answered correctly at gaps of
  2000, 1000, 500, 250, 100 and 0 us (the writes are then 106 to 203 us apart), 3 of 3 runs each; the burst failed 3 of 3. The driver
  writes one byte per write with `ByteGapUs` (default 500) between bytes. The floor lies between about 20 us (back to back at
  500000 baud) and about 106 us. Larger samples (bench, PC only, probe, read-only queries): 250 of 250 `3E`
  (50 separate runs each at 500 and 0 us, and 150 inside single open sessions at 500 and 0 us), 50 of 50 `AA`, and 649 of 650
  `AB` (500 us: 349 of 350; 0 and 2000 us: 150 of 150 each), 0 bad checksums and 0 resyncs. The one miss was `AB` query 25 of
  50 in a session at 500 us with a 1000 ms wait; the probe did not yet record what had arrived, and it did not recur in 300 more
  `AB` queries at 500 us, so its cause is unknown (a lost reply, or one delayed past the wait). One cable, one firmware (1.99), no
  vehicle, USB D2XX only; the floor is still not measured.
- **The adapter's bad-frame report is `7F 7F xx`** (hardware): `7F 7F 00` with length framing (also `7F 7F 7F` with
  payload-only framing; the simulator does the same). It answers a frame it received damaged: every burst-written frame, and one of 6000 frames written
  at gap 0. It also came unprompted under receive load (3 in a 400 frames per second run, 1 right after `82 01` in two runs, 1 in an ignition
  off/on run), so it is not only a reply. The driver counts `7F 7F xx` with any third byte as the report, traces it, and does not retry:
  a repeated `90` would be a second frame on the bus. No restart marker has been seen (earlier notes, and the third-party script, read
  `7F 7F 7F` as a restart flag; that is not what the cable does).
- The driver drops a byte and rescans when a length is zero or above 32 or a checksum fails, because the stream has
  no start marker.

## Reply rule

The standard reply to command `C` is the payload `[0x40 + C][b3][0x00]`, where `b3` is byte 3 of the command frame:
the first argument byte, or, for a one-byte command, the frame checksum (model/sim).

| Command | Reply payload | Evidence |
| --- | --- | --- |
| `74` | `B4 75 00` | model/sim; **hardware** (bench, fw 1.99): `B4 75 00` |
| `73 01 00 F6` | `B3 01 00` | model/sim (rule); **hardware** (bench): `B3 01 00`, and `73 02 30 EC` gave `B3 02 00`, `73 03` gave `B3 03 00` |
| `AC 01` | `EC 01 00` | model/sim (rule); **hardware** (bench): `EC 01 00` |
| `8E 02` | `CE 02 00` | model/sim (rule); **hardware** (bench): `CE 02 00`; `8E 01` gave `CE 01 00` |
| `84 02` | `C4 02 00` | model/sim (rule); **hardware** (bench): `C4 02 00` |
| `AB` | `EB` + id string (`OI123456-1234` seen, 14 bytes) | model/sim; **hardware** (bench, fw 1.99): the same string; the firmware's source of the string is not traced |
| `AA` | `EA <major> <minor BCD>`, FW 1.70 is `EA 01 70` | model/sim; **hardware** (bench): fw 1.99 answered `EA 01 99` |
| `3E` | `7E 3F 00` | **hardware only** (sent first by the original OP-COM software); not used by the driver. Firmware (static): the reply is queued and no state changes; the `3F` byte is the frame checksum (byte 3), and the reply copies it |
| `20 <pin>`, pin 03 07 08 12 | `60 <pin> 00` | model/sim, car-side effect unknown; **hardware** (bench): `20 22` gave `60 22 00` and `20 23` gave `60 23 00` (the HS-CAN setup pins, not in the list above), `20 22` has no effect on the adapter (reply only), and `20 23` clears its bus-select byte (firmware) |
| `81 <v>`, v 00 to 0A | `C1 <v> 00` | model/sim; **hardware** (bench): `81 02` gave `C1 02 00`; effect on the bus not observed. Firmware (static): cases 00 to 08 call the config-mode routine (CAN module to configuration mode, undone by `82 01`), and case 08 echoes the parameter bytes; no bit-timing write is traced |
| other `81` (including fast-init frames) | `7F 81 12` | model/sim |
| `82 02` | `C2 02 00` | model/sim; **hardware** (cable on a vehicle, bus silent): `C2 02 00` |
| `82 01` | `C2 01 00` | **hardware** (cable on a vehicle with a silent bus): answered, not silent, so item C7 is settled for `82 01`. The public simulator answers it too (its default). |
| `82 03` | `C2 03 00` | **hardware** (bench, no bus, fw 1.99): loopback mode, answered, the adapter kept answering. The public simulator answers it too (its default). |
| `83 <slot> <id u32 LE> <cs>` | `C3 <slot> 00` | **hardware**: slots 1 to 8 written for `7DF 7E0 7E1 7E2 7E8 7E9 7EA 7EB`, each answered `C3 <slot> 00`; what the slots filter is not observed (no frame arrived) |
| any command without a handler | `7F <cmd> 12` (unsupported) | model/sim |
| `90 ...` | `D0 <b3> 00` after the frame is sent | **hardware** (bench, loopback mode, no bus): 2840 frames, each acknowledged with a `D0` reply. Not tested on a bus. |

The driver checks the first reply byte of every command, reports `7F <cmd> 12` as a rejection, and treats silence as
an error except for `82 03`, which it accepts without a reply and records in the trace. (`82 01` is answered `C2 01 00` on hardware; the driver still accepts it with no reply.)

## Initialisation (run on every open, never assumed)

```
AB
AA
AC 01
74
73 01 00 F6
73 02 30 EC
73 03
8E 02
84 02
```

After a power-up (a replug) the cable sends one unsolicited byte and the first command can be lost: every first open after a replug failed (four of four) until the driver was changed to wait 300 ms and ask the first command (`AB`, which only reads) once more; it then succeeded on a real replug, the second `AB` answered 6 ms after it was sent, 0.8 s after the first.

There is no state query. The adapter's mode cannot be read back, so the driver runs this sequence on every
`PassThruOpen` and re-sends the full bus setup on every `PassThruConnect`. The `AA` reply gives the firmware version
(`EA 01 70`). The driver refuses a version below the configured floor. The third-party script (Misek) sends the same
nine commands in the same order.

### Close, the LED, and what is not known (bench, 2026-12-29)

**Status: deferred.** The LED work is not being pursued now. The DTR/RTS explanation below is a hypothesis, and the firmware
side has not been traced to a pin. Reopen with the bench test in the gap plan (T9).

Bench, one OP-COM USB V2 cable, firmware 1.99, one Windows 10 x64 PC, the WinUSB driver unless a row says otherwise:

- With the cable replugged and nothing running, the LED is off.
- It comes on while a session has the cable open. Before the close change below, it stayed on after the session ended.
  The next open then got no reply to its first command (`no reply from adapter`) until the cable was unplugged from USB
  and replugged. This followed an open-only run and a connect-and-disconnect run.
- The same nine init commands sent by `gm_logger` (`INIT_SEQUENCE`), and the D2XX driver, leave the LED off after the
  session.
- The WinUSB close did not release the cable's DTR and RTS lines, which the open asserts. `FtdiCable::close()` now clears
  DTR and RTS and purges both buffers, once. After that change, three back-to-back open, version and close runs all
  returned status 0, and the LED was off after them.
- The decompiled application clears RTS and then DTR before `FT_Close` on its KW9141, firmware-update, VW CAN, comm debug and pin-select shutdown paths. It does not on its KW81, KW82, KWP2000, CAN and module paths. So the release this close fix makes is the one the application makes on some of its paths, and the others may leave the lines asserted. Which of them leave the LED on has not been tested. The D2XX close calls `FT_Close` only, with no line clear or purge, and the LED stayed off on the D2XX driver after each session; whether the FTDI driver releases the lines on that path is not known.
- The working explanation is that the lines or the close path, not the init, leave the adapter active. It is not
  confirmed: the protocol does not say what drives the LED, and the mode cannot be read back.
- A disconnect sends `82 02` through `Engine::stopReceiving`, and so does a close while a CAN channel is still connected.
  The reply is not checked, and the driver log that would show it was not written, so whether the module leaves receive mode is not known.

Not known: what the LED signals (an open session, the CAN module, or power), which line drives it, and whether `82 02` is
answered on disconnect.

## Bus setup

| Bus | Commands | Evidence |
| --- | --- | --- |
| HS-CAN, 500 kbit/s | `20 22`, `20 23`, `8E 01`, `81 02` | logger `BUS_INIT` (from the research's driver), the payload length of `81 02` is the application builder's (decode, 2027-01-02), and the record's meaning is open (C3); the third-party script (Misek) uses the same bytes |
| MS-CAN, about 95 kbit/s | `20 22`, `20 24`, `8E 01`, `81 08 02 35 01 01 01` (the 92.5 kbit/s label) or `81 06` (95.6 kbit/s) | **verified for receive. Hardware (vehicle): the setup was accepted and about 63 frames per second of steady-period traffic arrived (C2 supported, not proven)**. The third-party script (Misek) uses the same bytes. |
| SW/LS-CAN, 33.33 kbit/s | `20 21`, `84 03`, `81 08 04 3C 03 03 03` | logger `BUS_INIT`; the third-party script (Misek) uses the same bytes; **verified for receive. Hardware (vehicle): accepted, about 65 frames per second of steady-period traffic arrived** |
| 250 kbit/s | `81 08 01 14 01 01 01` | decompile, bus not identified |

HS-CAN, MS-CAN and single-wire CAN need no setting. The pins pick the bus: 6 and 14 for HS-CAN at 500000, 3 and 11 for MS-CAN at 95200, 1 for single-wire CAN at 33333. Each connect runs the bus's setup commands. HS-CAN is followed by the filter sequence (`82 02`, two masks, six filters, `82 01`): the initial filter `7E8` to `7ED` unless `HwFilterIds` lists others or says `all` (see Filters). MS-CAN and single-wire CAN have no filter sequence, so they end with `82 01` themselves. A disconnect sends `82 02` (configuration mode, to stop receiving), and without that last command a bus set up after it would receive nothing.
The two lower rates are the research's figures. Receive is verified for both (the table above); their bit timing is not (item C2).
CH-CAN, the fourth bus button, is the one bus still unverified. Its pins are not established: pin 12 is a K-line select in the application (`20 12`), so the driver refuses the button. Its setup is not known.

### The pattern in the three setups

Every setup runs in three steps, in this order: **select, mode, record**.

| Step | HS-CAN | MS-CAN | LS-CAN |
| --- | --- | --- | --- |
| 1. Channel select, `20 <ch>` | `20 22`, then `20 23` | `20 22`, then `20 24` | `20 21` |
| 2. Mode | `8E 01` | `8E 01` | `84 03` |
| 3. Record, `81 ...` | `81 02` (short form) | `81 08 02 35 01 01 01` | `81 08 04 3C 03 03 03` |

- HS and MS share `20 22` and differ in the second select (`23` against `24`). LS is a single select, `21`.
- HS and MS use `8E 01`. LS uses `84 03` and no `8E`. The init sequence has already sent `8E 02` and `84 02`, so each
  bus setup changes one of those two values.
- HS uses a short timing record. MS and LS use `81 08` followed by five bytes. A 250 kbit/s record, `81 08 01 14 01 01 01`,
  has the same shape and is not tied to a bus. The five bytes look like bit-timing parameters (the first is 01, 02, 04 for
  250, 92.5 and 33.3 kbit/s) but they are not decoded: that needs the crystal frequency, which is unchecked (A6). The firmware
  trace (static) links the record to config mode and to nothing else on the traced path, so the label "bit timing" is the
  host software's, not the firmware's (`opcom_firmware/fw170_analysis/CONTROL_COMMANDS_TRACE.md`, section 3).
- What the firmware does with the selects (FW 1.70 model and simulator from the research): `20 21` sets the mode byte at
  `0xAB` to 4, `20 23` clears it to 0, `20 24` sets it to 1, and `20 22` leaves it alone. So the second select of HS and MS is the
  one that counts, and `20 22` is a no-op on that byte. The byte is not visible in any reply, and what it switches (the CAN
  transceiver relays K6, K7 and K8 of the community schematic?) is not established (B5). Static trace of FW 1.70: on the first
  phase path (AA = 0), the `82` handler reads AB and writes PORTB and PORTD by value. AB 0 sets RB0 and clears RB1, RB4, RB5 and RD7.
  AB 1 is the same with RD7 set. AB 4 sets RB1, RB4 and RB5 and clears RB0 and RD7. Which relay those bits drive is not confirmed. The init sends `AC 01`, which sets AA to 1, so the driver's adapter runs the phase-1 path. The patterns for that path are in the table below.
- Against that, the decompiled PC application sends `20 <pin>` with pins 03, 07, 08 and 12, which are K-line pins, and nothing
  in the sources shows it sending 21 to 24. Its gating: `20 03` is sent only when no CAN radio button is checked and the pin 03 button is; `20 07` and `20 08` follow their own buttons (decompile, checked in the research). The channel numbers come from the research's original driver, so whether `20 21` to
  `20 24` pick a CAN bus is supported by the vehicle runs (all three setups were accepted and each bus then delivered its own traffic), but which relay or transceiver they switch is not established. The same applies to which `81` record sets which rate (C2).

Static trace of the port writes (FW 1.70, `CONTROL_COMMANDS_TRACE.md`, section 2). With the driver's `AC 01` the phase is 1. `82 01` writes these bits from the AB byte, before its mode change to normal:

| AB (set by the select) | RB0 | RB1 | RB4 | RB5 | PORTC.3 | PORTD.0 | PORTE.0 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 0 (HS, `20 23`) | 1 | 0 | 0 | 0 | 1 | 1 | 1 |
| 1 (MS, `20 24`) | 0 | 1 | 0 | 0 | 0 | 1 | 1 |
| 2 | 1 | 1 | 0 | 0 | 0 | 0 | 0 |
| 4 (LS, `20 21`) | 1 | 1 | 1 | 1 | 1 | 0 | 1 |

`82 02` (configuration, used for the hardware filters) does not use AB. In phase 1 it sets RB0, RB1 and PORTE.0 and clears RB4, RB5, PORTC.3 and PORTD.0. Which relay or transceiver each bit drives is still not confirmed (B5).


## Filters and mode requests

- `82 02` requests CAN configuration mode. The firmware's switch maps `01` normal, `02` configuration, `03` loopback, `04` listen-only and `05` configuration to the CAN mode bits (traced). Not a filter command.
- `83 <slot 1..8> <id u32 LE>` writes one of the CAN module's eight receive-filter registers, in configuration mode. **The slots
  are not eight IDs.** Run in the MPLAB X simulator (FW 1.70, `83 <slot> <distinct ID>`, registers read back at `0xF00` to `0xF2F`),
  the firmware writes the ID in the PIC's SIDH and SIDL format (`SIDH = ID >> 3`, `SIDL = (ID and 7) << 5`) to these registers:

  | slot | registers | what it is (PIC18F458 CAN module) |
  | --- | --- | --- |
  | 1 | `0xF18` | mask RXM0, for filters RXF0 and RXF1 (receive buffer 0) |
  | 2 | `0xF1C` | mask RXM1, for filters RXF2 to RXF5 (receive buffer 1) |
  | 3 | `0xF00` | filter RXF0 |
  | 4 | `0xF04` | filter RXF1 |
  | 5 | `0xF08` | filter RXF2 |
  | 6 | `0xF0C` | filter RXF3 |
  | 7 | `0xF10` | filter RXF4 |
  | 8 | `0xF14` | filter RXF5 |

  The register names are the PIC18F458 map from memory; the datasheet is not in the repo. The firmware's transmit loader sets bit 3 of `0xF60` (the transmit request), and its receive path tests and clears bit 7 of `0xF60`. Which buffer `0xF60` belongs to is not settled. A frame passes a buffer when
  `(ID xor filter) and mask` is 0 for one of its filters, so a mask of 0 compares nothing and passes every ID. The driver therefore writes `7FF` to
  slots 1 and 2 and the IDs to slots 3 to 8, repeating the first ID in unused filters (a 0 there would pass ID 000 only, harmless but untidy).
  **Hardware check (firmware 1.99):** with the slot values the earlier vehicle runs used, this model predicts exactly the IDs that reached
  the host in the 20 s and 1.8 s runs, and no run showed an ID it rejects; the bench loopback and the exact-filter run on the vehicle then passed exactly
  the listed IDs (details in the Results of [bring-up.md](bring-up.md)). That also explains why zeros in unused slots, which are masks in slots 1 and 2,
  let so many IDs through. The registers are what FW 1.70 writes in the simulator; the cable's firmware is 1.99, and the module's legacy mode and its
  receive-buffer mode bits were not read, so the same layout on the cable is an inference these runs support.
- `82 01` returns to normal mode. The sequence is `82 02`, eight `83`, `82 01` (the third-party script, Misek, sends the same). Hardware replies: `C2 02 00`,
  `C3 <slot> 00`, `C2 01 00`; `82 03` (loopback) answers `C2 03 00`.
- **Receiving needs the sequence (vehicle):** with no `82 02`, `83`, `82 01` sequence, HS-CAN, MS-CAN and single-wire CAN each delivered 0 frames
  in a long read; after it, frames flowed. The adapter's power-on mask and filter values are unknown, which is why the driver always sends a filter on HS-CAN (below).
- **Hardware evidence for the layout, loopback and filters** is in the Results of [bring-up.md](bring-up.md): loopback (`82 03`, 2840 frames, exactly the in-filter IDs back,
  both ID byte orders confirmed), the exact filter on the vehicle (six IDs, 25 frames per second, stable), and the 20 s and 1.8 s runs the model predicted exactly.
  Raw `91` payloads are always `91 00 00 <id hi> <id lo> <dlc> <data>` (11-bit, big endian) on all three buses.
- **Receive rate:** the adapter damages its output above about 300 frames per second and locks up from about 500; see Hardware limit below.
- **Initial filter (driver):** a connect to HS-CAN with `HwFilterIds` empty programs `7E8` to `7ED` (masks `7FF`), the standard OBD-II response IDs, instead of leaving the adapter in its power-on state (masks and filters unknown, which on the vehicle let a busy bus through). It was run on the cable: the whole sequence was answered and no frame arrived on the bus in 20 s (nothing sends `7E8` to `7ED` unprompted). `HwFilterIds=all` writes 0 to both masks and all six filters, so every ID passes (a known state, for the bench or a quiet bus). MS-CAN and single-wire CAN get no filter unless IDs are listed. An application that asks for an ID outside the hardware filter (a pass filter, or an ISO 15765 response ID) gets a trace warning, since those frames will never arrive.
- Six exact IDs at most through the driver (masks fixed at 7FF). The research says HS-CAN overflows the adapter's small buffer
  (about 256 to 512 bytes) above roughly 50 frames per second without a filter.
- The driver filters on the host to J2534 mask and pattern rules. `HwFilterIds` in the ini programs the filters at
  connect: the research logger's `--opt filter=` writes eight IDs into slots 1 to 8, which sets the two masks to the first two IDs and is wrong for the reason above.

## Hardware limit: receive rate on HS-CAN (about 300 frames per second)

**The adapter cannot be relied on to receive more than about 300 frames per second on HS-CAN.** Above that its receive path damages its own output and then stops answering until it is power cycled (unplugged from USB and the vehicle). This is a property of the adapter, not of the driver, and the driver cannot work around it on the host.

Measured on one OP-COM USB V2 cable, firmware 1.99 (stock), on a running vehicle, `AllowTransmit=0`:

| Frames per second reaching the host | Result |
| --- | --- |
| 25 to 65 (exact filter, MS-CAN, single-wire CAN) | clean in every run (two 60 s runs on the exact filter) |
| 229 (loopback, bench) | clean, 6000 frames in 26 s |
| **300** (`110,120,140`) | **clean for 20 s**: the highest rate with no damage seen |
| 325 | one run clean for 20 s, one run wedged after 7.9 s |
| 400 (`110,120,140,180`) | stayed up for 30 s, but 3 `7F 7F xx` reports, 6 parser resyncs, 1 bad checksum and about 0.04% of frames lost |
| 500 and up (`110,120,140,180,280` and others) | wedged after 12.4 s, 1.8 s and 65 ms at 500, 546 and 570 |

- **Treat 300 per second as the ceiling, not as a guarantee.** One 325 per second run wedged, and a clean run is a sample, not a proof. Stay well under it.
- **What a wedge looks like:** the adapter answers nothing, `AA` included, until it is unplugged from USB and the vehicle. Windows still lists the cable. A session that was receiving at a high rate can also leave the next open failing.
- **What to do:** do not run HS-CAN unfiltered on a busy bus. Set `HwFilterIds` to at most six exact IDs whose rates add up to well under 300 per second (see Filters above; the driver sets both masks to `7FF`). A set of 25 frames per second ran clean twice. Unfiltered receive, or any filter that passes a 100 Hz group, is outside what this adapter handles.
- **What the driver does about it:** it counts bus frames per second and traces a warning once per second above 250 (the trace also ends with the peak rate). It watches for a lock-up while a bus channel is connected: frames that were arriving at 50 per second or more and then stop for 2 s make it send `AA`, which a healthy adapter always answers (a quiet bus, ignition off, passes this check and is traced as quiet); an unanswered `AA`, or an unanswered transmit followed by an unanswered `AA`, declares the adapter locked up. The next call then returns `ERR_DEVICE_NOT_CONNECTED` and `PassThruGetLastError` says `adapter locked up: unplug it from USB and the car, replug, reopen`; the trace gives the full recovery. The driver cannot reset the adapter: **recovery is physical, unplug the cable from USB and from the vehicle, wait a few seconds, plug both back in, then close and reopen the device.** A cable that disappears gives `cable disconnected or failed: replug it (USB and car), reopen`. Verified in the simulator (a wedge switch in the adapter model) and on the vehicle: a real lock-up (detected 2.54 s after the last frame, error text as above, close in 24 ms) and a quiet bus (ignition off for 30 s: the adapter answered the check, the trace said the bus was quiet, no error, and frames resumed when the ignition came back; then a second ignition-off with the key out was handled the same way).
- **First command after a power-up:** the first `AB` of an open was lost on every first open after a replug on the bench (the probe, which listens 300 ms first, was not affected). The driver now waits 300 ms and asks once more; if that also gets no reply the open fails with `no reply from adapter; check cable, or unplug USB and car ends, retry`. Verified in the simulator and on a real replug (once: the first `AB` was lost, the second, 0.8 s later, was answered and the open succeeded; four of four first opens after a replug had failed before the retry).
- **Not tested:** other cables, other firmware, MS-CAN or single-wire CAN near their own limits (they ran at about 65 per second, far below what those buses carry), and a longer soak than 60 s. The cause is not established. The symptoms fit the firmware's 64-byte transmit ring being overrun.

## Frames

Transmit: `90 <id u32 LE> <dlc> <data ...>`. The PC application always sends dlc 8 with eight data bytes; the logger
sends the real length. The driver sends the real length (hardware, bench loopback: frames of 2 and 8 bytes were acknowledged and looped back intact). The reply `D0 <b3> 00` says the adapter took
the frame, not that it was acknowledged on the bus.

Receive (unsolicited): `91 <id 4 bytes> <dlc> <data ...>`, payload length `6 + dlc`.

- **Byte order of the four ID bytes: big endian, settled (C1)** on HS-CAN, MS-CAN and single-wire CAN, on a vehicle and in loopback.
  Raw `91` payloads (`BusFrames=1`, about 3700 frames) are always `91 00 00 <id hi> <id lo> <dlc> <data>`; a frame sent as `90 <id LE>` returns as `91 <id BE>`
  with the same ID. The firmware's own byte order was never found in the listing; this is from the wire. `RxIdByteOrder=le` stays as a setting.
- 11-bit IDs only.

Multi-read: `71 <id u32 LE> <dlc> <data>` starts and `72 ...` stops "listening for responses" (decompile, logger, and the
third-party script).
Purpose unconfirmed. **This driver does not use them.** ISO 15765 is implemented on the host over `90` and `91`.

## Protocols not implemented

The research covers more protocols than the driver. Each row gives the research status and the open item that blocks
it. Item ids are the research's open-item numbers.

| Protocol | Pins | What the research shows | Driver | Open items |
| --- | --- | --- | --- | --- |
| SW-CAN 83.3 kbit/s and wake-up | 1 | No setup or wake-up bytes in any source. The 33.3 kbit/s setup is in the table above. | Not implemented | C5, C6 |
| CH-CAN, the fourth bus button in the app | 12/13, from a third-party mod only | Known only from a third-party board mod (OBDII365 post, unverified). No OP-COM source explains the app's button. The mod's pins 12/13 conflict with the vendor pin list, which gives OBD pin 12 as a K-line select (`20 12`). | Not implemented | C4, B2 |
| ISO 9141-2 (KW9141) | K-line, OBD 7/15 | 5-baud address wake. The app's bit period is 200 ms when its KW82 bit-period flag is 1 and 5 ms otherwise; which applies to KW9141 is not checked. A valid init reply starts with sync `55` (consumed, not stored), and the next byte plus one must be `0A`. The byte the app sends back is not settled (decompile, open). On the USB path the app sends the address only. | Not implemented | K1, K14, B4, A9, K5 |
| KW82 | K-line | 5-baud wake, then a framed record `03 00 44 05 <addr> <cs>` or `02 00 03 <addr> <cs>` on the USB path. Reply check and port callback not traced. | Not implemented | W1, W2, W5, K1 |
| KW81 | K-line | A pin caption in the app. No commands traced. | Not implemented | none listed |
| KWP2000 (ISO 14230) fast init | K-line | Frame `81 <tgt> <src> 81 <cs>` gets `7F 81 12` from the firmware (K15). The fast-init waveform routine is not found (A8). The research logger has no KWP mode (K12). | Not implemented | A8, A9, K15 |
| J1850 PWM and VPW | none | Not in any OP-COM source. The OpenDIAG hardware notes have a J1850 block, but that is another board. | Not implemented | no source |
| Bootloader update | n/a | A separate protocol (`C1` probe, 69-byte records, replies `C`, `K`, `N`). | Never sent | out of scope |

### Why K-line is blocked

- **USB path (K1, inferred from the firmware listing):** the app sends a framed record with the address only
  (`02 00 17 <addr> <cs>`, `03 00 44 05 <addr> <cs>`, `02 00 03 <addr> <cs>`). The firmware handlers `0x17` and `0x03`
  bit-bang the 5-baud address themselves. No handler copies the PC's bytes to the line, so no data path to the car has
  been found.
- **Which pin drives the line (A1, A2, B4):** TRISA is written once in the firmware, with `0x1C`: RA0 is an output and RA4 is an input for the whole run (static disassembly of 1.59 and 1.70, identical on this path; 1.99 assumed, not checked). The community schematic says RA0 is K-RX and RA4 is K-TX, which conflicts with the firmware on RA4 and on RA0's direction. The K-line handlers drive RA0, so RA0 is the likely line driver. RA4 is read only, by a timed-pulse routine that suits receive, so the firmware reads RA4 as receive and RA0 as transmit: the reverse of the schematic labels (decompile of the listing, checked in the research; K14). None of this has been checked on a board, and the pin numbers depend on the package (B1).
- **COM mode (K13):** the app has a raw-byte mode through the PC port (selectors 1 to 6). The settings path always returns
  selector 7, so that route is not confirmed.
- **Pin select (`20 03/07/08/12`):** the replies are known. The car-side effect is not (A7, K9).

Each of these needs a bench result before any driver code is written. The steps and their pass and fail results are in
[bring-up.md](bring-up.md), stage 5.

Firmware 1.59 and 1.70 are the same code except one word at 0x2420 (a version constant), so their K-line handlers match word for word. 1.99 is assumed to match; no 1.99 image has been analysed. 1.33 to 1.45 are not compared on this path. The simulator addresses are mapped for 1.70 only.
The driver never sends the bootloader protocol, and flashing the adapter is out of scope.

## Sources

| Source | What it is | Used for | Limits |
| --- | --- | --- | --- |
| Research from a previous private project | The decompiled OP-COM 1.59 application, the FW 1.70 disassembly, the Python model and MPLAB simulator, and the research logger. | Most rows on this page. | Model and simulator, not hardware. Item ids are the research's open-item numbers. |
| Misek script (`https://bugs.lwpm.eu/?getfile=70`) | A Python 3 script with the header `@author: Łukasz Misek`, served as `text/x-python`, about 6 kB. It frames the serial link and sends the CAN commands, and needs `pyserial` and `python-can`. The file name and the bug report it is attached to are not confirmed. | The init sequence, the HS, MS and LS bus setups, the filter sequence, `71` multi-read, the checksum formula, and the C1 byte order. It conflicts with the research on `7F 7F 7F`. | Not run and not tested on a cable. It has its own bugs (a thread handle set to `None`, no timeout on reads), so none of its code is used here. It has no licence that was found, so it is cited, not copied. |

Two sources agreeing shows that both read the same bytes. It does not show that the adapter sends them. The bench
stages in [bring-up.md](bring-up.md) settle each item.

## Checks before trusting a bench result

Keep the research's open-item ids when recording. Where each stands after the bench and vehicle runs (one cable,
firmware 1.99):

| Item | Result |
| --- | --- |
| C1 receive ID byte order | **settled: big endian**, 11-bit IDs, on all three buses |
| C2 bit rate per bus | **open**: receive is verified on all three buses (steady-period traffic). The rate is not proven and was not measured on a scope. The firmware trace (static) found no CAN bit-timing register write, so the source of each rate is not yet known; indirect writes are not yet checked |
| C3 two-byte `81` payloads | `81 02` is answered `C1 02 00` and HS-CAN runs at 500 kbit/s traffic; the record's meaning is not decoded |
| C7 `82 01` reply | **settled**: `C2 01 00` (and `82 02` `C2 02 00`, `82 03` `C2 03 00`) |
| C8 two-byte echo rule | **settled** for the init and setup commands: every reply is `0x40 + command` with the argument echoed |
| C9 length and checksum framing | **settled**: the length bytes are in the checksum |
| D4 latency timer | **measured**: 1 ms and 2 ms the same (median command 6 ms), 16 ms about three times slower |
| `83` filter slots | **resolved**: two masks and six filters (see Filters and mode requests) |
| Receive rate | **hardware limit**: about 300 frames per second on HS-CAN (see Hardware limit) |
| `90` transmit onto a bus | **not tested**; only loopback on the bench |

## IOCTL audit (driver)

Each 05.00 IOCTL ID, what the driver does with it on a CAN channel, and whether a test pins that. Code references are to
[`driver/api.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/driver/api.cpp) (`PassThruIoctl` dispatch and `clearChannelIoctl`) and [`driver/engine.cpp`](https://github.com/matt2005/j2534_opcom/blob/main/driver/engine.cpp) (`Engine::clear`). "Refused"
means the driver returns the error in the last column and does nothing else.

| ID | Name | Behaviour | Error when refused | Test |
| --- | --- | --- | --- | --- |
| 0x01 | GET_CONFIG | Supported for the parameters in the settings table | `ERR_IOCTL_PARAM_ID_NOT_SUPPORTED` | yes |
| 0x02 | SET_CONFIG | Supported for the parameters in the settings table | `ERR_IOCTL_VALUE_NOT_SUPPORTED` | yes |
| 0x03 | READ_PIN_VOLTAGE (05.00 name; READ_VBATT in 04.04) | Refused on the device: the cable cannot measure voltages. On a channel handle it returns `ERR_INVALID_DEVICE_ID`, because the ID targets the device | `ERR_NOT_SUPPORTED` (device) | yes (new) |
| 0x04 | FIVE_BAUD_INIT | Refused. SAE 7.4.5 applies it only to ISO 9141 and ISO 14230 channels. K-line is Phase 2 (bench-gated) | `ERR_IOCTL_ID_NOT_SUPPORTED` on CAN; `ERR_NOT_SUPPORTED` on K-line | yes |
| 0x05 | FAST_INIT | Refused. SAE 7.4.5 applies it only to ISO 9141 and ISO 14230 channels. K-line is Phase 2 (bench-gated) | `ERR_IOCTL_ID_NOT_SUPPORTED` on CAN; `ERR_NOT_SUPPORTED` on K-line | yes (new) |
| 0x07 | CLEAR_TX_QUEUE | Removes this channel's queued raw frames | none | yes |
| 0x08 | CLEAR_RX_QUEUE | Clears this channel's receive queue and the overflow flag | none | yes |
| 0x09 | CLEAR_PERIODIC_MSGS | Supported on CAN; refused on ISO 15765 channels | `ERR_IOCTL_ID_NOT_SUPPORTED` on ISO 15765 | yes (CAN and ISO 15765) |
| 0x0A | CLEAR_MSG_FILTERS | Clears the host filters on CAN; refused on ISO 15765 channels. The adapter's hardware filter is set at connect and is **not** reset here. SAE 7.4.10 does not require it to change (see the note below) | `ERR_IOCTL_ID_NOT_SUPPORTED` on ISO 15765 | yes |
| 0x0B | CLEAR_FUNCT_MSG_LOOKUP_TABLE | Refused: no functional lookup table on the cable | `ERR_IOCTL_ID_NOT_SUPPORTED` | no |
| 0x0C | ADD_TO_FUNCT_MSG_LOOKUP_TABLE | Refused | `ERR_IOCTL_ID_NOT_SUPPORTED` | yes (new) |
| 0x0D | DELETE_FROM_FUNCT_MSG_LOOKUP_TABLE | Refused | `ERR_IOCTL_ID_NOT_SUPPORTED` | yes (new) |
| 0x0E | READ_PROG_VOLTAGE | Returns 0, as SAE 7.4.4 requires when no programming voltage is set. The adapter has none, since `PassThruSetProgrammingVoltage` is refused | `STATUS_NOERROR` with 0; `ERR_NULL_PARAMETER` for a NULL output | yes |
| 0x0F | BUS_ON | Accepted as a no-op: the bus is live from connect | none | yes |
| 0x8004 | START_REPEAT_MESSAGE | Refused: no repeat messages on the cable | `ERR_NOT_SUPPORTED` | yes (new) |
| 0x8005 | QUERY_REPEAT_MESSAGE | Refused | `ERR_NOT_SUPPORTED` | no |
| 0x8006 | STOP_REPEAT_MESSAGE | Refused | `ERR_NOT_SUPPORTED` | no |
| 0x800C | GET_DEVICE_INFO | Reports `CAN` and `ISO15765` as supported, and repeat messages as 0 | none | yes |
| 0x800D | GET_PROTOCOL_INFO | Protocol parameters for the supported protocols | none | yes |

**CLEAR_MSG_FILTERS (checked against SAE J2534-1 05.00, 7.4.10).** The spec says no message enters the receive queue
after the clear until a PASS_FILTER is added. The driver meets that at the host: `Engine::passes()` with an empty filter
list delivers nothing. The spec does not require the hardware filter to change, so it stays as `HwFilterIds` sets it.

**Default HS-CAN hardware filter.** Kept as `7E8` to `7ED`. The adapter has six filters, so the OBD
response range `7E8` to `7EF` does not fit. `7EE` and `7EF` are therefore not received unless `HwFilterIds` lists them.
