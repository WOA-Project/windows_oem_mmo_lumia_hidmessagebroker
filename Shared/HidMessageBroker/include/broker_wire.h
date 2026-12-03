#ifndef BROKER_WIRE_H
#define BROKER_WIRE_H

#include <stddef.h>

#define BROKER_REGISTRATION_SIZE 9u
#define BROKER_CLIENT_HEADER_SIZE 3u
#define BROKER_REPORT_HEADER_SIZE 4u
#define BROKER_MAX_QUEUED_MESSAGES 64u
#define BROKER_FEATURE_REPORT_SIZE 258u
#define BROKER_REPORT_DESCRIPTOR_SIZE 120u

#define BROKER_REPORT_ID_SMALL 2u
#define BROKER_REPORT_ID_MEDIUM 4u
#define BROKER_REPORT_ID_LARGE 6u
#define BROKER_REPORT_ID_MAXIMUM 8u
#define BROKER_REPORT_ID_CLIENT_LIST 0x14u

#define BROKER_REPORT_SIZE_SMALL 65u
#define BROKER_REPORT_SIZE_MEDIUM 257u
#define BROKER_REPORT_SIZE_LARGE 1025u
#define BROKER_REPORT_SIZE_MAXIMUM 4097u
#define BROKER_ARMNT_TIER_OVERHEAD 11u

typedef enum _BROKER_WIRE_RESULT
{
    BrokerWireSuccess,
    BrokerWireBufferTooSmall,
    BrokerWireInvalidParameter,
    BrokerWireBufferOverflow,
    BrokerWireNotSupported
} BROKER_WIRE_RESULT;

typedef struct _BROKER_REGISTRATION
{
    unsigned char ClientId;
    unsigned long EventHandleLow;
} BROKER_REGISTRATION;

typedef struct _BROKER_OUTGOING_PACKET
{
    unsigned char ClientId;
    unsigned char ReportId;
    unsigned short PayloadLength;
    size_t ClientPacketLength;
    size_t ReportLength;
} BROKER_OUTGOING_PACKET;

typedef struct _BROKER_INCOMING_PACKET
{
    unsigned char ClientId;
    unsigned short PayloadLength;
    const unsigned char *Payload;
} BROKER_INCOMING_PACKET;

extern const unsigned char BrokerHidDescriptor[9];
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

#endif
