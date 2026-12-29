// Executes the assembly written by x64-coro-gen.c. Both a generator yield and
// an async await suspend through a real stack switch and resume; each function
// asserts that the frame-slot local it held across the switch is intact.
#define _XOPEN_SOURCE 700

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <ucontext.h>

void coro_step(void);
void await_step(void);
long coro_result;
long resume_seen;
long await_result;
long await_seen;
long coro_frame_ptr;
long frame_seen_resume;
long frame_after_pop;

typedef struct Frame {
    const char *name;
    const char *file;
    int line;
    int col;
    struct Frame *prev;
} Frame;
Frame *tandem_frame_top;
const char *tandem_here_file;
int tandem_here_line;
int tandem_here_col;
static Frame outer_frame;
static Frame *coro_frames;

void tandem_frame_pop_mismatch(Frame *f) {
    (void)f;
    assert(!"tandem_frame_pop_mismatch");
}

extern long tandem_yield(long value);
long tandem_await(long promise, int line, int col);

static ucontext_t main_ctx, coro_ctx;
static long yielded = -1;
static long awaited = -1;
static int await_line = -1, await_col = -1;

static char coro_stack[1 << 16];

long tandem_yield(long value) {
    yielded = value;
    // What the runtime does at a switch: the yielding coroutine keeps its own
    // frame head and the caller's chain is restored until the resume.
    coro_frames = tandem_frame_top;
    tandem_frame_top = &outer_frame;
    swapcontext(&coro_ctx, &main_ctx);
    tandem_frame_top = coro_frames;
    return 7; // the value the caller sends back on resume
}

long tandem_await(long promise, int line, int col) {
    awaited = promise;
    await_line = line;
    await_col = col;
    swapcontext(&coro_ctx, &main_ctx);
    return 5;
}

static void start(ucontext_t *ctx, void (*fn)(void)) {
    getcontext(ctx);
    ctx->uc_stack.ss_sp = coro_stack;
    ctx->uc_stack.ss_size = sizeof coro_stack;
    ctx->uc_link = &main_ctx;
    makecontext(ctx, fn, 0);
}

int main(void) {
    tandem_here_file = "test.tdm";
    tandem_here_line = 3;
    tandem_here_col = 5;
    outer_frame.name = "outer";
    outer_frame.file = "test.tdm";
    outer_frame.line = 0;
    outer_frame.col = 0;
    outer_frame.prev = NULL;
    tandem_frame_top = &outer_frame;

    start(&coro_ctx, coro_step);
    swapcontext(&main_ctx, &coro_ctx); // run to yield
    assert(yielded == 41);
    // The suspended coroutine's frame is its own, not on the caller's chain.
    assert(tandem_frame_top == &outer_frame);
    assert(coro_frame_ptr != (long)&outer_frame);
    assert(strcmp(outer_frame.name, "outer") == 0);
    swapcontext(&main_ctx, &coro_ctx); // resume and finish
    assert(coro_result == 42);
    assert(resume_seen == 7);
    assert(frame_seen_resume == coro_frame_ptr);
    assert(frame_after_pop == (long)&outer_frame);
    assert(tandem_frame_top == &outer_frame);
    {
        Frame *f = (Frame *)coro_frame_ptr;
        assert(strcmp(f->name, "coro_step") == 0);
        assert(strcmp(f->file, "test.tdm") == 0);
        assert(f->line == 3 && f->col == 5);
        assert(f->prev == &outer_frame);
    }

    start(&coro_ctx, await_step);
    swapcontext(&main_ctx, &coro_ctx); // run to await
    assert(awaited == 77 && await_line == 12 && await_col == 34);
    swapcontext(&main_ctx, &coro_ctx); // resume and finish
    assert(await_result == 79);
    assert(await_seen == 5);

    puts("x64-coro frames survive a suspension ok");
    return 0;
}
