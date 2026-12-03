#include "broker_driver.h"

typedef struct _BROKER_IDENTITY
{
    USHORT VendorId;
    USHORT ProductId;
    UNICODE_STRING DeviceName;
    UNICODE_STRING SymbolicName;
    WCHAR DeviceBuffer[64];
    WCHAR SymbolicBuffer[64];
} BROKER_IDENTITY, *PBROKER_IDENTITY;

static BOOLEAN
BrokerHasTerminatedName(
    const WCHAR *Buffer,
    size_t Count
    )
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
BrokerFindIdentity(
    WDFDRIVER Driver,
    PBROKER_IDENTITY Identity
    )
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
    WCHAR ServiceBuffer[64];
    UNICODE_STRING Service;
    PUNICODE_STRING DriverService;
    ULONG Required = 0;
    ULONG Index;
    ULONG Value;
    NTSTATUS Status;
    BOOLEAN Found = FALSE;
    BOOLEAN DeviceNameValid;
    BOOLEAN SymbolicNameValid;

    RtlZeroMemory(Identity, sizeof(*Identity));
    Identity->DeviceName.Buffer = Identity->DeviceBuffer;
    Identity->DeviceName.MaximumLength = sizeof(Identity->DeviceBuffer);
    Identity->SymbolicName.Buffer = Identity->SymbolicBuffer;
    Identity->SymbolicName.MaximumLength = sizeof(Identity->SymbolicBuffer);
    /* Match the WDM service key name, not the root hardware ID or package index. */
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
                Identity->VendorId = (USHORT)Value;
            }
            else
            {
                BrokerTraceError("<%s>WdfRegistryQueryULong failed for %wZ: 0x%x",
                                 "LoadConfig", &VendorName, (ULONG)Status);
            }
            Status = WdfRegistryQueryULong(Key, &ProductName, &Value);
            if (NT_SUCCESS(Status))
            {
                Identity->ProductId = (USHORT)Value;
            }
            else
            {
                BrokerTraceError("<%s>WdfRegistryQueryULong failed for %wZ: 0x%x",
                                 "LoadConfig", &ProductName, (ULONG)Status);
            }
            Status = WdfRegistryQueryUnicodeString(Key, &SymbolicName, NULL, &Identity->SymbolicName);
            if (!NT_SUCCESS(Status))
            {
                BrokerTraceError("<%s>WdfRegistryQueryUnicodeString failed for %wZ: 0x%x",
                                 "LoadConfig", &SymbolicName, (ULONG)Status);
            }
            Status = WdfRegistryQueryUnicodeString(Key, &DeviceName, NULL, &Identity->DeviceName);
            if (!NT_SUCCESS(Status))
            {
                BrokerTraceError("<%s>WdfRegistryQueryUnicodeString failed for %wZ: 0x%x",
                                 "LoadConfig", &DeviceName, (ULONG)Status);
            }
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
    DeviceNameValid = BrokerHasTerminatedName(Identity->DeviceBuffer,
                                             RTL_NUMBER_OF(Identity->DeviceBuffer));
    SymbolicNameValid = BrokerHasTerminatedName(Identity->SymbolicBuffer,
                                               RTL_NUMBER_OF(Identity->SymbolicBuffer));
    BrokerTraceInformation("<%s>Loaded configuration: <vid: 0x%x pid: 0x%x deviceName: %wZ symbolicName: %wZ>",
                           "LoadConfig", (ULONG)Identity->VendorId, (ULONG)Identity->ProductId,
                           &Identity->DeviceName, &Identity->SymbolicName);
    return Found && Identity->VendorId != 0 && Identity->ProductId != 0 &&
           DeviceNameValid && SymbolicNameValid;
}

static WDFDEVICE
BrokerCreateControlDevice(
    WDFDRIVER Driver,
    PBROKER_IDENTITY Identity
    )
{
    DECLARE_CONST_UNICODE_STRING(Security, L"D:P(A;;GA;;;SY)(A;;GRGWGX;;;BA)(A;;GRGW;;;WD)(A;;GR;;;RC)");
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
    Status = WdfDeviceInitAssignName(Init, &Identity->DeviceName);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>WdfDeviceInitAssignName failed: 0x%x",
                         "CreateControlObject", (ULONG)Status);
        WdfDeviceInitFree(Init);
        return NULL;
    }
    WDF_FILEOBJECT_CONFIG_INIT(&FileConfig, BrokerEvtFileCreate, WDF_NO_EVENT_CALLBACK,
                               BrokerEvtFileCleanup);
    WDF_OBJECT_ATTRIBUTES_INIT(&Attributes);
    Attributes.SynchronizationScope = WdfSynchronizationScopeNone;
    WdfDeviceInitSetFileObjectConfig(Init, &FileConfig, &Attributes);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, BROKER_CONTROL_CONTEXT);
    Attributes.EvtCleanupCallback = BrokerEvtControlCleanup;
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
    KeInitializeSpinLock(&Context->ClientLock);
    InitializeListHead(&Context->Clients);
    KeInitializeSpinLock(&Context->OutgoingLock);
    InitializeListHead(&Context->Outgoing);
    /* The original continues even if creation of this symbolic link fails. */
    Status = WdfDeviceCreateSymbolicLink(Device, &Identity->SymbolicName);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>WdfDeviceCreateSymbolicLink failed: 0x%x",
                         "CreateControlObject", (ULONG)Status);
    }
    else
    {
        BrokerTraceInformation("<%s>WdfDeviceCreateSymbolicLink success", "CreateControlObject");
    }
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&QueueConfig, WdfIoQueueDispatchSequential);
    QueueConfig.PowerManaged = WdfFalse;
    QueueConfig.EvtIoDeviceControl = BrokerEvtControlIoctl;
    Status = WdfIoQueueCreate(Device, &QueueConfig, WDF_NO_OBJECT_ATTRIBUTES, &Context->Queue);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>Error creating WDF default queue: 0x%x",
                         "CreateControlObject", (ULONG)Status);
        WdfObjectDelete(Device);
        return NULL;
    }
    WDF_WORKITEM_CONFIG_INIT(&WorkConfig, BrokerEvtWorkItem);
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
BrokerEvtDriverCleanup(
    WDFOBJECT Object
    )
{
    UNREFERENCED_PARAMETER(Object);
    BrokerTraceInformation("<%s>", "OnContextCleanup");
    BrokerTraceUnregister();
}

VOID
BrokerEvtHidCleanup(
    WDFOBJECT Object
    )
{
    PBROKER_HID_CONTEXT Context = BrokerGetHidContext(Object);

    BrokerTraceInformation("<%s>", "OnDestroy");
    if (Context->ControlDevice != NULL)
    {
        WdfObjectDelete(Context->ControlDevice);
    }
}

NTSTATUS
BrokerEvtDeviceAdd(
    WDFDRIVER Driver,
    PWDFDEVICE_INIT DeviceInit
    )
{
    BROKER_IDENTITY Identity;
    WDF_OBJECT_ATTRIBUTES Attributes;
    WDF_IO_QUEUE_CONFIG QueueConfig;
    WDFDEVICE Device;
    WDFDEVICE ControlDevice;
    PBROKER_HID_CONTEXT Hid;
    NTSTATUS Status;

    BrokerTraceInformation("<%s>", "OnDeviceAdd");
    if (!BrokerFindIdentity(Driver, &Identity))
    {
        BrokerTraceError("<%s>LoadConfig failed: 0x%x", "OnDeviceAdd",
                         (ULONG)STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    ControlDevice = BrokerCreateControlDevice(Driver, &Identity);
    if (ControlDevice == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    WdfDeviceInitSetPowerPolicyOwnership(DeviceInit, FALSE);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attributes, BROKER_HID_CONTEXT);
    Attributes.EvtCleanupCallback = BrokerEvtHidCleanup;
    Status = WdfDeviceCreate(&DeviceInit, &Attributes, &Device);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>WdfDeviceCreate failed with status code: 0x%x",
                         "OnDeviceAdd", (ULONG)Status);
        WdfObjectDelete(ControlDevice);
        return Status;
    }
    Hid = BrokerGetHidContext(Device);
    RtlZeroMemory(Hid, sizeof(*Hid));
    Hid->VendorId = Identity.VendorId;
    Hid->ProductId = Identity.ProductId;
    Hid->Device = Device;
    Hid->ControlDevice = ControlDevice;
    BrokerGetControlContext(ControlDevice)->HidDevice = Device;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&QueueConfig, WdfIoQueueDispatchSequential);
    QueueConfig.PowerManaged = WdfFalse;
    QueueConfig.EvtIoInternalDeviceControl = BrokerEvtHidIoctl;
    Status = WdfIoQueueCreate(Device, &QueueConfig, WDF_NO_OBJECT_ATTRIBUTES, &Hid->Queue);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>Error creating WDF default queue: 0x%x",
                         "OnDeviceAdd", (ULONG)Status);
        return Status;
    }
    WDF_IO_QUEUE_CONFIG_INIT(&QueueConfig, WdfIoQueueDispatchManual);
    QueueConfig.PowerManaged = WdfFalse;
    Status = WdfIoQueueCreate(Device, &QueueConfig, WDF_NO_OBJECT_ATTRIBUTES, &Hid->PendingReads);
    if (!NT_SUCCESS(Status))
    {
        BrokerTraceError("<%s>Error creating WDF read request queue: 0x%x",
                         "OnDeviceAdd", (ULONG)Status);
    }
    BrokerTraceInformation("<%s>Created device: 0x%p", "OnDeviceAdd", Device);
    return Status;
}

NTSTATUS
DriverEntry(
    PDRIVER_OBJECT DriverObject,
    PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG Config;
    WDF_OBJECT_ATTRIBUTES Attributes;
    NTSTATUS Status;

    (VOID)BrokerTraceRegister();
    BrokerTraceInformation("<%s>", "DriverEntry");
    WDF_DRIVER_CONFIG_INIT(&Config, BrokerEvtDeviceAdd);
    Config.DriverPoolTag = BROKER_POOL_TAG;
    WDF_OBJECT_ATTRIBUTES_INIT(&Attributes);
    Attributes.EvtCleanupCallback = BrokerEvtDriverCleanup;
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
