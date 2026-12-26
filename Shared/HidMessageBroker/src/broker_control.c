/*++

Module Name:

    broker_control.c

Abstract:

    Control device: service registration, the per-service incoming message
    FIFOs, the shared outgoing FIFO and the four private IOCTLs.

Locking:

    Context->ServiceLock protects only the links of the service list.  As in
    the original, FindServiceEntryById returns its pointer after releasing
    the lock, and the control queue dispatches in parallel.  Concurrent
    unregistration, file close or HID-side delivery can therefore race a
    service that another caller is using; this hazard is retained from the
    original rather than fixed.

    Service->MessageLock protects that service's FIFO; Context->OutgoingLock
    protects the outgoing FIFO.  The queue-depth checks read the counters
    without the lock, as the original does.

Environment:

    Kernel mode.  Control requests arrive at IRQL <= DISPATCH_LEVEL from a
    non-power-managed parallel queue.

--*/

#include "broker_driver.h"

PBROKER_SERVICE
FindServiceEntryById(
    _In_ PBROKER_CONTROL_CONTEXT Context,
    _In_ UCHAR Id
    )

/*++

Routine Description:

    Finds a registered service by ID (original 004014b8).

Arguments:

    Context - Control device context.

    Id - Service ID.

Return Value:

    The service, or NULL.  The pointer is borrowed: the list lock is already
    released when it is returned.

IRQL:

    <= DISPATCH_LEVEL.

--*/

{
    PLIST_ENTRY Entry;
    PBROKER_SERVICE Service = NULL;
    KIRQL Irql;

    KeAcquireSpinLock(&Context->ServiceLock, &Irql);

    for (Entry = Context->Services.Flink; Entry != &Context->Services; Entry = Entry->Flink)
    {
        PBROKER_SERVICE Candidate = CONTAINING_RECORD(Entry, BROKER_SERVICE, Link);

        if (Candidate->Id == Id)
        {
            Service = Candidate;
            break;
        }
    }

    KeReleaseSpinLock(&Context->ServiceLock, Irql);

    return Service;
}

VOID
FreeServiceEntry(
    _In_opt_ PBROKER_SERVICE Service
    )

/*++

Routine Description:

    Releases a service that is no longer linked (original 00401550): drops
    the event reference and frees every queued message and the entry.

Arguments:

    Service - Unlinked service.  NULL is traced and ignored, as in the
        original.

IRQL:

    <= DISPATCH_LEVEL.  DestroyContext calls this with the service list lock
    held.

--*/

{
    if (Service == NULL)
    {
        BrokerTraceError("<%s>Invalid service entry", "FreeServiceEntry");
        return;
    }

    BrokerTraceInformation("<%s>", "FreeServiceEntry");

    ObDereferenceObject(Service->Event);

    while (!IsListEmpty(&Service->Messages))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&Service->Messages);

        ExFreePoolWithTag(CONTAINING_RECORD(Entry, BROKER_MESSAGE, Link), BROKER_POOL_TAG);
    }

    ExFreePoolWithTag(Service, BROKER_POOL_TAG);
}

VOID
RemoveServiceEntry(
    _In_ PBROKER_CONTROL_CONTEXT Context,
    _In_ PBROKER_SERVICE Service
    )

/*++

Routine Description:

    Unlinks and frees one service (original 004015b8).

Arguments:

    Context - Control device context.

    Service - Linked service.

IRQL:

    <= DISPATCH_LEVEL.

--*/

{
    KIRQL Irql;
    UCHAR Id = Service->Id;

    BrokerTraceInformation("<%s>", "RemoveServiceEntry");

    KeAcquireSpinLock(&Context->ServiceLock, &Irql);
    RemoveEntryList(&Service->Link);
    KeReleaseSpinLock(&Context->ServiceLock, Irql);

    FreeServiceEntry(Service);

    BrokerTraceInformation("<%s>Removed existing service: %d", "RemoveServiceEntry", (ULONG)Id);
}

VOID
OnControlDeviceDestroy(
    _In_ WDFOBJECT Object
    )

/*++

Routine Description:

    EvtDestroyCallback of the control device (original 00402388, with
    DestroyContext 00401628 inlined).  Frees every service and every
    undelivered outgoing message.

Arguments:

    Object - Control device.

IRQL:

    PASSIVE_LEVEL.

--*/

{
    PBROKER_CONTROL_CONTEXT Context = BrokerGetControlContext(Object);
    KIRQL Irql;

    BrokerTraceInformation("<%s>", "OnControlDeviceDestroy");
    BrokerTraceInformation("<%s>", "DestroyContext");

    //
    // The original frees each service while holding the list lock.
    //

    KeAcquireSpinLock(&Context->ServiceLock, &Irql);

    while (!IsListEmpty(&Context->Services))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&Context->Services);

        FreeServiceEntry(CONTAINING_RECORD(Entry, BROKER_SERVICE, Link));
    }

    KeReleaseSpinLock(&Context->ServiceLock, Irql);

    KeAcquireSpinLock(&Context->OutgoingLock, &Irql);

    while (!IsListEmpty(&Context->Outgoing))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&Context->Outgoing);

        ExFreePoolWithTag(CONTAINING_RECORD(Entry, BROKER_MESSAGE, Link), BROKER_POOL_TAG);
    }

    KeReleaseSpinLock(&Context->OutgoingLock, Irql);
}

VOID
OnDeviceFileCreate(
    _In_ WDFDEVICE Device,
    _In_ WDFREQUEST Request,
    _In_ WDFFILEOBJECT FileObject
    )

/*++

Routine Description:

    EvtDeviceFileCreate of the control device (original 004023cc).  Every
    open succeeds; access is limited by the device SDDL.

--*/

{
    UNREFERENCED_PARAMETER(Device);

    BrokerTraceInformation("<%s>File: 0x%p", "OnDeviceFileCreate", FileObject);

    WdfRequestComplete(Request, STATUS_SUCCESS);
}

VOID
OnFileClose(
    _In_ WDFFILEOBJECT FileObject
    )

/*++

Routine Description:

    EvtFileClose of the control device (original 00402404, with
    RemoveServices inlined).  Removes every service the file object
    registered.

Arguments:

    FileObject - Closing file object.

IRQL:

    PASSIVE_LEVEL.

--*/

{
    PBROKER_CONTROL_CONTEXT Context = BrokerGetControlContext(WdfFileObjectGetDevice(FileObject));
    PBROKER_SERVICE Service;
    PLIST_ENTRY Entry;
    KIRQL Irql;

    BrokerTraceInformation("<%s>File: 0x%p", "OnFileClose", FileObject);
    BrokerTraceInformation("<%s>Owner: 0x%p", "RemoveServices", FileObject);

    //
    // Repeatedly find the first owned service (original 00401504) and
    // remove it, until none remain.
    //

    for (;;)
    {
        Service = NULL;

        KeAcquireSpinLock(&Context->ServiceLock, &Irql);

        for (Entry = Context->Services.Flink; Entry != &Context->Services; Entry = Entry->Flink)
        {
            PBROKER_SERVICE Candidate = CONTAINING_RECORD(Entry, BROKER_SERVICE, Link);

            if (Candidate->Owner == FileObject)
            {
                Service = Candidate;
                break;
            }
        }

        KeReleaseSpinLock(&Context->ServiceLock, Irql);

        if (Service == NULL)
        {
            break;
        }

        RemoveServiceEntry(Context, Service);
    }
}

static NTSTATUS
RegisterService(
    _In_ PBROKER_CONTROL_CONTEXT Context,
    _In_ WDFREQUEST Request,
    _In_ size_t InputLength
    )

/*++

Routine Description:

    BROKER_IOCTL_REGISTER (original 004017b4).  References the caller's
    event and adds a service owned by the request's file object.

Arguments:

    Context - Control device context.

    Request - Control request.

    InputLength - Input buffer length.

Return Value:

    STATUS_SUCCESS, STATUS_BUFFER_TOO_SMALL, STATUS_INVALID_PARAMETER (bad
    ID or event, unmappable event, duplicate ID) or
    STATUS_INSUFFICIENT_RESOURCES.

Notes:

    The event is referenced before the duplicate check and allocation; the
    original does not dereference it when either fails, and neither does
    this routine.  The entry is linked before its FIFO, lock and event are
    initialized, also as in the original.

--*/

{
    PUCHAR Input;
    PBROKER_SERVICE Service;
    PKEVENT Event = NULL;
    BROKER_REGISTRATION Registration;
    KIRQL Irql;
    NTSTATUS Status;

    BrokerTraceInformation("<%s>", "RegisterService");

    if (InputLength < BROKER_REGISTRATION_SIZE)
    {
        BrokerTraceError("<%s>Input buffer too small: %d", "RegisterService", (ULONG)InputLength);
        return STATUS_BUFFER_TOO_SMALL;
    }

    Status = WdfRequestRetrieveInputBuffer(Request, BROKER_REGISTRATION_SIZE, (PVOID *)&Input, NULL);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>WdfRequestRetrieveInputBuffer failed: 0x%x", "RegisterService",
                         (ULONG)Status);
        return Status;
    }

    if (BrokerDecodeRegistration(Input, InputLength, &Registration) != BrokerWireSuccess)
    {
        ULONGLONG WireEvent;

        RtlCopyMemory(&WireEvent, Input + 1, sizeof(WireEvent));
        BrokerTraceError("<%s>Invalid parameters: event: 0x%llx, id: %d",
                         "RegisterService", WireEvent, (ULONG)Input[0]);
        return STATUS_INVALID_PARAMETER;
    }

    //
    // The nine-byte registration checks all eight event bytes but the ARMNT
    // original passes only the low 32 bits as its HANDLE.  Sign extension
    // follows the documented Windows 32/64-bit handle interchange rule.
    //

    Status = ObReferenceObjectByHandle(
        LongToHandle((LONG)Registration.EventHandleLow),
        EVENT_MODIFY_STATE,
        *ExEventObjectType,
        UserMode,
        (PVOID *)&Event,
        NULL
        );

    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>Failed to map the service event: 0x%x", "RegisterService",
                         (ULONG)Status);
        return STATUS_INVALID_PARAMETER;
    }

    Service = FindServiceEntryById(Context, Registration.ClientId);
    if (Service != NULL)
    {
        BrokerTraceError("<%s>Service with id: %d already registered by 0x%p",
                         "RegisterService", (ULONG)Registration.ClientId, Service->Owner);
        return STATUS_INVALID_PARAMETER;
    }

    Service = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Service), BROKER_POOL_TAG);
    if (Service == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Service, sizeof(*Service));
    Service->Id = Registration.ClientId;
    Service->Owner = WdfRequestGetFileObject(Request);

    KeAcquireSpinLock(&Context->ServiceLock, &Irql);
    InsertTailList(&Context->Services, &Service->Link);
    KeReleaseSpinLock(&Context->ServiceLock, Irql);

    InitializeListHead(&Service->Messages);
    KeInitializeSpinLock(&Service->MessageLock);
    Service->Event = Event;

    BrokerTraceInformation("<%s>Registered service: %d successfully",
                           "RegisterService", (ULONG)Service->Id);

    return STATUS_SUCCESS;
}

static NTSTATUS
GetOwnedServiceEntry(
    _In_ PBROKER_CONTROL_CONTEXT Context,
    _In_ WDFREQUEST Request,
    _In_ UCHAR Id,
    _Out_ PBROKER_SERVICE *Service
    )

/*++

Routine Description:

    Looks up a service and checks that the request's file object owns it.
    The original repeats this inline in each IOCTL handler.

Return Value:

    STATUS_SUCCESS, or STATUS_INVALID_PARAMETER with *Service NULL (unknown
    ID) or set to the service (different owner) so the caller can choose
    the original diagnostic.

--*/

{
    *Service = FindServiceEntryById(Context, Id);

    if (*Service == NULL || (*Service)->Owner != WdfRequestGetFileObject(Request))
    {
        return STATUS_INVALID_PARAMETER;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS
RemoveService(
    _In_ PBROKER_CONTROL_CONTEXT Context,
    _In_ WDFREQUEST Request,
    _In_ size_t InputLength
    )

/*++

Routine Description:

    BROKER_IOCTL_UNREGISTER (original 004019b4).

Return Value:

    STATUS_SUCCESS, STATUS_BUFFER_TOO_SMALL or STATUS_INVALID_PARAMETER.

--*/

{
    PUCHAR Input;
    PBROKER_SERVICE Service;
    NTSTATUS Status;

    BrokerTraceInformation("<%s>", "RemoveService");
    BrokerTraceInformation("<%s>Input length: %d", "RemoveService", (ULONG)InputLength);

    if (InputLength == 0)
    {
        BrokerTraceError("<%s>Input buffer too small: %d", "RemoveService", (ULONG)InputLength);
        return STATUS_BUFFER_TOO_SMALL;
    }

    Status = WdfRequestRetrieveInputBuffer(Request, 1, (PVOID *)&Input, NULL);
    if (NT_SUCCESS(Status))
    {
        Status = GetOwnedServiceEntry(Context, Request, *Input, &Service);
        if (NT_SUCCESS(Status))
        {
            RemoveServiceEntry(Context, Service);
            BrokerTraceInformation("<%s>Service %d has been removed successfully",
                                   "RemoveService", (ULONG)*Input);
        }
        else if (Service == NULL)
        {
            BrokerTraceError("<%s>Can't find service: %d", "RemoveService", (ULONG)*Input);
        }
        else
        {
            BrokerTraceError("<%s>Service owner: 0x%p is different than the request's owner: 0x%p",
                             "RemoveService", Service->Owner, WdfRequestGetFileObject(Request));
        }
    }
    else
    {
        BrokerTraceError("<%s>WdfRequestRetrieveInputBuffer failed: 0x%x",
                         "RemoveService", (ULONG)Status);
    }

    return Status;
}

static NTSTATUS
ReadMessage(
    _In_ PBROKER_CONTROL_CONTEXT Context,
    _In_ WDFREQUEST Request,
    _In_ size_t InputLength,
    _In_ size_t OutputLength
    )

/*++

Routine Description:

    BROKER_IOCTL_RECEIVE (original 00401ae4).  Dequeues the oldest incoming
    message of an owned service and returns its payload.

Return Value:

    STATUS_SUCCESS (information = payload length), STATUS_NO_MORE_ENTRIES,
    STATUS_BUFFER_TOO_SMALL or STATUS_INVALID_PARAMETER.

Notes:

    The message is removed before the output length is checked; a short
    output buffer discards it, as in the original.

--*/

{
    PUCHAR Input;
    PUCHAR Output;
    PBROKER_SERVICE Service;
    PBROKER_MESSAGE Message;
    PLIST_ENTRY Entry;
    USHORT Length;
    KIRQL Irql;
    NTSTATUS Status;

    if (InputLength == 0)
    {
        BrokerTraceError("<%s>Input buffer too small: %d", "ReadMessage", (ULONG)InputLength);
        return STATUS_BUFFER_TOO_SMALL;
    }

    Status = WdfRequestRetrieveInputBuffer(Request, 1, (PVOID *)&Input, NULL);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>WdfRequestRetrieveInputBuffer failed: 0x%x",
                         "ReadMessage", (ULONG)Status);
        return Status;
    }

    Status = GetOwnedServiceEntry(Context, Request, *Input, &Service);
    if (!NT_SUCCESS(Status))
    {
        if (Service == NULL)
        {
            BrokerTraceError("<%s>Can't find service: %d", "ReadMessage", (ULONG)*Input);
        }
        else
        {
            BrokerTraceError("<%s>Service owner: 0x%p is different than the request's owner: 0x%p",
                             "ReadMessage", Service->Owner, WdfRequestGetFileObject(Request));
        }

        return Status;
    }

    KeAcquireSpinLock(&Service->MessageLock, &Irql);

    if (IsListEmpty(&Service->Messages))
    {
        KeReleaseSpinLock(&Service->MessageLock, Irql);
        BrokerTraceInformation("<%s>No report in the queue for service: %d",
                               "ReadMessage", (ULONG)*Input);
        return STATUS_NO_MORE_ENTRIES;
    }

    Entry = RemoveHeadList(&Service->Messages);
    --Service->MessageCount;

    KeReleaseSpinLock(&Service->MessageLock, Irql);

    BrokerTraceInformation("<%s>Dequeued message in service: %d, total reports: %d",
                           "ReadMessage", (ULONG)*Input, (ULONG)Service->MessageCount);

    Message = CONTAINING_RECORD(Entry, BROKER_MESSAGE, Link);
    Length = (USHORT)(Message->Report[2] | ((USHORT)Message->Report[3] << 8));

    if (OutputLength < Length)
    {
        BrokerTraceError("<%s>Output buffer too small: %d, message length: %d",
                         "ReadMessage", (ULONG)OutputLength, (ULONG)Length);
        Status = STATUS_BUFFER_TOO_SMALL;
    }
    else
    {
        Status = WdfRequestRetrieveOutputBuffer(Request, Length, (PVOID *)&Output, NULL);
        if (NT_SUCCESS(Status))
        {
            RtlCopyMemory(Output, Message->Report + BROKER_REPORT_HEADER_SIZE, Length);
            WdfRequestSetInformation(Request, Length);
        }
        else
        {
            BrokerTraceError("<%s>WdfRequestRetrieveOutputBuffer failed: 0x%x",
                             "ReadMessage", (ULONG)Status);
        }
    }

    ExFreePoolWithTag(Message, BROKER_POOL_TAG);

    return Status;
}

static NTSTATUS
WriteMessage(
    _In_ PBROKER_CONTROL_CONTEXT Context,
    _In_ WDFREQUEST Request,
    _In_ size_t InputLength
    )

/*++

Routine Description:

    BROKER_IOCTL_SEND (original 00401ccc).  Wraps an owned service's
    payload in the smallest fitting input report, queues it and schedules
    the delivery work item.

Return Value:

    STATUS_SUCCESS, STATUS_BUFFER_TOO_SMALL, STATUS_BUFFER_OVERFLOW (report
    larger than 4097 bytes), STATUS_TOO_MANY_NODES (64 queued),
    STATUS_INVALID_PARAMETER or STATUS_INSUFFICIENT_RESOURCES.

--*/

{
    PUCHAR Input;
    PBROKER_SERVICE Service;
    PBROKER_MESSAGE Message;
    BROKER_OUTGOING_PACKET Packet;
    BROKER_WIRE_RESULT Result;
    KIRQL Irql;
    NTSTATUS Status;
    size_t Bytes;

    if (InputLength < BROKER_CLIENT_HEADER_SIZE)
    {
        BrokerTraceError("<%s>Input buffer too small: %d", "WriteMessage", (ULONG)InputLength);
        return STATUS_BUFFER_TOO_SMALL;
    }

    Status = WdfRequestRetrieveInputBuffer(Request, BROKER_CLIENT_HEADER_SIZE, (PVOID *)&Input, NULL);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>WdfRequestRetrieveInputBuffer failed: 0x%x",
                         "WriteMessage", (ULONG)Status);
        return Status;
    }

    Status = GetOwnedServiceEntry(Context, Request, *Input, &Service);
    if (!NT_SUCCESS(Status))
    {
        if (Service == NULL)
        {
            BrokerTraceError("<%s>Invalid service id: %d", "WriteMessage", (ULONG)*Input);
        }
        else
        {
            BrokerTraceError("<%s>Service owner: 0x%p is different than the request's owner: 0x%p",
                             "WriteMessage", Service->Owner, WdfRequestGetFileObject(Request));
        }

        return Status;
    }

    if (Context->OutgoingCount >= BROKER_MAX_QUEUED_MESSAGES)
    {
        BrokerTraceError("<%s>Ignoring message, maximum report count reached", "WriteMessage");
        return STATUS_TOO_MANY_NODES;
    }

    //
    // The report-size check precedes the payload-length check.
    //

    Result = BrokerDecodeOutgoing(Input, InputLength, &Packet);
    if (Result == BrokerWireBufferOverflow)
    {
        ULONG ReportSize = (ULONG)Input[1] + ((ULONG)Input[2] << 8) + BROKER_REPORT_HEADER_SIZE;

        BrokerTraceError("<%s>Report size is too big: %d maximum: %d",
                         "WriteMessage", ReportSize, BROKER_REPORT_SIZE_MAXIMUM);
        return STATUS_BUFFER_OVERFLOW;
    }

    if (Result != BrokerWireSuccess)
    {
        ULONG Expected = (ULONG)Input[1] + ((ULONG)Input[2] << 8) + BROKER_CLIENT_HEADER_SIZE;

        BrokerTraceError("<%s>Input buffer too small: %d expected: %d",
                         "WriteMessage", (ULONG)InputLength, Expected);
        return STATUS_BUFFER_TOO_SMALL;
    }

    //
    // Report = ReportId followed by the service's header and payload.  The
    // native LIST_ENTRY size affects only the allocation, not the report.
    //

    Bytes = FIELD_OFFSET(BROKER_MESSAGE, Report) + Packet.ClientPacketLength + 1;

    Message = ExAllocatePoolWithTag(NonPagedPoolNx, Bytes, BROKER_POOL_TAG);
    if (Message == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Message, Bytes);
    Message->Report[0] = Packet.ReportId;
    RtlCopyMemory(Message->Report + 1, Input, Packet.ClientPacketLength);

    KeAcquireSpinLock(&Context->OutgoingLock, &Irql);
    InsertTailList(&Context->Outgoing, &Message->Link);
    ++Context->OutgoingCount;
    KeReleaseSpinLock(&Context->OutgoingLock, Irql);

    BrokerTraceInformation("<%s>Creating work item to deliver hid report, service: %d total reports: %d",
                           "WriteMessage", (ULONG)*Input, (ULONG)Context->OutgoingCount);

    WdfWorkItemEnqueue(Context->WorkItem);

    return STATUS_SUCCESS;
}

VOID
OnDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
    )

/*++

Routine Description:

    EvtIoDeviceControl of the control device's parallel default queue
    (original 00403000).  Every request is completed here.

--*/

{
    PBROKER_CONTROL_CONTEXT Context = BrokerGetControlContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS Status;

    switch (IoControlCode)
    {
    case BROKER_IOCTL_REGISTER:
        Status = RegisterService(Context, Request, InputBufferLength);
        break;

    case BROKER_IOCTL_UNREGISTER:
        Status = RemoveService(Context, Request, InputBufferLength);
        break;

    case BROKER_IOCTL_RECEIVE:
        Status = ReadMessage(Context, Request, InputBufferLength, OutputBufferLength);
        break;

    case BROKER_IOCTL_SEND:
        Status = WriteMessage(Context, Request, InputBufferLength);
        break;

    default:
        BrokerTraceError("<%s>Invalid code: 0x%x", "OnDeviceControl", IoControlCode);
        Status = STATUS_NOT_SUPPORTED;
        break;
    }

    WdfRequestComplete(Request, Status);
}

VOID
EnqueueMessage(
    _In_ PBROKER_CONTROL_CONTEXT Context,
    _In_ const UCHAR *Report
    )

/*++

Routine Description:

    Queues a validated host -> service feature report to its service and
    signals the service's event (original 004016cc).  Reports for unknown
    services, reports beyond the 64-message limit and allocation failures
    are dropped.

Arguments:

    Context - Control device context.

    Report - Validated report (ReportId, ServiceId, length, payload).

IRQL:

    <= DISPATCH_LEVEL.

--*/

{
    PBROKER_SERVICE Service = FindServiceEntryById(Context, Report[1]);
    PBROKER_MESSAGE Message;
    USHORT Length;
    size_t Bytes;
    KIRQL Irql;

    BrokerTraceInformation("<%s>", "EnqueueMessage");

    if (Service == NULL || Service->MessageCount >= BROKER_MAX_QUEUED_MESSAGES)
    {
        if (Service == NULL)
        {
            BrokerTraceError("<%s>Ignoring report with invalid service: %d",
                             "EnqueueMessage", (ULONG)Report[1]);
        }
        else
        {
            BrokerTraceError("<%s>Ignoring report, maximum report count reached", "EnqueueMessage");
        }

        return;
    }

    Length = (USHORT)(Report[2] | ((USHORT)Report[3] << 8));
    Bytes = FIELD_OFFSET(BROKER_MESSAGE, Report) + BROKER_REPORT_HEADER_SIZE + Length;

    Message = ExAllocatePoolWithTag(NonPagedPoolNx, Bytes, BROKER_POOL_TAG);
    if (Message == NULL)
    {
        return;
    }

    RtlZeroMemory(Message, Bytes);
    RtlCopyMemory(Message->Report, Report, BROKER_REPORT_HEADER_SIZE + Length);

    KeAcquireSpinLock(&Service->MessageLock, &Irql);
    InsertTailList(&Service->Messages, &Message->Link);
    ++Service->MessageCount;
    KeReleaseSpinLock(&Service->MessageLock, Irql);

    BrokerTraceInformation("<%s>Enqueued message in service: %d, total reports: %d",
                           "EnqueueMessage", (ULONG)Service->Id, (ULONG)Service->MessageCount);

    KeSetEvent(Service->Event, IO_NO_INCREMENT, FALSE);
}
