/* lwIP raw API. This single-CPU port serializes callbacks and PCB changes
 * with IF clear. Never sleep while holding the stack or retain user pointers. */
#include "sockets.h"
#include "net.h"
#include "process.h"
#include "syscall.h"
#include "usercopy.h"
#include "sync.h"
#include "lwip/init.h"
#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/etharp.h"
#include "lwip/timeouts.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "netif/ethernet.h"
#include <string.h>

enum { BASE = 64, MAX_SOCKETS = 24, PENDING = 4 };
typedef struct endpoint {
    unsigned refs, state, count, backlog;
    struct tcp_pcb *tcp;
    struct udp_pcb *udp;
    struct endpoint *waiting[PENDING];
    struct pbuf *rx[PENDING];
    struct cf_addr from[PENDING];
    int eof, error;
} endpoint_t;
enum { NEW, CONNECTING, CONNECTED, LISTENING };
static endpoint_t sockets[MAX_SOCKETS];
static struct netif eth;
static int started, attached, pumping;
static mutex_t control;

static ip_addr_t address(const uint8_t bytes[4]) {
    ip_addr_t ip;
    memcpy(&ip.addr,bytes,4);
    return ip;
}

static err_t output(struct netif *n, struct pbuf *p) {
    (void)n;
    static uint8_t data[1518];
    if (p->tot_len > sizeof data || pbuf_copy_partial(p,data,p->tot_len,0) != p->tot_len)
        return ERR_BUF;
    return net_send_frame(data,p->tot_len) ? ERR_OK : ERR_IF;
}

static err_t ethernet_init(struct netif *n) {
    n->name[0] = 'e'; n->name[1] = 'n';
    n->hwaddr_len = 6;
    memcpy(n->hwaddr,net_get_config()->mac,6);
    n->mtu = 1500;
    n->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    n->output = etharp_output;
    n->linkoutput = output;
    return ERR_OK;
}

static void status(struct netif *n) {
    if (!dhcp_supplied_address(n)) return;
    NET_CONFIG *cfg = net_get_config();
    memcpy(cfg->ip,&n->ip_addr,4);
    memcpy(cfg->netmask,&n->netmask,4);
    memcpy(cfg->gateway,&n->gw,4);
    memcpy(cfg->dns,dns_getserver(0),4);
    cfg->configured = 1;
    net_arp_clear();
}

void socket_ip_changed(void) {
    if (!attached) return;
    uint64_t flags = irq_save();
    NET_CONFIG *cfg = net_get_config();
    ip_addr_t ip = address(cfg->ip), mask = address(cfg->netmask), gw = address(cfg->gateway);
    dhcp_stop(&eth);
    netif_set_addr(&eth,&ip,&mask,&gw);
    irq_restore(flags);
}

static void start(void) {
    if (started) return;
    uint64_t flags = irq_save();
    if (!started) {
        lwip_init();
        started = 1;
    }
    irq_restore(flags);
}

static int attach(void) {
    if (attached) return 1;
    if (!net_attach()) return 0;
    uint64_t flags = irq_save();
    NET_CONFIG *cfg = net_get_config();
    ip_addr_t ip = address(cfg->ip), mask = address(cfg->netmask), gw = address(cfg->gateway);
    if (netif_add(&eth,&ip,&mask,&gw,NULL,ethernet_init,ethernet_input)) {
        attached = 1;
        netif_set_default(&eth);
        netif_set_status_callback(&eth,status);
        netif_set_link_up(&eth);
        netif_set_up(&eth);
    }
    irq_restore(flags);
    return attached;
}

int socket_input(const void *data, unsigned len) {
    if (!attached) return 0;
    if (len <= 1518) {
        struct pbuf *p = pbuf_alloc(PBUF_RAW,len,PBUF_POOL);
        if (p && (pbuf_take(p,data,len) != ERR_OK || eth.input(p,&eth) != ERR_OK))
            pbuf_free(p);
    }
    return 1;
}

void socket_service(void) {
    if (!started) return;
    uint64_t flags = irq_save();
    if (!pumping) {
        pumping = 1;
        if (attached) net_poll();
        netif_poll_all();
        sys_check_timeouts();
        pumping = 0;
    }
    irq_restore(flags);
}

static endpoint_t *allocate(void) {
    for (unsigned i = 0; i < MAX_SOCKETS; ++i) if (!sockets[i].refs) {
        sockets[i] = (endpoint_t){.refs=1};
        return sockets+i;
    }
    return NULL;
}

static void udp_input_cb(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                         const ip_addr_t *src, u16_t port) {
    (void)pcb;
    endpoint_t *s = arg;
    if (s->count == PENDING) { pbuf_free(p); return; }
    unsigned i = s->count++;
    s->rx[i] = p;
    memcpy(s->from[i].ip,src,4);
    s->from[i].port = port;
}

static void tcp_error_cb(void *arg, err_t err) {
    (void)err;
    endpoint_t *s = arg;
    s->tcp = NULL;
    s->error = 1;
}

static err_t tcp_input_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    (void)pcb; (void)err;
    endpoint_t *s = arg;
    if (!p) s->eof = 1;
    else if (!s->rx[0]) s->rx[0] = p;
    else pbuf_cat(s->rx[0],p);
    return ERR_OK;
}

static void setup_tcp(endpoint_t *s, struct tcp_pcb *pcb) {
    s->tcp = pcb;
    tcp_arg(pcb,s);
    tcp_err(pcb,tcp_error_cb);
    tcp_recv(pcb,tcp_input_cb);
}

static err_t connected(void *arg, struct tcp_pcb *pcb, err_t err) {
    (void)pcb;
    endpoint_t *s = arg;
    if (err == ERR_OK) s->state = CONNECTED;
    else s->error = 1;
    return ERR_OK;
}

static err_t incoming(void *arg, struct tcp_pcb *pcb, err_t err) {
    endpoint_t *listener = arg;
    if (!listener || !pcb || err != ERR_OK || listener->count >= listener->backlog)
        return ERR_MEM;
    endpoint_t *s = allocate();
    if (!s) return ERR_MEM;
    setup_tcp(s,pcb);
    s->state = CONNECTED;
    listener->waiting[listener->count++] = s;
    return ERR_OK;
}

int socket_handle(int h) { return h <= -BASE && h > -BASE-MAX_SOCKETS; }
static endpoint_t *lookup(int h) {
    return socket_handle(h) && sockets[-h-BASE].refs ? &sockets[-h-BASE] : NULL;
}
int socket_dup(int h) {
    uint64_t flags = irq_save();
    endpoint_t *s = lookup(h);
    if (s) ++s->refs;
    irq_restore(flags);
    return s != NULL;
}
static void drop(endpoint_t *s) {
    if (--s->refs) return;
    if (s->udp) udp_remove(s->udp);
    if (s->tcp) {
        tcp_arg(s->tcp,NULL);
        if (s->state == LISTENING) {
            tcp_accept(s->tcp,NULL);
            while (s->count) drop(s->waiting[--s->count]);
        } else {
            tcp_recv(s->tcp,NULL);
            tcp_err(s->tcp,NULL);
        }
        if (tcp_close(s->tcp) != ERR_OK) tcp_abort(s->tcp);
    }
    for (unsigned i = 0; i < PENDING; ++i) if (s->rx[i]) pbuf_free(s->rx[i]);
}
int socket_close(int h) {
    uint64_t flags = irq_save();
    endpoint_t *s = lookup(h);
    if (s) drop(s);
    irq_restore(flags);
    return s != NULL;
}

int socket_events(int h) {
    socket_service();
    uint64_t flags = irq_save();
    endpoint_t *s = lookup(h);
    int r = CF_POLLNVAL;
    if (s) {
        r = (s->rx[0] || s->eof || s->count ? CF_POLLIN : 0) |
            (s->eof ? CF_POLLHUP : 0) | (s->error ? CF_POLLERR : 0);
        if (s->udp || (s->tcp && s->state == CONNECTED && tcp_sndbuf(s->tcp)))
            r |= CF_POLLOUT;
    }
    irq_restore(flags);
    return r;
}

static int install(process_t *p, endpoint_t *s) {
    for (unsigned i = 0; i < p->limits[CF_RLIMIT_NOFILE].rlim_cur; ++i)
        if (p->files[i] == FD_UNUSED) {
            p->files[i] = -BASE - (int)(s-sockets);
            return i;
        }
    return -CF_EMFILE;
}

static int create(process_t *p, uint64_t type) {
    if (type != CF_DGRAM && type != CF_STREAM) return -CF_EINVAL;
    endpoint_t *s = allocate();
    if (!s) return -CF_ENOMEM;
    if (type == CF_DGRAM) {
        s->udp = udp_new();
        if (s->udp) udp_recv(s->udp,udp_input_cb,s);
    } else {
        struct tcp_pcb *pcb = tcp_new();
        if (pcb) setup_tcp(s,pcb);
    }
    int fd = s->udp || s->tcp ? install(p,s) : -CF_ENOMEM;
    if (fd < 0) drop(s);
    return fd;
}

static int receive(endpoint_t *s, uint8_t *buf, unsigned len, struct cf_addr *peer) {
    if (s->state == LISTENING || (!s->udp && s->state != CONNECTED)) return -CF_EINVAL;
    struct pbuf *p = s->rx[0];
    if (!p) return s->eof ? 0 : -CF_EAGAIN;
    unsigned n = pbuf_copy_partial(p,buf,len,0);
    if (s->udp) {
        *peer = s->from[0];
        pbuf_free(p);
        for (unsigned i = 1; i < s->count; ++i) {
            s->rx[i-1] = s->rx[i];
            s->from[i-1] = s->from[i];
        }
        s->rx[--s->count] = NULL;
    } else {
        memcpy(peer->ip,&s->tcp->remote_ip,4);
        peer->port = s->tcp->remote_port;
        s->rx[0] = pbuf_free_header(p,n);
        tcp_recved(s->tcp,n);
    }
    return n;
}

static int operation(process_t *p, endpoint_t *s, uint64_t op, uint8_t *buf, unsigned len,
                     struct cf_addr *peer, int explicit_peer, int retry) {
    if (!s) return -CF_EBADF;
    if (s->error) return -CF_EPIPE;
    ip_addr_t ip = address(peer->ip);
    err_t err;
    switch (op) {
    case CF_BIND:
        if (s->state != NEW) return -CF_EINVAL;
        if (peer->port && peer->port < 1024 && p->euid) return -CF_EACCES;
        err = s->udp ? udp_bind(s->udp,&ip,peer->port) : tcp_bind(s->tcp,&ip,peer->port);
        return err == ERR_OK ? 0 : -CF_EBUSY;
    case CF_CONNECT:
        if (!peer->port) return -CF_EINVAL;
        if (s->udp) return udp_connect(s->udp,&ip,peer->port) == ERR_OK ? 0 : -CF_EIO;
        if (retry) return s->state == CONNECTED ? 0 : -CF_EAGAIN;
        if (s->state != NEW) return -CF_EBUSY;
        if (tcp_connect(s->tcp,&ip,peer->port,connected) != ERR_OK) return -CF_EIO;
        s->state = CONNECTING;
        return -CF_EAGAIN;
    case CF_LISTEN: {
        if (s->udp || s->state != NEW || !s->tcp->local_port || !len) return -CF_EINVAL;
        s->backlog = len > PENDING ? PENDING : len;
        struct tcp_pcb *pcb = tcp_listen_with_backlog(s->tcp,s->backlog);
        if (!pcb) return -CF_ENOMEM;
        s->tcp = pcb;
        s->state = LISTENING;
        tcp_arg(pcb,s);
        tcp_accept(pcb,incoming);
        return 0;
    }
    case CF_ACCEPT: {
        if (s->state != LISTENING) return -CF_EINVAL;
        if (!s->count) return -CF_EAGAIN;
        endpoint_t *child = s->waiting[0];
        int fd = child->error ? -CF_EPIPE : install(p,child);
        if (fd == -CF_EMFILE) return fd;
        for (unsigned i = 1; i < s->count; ++i) s->waiting[i-1] = s->waiting[i];
        --s->count;
        if (fd < 0) drop(child);
        else {
            memcpy(peer->ip,&child->tcp->remote_ip,4);
            peer->port = child->tcp->remote_port;
        }
        return fd;
    }
    case CF_SEND:
        if (s->udp) {
            if (len > 1472 || !(explicit_peer ? peer->port : s->udp->remote_port)) return -CF_EINVAL;
            struct pbuf *b = pbuf_alloc(PBUF_TRANSPORT,len,PBUF_RAM);
            if (!b) return -CF_ENOMEM;
            err = pbuf_take(b,buf,len);
            if (!err) err = explicit_peer ? udp_sendto(s->udp,b,&ip,peer->port) : udp_send(s->udp,b);
            pbuf_free(b);
            return err == ERR_OK ? (int)len : -CF_EIO;
        }
        if (s->state != CONNECTED || explicit_peer) return -CF_EINVAL;
        if (len > tcp_sndbuf(s->tcp)) len = tcp_sndbuf(s->tcp);
        if (!len) return -CF_EAGAIN;
        err = tcp_write(s->tcp,buf,len,TCP_WRITE_FLAG_COPY);
        if (err) return err == ERR_MEM ? -CF_EAGAIN : -CF_EPIPE;
        tcp_output(s->tcp);
        return len;
    case CF_RECV: return receive(s,buf,len,peer);
    default: return -CF_EINVAL;
    }
}

static int configure(task_t *t, uint64_t op, uint64_t buf, uint64_t result) {
    if (op == CF_DHCP && t->process->euid) return -CF_EPERM;
    if (!attach()) return -CF_EIO;
    NET_CONFIG *cfg = net_get_config();
    if (op == CF_DHCP) {
        uint64_t flags = irq_save();
        int ok = dhcp_start(&eth) == ERR_OK;
        irq_restore(flags);
        if (!ok) return -CF_EIO;
        uint64_t start_ms = sys_gettime();
        while (!dhcp_supplied_address(&eth)) {
            socket_service();
            if (sys_gettime()-start_ms >= 10000) return -CF_EAGAIN;
            if (!sched_sleep_ms(10)) return -CF_EINTR;
        }
        status(&eth);
        return 0;
    }
    if (op == CF_NET_INFO) {
        struct cf_netinfo info = {0};
        memcpy(info.ip,cfg->ip,4);
        memcpy(info.mask,cfg->netmask,4);
        memcpy(info.gateway,cfg->gateway,4);
        memcpy(info.dns,cfg->dns,4);
        memcpy(info.mac,cfg->mac,6);
        memcpy(info.driver,net_driver(),strlen(net_driver())+1);
        return copy_to_user(t->space,buf,&info,sizeof info) ? 0 : -CF_EFAULT;
    }
    if (op == CF_RESOLVE || op == CF_PING) {
        char name[256];
        uint8_t ip[4];
        if (!copy_user_string(t->space,name,sizeof name,buf)) return -CF_EFAULT;
        if (!net_dns_resolve(NULL,name,ip,2000)) return -CF_EIO;
        if (op == CF_PING) return net_ping(NULL,ip,1,1000,NULL) ? 0 : -CF_EIO;
        return copy_to_user(t->space,result,ip,4) ? 0 : -CF_EFAULT;
    }
    return -CF_EINVAL;
}

uint64_t sys_net(uint64_t op,uint64_t fd,uint64_t addr,uint64_t len,uint64_t remote,uint64_t flags) {
    task_t *t = task_get_current();
    if (!t || !t->process || flags > 1 || op > CF_PING) return sys_fail(CF_EINVAL);
    /* read/write on a previously opened socket also enter here. */
    if (t->process->restrictions & CF_NO_NET) return sys_fail(CF_EPERM);
    start();
    if (op >= CF_NET_INFO) {
        if (!mutex_lock(&control)) return sys_fail(CF_EBUSY);
        int rc = configure(t,op,addr,remote);
        mutex_unlock(&control);
        return rc < 0 ? sys_fail(-rc) : 0;
    }
    if (op == CF_SOCKET) {
        uint64_t irq = irq_save();
        int rc = create(t->process,fd);
        irq_restore(irq);
        return rc < 0 ? sys_fail(-rc) : (uint64_t)rc;
    }
    int h = process_fd(t->process,fd);
    if (!socket_handle(h)) return sys_fail(CF_EBADF);
    struct cf_addr peer = {0};
    int output_peer = op == CF_RECV || op == CF_ACCEPT;
    if (remote && output_peer && !user_range(t->space,remote,sizeof peer,1)) return sys_fail(CF_EFAULT);
    if (!output_peer && (remote || op == CF_BIND || op == CF_CONNECT) &&
        !copy_from_user(t->space,&peer,remote,sizeof peer)) return sys_fail(CF_EFAULT);
    uint8_t data[1472];
    if ((op == CF_SEND || op == CF_RECV) && !len) return 0;
    if (len > sizeof data) {
        if (op == CF_SEND && lookup(h) && lookup(h)->udp) return sys_fail(CF_EINVAL);
        len = sizeof data;
    }
    if (op == CF_SEND && !copy_from_user(t->space,data,addr,len)) return sys_fail(CF_EFAULT);
    if (op == CF_RECV && !user_range(t->space,addr,len,1)) return sys_fail(CF_EFAULT);
    uint64_t begin = sys_gettime();
    for (int retry = 0;; retry = 1) {
        socket_service();
        uint64_t irq = irq_save();
        int rc = operation(t->process,lookup(h),op,data,len,&peer,remote!=0,retry);
        irq_restore(irq);
        if (rc == -CF_EAGAIN && !flags && sys_gettime()-begin < 10000) {
            if (task_signal_pending(t) || !sched_sleep_ms(1)) return sys_fail(CF_EINTR);
            continue;
        }
        if (rc < 0) return sys_fail(-rc);
        if (op == CF_RECV && !copy_to_user(t->space,addr,data,rc)) return sys_fail(CF_EFAULT);
        if (remote && output_peer && !copy_to_user(t->space,remote,&peer,sizeof peer))
            return sys_fail(CF_EFAULT);
        return rc;
    }
}
