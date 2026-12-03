#ifndef BROKER_DRIVER_H
#define BROKER_DRIVER_H

#include <ntddk.h>
#include <wdf.h>
#include <hidport.h>
#include "broker_wire.h"
#include "broker_trace.h"
#include "broker_ioctl.h"

C_ASSERT(sizeof(HID_XFER_PACKET) == 16);
C_ASSERT(sizeof(HID_DEVICE_ATTRIBUTES) == 32);
C_ASSERT(sizeof(HID_DESCRIPTOR) == 9);

#define BROKER_POOL_TAG 'TBMH'

typedef struct _BROKER_MESSAGE
{
    LIST_ENTRY Link;
    /* Trailing report bytes have a fixed wire layout, independent of LIST_ENTRY. */
    UCHAR Report[1];
} BROKER_MESSAGE, *PBROKER_MESSAGE;

typedef struct _BROKER_CLIENT
{
    LIST_ENTRY Link;
    UCHAR Id;
    PKEVENT Event;
    KSPIN_LOCK MessageLock;
    LIST_ENTRY Messages;
    USHORT MessageCount;
    WDFFILEOBJECT File;
} BROKER_CLIENT, *PBROKER_CLIENT;

typedef struct _BROKER_CONTROL_CONTEXT
{
    WDFDEVICE Device;
    WDFDEVICE HidDevice;
    WDFQUEUE Queue;
    KSPIN_LOCK ClientLock;
    LIST_ENTRY Clients;
    KSPIN_LOCK OutgoingLock;
    LIST_ENTRY Outgoing;
    USHORT OutgoingCount;
    WDFWORKITEM WorkItem;
} BROKER_CONTROL_CONTEXT, *PBROKER_CONTROL_CONTEXT;

typedef struct _BROKER_HID_CONTEXT
{
    USHORT VendorId;
    USHORT ProductId;
    WDFDEVICE Device;
    WDFDEVICE ControlDevice;
    WDFQUEUE Queue;
    WDFQUEUE PendingReads;
} BROKER_HID_CONTEXT, *PBROKER_HID_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BROKER_CONTROL_CONTEXT, BrokerGetControlContext)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(BROKER_HID_CONTEXT, BrokerGetHidContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD BrokerEvtDeviceAdd;
EVT_WDF_OBJECT_CONTEXT_CLEANUP BrokerEvtDriverCleanup;
EVT_WDF_OBJECT_CONTEXT_CLEANUP BrokerEvtHidCleanup;
EVT_WDF_OBJECT_CONTEXT_CLEANUP BrokerEvtControlCleanup;
EVT_WDF_DEVICE_FILE_CREATE BrokerEvtFileCreate;
EVT_WDF_FILE_CLEANUP BrokerEvtFileCleanup;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL BrokerEvtControlIoctl;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL BrokerEvtHidIoctl;
EVT_WDF_WORKITEM BrokerEvtWorkItem;

PBROKER_CLIENT
BrokerFindClientById(
    PBROKER_CONTROL_CONTEXT Context,
    UCHAR Id
    );

VOID
BrokerDestroyClient(
    PBROKER_CLIENT Client
    );

VOID
BrokerRemoveClient(
    PBROKER_CONTROL_CONTEXT Context,
    PBROKER_CLIENT Client
    );

VOID
BrokerRouteIncoming(
    PBROKER_CONTROL_CONTEXT Context,
    const UCHAR *Report
    );

#endif
