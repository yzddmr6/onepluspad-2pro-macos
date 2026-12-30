// SPDX-License-Identifier: BSD-2-Clause-Patent
// erhai-virt: runs one arm64 Linux guest on the Gunyah hypervisor through the Sm8750Gunyah driver. A thread per vCPU handles its own
// exits; the main thread handles the terminal.
#include <IOKit/IOKitLib.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_error.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#include <vmnet/vmnet.h>

#include "Devices.h"
#include "GuestTree.h"
#include "Sm8750GunyahClient.h"
#include "Virtio.h"

enum { BLOCK, CONSOLE, NET, DEVICES };
enum { TREE_ROOM = 64 << 10 };   // four times the largest tree that main() builds: the resource manager adds its nodes in place
// SHARED is the size that the driver keeps ready, so that a full queue of disk pages (almost 1 MiB) and the
// network's buffers fit beside each other.
enum { SHARED = SM8750_GUNYAH_SHARED, ESCAPE = 0x1d };
enum { VIRTIO_BLK_F_SEG_MAX = 1 << 2, VIRTIO_BLK_F_RO = 1 << 5, VIRTIO_BLK_F_FLUSH = 1 << 9, VIRTIO_NET_F_CSUM = 1 << 0,
       VIRTIO_NET_F_GUEST_CSUM = 1 << 1, VIRTIO_NET_F_MAC = 1 << 5, VIRTIO_NET_F_GUEST_TSO4 = 1 << 7, VIRTIO_NET_F_GUEST_TSO6 = 1 << 8,
       VIRTIO_NET_F_HOST_TSO4 = 1 << 11, VIRTIO_NET_F_HOST_TSO6 = 1 << 12, VIRTIO_NET_F_MRG_RXBUF = 1 << 15 };

static io_connect_t machine;
static struct region shared;
static struct device devices[DEVICES];
static pthread_mutex_t locks[DEVICES] = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER};
// The network's two directions each have a thread and a lock, so that a vCPU that sends an acknowledgement does not wait until the
// host's TCP has dealt with it. Its registers are under both locks: locks[NET], which is the receiver's, then the sender's.
static pthread_mutex_t sending = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool failed;   // a vCPU, and with it the machine
static atomic_bool ended;    // the machine
static int wake[2];          // to the main thread: a reason to look again
static uint8_t typed[256];
static size_t typed_bytes;   // under the console's lock
static uint8_t mac[6];
static void fail(const char *what, kern_return_t rc)
{
    fprintf(stderr, "erhai-virt: %s: %s\n", what, rc ? mach_error_string(rc) : strerror(errno));
    exit(1);
}
static void nudge(void) { (void)!write(wake[1], "", 1); }   // a full pipe is reason enough
static struct termios terminal;
static volatile sig_atomic_t raw;
// Not through the main thread, which may wait for a lock that a vCPU holds while nobody reads its output. The driver takes the
// machine down when the process ends, however it ends.
static void on_signal(int number)
{
    if (raw)
        tcsetattr(STDIN_FILENO, TCSANOW, &terminal);
    _exit(128 + number);
}
static void interrupt(struct device *d)
{
    const uint64_t label = GUEST_BELL + (uint64_t)(d - devices);
    const kern_return_t rc = IOConnectCallScalarMethod(machine, kSm8750GunyahRing, &label, 1, NULL, NULL);
    if (rc)
        fprintf(stderr, "erhai-virt: doorbell %llu: %s\n", label, mach_error_string(rc));
}

// ------------------------------------------------------------------------------------------------------------------- devices
static void console_deliver(struct device *d)
{
    struct buffer b[VQ_ENTRIES];
    uint16_t head;
    unsigned n;
    if (!typed_bytes || !(n = virtio_take(d, 0, b, &head)))
        return;
    const uint32_t done = virtio_fill(b, n, typed, (uint32_t)typed_bytes);
    memmove(typed, typed + done, typed_bytes -= done);
    virtio_give(d, 0, head, done);
    virtio_used(d, 0);
}
static void print(const uint8_t *from, size_t bytes)
{
    while (bytes) {
        const ssize_t n = write(STDOUT_FILENO, from, bytes);
        if (n <= 0)
            return;
        from += n;
        bytes -= (size_t)n;
    }
}
static void console_notify(struct device *d, unsigned queue)
{
    struct buffer b[VQ_ENTRIES];
    uint16_t head;
    unsigned n;
    bool any = false;
    if (!queue) {
        console_deliver(d);
        nudge();   // room for more
        return;
    }
    while ((n = virtio_take(d, 1, b, &head))) {
        for (unsigned i = 0; i < n && !b[i].write; ++i)
            print(b[i].at, b[i].bytes);
        virtio_give(d, 1, head, 0);
        any = true;
    }
    if (any)
        virtio_used(d, queue);
}

// The system's shared network: macOS is the guest's router, DHCP and name server, and translates its addresses.
static dispatch_queue_t net_queue[2];
static atomic_bool net_due[2];
static void net_work(void *index)
{
    const unsigned queue = (unsigned)(uintptr_t)index;
    pthread_mutex_t *lock = queue ? &sending : &locks[NET];
    net_due[queue] = false;
    pthread_mutex_lock(lock);
    (queue ? net_send : net_receive)(&devices[NET]);
    pthread_mutex_unlock(lock);
}
static void net_notify(struct device *d, unsigned queue)
{
    (void)d;
    if (!atomic_exchange(&net_due[queue], true))
        dispatch_async_f(net_queue[queue], (void *)(uintptr_t)queue, net_work);
}
API_AVAILABLE(macos(15.4))   // vmnet_enable_virtio_header_key
static void net_open(void)
{
    const dispatch_queue_attr_t serial = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
    net_queue[0] = dispatch_queue_create("erhai-virt.receive", serial);
    net_queue[1] = dispatch_queue_create("erhai-virt.send", serial);
    const dispatch_semaphore_t done = dispatch_semaphore_create(0);
    const xpc_object_t want = xpc_dictionary_create(NULL, NULL, 0);
    __block vmnet_return_t status = VMNET_FAILURE;
    xpc_dictionary_set_uint64(want, vmnet_operation_mode_key, VMNET_SHARED_MODE);
    xpc_dictionary_set_bool(want, vmnet_enable_tso_key, true);
    xpc_dictionary_set_bool(want, vmnet_enable_virtio_header_key, true);
    network = vmnet_start_interface(want, net_queue[0], ^(vmnet_return_t result, xpc_object_t got) {
        const char *address = got ? xpc_dictionary_get_string(got, vmnet_mac_address_key) : NULL;
        status = result;
        if (result == VMNET_SUCCESS && (!address || sscanf(address, "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", &mac[0], &mac[1], &mac[2], &mac[3],
                                                           &mac[4], &mac[5]) != 6))
            status = VMNET_FAILURE;
        if (status == VMNET_SUCCESS) {
            frame_bytes = xpc_dictionary_get_uint64(got, vmnet_max_packet_size_key) + NET_HEADER;
            packet_bytes = xpc_dictionary_get_uint64(got, vmnet_mtu_key);
            read_packets = xpc_dictionary_get_uint64(got, vmnet_read_max_packets_key);
            write_packets = xpc_dictionary_get_uint64(got, vmnet_write_max_packets_key);
            if (!read_packets || !write_packets)
                status = VMNET_FAILURE;
        }
        dispatch_semaphore_signal(done);
    });
    if (network)
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    if (status == VMNET_SUCCESS)
        status = vmnet_interface_set_event_callback(network, VMNET_INTERFACE_PACKETS_AVAILABLE, net_queue[0], ^(interface_event_t event, xpc_object_t more) {
            (void)event, (void)more;
            net_work((void *)0);
        });
    if (status != VMNET_SUCCESS) {
        fprintf(stderr, "erhai-virt: network: vmnet error %u\n", status);
        exit(1);
    }
}

// ------------------------------------------------------------------------------------------------------------------- running
// The answer to a read; a write has none.
static uint64_t mmio(uint64_t address, bool write, uint64_t value, unsigned width)
{
    if (address >= GUEST_VIRTIO && address < GUEST_VIRTIO + DEVICES * 0x1000) {
        const unsigned index = (unsigned)((address - GUEST_VIRTIO) >> 12);
        struct device *d = &devices[index];
        const uint32_t at = address & 0xfff;
        // An interrupt handler does not wait for work in progress, nor does a kick that only wakes a thread.
        const bool locked = at != VIRTIO_INTERRUPT_STATUS && at != VIRTIO_INTERRUPT_ACK && !(index == NET && at == VIRTIO_NOTIFY);
        if (locked)
            pthread_mutex_lock(&locks[index]);
        if (locked && index == NET)
            pthread_mutex_lock(&sending);
        if (write)
            virtio_write(d, at, (uint32_t)value);
        const uint64_t answer = write ? 0 : virtio_read(d, at, width);
        if (locked && index == NET)
            pthread_mutex_unlock(&sending);
        if (locked)
            pthread_mutex_unlock(&locks[index]);
        return answer;
    }
    if (address == GUEST_UART && write)
        print((const uint8_t *)&value, 1);
    return address == GUEST_UART + 5 * 4 ? 0x60 : 0;   // LSR: ready for the next character
}
static void *vcpu(void *index)
{
    uint64_t in[2] = {(uintptr_t)index, 0};
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
    for (;;) {
        uint64_t out[4];
        uint32_t n = 4;
        const kern_return_t rc = IOConnectCallScalarMethod(machine, kSm8750GunyahRun, in, 2, out, &n);
        if (rc) {
            fprintf(stderr, "erhai-virt: vCPU %llu: %s\n", in[0], mach_error_string(rc));
            failed = true;
            break;
        }
        if (out[0] == kSm8750GunyahEventExit)
            break;
        in[1] = out[3];
        if (out[0] != kSm8750GunyahEventNone)
            in[1] = mmio(out[1], out[0] == kSm8750GunyahEventWrite, out[3], (unsigned)out[2]);
    }
    ended = true;
    nudge();
    return NULL;
}
// Until the machine ends or is asked to.
static void serve(void)
{
    bool input = true;
    for (;;) {
        pthread_mutex_lock(&locks[CONSOLE]);
        const bool room = input && !typed_bytes;
        pthread_mutex_unlock(&locks[CONSOLE]);
        struct pollfd polled[2] = {{.fd = wake[0], .events = POLLIN}, {.fd = room ? STDIN_FILENO : -1, .events = POLLIN}};
        if (poll(polled, 2, -1) < 0) {
            if (errno != EINTR)
                fail("poll", 0);
            continue;
        }
        if (polled[0].revents) {
            char what[64];
            (void)!read(wake[0], what, sizeof what);
            if (ended)
                return;
        }
        if (polled[1].revents) {
            uint8_t got[sizeof typed];
            const ssize_t n = read(STDIN_FILENO, got, sizeof got);
            if (n > 0 && isatty(STDIN_FILENO) && memchr(got, ESCAPE, (size_t)n))
                return;
            if (n <= 0)
                input = false;
            pthread_mutex_lock(&locks[CONSOLE]);
            if (n > 0) {
                memcpy(typed, got, typed_bytes = (size_t)n);
                console_deliver(&devices[CONSOLE]);
            }
            pthread_mutex_unlock(&locks[CONSOLE]);
        }
    }
}

// --------------------------------------------------------------------------------------------------------------------- setup
static uint64_t load_kernel(const char *path)
{
    struct stat info;
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fstat(fd, &info))
        fail(path, 0);
    const size_t bytes = (size_t)info.st_size;
    uint8_t *image = malloc(bytes ? bytes : 1);
    if (!image || read(fd, image, bytes) != (ssize_t)bytes)
        fail(path, 0);
    close(fd);
    // The arm64 Image header: text_offset, image_size (with .bss) and the magic number. The resource manager enters at offset 0.
    if (bytes < 64 || memcmp(image + 56, "ARM\x64", 4) || load(image + 8, 8)) {
        fprintf(stderr, "erhai-virt: %s: not an arm64 Linux Image\n", path);
        exit(1);
    }
    const uint64_t resident = load(image + 16, 8), at = 0;
    const kern_return_t rc = IOConnectCallMethod(machine, kSm8750GunyahLoad, &at, 1, image, bytes, NULL, NULL, NULL, NULL);
    if (rc)
        fail(path, rc);
    free(image);
    return resident > bytes ? resident : bytes;
}
static void open_disk(const char *path, bool readonly)
{
    struct stat info;
    disk = open(path, (readonly ? O_RDONLY : O_RDWR | O_EXLOCK | O_NONBLOCK) | O_CLOEXEC);
    if (disk < 0 || fstat(disk, &info))
        fail(path, 0);
    if (!S_ISREG(info.st_mode) || info.st_size < SECTOR) {
        fprintf(stderr, "erhai-virt: %s: not a disk image\n", path);
        exit(1);
    }
    block_config.sectors = (uint64_t)info.st_size / SECTOR;
}
static void restore_terminal(void) { tcsetattr(STDIN_FILENO, TCSANOW, &terminal); }
static void raw_terminal(void)
{
    if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &terminal))
        return;
    struct termios plain = terminal;
    cfmakeraw(&plain);
    raw = true;
    tcsetattr(STDIN_FILENO, TCSANOW, &plain);
    atexit(restore_terminal);
    fprintf(stderr, "erhai-virt: Control-] stops the machine\r\n");
}
static void usage(void)
{
    fprintf(stderr, "usage: erhai-virt [-m MiB] [-c vCPUs] [-r] [-a kernel arguments] Image disk.img\n"
                    "  -m  memory, even, 128 to 8188 (2048)\n  -c  vCPUs, 1 to 8 (4)\n  -r  the disk is read only\n");
    exit(2);
}
// The driver has the last word on the memory: half of the tablet's, SHARED included, of which there is at most 16 GiB.
static uint64_t number(const char *text, uint64_t low, uint64_t high)
{
    char *end;
    const unsigned long long v = strtoull(text, &end, 10);
    if (*end || end == text || v < low || v > high)
        usage();
    return v;
}

API_AVAILABLE(macos(15.4))
int main(int argc, char **argv)
{
    uint64_t memory = 2048, cpus = 4;
    const char *extra = "";
    bool readonly = false;
    for (int c; (c = getopt(argc, argv, "m:c:a:r")) != -1;) {
        if (c == 'm') memory = number(optarg, 128, 8188);
        else if (c == 'c') cpus = number(optarg, 1, 8);
        else if (c == 'a') extra = optarg;
        else if (c == 'r') readonly = true;
        else usage();
    }
    if (argc - optind != 2 || memory % 2)
        usage();
    memory <<= 20;
    open_disk(argv[optind + 1], readonly);

    const io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(SM8750_GUNYAH_SERVICE));
    if (!service) {
        fprintf(stderr, "erhai-virt: no " SM8750_GUNYAH_SERVICE " service: the driver did not start\n");
        return 1;
    }
    kern_return_t rc = IOServiceOpen(service, mach_task_self(), 0, &machine);
    IOObjectRelease(service);
    if (rc)
        fail("open (root only)", rc);
    rc = IOConnectCallScalarMethod(machine, kSm8750GunyahCreate, (const uint64_t[]){memory, SHARED}, 2, NULL, NULL);
    if (rc)
        fail("guest memory", rc);
    mach_vm_address_t at = 0;
    mach_vm_size_t mapped = 0;
    rc = IOConnectMapMemory64(machine, kSm8750GunyahMemoryShared, mach_task_self(), &at, &mapped, kIOMapAnywhere);
    if (rc)
        fail("shared memory", rc);
    shared = (struct region){(uint8_t *)at, GUEST_RAM + memory, mapped};

    devices[BLOCK] = (struct device){.type = VIRTIO_BLOCK, .queues = 1, .config = (const uint8_t *)&block_config,
        .config_bytes = sizeof block_config, .notify = block_notify,
        .features = VIRTIO_BLK_F_SEG_MAX | VIRTIO_BLK_F_FLUSH | (readonly ? VIRTIO_BLK_F_RO : 0)};
    devices[CONSOLE] = (struct device){.type = VIRTIO_CONSOLE, .queues = 2, .notify = console_notify};
    devices[NET] = (struct device){.type = VIRTIO_NET, .queues = 2, .config = mac, .config_bytes = sizeof mac, .notify = net_notify,
        .features = VIRTIO_NET_F_MAC | VIRTIO_NET_F_CSUM | VIRTIO_NET_F_GUEST_CSUM | VIRTIO_NET_F_HOST_TSO4 | VIRTIO_NET_F_HOST_TSO6 |
                    VIRTIO_NET_F_GUEST_TSO4 | VIRTIO_NET_F_GUEST_TSO6 | VIRTIO_NET_F_MRG_RXBUF,
        .needed = VIRTIO_NET_F_GUEST_CSUM | VIRTIO_NET_F_GUEST_TSO4 | VIRTIO_NET_F_GUEST_TSO6 | VIRTIO_NET_F_MRG_RXBUF, .reset = net_reset};
    for (unsigned i = 0; i < DEVICES; ++i) {
        devices[i].shared = &shared;
        devices[i].interrupt = interrupt;
    }

    char command[1024];
    if (snprintf(command, sizeof command, "earlycon=uart8250,mmio32,%#llx console=hvc0 root=/dev/vda %s %s", GUEST_UART,
                 readonly ? "ro" : "rw", extra) >= (int)sizeof command)
        usage();
    const uint64_t tree_at = (load_kernel(argv[optind]) + 0x1fffff) & ~0x1fffffull;
    static uint8_t tree[16384];
    const uint32_t tree_bytes = guest_tree(tree, sizeof tree, memory, mapped, SM8750_GUNYAH_SHARED_LABEL, (unsigned)cpus, DEVICES, command);
    if (!tree_bytes)
        usage();
    rc = IOConnectCallMethod(machine, kSm8750GunyahLoad, &tree_at, 1, tree, tree_bytes, NULL, NULL, NULL, NULL);
    if (rc)
        fail("device tree", rc);

    if (pipe(wake) || fcntl(wake[0], F_SETFL, O_NONBLOCK) || fcntl(wake[1], F_SETFL, O_NONBLOCK))
        fail("pipe", 0);
    net_open();
    uint64_t started;
    uint32_t one = 1;
    rc = IOConnectCallScalarMethod(machine, kSm8750GunyahStart, (const uint64_t[]){tree_at, TREE_ROOM}, 2, &started, &one);
    if (rc)
        fail("start", rc);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    signal(SIGPIPE, SIG_IGN);
    raw_terminal();
    pthread_t threads[8];
    for (uintptr_t i = 0; i < started; ++i)
        if (pthread_create(&threads[i], NULL, vcpu, (void *)i))
            fail("thread", 0);
    serve();
    rc = IOConnectCallScalarMethod(machine, kSm8750GunyahStop, NULL, 0, NULL, NULL);
    for (uintptr_t i = 0; i < started; ++i)
        pthread_join(threads[i], NULL);
    if (rc)
        fail("stop", rc);
    return failed;
}
