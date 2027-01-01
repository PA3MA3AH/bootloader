#ifndef CFOS_XHCI_H
#define CFOS_XHCI_H
#include "console.h"

/* Boot-time enumeration of directly connected USB HID boot keyboards. */
int xhci_keyboard_init(CONSOLE *con);
int xhci_keyboard_active(void);
void xhci_keyboard_poll(void);
void xhci_service(void);
uint64_t boot_deadline_ms(unsigned ms);
int boot_expired(uint64_t deadline);
#endif
