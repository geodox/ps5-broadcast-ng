#include "bng_config.h"
#include "broadcast.h"
#include "hermes_ui.h"
#include "kmem_lock.h"
#include "libressl_dyn.h"
#include "shellui_coord.h"
#include "stream_avcap.h"
#include "stream_log.h"
#include "version.h"
#include "web_ui.h"

#include <arpa/inet.h>
#include <machine/reg.h>
#include <netinet/in.h>
#include <ps5/kernel.h>
#include <ps5/mdbg.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BNG_PID_PATH "/data/broadcast-ng/pid"
#define KP_PID_OFF   72

extern long __syscall(long num, ...);

static atomic_int g_quit = 0;

static void on_signal(int sig) {
    (void)sig;
    atomic_store(&g_quit, 1);
}

static void coord_notify_cb(const char *msg) {
    dng_notify("%s", msg);
}

/* ---- Process & memory helpers (cooperative with ps5-shellui-coord) ---- */

static int scan_needle(const uint8_t *p, int size, const char *n, size_t nl) {
    for (int i = 0; i + (int)nl + 1 <= size; i++) {
        if (p[i] == (uint8_t)n[0] && memcmp(p + i, n, nl) == 0 && p[i + nl] == '\0')
            return i;
    }
    return -1;
}

static pid_t find_pid(const char *comm) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    pid_t me = getpid(), found = -1;
    size_t sz = 0, nl = strlen(comm);
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0) return -1;
    uint8_t *buf = malloc(sz);
    if (!buf) return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0) != 0) { free(buf); return -1; }
    for (uint8_t *p = buf; p < buf + sz; ) {
        int ss = *(int *)p;
        if (ss <= 0 || p + ss > buf + sz) break;
        pid_t pid = *(pid_t *)(p + KP_PID_OFF);
        if (scan_needle(p, ss, comm, nl) >= 0 && pid != me) found = pid;
        p += ss;
    }
    free(buf);
    return found;
}

static int sys_ptrace(int req, pid_t pid, caddr_t addr, int data) {
    uint8_t pc[16];
    memset(pc, 0xff, sizeof(pc));
    pid_t me = getpid();
    uint8_t caps[16];
    int ret = -1;
    kmem_lock();
    uint64_t authid = kernel_get_ucred_authid(me);
    if (authid && kernel_get_ucred_caps(me, caps) == 0) {
        if (kernel_set_ucred_authid(me, 0x4800000000010003L) == 0 &&
            kernel_set_ucred_caps(me, pc) == 0) {
            ret = (int)__syscall(SYS_ptrace, req, pid, addr, data);
        }
        kernel_set_ucred_authid(me, authid);
        kernel_set_ucred_caps(me, caps);
    }
    kmem_unlock();
    return ret;
}

static int ptg(pid_t pid, struct reg *r) { return sys_ptrace(PT_GETREGS, pid, (caddr_t)r, 0); }
static int pts(pid_t pid, struct reg *r) { return sys_ptrace(PT_SETREGS, pid, (caddr_t)r, 0); }

static int remote_read(pid_t pid, uintptr_t a, void *o, size_t l) {
    return mdbg_copyout(pid, (intptr_t)a, o, l);
}

static int remote_write_attached(pid_t pid, uintptr_t a, const void *s, size_t l) {
    struct ptrace_io_desc iod;
    memset(&iod, 0, sizeof(iod));
    iod.piod_op   = PIOD_WRITE_D;
    iod.piod_offs = (void *)a;
    iod.piod_addr = (void *)s;
    iod.piod_len  = l;
    return sys_ptrace(PT_IO, pid, (caddr_t)&iod, 0);
}

static int remote_write_live(pid_t pid, uintptr_t a, const void *s, size_t l) {
    const uint8_t *src = (const uint8_t *)s;
    while (l) {
        size_t n = 0x1000u - (a & 0xfffu);
        if (n > l) n = l;
        if (kernel_proc_copyin(pid, src, (intptr_t)a, n) != 0) return -1;
        a += n;
        src += n;
        l -= n;
    }
    return 0;
}

static uintptr_t gadget_of(pid_t pid) {
    intptr_t a = kernel_dynlib_resolve(pid, 0x1, "HoLVWNanBBc");
    if (!a) a = kernel_dynlib_resolve(pid, 0x2001, "HoLVWNanBBc");
    return a ? (uintptr_t)a + 0xa : 0;
}

static int remote_syscall(pid_t pid, uintptr_t g, uint64_t sn,
                          uint64_t a0, uint64_t a1, uint64_t a2,
                          uint64_t a3, uint64_t a4, uint64_t a5, uint64_t *ret) {
    struct reg bak, jmp;
    if (ptg(pid, &bak)) return -1;
    jmp = bak;
    jmp.r_rax = (int64_t)sn;
    jmp.r_rdi = a0; jmp.r_rsi = a1; jmp.r_rdx = a2;
    jmp.r_r10 = a3; jmp.r_r8  = a4; jmp.r_r9  = a5;
    jmp.r_rip = (int64_t)g;
    if (pts(pid, &jmp)) return -1;
    int rc = -1;
    for (int i = 0; i < 1000; i++) {
        if (sys_ptrace(PT_STEP, pid, (caddr_t)1, 0)) break;
        if (waitpid(pid, 0, 0) == -1) break;
        if (ptg(pid, &jmp)) break;
        if ((uint64_t)jmp.r_rsp > (uint64_t)bak.r_rsp) {
            *ret = (uint64_t)jmp.r_rax;
            rc = 0;
            break;
        }
    }
    if (pts(pid, &bak)) rc = -1;
    return rc;
}

static uintptr_t remote_mmap_rwx(pid_t pid, uintptr_t g, size_t len) {
    uint64_t ret = 0;
    int src = remote_syscall(pid, g, 477 /* SYS_mmap */, 0, len,
                             PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
                             (uint64_t)-1, 0, &ret);
    if (src || ret == (uint64_t)MAP_FAILED || !ret) {
        slog("[main] remote_mmap(%zu) failed rc=%d ret=%#lx\n", len, src, (unsigned long)ret);
        return 0;
    }
    if (kernel_mprotect(pid, (intptr_t)ret, len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        slog("[main] kernel_mprotect RWX @%#lx failed\n", (unsigned long)ret);
        return 0;
    }
    return (uintptr_t)ret;
}

static int install_shellui_hook(pid_t shell_pid) {
    int afd = shellui_coord_attach_lock(5000);
    int rc = -1;

    if (sys_ptrace(PT_ATTACH, shell_pid, 0, 0) == 0 && waitpid(shell_pid, 0, 0) != -1) {
        uintptr_t g = gadget_of(shell_pid);
        if (g) {
            rc = hermes_ui_install(shell_pid, g, remote_mmap_rwx,
                                   remote_read, remote_write_attached);
        } else {
            slog("[main] syscall gadget not found in SceShellUI (pid=%d)\n", (int)shell_pid);
        }
        sys_ptrace(PT_DETACH, shell_pid, 0, 0);
    } else {
        slog("[main] PT_ATTACH SceShellUI (pid=%d) failed\n", (int)shell_pid);
    }

    shellui_coord_attach_unlock(afd);
    return rc;
}

/* ---- Instance management & LAN IP ---- */

static void kill_previous_instance(void) {
    FILE *fp = fopen(BNG_PID_PATH, "r");
    if (!fp) return;
    int old_pid = 0;
    if (fscanf(fp, "%d", &old_pid) == 1 && old_pid > 1 && old_pid != (int)getpid()) {
        if (kill((pid_t)old_pid, SIGTERM) == 0) {
            for (int i = 0; i < 30; i++) {
                if (kill((pid_t)old_pid, 0) != 0) break;
                usleep(100000);
            }
        }
    }
    fclose(fp);
}

static void write_pid_file(void) {
    mkdir(BNG_DATA_DIR, 0777);
    FILE *fp = fopen(BNG_PID_PATH, "w");
    if (fp) {
        fprintf(fp, "%d\n", (int)getpid());
        fclose(fp);
    }
}

static void get_local_ip(char *out, size_t cap) {
    snprintf(out, cap, "ps5");
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return;
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
    if (connect(s, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
        struct sockaddr_in local;
        socklen_t llen = sizeof(local);
        if (getsockname(s, (struct sockaddr *)&local, &llen) == 0) {
            inet_ntop(AF_INET, &local.sin_addr, out, (socklen_t)cap);
        }
    }
    close(s);
}

extern int sceKernelSetProcessName(const char *name);

int main(void) {
    sceKernelSetProcessName("ps5-broadcast-ng");
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);

    mkdir(BNG_DATA_DIR, 0777);
    kill_previous_instance();
    write_pid_file();

    stream_log_init(BNG_LOG_PATH);
    slog("========================================\n");
    slog("ps5-broadcast-ng %s starting (pid=%d)\n", BNG_VERSION_FULL, (int)getpid());

    if (libressl_init() != 0) {
        slog("[main] WARN: libSceLibreSsl3 init failed (%s); RTMPS unavailable\n", g_ssl_err);
    }
    if (stream_avcap_global_init() != 0) {
        slog("[main] WARN: libSceAvcap2 global init failed\n");
    }

    broadcast_init();

    if (web_ui_start(BNG_WEB_PORT) != 0) {
        slog("[main] FATAL: could not bind web UI port %u\n", BNG_WEB_PORT);
        dng_notify("ps5-broadcast-ng: port %u in use", BNG_WEB_PORT);
        stream_log_close();
        return 1;
    }

    /* Install chainable Control Center Broadcast-FC Hermes hook */
    pid_t shell_pid = find_pid("SceShellUI");
    if (shell_pid > 0) {
        if (install_shellui_hook(shell_pid) == 0) {
            slog("[main] native Broadcast UI hook installed in SceShellUI (pid=%d)\n", (int)shell_pid);
            if (hermes_ui_was_fresh()) {
                slog("[main] fresh Hermes hook — requesting coalesced SceShellUI restart via ps5-shellui-coord\n");
                shellui_coord_request("ps5-broadcast-ng", shell_pid, 0, 0);
            }
        } else {
            slog("[main] WARN: native Broadcast UI hook skipped (web UI on :%u still active)\n", BNG_WEB_PORT);
        }
    } else {
        slog("[main] SceShellUI not found yet — will hook on spawn\n");
    }

    char ip[64];
    get_local_ip(ip, sizeof(ip));
    slog("[main] ready -> http://%s:%u\n", ip, BNG_WEB_PORT);
    dng_notify("ps5-broadcast-ng %s\nhttp://%s:%u", BNG_VERSION, ip, BNG_WEB_PORT);

    uint32_t coord_tick = 0;
    uint32_t proc_tick  = 0;
    time_t   last_shell_restart = 0;
    int      shell_restart_burst = 0;
    int      reinstall_paused = 0;

    while (!atomic_load(&g_quit)) {
        /* ~40 Hz Hermes HBC classification poll */
        if (shell_pid > 0) {
            hermes_ui_poll(shell_pid, remote_read, remote_write_live);
        }

        /* ~5 Hz cooperative SceShellUI restart queue ticker */
        if (++coord_tick >= 8u) {
            coord_tick = 0;
            if (shell_pid > 0) {
                int trc = shellui_coord_tick(shell_pid, coord_notify_cb);
                if (trc == 1) slog("[main] sent 1s warning toast for coalesced SceShellUI restart\n");
                else if (trc == 2) slog("[main] executed coalesced SceShellUI restart\n");
            }
        }

        /* ~1 Hz SceShellUI respawn detection + crash-loop guard */
        if (++proc_tick >= 40u) {
            proc_tick = 0;
            pid_t np = find_pid("SceShellUI");
            if (np > 0 && np != shell_pid) {
                int intentional = (shell_pid > 0) ? shellui_coord_was_intentional(shell_pid) : 1;
                if (!intentional) {
                    time_t now = time(NULL);
                    if (last_shell_restart && (now - last_shell_restart) < 60)
                        shell_restart_burst++;
                    else
                        shell_restart_burst = 1;
                    last_shell_restart = now;
                }
                hermes_ui_reset();
                shell_pid = np;

                if (!intentional && (reinstall_paused || shell_restart_burst >= 2)) {
                    reinstall_paused = 1;
                    slog("[main] CRASH-LOOP GUARD: SceShellUI restarted %d times in <60s — pausing auto-rehook\n",
                         shell_restart_burst);
                    dng_notify("ps5-broadcast-ng: ShellUI crash loop — paused UI hook");
                } else {
                    slog("[main] SceShellUI %s (new pid=%d) — waiting for libhermes...\n",
                         intentional ? "reloaded" : "restarted", (int)np);
                    int ready = 0;
                    for (int w = 0; w < 300 && !atomic_load(&g_quit); w++) {
                        uint32_t hh = 0;
                        if (find_pid("SceShellUI") != np) break;
                        if (kernel_dynlib_handle(np, "libhermes-0.11.sprx", &hh) == 0) {
                            ready = 1;
                            break;
                        }
                        usleep(100000);
                    }
                    if (ready) {
                        for (int attempt = 0; attempt < 4 && !atomic_load(&g_quit); attempt++) {
                            if (find_pid("SceShellUI") != np) break;
                            if (install_shellui_hook(np) == 0) {
                                slog("[main] re-hooked SceShellUI (pid=%d)\n", (int)np);
                                break;
                            }
                            usleep(500000);
                        }
                    }
                }
            }
        }

        usleep(25000);
    }

    slog("[main] shutting down...\n");
    broadcast_shutdown();
    web_ui_stop();
    unlink(BNG_PID_PATH);
    stream_log_close();
    return 0;
}
