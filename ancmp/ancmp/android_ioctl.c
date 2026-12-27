#include "android_ioctl.h"
#include "android_socket.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32

/* Fill an Android ifconf from the Windows interface list.
   RakNet asks for the interfaces once and then walks ifc_req for as many
   entries as ifc_len says; leaving ifc_len untouched (as this used to) makes
   it walk garbage and conclude the machine has no usable address at all, which
   is why a server join stopped dead right after the DNS lookup. */
static int io_conf(int sockfd, android_ifconf_t *conf) {
    INTERFACE_INFO stack_buf[16];
    INTERFACE_INFO *buffer = stack_buf;
    unsigned long byte_count = 0;
    size_t capacity = conf->ifc_len / sizeof(android_ifreq_t);
    int interface_count, i, used = 0;
    size_t heap_bytes = 0;

    if (capacity > 16) {
        heap_bytes = capacity * sizeof(INTERFACE_INFO);
        buffer = (INTERFACE_INFO *)malloc(heap_bytes);
        if (buffer == NULL) {
            buffer = stack_buf;
            capacity = 16;
            heap_bytes = 0;
        }
    }

    if (WSAIoctl(sockfd, SIO_GET_INTERFACE_LIST, 0, 0, (void *)buffer,
                 (DWORD)(capacity * sizeof(INTERFACE_INFO)), &byte_count, 0, 0) == SOCKET_ERROR) {
        if (heap_bytes) free(buffer);
        return -1;
    }
    interface_count = (int)(byte_count / sizeof(INTERFACE_INFO));

    for (i = 0; i < interface_count && used < (int)capacity; i++) {
        struct in_addr addr = buffer[i].iiAddress.AddressIn.sin_addr;
        android_ifreq_t *req;
        if (addr.s_addr == 0 || addr.s_addr == 0x0100007f /* 127.0.0.1 */) continue;
        req = &conf->ifc_ifcu.ifcu_req[used];
        memset(req, 0, sizeof(*req));
        snprintf(req->ifr_ifrn.ifrn_name, ANDROID_IFNAMSIZ, "eth%d", used);
        memcpy(&req->ifr_ifru.ifru_addr, &(buffer[i].iiAddress.Address), sizeof(struct sockaddr));
        req->ifr_ifru.ifru_addr.sa_family = af_to_android(req->ifr_ifru.ifru_addr.sa_family);
        used++;
    }

    if (heap_bytes) free(buffer);
    conf->ifc_len = used * (int)sizeof(android_ifreq_t);
    return 0;
}

/* Serve SIOCGIFADDR / SIOCGIFNETMASK / SIOCGIFBRDADDR for the interfaces we
   advertise above.  RakNet walks the list we hand out and asks each name for
   its address; answering only the netmask query left every interface looking
   dead, RakPeer::Startup then failed and RakNetInstance::connect() returned
   without ever opening a connection. */
static int io_req(int sockfd, android_ifreq_t *req, int want) {
    INTERFACE_INFO buffer[30];
    unsigned long byte_count = 0;
    int interface_count;
    int i;

    if (WSAIoctl(sockfd, SIO_GET_INTERFACE_LIST, 0, 0, (void *)buffer, sizeof(buffer), &byte_count, 0, 0) == SOCKET_ERROR) {
        return -1;
    }
    interface_count = byte_count / sizeof(INTERFACE_INFO);

    /* names we hand out are synthetic: eth0, eth1 ... in the same order as the
       non-loopback entries of the Windows list */
    if (req->ifr_ifrn.ifrn_name[0] == 'e' && req->ifr_ifrn.ifrn_name[1] == 't' &&
        req->ifr_ifrn.ifrn_name[2] == 'h') {
        int wanted = atoi(req->ifr_ifrn.ifrn_name + 3), seen = 0;
        for (i = 0; i < interface_count; i++) {
            struct in_addr addr = buffer[i].iiAddress.AddressIn.sin_addr;
            if (addr.s_addr == 0 || addr.s_addr == 0x0100007f) continue;
            if (seen++ != wanted) continue;
            if (want == 0x8915) { /* SIOCGIFADDR */
                memcpy(&(req->ifr_ifru.ifru_addr), &(buffer[i].iiAddress.Address), sizeof(struct sockaddr));
                req->ifr_ifru.ifru_addr.sa_family = af_to_android(req->ifr_ifru.ifru_addr.sa_family);
            } else if (want == 0x8919) { /* SIOCGIFBRDADDR */
                memcpy(&(req->ifr_ifru.ifru_broadaddr), &(buffer[i].iiBroadcastAddress.Address), sizeof(struct sockaddr));
                req->ifr_ifru.ifru_broadaddr.sa_family = af_to_android(req->ifr_ifru.ifru_broadaddr.sa_family);
            } else { /* SIOCGIFNETMASK */
                memcpy(&(req->ifr_ifru.ifru_netmask), &(buffer[i].iiNetmask.Address), sizeof(struct sockaddr));
                req->ifr_ifru.ifru_netmask.sa_family = af_to_android(req->ifr_ifru.ifru_netmask.sa_family);
            }
            return 0;
        }
    }
    for (i = 0; i < interface_count; i++) {
        char *name = inet_ntoa(buffer[i].iiAddress.AddressIn.sin_addr);
        size_t name_length = strlen(name) + 1;
        if (strncmp(name, req->ifr_ifrn.ifrn_name, (name_length <= ANDROID_IFNAMSIZ) ? name_length : ANDROID_IFNAMSIZ) != 0) continue;
        if (want == 0x8915) {
            memcpy(&(req->ifr_ifru.ifru_addr), &(buffer[i].iiAddress.Address), sizeof(struct sockaddr));
            req->ifr_ifru.ifru_addr.sa_family = af_to_android(req->ifr_ifru.ifru_addr.sa_family);
        } else if (want == 0x8919) {
            memcpy(&(req->ifr_ifru.ifru_broadaddr), &(buffer[i].iiBroadcastAddress.Address), sizeof(struct sockaddr));
            req->ifr_ifru.ifru_broadaddr.sa_family = af_to_android(req->ifr_ifru.ifru_broadaddr.sa_family);
        } else {
            memcpy(&(req->ifr_ifru.ifru_netmask), &(buffer[i].iiNetmask.Address), sizeof(struct sockaddr));
            req->ifr_ifru.ifru_netmask.sa_family = af_to_android(req->ifr_ifru.ifru_netmask.sa_family);
        }
        return 0;
    }
    return -1;
}

int android_ioctl(int fd, unsigned long request, ...) {
    va_list args;
    va_start(args, request);
    if (getenv("NINE_NETDBG")) fprintf(stderr, "net: ioctl fd=%d req=0x%lx\n", fd, request), fflush(stderr);
    if (request == ANDROID_SIOCGIFCONF) {
        android_ifconf_t *conf = (android_ifconf_t *)va_arg(args, android_ifconf_t *);
        if (io_conf(fd, conf) != -1) {
            if (getenv("NINE_NETDBG")) fprintf(stderr, "net: ifconf len=%d\n", conf->ifc_len), fflush(stderr);
            return 0;
        }
    } else if (request == 0x5421 /* FIONBIO */) {
        /* Linux spells non-blocking sockets as ioctl(FIONBIO).  RakNet sets its
           sockets this way, so without the mapping every receive either blocks
           or is skipped and a server join never gets past "locating server". */
        int *on = (int *)va_arg(args, int *);
        u_long mode = (on && *on) ? 1 : 0;
        if (ioctlsocket(fd, FIONBIO, &mode) == 0) {
            return 0;
        }
    } else if (request == 0x541B /* FIONREAD */) {
        int *avail = (int *)va_arg(args, int *);
        u_long n = 0;
        if (ioctlsocket(fd, FIONREAD, &n) == 0) {
            if (avail) *avail = (int)n;
            return 0;
        }
    } else if (request == ANDROID_SIOCGIFNETMASK || request == 0x8915 /* SIOCGIFADDR */ ||
               request == 0x8919 /* SIOCGIFBRDADDR */) {
        android_ifreq_t *req = (android_ifreq_t *)va_arg(args, android_ifreq_t *);
        if (io_req(fd, req, (int)request) != -1) {
            return 0;
        }
    }
    if (getenv("NINE_NETDBG")) fprintf(stderr, "net: ioctl 0x%lx -> -1\n", request), fflush(stderr);
    return -1;
}

#endif