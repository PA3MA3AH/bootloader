#ifndef CFOS_RTL8125_H
#define CFOS_RTL8125_H
#include <stdint.h>
int rtl8125_init(uint8_t mac[6]);
int rtl8125_send(const void *data, uint16_t len);
int rtl8125_receive(void *data, uint32_t cap, uint32_t *len);
#endif
