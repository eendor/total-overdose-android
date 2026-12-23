// Native side of harness/difftest.py. Guest memory is a file shared with the
// Python side; requests on stdin name a function and an initial CPU state.
#define _GNU_SOURCE
#include "recomp_runtime.h"
#include <fcntl.h>
#include <signal.h>
#include <setjmp.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

typedef struct {
    uint32_t ea, status;         // status: 0 returned, else the signal number
    uint32_t gpr[8];
    uint8_t  xmm[8][16];
    double   st[8];
    uint32_t top, fault;
} Request;

static sigjmp_buf escape;
static volatile uint32_t fault_address;

static void on_signal(int number, siginfo_t *info, void *context) {
    (void)context;
    uint8_t *at = info->si_addr;
    fault_address = at >= recomp_mem_base && at < recomp_mem_base + (1ull << 32)
        ? (uint32_t)(at - recomp_mem_base) : 0xffffffffu;
    siglongjmp(escape, number);
}

int main(int argc, char **argv) {
    int fd = argc == 2 ? open(argv[1], O_RDWR) : -1;
    if (fd < 0) return 1;
    recomp_mem_base = mmap(NULL, 1ull << 32, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, fd, 0);
    if (recomp_mem_base == MAP_FAILED) return 1;
    mprotect(recomp_mem_base, 0x10000, PROT_NONE);
    static uint8_t stack[256 * 1024];
    stack_t alternate = { .ss_sp = stack, .ss_size = sizeof(stack) };
    sigaltstack(&alternate, NULL);
    struct sigaction action = { .sa_sigaction = on_signal, .sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER };
    const int signals[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGALRM };
    for (unsigned i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) sigaction(signals[i], &action, NULL);
    int out = dup(1);
    dup2(2, 1);

    Request r;
    while (read(0, &r, sizeof(r)) == (ssize_t)sizeof(r)) {
        static Cpu cpu;
        memset(&cpu, 0, sizeof(cpu));
        recomp_x87_init(&cpu);
        cpu.fpu_control = 0x27f;
        cpu.mxcsr = 0x1f80;
        memcpy(cpu.gpr, r.gpr, sizeof(r.gpr));
        memcpy(cpu.xmm, r.xmm, sizeof(r.xmm));
        fault_address = 0;
        struct itimerval limit = { .it_value = { .tv_sec = 1 } }, off = {0};
        int number = sigsetjmp(escape, 1);
        if (!number) {
            setitimer(ITIMER_REAL, &limit, NULL);
            RecompFn fn = recomp_find_function(r.ea);
            if (fn) fn(&cpu); else number = 100;
        }
        setitimer(ITIMER_REAL, &off, NULL);
        r.status = (uint32_t)number;
        r.fault = fault_address;
        memcpy(r.gpr, cpu.gpr, sizeof(r.gpr));
        memcpy(r.xmm, cpu.xmm, sizeof(r.xmm));
        for (unsigned i = 0; i < 8; ++i) r.st[i] = cpu.st[(cpu.st_top + i) & 7];
        r.top = cpu.st_top;
        if (write(out, &r, sizeof(r)) != (ssize_t)sizeof(r)) return 1;
    }
    return 0;
}
