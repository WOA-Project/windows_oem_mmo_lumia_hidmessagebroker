/*++

Module Name:

    broker_ioctl.h

Abstract:

    Private control-device I/O control codes.

    All four use FILE_DEVICE_UNKNOWN, METHOD_BUFFERED and FILE_ANY_ACCESS;
    the original dispatcher (OnDeviceControl, 00403000) compares against
    0x222004, 0x222008, 0x22200c and 0x222010.  Access is further limited by
    the control device's SDDL (see CreateControlObject).

--*/

#ifndef BROKER_IOCTL_H
#define BROKER_IOCTL_H

//
// In: BROKER_REGISTRATION_SIZE bytes (ServiceId, event handle).  Registers
// the service for the calling file object.
//

#define BROKER_IOCTL_REGISTER \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)

//
// In: ServiceId (1).  Unregisters a service owned by the caller.
//

#define BROKER_IOCTL_UNREGISTER \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)

//
// In: ServiceId (1).  Out: payload of the oldest incoming message.
//

#define BROKER_IOCTL_RECEIVE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)

//
// In: ServiceId (1), PayloadLength (2), payload.  Queues an input report.
//

#define BROKER_IOCTL_SEND \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)

#endif // BROKER_IOCTL_H
