#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

static void show(const char *label, const uint8_t *ip) {
    printf("%s %u.%u.%u.%u\n",label,ip[0],ip[1],ip[2],ip[3]);
}
int main(int argc, char **argv) {
    if (!argc) return 2;
    const char *name = strrchr(argv[0],'/');
    name = name ? name+1 : argv[0];
    if (!strncmp(name,"ping",4)) {
        if (argc != 2) { puts("usage: ping HOST"); return 2; }
        unsigned long long start = cfos_gettime_ms();
        if (cf_ping(argv[1])) { perror("ping"); return 1; }
        printf("reply from %s (%llu ms including lookup)\n",argv[1],cfos_gettime_ms()-start);
        return 0;
    }
    if (!strncmp(name,"resolve",7)) {
        uint8_t ip[4];
        if (argc != 2) { puts("usage: resolve HOST"); return 2; }
        if (cf_resolve(argv[1],ip)) { perror("resolve"); return 1; }
        show(argv[1],ip);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1],"dhcp")) {
        if (cf_dhcp()) { perror("dhcp"); return 1; }
    } else if (argc != 1) { puts("usage: net [dhcp]"); return 2; }
    puts("lo 127.0.0.1");
    struct cf_netinfo cfg;
    if (cf_netinfo(&cfg)) { puts("no Ethernet interface"); return 1; }
    show(cfg.driver,cfg.ip);
    show("mask",cfg.mask);
    show("gateway",cfg.gateway);
    show("dns",cfg.dns);
    return 0;
}
