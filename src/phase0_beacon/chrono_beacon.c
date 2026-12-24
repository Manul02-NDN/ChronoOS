/*
 * ChronoOS Sovereign Userspace — Phase 0/1 L2/L3 UDP Discovery Beacon
 * Copyright (c) 2026 ChronoOS Project. Proprietary / Clean-Room C99 (0 GPL/LGPL).
 *
 * Periodically broadcasts CHRONO_OS_PROBE_ONLINE over UDP port 50305
 * (both 255.255.255.255 and subnet-directed broadcast) every 2 seconds
 * so the Windows engineering workstation discovers a headless Xeon node
 * immediately upon RAM boot without attaching a monitor or keyboard.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define CHRONO_BEACON_PORT 50305
#define CHRONO_BEACON_INTERVAL_SEC 2

static void read_iface_mac(int sock, const char *ifname, char *out, size_t out_sz) {
    struct ifreq ifr;
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    if (ioctl(sock, SIOCGIFHWADDR, &ifr) == 0) {
        const unsigned char *m = (const unsigned char *)ifr.ifr_hwaddr.sa_data;
        snprintf(out, out_sz, "%02X:%02X:%02X:%02X:%02X:%02X",
                 m[0], m[1], m[2], m[3], m[4], m[5]);
    } else {
        snprintf(out, out_sz, "00:00:00:00:00:00");
    }
}

int main(void) {
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        perror("socket");
        return 1;
    }

    int yes = 1;
    if (setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes)) < 0) {
        perror("setsockopt(SO_BROADCAST)");
        close(sock);
        return 1;
    }

    struct utsname uts;
    memset(&uts, 0, sizeof(uts));
    uname(&uts);

    char hostname[64];
    memset(hostname, 0, sizeof(hostname));
    if (gethostname(hostname, sizeof(hostname) - 1) != 0) {
        snprintf(hostname, sizeof(hostname), "chrono-phase0");
    }

    struct timespec sleep_ts;
    sleep_ts.tv_sec = CHRONO_BEACON_INTERVAL_SEC;
    sleep_ts.tv_nsec = 0;

    for (;;) {
        struct sysinfo si;
        long uptime_s = 0;
        if (sysinfo(&si) == 0) {
            uptime_s = si.uptime;
        }

        struct ifaddrs *ifaddr = NULL;
        int sent_any = 0;

        if (getifaddrs(&ifaddr) == 0) {
            for (struct ifaddrs *ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
                if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) {
                    continue;
                }
                if ((ifa->ifa_flags & IFF_LOOPBACK) || !(ifa->ifa_flags & IFF_UP)) {
                    continue;
                }

                char ip_str[INET_ADDRSTRLEN] = {0};
                const struct sockaddr_in *sin = (const struct sockaddr_in *)ifa->ifa_addr;
                inet_ntop(AF_INET, &sin->sin_addr, ip_str, sizeof(ip_str));

                char mac_str[24] = {0};
                read_iface_mac(sock, ifa->ifa_name, mac_str, sizeof(mac_str));

                char payload[512];
                int len = snprintf(
                    payload, sizeof(payload),
                    "CHRONO_OS_PROBE_ONLINE|host=%s|iface=%s|ip=%s|mac=%s|kernel=%s|uptime=%ld|arch=%s",
                    hostname, ifa->ifa_name, ip_str, mac_str, uts.release, uptime_s, uts.machine);
                if (len < 0) {
                    continue;
                }
                if ((size_t)len >= sizeof(payload)) {
                    len = (int)(sizeof(payload) - 1);
                }

                /* 1. Directed subnet broadcast */
                if ((ifa->ifa_flags & IFF_BROADCAST) && ifa->ifa_broadaddr) {
                    struct sockaddr_in bdst;
                    memset(&bdst, 0, sizeof(bdst));
                    bdst.sin_family = AF_INET;
                    bdst.sin_port = htons(CHRONO_BEACON_PORT);
                    bdst.sin_addr = ((const struct sockaddr_in *)ifa->ifa_broadaddr)->sin_addr;
                    sendto(sock, payload, (size_t)len, 0, (struct sockaddr *)&bdst, sizeof(bdst));
                }

                /* 2. Limited L2/L3 broadcast (255.255.255.255) */
                struct sockaddr_in ldst;
                memset(&ldst, 0, sizeof(ldst));
                ldst.sin_family = AF_INET;
                ldst.sin_port = htons(CHRONO_BEACON_PORT);
                ldst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
                sendto(sock, payload, (size_t)len, 0, (struct sockaddr *)&ldst, sizeof(ldst));
                sent_any = 1;
            }
            freeifaddrs(ifaddr);
        }

        if (!sent_any) {
            /* Emit heartbeat even before DHCP lease completes */
            char payload[256];
            int len = snprintf(
                payload, sizeof(payload),
                "CHRONO_OS_PROBE_ONLINE|host=%s|ip=0.0.0.0|mac=00:00:00:00:00:00|kernel=%s|uptime=%ld",
                hostname, uts.release, uptime_s);
            if (len > 0) {
                struct sockaddr_in ldst;
                memset(&ldst, 0, sizeof(ldst));
                ldst.sin_family = AF_INET;
                ldst.sin_port = htons(CHRONO_BEACON_PORT);
                ldst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
                sendto(sock, payload, (size_t)len, 0, (struct sockaddr *)&ldst, sizeof(ldst));
            }
        }

        clock_nanosleep(CLOCK_MONOTONIC, 0, &sleep_ts, NULL);
    }

    close(sock);
    return 0;
}
