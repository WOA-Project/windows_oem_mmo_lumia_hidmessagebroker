/*++

Module Name:

    broker_wire.c

Abstract:

    Pure decoding of the broker's control-device buffers and HID reports, and
    the HID/report descriptors copied from the original driver image.

    These routines touch no kernel state so they can also be unit tested on
    the host.  They validate in the same order as the original so the same
    status is chosen when several checks fail.

Environment:

    Kernel mode, any IRQL (no paging, no allocation).

--*/

#include "broker_wire.h"

//
// HID descriptor (original RVA 0x52d0): HID 1.00, country 0, one report
// descriptor of 0x78 bytes.
//

const unsigned char BrokerHidDescriptor[BROKER_HID_DESCRIPTOR_SIZE] =
{
    0x09, 0x21, 0x01, 0x00, 0x00, 0x01, 0x22, 0x78, 0x00
};

//
// Report descriptor (original RVA 0x52e0): vendor page 0xFFEE, four
// collections pairing a feature report (host -> service) with an input
// report (service -> host) of 64, 256, 1024 and 4096 data bytes, plus the
// 257-byte service-list feature report 0x14.
//

const unsigned char BrokerReportDescriptor[BROKER_REPORT_DESCRIPTOR_SIZE] =
{
    0x06, 0xee, 0xff, 0x09, 0x01, 0xa1, 0x01, 0x85,
    0x01, 0x09, 0x01, 0x75, 0x08, 0x95, 0x40, 0xb1,
    0x02, 0x85, 0x02, 0x09, 0x01, 0x75, 0x08, 0x95,
    0x40, 0x81, 0x00, 0xc0, 0x09, 0x02, 0xa1, 0x01,
    0x85, 0x03, 0x09, 0x01, 0x75, 0x08, 0x96, 0x00,
    0x01, 0xb1, 0x02, 0x85, 0x04, 0x09, 0x01, 0x75,
    0x08, 0x96, 0x00, 0x01, 0x81, 0x00, 0xc0, 0x09,
    0x03, 0xa1, 0x01, 0x85, 0x05, 0x09, 0x01, 0x75,
    0x08, 0x96, 0x00, 0x04, 0xb1, 0x02, 0x85, 0x06,
    0x09, 0x01, 0x75, 0x08, 0x96, 0x00, 0x04, 0x81,
    0x00, 0x85, 0x14, 0x75, 0x08, 0x96, 0x01, 0x01,
    0x09, 0x01, 0xb1, 0x02, 0xc0, 0x09, 0x04, 0xa1,
    0x01, 0x85, 0x07, 0x09, 0x01, 0x75, 0x08, 0x96,
    0x00, 0x10, 0xb1, 0x02, 0x85, 0x08, 0x09, 0x01,
    0x75, 0x08, 0x96, 0x00, 0x10, 0x81, 0x00, 0xc0
};

static unsigned short
BrokerReadU16(
    const unsigned char *Bytes
    )

/*++

Routine Description:

    Reads an unaligned little-endian 16-bit value.

--*/

{
    return (unsigned short)((unsigned int)Bytes[0] |
                            ((unsigned int)Bytes[1] << 8));
}

BROKER_WIRE_RESULT
BrokerDecodeRegistration(
    const unsigned char *Buffer,
    size_t Length,
    BROKER_REGISTRATION *Registration
    )

/*++

Routine Description:

    Decodes a registration request (inlined in RegisterService, 004017b4).

Arguments:

    Buffer - ServiceId followed by an eight-byte event handle.

    Length - Input buffer length.

    Registration - Receives the service ID and the low 32 bits of the handle.

Return Value:

    BrokerWireBufferTooSmall if Length < 9.

    BrokerWireInvalidParameter if the service ID is zero or all eight handle
    bytes are zero.  The original tests the whole handle field for zero but
    uses only its low word.

--*/

{
    unsigned long Low;
    unsigned long High;

    if (Length < BROKER_REGISTRATION_SIZE)
    {
        return BrokerWireBufferTooSmall;
    }

    Low = (unsigned long)Buffer[1] |
          ((unsigned long)Buffer[2] << 8) |
          ((unsigned long)Buffer[3] << 16) |
          ((unsigned long)Buffer[4] << 24);

    High = (unsigned long)Buffer[5] |
           ((unsigned long)Buffer[6] << 8) |
           ((unsigned long)Buffer[7] << 16) |
           ((unsigned long)Buffer[8] << 24);

    if (Buffer[0] == 0 || (Low == 0 && High == 0))
    {
        return BrokerWireInvalidParameter;
    }

    Registration->ClientId = Buffer[0];
    Registration->EventHandleLow = Low;

    return BrokerWireSuccess;
}

BROKER_WIRE_RESULT
BrokerDecodeOutgoing(
    const unsigned char *Buffer,
    size_t Length,
    BROKER_OUTGOING_PACKET *Packet
    )

/*++

Routine Description:

    Decodes a service -> host message and chooses its input report
    (inlined in WriteMessage, 00401ccc).

Arguments:

    Buffer - ServiceId, 16-bit payload length and payload.

    Length - Input buffer length.

    Packet - Receives the decoded header and the chosen report.

Return Value:

    BrokerWireBufferTooSmall if the 3-byte header or the declared payload is
    not present.

    BrokerWireBufferOverflow if the report would exceed 4097 bytes.  This is
    checked before the payload length, as in the original.

--*/

{
    unsigned short PayloadLength;
    size_t TierLength;

    if (Length < BROKER_CLIENT_HEADER_SIZE)
    {
        return BrokerWireBufferTooSmall;
    }

    PayloadLength = BrokerReadU16(Buffer + 1);
    if ((unsigned int)PayloadLength + BROKER_REPORT_HEADER_SIZE > BROKER_REPORT_SIZE_MAXIMUM)
    {
        return BrokerWireBufferOverflow;
    }

    if (Length < (size_t)PayloadLength + BROKER_CLIENT_HEADER_SIZE)
    {
        return BrokerWireBufferTooSmall;
    }

    //
    // The original tier calculation includes its ARMNT allocation overhead.
    //

    TierLength = (size_t)PayloadLength + BROKER_ARMNT_TIER_OVERHEAD;

    Packet->ClientId = Buffer[0];
    Packet->PayloadLength = PayloadLength;
    Packet->ClientPacketLength = (size_t)PayloadLength + BROKER_CLIENT_HEADER_SIZE;

    if (TierLength <= BROKER_TIER_LIMIT_SMALL)
    {
        Packet->ReportId = BROKER_REPORT_ID_SMALL;
        Packet->ReportLength = BROKER_REPORT_SIZE_SMALL;
    }
    else if (TierLength <= BROKER_TIER_LIMIT_MEDIUM)
    {
        Packet->ReportId = BROKER_REPORT_ID_MEDIUM;
        Packet->ReportLength = BROKER_REPORT_SIZE_MEDIUM;
    }
    else if (TierLength <= BROKER_TIER_LIMIT_LARGE)
    {
        Packet->ReportId = BROKER_REPORT_ID_LARGE;
        Packet->ReportLength = BROKER_REPORT_SIZE_LARGE;
    }
    else
    {
        Packet->ReportId = BROKER_REPORT_ID_MAXIMUM;
        Packet->ReportLength = BROKER_REPORT_SIZE_MAXIMUM;
    }

    return BrokerWireSuccess;
}

BROKER_WIRE_RESULT
BrokerDecodeIncoming(
    const unsigned char *Buffer,
    size_t Length,
    BROKER_INCOMING_PACKET *Packet
    )

/*++

Routine Description:

    Decodes a host -> service feature report (inlined in DhSetFeatureReport,
    00402bd4).

Arguments:

    Buffer - ReportId, ServiceId, 16-bit payload length and payload.

    Length - Report buffer length.

    Packet - Receives the decoded header and a pointer to the payload.

Return Value:

    BrokerWireBufferTooSmall if the report is not longer than its header.

    BrokerWireBufferOverflow if the declared payload exceeds the report.

    BrokerWireNotSupported for any report ID other than 1, 3, 5 or 7.  The
    length is validated before the report ID, as in the original.

--*/

{
    unsigned short PayloadLength;

    if (Length <= BROKER_REPORT_HEADER_SIZE)
    {
        return BrokerWireBufferTooSmall;
    }

    PayloadLength = BrokerReadU16(Buffer + 2);
    if (Length < (size_t)PayloadLength + BROKER_REPORT_HEADER_SIZE)
    {
        return BrokerWireBufferOverflow;
    }

    if (Buffer[0] != BROKER_FEATURE_ID_SMALL && Buffer[0] != BROKER_FEATURE_ID_MEDIUM &&
        Buffer[0] != BROKER_FEATURE_ID_LARGE && Buffer[0] != BROKER_FEATURE_ID_MAXIMUM)
    {
        return BrokerWireNotSupported;
    }

    Packet->ClientId = Buffer[1];
    Packet->PayloadLength = PayloadLength;
    Packet->Payload = Buffer + BROKER_REPORT_HEADER_SIZE;

    return BrokerWireSuccess;
}
