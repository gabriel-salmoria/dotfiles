#ifndef WLNOTIFY_UDEV_USB_H
#define WLNOTIFY_UDEV_USB_H

#include "store.h"
#include <stdbool.h>

typedef struct WlnUsb WlnUsb;

typedef void (*WlnUsbNotifyCb)(void *ud, WlnIncoming *in);

WlnUsb *wln_usb_create(WlnUsbNotifyCb cb, void *ud);
void    wln_usb_destroy(WlnUsb *u);

int  wln_usb_get_fd(WlnUsb *u);
void wln_usb_dispatch(WlnUsb *u);

/* Mount (if needed) via udisksctl and open mountpoint in wlfm (detached, non-blocking) */
void wln_usb_open(const char *devname);

#endif
