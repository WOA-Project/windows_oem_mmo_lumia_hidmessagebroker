#include "broker_trace.h"
#include <evntrace.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define BROKER_TRACE_ERROR_BIT 0x1u
#define BROKER_TRACE_INFORMATION_BIT 0x2u
#define BROKER_TRACE_BUFFER_SIZE 512u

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
