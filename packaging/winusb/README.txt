OpenDIAG OP-COM driver: WinUSB install guide
=============================================

This folder binds the OP-COM USB V2 cable (USB ID 0403:4F50) to Windows' WinUSB driver, so the
driver can open the cable without FTDI's library. Use it only when you want that path. The default
package and the D2XX package use FTDI's driver or FTDI's library instead.

What this changes
-----------------
* While WinUSB is bound to the cable, Windows shows no COM port for it, and the D2XX transport cannot
  open it. Software that expects a COM port will not see the cable.
* The package is signed with a self-signed TEST certificate, not a Microsoft or FTDI certificate.
  The install script trusts that certificate on this computer (Trusted Root and Trusted Publishers).
* Undo everything with uninstall-test.ps1 (step 7). That restores FTDI's driver and the COM port.

Before you start
----------------
1. Install the driver from the zip root, with install-x64.cmd (64-bit applications) or install.cmd
   (32-bit), from an administrator prompt, as packaging\README.txt describes. Every Windows package
   has both transports, so there is one package to install; this folder only binds the cable to WinUSB.
2. Install the Windows SDK component "Signing Tools for Desktop Apps". make-catalog.ps1 needs
   makecat.exe from it, under "Windows Kits\10\bin\<version>\x64".
3. Open an administrator PowerShell. The scripts check for it and stop if it is missing.
4. Plug the cable into a USB port and close any software that uses it.
5. Know the cable's serial number if more than one OP-COM cable is attached (it is printed on the
   cable's label; Get-PnpDevice shows it in the device's instance ID, for example FTBJYCVL).

Install
-------
Run these from the winusb folder in this package, in order.

6. Make the catalog and the test certificate:

     powershell -ExecutionPolicy Bypass -File .\make-catalog.ps1

   This writes build\opcom-winusb.cat and build\opcom-winusb-test.cer next to the scripts. It does not
   change the computer.

7. Install the package and bind WinUSB:

     powershell -ExecutionPolicy Bypass -File .\install-test.ps1

   It trusts the test certificate, runs pnputil to add opcom-winusb.inf, and restarts the cable. The
   last lines show the cable's Status and Service. Service should read WinUSB and Status OK.

   If you see "The OP-COM cable is not connected", plug it in and run step 7 again.

8. Check the transport. WinUSB is the default: the template has Transport=winusb under [device]. The
   installer keeps an existing %ProgramData%\OpCom\opcom.ini, so an older file may still say d2xx or
   com. Set it either way, in the config tool or by hand:

   - The config tool is C:\OpCom\opcom_config64.exe (x64 package). Choose "WinUSB (default)", then Save.
     It writes only Transport, COM and D2xxSerial. Save does not change the cable's driver.
   - By hand, edit %ProgramData%\OpCom\opcom.ini and set, under [device]:

       Transport=winusb

   With more than one cable, also set D2xxSerial to the cable's serial number.

Check
-----
9. In the same PowerShell, check that WinUSB is bound:

     $cable = Get-PnpDevice | Where-Object { $_.InstanceId -match 'VID_0403&PID_4F50' -and $_.Present } | Select-Object -First 1
     Get-PnpDeviceProperty -InstanceId $cable.InstanceId -KeyName DEVPKEY_Device_Service | Select-Object Data

   Data should read WinUSB.

10. Open the device from your J2534 application. PassThruOpen and PassThruReadVersion should return
    status 0 and the firmware version (OP-COM 1.99 on the bench cable). Close the device when you are
    done. The cable's LED should go off after the session.

    If the next open gets no reply ("no reply from adapter"), or the LED stays on after the session,
    unplug the cable from USB, wait a few seconds, plug it in again and reopen. The driver cannot reset
    the adapter itself.

Remove
------
11. In an administrator PowerShell, in the winusb folder:

      powershell -ExecutionPolicy Bypass -File .\uninstall-test.ps1

    It removes the WinUSB package and the test certificate, then restarts the cable so FTDI's driver
    binds again and the COM port returns. Set Transport back to com (with COM=) or d2xx in opcom.ini if
    you used one of them.

Troubleshooting
---------------
* "makecat.exe not found": install the Windows SDK component named in Before you start, item 2.
* "Missing ... or the catalog; run make-catalog.ps1 first": run step 6 first, from the winusb folder.
* pnputil exit code 259: the package is already in the driver store and up to date. This is not an error.
  Any other exit code stops the script and prints the code.
* Service is not WinUSB after step 7: unplug the cable from USB, plug it in, and run step 7 again. If it
  still does not bind, Device Manager shows the device's driver and any error code under its General tab.
* Windows refuses the package: the install used the self-signed test certificate on one bench computer.
  It has not been checked on a clean computer, or with driver signature enforcement turned on. If Windows
  refuses it, note the exact message and the Windows build, and do not disable signature enforcement
  unless you accept that risk.
* The cable has no COM port: expected while WinUSB is bound. Run uninstall-test.ps1 to get it back.

Limits of this package
----------------------
* The certificate is a self-signed test certificate. The package is not in the release workflow.
* Tested on one OP-COM USB V2 cable (firmware 1.99), one Windows 10 x64 computer, bench only. No vehicle
  has been used over WinUSB.
* Opening the device sends the adapter's init sequence, the same nine commands on every open. Connecting a
  CAN channel then sends the bus setup and the receive filter, again on every connect. Nothing
  is transmitted onto a vehicle bus unless the application enables transmit (AllowTransmit=1 in opcom.ini).
