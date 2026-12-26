/*++

Module Name:

    broker_hid.c

Abstract:

    HID minidriver side: the internal IOCTLs that mshidkmdf forwards from the
    HID class driver, and the work item that turns queued service messages
    into completed IOCTL_HID_READ_REPORT requests.

Environment:

    Kernel mode.  Internal requests arrive at IRQL <= DISPATCH_LEVEL from a
    non-power-managed parallel queue; the work item runs at PASSIVE_LEVEL
    with automatic serialization.

--*/

#include "broker_driver.h"

//
// Sequence number of feature report 0x14 (original global at 0x4062d8).
// Shared by every broker device in the driver, as in the original.
//

static volatile SHORT FeatureSequence;

static NTSTATUS
GetTransferPacket(
    _In_ WDFREQUEST Request,
    _In_ size_t Length,
    _Out_ PHID_XFER_PACKET *Transfer
    )

/*++

Routine Description:

    Returns the HID_XFER_PACKET of a feature/write request.  HIDCLASS places
    it in Irp->UserBuffer.

Arguments:

    Request - Internal device control request.

    Length - The request length the original validates: the input length
        for set/write requests, the output length for get-feature requests.

    Transfer - Receives the transfer packet.

Return Value:

    STATUS_BUFFER_TOO_SMALL if Length is below the native packet size (the
    original checks its 12-byte ARMNT packet size), or
    STATUS_INVALID_DEVICE_REQUEST if there is no packet.

--*/

{
    PIRP Irp;

    if (Length < sizeof(HID_XFER_PACKET))
    {
        return STATUS_BUFFER_TOO_SMALL;
    }

    Irp = WdfRequestWdmGetIrp(Request);
    *Transfer = (PHID_XFER_PACKET)Irp->UserBuffer;

    if (*Transfer == NULL)
    {
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS
DhSetFeatureReport(
    _In_ PBROKER_HID_CONTEXT Hid,
    _In_ WDFREQUEST Request,
    _In_ size_t InputLength
    )

/*++

Routine Description:

    IOCTL_HID_SET_FEATURE, IOCTL_UMDF_HID_SET_FEATURE and
    IOCTL_HID_WRITE_REPORT (original 00402bd4).  Validates a host -> service
    report and queues it to its service.

Return Value:

    STATUS_SUCCESS (also when the message is dropped by EnqueueMessage),
    STATUS_BUFFER_TOO_SMALL, STATUS_BUFFER_OVERFLOW, STATUS_NOT_SUPPORTED,
    STATUS_INVALID_DEVICE_REQUEST, or STATUS_INVALID_PARAMETER for a NULL
    report buffer (a safety check the original lacks).

--*/

{
    PHID_XFER_PACKET Transfer;
    BROKER_INCOMING_PACKET Packet;
    BROKER_WIRE_RESULT Result;
    NTSTATUS Status;

    BrokerTraceInformation("<%s>", "DhSetFeatureReport");

    Status = GetTransferPacket(Request, InputLength, &Transfer);
    if (!NT_SUCCESS(Status))
    {
        if (Status == STATUS_BUFFER_TOO_SMALL)
        {
            BrokerTraceError("<%s>Input buffer too small: %d", "DhSetFeatureReport",
                             (ULONG)InputLength);
        }
        else
        {
            BrokerTraceError("<%s>No feature packet is available", "DhSetFeatureReport");
        }

        return Status;
    }

    if (Transfer->reportBuffer == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    Result = BrokerDecodeIncoming(Transfer->reportBuffer, Transfer->reportBufferLen, &Packet);

    //
    // The original logs the header as soon as it is known to be present.
    //

    if (Transfer->reportBufferLen > BROKER_REPORT_HEADER_SIZE)
    {
        BrokerTraceInformation("<%s>Got feature report for service: %d size: %d  report id : %u",
                               "DhSetFeatureReport", (ULONG)Transfer->reportBuffer[1],
                               Transfer->reportBufferLen, (ULONG)Transfer->reportBuffer[0]);
    }

    if (Result == BrokerWireBufferTooSmall)
    {
        BrokerTraceError("<%s>Buffer length %d is too small", "DhSetFeatureReport",
                         Transfer->reportBufferLen);
        return STATUS_BUFFER_TOO_SMALL;
    }

    if (Result == BrokerWireBufferOverflow)
    {
        ULONG Required = (ULONG)Transfer->reportBuffer[2] +
                         ((ULONG)Transfer->reportBuffer[3] << 8) +
                         BROKER_REPORT_HEADER_SIZE;

        BrokerTraceError("<%s>Invalid report size: %d, expected: %d",
                         "DhSetFeatureReport", Required, Transfer->reportBufferLen);
        return STATUS_BUFFER_OVERFLOW;
    }

    if (Result != BrokerWireSuccess)
    {
        BrokerTraceError("<%s>Invalid report id: %d", "DhSetFeatureReport",
                         (ULONG)Transfer->reportBuffer[0]);
        return STATUS_NOT_SUPPORTED;
    }

    EnqueueMessage(BrokerGetControlContext(Hid->ControlDevice), Transfer->reportBuffer);

    return STATUS_SUCCESS;
}

static NTSTATUS
DhGetFeatureReport(
    _In_ PBROKER_HID_CONTEXT Hid,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputLength
    )

/*++

Routine Description:

    IOCTL_HID_GET_FEATURE and IOCTL_UMDF_HID_GET_FEATURE (original
    00402a38).  Only feature report 0x14 is supported: it returns a 16-bit
    sequence number followed by up to 255 registered service IDs.

Return Value:

    STATUS_SUCCESS, STATUS_BUFFER_TOO_SMALL, STATUS_NOT_SUPPORTED (other
    report IDs; information is still set to 258, as in the original),
    STATUS_INVALID_DEVICE_REQUEST, or STATUS_INVALID_PARAMETER for a NULL
    report buffer (a safety check the original lacks).

--*/

{
    PHID_XFER_PACKET Transfer;
    PBROKER_CONTROL_CONTEXT Control;
    PLIST_ENTRY Entry;
    PUCHAR Buffer;
    USHORT Sequence;
    ULONG Index;
    KIRQL Irql;
    NTSTATUS Status;

    BrokerTraceInformation("<%s>", "DhGetFeatureReport");

    Status = GetTransferPacket(Request, OutputLength, &Transfer);
    if (!NT_SUCCESS(Status))
    {
        if (Status == STATUS_BUFFER_TOO_SMALL)
        {
            BrokerTraceError("<%s>Output buffer too small: %d", "DhGetFeatureReport",
                             (ULONG)OutputLength);
        }
        else
        {
            BrokerTraceError("<%s>No feature packet is available", "DhGetFeatureReport");
        }

        return Status;
    }

    Buffer = Transfer->reportBuffer;
    if (Buffer == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (Buffer[0] != BROKER_REPORT_ID_CLIENT_LIST)
    {
        WdfRequestSetInformation(Request, BROKER_FEATURE_REPORT_SIZE);
        return STATUS_NOT_SUPPORTED;
    }

    if (Transfer->reportBufferLen < BROKER_FEATURE_REPORT_SIZE)
    {
        BrokerTraceError("<%s>Buffer length %d is too small", "DhGetFeatureReport",
                         Transfer->reportBufferLen);
        return STATUS_BUFFER_TOO_SMALL;
    }

    RtlZeroMemory(Buffer, BROKER_FEATURE_REPORT_SIZE);
    Buffer[0] = BROKER_REPORT_ID_CLIENT_LIST;

    //
    // The sequence wraps from 0xFFFF to 1: 0 is never reported.
    //

    (VOID)InterlockedCompareExchange16(&FeatureSequence, 0, (SHORT)-1);
    Sequence = (USHORT)InterlockedIncrement16(&FeatureSequence);
    Buffer[1] = (UCHAR)Sequence;
    Buffer[2] = (UCHAR)(Sequence >> 8);

    Control = BrokerGetControlContext(Hid->ControlDevice);

    KeAcquireSpinLock(&Control->ServiceLock, &Irql);

    Index = 0;
    for (Entry = Control->Services.Flink;
         Entry != &Control->Services && Index < BROKER_CLIENT_LIST_MAXIMUM;
         Entry = Entry->Flink)
    {
        PBROKER_SERVICE Service = CONTAINING_RECORD(Entry, BROKER_SERVICE, Link);

        Buffer[BROKER_CLIENT_LIST_HEADER_SIZE + Index++] = Service->Id;
    }

    KeReleaseSpinLock(&Control->ServiceLock, Irql);

    WdfRequestSetInformation(Request, BROKER_FEATURE_REPORT_SIZE);

    return STATUS_SUCCESS;
}

static NTSTATUS
DhGetString(
    _In_ WDFREQUEST Request
    )

/*++

Routine Description:

    IOCTL_HID_GET_STRING (original 004028f8).  The string ID is in the low
    16 bits of Type3InputBuffer; the string, including its terminator, is
    written to Irp->UserBuffer.

Return Value:

    STATUS_SUCCESS, STATUS_INVALID_PARAMETER (unknown ID, or a NULL user
    buffer, a safety check the original lacks) or STATUS_BUFFER_TOO_SMALL.

--*/

{
    PIRP Irp = WdfRequestWdmGetIrp(Request);
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG Id = (ULONG)((ULONG_PTR)Stack->Parameters.DeviceIoControl.Type3InputBuffer & 0xffff);
    PCWSTR String;
    size_t Length;

    switch (Id)
    {
    case HID_STRING_ID_IMANUFACTURER:
        String = L"Nokia";
        Length = sizeof(L"Nokia");
        break;

    case HID_STRING_ID_IPRODUCT:
        String = L"HidMessageBroker";
        Length = sizeof(L"HidMessageBroker");
        break;

    case HID_STRING_ID_ISERIALNUMBER:
        String = L"1";
        Length = sizeof(L"1");
        break;

    default:
        BrokerTraceError("<%s>Error getting device string: 0x%x", "DhGetString",
                         (ULONG)STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }

    if (Stack->Parameters.DeviceIoControl.OutputBufferLength < Length)
    {
        BrokerTraceError("<%s>Error getting device string: 0x%x", "DhGetString",
                         (ULONG)STATUS_BUFFER_TOO_SMALL);
        return STATUS_BUFFER_TOO_SMALL;
    }

    if (Irp->UserBuffer == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    RtlCopyMemory(Irp->UserBuffer, String, Length);
    WdfRequestSetInformation(Request, Length);

    return STATUS_SUCCESS;
}

VOID
OnInternalDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
    )

/*++

Routine Description:

    EvtIoInternalDeviceControl of the HID device's parallel default queue
    (original 00402e4c).  Descriptor (DhGetHidDescriptor,
    DhGetReportDescriptor) and attribute (DhGetDeviceAttributes, 00402994)
    requests are handled inline.  IOCTL_HID_READ_REPORT is forwarded to the
    manual queue (DhReadReport, 00402850) and not completed here; every
    other request, including IOCTL_HID_ACTIVATE_DEVICE, is completed here.

--*/

{
    PBROKER_HID_CONTEXT Hid = BrokerGetHidContext(WdfIoQueueGetDevice(Queue));
    PBROKER_CONTROL_CONTEXT Control = BrokerGetControlContext(Hid->ControlDevice);
    PHID_DEVICE_ATTRIBUTES Attributes;
    WDFMEMORY Memory;
    NTSTATUS Status;

    switch (IoControlCode)
    {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        Status = WdfRequestRetrieveOutputMemory(Request, &Memory);
        if (NT_SUCCESS(Status))
        {
            const UCHAR *Descriptor = IoControlCode == IOCTL_HID_GET_DEVICE_DESCRIPTOR ?
                                      BrokerHidDescriptor : BrokerReportDescriptor;
            size_t Length = IoControlCode == IOCTL_HID_GET_DEVICE_DESCRIPTOR ?
                            sizeof(BrokerHidDescriptor) : sizeof(BrokerReportDescriptor);

            Status = WdfMemoryCopyFromBuffer(Memory, 0, (PVOID)Descriptor, Length);
            if (NT_SUCCESS(Status))
            {
                WdfRequestSetInformation(Request, Length);
            }
            else if (IoControlCode == IOCTL_HID_GET_DEVICE_DESCRIPTOR)
            {
                BrokerTraceError("<%s>Error copying HID descriptor to request memory: 0x%x",
                                 "DhGetHidDescriptor", (ULONG)Status);
            }
            else
            {
                BrokerTraceError("<%s>Error copying HID report descriptor to request memory: 0x%x",
                                 "DhGetReportDescriptor", (ULONG)Status);
            }
        }
        else if (IoControlCode == IOCTL_HID_GET_DEVICE_DESCRIPTOR)
        {
            BrokerTraceError("<%s>Error getting HID descriptor request memory: 0x%x",
                             "DhGetHidDescriptor", (ULONG)Status);
        }
        else
        {
            BrokerTraceError("<%s>Error getting HID report descriptor request memory: 0x%x",
                             "DhGetReportDescriptor", (ULONG)Status);
        }
        break;

    case IOCTL_HID_GET_STRING:
        Status = DhGetString(Request);
        break;

    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
        BrokerTraceInformation("<%s>", "DhGetDeviceAttributes");

        Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*Attributes),
                                                (PVOID *)&Attributes, NULL);
        if (NT_SUCCESS(Status))
        {
            Attributes->Size = sizeof(*Attributes);
            Attributes->VendorID = Hid->VendorId;
            Attributes->ProductID = Hid->ProductId;
            Attributes->VersionNumber = BROKER_HID_VERSION;
            WdfRequestSetInformation(Request, sizeof(*Attributes));
            BrokerTraceInformation("<%s>Reported VID: 0x%x PID: 0x%x", "DhGetDeviceAttributes",
                                   (ULONG)Hid->VendorId, (ULONG)Hid->ProductId);
        }
        else
        {
            BrokerTraceError("<%s>Error retrieving device attribute output buffer: 0x%x",
                             "DhGetDeviceAttributes", (ULONG)Status);
        }
        break;

    case IOCTL_HID_READ_REPORT:
        Status = WdfRequestForwardToIoQueue(Request, Hid->PendingReads);
        if (NT_SUCCESS(Status))
        {
            //
            // The manual queue owns the request until the work item
            // retrieves it.  Kick the work item if messages are waiting.
            //

            if (Control->OutgoingCount != 0)
            {
                BrokerTraceInformation("<%s>Creating work item for possible remaining reports: %d",
                                       "DhReadReport", (ULONG)Control->OutgoingCount);
                WdfWorkItemEnqueue(Control->WorkItem);
            }

            return;
        }

        BrokerTraceError("<%s>WdfRequestForwardToIoQueue failed: 0x%x", "DhReadReport",
                         (ULONG)Status);
        break;

    case IOCTL_HID_WRITE_REPORT:
    case IOCTL_UMDF_HID_SET_FEATURE:
    case IOCTL_HID_SET_FEATURE:
        Status = DhSetFeatureReport(Hid, Request, InputBufferLength);
        break;

    case IOCTL_UMDF_HID_GET_FEATURE:
    case IOCTL_HID_GET_FEATURE:
        Status = DhGetFeatureReport(Hid, Request, OutputBufferLength);
        break;

    default:
        Status = STATUS_NOT_SUPPORTED;
        break;
    }

    WdfRequestComplete(Request, Status);
}

VOID
ProcessServiceMessageWorkItem(
    _In_ WDFWORKITEM WorkItem
    )

/*++

Routine Description:

    Delivers one outgoing message per invocation (original 00403088, with
    DequeueMessage inlined): pairs the oldest message with a pending
    IOCTL_HID_READ_REPORT and completes it.

    Only the report's used bytes are copied, but the request is completed
    with the report's full declared length; the rest of the caller's buffer
    is left unchanged, as in the original.  If no message is available the
    read is requeued.

Arguments:

    WorkItem - Control device work item.

IRQL:

    PASSIVE_LEVEL.

--*/

{
    PBROKER_CONTROL_CONTEXT Control = BrokerGetControlContext(WdfWorkItemGetParentObject(WorkItem));
    PBROKER_HID_CONTEXT Hid = BrokerGetHidContext(Control->HidDevice);
    WDFREQUEST Request;
    PBROKER_MESSAGE Message;
    PLIST_ENTRY Entry;
    PUCHAR Output;
    size_t ReportLength;
    size_t UsedLength;
    KIRQL Irql;
    NTSTATUS Status;

    if (Control->OutgoingCount == 0)
    {
        return;
    }

    Status = WdfIoQueueRetrieveNextRequest(Hid->PendingReads, &Request);
    if (!NT_SUCCESS(Status))
    {
        if (Status != STATUS_NO_MORE_ENTRIES)
        {
            BrokerTraceError("<%s>WdfIoQueueRetrieveNextRequest failed: 0x%x",
                             "ProcessServiceMessageWorkItem", (ULONG)Status);
        }

        return;
    }

    KeAcquireSpinLock(&Control->OutgoingLock, &Irql);

    if (IsListEmpty(&Control->Outgoing))
    {
        KeReleaseSpinLock(&Control->OutgoingLock, Irql);
        BrokerTraceInformation("<%s>No report in the queue.", "ProcessServiceMessageWorkItem");

        Status = WdfRequestRequeue(Request);
        if (!NT_SUCCESS(Status))
        {
            BrokerTraceError("<%s>WdfRequestRequeue failed: 0x%x",
                             "ProcessServiceMessageWorkItem", (ULONG)Status);
        }

        return;
    }

    Entry = RemoveHeadList(&Control->Outgoing);
    --Control->OutgoingCount;

    KeReleaseSpinLock(&Control->OutgoingLock, Irql);

    BrokerTraceInformation("<%s>Total reports: %d", "DequeueMessage",
                           (ULONG)Control->OutgoingCount);

    Message = CONTAINING_RECORD(Entry, BROKER_MESSAGE, Link);
    UsedLength = BROKER_REPORT_HEADER_SIZE + Message->Report[2] +
                 ((size_t)Message->Report[3] << 8);

    switch (Message->Report[0])
    {
    case BROKER_REPORT_ID_SMALL:
        ReportLength = BROKER_REPORT_SIZE_SMALL;
        break;

    case BROKER_REPORT_ID_MEDIUM:
        ReportLength = BROKER_REPORT_SIZE_MEDIUM;
        break;

    case BROKER_REPORT_ID_LARGE:
        ReportLength = BROKER_REPORT_SIZE_LARGE;
        break;

    default:
        ReportLength = BROKER_REPORT_SIZE_MAXIMUM;
        break;
    }

    Status = WdfRequestRetrieveOutputBuffer(Request, ReportLength, (PVOID *)&Output, NULL);

    BrokerTraceInformation("<%s>Input report id: %d service: %d size: %d report size: %d",
                           "ProcessServiceMessageWorkItem", (ULONG)Message->Report[0],
                           (ULONG)Message->Report[1], (ULONG)UsedLength, (ULONG)ReportLength);

    if (NT_SUCCESS(Status))
    {
        RtlCopyMemory(Output, Message->Report, UsedLength);
        WdfRequestCompleteWithInformation(Request, Status, ReportLength);
    }
    else
    {
        BrokerTraceError("<%s>Error retrieving HID read request output buffer: 0x%x",
                         "ProcessServiceMessageWorkItem", (ULONG)Status);
        WdfRequestCompleteWithInformation(Request, Status, 0);
    }

    //
    // The message is consumed even if the read could not take it.
    //

    ExFreePoolWithTag(Message, BROKER_POOL_TAG);
}
