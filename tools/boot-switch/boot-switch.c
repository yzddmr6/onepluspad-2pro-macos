/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Boot switcher and boot-guard helper:
 *   Linux: list, default <macos|linux|android>, next <macos|linux|android|menu>, clear-attempts
 *   macOS: next <macos|linux|android|menu>, clear-attempts
 *
 * Mailbox writes use `boot/stage0/handoff.h` (PMIC SDAM2 nvmem sysfs on Linux,
 * ErhaiBootMailbox IOKit service on macOS). On Linux, ESP operations verify `macos_esp`
 * via `lsblk` and delegate `unixnu.toml` parsing/updating to `boot/menu/config.py`.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __linux__
#include <dirent.h>
#include <sys/mount.h>
#endif

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#endif

#include "../../boot/stage0/handoff.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define EFI_SYSTEM_PART_GUID "c12a7328-f81f-11d2-ba4b-00a0c93ec93b"

struct cli_opts {
    const char *cmd;
    const char *target;
    const char *config_path;
    const char *mailbox_file;
    int         no_reboot;
};

static void usage(FILE *out)
{
#ifdef __APPLE__
    fprintf(out, "usage:\n  boot-switch next <macos|linux|android|menu> [--no-reboot]\n"
                 "  boot-switch clear-attempts\n");
#else
    fprintf(out, "usage:\n  boot-switch list [--config FILE]\n"
                 "  boot-switch default <macos|linux|android> [--config FILE]\n"
                 "  boot-switch next <macos|linux|android|menu> [--no-reboot] [--mailbox-file FILE]\n"
                 "  boot-switch clear-attempts [--mailbox-file FILE]\n");
#endif
}

static int parse_target(const char *s, const char **canonical, unsigned *id_out)
{
    if (!s) return -1;
    if (strcasecmp(s, "android") == 0) { *canonical = "android"; *id_out = STAGE0_ID_ANDROID; return 0; }
    if (strcasecmp(s, "macos") == 0)   { *canonical = "macos";   *id_out = STAGE0_ID_MACOS;   return 0; }
    if (strcasecmp(s, "linux") == 0 || strcasecmp(s, "ubuntu") == 0) {
        *canonical = "linux"; *id_out = STAGE0_ID_LINUX; return 0;
    }
    if (strcasecmp(s, "menu") == 0)    { *canonical = "menu";    *id_out = STAGE0_ID_MENU;    return 0; }
    return -1;
}

static int parse_cli(int argc, char **argv, struct cli_opts *o)
{
    int under_pkexec = getenv("PKEXEC_UID") != NULL;
    memset(o, 0, sizeof(*o));
    if (argc < 2) return -1;
    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) { usage(stdout); exit(0); }
    o->cmd = argv[1];
    int i = 2;
#ifdef __linux__
    int need_target = strcmp(o->cmd, "next") == 0 || strcmp(o->cmd, "default") == 0;
    int valid_noarg = strcmp(o->cmd, "clear-attempts") == 0 || strcmp(o->cmd, "list") == 0;
#else
    int need_target = strcmp(o->cmd, "next") == 0;
    int valid_noarg = strcmp(o->cmd, "clear-attempts") == 0;
#endif
    if (need_target) {
        if (i >= argc || argv[i][0] == '-') return -1;
        o->target = argv[i++];
    } else if (!valid_noarg) {
        return -1;
    }
    while (i < argc) {
        const char *arg = argv[i++];
        if (strcmp(arg, "--no-reboot") == 0) o->no_reboot = 1;
#ifdef __linux__
        else if (!under_pkexec && strcmp(arg, "--config") == 0 && i < argc) o->config_path = argv[i++];
        else if (!under_pkexec && strcmp(arg, "--mailbox-file") == 0 && i < argc) o->mailbox_file = argv[i++];
#endif
        else { (void)under_pkexec; return -1; }
    }
    return 0;
}

static int run_argv(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) { execv(argv[0], argv); _exit(127); }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

#ifdef __linux__

static int capture_lsblk(const char *prog, const char *dev, char *out, size_t cap)
{
    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (pid == 0) {
        char *args[] = { "lsblk", "-dnro", "PARTTYPE,PARTLABEL", (char *)dev, NULL };
        close(pfd[0]);
        if (dup2(pfd[1], STDOUT_FILENO) < 0) _exit(127);
        close(pfd[1]);
        if (prog[0] == '/') execv(prog, args);
        else execvp(prog, args);
        _exit(127);
    }
    close(pfd[1]);
    size_t total = 0;
    for (ssize_t n; total + 1 < cap && (n = read(pfd[0], out + total, cap - 1 - total)) != 0;) {
        if (n > 0) total += (size_t)n;
        else if (errno != EINTR) break;
    }
    close(pfd[0]);
    out[total] = '\0';
    int st = 0;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

static int run_config_py(int is_write, const char *toml_path, const char *target_os)
{
    const char *canonical = NULL;
    unsigned id = 0;
    if (is_write && (parse_target(target_os, &canonical, &id) != 0 || id == STAGE0_ID_MENU)) {
        fprintf(stderr, "boot-switch: unknown operating system '%s' (expected macos, linux or android)\n", target_os);
        return -1;
    }
    char script[PATH_MAX] = "/usr/lib/erhai/boot-switch/config.py";
    if (getenv("PKEXEC_UID") == NULL) {
        const char *env = getenv("BOOT_SWITCH_CONFIG_PY");
        if (env && env[0] && strlen(env) + 1 < sizeof(script)) strcpy(script, env);
    }
    if (access(script, R_OK) != 0) {
        char exe[PATH_MAX];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        char *slash = (n > 0 && (exe[n] = '\0', 1)) ? strrchr(exe, '/') : NULL;
        if (!slash || (*slash = '\0', snprintf(script, sizeof(script), "%s/../../boot/menu/config.py", exe)) <= 0 ||
            access(script, R_OK) != 0) {
            fprintf(stderr, "boot-switch: boot/menu/config.py not found\n");
            return -1;
        }
    }
    char *args[] = {
        "/usr/bin/python3", script, is_write ? "default" : "list",
        (char *)toml_path, (char *)canonical, NULL
    };
    return run_argv(args);
}

static int resolve_verified_esp_device(char *part_dev, size_t cap)
{
    const char *link_path = "/dev/disk/by-partlabel/" BOOT_SWITCH_DEFAULT_ESP;
    const char *lsblk_bin = "/usr/bin/lsblk";
    if (getenv("PKEXEC_UID") == NULL) {
        const char *override = getenv("BOOT_SWITCH_ESP_LINK");
        if (override && override[0]) link_path = override;
        lsblk_bin = "lsblk";
    }
    char resolved[PATH_MAX], line[256], guid[64], label[64], extra[8];
    if (!realpath(link_path, resolved) || strlen(resolved) + 1 >= cap) {
        fprintf(stderr, "boot-switch: partition %s not found: %s\n", link_path, strerror(errno));
        return -1;
    }
    if (capture_lsblk(lsblk_bin, resolved, line, sizeof(line)) != 0 ||
        sscanf(line, "%63s %63s %7s", guid, label, extra) != 2 ||
        strcasecmp(guid, EFI_SYSTEM_PART_GUID) != 0 ||
        strcmp(label, BOOT_SWITCH_DEFAULT_ESP) != 0) {
        fprintf(stderr, "boot-switch: %s failed lsblk EFI System Partition / '%s' check\n",
                resolved, BOOT_SWITCH_DEFAULT_ESP);
        return -1;
    }
    strcpy(part_dev, resolved);
    return 0;
}

static int find_existing_mount(const char *part_dev, int need_rw, char *mnt_out, size_t cap)
{
    FILE *fp = fopen("/proc/mounts", "r");
    if (!fp) return 0;
    char dev[PATH_MAX], mnt[PATH_MAX], fstype[64], opts[256], dev_real[PATH_MAX];
    int found = 0;
    while (fscanf(fp, "%4095s %4095s %63s %255s %*d %*d\n", dev, mnt, fstype, opts) == 4) {
        if (strcmp(realpath(dev, dev_real) ? dev_real : dev, part_dev) != 0) continue;
        if (need_rw && strncmp(opts, "rw,", 3) != 0 && strcmp(opts, "rw") != 0 && !strstr(opts, ",rw,")) continue;
        if (strlen(mnt) + 1 < cap) { strcpy(mnt_out, mnt); found = 1; break; }
    }
    fclose(fp);
    return found;
}

static int linux_esp_config_op(int is_write, const char *target_os)
{
    char part_dev[PATH_MAX], mnt[PATH_MAX], toml_path[PATH_MAX];
    if (resolve_verified_esp_device(part_dev, sizeof(part_dev)) != 0) return -1;

    int mounted_temp = 0;
    if (!find_existing_mount(part_dev, is_write, mnt, sizeof(mnt))) {
        snprintf(mnt, sizeof(mnt), "%s/boot-switch.XXXXXX", access("/run", W_OK | X_OK) == 0 ? "/run" : "/tmp");
        if (!mkdtemp(mnt)) return -1;
        unsigned long flags = MS_NODEV | MS_NOEXEC | MS_NOSUID | (is_write ? 0UL : MS_RDONLY);
        if (mount(part_dev, mnt, "vfat", flags, NULL) != 0) {
            fprintf(stderr, "boot-switch: mount %s: %s\n", part_dev, strerror(errno));
            rmdir(mnt);
            return -1;
        }
        mounted_temp = 1;
    }
    int tn = snprintf(toml_path, sizeof(toml_path), "%s/EFI/UniXNU/unixnu.toml", mnt);
    int rc = (tn > 0 && (size_t)tn < sizeof(toml_path)) ? run_config_py(is_write, toml_path, target_os) : -1;
    if (is_write) sync();
    if (mounted_temp && umount2(mnt, 0) == 0) rmdir(mnt);
    return rc;
}

#define SDAM_PERIPH_TYPE_OFFSET 0x44
#define SDAM_PERIPH_TYPE_SDAM   0x04u

static int compatible_contains(const char *path, const char *needle)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[512];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    for (ssize_t i = 0; i < n; ) {
        if (strstr(buf + i, needle) != NULL) return 1;
        i += (ssize_t)strlen(buf + i) + 1;
    }
    return 0;
}

static int find_sdam_nvmem(char *out, size_t cap)
{
    const char *nvmem_dir = "/sys/bus/nvmem/devices";
    if (getenv("PKEXEC_UID") == NULL) {
        const char *override = getenv("BOOT_SWITCH_NVMEM_DIR");
        if (override && override[0]) nvmem_dir = override;
    }
    char want_node[32];
    snprintf(want_node, sizeof(want_node), "nvram@%04x", (BOOT_SWITCH_SDAM_PPID & 0xFFu) << 8);

    DIR *dir = opendir(nvmem_dir);
    if (!dir) {
        fprintf(stderr, "boot-switch: open %s: %s\n", nvmem_dir, strerror(errno));
        return -1;
    }
    int found = 0;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "spmi_sdam", 9) != 0) continue;
        char of_link[PATH_MAX], of_real[PATH_MAX], compat[PATH_MAX];
        if (snprintf(of_link, sizeof(of_link), "%s/%s/of_node", nvmem_dir, de->d_name) >= (int)sizeof(of_link))
            continue;
        if (!realpath(of_link, of_real)) continue;
        char *slash = strrchr(of_real, '/');
        if (!slash || strcmp(slash + 1, want_node) != 0) continue;
        *slash = '\0';
        if (snprintf(compat, sizeof(compat), "%s/compatible", of_real) >= (int)sizeof(compat))
            continue;
        if (!compatible_contains(compat, "qcom,pmk8550")) continue;
        if (snprintf(out, cap, "%s/%s/nvmem", nvmem_dir, de->d_name) >= (int)cap) continue;
        found = 1;
        break;
    }
    closedir(dir);
    if (!found) {
        fprintf(stderr, "boot-switch: pmk8550 SDAM2 (%s) not found under %s\n", want_node, nvmem_dir);
        return -1;
    }
    return 0;
}

static int sdam_pread8(void *ctx, stage0_u8 reg, stage0_u8 *val)
{
    int fd = *(const int *)ctx;
    return pread(fd, val, 1, (off_t)reg) == 1 ? 0 : -1;
}

static int sdam_pwrite8(void *ctx, stage0_u8 reg, stage0_u8 val)
{
    int fd = *(const int *)ctx;
    if (pwrite(fd, &val, 1, (off_t)reg) != 1) return -1;
    stage0_u8 rb = (stage0_u8)~val;
    if (pread(fd, &rb, 1, (off_t)reg) != 1 || rb != val) return -1;
    return 0;
}

static int linux_sdam_op(const char *file_override, int op, unsigned target)
{
    char resolved[PATH_MAX];
    const char *path = file_override;
    if (!path) {
        if (find_sdam_nvmem(resolved, sizeof(resolved)) != 0) return -1;
        path = resolved;
    }
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "boot-switch: open %s: %s\n", path, strerror(errno));
        return -1;
    }
    stage0_u8 sdam_type = 0;
    if (pread(fd, &sdam_type, 1, SDAM_PERIPH_TYPE_OFFSET) != 1 || sdam_type != SDAM_PERIPH_TYPE_SDAM) {
        fprintf(stderr, "boot-switch: %s failed SDAM type check (offset 0x44 = 0x%02x, expected 0x%02x)\n",
                path, sdam_type, SDAM_PERIPH_TYPE_SDAM);
        close(fd);
        return -1;
    }
    struct stage0_sdam_io io = { sdam_pread8, sdam_pwrite8, &fd, (stage0_u8)BOOT_SWITCH_SDAM_OFFSET };
    int rc = 0;
    if (op == 1) {
        rc = stage0_sdam_request_write(&io, target);
        if (rc == 0) (void)stage0_sdam_guard_clear(&io);
    } else if (op == 2) {
        rc = stage0_sdam_request_clear(&io) ? 0 : -1;
    } else {
        rc = stage0_sdam_guard_clear(&io);
    }
    if (file_override) (void)fsync(fd);
    close(fd);
    return rc;
}

static int trigger_os_reboot(void)
{
    sync();
    const char *bins[][3] = {
        { "/usr/bin/systemctl", "reboot", NULL }, { "/bin/systemctl", "reboot", NULL },
        { "/usr/sbin/reboot", NULL, NULL },       { "/sbin/reboot", NULL, NULL },
    };
    for (size_t i = 0; i < sizeof(bins) / sizeof(bins[0]); ++i) {
        if (access(bins[i][0], X_OK) == 0 && run_argv((char *const *)bins[i]) == 0) return 0;
    }
    fprintf(stderr, "boot-switch: failed to invoke system reboot\n");
    return -1;
}

#endif /* __linux__ */

#ifdef __APPLE__

static int macos_kext_op(const char *key, CFTypeRef val)
{
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("ErhaiBootMailbox"));
    if (!s) {
        fprintf(stderr, "boot-switch: ErhaiBootMailbox kernel service is not loaded\n");
        return -1;
    }
    CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, key, kCFStringEncodingUTF8);
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(d, k, val);
    kern_return_t kr = IORegistryEntrySetCFProperties(s, d);
    CFRelease(d);
    CFRelease(k);
    IOObjectRelease(s);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "boot-switch: ErhaiBootMailbox refused '%s': 0x%x%s\n",
                key, kr, kr == kIOReturnNotPrivileged ? " (run as root / sudo)" : "");
        return -1;
    }
    return 0;
}

static int trigger_os_reboot(void)
{
    sync();
    char *args[] = { "/sbin/shutdown", "-r", "now", NULL };
    return run_argv(args);
}

#endif /* __APPLE__ */

int main(int argc, char **argv)
{
    struct cli_opts opts;
    if (parse_cli(argc, argv, &opts) != 0) {
        usage(stderr);
        return 2;
    }

#ifdef __linux__
    if (strcmp(opts.cmd, "list") == 0) {
        return (opts.config_path ? run_config_py(0, opts.config_path, NULL) : linux_esp_config_op(0, NULL)) == 0 ? 0 : 1;
    }
    if (strcmp(opts.cmd, "default") == 0) {
        int rc = opts.config_path ? run_config_py(1, opts.config_path, opts.target) : linux_esp_config_op(1, opts.target);
        return rc == 0 ? 0 : 1;
    }
#endif

    if (strcmp(opts.cmd, "next") == 0) {
        const char *canonical = NULL;
        unsigned target_id = STAGE0_ID_NONE;
        if (parse_target(opts.target, &canonical, &target_id) != 0) {
            fprintf(stderr, "boot-switch: unknown boot target '%s' (expected macos, linux, android or menu)\n", opts.target);
            return 2;
        }
#ifdef __linux__
        if (linux_sdam_op(opts.mailbox_file, 1, target_id) != 0) return 1;
        if (!opts.no_reboot && trigger_os_reboot() != 0) {
            (void)linux_sdam_op(opts.mailbox_file, 2, 0);
            return 1;
        }
        return 0;
#elif defined(__APPLE__)
        CFStringRef v = CFStringCreateWithCString(kCFAllocatorDefault, canonical, kCFStringEncodingUTF8);
        int rc = macos_kext_op("request-next", v);
        CFRelease(v);
        return (rc == 0 && (opts.no_reboot || trigger_os_reboot() == 0)) ? 0 : 1;
#endif
    }

#ifdef __linux__
    return linux_sdam_op(opts.mailbox_file, 0, 0) == 0 ? 0 : 1;
#elif defined(__APPLE__)
    return macos_kext_op("clear-attempts", kCFBooleanTrue) == 0 ? 0 : 1;
#endif
}
