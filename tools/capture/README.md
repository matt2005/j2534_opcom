# D2XX capture shim

Records what a Windows program says to an FTDI-based cable, to learn a protocol the documentation does not
cover. Built for the original OP-COM software, which reaches the cable through `opcomusb.dll`, a renamed
copy of FTDI's `ftd2xx.dll` (identical SHA-256).

- `ftd2xx_capture.cpp` is the shim: same 79 `FT_*` exports as D2XX, 32-bit. It logs calls that carry data or
  settings (`FT_Open*`, `FT_Write`, `FT_Read`, baud, timeouts, latency, flow control, DTR/RTS, purge, bit
  mode, the `FT_W32_*` equivalents) and forwards every call to the real library. It never sends, drops or
  changes a byte. EEPROM writes are logged with the prefix `EEPROM WRITE`.
- `make-capture-copy.ps1` copies the OP-COM folder, renames `ftd2xx.dll` and `opcomusb.dll` to
  `*_real.dll` in the copy and puts the shim in under both names. The source folder is not changed.

Build: `make CROSS_COMPILE=i686-w64-mingw32- capture` (in Docker, as for the driver). Output:
`build/win32/release/ftd2xx_capture.dll`.

Log: `ftdi-capture.log` in the copy's folder, one line per call:
`+<ms> t<thread> <dll> <call> ...`; data lines are `TX FT_Write n bytes: 01 00 AA AB` and `RX FT_Read ...`.

Status: loads in a 32-bit process, finds the real library, forwards enumeration and open/close
(bench). The data-logging paths have not yet seen real traffic.
