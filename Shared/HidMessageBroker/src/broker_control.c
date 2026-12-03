#include "broker_driver.h"

PBROKER_CLIENT
BrokerFindClientById(
    PBROKER_CONTROL_CONTEXT Context,
    UCHAR Id
    )
{
    PLIST_ENTRY Entry;
    PBROKER_CLIENT Client = NULL;
    KIRQL Irql;

    KeAcquireSpinLock(&Context->ClientLock, &Irql);
    for (Entry = Context->Clients.Flink; Entry != &Context->Clients; Entry = Entry->Flink)
    {
        PBROKER_CLIENT Candidate = CONTAINING_RECORD(Entry, BROKER_CLIENT, Link);
        if (Candidate->Id == Id)
        {
            Client = Candidate;
            break;
        }
    }
    /* The original returns a borrowed pointer after dropping the list lock. */
    KeReleaseSpinLock(&Context->ClientLock, Irql);
    return Client;
}

VOID
BrokerDestroyClient(
    PBROKER_CLIENT Client
    )
{
    BrokerTraceInformation("<%s>", "FreeServiceEntry");
    ObDereferenceObject(Client->Event);
    while (!IsListEmpty(&Client->Messages))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&Client->Messages);
        ExFreePoolWithTag(CONTAINING_RECORD(Entry, BROKER_MESSAGE, Link), BROKER_POOL_TAG);
    }
    ExFreePoolWithTag(Client, BROKER_POOL_TAG);
}

VOID
BrokerRemoveClient(
    PBROKER_CONTROL_CONTEXT Context,
    PBROKER_CLIENT Client
    )
{
    KIRQL Irql;
    UCHAR Id = Client->Id;

    BrokerTraceInformation("<%s>", "RemoveServiceEntry");
    KeAcquireSpinLock(&Context->ClientLock, &Irql);
    RemoveEntryList(&Client->Link);
    KeReleaseSpinLock(&Context->ClientLock, Irql);
    BrokerDestroyClient(Client);
    BrokerTraceInformation("<%s>Removed existing service: %d", "RemoveServiceEntry", (ULONG)Id);
}

VOID
BrokerEvtControlCleanup(
    WDFOBJECT Object
    )
{
    PBROKER_CONTROL_CONTEXT Context = BrokerGetControlContext(Object);
    KIRQL Irql;

    BrokerTraceInformation("<%s>", "OnControlDeviceDestroy");
    BrokerTraceInformation("<%s>", "DestroyContext");
    KeAcquireSpinLock(&Context->ClientLock, &Irql);
    while (!IsListEmpty(&Context->Clients))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&Context->Clients);
        BrokerDestroyClient(CONTAINING_RECORD(Entry, BROKER_CLIENT, Link));
    }
    KeReleaseSpinLock(&Context->ClientLock, Irql);
    KeAcquireSpinLock(&Context->OutgoingLock, &Irql);
    while (!IsListEmpty(&Context->Outgoing))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&Context->Outgoing);
        ExFreePoolWithTag(CONTAINING_RECORD(Entry, BROKER_MESSAGE, Link), BROKER_POOL_TAG);
    }
    KeReleaseSpinLock(&Context->OutgoingLock, Irql);
}

VOID
BrokerEvtFileCreate(
    WDFDEVICE Device,
    WDFREQUEST Request,
    WDFFILEOBJECT FileObject
    )
{
    UNREFERENCED_PARAMETER(Device);
    BrokerTraceInformation("<%s>File: 0x%p", "OnDeviceFileCreate", FileObject);
    WdfRequestComplete(Request, STATUS_SUCCESS);
}

VOID
BrokerEvtFileCleanup(
    WDFFILEOBJECT FileObject
    )
{
    PBROKER_CONTROL_CONTEXT Context = BrokerGetControlContext(WdfFileObjectGetDevice(FileObject));
    PBROKER_CLIENT Client;
    PLIST_ENTRY Entry;
    KIRQL Irql;

    BrokerTraceInformation("<%s>File: 0x%p", "OnFileClose", FileObject);
    BrokerTraceInformation("<%s>Owner: 0x%p", "RemoveServices", FileObject);
    for (;;)
    {
        Client = NULL;
        KeAcquireSpinLock(&Context->ClientLock, &Irql);
        for (Entry = Context->Clients.Flink; Entry != &Context->Clients; Entry = Entry->Flink)
        {
            PBROKER_CLIENT Candidate = CONTAINING_RECORD(Entry, BROKER_CLIENT, Link);
            if (Candidate->File == FileObject)
            {
                Client = Candidate;
                break;
            }
        }
        KeReleaseSpinLock(&Context->ClientLock, Irql);
        if (Client == NULL)
        {
            break;
        }
        BrokerRemoveClient(Context, Client);
    }
}

static NTSTATUS
BrokerRegister(
    PBROKER_CONTROL_CONTEXT Context,
    WDFREQUEST Request,
    size_t InputLength
    )
{
    PUCHAR Input;
    PBROKER_CLIENT Client;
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
    /*
     * The nine-byte registration checks all eight event bytes but projects the
     * low 32 bits to the original ARMNT HANDLE.  Sign-extension follows the
     * documented Windows 32/64-bit handle interchange convention.
     */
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
    /* The original retains this reference on duplicate or allocation failure. */
    Client = BrokerFindClientById(Context, Registration.ClientId);
    if (Client != NULL)
    {
        BrokerTraceError("<%s>Service with id: %d already registered by 0x%p",
                         "RegisterService", (ULONG)Registration.ClientId, Client->File);
        return STATUS_INVALID_PARAMETER;
    }
    Client = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*Client), BROKER_POOL_TAG);
    if (Client == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Client, sizeof(*Client));
    Client->Id = Registration.ClientId;
    Client->File = WdfRequestGetFileObject(Request);
    KeAcquireSpinLock(&Context->ClientLock, &Irql);
    InsertTailList(&Context->Clients, &Client->Link);
    KeReleaseSpinLock(&Context->ClientLock, Irql);
    InitializeListHead(&Client->Messages);
    KeInitializeSpinLock(&Client->MessageLock);
    Client->Event = Event;
    BrokerTraceInformation("<%s>Registered service: %d successfully",
                           "RegisterService", (ULONG)Client->Id);
    return STATUS_SUCCESS;
}

static NTSTATUS
BrokerGetOwnedClient(
    PBROKER_CONTROL_CONTEXT Context,
    WDFREQUEST Request,
    UCHAR Id,
    PBROKER_CLIENT *Client
    )
{
    *Client = BrokerFindClientById(Context, Id);
    if (*Client == NULL || (*Client)->File != WdfRequestGetFileObject(Request))
    {
        return STATUS_INVALID_PARAMETER;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
BrokerUnregister(
    PBROKER_CONTROL_CONTEXT Context,
    WDFREQUEST Request,
    size_t InputLength
    )
{
    PUCHAR Input;
    PBROKER_CLIENT Client;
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
        Status = BrokerGetOwnedClient(Context, Request, *Input, &Client);
        if (NT_SUCCESS(Status))
        {
            BrokerRemoveClient(Context, Client);
            BrokerTraceInformation("<%s>Service %d has been removed successfully",
                                   "RemoveService", (ULONG)*Input);
        }
        else if (Client == NULL)
        {
            BrokerTraceError("<%s>Can't find service: %d", "RemoveService", (ULONG)*Input);
        }
        else
        {
            BrokerTraceError("<%s>Service owner: 0x%p is different than the request's owner: 0x%p",
                             "RemoveService", Client->File, WdfRequestGetFileObject(Request));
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
BrokerReceive(
    PBROKER_CONTROL_CONTEXT Context,
    WDFREQUEST Request,
    size_t InputLength,
    size_t OutputLength
    )
{
    PUCHAR Input;
    PUCHAR Output;
    PBROKER_CLIENT Client;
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
    Status = BrokerGetOwnedClient(Context, Request, *Input, &Client);
    if (!NT_SUCCESS(Status))
    {
        if (Client == NULL)
        {
            BrokerTraceError("<%s>Can't find service: %d", "ReadMessage", (ULONG)*Input);
        }
        else
        {
            BrokerTraceError("<%s>Service owner: 0x%p is different than the request's owner: 0x%p",
                             "ReadMessage", Client->File, WdfRequestGetFileObject(Request));
        }
        return Status;
    }
    KeAcquireSpinLock(&Client->MessageLock, &Irql);
    if (IsListEmpty(&Client->Messages))
    {
        KeReleaseSpinLock(&Client->MessageLock, Irql);
        BrokerTraceInformation("<%s>No report in the queue for service: %d",
                               "ReadMessage", (ULONG)*Input);
        return STATUS_NO_MORE_ENTRIES;
    }
    /* Removal precedes output validation; a short output discards the message. */
    Entry = RemoveHeadList(&Client->Messages);
    --Client->MessageCount;
    KeReleaseSpinLock(&Client->MessageLock, Irql);
    BrokerTraceInformation("<%s>Dequeued message in service: %d, total reports: %d",
                           "ReadMessage", (ULONG)*Input, (ULONG)Client->MessageCount);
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
BrokerSend(
    PBROKER_CONTROL_CONTEXT Context,
    WDFREQUEST Request,
    size_t InputLength
    )
{
    PUCHAR Input;
    PBROKER_CLIENT Client;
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
    Status = BrokerGetOwnedClient(Context, Request, *Input, &Client);
    if (!NT_SUCCESS(Status))
    {
        if (Client == NULL)
        {
            BrokerTraceError("<%s>Invalid service id: %d", "WriteMessage", (ULONG)*Input);
        }
        else
        {
            BrokerTraceError("<%s>Service owner: 0x%p is different than the request's owner: 0x%p",
                             "WriteMessage", Client->File, WdfRequestGetFileObject(Request));
        }
        return Status;
    }
    if (Context->OutgoingCount >= BROKER_MAX_QUEUED_MESSAGES)
    {
        BrokerTraceError("<%s>Ignoring message, maximum report count reached", "WriteMessage");
        return STATUS_TOO_MANY_NODES;
    }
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
    /* Native LIST_ENTRY size affects allocation, not wire bytes or tier choice. */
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
BrokerEvtControlIoctl(
    WDFQUEUE Queue,
    WDFREQUEST Request,
    size_t OutputBufferLength,
    size_t InputBufferLength,
    ULONG IoControlCode
    )
{
    PBROKER_CONTROL_CONTEXT Context = BrokerGetControlContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS Status;

    switch (IoControlCode)
    {
    case BROKER_IOCTL_REGISTER:
        Status = BrokerRegister(Context, Request, InputBufferLength);
        break;
    case BROKER_IOCTL_UNREGISTER:
        Status = BrokerUnregister(Context, Request, InputBufferLength);
        break;
    case BROKER_IOCTL_RECEIVE:
        Status = BrokerReceive(Context, Request, InputBufferLength, OutputBufferLength);
        break;
    case BROKER_IOCTL_SEND:
        Status = BrokerSend(Context, Request, InputBufferLength);
        break;
    default:
        BrokerTraceError("<%s>Invalid code: 0x%x", "OnDeviceControl", IoControlCode);
        Status = STATUS_NOT_SUPPORTED;
        break;
    }
    WdfRequestComplete(Request, Status);
}

VOID
BrokerRouteIncoming(
    PBROKER_CONTROL_CONTEXT Context,
    const UCHAR *Report
    )
{
    PBROKER_CLIENT Client = BrokerFindClientById(Context, Report[1]);
    PBROKER_MESSAGE Message;
    USHORT Length;
    size_t Bytes;
    KIRQL Irql;

    BrokerTraceInformation("<%s>", "EnqueueMessage");
    if (Client == NULL || Client->MessageCount >= BROKER_MAX_QUEUED_MESSAGES)
    {
        if (Client == NULL)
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
    KeAcquireSpinLock(&Client->MessageLock, &Irql);
    InsertTailList(&Client->Messages, &Message->Link);
    ++Client->MessageCount;
    KeReleaseSpinLock(&Client->MessageLock, Irql);
    BrokerTraceInformation("<%s>Enqueued message in service: %d, total reports: %d",
                           "EnqueueMessage", (ULONG)Client->Id, (ULONG)Client->MessageCount);
    KeSetEvent(Client->Event, IO_NO_INCREMENT, FALSE);
}
