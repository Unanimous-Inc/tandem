// Tandem runtime: report a stack overflow instead of dying silently.
//
// A program that recurses without bound runs off the stack it is on: the main
// thread's, one of the stacks a coroutine is given, or a worker thread's. The
// kernel turns that into a SIGSEGV the program never explains. This file
// installs a handler on an alternate signal stack -- by then there is no stack
// left to run one on -- that names the statement the program was executing.
// Any other fault goes to whoever was installed before and is re-raised, so a
// wild pointer is never reported as a stack overflow.
//
// Both of those are per thread. sigaltstack() applies to the calling thread
// only, so the handler's stack and the stack bounds it compares against live
// in thread-local state, and every thread that can take a fault installs its
// own: the entry point does it, and so does each worker-pool thread before it
// runs a job. The sigactions are process-wide and set up once.
//
// The handler can interrupt anything, including malloc and stdio with their
// locks held, so it uses none of them: it formats one fixed buffer by hand,
// writes it with write(2) and leaves with _exit. tandem_where() would be the
// obvious helper and is exactly what not to call, because it prints with
// fprintf. A thread's stack bounds are measured when that thread installs the
// guard, before any fault can arrive, for the same reason: pthread_getattr_np
// may allocate.

#define _GNU_SOURCE
#include "tandem.h"

#if defined(__wasm__)
// wasm has no signals and no alternate stack: there is nothing to guard and
// a stack overflow traps the module instead of running a handler.
void tandem_install_stack_guard(void) {}
void tandem_guard_set_user_handler(void (*fn)(int)) { (void)fn; }
#else

#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// The handler's own stack. SIGSTKSZ is not a compile-time constant on glibc
// any more, and the handler needs far less than this.
#define GUARD_ALTSTACK_SIZE (64 * 1024)

static struct sigaction guard_prev_segv;
static struct sigaction guard_prev_bus;
// A Tandem handler installed with os.onSignal, called for a signal a process
// sent (kill, raise) rather than a fault. See tandem_guard_set_user_handler.
static void (*guard_user_handler)(int);
static pthread_once_t guard_once = PTHREAD_ONCE_INIT;
static pthread_key_t guard_thread_key;
static bool guard_key_ready;
// The first installing thread is the program's entry point (see the header
// comment), and only that thread runs coroutines and Tandem statements.
static pthread_t guard_entry_thread;

typedef struct {
    char *alt;        // this thread's alternate signal stack, NULL until set
    uintptr_t lo, hi; // this thread's stack bounds, zero when unknown
    bool entry;       // this is the entry thread: coroutines and spans apply
    bool busy;        // this thread is inside the handler already
} GuardThread;

static __thread GuardThread guard_thread;

// A fault is a stack overflow when the address it touched sits just below the
// low end of the current stack and the stack pointer was on that stack: the
// frame that overflowed touched memory the stack had just grown into. The
// margin covers a frame larger than its distance past the base. A wild pointer
// is nowhere near the stack, and a stack pointer outside it means the fault
// was not this stack growing.
#define GUARD_MARGIN ((uintptr_t)64 * 1024)

static bool stack_bounds(uintptr_t *lo, uintptr_t *hi) {
    // A coroutine runs on the entry thread only, so its stack is that thread's
    // current one; on any other thread the bounds below are the thread's own.
    if (guard_thread.entry && tandem_current_coro) {
        *lo = (uintptr_t)tandem_current_coro->stack;
        *hi = *lo + tandem_current_coro->stack_size;
        return true;
    }
    if (guard_thread.lo && guard_thread.hi) {
        *lo = guard_thread.lo;
        *hi = guard_thread.hi;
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
    // The statement span is the entry thread's last one. A worker thread is
    // not running Tandem code, so naming that span there would point at an
    // unrelated line: report the overflow without a location instead.
    if (guard_thread.entry) {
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
    }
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

// The runtime keeps the only SIGSEGV action installed for the program's whole
// life, because it is the one that knows whether a fault is a stack overflow.
// os.onSignal therefore hands its Tandem handler here instead of replacing the
// action: the guard classifies first and forwards a delivered signal (a
// process sent it, so there is nothing to recover from) to the handler.
void tandem_guard_set_user_handler(void (*fn)(int)) { guard_user_handler = fn; }

static void guard_fault(int sig, siginfo_t *info, void *context) {
    // A fault inside the chain is the previous handler's to sort out; this
    // frame does not own the flag and must not clear it on the way out.
    if (guard_thread.busy) {
        guard_chain(sig, info, context);
        return;
    }
    guard_thread.busy = true;
    uintptr_t sp = 0;
#if defined(__APPLE__) && defined(__aarch64__)
    sp = (uintptr_t)((ucontext_t *)context)->uc_mcontext->__ss.__sp;
#elif defined(__APPLE__)
    sp = (uintptr_t)((ucontext_t *)context)->uc_mcontext->__ss.__rsp;
#elif defined(__x86_64__)
    sp = (uintptr_t)((ucontext_t *)context)->uc_mcontext.gregs[REG_RSP];
#elif defined(__aarch64__)
    sp = (uintptr_t)((ucontext_t *)context)->uc_mcontext.sp;
#endif
    if (is_overflow((uintptr_t)info->si_addr, sp)) report_overflow();
    // si_code <= 0 means a process sent this signal rather than the kernel
    // raising it on a memory fault: the program's own handler gets it and the
    // program carries on, the way it does for SIGUSR1. A fault the guard
    // cannot explain is not recoverable and still ends the process.
    if (guard_user_handler && info && info->si_code <= 0) {
        guard_thread.busy = false;
        guard_user_handler(sig);
        return;
    }
    guard_chain(sig, info, context);
    // The previous handler returned, so the program carries on and the next
    // fault is this handler's to classify again. Only a fault that ends the
    // process (report_overflow, or a re-raise no handler catches) skips this.
    guard_thread.busy = false;
}

// Pool workers retire when they go idle, so a thread that exits gives its
// alternate stack back; 64 KB per retired worker is a leak that only grows.
static void guard_thread_exit(void *unused) {
    (void)unused;
    if (!guard_thread.alt) return;
    stack_t ss;
    memset(&ss, 0, sizeof ss);
    ss.ss_flags = SS_DISABLE;
    sigaltstack(&ss, NULL);
    free(guard_thread.alt);
    guard_thread.alt = NULL;
}

static void guard_thread_install(void) {
    if (guard_thread.alt) return;
    char *alt = (char *)malloc(GUARD_ALTSTACK_SIZE);
    if (!alt) return;
    stack_t ss;
    memset(&ss, 0, sizeof ss);
    ss.ss_sp = alt;
    ss.ss_size = GUARD_ALTSTACK_SIZE;
    if (sigaltstack(&ss, NULL) != 0) {
        free(alt);
        return;
    }
    guard_thread.alt = alt;
    guard_thread.entry = pthread_equal(pthread_self(), guard_entry_thread);
    if (guard_key_ready) pthread_setspecific(guard_thread_key, alt);

#ifdef __APPLE__
    {
        void *top = pthread_get_stackaddr_np(pthread_self());
        size_t size = pthread_get_stacksize_np(pthread_self());
        if (top && size) {
            guard_thread.lo = (uintptr_t)top - size;
            guard_thread.hi = (uintptr_t)top;
        }
    }
#else
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) == 0) {
        void *base = NULL;
        size_t size = 0;
        if (pthread_attr_getstack(&attr, &base, &size) == 0 && base && size) {
            guard_thread.lo = (uintptr_t)base;
            guard_thread.hi = guard_thread.lo + size;
        }
        pthread_attr_destroy(&attr);
    }
#endif
}

// The sigactions are process-wide, so the first thread installs them for every
// thread, including threads that start later.
static void guard_handlers_install(void) {
    guard_entry_thread = pthread_self();
    if (pthread_key_create(&guard_thread_key, guard_thread_exit) == 0)
        guard_key_ready = true;

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = guard_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &guard_prev_segv);
    sigaction(SIGBUS, &sa, &guard_prev_bus);
}

// Called from the program's entry point, and from every other thread that can
// fault (the worker pool's threads call it as they start). The first call sets
// the process's handlers up; every call gives the calling thread its own
// alternate stack and stack bounds. A host that embeds the runtime under its
// own main decides for itself whether to install this.
void tandem_install_stack_guard(void) {
    pthread_once(&guard_once, guard_handlers_install);
    guard_thread_install();
}
#endif
