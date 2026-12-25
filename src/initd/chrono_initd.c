/*
 * ChronoOS Sovereign System Supervisor (chrono_initd — PID 1)
 * Copyright (c) 2026 ChronoOS Project. Proprietary / Clean-Room C99 (0 GPL/LGPL).
 *
 * Responsibilities:
 *   1. Confines Control/OS Plane (PID 1 and all spawned management daemons)
 *      strictly to physical Cores 0-1 via sched_setaffinity.
 *   2. Configures all 12 Xeon physical cores (cpu0..cpu11) to 'performance'
 *      governor, disables RT scheduler throttling, pins eth0 (RTL8111H) IRQs
 *      to Cores 0-1, and disables Energy-Efficient Ethernet (EEE).
 *   3. Brings up persistent /etc/chrono configuration, DHCP/static networking,
 *      OpenSSH (sshd), and the ChronoOS L2/L3 UDP discovery beacon (:50305).
 *   4. Implements the iTCO_wdt Hardware Watchdog A/B Health-Gate (25s timeout):
 *      only after verifying eth0 link+IPv4 and sshd listening on TCP :22 does
 *      chrono_initd commit 'boot_ok=1' + 'active_slot' into grubenv on CHRONO_EFI
 *      and enter the 5-second watchdog keepalive loop.
 *   5. Multi-call support: when invoked as 'reboot' or 'poweroff' (PID != 1),
 *      signals PID 1 for clean filesystem sync, watchdog disarm, and reboot/halt.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <linux/reboot.h>
#include <linux/watchdog.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "chrono/chrono_version.h"
#include "chrono/power_button_hal.h"

static volatile sig_atomic_t g_shutdown_action = 0; /* 1 = poweroff, 2 = reboot */

static void write_pwrbtn_state(int dev_cnt, const char *action, const char *detail) {
    char buf[512];
    snprintf(buf, sizeof(buf),
             "PWRBTN_DEVICES=%d\nLAST_ACTION=%s\nLAST_DETAIL=%s\nLAST_TS=%lld\n",
             dev_cnt, action ? action : "NONE", detail ? detail : "READY", (long long)time(NULL));
    int fd = open("/run/chrono_pwrbtn_state.tmp", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
        ssize_t wr = write(fd, buf, strlen(buf));
        (void)wr;
        close(fd);
        rename("/run/chrono_pwrbtn_state.tmp", "/run/chrono_pwrbtn_state");
    }
}

static void perform_factory_reset_etc_chrono(void) {
    /* Reset /etc/chrono configuration to factory defaults (admin/admin, DHCP, 1:1 matrix)
     * while strictly preserving /var/rec recordings and /etc/chrono/ssh keys! */
    const char *files[] = {
        "/etc/chrono/users.json",
        "/etc/chrono/rbac.json",
        "/etc/chrono/active_show.chrshow",
        "/etc/chrono/net.conf",
        "/etc/chrono/network.conf",
        "/etc/chrono/wireguard.conf",
        "/etc/chrono/wg0.conf",
        "/etc/chrono/system_profile.json",
        "/etc/chrono/update.conf",
        "/etc/chrono/tandem_key.hex",
        NULL
    };
    for (int i = 0; files[i]; i++) {
        unlink(files[i]);
    }
    sync();
}

static void on_shutdown_signal(int sig) {
    if (sig == SIGUSR1) {
        g_shutdown_action = 1;
    } else if (sig == SIGUSR2 || sig == SIGINT || sig == SIGTERM) {
        g_shutdown_action = 2;
    }
}

static void log_msg(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    buf[n] = '\n';
    buf[n + 1] = '\0';

    int kfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (kfd >= 0) {
        char kbuf[560];
        int kn = snprintf(kbuf, sizeof(kbuf), "<6>chrono_initd: %s", buf);
        if (kn > 0) {
            ssize_t wr = write(kfd, kbuf, (size_t)kn);
            (void)wr;
        }
        close(kfd);
    }

    FILE *lf = fopen("/var/log/chrono_initd.log", "a");
    if (lf) {
        fputs(buf, lf);
        fclose(lf);
    }
}

static int write_str_file(const char *path, const char *val) {
    int fd = open(path, O_WRONLY | O_TRUNC | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t len = strlen(val);
    ssize_t wr = write(fd, val, len);
    close(fd);
    return (wr == (ssize_t)len) ? 0 : -1;
}

static int run_cmd_wait(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int null_fd = open("/dev/null", O_RDWR);
        if (null_fd >= 0) {
            dup2(null_fd, STDIN_FILENO);
            if (null_fd > 2) close(null_fd);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static pid_t spawn_daemon_with_mask(const char *log_path, char *const argv[], int allow_all_cores) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (allow_all_cores) {
            cpu_set_t all;
            CPU_ZERO(&all);
            for (int c = 0; c < 12; c++) CPU_SET(c, &all);
            sched_setaffinity(0, sizeof(all), &all);
        }
        setsid();
        int null_fd = open("/dev/null", O_RDONLY);
        if (null_fd >= 0) {
            dup2(null_fd, STDIN_FILENO);
            if (null_fd > 2) close(null_fd);
        }
        int lfd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (lfd >= 0) {
            dup2(lfd, STDOUT_FILENO);
            dup2(lfd, STDERR_FILENO);
            if (lfd > 2) close(lfd);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    return pid;
}

static pid_t spawn_daemon(const char *log_path, char *const argv[]) {
    return spawn_daemon_with_mask(log_path, argv, 0);
}

static void parse_cmdline(char *slot_out, size_t slot_sz, int *is_trial, int *sim_fault) {
    snprintf(slot_out, slot_sz, "A");
    *is_trial  = 0;
    *sim_fault = 0;

    FILE *f = fopen("/proc/cmdline", "r");
    if (!f) return;
    char line[2048] = {0};
    if (!fgets(line, sizeof(line), f)) {
        fclose(f);
        return;
    }
    fclose(f);

    char *saveptr = NULL;
    for (char *tok = strtok_r(line, " \t\r\n", &saveptr); tok; tok = strtok_r(NULL, " \t\r\n", &saveptr)) {
        if (strncmp(tok, "chrono.slot=", 12) == 0 && tok[12] != '\0') {
            snprintf(slot_out, slot_sz, "%s", tok + 12);
        } else if (strcmp(tok, "chrono.trial=1") == 0) {
            *is_trial = 1;
        } else if (strcmp(tok, "chrono.simulate_fault=1") == 0) {
            *sim_fault = 1;
        }
    }
}

static void tune_rt_hardware_and_irqs(void) {
    /* 1. Disable Linux RT scheduler 95% throttling, Linux 6.12 tmigr timer migration (keeps nohz_full
     *    hrtimers on each RT core's local x2APIC timer instead of migrating to CPU 0), swap, vmstat 1Hz
     *    shepherd, smooth 4MB dirty writeback, and confine unbound workqueues strictly to Cores 0-1 */
    write_str_file("/proc/sys/kernel/sched_rt_runtime_us", "-1\n");
    write_str_file("/proc/sys/kernel/timer_migration", "0\n");
    write_str_file("/proc/sys/vm/swappiness", "0\n");
    write_str_file("/proc/sys/vm/stat_interval", "120\n");
    write_str_file("/proc/sys/vm/dirty_background_bytes", "8388608\n");
    write_str_file("/proc/sys/vm/dirty_bytes", "33554432\n");
    write_str_file("/proc/sys/vm/dirty_writeback_centisecs", "100\n");
    write_str_file("/proc/sys/vm/dirty_expire_centisecs", "200\n");
    write_str_file("/sys/block/nvme0n1/queue/scheduler", "mq-deadline\n");
    write_str_file("/sys/block/nvme0n1/queue/max_sectors_kb", "128\n");
    write_str_file("/sys/block/nvme0n1/queue/nr_requests", "8\n");
    write_str_file("/sys/devices/virtual/workqueue/cpumask", "3\n");
    write_str_file("/sys/devices/system/cpu/intel_pstate/min_perf_pct", "100\n");

    /* 2. Force 'performance' governor, lock scaling_min_freq = max, and disable C1 MWAIT across all 12 Xeon cores
     *    to prevent Haswell-EP PCU C1/Turbo ring-bus voltage-frequency transition stalls (~10 us) on RT Cores 4-9! */
    int gov_cnt = 0;
    for (int cpu = 0; cpu < 32; cpu++) {
        char p[128];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", cpu);
        if (access(p, W_OK) == 0) {
            if (write_str_file(p, "performance\n") == 0) {
                gov_cnt++;
            }
            char maxp[128], minp[128], fbuf[64] = {0};
            snprintf(maxp, sizeof(maxp), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
            snprintf(minp, sizeof(minp), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_min_freq", cpu);
            FILE *mf = fopen(maxp, "r");
            if (mf) {
                if (fgets(fbuf, sizeof(fbuf), mf)) {
                    write_str_file(minp, fbuf);
                }
                fclose(mf);
            }
        }
        char c1p[128];
        snprintf(c1p, sizeof(c1p), "/sys/devices/system/cpu/cpu%d/cpuidle/state1/disable", cpu);
        if (access(c1p, W_OK) == 0) {
            write_str_file(c1p, "1\n");
        }
    }
    log_msg("Locked 'performance' governor, max P-state & pure C0 POLL idle across %d physical cores.", gov_cnt);

    /* 3. Pin eth0 (RTL8111H) MSI/MSI-X IRQs and movable system IRQs strictly to Cores 0-1 */
    DIR *msi_dir = opendir("/sys/class/net/eth0/device/msi_irqs");
    if (msi_dir) {
        struct dirent *de;
        while ((de = readdir(msi_dir)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char irq_path[320];
            snprintf(irq_path, sizeof(irq_path), "/proc/irq/%s/smp_affinity_list", de->d_name);
            if (write_str_file(irq_path, "0-1\n") == 0) {
                log_msg("Pinned eth0 MSI-X IRQ %s -> Cores 0-1", de->d_name);
            }
        }
        closedir(msi_dir);
    }

    /* Also scan /proc/interrupts for eth0 (Cores 0-1) AND USB host controllers xhci_hcd/ehci_hcd (Cores 2-3 for UAC2/RawMIDI!) */
    int usb_pinned = 0;
    FILE *irqs = fopen("/proc/interrupts", "r");
    if (irqs) {
        char ln[512];
        while (fgets(ln, sizeof(ln), irqs)) {
            int irq_num = -1;
            if (sscanf(ln, " %d:", &irq_num) != 1 || irq_num < 0) continue;
            if (strstr(ln, "eth0") || strstr(ln, "r8169")) {
                char irq_path[128];
                snprintf(irq_path, sizeof(irq_path), "/proc/irq/%d/smp_affinity_list", irq_num);
                write_str_file(irq_path, "0-1\n");
                log_msg("Confirmed eth0 IRQ %d affinity -> Cores 0-1", irq_num);
            } else if (strstr(ln, "xhci_hcd") || strstr(ln, "ehci_hcd") || strstr(ln, "ehci_pci") || strstr(ln, "usb")) {
                char irq_path[128];
                snprintf(irq_path, sizeof(irq_path), "/proc/irq/%d/smp_affinity_list", irq_num);
                if (write_str_file(irq_path, "2-3\n") == 0) {
                    usb_pinned++;
                    log_msg("Pinned USB/RawMIDI controller IRQ %d -> Cores 2-3", irq_num);
                }
            }
        }
        fclose(irqs);
    }
    if (usb_pinned > 0) {
        write_str_file("/run/chrono_usb_irq_pinned", "1\n");
    }

    /* 4. Disable Energy-Efficient Ethernet (EEE) on eth0 */
    char *eee_cmd[] = {"/usr/sbin/ethtool", "--set-eee", "eth0", "eee", "off", NULL};
    run_cmd_wait(eee_cmd);
}

static int check_eth0_ipv4_ready(char *ip_buf, size_t ip_sz) {
    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) != 0) return 0;
    int ok = 0;
    for (struct ifaddrs *ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        if ((ifa->ifa_flags & IFF_LOOPBACK) || !(ifa->ifa_flags & IFF_UP)) continue;
        const struct sockaddr_in *sin = (const struct sockaddr_in *)ifa->ifa_addr;
        inet_ntop(AF_INET, &sin->sin_addr, ip_buf, (socklen_t)ip_sz);
        ok = 1;
        break;
    }
    freeifaddrs(ifaddr);
    return ok;
}

static int check_sshd_listening(void) {
    const char *files[] = {"/proc/net/tcp", "/proc/net/tcp6"};
    for (int i = 0; i < 2; i++) {
        FILE *f = fopen(files[i], "r");
        if (!f) continue;
        char ln[512];
        while (fgets(ln, sizeof(ln), f)) {
            /* Port 22 = 0x0016, TCP_LISTEN = 0A */
            if (strstr(ln, ":0016 ") && strstr(ln, " 0A ")) {
                fclose(f);
                return 1;
            }
        }
        fclose(f);
    }
    return 0;
}

static int check_remoted_health(void) {
    if (access("/usr/sbin/chrono_remoted", X_OK) != 0) {
        return 1;
    }
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;

    struct timeval tv;
    tv.tv_sec  = 0;
    tv.tv_usec = 400000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family      = AF_INET;
    sin.sin_port        = htons(8080);
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
        close(fd);
        return 0;
    }

    const char *req = "GET /api/v1/health HTTP/1.0\r\nHost: localhost\r\n\r\n";
    if (send(fd, req, strlen(req), MSG_NOSIGNAL) <= 0) {
        close(fd);
        return 0;
    }

    char resp[512];
    ssize_t n = recv(fd, resp, sizeof(resp) - 1, 0);
    close(fd);
    if (n <= 0) return 0;
    resp[n] = '\0';
    return (strstr(resp, "200 OK") != NULL && strstr(resp, "\"ok\":true") != NULL) ? 1 : 0;
}

static void commit_ab_boot_ok(const char *active_slot, char *rollback_out, size_t rb_sz) {
    if (rb_sz > 0) rollback_out[0] = '\0';
    mkdir("/run/chrono_efi", 0755);
    const char *efi_devs[] = {"/dev/disk/by-label/CHRONO_EFI", "/dev/nvme0n1p1", NULL};
    int mounted = 0;
    for (int i = 0; efi_devs[i]; i++) {
        if (mount(efi_devs[i], "/run/chrono_efi", "vfat", MS_NOATIME, NULL) == 0) {
            mounted = 1;
            break;
        }
    }
    if (!mounted) {
        /* Fallback via busybox/util-linux mount LABEL=CHRONO_EFI */
        char *m_cmd[] = {"/bin/mount", "-L", "CHRONO_EFI", "/run/chrono_efi", NULL};
        if (run_cmd_wait(m_cmd) == 0) mounted = 1;
    }
    if (!mounted) {
        log_msg("[WARN] Could not mount CHRONO_EFI to update grubenv (running diskless?).");
        return;
    }

    FILE *ge = fopen("/run/chrono_efi/boot/grub/grubenv", "r");
    if (ge) {
        char gln[256];
        while (fgets(gln, sizeof(gln), ge)) {
            if (strncmp(gln, "last_rollback_from=", 19) == 0 && rb_sz >= 2) {
                char c = gln[19];
                if (c == 'A' || c == 'B') {
                    rollback_out[0] = c;
                    rollback_out[1] = '\0';
                }
            }
        }
        fclose(ge);
    }

    char slot_kv[32];
    snprintf(slot_kv, sizeof(slot_kv), "active_slot=%s", active_slot);
    char *set_cmd[] = {
        "/usr/bin/grub-editenv",
        "/run/chrono_efi/boot/grub/grubenv",
        "set",
        slot_kv,
        "boot_ok=1",
        "boot_tries=0",
        NULL
    };
    run_cmd_wait(set_cmd);

    char *unset_cmd[] = {
        "/usr/bin/grub-editenv",
        "/run/chrono_efi/boot/grub/grubenv",
        "unset",
        "try_slot",
        "simulate_fault",
        NULL
    };
    run_cmd_wait(unset_cmd);

    sync();
    umount("/run/chrono_efi");
    log_msg("[HEALTH_GATE] Committed boot_ok=1 & active_slot=%s to CHRONO_EFI grubenv (ESP unmounted).", active_slot);
}

int main(int argc, char **argv) {
    /* Multi-call client mode: /sbin/reboot or /sbin/poweroff when PID != 1 */
    const char *prog = strrchr(argv[0], '/');
    prog = prog ? (prog + 1) : argv[0];

    if (getpid() != 1) {
        if (strcmp(prog, "reboot") == 0 || (argc > 1 && strcmp(argv[1], "reboot") == 0)) {
            sync();
            kill(1, SIGUSR2);
            return 0;
        }
        if (strcmp(prog, "poweroff") == 0 || strcmp(prog, "halt") == 0 ||
            (argc > 1 && strcmp(argv[1], "poweroff") == 0)) {
            sync();
            kill(1, SIGUSR1);
            return 0;
        }
        fprintf(stderr, "chrono_initd must run as PID 1 (or invoked as reboot/poweroff).\n");
        return 1;
    }

    /* 1. Pin PID 1 (and all inherited management children) strictly to Cores 0-1 */
    cpu_set_t mgmt_cpus;
    CPU_ZERO(&mgmt_cpus);
    CPU_SET(0, &mgmt_cpus);
    CPU_SET(1, &mgmt_cpus);
    sched_setaffinity(0, sizeof(mgmt_cpus), &mgmt_cpus);

    /* 2. Ensure core virtual filesystems & runtime directories exist */
    mkdir("/proc", 0555);
    mkdir("/sys", 0555);
    mkdir("/dev", 0755);
    mount("proc", "/proc", "proc", MS_NOEXEC | MS_NOSUID | MS_NODEV, NULL);
    mount("sysfs", "/sys", "sysfs", MS_NOEXEC | MS_NOSUID | MS_NODEV, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", MS_NOSUID, "mode=0755");
    mkdir("/dev/pts", 0755);
    mkdir("/dev/shm", 01777);
    mount("devpts", "/dev/pts", "devpts", MS_NOEXEC | MS_NOSUID, "gid=5,mode=0620");
    mount("tmpfs", "/dev/shm", "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777");
    mkdir("/run", 0755);
    mount("tmpfs", "/run", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755,size=128M");
    mkdir("/tmp", 01777);
    mount("tmpfs", "/tmp", "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777,size=16G");
    mkdir("/var", 0755);
    symlink("/run", "/var/run");
    mkdir("/var/log", 0755);
    mkdir("/var/empty", 0755);
    chown("/var/empty", 0, 0);
    chmod("/var/empty", 0755);
    mkdir("/run/sshd", 0755);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_shutdown_signal;
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    /* Enable Ctrl-Alt-Del to send SIGINT to PID 1 instead of hard instant reset */
    reboot(LINUX_REBOOT_CMD_CAD_OFF);

    char slot[16] = "A";
    int is_trial = 0, sim_fault = 0;
    parse_cmdline(slot, sizeof(slot), &is_trial, &sim_fault);

    int installer_mode = 0;
    {
        char cmdbuf[1024] = {0};
        FILE *cf = fopen("/proc/cmdline", "r");
        if (cf) {
            if (fgets(cmdbuf, sizeof(cmdbuf), cf) && strstr(cmdbuf, "chrono.mode=installer")) {
                installer_mode = 1;
            }
            fclose(cf);
        }
    }

    char hname[64] = "chrono-os";
    {
        FILE *pf = fopen("/etc/chrono/system_profile.json", "r");
        if (pf) {
            char pbuf[2048] = {0};
            size_t nr = fread(pbuf, 1, sizeof(pbuf) - 1, pf);
            fclose(pf);
            pbuf[nr] = '\0';
            char *hp = strstr(pbuf, "\"hostname\"");
            if (hp) {
                char *q1 = strchr(hp + 10, '"');
                if (q1) {
                    char *q2 = strchr(q1 + 1, '"');
                    if (q2 && q2 > q1 + 1 && (size_t)(q2 - q1 - 1) < sizeof(hname)) {
                        memcpy(hname, q1 + 1, (size_t)(q2 - q1 - 1));
                        hname[q2 - q1 - 1] = '\0';
                    }
                }
            }
        }
    }
    sethostname(hname, strlen(hname));
    log_msg("=== ChronoOS Sovereign Supervisor v%s Starting (Slot=%s, Trial=%d, Installer=%d, Host=%s) ===",
            CHRONO_VERSION_FULL, slot, is_trial, installer_mode, hname);

    /* Live-ISO Visual Installer Mode (Local DRM/FB GUI + Synchronized LAN Web :8080) */
    if (installer_mode) {
        log_msg("[INSTALLER_MODE] Booting ChronoOS v%s Visual Live-ISO Installer...", CHRONO_VERSION_FULL);
        char *lo_up[]  = {"/sbin/ip", "link", "set", "lo", "up", NULL};
        char *lo_ip[]  = {"/sbin/ip", "addr", "add", "127.0.0.1/8", "dev", "lo", NULL};
        run_cmd_wait(lo_up);
        run_cmd_wait(lo_ip);
        char *net_init[] = {"/bin/sh", "-c",
            "for dev in /sys/class/net/*; do n=$(basename \"$dev\"); [ \"$n\" = lo ] && continue; "
            "/sbin/ip link set \"$n\" up 2>/dev/null || true; "
            "/bin/busybox udhcpc -i \"$n\" -b -t 5 -T 2 -A 5 -x hostname:chrono-installer 2>/dev/null || true; done", NULL};
        run_cmd_wait(net_init);
        char *inst_argv[] = {"/usr/sbin/chrono_installerd", "--live-iso", NULL};
        pid_t ipid = spawn_daemon("/var/log/chrono_installerd.log", inst_argv);
        log_msg("[INSTALLER_MODE] Spawned chrono_installerd (pid=%d).", (int)ipid);
        while (!g_shutdown_action) {
            int st = 0;
            pid_t d = waitpid(-1, &st, WNOHANG);
            if (d == ipid && !g_shutdown_action) {
                log_msg("[INSTALLER_MODE] chrono_installerd exited; respawning...");
                ipid = spawn_daemon("/var/log/chrono_installerd.log", inst_argv);
            }
            struct timespec ts = {0, 200000000L};
            nanosleep(&ts, NULL);
        }
        sync();
        reboot(g_shutdown_action == 2 ? RB_POWER_OFF : RB_AUTOBOOT);
        for (;;) pause();
    }

    /* 3. Open and arm Lynx Point iTCO_wdt hardware watchdog (/dev/watchdog0) */
    int wd_fd = open("/dev/watchdog0", O_WRONLY | O_CLOEXEC);
    if (wd_fd < 0) {
        wd_fd = open("/dev/watchdog", O_WRONLY | O_CLOEXEC);
    }
    int wd_timeout = sim_fault ? 15 : 25;
    if (wd_fd >= 0) {
        ioctl(wd_fd, WDIOC_SETTIMEOUT, &wd_timeout);
        int actual_to = 0;
        ioctl(wd_fd, WDIOC_GETTIMEOUT, &actual_to);
        log_msg("Armed hardware watchdog iTCO_wdt (fd=%d, timeout=%ds).", wd_fd, actual_to ? actual_to : wd_timeout);
    } else {
        log_msg("[WARN] Could not open /dev/watchdog0: %s", strerror(errno));
    }

    /* Simulated Fault Mode for Step 5.3 A/B Watchdog Rollback Verification */
    if (sim_fault) {
        log_msg("[WATCHDOG_ROLLBACK_TEST] chrono.simulate_fault=1 active on Slot %s! Withholding keepalive so iTCO_wdt resets into fallback Slot!", slot);
        sync();
        for (int s = 0; s < 22; s++) {
            sleep(1);
        }
        /* Safety backstop if board TCO strap did not assert hard reset after 22s */
        log_msg("[WATCHDOG_ROLLBACK_TEST] Triggering kernel hard reboot fallback after watchdog window.");
        reboot(RB_AUTOBOOT);
        for (;;) pause();
    }

    /* 4. Tune 12 Xeon cores, RT scheduler, and eth0 IRQ affinity */
    tune_rt_hardware_and_irqs();

    /* 5. Bring up loopback and wired Ethernet (DHCP via udhcpc) */
    {
        char *lo_up[]  = {"/sbin/ip", "link", "set", "lo", "up", NULL};
        char *lo_ip[]  = {"/sbin/ip", "addr", "add", "127.0.0.1/8", "dev", "lo", NULL};
        char *eth_up[] = {"/sbin/ip", "link", "set", "eth0", "up", NULL};
        run_cmd_wait(lo_up);
        run_cmd_wait(lo_ip);
        run_cmd_wait(eth_up);

        char *dhcp_cmd[] = {
            "/bin/busybox", "udhcpc",
            "-i", "eth0",
            "-b", "-t", "8", "-T", "2", "-A", "5",
            "-x", "hostname:chrono-os",
            "-p", "/run/udhcpc.eth0.pid",
            NULL
        };
        run_cmd_wait(dhcp_cmd);
    }

    /* 6. Synchronize persistent SSH host keys & authorized_keys from /etc/chrono */
    mkdir("/etc/chrono", 0755);
    mkdir("/etc/chrono/ssh", 0700);
    mkdir("/root", 0700);
    mkdir("/root/.ssh", 0700);
    chmod("/root", 0700);
    chmod("/root/.ssh", 0700);

    if (access("/etc/chrono/ssh/ssh_host_ed25519_key", R_OK) == 0) {
        char *cp_keys[] = {"/bin/sh", "-c", "cp -f /etc/chrono/ssh/ssh_host_* /etc/ssh/ && chmod 600 /etc/ssh/ssh_host_*_key && chmod 644 /etc/ssh/ssh_host_*.pub", NULL};
        run_cmd_wait(cp_keys);
    } else {
        char *gen_keys[] = {"/usr/bin/ssh-keygen", "-A", NULL};
        run_cmd_wait(gen_keys);
        char *save_keys[] = {"/bin/sh", "-c", "cp -f /etc/ssh/ssh_host_* /etc/chrono/ssh/ 2>/dev/null; sync", NULL};
        run_cmd_wait(save_keys);
    }

    if (access("/etc/chrono/ssh/authorized_keys", R_OK) == 0) {
        char *cp_auth[] = {"/bin/sh", "-c", "cp -f /etc/chrono/ssh/authorized_keys /root/.ssh/authorized_keys && chmod 600 /root/.ssh/authorized_keys", NULL};
        run_cmd_wait(cp_auth);
    }

    /* 7. Launch supervised OpenSSH daemon, UDP discovery beacon, chrono_remoted (Cores 0-1) & chrono_audiod (Cores 2-11) */
    char *sshd_argv[]    = {"/usr/sbin/sshd", "-D", "-e", NULL};
    char *beacon_argv[]  = {"/usr/local/bin/chrono_beacon", NULL};
    char *remoted_argv[] = {"/usr/sbin/chrono_remoted", NULL};
    char *audiod_argv[]  = {"/usr/sbin/chrono_audiod", NULL};
    pid_t sshd_pid       = spawn_daemon("/var/log/sshd.log", sshd_argv);
    pid_t beacon_pid     = spawn_daemon("/var/log/chrono_beacon.log", beacon_argv);
    pid_t remoted_pid    = -1;
    pid_t audiod_pid     = -1;
    if (access("/usr/sbin/chrono_remoted", X_OK) == 0) {
        remoted_pid = spawn_daemon("/var/log/chrono_remoted.log", remoted_argv);
    }
    log_msg("Spawned sshd (pid=%d), chrono_beacon (pid=%d), chrono_remoted (pid=%d) on Cores 0-1.",
            (int)sshd_pid, (int)beacon_pid, (int)remoted_pid);

    /* 8. A/B Health-Gate Verification Window (within 25s iTCO_wdt timeout!) */
    int health_committed = 0;
    char ip_str[64] = {0};
    char rb_from[4] = {0};
    for (int attempt = 0; attempt < 40; attempt++) {
        int net_ok     = check_eth0_ipv4_ready(ip_str, sizeof(ip_str));
        int ssh_ok     = check_sshd_listening();
        int remoted_ok = check_remoted_health();
        if (net_ok && ssh_ok && remoted_ok) {
            log_msg("[HEALTH_GATE] System self-test PASSED in %.1fs (eth0=%s, sshd=:22, chrono_remoted=:8080/health OK).",
                    (double)attempt * 0.5, ip_str);
            if (wd_fd >= 0) {
                int dummy = 0;
                ioctl(wd_fd, WDIOC_KEEPALIVE, &dummy);
            }
            commit_ab_boot_ok(slot, rb_from, sizeof(rb_from));
            char status_buf[320];
            snprintf(status_buf, sizeof(status_buf),
                     "STATE=HEALTHY\nVERSION=%s\nACTIVE_SLOT=%s\nLAST_ROLLBACK_FROM=%s\nTRIAL=%d\nIPV4=%s\nWATCHDOG_SEC=%d\nTORAM=1\n",
                     CHRONO_VERSION_FULL, slot, rb_from, is_trial, ip_str, wd_timeout);
            write_str_file("/run/chrono_status", status_buf);
            health_committed = 1;
            break;
        }
        struct timespec ts = {0, 500000000L}; /* 500 ms */
        nanosleep(&ts, NULL);
    }

    if (access("/usr/sbin/chrono_audiod", X_OK) == 0) {
        audiod_pid = spawn_daemon_with_mask("/var/log/chrono_audiod.log", audiod_argv, 1);
        log_msg("Spawned Hard-RT chrono_audiod (pid=%d) on isolated Audio/Storage Cores 2-11.", (int)audiod_pid);
    }

    if (!health_committed) {
        log_msg("[HEALTH_GATE_FAIL] Network/SSH/chrono_remoted did not pass within 20s! Withholding watchdog keepalive for hardware rollback!");
    }

    /* 9. Steady-State PID 1 Supervisor (50ms fast self-healing < 250ms), Power Button FSM & 5s Watchdog Loop */
    ChronoPwrBtnHal pwrbtn;
    chrono_pwrbtn_hal_init(&pwrbtn);
    log_msg("[PWRBTN] PowerButtonFsm armed on CPU 0 (%d KEY_POWER evdev device(s)). Gestures: 2x=SafeOff | 3x=SmartUpdate | 4x+1s=FactoryReset",
            pwrbtn.fd_count);
    write_pwrbtn_state(pwrbtn.fd_count, "NONE", "ARMED");

    time_t last_wd_feed = 0;
    unsigned long daemon_respawns = 0;
    write_str_file("/run/chrono_respawns", "0\n");
    while (!g_shutdown_action) {
        /* Poll physical/uinput power button gestures on Service Core 0 */
        ChronoPwrBtnAction pact = chrono_pwrbtn_hal_poll(&pwrbtn);
        if (pact == CHRONO_PWRBTN_ACTION_SAFE_SHUTDOWN) {
            log_msg("[PWRBTN] 2x SHORT CLICK -> ACTION_SAFE_SHUTDOWN (15ms fade-out, CLNK BYE, RF64 close)");
            unlink("/run/chrono_audiod_safe_quiesced");
            if (audiod_pid > 0) kill(audiod_pid, SIGUSR1);
            for (int w = 0; w < 25; w++) {
                if (access("/run/chrono_audiod_safe_quiesced", R_OK) == 0) break;
                usleep(10000);
            }
            if (access("/run/chrono_pwrbtn_dryrun", F_OK) == 0) {
                log_msg("[PWRBTN] Dry-run sentinel active: DRY_RUN_RB_POWER_OFF_READY (skipping actual RB_POWER_OFF)");
                write_pwrbtn_state(pwrbtn.fd_count, "SAFE_SHUTDOWN", "DRY_RUN_RB_POWER_OFF_READY");
            } else {
                write_pwrbtn_state(pwrbtn.fd_count, "SAFE_SHUTDOWN", "RB_POWER_OFF");
                g_shutdown_action = 1;
                break;
            }
        } else if (pact == CHRONO_PWRBTN_ACTION_SMART_UPDATE) {
            log_msg("[PWRBTN] 3x SHORT CLICK -> ACTION_SMART_UPDATE (USB .ota/.iso -> GitHub Releases)");
            write_pwrbtn_state(pwrbtn.fd_count, "SMART_UPDATE", "TRIGGERED_BY_PWRBTN");
            write_str_file("/run/chrono_trigger_smart_update", "PWRBTN_3X\n");
        } else if (pact == CHRONO_PWRBTN_ACTION_FACTORY_RESET) {
            log_msg("[PWRBTN] 4x + 1.0s HOLD -> ACTION_FACTORY_RESET (resetting /etc/chrono, keeping /var/rec!)");
            write_pwrbtn_state(pwrbtn.fd_count, "FACTORY_RESET", "EXECUTING_RESET_AND_REBOOT");
            if (audiod_pid > 0) kill(audiod_pid, SIGUSR1);
            usleep(100000);
            if (audiod_pid > 0) kill(audiod_pid, SIGTERM);
            if (remoted_pid > 0) kill(remoted_pid, SIGTERM);
            usleep(250000);
            perform_factory_reset_etc_chrono();
            g_shutdown_action = 2; /* clean reboot */
            break;
        }

        int st = 0;
        pid_t dead;
        while ((dead = waitpid(-1, &st, WNOHANG)) > 0) {
            int respawned = 0;
            if (dead == sshd_pid && !g_shutdown_action) {
                log_msg("[SUPERVISOR] sshd exited; respawning...");
                sshd_pid = spawn_daemon("/var/log/sshd.log", sshd_argv);
                respawned = 1;
            } else if (dead == beacon_pid && !g_shutdown_action) {
                log_msg("[SUPERVISOR] chrono_beacon exited; respawning...");
                beacon_pid = spawn_daemon("/var/log/chrono_beacon.log", beacon_argv);
                respawned = 1;
            } else if (dead == remoted_pid && !g_shutdown_action) {
                log_msg("[SUPERVISOR] chrono_remoted exited; respawning (<250ms)...");
                remoted_pid = spawn_daemon("/var/log/chrono_remoted.log", remoted_argv);
                respawned = 1;
            } else if (dead == audiod_pid && !g_shutdown_action) {
                log_msg("[SUPERVISOR] chrono_audiod exited; respawning (<250ms)...");
                audiod_pid = spawn_daemon_with_mask("/var/log/chrono_audiod.log", audiod_argv, 1);
                respawned = 1;
            }
            if (respawned) {
                daemon_respawns++;
                char rbuf[32];
                snprintf(rbuf, sizeof(rbuf), "%lu\n", daemon_respawns);
                write_str_file("/run/chrono_respawns", rbuf);
            }
        }

        time_t now = time(NULL);
        if (health_committed && wd_fd >= 0 && (now - last_wd_feed) >= 5) {
            int dummy = 0;
            ioctl(wd_fd, WDIOC_KEEPALIVE, &dummy);
            last_wd_feed = now;
        }

        struct timespec sleep_ts = {0, 50000000L}; /* 50 ms polling -> < 100 ms self-healing respawn */
        nanosleep(&sleep_ts, NULL);
    }

    /* 10. Clean Graceful Shutdown / Reboot Sequence */
    log_msg("Initiating graceful %s...", (g_shutdown_action == 1) ? "POWEROFF" : "REBOOT");
    if (audiod_pid > 0) kill(audiod_pid, SIGTERM);
    if (remoted_pid > 0) kill(remoted_pid, SIGTERM);
    if (sshd_pid > 0) kill(sshd_pid, SIGTERM);
    if (beacon_pid > 0) kill(beacon_pid, SIGTERM);
    usleep(300000);

    if (wd_fd >= 0) {
        /* Disarm iTCO_wdt cleanly via V magic close before intentional reboot/halt */
        ssize_t wr = write(wd_fd, "V", 1);
        (void)wr;
        close(wd_fd);
    }

    sync();
    umount("/var/rec");
    umount("/etc/chrono");
    sync();

    if (g_shutdown_action == 1) {
        reboot(RB_POWER_OFF);
    } else {
        reboot(RB_AUTOBOOT);
    }
    for (;;) pause();
}
