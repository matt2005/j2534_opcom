# Install and configure

Packages are attached to each CI run and to each release:

| Package | Contents |
| --- | --- |
| `opcom-j2534-driver-windows-x86.zip`, `-x64.zip` | Windows driver with both transports (WinUSB and D2XX), the WinUSB install guide, and the x64 config tool |
| `opcom-j2534-driver-linux-x64.zip`, `-armhf.zip`, `-arm64.zip` | Linux driver, FTDI library not included |
| `opcom-j2534-driver-d2xx-linux-x64.zip`, `-armhf.zip`, `-arm64.zip` | Linux driver built with the D2XX transport |

Each zip has a `SHA256SUMS`. Check it before you install.

## Windows

1. Run `install.cmd` (32-bit applications) or `install-x64.cmd` (64-bit) from an administrator prompt. The installer
   copies the files to `C:\OpCom`, registers the driver, and creates `%ProgramData%\OpCom\opcom.ini` if there is none.
   An existing [`opcom.ini`](https://github.com/matt2005/j2534_opcom/blob/main/opcom.ini) is kept.
2. Choose the transport. `Transport` in [`opcom.ini`](https://github.com/matt2005/j2534_opcom/blob/main/opcom.ini) picks it:

| `Transport` | What it needs | Notes |
| --- | --- | --- |
| `winusb` (default) | The cable bound to WinUSB (below) | No COM port while it is bound. D2XX cannot open the cable. |
| `d2xx` | FTDI's `ftd2xx.dll` in the system folder | The driver sets the latency timer itself (`D2xxLatencyMs`, 2 ms). Set `D2xxSerial` when more than one cable is attached. |
| `com` | A COM port for the cable | Set the FTDI port's latency timer to 1 or 2 ms in Device Manager. The default of 16 ms makes every adapter command about three times as slow (bench). Set `COM=` to the port. |

The OP-COM USB V2 (`0403:4F50`) is not bound by the stock FTDI driver. If Device Manager shows no COM port for it,
install the cable's own driver, or add the ID with FTDI's CDM tool, then replug the cable. If the driver is installed
but still creates no COM port (the cable's driver can leave "Load VCP" off), use `d2xx` instead.

The `d2xx` transport has run on the cable on the bench and on a running vehicle, reads only (x64 package; see
[bring-up.md](bring-up.md)). Transmit onto a bus is not tested.

### WinUSB

The package's `winusb` folder holds the install guide (`winusb\README.txt`) and the test scripts. The same files are in
[`packaging/winusb`](https://github.com/matt2005/j2534_opcom/tree/main/packaging/winusb) in the repository.

From an elevated PowerShell in that folder, with the cable plugged in:

1. Run `make-catalog.ps1`. It needs the Windows SDK's `makecat`.
2. Run `install-test.ps1`. It trusts a self-signed test certificate on this machine, installs `opcom-winusb.inf`, and
   restarts the cable so WinUSB binds to it.

To check the binding, read the cable's `DEVPKEY_Device_Service` property with `Get-PnpDeviceProperty`. It reads
`WinUSB` when bound.

To undo it, run `uninstall-test.ps1` (elevated). It removes the package and the certificate and restarts the cable so
FTDI's driver binds again.

The WinUSB path has run on the bench only, with open, version and close. A vehicle, transmit, and a clean-machine install
have not been run. The test package is signed with a self-signed certificate, not a Microsoft or FTDI signature, and its
install trusts that certificate on the machine.

### Config tool

The x64 package includes `opcom_config64.exe`, copied to `C:\OpCom` and registered as the configure application. It sets
the transport, the COM port and the cable serial, and changes only those three settings. Everything else stays in the
text file. The 32-bit package has no config tool; edit [`opcom.ini`](https://github.com/matt2005/j2534_opcom/blob/main/opcom.ini) by hand.

## Linux (not validated on hardware)

The Linux build has run only in host tests against the simulator. It has not been run against an OP-COM cable on Linux.

1. Copy `libopcom.so` and `libopcom0404.so` somewhere the application can load them. The 04.04 library loads the 05.00
   library from its own folder.
2. Copy [`opcom.ini`](https://github.com/matt2005/j2534_opcom/blob/main/opcom.ini) to `/etc/opcom/opcom.ini`, or set `OPCOM_DRIVER_CONFIG` to another file. The file must exist.
3. Set `COM=` to the cable. List the ports with `ls /dev/serial/by-id/`.
4. Install `99-opcom.rules` for port access and the latency timer. The rule matches `0403:6001` only. A cable with another
   ID needs its own line in the rules file.

**D2XX on Linux** uses the `opcom-j2534-driver-d2xx-linux-*.zip` package, or a `make D2XX=1` build. Install FTDI's
`libftd2xx.so` (the loader tries `libftd2xx.so`, then `libftd2xx.so.1`) and set `Transport=d2xx`. The FTDI library is
not in this repository and is not bundled. The transport code is the same as on Windows.

**FTDI's `ftdi_sio` driver** can take the cable instead. The package built with `FTDI_SIO_4F50=1` (see
[`tools/package_unix.sh`](https://github.com/matt2005/j2534_opcom/blob/main/tools/package_unix.sh)) also ships `99-opcom-4f50.rules`, which binds the V2 cable (`0403:4F50`) to `ftdi_sio`, so it
appears as a serial port. Use it or D2XX for a given cable, not both. While `ftdi_sio` holds the cable, D2XX cannot open
it.

## Configuration files

Settings are described in the [configuration table](https://github.com/matt2005/j2534_opcom/blob/main/features.md#configuration)
and in the comments of [opcom.ini](https://github.com/matt2005/j2534_opcom/blob/main/opcom.ini).

| Platform | System configuration | Log directory |
| --- | --- | --- |
| Windows Vista and later | `%ProgramData%\OpCom\opcom.ini` | `%LOCALAPPDATA%\OpCom\logs\` |
| Windows XP SP3 | `%ALLUSERSPROFILE%\Application Data\OpCom\opcom.ini` | `%USERPROFILE%\Local Settings\Application Data\OpCom\logs\` |
| Linux | `/etc/opcom/opcom.ini` | `$HOME/.local/state/opcom/` |

`OPCOM_DRIVER_CONFIG` selects another file, which must exist.

Logs are off by default. Set `[logging] Enabled=1` to write them. See the
[logging notes](https://github.com/matt2005/j2534_opcom/blob/main/features.md#logging).
