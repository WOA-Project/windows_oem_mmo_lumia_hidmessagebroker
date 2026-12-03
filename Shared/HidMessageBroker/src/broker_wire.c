#include "broker_wire.h"

const unsigned char BrokerHidDescriptor[9] =
{
    0x09, 0x21, 0x01, 0x00, 0x00, 0x01, 0x22, 0x78, 0x00
};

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

    /* The original tier calculation uses its ARMNT allocation overhead. */
    TierLength = (size_t)PayloadLength + BROKER_ARMNT_TIER_OVERHEAD;
    Packet->ClientId = Buffer[0];
    Packet->PayloadLength = PayloadLength;
    Packet->ClientPacketLength = (size_t)PayloadLength + BROKER_CLIENT_HEADER_SIZE;
    if (TierLength <= 64u)
    {
        Packet->ReportId = BROKER_REPORT_ID_SMALL;
        Packet->ReportLength = BROKER_REPORT_SIZE_SMALL;
    }
    else if (TierLength <= 256u)
    {
        Packet->ReportId = BROKER_REPORT_ID_MEDIUM;
        Packet->ReportLength = BROKER_REPORT_SIZE_MEDIUM;
    }
    else if (TierLength <= 1024u)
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
    if (Buffer[0] != 1 && Buffer[0] != 3 &&
        Buffer[0] != 5 && Buffer[0] != 7)
    {
        return BrokerWireNotSupported;
    }

    Packet->ClientId = Buffer[1];
    Packet->PayloadLength = PayloadLength;
    Packet->Payload = Buffer + BROKER_REPORT_HEADER_SIZE;
    return BrokerWireSuccess;
}
