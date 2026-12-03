#include "broker_driver.h"

static volatile SHORT BrokerSequence;

static NTSTATUS
BrokerGetTransfer(
    WDFREQUEST Request,
    size_t InputLength,
    PHID_XFER_PACKET *Transfer
    )
{
    PIRP Irp;

    if (InputLength < sizeof(HID_XFER_PACKET))
    {
        return STATUS_BUFFER_TOO_SMALL;
    }
    Irp = WdfRequestWdmGetIrp(Request);
    /* HIDCLASS supplies the native-size transfer packet in the IRP user buffer. */
    *Transfer = (PHID_XFER_PACKET)Irp->UserBuffer;
    if (*Transfer == NULL)
    {
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
BrokerWriteReport(
    PBROKER_HID_CONTEXT Hid,
    WDFREQUEST Request,
    size_t InputLength
    )
{
    PHID_XFER_PACKET Transfer;
    BROKER_INCOMING_PACKET Packet;
    BROKER_WIRE_RESULT Result;
    NTSTATUS Status;

    BrokerTraceInformation("<%s>", "DhSetFeatureReport");
    Status = BrokerGetTransfer(Request, InputLength, &Transfer);
    if (!NT_SUCCESS(Status))
    {
        if (Status == STATUS_BUFFER_TOO_SMALL)
        {
            BrokerTraceError("<%s>Output buffer too small: %d", "DhSetFeatureReport",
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
    BrokerRouteIncoming(BrokerGetControlContext(Hid->ControlDevice), Transfer->reportBuffer);
    return STATUS_SUCCESS;
}

static NTSTATUS
BrokerGetFeature(
    PBROKER_HID_CONTEXT Hid,
    WDFREQUEST Request,
    size_t InputLength
    )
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
    Status = BrokerGetTransfer(Request, InputLength, &Transfer);
    if (!NT_SUCCESS(Status))
    {
        if (Status == STATUS_BUFFER_TOO_SMALL)
        {
            BrokerTraceError("<%s>Output buffer too small: %d", "DhGetFeatureReport",
                             (ULONG)InputLength);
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
    (VOID)InterlockedCompareExchange16(&BrokerSequence, 0, (SHORT)-1);
    Sequence = (USHORT)InterlockedIncrement16(&BrokerSequence);
    Buffer[1] = (UCHAR)Sequence;
    Buffer[2] = (UCHAR)(Sequence >> 8);
    Control = BrokerGetControlContext(Hid->ControlDevice);
    KeAcquireSpinLock(&Control->ClientLock, &Irql);
    Index = 0;
    for (Entry = Control->Clients.Flink;
         Entry != &Control->Clients && Index < 255;
         Entry = Entry->Flink)
    {
        PBROKER_CLIENT Client = CONTAINING_RECORD(Entry, BROKER_CLIENT, Link);
        Buffer[3 + Index++] = Client->Id;
    }
    KeReleaseSpinLock(&Control->ClientLock, Irql);
    WdfRequestSetInformation(Request, BROKER_FEATURE_REPORT_SIZE);
    return STATUS_SUCCESS;
}

static NTSTATUS
BrokerGetString(
    WDFREQUEST Request
    )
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
BrokerEvtHidIoctl(
    WDFQUEUE Queue,
    WDFREQUEST Request,
    size_t OutputBufferLength,
    size_t InputBufferLength,
    ULONG IoControlCode
    )
{
    PBROKER_HID_CONTEXT Hid = BrokerGetHidContext(WdfIoQueueGetDevice(Queue));
    PBROKER_CONTROL_CONTEXT Control = BrokerGetControlContext(Hid->ControlDevice);
    PHID_DEVICE_ATTRIBUTES Attributes;
    WDFMEMORY Memory;
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(OutputBufferLength);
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
        Status = BrokerGetString(Request);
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
            Attributes->VersionNumber = 1;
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
            /* The manual queue owns the request until the worker retrieves it. */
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
        Status = BrokerWriteReport(Hid, Request, InputBufferLength);
        break;
    case IOCTL_UMDF_HID_GET_FEATURE:
    case IOCTL_HID_GET_FEATURE:
        Status = BrokerGetFeature(Hid, Request, InputBufferLength);
        break;
    default:
        Status = STATUS_NOT_SUPPORTED;
        break;
    }
    WdfRequestComplete(Request, Status);
}

VOID
BrokerEvtWorkItem(
    WDFWORKITEM WorkItem
    )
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
        /* Complete the full report without altering the unused output tail. */
        RtlCopyMemory(Output, Message->Report, UsedLength);
        WdfRequestCompleteWithInformation(Request, Status, ReportLength);
    }
    else
    {
        BrokerTraceError("<%s>Error retrieving HID read request output buffer: 0x%x",
                         "ProcessServiceMessageWorkItem", (ULONG)Status);
        WdfRequestCompleteWithInformation(Request, Status, 0);
    }
    ExFreePoolWithTag(Message, BROKER_POOL_TAG);
}
