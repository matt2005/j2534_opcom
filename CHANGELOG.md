# Changelog

Versions follow the repository tag (`vMAJOR.MINOR.PATCH`), which `tools/version.py` reads when it builds the DLLs. The
feature set of each version is described in [features.md](features.md).

| Version | Status | Changes |
| --- | --- | --- |
| v0.1.0 | Prerelease | The FTDI D2XX transport is one shared implementation (`platform/d2xx.cpp`) for Windows and Linux, and is built only with `D2XX=1`, which is off by default. Default builds refuse `Transport=d2xx`, so the Windows packages no longer include it until they are built with `D2XX=1`. Linux D2XX loads `libftd2xx.so` at run time, and is not validated on hardware. Optional `FTDI_SIO_4F50=1` Linux package rule binds the V2 cable (`0403:4F50`) to `ftdi_sio`. `WINUSB=1` (Windows, off by default) adds `Transport=winusb`, which uses WinUSB instead of FTDI's library; the FT232R protocol it shares is host-tested, the WinUSB path is cross-compiled, and on one bench cable it opens, reads the firmware version and closes (firmware version only, with a self-signed test package); no driver package is released. Closing the device now releases the cable's DTR and RTS lines, so the adapter's LED goes off after a session; on one bench cable, a second open after a close is answered. |
| v0.0.1 | Prerelease | First release. J2534-1 05.00 and 04.04 API on Windows (x86, x64) and Linux (x64, armhf, arm64; not validated on hardware). CAN on HS-CAN, MS-CAN and single-wire CAN, with receive verified on one vehicle (reads only). ISO 15765 on HS-CAN, pass and block filters, up to six hardware filter IDs, periodic messages, and transmit off by default (`AllowTransmit=0`). Host simulator, read-only probe, bench loopback tool and test app. Not run on a bus for transmit; bit timing not proven. |
