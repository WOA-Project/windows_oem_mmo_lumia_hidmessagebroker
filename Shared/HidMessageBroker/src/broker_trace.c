/*++

Module Name:

    broker_trace.c

Abstract:

    Manifest-free ETW provider equivalent to the original's tracing
    (provider {eb02a8f2-bd77-434a-b5a5-875398ff4265}).  Each message is
    formatted into a 512-byte stack buffer and written as a single
    NUL-terminated ANSI string payload.

Environment:

    Kernel mode, IRQL <= DISPATCH_LEVEL for the write routines.

--*/

#include "broker_trace.h"
#include <evntrace.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

//
// Per-event enable bits cached by the enable callback.
//

#define BROKER_TRACE_ERROR_BIT 0x1u
#define BROKER_TRACE_INFORMATION_BIT 0x2u
#define BROKER_TRACE_BUFFER_SIZE 512u

//
// Provider state; mirrors the original's global block (enable callback
// context, offsets 0x10..0x28 of the original structure).
//

typedef struct _BROKER_TRACE_CONTEXT
{
    REGHANDLE Registration;
    ULONGLONG MatchAnyKeyword;
    ULONGLONG MatchAllKeyword;
    ULONG Enabled;
    UCHAR Level;
    volatile ULONG EnableBits;
} BROKER_TRACE_CONTEXT, *PBROKER_TRACE_CONTEXT;

static const GUID BrokerTraceProvider =
    { 0xeb02a8f2, 0xbd77, 0x434a, { 0xb5, 0xa5, 0x87, 0x53, 0x98, 0xff, 0x42, 0x65 } };

//
// Fields: Id, Version, Channel, Level, Opcode, Task, Keyword.  Event 1 is
// the error event (level 2, keyword 1); event 2 the information event
// (level 4, keyword 4).  Both use version 0, channel 0, opcode 0, task 1.
//

static const EVENT_DESCRIPTOR BrokerTraceErrorEvent = { 1, 0, 0, 2, 0, 1, 1 };
static const EVENT_DESCRIPTOR BrokerTraceInformationEvent = { 2, 0, 0, 4, 0, 1, 4 };
static BROKER_TRACE_CONTEXT BrokerTraceContext;

static BOOLEAN
BrokerTraceEventEnabled(
    UCHAR Level,
    ULONGLONG MatchAnyKeyword,
    ULONGLONG MatchAllKeyword,
    PCEVENT_DESCRIPTOR Event
    )

/*++

Routine Description:

    EventProviderEnabled-style test of one event against the session's
    level and keyword masks.

--*/

{
    return (Level == 0 || Level >= Event->Level) &&
           (Event->Keyword == 0 ||
            ((Event->Keyword & MatchAnyKeyword) != 0 &&
             (Event->Keyword & MatchAllKeyword) == MatchAllKeyword));
}

static VOID
BrokerTraceEnableCallback(
    LPCGUID SourceId,
    ULONG ControlCode,
    UCHAR Level,
    ULONGLONG MatchAnyKeyword,
    ULONGLONG MatchAllKeyword,
    PEVENT_FILTER_DESCRIPTOR FilterData,
    PVOID CallbackContext
    )

/*++

Routine Description:

    ETW enable callback (original 0040247c).  Caches the session level,
    keywords and the per-event enable bits on enable, and clears them on
    disable.  Other control codes are ignored.

--*/

{
    PBROKER_TRACE_CONTEXT Context = (PBROKER_TRACE_CONTEXT)CallbackContext;
    ULONG Bits = 0;

    UNREFERENCED_PARAMETER(SourceId);
    UNREFERENCED_PARAMETER(FilterData);

    if (Context == NULL)
    {
        return;
    }

    if (ControlCode == EVENT_CONTROL_CODE_DISABLE_PROVIDER)
    {
        Context->Enabled = 0;
        Context->Level = 0;
        Context->MatchAnyKeyword = 0;
        Context->MatchAllKeyword = 0;
        Context->EnableBits = 0;
    }
    else if (ControlCode == EVENT_CONTROL_CODE_ENABLE_PROVIDER)
    {
        Context->Level = Level;
        Context->MatchAnyKeyword = MatchAnyKeyword;
        Context->MatchAllKeyword = MatchAllKeyword;
        Context->Enabled = 1;

        if (BrokerTraceEventEnabled(Level, MatchAnyKeyword, MatchAllKeyword,
                                    &BrokerTraceErrorEvent))
        {
            Bits |= BROKER_TRACE_ERROR_BIT;
        }

        if (BrokerTraceEventEnabled(Level, MatchAnyKeyword, MatchAllKeyword,
                                    &BrokerTraceInformationEvent))
        {
            Bits |= BROKER_TRACE_INFORMATION_BIT;
        }

        Context->EnableBits = Bits;
    }
}

NTSTATUS
BrokerTraceRegister(
    VOID
    )

/*++

Routine Description:

    Registers the provider (original 0040255c).  Called from DriverEntry
    at PASSIVE_LEVEL; a failure is ignored by the caller.

--*/

{
    if (BrokerTraceContext.Registration != 0)
    {
        return STATUS_SUCCESS;
    }

    return EtwRegister(&BrokerTraceProvider, BrokerTraceEnableCallback,
                       &BrokerTraceContext, &BrokerTraceContext.Registration);
}

VOID
BrokerTraceUnregister(
    VOID
    )

/*++

Routine Description:

    Unregisters the provider (original 00402598), from DriverEntry's
    failure path or OnContextCleanup.

--*/

{
    if (BrokerTraceContext.Registration != 0)
    {
        (VOID)EtwUnregister(BrokerTraceContext.Registration);
        BrokerTraceContext.Registration = 0;
    }
}

static VOID
BrokerTraceFormat(
    ULONG EnableBit,
    PCEVENT_DESCRIPTOR Event,
    const CHAR *Format,
    va_list Arguments
    )

/*++

Routine Description:

    Common body of the original error (00402d64) and information
    (00402dd8) writers: checks the enable bit, formats the message,
    re-checks the bit and writes the string through the original's
    single-payload helper (00402d08).

Arguments:

    EnableBit - BROKER_TRACE_ERROR_BIT or BROKER_TRACE_INFORMATION_BIT.

    Event - Event descriptor to write.

    Format, Arguments - printf-style message.

--*/

{
    CHAR Buffer[BROKER_TRACE_BUFFER_SIZE];
    EVENT_DATA_DESCRIPTOR Data;
    int Length;

    if ((BrokerTraceContext.EnableBits & EnableBit) == 0)
    {
        return;
    }

    Length = _vsnprintf(Buffer, BROKER_TRACE_BUFFER_SIZE - 1, Format, Arguments);
    if (Length < 0 || Length >= BROKER_TRACE_BUFFER_SIZE - 1)
    {
        Buffer[BROKER_TRACE_BUFFER_SIZE - 1] = '\0';
    }

    //
    // The original tests the enable bit again after formatting.
    //

    if ((BrokerTraceContext.EnableBits & EnableBit) == 0)
    {
        return;
    }

    Data.Ptr = (ULONGLONG)(ULONG_PTR)Buffer;
    Data.Size = (ULONG)strlen(Buffer) + 1;
    Data.Reserved = 0;
    (VOID)EtwWrite(BrokerTraceContext.Registration, Event, NULL, 1, &Data);
}

VOID
BrokerTraceError(
    const CHAR *Format,
    ...
    )
{
    va_list Arguments;

    va_start(Arguments, Format);
    BrokerTraceFormat(BROKER_TRACE_ERROR_BIT, &BrokerTraceErrorEvent, Format, Arguments);
    va_end(Arguments);
}

VOID
BrokerTraceInformation(
    const CHAR *Format,
    ...
    )
{
    va_list Arguments;

    va_start(Arguments, Format);
    BrokerTraceFormat(BROKER_TRACE_INFORMATION_BIT, &BrokerTraceInformationEvent, Format, Arguments);
    va_end(Arguments);
}
