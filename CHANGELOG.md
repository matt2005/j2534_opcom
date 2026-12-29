# Changelog

Versions follow the repository tag (`vMAJOR.MINOR.PATCH`), which `tools/version.py` reads when it builds the DLLs. The
feature set of each version is described in [features.md](features.md).

| Version | Status | Changes |
| --- | --- | --- |
| v0.0.1 | Prerelease | First release. J2534-1 05.00 and 04.04 API on Windows (x86, x64) and Linux (x64, armhf, arm64; not validated on hardware). CAN on HS-CAN, MS-CAN and single-wire CAN, with receive verified on one vehicle (reads only). ISO 15765 on HS-CAN, pass and block filters, up to six hardware filter IDs, periodic messages, and transmit off by default (`AllowTransmit=0`). Host simulator, read-only probe, bench loopback tool and test app. Not run on a bus for transmit; bit timing not proven. |
