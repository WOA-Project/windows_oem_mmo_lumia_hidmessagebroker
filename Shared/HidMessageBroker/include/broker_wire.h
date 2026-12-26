/*++

Module Name:

    broker_wire.h

Abstract:

    Wire formats shared by the HID Message Broker control device (user-mode
    services) and the virtual HID device (the HID class stack).

    The broker multiplexes byte streams for up to 255 "services".  Each
    service is identified by a one-byte ID and owns a FIFO of incoming
    messages; outgoing messages from all services share one FIFO that is
    drained into HID input reports.

    Control device buffers (METHOD_BUFFERED, see broker_ioctl.h):

        Registration     : ServiceId (1) | EventHandle (8, little endian)
        Outgoing message : ServiceId (1) | PayloadLength (2, LE) | Payload

    HID reports (the report descriptor below defines them):

        ReportId (1) | ServiceId (1) | PayloadLength (2, LE) | Payload

    Feature reports 1/3/5/7 carry host-to-service messages; input reports
    2/4/6/8 carry service-to-host messages; feature report 0x14 enumerates
    the registered service IDs.

    The wire layout is fixed and does not depend on the native pointer size.

Environment:

    Kernel mode (also compiled for host-side tests).

--*/

#ifndef BROKER_WIRE_H
#define BROKER_WIRE_H

#include <stddef.h>

//
// Control-device message framing.
//

#define BROKER_REGISTRATION_SIZE    9u      // ServiceId + 64-bit event handle
#define BROKER_CLIENT_HEADER_SIZE   3u      // ServiceId + 16-bit payload length

//
// HID report framing.
//

#define BROKER_REPORT_HEADER_SIZE   4u      // ReportId + ServiceId + 16-bit length

//
// Per-service incoming FIFO depth, and the depth of the shared outgoing FIFO.
//

#define BROKER_MAX_QUEUED_MESSAGES  64u

//
// Input reports (service -> host).  The report is chosen by payload size and
// is always completed at its full declared length, including the report ID.
//

#define BROKER_REPORT_ID_SMALL      2u
#define BROKER_REPORT_ID_MEDIUM     4u
#define BROKER_REPORT_ID_LARGE      6u
#define BROKER_REPORT_ID_MAXIMUM    8u

#define BROKER_REPORT_SIZE_SMALL    65u     // 1 + 64 data bytes
#define BROKER_REPORT_SIZE_MEDIUM   257u    // 1 + 256 data bytes
#define BROKER_REPORT_SIZE_LARGE    1025u   // 1 + 1024 data bytes
#define BROKER_REPORT_SIZE_MAXIMUM  4097u   // 1 + 4096 data bytes

//
// Largest tier value that still selects each input report.  The original
// ARMNT driver compares (payload + BROKER_ARMNT_TIER_OVERHEAD) against these
// limits; the overhead is its 32-bit allocation header size (8-byte
// LIST_ENTRY + report header - 1), kept as a constant so the tier boundaries
// (53/54, 245/246, 1013/1014 payload bytes) do not move on 64-bit builds.
//

#define BROKER_TIER_LIMIT_SMALL     64u
#define BROKER_TIER_LIMIT_MEDIUM    256u
#define BROKER_TIER_LIMIT_LARGE     1024u
#define BROKER_ARMNT_TIER_OVERHEAD  11u

//
// Feature reports (host -> service).  Only odd report IDs are accepted.
//

#define BROKER_FEATURE_ID_SMALL     1u
#define BROKER_FEATURE_ID_MEDIUM    3u
#define BROKER_FEATURE_ID_LARGE     5u
#define BROKER_FEATURE_ID_MAXIMUM   7u

//
// Feature report 0x14: ReportId (1) | Sequence (2, LE) | ServiceIds (255).
//

#define BROKER_REPORT_ID_CLIENT_LIST        0x14u
#define BROKER_FEATURE_REPORT_SIZE          258u
#define BROKER_CLIENT_LIST_HEADER_SIZE      3u
#define BROKER_CLIENT_LIST_MAXIMUM          255u

//
// Descriptor sizes.
//

#define BROKER_HID_DESCRIPTOR_SIZE      9u
#define BROKER_REPORT_DESCRIPTOR_SIZE   120u

typedef enum _BROKER_WIRE_RESULT
{
    BrokerWireSuccess,
    BrokerWireBufferTooSmall,
    BrokerWireInvalidParameter,
    BrokerWireBufferOverflow,
    BrokerWireNotSupported
} BROKER_WIRE_RESULT;

//
// Decoded registration request.
//

typedef struct _BROKER_REGISTRATION
{
    unsigned char ClientId;

    //
    // Only the low 32 bits of the 64-bit wire handle are used (see
    // RegisterService); the high word only takes part in the zero check.
    //

    unsigned long EventHandleLow;
} BROKER_REGISTRATION;

//
// Decoded outgoing (service -> host) message.
//

typedef struct _BROKER_OUTGOING_PACKET
{
    unsigned char ClientId;
    unsigned char ReportId;             // Input report chosen by size
    unsigned short PayloadLength;
    size_t ClientPacketLength;          // Header + payload, as sent by the service
    size_t ReportLength;                // Full input report length
} BROKER_OUTGOING_PACKET;

//
// Decoded incoming (host -> service) feature report.
//

typedef struct _BROKER_INCOMING_PACKET
{
    unsigned char ClientId;
    unsigned short PayloadLength;
    const unsigned char *Payload;
} BROKER_INCOMING_PACKET;

extern const unsigned char BrokerHidDescriptor[BROKER_HID_DESCRIPTOR_SIZE];
extern const unsigned char BrokerReportDescriptor[BROKER_REPORT_DESCRIPTOR_SIZE];

BROKER_WIRE_RESULT
BrokerDecodeRegistration(
    const unsigned char *Buffer,
    size_t Length,
    BROKER_REGISTRATION *Registration
    );

BROKER_WIRE_RESULT
BrokerDecodeOutgoing(
    const unsigned char *Buffer,
    size_t Length,
    BROKER_OUTGOING_PACKET *Packet
    );

BROKER_WIRE_RESULT
BrokerDecodeIncoming(
    const unsigned char *Buffer,
    size_t Length,
    BROKER_INCOMING_PACKET *Packet
    );

#endif // BROKER_WIRE_H
