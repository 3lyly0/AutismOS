#ifndef XHCI_H
#define XHCI_H

#include "types.h"

/*
 * Minimal xHCI (USB 3) host controller driver with USB HID boot-protocol
 * keyboard and mouse support. Polling based: usb_poll() drives the event
 * ring and the per-port bring-up state machine.
 */

void usb_xhci_init(void);
int usb_xhci_selftest(void);
void usb_poll(void);
void usb_draw_status(void);
const char* usb_get_status_text(void);
uint32 usb_get_status_version(void);

#endif
