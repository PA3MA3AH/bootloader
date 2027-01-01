#ifndef CFOS_LWIP_ARCH_H
#define CFOS_LWIP_ARCH_H
#define LWIP_NO_INTTYPES_H 1
#define LWIP_NO_CTYPE_H 1
#define LWIP_NO_UNISTD_H 1
#define LWIP_PLATFORM_DIAG(x) ((void)0)
#define LWIP_PLATFORM_ASSERT(x) panic(x)
void panic(const char *) __attribute__((noreturn));
unsigned net_random(void);
#define LWIP_RAND() net_random()
#endif
