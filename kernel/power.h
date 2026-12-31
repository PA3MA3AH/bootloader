#ifndef CFOS_POWER_H
#define CFOS_POWER_H
/* Returns only on failure. Power-off currently supports QEMU PC/Q35. */
int power_stop(int reboot);
#endif
