#ifndef BROKER_TRACE_H
#define BROKER_TRACE_H

#include <ntddk.h>

NTSTATUS
BrokerTraceRegister(
    VOID
    );

VOID
BrokerTraceUnregister(
    VOID
    );

VOID
BrokerTraceError(
    _In_z_ _Printf_format_string_ const CHAR *Format,
    ...
    );

VOID
BrokerTraceInformation(
    _In_z_ _Printf_format_string_ const CHAR *Format,
    ...
    );

#endif
