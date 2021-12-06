# ADB usb2tcp

If you new to adb please read adb [README.md](https://android.googlesource.com/platform/packages/modules/adb/+/refs/tags/android-12.0.0_r1/README.md)
first, this document describe extended architecture initially defined
there.

## ~~Three~~ Four components of adb pipeline

In diagram below extended version of "three components" overview with additional
entity: adb-usb2tcp. The adb-usb2tcp tool intended to solve problem of
remote access to adbd connected via USB to remote machine. Typically such setup
consist of three physical entities:

- User machine with ADB CLIENT and ADB SERVER
- Remote host machine with ADB USB2TCP
- Target device with ADBD (connected via USB to host machine)

```
+----------+        +-------------------+                 +------------+
|   ADB    +----+   |    ADB SERVER     |                 |            |
|  CLIENT  |    |   |                   |        (TCP/IP) |    ADB     |
+----------+    |   |                Transport+---------->+  USB2TCP   |
                |   |                   |                 | (EMULATOR) |
+-----------    |   |                   |                 |       Transport+--+
|   ADB    |    v   +     (TCP/IP)  SmartSocket<----------+            |      |
|  CLIENT  +--->SmartSocket             |                 +------------+      |
+----------+    ^   |                   |                                     |
                |   |                   |                                     |
+----------+    |   |                   |                                     |
|  DDMLIB  |    |   |                   |                 +----------+        |
|  CLIENT  +----+   |                   |                 |   ADBD   | (USB)  |
+----------+        +-------------------+                 | (DEVICE) +--------+
                                                          +----------+
```

## ADB usb2tcp role

In case of remote access USB2TCP component plays role of bridge between ADB's
TCP transport and USB transport. It continuously monitors for USB devices
with ADBD, if such device discovered it is immediately exposed over TCP
socket. USB2TCP itself doesn't initialize communication protocol with ADBD,
instead communication entirely delegated to ADB SERVER, where USB2TCP is just
and IO agent. Since USB2TCP is transparent IO bridge it is compatible with any
version of ADB SERVER and ADBD. From ADB SERVER point of view USB2TCP implements
android emulator interface. So instances exported by USB2TCP visible to user
as android emulator.

## ADB usb2tcp - server communication

Communication among ADB SERVER and USB2TCP is bidirectional: ADB SERVER connects
to TCP port on USB2TCP side in order to open data/transport channel, one port
for one ADBD instance. USB2TCP connects to ADB SERVER via "Smart Socket" it
order to notify that new port is open. Remote ADBD discovery is done in
following steps:

1. USB2TCP discover local USB device with ADB capability and open it.
2. USB2TCP open new TCP/IP port for inbound connection.
3. USB2TCP open smart socket connection and send query with new open port number.
4. ADB SERVER connect to USB2TCP via TCP/IP socket with given port number.
5. USB2TCP accept connection and start IO thread for corresponding USB device.
6. USB2TCP stop listening TCP/IP port.
7. ADB SERVER initialize communication protocol with ADBD via TCP/IP connection.
8. ADB CLIENT can issue requests for new "emulator" device.

The transport TCP/IP connection stay alive while ADBD (USB) device connected
and ADB SERVER is running. If connection interrupted sequence start from
beginning.

## Test setup

For test purposes it is possible to run ADB USB2TCP and ADB SERVER on same
machine. It this case USB device discovery should be disabled for ADB SERVER in
order to avoid conflicts with ADB USB2TCP. ADB devices will be discovered via
USB2TCP as "emulator:xxxx".


```
$ adb kill-server
$ ADB_USB=0 adb start-server

$ ./usb2tcp &

$ adb devices
List of devices attached
emulator-41280  device

```
