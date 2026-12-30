// Linux UAPI boundary. A process owns exactly one VM and one vCPU.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>

static int vm, cpu;
static uint8_t *ram;
static size_t ram_size;
static struct kvm_run *run;
static struct termios saved;
static volatile sig_atomic_t stopping;

#define CHECK(call)                                                                          \
    do {                                                                                     \
        if ((call) < 0) {                                                                    \
            perror(#call);                                                                   \
            return -1;                                                                       \
        }                                                                                    \
    } while (0)

int bvm_create(uint64_t bytes) {
    int kvm = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (kvm < 0) {
        perror("open /dev/kvm");
        return -1;
    }
    if (ioctl(kvm, KVM_GET_API_VERSION, 0) != KVM_API_VERSION) {
        fprintf(stderr, "Unsupported KVM API\n");
        return -1;
    }
    CHECK(vm = ioctl(kvm, KVM_CREATE_VM, 0));
    CHECK(ioctl(vm, KVM_SET_TSS_ADDR, 0xfffbd000));
    CHECK(ioctl(vm, KVM_CREATE_IRQCHIP, 0));
    struct kvm_pit_config pit = {0};
    CHECK(ioctl(vm, KVM_CREATE_PIT2, &pit));

    ram_size = bytes;
    ram = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ram == MAP_FAILED) {
        perror("guest RAM");
        return -1;
    }
    struct kvm_userspace_memory_region slot = {.memory_size = bytes,
                                               .userspace_addr = (uintptr_t)ram};
    CHECK(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &slot));
    CHECK(cpu = ioctl(vm, KVM_CREATE_VCPU, 0));
    struct kvm_cpuid2 *id = calloc(1, sizeof(*id) + 256 * sizeof(*id->entries));
    if (!id)
        return -1;
    id->nent = 256;
    CHECK(ioctl(kvm, KVM_GET_SUPPORTED_CPUID, id));
    // Avoid advertising Intel SSBD without its SPEC_CTRL prerequisite.
    for (unsigned i = 0; i < id->nent; ++i) {
        struct kvm_cpuid_entry2 *leaf = &id->entries[i];
        if (leaf->function == 7 && !leaf->index && !(leaf->edx & (1u << 26)))
            leaf->edx &= ~(1u << 31);
    }
    CHECK(ioctl(cpu, KVM_SET_CPUID2, id));
    free(id);
    int size = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0);
    CHECK(size);
    run = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, cpu, 0);
    if (run == MAP_FAILED) {
        perror("kvm_run");
        return -1;
    }
    close(kvm);
    return 0;
}

int bvm_write(uint64_t addr, const uint8_t *data, size_t len) {
    if (addr > ram_size || len > ram_size - addr)
        return -1;
    memcpy(ram + addr, data, len);
    return 0;
}

static bool raw_mode;
void bvm_finish(void) {
    struct itimerval off = {0};
    setitimer(ITIMER_REAL, &off, NULL);
    if (raw_mode)
        tcsetattr(0, TCSANOW, &saved);
    raw_mode = false;
}
static void interrupt(int sig) {
    if (sig != SIGALRM)
        stopping = 1;
}

int bvm_start(uint64_t entry, uint64_t params, bool interactive) {
    // Linux x86 32-bit protected-mode handoff, flat segments and paging off.
    const uint64_t gdt[] = {0, 0, 0x00cf9b000000ffff, 0x00cf93000000ffff};
    memcpy(ram + 0x500, gdt, sizeof(gdt));
    struct kvm_sregs s;
    CHECK(ioctl(cpu, KVM_GET_SREGS, &s));
    s.gdt.base = 0x500;
    s.gdt.limit = sizeof(gdt) - 1;
    s.cr0 |= 1;
    s.cs = (struct kvm_segment){.limit = UINT32_MAX,
                                .selector = 16,
                                .type = 11,
                                .present = 1,
                                .db = 1,
                                .s = 1,
                                .g = 1};
    s.ds = s.cs;
    s.ds.selector = 24;
    s.ds.type = 3;
    s.es = s.fs = s.gs = s.ss = s.ds;
    CHECK(ioctl(cpu, KVM_SET_SREGS, &s));
    struct kvm_regs regs = {.rip = entry, .rsi = params, .rflags = 2};
    CHECK(ioctl(cpu, KVM_SET_REGS, &regs));
    if (interactive) {
        struct sigaction action = {.sa_handler = interrupt};
        CHECK(sigaction(SIGALRM, &action, NULL));
        CHECK(sigaction(SIGTERM, &action, NULL));
        CHECK(sigaction(SIGINT, &action, NULL));
        CHECK(sigaction(SIGHUP, &action, NULL));
        if (isatty(0)) {
            CHECK(tcgetattr(0, &saved));
            struct termios raw = saved;
            cfmakeraw(&raw);
            atexit(bvm_finish);
            raw_mode = true;
            CHECK(tcsetattr(0, TCSANOW, &raw));
        }
        // Wake a halted guest periodically so the UART can raise IRQ4.
        struct itimerval timer = {{0, 10000}, {0, 10000}};
        CHECK(setitimer(ITIMER_REAL, &timer, NULL));
    }
    return 0;
}

int bvm_input(void) {
    struct pollfd fd = {.fd = 0, .events = POLLIN};
    uint8_t ch;
    if (poll(&fd, 1, 0) > 0 && read(0, &ch, 1) == 1)
        return ch;
    return -1;
}
void bvm_output(uint8_t value) {
    while (write(1, &value, 1) < 0 && errno == EINTR) {
    }
}
int bvm_irq(bool level) {
    struct kvm_irq_level line = {.irq = 4, .level = level};
    CHECK(ioctl(vm, KVM_IRQ_LINE, &line));
    return 0;
}
static uint8_t *io_data(void) { return (uint8_t *)run + run->io.data_offset; }
void bvm_reply(uint8_t value) { *io_data() = value; }

// Return one scalar port access. Complete reads before re-entering KVM.
int bvm_step(uint32_t *port, uint8_t *value) {
    for (;;) {
        if (stopping)
            return -1;
        if (ioctl(cpu, KVM_RUN, 0) < 0) {
            if (errno == EINTR)
                return 0;
            perror("KVM_RUN");
            return -1;
        }
        switch (run->exit_reason) {
        case KVM_EXIT_IO:
            if (run->io.size != 1 || run->io.count != 1) {
                if (run->io.direction == KVM_EXIT_IO_IN)
                    memset(io_data(), 255, run->io.size * (size_t)run->io.count);
                continue;
            }
            *port = run->io.port;
            *value = run->io.direction == KVM_EXIT_IO_OUT ? *io_data() : 0;
            return run->io.direction == KVM_EXIT_IO_IN ? 1 : 2;
        case KVM_EXIT_MMIO:
            if (!run->mmio.is_write)
                memset(run->mmio.data, 255, run->mmio.len);
            continue;
        default: {
            struct kvm_regs regs = {0};
            ioctl(cpu, KVM_GET_REGS, &regs);
            fprintf(stderr, "Unexpected KVM exit %u at RIP=%#llx\n", run->exit_reason,
                    regs.rip);
            return -1;
        }
        }
    }
}
