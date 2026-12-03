# Lumia HID Message Broker G1–G4

This source reconstruction implements four ARM64 KMDF HID message broker
drivers using one shared engine. Each generation has a separate root device,
service, OEM registry configuration and four driverless HID collection INFs.
The INFs are reconstructed equivalents, not original INF files. G1/G2/G3/G4
use OEM indices 1/2/5/4 and PIDs 0716/0717/0719/071A (VID 0421).

## Role and device lifetime

The broker multiplexes byte-identified local clients onto HID reports. One
side is a named, secured control device with private application IOCTLs;
the other is the HID-facing WDF device and its pending read queue. This is
a message bridge, not an implementation of a keyboard, touch sensor, or
physical USB controller. The four original variants share executable code;
their installation and runtime registry identities distinguish them.

[`broker_driver.c`](Shared/HidMessageBroker/src/broker_driver.c) registers
the WDF driver, reports the root device, and locates its identity beneath
`\Registry\Machine\SYSTEM\OEM\Nokia\HidMessageBroker`. It matches
`DriverServiceName` to the loaded service key, then reads `DriverDeviceName`,
`DriverSymbolicName`, VID and PID. Thus a compiled generation name alone does
not replace the required OEM registry configuration.

Device creation builds the control endpoint, its file callbacks, client and
outgoing lists, spin locks and work item, then connects it to the HID device.
Both default queues are sequential and non-power-managed; pending HID reads
use a separate non-power-managed manual queue. HID-object cleanup deletes the
associated control device, and file cleanup removes clients owned by that
file. These queue choices do not serialize every file callback and work item
against every other path.

## Private control interface and message flow

The canonical definitions in
[`broker_ioctl.h`](Shared/HidMessageBroker/include/broker_ioctl.h) use
`FILE_DEVICE_UNKNOWN` (`0x22`), `METHOD_BUFFERED` and `FILE_ANY_ACCESS`.
The security descriptor on the named device is therefore important; the
IOCTL access bits themselves do not require read/write access.

| Operation | Function | Control code | Input / result |
|---|---|---|---|
| Register | `0x801` | `0x222004` | One-byte client ID followed by an eight-byte event field |
| Unregister | `0x802` | `0x222008` | Client ID, checked against the requesting file owner |
| Receive | `0x803` | `0x22200c` | Client ID; returns the next queued payload |
| Send | `0x804` | `0x222010` | Client ID, little-endian 16-bit payload length, payload |

[`broker_control.c`](Shared/HidMessageBroker/src/broker_control.c) references
the registration event with `EVENT_MODIFY_STATE` and `UserMode`, records the
owning `WDFFILEOBJECT`, and maintains a private incoming FIFO for each client.
Registration checks the whole eight-byte event field but projects its low
32-bit handle with `LongToHandle`, preserving Windows handle interoperability
rather than treating the field as a native pointer.

HID writes/set-feature requests are decoded and routed by client ID into the
incoming FIFO, then signal its event. Receive removes one item and copies only
its payload; an empty queue returns `STATUS_NO_MORE_ENTRIES`. Removal precedes
output validation, so an undersized receive buffer loses that item rather
than leaving it available for retry. Per-client incoming and shared outgoing
queue limits remain 64.

Send creates an outgoing report and schedules the work item. A HID read is
forwarded to the manual queue; the worker services one outgoing item per
invocation when a read is available. It copies the used bytes but completes
the full selected report length, retaining the original unchanged report tail.
It is not a new drain-until-empty worker or a zero-padding implementation.

## HID and wire contracts

[`broker_wire.c`](Shared/HidMessageBroker/src/broker_wire.c) keeps packet
lengths and descriptors independent of native list links and pointer widths.
Incoming report IDs are 1, 3, 5 and 7; outgoing IDs are 2, 4, 6 and 8, with
full outgoing lengths 65, 257, 1025 and 4097 bytes. Payloads are limited to
4093 bytes. Tier selection retains the original ARMNT overhead of 11 bytes,
including the payload boundaries 53/54, 245/246 and 1013/1014; it does not
recalculate those boundaries using ARM64 `LIST_ENTRY`.

[`broker_hid.c`](Shared/HidMessageBroker/src/broker_hid.c) serves device/report
descriptors, attributes, strings and report requests using the SDK's native
`HID_XFER_PACKET` layout. Feature report `0x14` returns 258 bytes containing
the report ID, a 16-bit sequence and up to 255 registered client IDs. The
manufacturer, product and serial strings remain `Nokia`, `HidMessageBroker`
and `1`.

[`broker_trace.c`](Shared/HidMessageBroker/src/broker_trace.c) reconstructs
ETW provider `eb02a8f2-bd77-434a-b5a5-875398ff4265`. Error event 1 uses level 2
and keyword 1; information event 2 uses level 4 and keyword 4. Enable filtering
controls formatted ANSI-string writes through a 512-byte buffer. Driver entry
registers the provider and cleanup unregisters it. The original PE contains
only a version resource, not an ETW manifest or message table; none is
invented here.

## Standalone build

On Windows with EWDK 16299 (SDK 10.0.16299.0 and KMDF 1.15), run from this
directory:

```powershell
.\Build.ps1 -EwdkRoot 'E:\' -Configuration Debug
.\Build.ps1 -EwdkRoot 'E:\' -Configuration Release
```

The solution builds four projects. Outputs and intermediates are independent
under `Drivers\HidMessageBroker_Gn\build\ARM64\<configuration>\`; each output
is `HidMessageBroker_Gn.sys`. Source, headers, and version resource are under
`Shared\HidMessageBroker`. Each generation's five INFs are under its `inf`
directory. Builds do not stage packages or create catalogs: copy the matching
SYS and INFs into a fresh package, validate, catalog and sign according to
the target's deployment requirements. The four primary INFs use legacy
absolute OEM registry AddReg entries; their original security descriptors
contain platform-specific SIDs. Collection INF dates/versions are replacement
ranking choices, not recovered original metadata.

## Fidelity and safety

These are unsigned reconstructions, not original drivers or a claim of runtime
equivalence. No device installation, live ETW, concurrency, Driver Verifier,
signing or deployment validation has been performed. The original client
lookup returns a borrowed pointer after unlocking; HID and control callbacks
can race removal or initialization. Event references leak on duplicate or
allocation-failed registration as observed. The reconstruction deletes a
partially initialized control device on failure, validates terminated registry
names, and rejects null HID transfer buffers rather than reproducing the
original leak or null dereferences.

Registration checks the full eight-byte event field but projects its low
32-bit handle with `LongToHandle`. FIFO limits are 64; outgoing report tiers
use the original ARMNT overhead rather than native list-pointer size. A short
receive buffer discards the dequeued item; a completed HID read leaves unused
report tail bytes unchanged.

ETW provider `eb02a8f2-bd77-434a-b5a5-875398ff4265`, its event descriptors,
filtering and formatted string writes are reconstructed from the original
binary. The original driver has only a version resource, not an ETW manifest
or message table, and no publisher registration was found in the supplied CAB
component manifests. Symbolic event decoding remains unverified. The version
resource preserves original vendor strings as input metadata, not an assertion
that this reconstruction was produced or signed by that vendor.
