// Tandem runtime: report a stack overflow instead of dying silently.
//
// A program that recurses without bound runs off the stack it is on: the main
// thread's, or one of the stacks a coroutine is given. The kernel turns that
// into a SIGSEGV the program never explains. This file installs a handler on
// an alternate signal stack -- by then there is no stack left to run one on --
// that names the statement the program was executing. Any other fault goes to
// whoever was installed before and is re-raised, so a wild pointer is never
// reported as a stack overflow.
//
// The handler can interrupt anything, including malloc and stdio with their
// locks held, so it uses none of them: it formats one fixed buffer by hand,
// writes it with write(2) and leaves with _exit. tandem_where() would be the
// obvious helper and is exactly what not to call, because it prints with
// fprintf. The main thread's stack bounds are measured once at install time
// for the same reason: pthread_getattr_np may allocate.

#define _GNU_SOURCE
#include "tandem.h"

#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

// The handler's own stack. SIGSTKSZ is not a compile-time constant on glibc
// any more, and the handler needs far less than this.
static char guard_stack[64 * 1024];

static struct sigaction guard_prev_segv;
static struct sigaction guard_prev_bus;
static volatile sig_atomic_t guard_busy;

// Captured at install time; zero when the main thread's bounds are unknown.
static uintptr_t guard_main_lo;
static uintptr_t guard_main_hi;

// A fault is a stack overflow when the address it touched sits just below the
// low end of the current stack and the stack pointer was on that stack: the
// frame that overflowed touched memory the stack had just grown into. The
// margin covers a frame larger than its distance past the base. A wild pointer
// is nowhere near the stack, and a stack pointer outside it means the fault
// was not this stack growing.
#define GUARD_MARGIN ((uintptr_t)64 * 1024)

static bool stack_bounds(uintptr_t *lo, uintptr_t *hi) {
    if (tandem_current_coro) {
        *lo = (uintptr_t)tandem_current_coro->stack;
        *hi = *lo + tandem_current_coro->stack_size;
        return true;
    }
    if (guard_main_lo && guard_main_hi) {
        *lo = guard_main_lo;
        *hi = guard_main_hi;
        return true;
    }
    return false;
}

static bool is_overflow(uintptr_t addr, uintptr_t sp) {
    uintptr_t lo = 0, hi = 0;
    if (!stack_bounds(&lo, &hi)) return false;
    return addr < lo && addr >= lo - GUARD_MARGIN && sp < hi &&
           sp >= lo - GUARD_MARGIN;
}

static size_t put_uint(char *buf, size_t at, unsigned long v) {
    char digits[24];
    size_t n = 0;
    do {
        digits[n++] = (char)('0' + (v % 10));
        v /= 10;
    } while (v);
    while (n) buf[at++] = digits[--n];
    return at;
}

static void report_overflow(void) {
    char buf[512];
    size_t n = 0;
    const char *file = tandem_here_file ? tandem_here_file : "tandem";
    for (const char *p = file; *p && n < sizeof buf - 32; p++) buf[n++] = *p;
    if (tandem_here_line > 0) {
        buf[n++] = ':';
        n = put_uint(buf, n, (unsigned long)tandem_here_line);
        buf[n++] = ':';
        n = put_uint(buf, n, (unsigned long)tandem_here_col);
    }
    buf[n++] = ':';
    buf[n++] = ' ';
    static const char text[] = "Stack overflow\n";
    memcpy(buf + n, text, sizeof text - 1);
    n += sizeof text - 1;
    ssize_t written = write(STDERR_FILENO, buf, n);
    (void)written;
    _exit(1);
}

static void guard_chain(int sig, siginfo_t *info, void *context) {
    struct sigaction *prev = sig == SIGSEGV ? &guard_prev_segv : &guard_prev_bus;
    if ((prev->sa_flags & SA_SIGINFO) && prev->sa_sigaction) {
        prev->sa_sigaction(sig, info, context);
        return;
    }
    if (!(prev->sa_flags & SA_SIGINFO) && prev->sa_handler &&
        prev->sa_handler != SIG_IGN && prev->sa_handler != SIG_DFL) {
        prev->sa_handler(sig);
        return;
    }
    // Nobody useful is there: restore what this handler replaced and let the
    // signal fire again, so the process still dies from the signal it got.
    sigaction(sig, prev, NULL);
    raise(sig);
}

static void guard_fault(int sig, siginfo_t *info, void *context) {
    if (!guard_busy) {
        guard_busy = 1;
        uintptr_t sp = 0;
#if defined(__APPLE__) && defined(__aarch64__)
        sp = (uintptr_t)((ucontext_t *)context)->uc_mcontext->__ss.__sp;
#elif defined(__x86_64__)
        sp = (uintptr_t)((ucontext_t *)context)->uc_mcontext.gregs[REG_RSP];
#elif defined(__aarch64__)
        sp = (uintptr_t)((ucontext_t *)context)->uc_mcontext.sp;
#endif
        if (is_overflow((uintptr_t)info->si_addr, sp)) report_overflow();
    }
    guard_chain(sig, info, context);
}

// Called once from the program's entry point. A host that embeds the runtime
// under its own main decides for itself whether to install this.
void tandem_install_stack_guard(void) {
    stack_t ss;
    memset(&ss, 0, sizeof ss);
    ss.ss_sp = guard_stack;
    ss.ss_size = sizeof guard_stack;
    if (sigaltstack(&ss, NULL) != 0) return;

#ifdef __APPLE__
    {
        void *top = pthread_get_stackaddr_np(pthread_self());
        size_t size = pthread_get_stacksize_np(pthread_self());
        if (top && size) {
            guard_main_lo = (uintptr_t)top - size;
            guard_main_hi = (uintptr_t)top;
        }
    }
#else
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) == 0) {
        void *base = NULL;
        size_t size = 0;
        if (pthread_attr_getstack(&attr, &base, &size) == 0 && base && size) {
            guard_main_lo = (uintptr_t)base;
            guard_main_hi = guard_main_lo + size;
        }
        pthread_attr_destroy(&attr);
    }
#endif

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = guard_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &guard_prev_segv);
    sigaction(SIGBUS, &sa, &guard_prev_bus);
}
