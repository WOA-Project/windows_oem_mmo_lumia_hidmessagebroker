/*++

Module Name:

    broker_driver.h

Abstract:

    Shared definitions for the HID Message Broker KMDF driver.

    The driver creates two WDF devices:

      * A root-enumerated HID minidriver device (below mshidkmdf) that
        exposes the vendor-defined report descriptor to the HID class stack.

      * A named control device that user-mode services open to register a
        service ID, exchange messages and be signalled through an event.

    Routine names follow the function names that the original driver writes
    into its ETW messages (for example "RegisterService" or "DhReadReport").
    Routines without such a trace use descriptive names.  No private symbols
    for the original are available.

Environment:

    Kernel mode.

--*/

#ifndef BROKER_DRIVER_H
#define BROKER_DRIVER_H

#include <ntddk.h>
#include <wdf.h>
#include <hidport.h>
#include "broker_wire.h"
#include "broker_trace.h"
#include "broker_ioctl.h"

//
// Native HID structures used with the HID class driver.  The original ARMNT
// HID_XFER_PACKET is 12 bytes; the native ARM64 one is used here.
//

C_ASSERT(sizeof(HID_XFER_PACKET) == 16);
C_ASSERT(sizeof(HID_DEVICE_ATTRIBUTES) == 32);
C_ASSERT(sizeof(HID_DESCRIPTOR) == BROKER_HID_DESCRIPTOR_SIZE);

#define BROKER_POOL_TAG 'TBMH'          // "HMBT" in pool dumps

//
// VersionNumber reported in HID_DEVICE_ATTRIBUTES.
//

#define BROKER_HID_VERSION 1

//
// One queued message.  Report holds a HID report image (ReportId, ServiceId,
// 16-bit length, payload) with the fixed wire layout, independent of the
// native LIST_ENTRY size.
//

typedef struct _BROKER_MESSAGE
{
    LIST_ENTRY Link;
    UCHAR Report[1];
} BROKER_MESSAGE, *PBROKER_MESSAGE;

//
// One registered service (the original "service entry").
//

typedef struct _BROKER_SERVICE
{
    LIST_ENTRY Link;                    // BROKER_CONTROL_CONTEXT.Services
    UCHAR Id;
    PKEVENT Event;                      // Referenced user event, signalled on receive
    KSPIN_LOCK MessageLock;             // Protects Messages and MessageCount
    LIST_ENTRY Messages;                // Incoming BROKER_MESSAGEs, FIFO
    USHORT MessageCount;
    WDFFILEOBJECT Owner;                // File object that registered the service
} BROKER_SERVICE, *PBROKER_SERVICE;

//
// Control device context.
//

typedef struct _BROKER_CONTROL_CONTEXT
{
    WDFDEVICE Device;
    WDFDEVICE HidDevice;
    WDFQUEUE Queue;
    KSPIN_LOCK ServiceLock;             // Protects the Services list links
    LIST_ENTRY Services;                // BROKER_SERVICEs
    KSPIN_LOCK OutgoingLock;            // Protects Outgoing and OutgoingCount
    LIST_ENTRY Outgoing;                // Outgoing BROKER_MESSAGEs, FIFO
    USHORT OutgoingCount;
    WDFWORKITEM WorkItem;               // Runs ProcessServiceMessageWorkItem
} BROKER_CONTROL_CONTEXT, *PBROKER_CONTROL_CONTEXT;

//
// HID device context.
//

typedef struct _BROKER_HID_CONTEXT
{
    USHORT VendorId;
    USHORT ProductId;
    WDFDEVICE Device;
    WDFDEVICE ControlDevice;
    WDFQUEUE Queue;                     // Default parallel queue
    WDFQUEUE PendingReads;              // Manual queue of IOCTL_HID_READ_REPORT
} BROKER_HID_CONTEXT, *PBROKER_HID_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BROKER_CONTROL_CONTEXT, BrokerGetControlContext)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BROKER_HID_CONTEXT, BrokerGetHidContext)

//
// broker_driver.c
//

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD OnDeviceAdd;
EVT_WDF_OBJECT_CONTEXT_CLEANUP OnContextCleanup;
EVT_WDF_OBJECT_CONTEXT_DESTROY OnDestroy;

//
// broker_control.c
//

EVT_WDF_OBJECT_CONTEXT_DESTROY OnControlDeviceDestroy;
EVT_WDF_DEVICE_FILE_CREATE OnDeviceFileCreate;
EVT_WDF_FILE_CLOSE OnFileClose;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL OnDeviceControl;

PBROKER_SERVICE
FindServiceEntryById(
    _In_ PBROKER_CONTROL_CONTEXT Context,
    _In_ UCHAR Id
    );

VOID
FreeServiceEntry(
    _In_opt_ PBROKER_SERVICE Service
    );

VOID
RemoveServiceEntry(
    _In_ PBROKER_CONTROL_CONTEXT Context,
    _In_ PBROKER_SERVICE Service
    );

VOID
EnqueueMessage(
    _In_ PBROKER_CONTROL_CONTEXT Context,
    _In_ const UCHAR *Report
    );

//
// broker_hid.c
//

EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL OnInternalDeviceControl;
EVT_WDF_WORKITEM ProcessServiceMessageWorkItem;

#endif // BROKER_DRIVER_H
