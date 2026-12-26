/*++

Module Name:

    broker_driver.c

Abstract:

    Driver entry, device add, OEM configuration loading and construction of
    the control device.

    Device add matches the WDM service name against the DriverServiceName
    value of each subkey of HKLM\SYSTEM\OEM\Nokia\HidMessageBroker, which
    is how the four package aliases (HidMessageBroker_G1..G4) sharing this
    one image obtain their own VID/PID, device name and symbolic link.

Environment:

    Kernel mode, PASSIVE_LEVEL.

--*/

#include "broker_driver.h"

//
// Name buffers of the configuration block, in WCHARs (128 bytes each in the
// original device-add frame).
//

#define BROKER_NAME_CHARACTERS 64

//
// Control device SDDL (original 0x4050a8): SYSTEM all, Administrators
// read/write/execute, Everyone read/write, restricted code read.
//

#define BROKER_CONTROL_SDDL L"D:P(A;;GA;;;SY)(A;;GRGWGX;;;BA)(A;;GRGW;;;WD)(A;;GR;;;RC)"

//
// Configuration loaded by LoadConfig.  The original keeps the same fields
// (VID, PID, device name, symbolic name) in OnDeviceAdd's frame.
//

typedef struct _BROKER_CONFIG
{
    USHORT VendorId;
    USHORT ProductId;
    UNICODE_STRING DeviceName;
    UNICODE_STRING SymbolicName;
    WCHAR DeviceBuffer[BROKER_NAME_CHARACTERS];
    WCHAR SymbolicBuffer[BROKER_NAME_CHARACTERS];
} BROKER_CONFIG, *PBROKER_CONFIG;

static BOOLEAN
IsNameTerminated(
    _In_reads_(Count) const WCHAR *Buffer,
    _In_ size_t Count
    )

/*++

Routine Description:

    Equivalent of the original's two inline RtlStringCbLengthW checks: a
    name is usable only if it is non-empty and NUL-terminated within its
    buffer.

Return Value:

    TRUE for a usable name.  An unterminated name is traced with the
    original diagnostic; an empty one is rejected silently, as in the
    original.

--*/

{
    size_t Index;

    for (Index = 0; Index < Count; ++Index)
    {
        if (Buffer[Index] == L'\0')
        {
            return Index != 0;
        }
    }

    BrokerTraceError("<%s>RtlStringCbLengthW failed: 0x%x",
                     "LoadConfig", (ULONG)STATUS_INVALID_PARAMETER);

    return FALSE;
}

static BOOLEAN
LoadConfig(
    _In_ WDFDRIVER Driver,
    _Out_ PBROKER_CONFIG Config
    )

/*++

Routine Description:

    Loads this alias's configuration (original 00401f00).  Each subkey of
    the OEM key is opened in turn; the first whose DriverServiceName equals
    the driver's service key name (case-insensitively) supplies VID, PID,
    DriverDeviceName and DriverSymbolicName.  Individual value failures are
    traced and leave the field empty.

Arguments:

    Driver - WDF driver.

    Config - Receives the configuration.

Return Value:

    TRUE if a matching subkey was found and VID, PID and both names are
    present.

Notes:

    The original passes its key-information buffer to ExFreePoolWithTag even
    when it was never allocated (early failures); this routine frees it only
    when allocated.

--*/

{
    DECLARE_CONST_UNICODE_STRING(RootPath, L"\\Registry\\Machine\\SYSTEM\\OEM\\Nokia\\HidMessageBroker");
    DECLARE_CONST_UNICODE_STRING(ServiceName, L"DriverServiceName");
    DECLARE_CONST_UNICODE_STRING(DeviceName, L"DriverDeviceName");
    DECLARE_CONST_UNICODE_STRING(SymbolicName, L"DriverSymbolicName");
    DECLARE_CONST_UNICODE_STRING(VendorName, L"VID");
    DECLARE_CONST_UNICODE_STRING(ProductName, L"PID");
    WDFKEY Root = NULL;
    WDFKEY Key;
    HANDLE RootHandle;
    PKEY_FULL_INFORMATION Full = NULL;
    PKEY_BASIC_INFORMATION Basic;
    UNICODE_STRING KeyName;
    WCHAR ServiceBuffer[BROKER_NAME_CHARACTERS];
    UNICODE_STRING Service;
    PUNICODE_STRING DriverService;
    ULONG Required = 0;
    ULONG Index;
    ULONG Value;
    NTSTATUS Status;
    BOOLEAN Found = FALSE;
    BOOLEAN DeviceNameValid;
    BOOLEAN SymbolicNameValid;

    RtlZeroMemory(Config, sizeof(*Config));
    Config->DeviceName.Buffer = Config->DeviceBuffer;
    Config->DeviceName.MaximumLength = sizeof(Config->DeviceBuffer);
    Config->SymbolicName.Buffer = Config->SymbolicBuffer;
    Config->SymbolicName.MaximumLength = sizeof(Config->SymbolicBuffer);

    //
    // Match the WDM service key name, not the hardware ID or subkey index.
    //

    DriverService = &WdfDriverWdmGetDriverObject(Driver)->DriverExtension->ServiceKeyName;

    Status = WdfRegistryOpenKey(NULL, &RootPath, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &Root);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>WdfRegistryOpenKey failed for %wZ: 0x%x",
                         "LoadConfig", &RootPath, (ULONG)Status);
        return FALSE;
    }

    RootHandle = WdfRegistryWdmGetHandle(Root);
    if (RootHandle == NULL)
    {
        BrokerTraceError("<%s>WdfRegistryWdmGetHandle failed", "LoadConfig");
        goto Exit;
    }

    Status = ZwQueryKey(RootHandle, KeyFullInformation, NULL, 0, &Required);
    if (Status != STATUS_BUFFER_TOO_SMALL)
    {
        BrokerTraceInformation("<%s>Can't retrieve the size of key: 0x%x",
                               "LoadConfig", (ULONG)Status);
        goto Exit;
    }

    Full = ExAllocatePoolWithTag(PagedPool, Required, BROKER_POOL_TAG);
    if (Full == NULL)
    {
        goto Exit;
    }

    Status = ZwQueryKey(RootHandle, KeyFullInformation, Full, Required, &Required);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceInformation("<%s>Can't retrieve the key info: 0x%x",
                               "LoadConfig", (ULONG)Status);
        goto Exit;
    }

    BrokerTraceInformation("<%s>Number of subkeys: %d", "LoadConfig", Full->SubKeys);

    for (Index = 0; Index < Full->SubKeys; ++Index)
    {
        Status = ZwEnumerateKey(RootHandle, Index, KeyBasicInformation, NULL, 0, &Required);
        if (Status != STATUS_BUFFER_TOO_SMALL)
        {
            BrokerTraceInformation("<%s>Can't retrieve the size of key name: 0x%x",
                                   "LoadConfig", (ULONG)Status);
            break;
        }

        Basic = ExAllocatePoolWithTag(NonPagedPoolNx, Required, BROKER_POOL_TAG);
        if (Basic == NULL)
        {
            break;
        }

        Status = ZwEnumerateKey(RootHandle, Index, KeyBasicInformation, Basic, Required, &Required);
        if (!NT_SUCCESS(Status))
        {
            ExFreePoolWithTag(Basic, BROKER_POOL_TAG);

            if (Status == STATUS_NO_MORE_ENTRIES)
            {
                BrokerTraceInformation("<%s>No entries at index: %d", "LoadConfig", Index);
                break;
            }

            BrokerTraceInformation("<%s>Error accessing key at index: %d: 0x%x",
                                   "LoadConfig", Index, (ULONG)Status);
            continue;
        }

        KeyName.Buffer = Basic->Name;
        KeyName.Length = (USHORT)Basic->NameLength;
        KeyName.MaximumLength = KeyName.Length;

        BrokerTraceInformation("<%s>Checking subkey: %wZ", "LoadConfig", &KeyName);

        Status = WdfRegistryOpenKey(Root, &KeyName, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &Key);
        ExFreePoolWithTag(Basic, BROKER_POOL_TAG);

        if (!NT_SUCCESS(Status))
        {
            BrokerTraceError("<%s>WdfRegistryOpenKey failed: 0x%x", "LoadConfig", (ULONG)Status);
            continue;
        }

        RtlZeroMemory(ServiceBuffer, sizeof(ServiceBuffer));
        Service.Buffer = ServiceBuffer;
        Service.Length = 0;
        Service.MaximumLength = sizeof(ServiceBuffer);

        Status = WdfRegistryQueryUnicodeString(Key, &ServiceName, NULL, &Service);
        if (!NT_SUCCESS(Status))
        {
            BrokerTraceError("<%s>WdfRegistryQueryUnicodeString failed for %wZ: 0x%x",
                             "LoadConfig", &ServiceName, (ULONG)Status);
        }

        if (NT_SUCCESS(Status) && RtlEqualUnicodeString(DriverService, &Service, TRUE))
        {
            BrokerTraceInformation("<%s>Loading driver configuration: %wZ",
                                   "LoadConfig", &Service);

            Status = WdfRegistryQueryULong(Key, &VendorName, &Value);
            if (NT_SUCCESS(Status))
            {
                Config->VendorId = (USHORT)Value;
            }
            else
            {
                BrokerTraceError("<%s>WdfRegistryQueryULong failed for %wZ: 0x%x",
                                 "LoadConfig", &VendorName, (ULONG)Status);
            }

            Status = WdfRegistryQueryULong(Key, &ProductName, &Value);
            if (NT_SUCCESS(Status))
            {
                Config->ProductId = (USHORT)Value;
            }
            else
            {
                BrokerTraceError("<%s>WdfRegistryQueryULong failed for %wZ: 0x%x",
                                 "LoadConfig", &ProductName, (ULONG)Status);
            }

            Status = WdfRegistryQueryUnicodeString(Key, &DeviceName, NULL, &Config->DeviceName);
            if (!NT_SUCCESS(Status))
            {
                BrokerTraceError("<%s>WdfRegistryQueryUnicodeString failed for %wZ: 0x%x",
                                 "LoadConfig", &DeviceName, (ULONG)Status);
            }

            Status = WdfRegistryQueryUnicodeString(Key, &SymbolicName, NULL, &Config->SymbolicName);
            if (!NT_SUCCESS(Status))
            {
                BrokerTraceError("<%s>WdfRegistryQueryUnicodeString failed for %wZ: 0x%x",
                                 "LoadConfig", &SymbolicName, (ULONG)Status);
            }

            //
            // Found even if some values were missing; validated below.
            //

            Found = TRUE;
        }

        WdfRegistryClose(Key);

        if (Found)
        {
            break;
        }
    }

Exit:
    if (Full != NULL)
    {
        ExFreePoolWithTag(Full, BROKER_POOL_TAG);
    }

    WdfRegistryClose(Root);

    DeviceNameValid = IsNameTerminated(Config->DeviceBuffer,
                                       RTL_NUMBER_OF(Config->DeviceBuffer));
    SymbolicNameValid = IsNameTerminated(Config->SymbolicBuffer,
                                         RTL_NUMBER_OF(Config->SymbolicBuffer));

    BrokerTraceInformation("<%s>Loaded configuration: <vid: 0x%x pid: 0x%x deviceName: %wZ symbolicName: %wZ>",
                           "LoadConfig", (ULONG)Config->VendorId, (ULONG)Config->ProductId,
                           &Config->DeviceName, &Config->SymbolicName);

    return Found && Config->VendorId != 0 && Config->ProductId != 0 &&
           DeviceNameValid && SymbolicNameValid;
}

static WDFDEVICE
CreateControlObject(
    _In_ WDFDRIVER Driver,
    _In_ PBROKER_CONFIG Config
    )

/*++

Routine Description:

    Creates the named control device, its symbolic link, its parallel
    default queue and the delivery work item (original 004025c8).

Arguments:

    Driver - WDF driver.

    Config - Loaded configuration (device and symbolic names).

Return Value:

    The control device, or NULL.

Notes:

    A symbolic link failure is traced and ignored, as in the original.

    On queue or work-item failure the original still calls
    WdfControlFinishInitializing and returns the half-built device, whose
    lists are not yet initialized.  This routine initializes the context
    first, deletes the device and returns NULL instead.

--*/

{
    DECLARE_CONST_UNICODE_STRING(Security, BROKER_CONTROL_SDDL);
    PWDFDEVICE_INIT Init;
    WDFDEVICE Device = NULL;
    PBROKER_CONTROL_CONTEXT Context;
    WDF_FILEOBJECT_CONFIG FileConfig;
    WDF_OBJECT_ATTRIBUTES Attributes;
    WDF_IO_QUEUE_CONFIG QueueConfig;
    WDF_WORKITEM_CONFIG WorkConfig;
    NTSTATUS Status;

    BrokerTraceInformation("<%s>", "CreateControlObject");

    Init = WdfControlDeviceInitAllocate(Driver, &Security);
    if (Init == NULL)
    {
        BrokerTraceError("<%s>WdfControlDeviceInitAllocate failed", "CreateControlObject");
        return NULL;
    }

    Status = WdfDeviceInitAssignName(Init, &Config->DeviceName);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>WdfDeviceInitAssignName failed: 0x%x",
                         "CreateControlObject", (ULONG)Status);
        WdfDeviceInitFree(Init);
        return NULL;
    }

    //
    // Services are removed when their file object closes (EvtFileClose).
    // File callbacks use no WDF synchronization.
    //

    WDF_FILEOBJECT_CONFIG_INIT(&FileConfig, OnDeviceFileCreate, OnFileClose,
                               WDF_NO_EVENT_CALLBACK);
    WDF_OBJECT_ATTRIBUTES_INIT(&Attributes);
    Attributes.SynchronizationScope = WdfSynchronizationScopeNone;
    WdfDeviceInitSetFileObjectConfig(Init, &FileConfig, &Attributes);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, BROKER_CONTROL_CONTEXT);
    Attributes.EvtDestroyCallback = OnControlDeviceDestroy;

    Status = WdfDeviceCreate(&Init, &Attributes, &Device);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>WdfDeviceCreate failed: 0x%x", "CreateControlObject", (ULONG)Status);
        WdfDeviceInitFree(Init);
        return NULL;
    }

    Context = BrokerGetControlContext(Device);
    BrokerTraceInformation("<%s>Created control device: 0x%p", "CreateControlObject", Device);

    RtlZeroMemory(Context, sizeof(*Context));
    Context->Device = Device;
    KeInitializeSpinLock(&Context->ServiceLock);
    InitializeListHead(&Context->Services);
    KeInitializeSpinLock(&Context->OutgoingLock);
    InitializeListHead(&Context->Outgoing);

    Status = WdfDeviceCreateSymbolicLink(Device, &Config->SymbolicName);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>WdfDeviceCreateSymbolicLink failed: 0x%x",
                         "CreateControlObject", (ULONG)Status);
    }
    else
    {
        BrokerTraceInformation("<%s>WdfDeviceCreateSymbolicLink success", "CreateControlObject");
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&QueueConfig, WdfIoQueueDispatchParallel);
    QueueConfig.PowerManaged = WdfFalse;
    QueueConfig.EvtIoDeviceControl = OnDeviceControl;

    Status = WdfIoQueueCreate(Device, &QueueConfig, WDF_NO_OBJECT_ATTRIBUTES, &Context->Queue);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>Error creating WDF default queue: 0x%x",
                         "CreateControlObject", (ULONG)Status);
        WdfObjectDelete(Device);
        return NULL;
    }

    //
    // The work item is serialized with its parent (the control device).
    //

    WDF_WORKITEM_CONFIG_INIT(&WorkConfig, ProcessServiceMessageWorkItem);
    WDF_OBJECT_ATTRIBUTES_INIT(&Attributes);
    Attributes.ParentObject = Device;

    Status = WdfWorkItemCreate(&WorkConfig, &Attributes, &Context->WorkItem);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>Error creating WDF read work item object: 0x%x",
                         "CreateControlObject", (ULONG)Status);
        WdfObjectDelete(Device);
        return NULL;
    }

    WdfControlFinishInitializing(Device);

    return Device;
}

VOID
OnContextCleanup(
    _In_ WDFOBJECT Object
    )

/*++

Routine Description:

    EvtCleanupCallback of the WDF driver object (original 00402830).
    Unregisters the ETW provider.

--*/

{
    UNREFERENCED_PARAMETER(Object);

    BrokerTraceInformation("<%s>", "OnContextCleanup");
    BrokerTraceUnregister();
}

VOID
OnDestroy(
    _In_ WDFOBJECT Object
    )

/*++

Routine Description:

    EvtDestroyCallback of the HID device (original 00402338).  Deletes the
    associated control device, which in turn frees all services.

--*/

{
    PBROKER_HID_CONTEXT Context = BrokerGetHidContext(Object);

    BrokerTraceInformation("<%s>", "OnDestroy");

    if (Context->ControlDevice != NULL)
    {
        WdfObjectDelete(Context->ControlDevice);
    }
}

NTSTATUS
OnDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )

/*++

Routine Description:

    EvtDriverDeviceAdd (original 00408000).  Loads the configuration,
    creates the control device and then the HID device with a parallel
    default queue and a manual queue for pending reads.  The HID device is
    not the power policy owner (mshidkmdf is).

Return Value:

    STATUS_SUCCESS, STATUS_INVALID_PARAMETER (no usable configuration or no
    control device) or a WDF failure status.

Notes:

    The original links the two devices only after both HID queues exist, so
    a failure there, or in WdfDeviceCreate, leaves its control device alive
    and unlinked.  This routine deletes the control device on those paths
    (directly, or through OnDestroy).

--*/

{
    BROKER_CONFIG Config;
    WDF_OBJECT_ATTRIBUTES Attributes;
    WDF_IO_QUEUE_CONFIG QueueConfig;
    WDFDEVICE Device = NULL;
    WDFDEVICE ControlDevice;
    PBROKER_HID_CONTEXT Hid;
    NTSTATUS Status;

    BrokerTraceInformation("<%s>", "OnDeviceAdd");

    if (!LoadConfig(Driver, &Config))
    {
        Status = STATUS_INVALID_PARAMETER;
        BrokerTraceError("<%s>LoadConfig failed: 0x%x", "OnDeviceAdd", (ULONG)Status);
        goto Exit;
    }

    ControlDevice = CreateControlObject(Driver, &Config);
    if (ControlDevice == NULL)
    {
        //
        // The original returns here without the final trace.
        //

        return STATUS_INVALID_PARAMETER;
    }

    WdfDeviceInitSetPowerPolicyOwnership(DeviceInit, FALSE);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, BROKER_HID_CONTEXT);
    Attributes.EvtDestroyCallback = OnDestroy;

    Status = WdfDeviceCreate(&DeviceInit, &Attributes, &Device);
    if (!NT_SUCCESS(Status))
    {
        Device = NULL;
        BrokerTraceError("<%s>WdfDeviceCreate failed with status code: 0x%x",
                         "OnDeviceAdd", (ULONG)Status);
        WdfObjectDelete(ControlDevice);
        goto Exit;
    }

    Hid = BrokerGetHidContext(Device);
    RtlZeroMemory(Hid, sizeof(*Hid));
    Hid->VendorId = Config.VendorId;
    Hid->ProductId = Config.ProductId;
    Hid->Device = Device;
    Hid->ControlDevice = ControlDevice;
    BrokerGetControlContext(ControlDevice)->HidDevice = Device;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&QueueConfig, WdfIoQueueDispatchParallel);
    QueueConfig.PowerManaged = WdfFalse;
    QueueConfig.EvtIoInternalDeviceControl = OnInternalDeviceControl;

    Status = WdfIoQueueCreate(Device, &QueueConfig, WDF_NO_OBJECT_ATTRIBUTES, &Hid->Queue);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>Error creating WDF default queue: 0x%x",
                         "OnDeviceAdd", (ULONG)Status);
        goto Exit;
    }

    WDF_IO_QUEUE_CONFIG_INIT(&QueueConfig, WdfIoQueueDispatchManual);
    QueueConfig.PowerManaged = WdfFalse;

    Status = WdfIoQueueCreate(Device, &QueueConfig, WDF_NO_OBJECT_ATTRIBUTES, &Hid->PendingReads);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>Error creating WDF read request queue: 0x%x",
                         "OnDeviceAdd", (ULONG)Status);
    }

Exit:
    //
    // The original emits this on success and on every failure after
    // LoadConfig, with a NULL device when none was created.
    //

    BrokerTraceInformation("<%s>Created device: 0x%p", "OnDeviceAdd", Device);

    return Status;
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )

/*++

Routine Description:

    Driver entry (original 00409000).  Registers the ETW provider, creates
    the WDF driver and reports the root device that PnP enumerates as the
    HID device.

Return Value:

    The WdfDriverCreate or IoReportRootDevice status.

--*/

{
    WDF_DRIVER_CONFIG Config;
    WDF_OBJECT_ATTRIBUTES Attributes;
    NTSTATUS Status;

    (VOID)BrokerTraceRegister();
    BrokerTraceInformation("<%s>", "DriverEntry");

    WDF_DRIVER_CONFIG_INIT(&Config, OnDeviceAdd);
    Config.DriverPoolTag = BROKER_POOL_TAG;

    WDF_OBJECT_ATTRIBUTES_INIT(&Attributes);
    Attributes.EvtCleanupCallback = OnContextCleanup;

    Status = WdfDriverCreate(DriverObject, RegistryPath, &Attributes,
                             &Config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>Error creating WDF driver object: 0x%x", "DriverEntry", (ULONG)Status);
        BrokerTraceUnregister();
        return Status;
    }

    Status = IoReportRootDevice(DriverObject);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>Error reporting device as root device: 0x%x",
                         "DriverEntry", (ULONG)Status);
    }

    return Status;
}
