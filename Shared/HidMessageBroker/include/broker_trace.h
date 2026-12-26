/*++

Module Name:

    broker_trace.h

Abstract:

    Manifest-free ETW tracing.  The original driver registers provider
    {eb02a8f2-bd77-434a-b5a5-875398ff4265} and writes each message as one
    NUL-terminated ANSI string, formatted with the original format strings.

--*/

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

#endif // BROKER_TRACE_H
