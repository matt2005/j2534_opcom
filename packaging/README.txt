OpCom J2534 driver for the OP-COM USB cable (32-bit)
=====================================================

This package holds a J2534-1 05.00 library (opcom32.dll) and a 04.04 library (odc40432.dll)
for 32-bit programs, on 32-bit or 64-bit Windows.

Status: this 32-bit package has not been run against a real adapter. It is built from the same
source as the 64-bit package, which was run against one OP-COM USB V2 cable (USB ID
0403:4F50, firmware 1.99) on 64-bit Windows 10, over D2XX. In those runs the driver opened,
connected and ran the filter commands on the bench, the cable's loopback mode returned frames
sent through it, and on a running vehicle it received HS-CAN traffic with AllowTransmit=0, reads
only. Sending frames onto a bus, other cables or firmware versions, runs longer than a few
minutes, and this 32-bit build on the cable are untested. Behaviour otherwise follows
docs/opcom-protocol.md. Test on the bench before pointing it at a car.

Hardware limit: the cable cannot be relied on to receive more than about 300 frames per second
on HS-CAN. Above that it damages its output, and from about 500 per second it locks up: the
driver then reports "adapter locked up" and the cable answers nothing until it is unplugged from
USB and from the car, then plugged back in. Keep the bus under 300 per second with HwFilterIds
(see opcom.ini); with none set the driver passes only 7E8 to 7ED on HS-CAN.

Install
-------
1. Plug in the cable. The OP-COM USB V2 (0403:4F50) shows no COM port with the stock FTDI
   driver. Transport=d2xx works only in the opcom-j2534-driver-d2xx-windows package, which is built
   with D2XX=1; this default package refuses it. That package needs FTDI's D2XX library (ftd2xx.dll,
   from FTDI's driver package, must be installed). The driver sets the FTDI latency timer itself on
   every open (D2xxLatencyMs, default 2 ms). If your cable shows a COM port, Transport=com and
   COM=<port> work with this package.
   Install one Windows package or the other, not both: they contain the same DLL names.
2. Run install.cmd from an administrator command prompt. It copies the files to C:\OpCom,
   registers both libraries, and creates opcom.ini in %ProgramData%\OpCom if there is none.
   The protocol flags (CAN and ISO15765 on, the others off) are written to both the 04.04 and the 05.00
   keys, so applications that read either API version see the same protocols.
3. Edit opcom.ini: set Transport and, for COM, the port.
4. Transmit is OFF by default (AllowTransmit=0). With it off, the driver listens only: it
   refuses PassThruQueueMsgs and periodic messages and sends no ISO 15765 flow control. Set
   AllowTransmit=1 only when you mean to send frames.

Scope
-----
CAN and ISO 15765 on HS-CAN (OBD pins 6 and 14, 500 kbit/s, 11-bit IDs), and CAN on MS-CAN (pins 3 and 11,
95200 baud) and single-wire CAN (pin 1, 33333 baud), which have received traffic on a vehicle. Not supported:
CH-CAN (pins 12 and 13, unverified), K-line, J1850, 29-bit IDs, programming voltage, voltage readings.
Everything not supported returns an error; it is never faked.
