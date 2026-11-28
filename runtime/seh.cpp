// x86 registration-chain dispatch and host checkpoints for Delphi frames.
#include "seh.h"

#include <pthread.h>
void sched_attach(); // leaves a parallel stretch (kernel32.cpp)
#include "imports.h"
#include "memory.h"
#include "mods_seam.h"
#include "profile.h"
#include "../platform/os.h"
// kernel32.cpp: a guest exception unwinding past an atomic stretch ends it.
void sched_atomic_unwind_to_esp(uint32_t esp);
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace {
constexpr uint32_t END_CHAIN = 0xffffffffu;
constexpr uint32_t RECORD_BYTES = 0x50;
constexpr uint32_t CONTEXT_BYTES = 0x2cc;
constexpr uint32_t MAX_LINKS = 4096;

struct SehFrame {
    X86 *cpu;
    uint32_t registration;
    uint32_t establishing_eip;
    uint64_t generation;
    bool orphan;
    jmp_buf env;
    uint32_t profile_depth;
    size_t dispatch_depth;
    uint32_t callback_depth;
    uint32_t landing_depth;
    bool active_landing;
    bool retired;
    bool finished;
};

// Heap records outlive guest callbacks, including those abandoned by longjmp.
// A checkpoint remembers the dispatch depth before the exception. Its landing
// releases abandoned records only AFTER the block has finished using them.
struct SehDispatch {
    X86 *cpu;
    uint32_t storage;
    uint32_t record;
    uint32_t context;
    uint32_t callback_depth;
};

void release_dispatch(SehDispatch *d) {
    if (g_mem)
        heap_free(d->storage);
    delete d;
}

struct SehState {
    uint64_t generation = 0;
    std::vector<SehFrame *> frames;
    std::vector<SehDispatch *> dispatches;
    uint32_t g_seh_pending_target = 0;
    X86 *pending_cpu = nullptr;
    // A catch block may itself catch a new exception, calling RtlUnwind again
    // before the outer catch's continuation jump. The outer target waits here
    // and is armed again once the inner landing has run.
    std::vector<std::pair<uint32_t, X86 *>> outer_pending;
    SehFrame *landing = nullptr;
    struct Diagnostic {
        bool failed = false;
        uint32_t eip = 0, esp = 0, head = 0;
        char phase[32] = {}, detail[512] = {};
    };
    std::map<X86 *, Diagnostic> diagnostics;
    uintptr_t owner = os_thread_word();
    const uint32_t *callback_depth = recomp_callback_depth_ptr();
    // Retired frames for reuse: every SEH-framed call enters and leaves one,
    // and a heap allocation each time was a visible share of a frame.
    std::vector<SehFrame *> spare;
    SehFrame *frame_new() {
        if (spare.empty())
            return new SehFrame{};
        SehFrame *f = spare.back();
        spare.pop_back();
        *f = SehFrame{};
        return f;
    }
    void frame_free(SehFrame *f) {
        if (spare.size() < 256)
            spare.push_back(f);
        else
            delete f;
    }
    ~SehState() {
        for (SehFrame *f : spare)
            delete f;
        for (SehFrame *f : frames)
            delete f;
        for (SehDispatch *d : dispatches)
            release_dispatch(d);
    }
};
// A pointer, not the object: a thread_local with members to construct is
// reached through an init-guard call on every access, on top of macOS's own
// lookup, and the frame hooks below run on every SEH-framed call. A thread's
// state lives until the process ends.
thread_local SehState *state_ptr = nullptr;
SehState &seh_state() {
    SehState *s = state_ptr;
    if (__builtin_expect(!s, 0))
        s = state_ptr = new SehState;
    return *s;
}
// The calling thread's state through the context's cached pointer, checked
// against a word that names the thread: a thread-local is a call.
SehState &seh_state(X86 *c) {
    SehState *s = static_cast<SehState *>(c->host_seh);
    if (__builtin_expect(s && s->owner == os_thread_word(), 1))
        return *s;
    SehState &st = seh_state();
    c->host_seh = &st;
    return st;
}
// How many threads have a pending catch target. Read without the thread_local
// on every computed jump.
uint32_t g_seh_pending_threads = 0;
void set_pending(uint32_t target, X86 *cpu) {
    if (!seh_state().g_seh_pending_target != !target)
        __atomic_fetch_add(&g_seh_pending_threads, target ? 1u : uint32_t(-1), __ATOMIC_RELAXED);
    seh_state().g_seh_pending_target = target;
    seh_state().pending_cpu = cpu;
}
#ifdef POPM_TESTING
thread_local RecompSehUnhandledHook unhandled_hook = nullptr;
#endif

// Each traced unwind, intercept or landing also opens a short window in
// which checkpoint enter/leave/adopt/orphan events are printed, so the frames
// around an exception are visible without logging a whole run.
int seh_event_window = 0;
#define SEH_EVENT(...)                                                                             \
    do {                                                                                           \
        if (seh_event_window > 0) {                                                                \
            --seh_event_window;                                                                    \
            fprintf(stderr, "SEH event " __VA_ARGS__);                                             \
            fputc('\n', stderr);                                                                   \
        }                                                                                          \
    } while (0)

// Verbose traces retain guest addresses only; they distinguish an omitted
// establishment from a checkpoint retired while its registration remains live.
void trace_frames(X86 *c, const char *phase) {
    if (recomp_env("TRACE_SEH")) {
        seh_event_window = 400;
        fprintf(stderr, "SEH trace %s: pending=%08x EIP=%08x ESP=%08x depth=%u live=%zu\n", phase,
                seh_state().g_seh_pending_target, c->eip, c->r[R_ESP], recomp_callback_depth(),
                seh_state().frames.size());
        for (const SehFrame *f : seh_state().frames)
            fprintf(stderr,
                    "SEH frame: reg=%08x entry=%08x samecpu=%d orphan=%d retired=%d callback=%u\n",
                    f->registration, f->establishing_eip, f->cpu == c, f->orphan, f->retired,
                    f->callback_depth);
    }
    LOGV("SEH %s: pending=%08x EIP=%08x ESP=%08x live=%zu", phase, seh_state().g_seh_pending_target,
         c->eip, c->r[R_ESP], seh_state().frames.size());
    if (log_level() < 2)
        return;
    for (const SehFrame *f : seh_state().frames)
        if (f->cpu == c)
            LOGV("SEH live: registration=%08x established=%08x", f->registration,
                 f->establishing_eip);
}

// abort() drops what stdio still holds, and a stderr redirected to a file is
// buffered on glibc: the one line that says why would be lost with it.
[[noreturn]] void fatal_abort() {
    fflush(stdout);
    fflush(stderr);
    abort();
}

[[noreturn]] void invalid_chain(X86 *c, uint32_t reg, uint32_t target, const char *why) {
    LOGW("SEH: %s (registration=%08x target=%08x FS=%08x ESP=%08x)", why, reg, target, c->fs_base,
         c->r[R_ESP]);
    // An MSVC C++ frame's handler is a per-function stub that loads its
    // FuncInfo, and its frame pointer sits at reg+12, so these name the
    // establishing function and its caller without a translated checkpoint.
    if (reg && !(reg & 3) && gm_valid(reg, 24))
        LOGW("SEH: registration %08x: next=%08x handler=%08x state=%08x saved-ebp=%08x "
             "return=%08x",
             reg, rd32(reg), rd32(reg + 4), rd32(reg + 8), rd32(reg + 12), rd32(reg + 16));
    fatal_abort();
}

// Bounds come from this guest thread's TEB, so heap-backed worker stacks are
// checked as strictly as the main stack. Validate before any registration read.
uint32_t chain_head(X86 *c) {
    if (!c->fs_base || !gm_valid(c->fs_base, 12))
        invalid_chain(c, 0, 0, "invalid TEB");
    return rd32(c->fs_base);
}

void validate_registration(X86 *c, uint32_t reg, uint32_t target) {
    chain_head(c);
    uint32_t lo = rd32(c->fs_base + 8), hi = rd32(c->fs_base + 4);
    if (lo >= hi || !gm_valid(lo, hi - lo) || hi - lo < 8 || reg < lo || reg > hi - 8 || (reg & 3))
        invalid_chain(c, reg, target, "registration outside guest stack");
}

// Trivial automatic storage only: a handler can leave this walk by longjmp.
struct ChainWalk {
    uint32_t visited[MAX_LINKS];
    uint32_t count = 0;
    void visit(X86 *c, uint32_t reg, uint32_t target) {
        validate_registration(c, reg, target);
        if (count == MAX_LINKS)
            invalid_chain(c, reg, target, "chain exceeds 4096 links");
        for (uint32_t i = 0; i < count; ++i)
            if (visited[i] == reg)
                invalid_chain(c, reg, target, "cyclic chain");
        visited[count++] = reg;
    }
};

// Windows' x86 integer/control CONTEXT fields, always guest arena offsets.
void fill_context(X86 *c, uint32_t context) {
    wr32(context, 0x10003);     // CONTEXT_i386 | CONTROL | INTEGER
    wr32(context + 0x90, 0x3b); // FS (TEB)
    wr32(context + 0x94, 0x23); // ES
    wr32(context + 0x98, 0x23); // DS
    const int regs[] = {R_EDI, R_ESI, R_EBX, R_EDX, R_ECX, R_EAX, R_EBP};
    for (uint32_t i = 0; i < 7; ++i)
        wr32(context + 0x9c + i * 4, c->r[regs[i]]);
    wr32(context + 0xb8, rd32(c->r[R_ESP]));
    wr32(context + 0xbc, 0x1b); // CS
    wr32(context + 0xc0, x86_get_eflags(c));
    wr32(context + 0xc4, c->r[R_ESP]);
    wr32(context + 0xc8, 0x23); // SS
}

SehDispatch *new_dispatch(X86 *c, uint32_t supplied_record = 0) {
    if (supplied_record && !gm_valid(supplied_record, RECORD_BYTES))
        invalid_chain(c, 0, supplied_record, "invalid exception record");
    uint32_t storage = heap_alloc(RECORD_BYTES + CONTEXT_BYTES, true);
    if (!storage)
        invalid_chain(c, 0, 0, "cannot allocate exception records");
    SehDispatch *d = new SehDispatch{c, storage, supplied_record ? supplied_record : storage,
                                     storage + RECORD_BYTES, recomp_callback_depth()};
    seh_state().dispatches.push_back(d);
    fill_context(c, d->context);
    return d;
}

void finish_dispatch(SehDispatch *d) {
    if (seh_state().dispatches.empty() || seh_state().dispatches.back() != d)
        invalid_chain(d->cpu, 0, d->record, "dispatch ownership mismatch");
    seh_state().dispatches.pop_back();
    release_dispatch(d);
}

// The registration Windows' dispatcher pushes around every handler call
// (ExecuteHandler2) answers ExceptionNestedException there; continuing the
// search is the nearest disposition this dispatcher models, and only differs
// when a handler raises again.
void dispatcher_frame_handler(X86 *c) {
    c->r[R_EAX] = 1;
}

uint32_t call_handler(X86 *c, uint32_t reg, SehDispatch *d) {
    uint32_t handler = rd32(reg + 4);
    if (!handler || !gm_valid(handler, 1))
        invalid_chain(c, reg, handler, "invalid handler");
    LOGV("SEH handler: registration=%08x handler=%08x flags=%08x", reg, handler,
         rd32(d->record + 4));
    // Windows runs a handler with its dispatcher's own registration at the
    // head of the chain, and the CRT depends on it: _UnwindNestedFrames saves
    // that head, unwinds, and links it back above the target; and
    // _JumpToContinuation unlinks exactly one record - this one - before
    // entering the catch continuation. Without it the target is saved as
    // the head and linked to itself.
    static const uint32_t dispatcher_handler = imports_alloc_trampoline(
        "NTDLL.dll", "ExecuteHandler2.nested", dispatcher_frame_handler, ARGC_CDECL);
    const uint32_t frame = c->r[R_ESP] - 8;
    c->r[R_ESP] = frame;
    wr32(frame, rd32(c->fs_base));
    wr32(frame + 4, dispatcher_handler);
    wr32(c->fs_base, frame);
    uint32_t args[] = {d->record, reg, d->context, 0};
    uint32_t disposition = guest_call(c, handler, args, 4);
    // Read the link back rather than restoring it: the handler may have
    // relinked this record above the frame it unwound to.
    wr32(c->fs_base, rd32(frame));
    c->r[R_ESP] = frame + 8;
    if (disposition > 1) {
        LOGW("SEH: unsupported disposition %u (record=%08x registration=%08x handler=%08x)",
             disposition, d->record, reg, handler);
        fatal_abort();
    }
    return disposition;
}
} // namespace

extern "C" {

// Inspection only: do not repair or dereference an invalid link. Retain the
// last valid boundary so one message bounds the first corrupting guest code.
void recomp_seh_validate_chain(X86 *c, const char *phase, const char *detail) {
    if (log_level() < 2 || !c)
        return;
    auto &last = seh_state().diagnostics[c];
    if (last.failed)
        return;
    uint32_t head = 0, reg = 0, previous = 0, lo = 0, hi = 0;
    const char *why = nullptr;
    if (!c->fs_base || !gm_valid(c->fs_base, 12)) {
        why = "invalid TEB";
    } else {
        head = reg = rd32(c->fs_base);
        lo = rd32(c->fs_base + 8);
        hi = rd32(c->fs_base + 4);
        if (lo >= hi || !gm_valid(lo, hi - lo) || hi - lo < 8)
            why = "invalid stack bounds";
        for (uint32_t count = 0; !why && reg != END_CHAIN; ++count) {
            if (count == 64)
                why = "more than 64 links";
            else if (reg < lo || reg > hi - 8 || (reg & 3))
                why = "link outside guest stack";
            else if (previous && reg <= previous)
                why = "link does not ascend";
            if (!why) {
                previous = reg;
                reg = rd32(reg);
            }
        }
    }
    if (why) {
        last.failed = true;
        LOGV("SEH chain violation: %s at %s %s EIP=%08x ESP=%08x head=%08x "
             "previous=%08x link=%08x stack=%08x..%08x; last valid: %s %s "
             "EIP=%08x ESP=%08x head=%08x",
             why, phase, detail, c->eip, c->r[R_ESP], head, previous, reg, lo, hi, last.phase,
             last.detail, last.eip, last.esp, last.head);
        return;
    }
    last.eip = c->eip;
    last.esp = c->r[R_ESP];
    last.head = head;
    snprintf(last.phase, sizeof last.phase, "%s", phase);
    snprintf(last.detail, sizeof last.detail, "%s", detail);
}

jmp_buf *recomp_seh_frame_enter(X86 *c) {
    // One thread-local lookup each: on macOS every access is a call.
    SehState &st = seh_state(c);
    const uint32_t depth = *st.callback_depth;
    recomp_seh_validate_chain(c, "enter", "");
    uint32_t reg = chain_head(c);
    validate_registration(c, reg, 0);
    SehFrame *f = st.frame_new();
    f->cpu = c;
    // Some helpers fill caller-reserved words above their own saved registers.
    // The published chain head identifies the record, independently of ESP.
    f->registration = reg;
    f->generation = ++st.generation;
    f->establishing_eip = c->eip;
    f->profile_depth = recomp_profile_depth();
    f->dispatch_depth = st.dispatches.size();
    f->callback_depth = depth;
    st.frames.push_back(f); // individually allocated: growing the vector cannot move env
    LOGV("SEH enter: registration=%08x established=%08x ESP=%08x handler=%08x", f->registration,
         f->establishing_eip, c->r[R_ESP], rd32(f->registration + 4));
    SEH_EVENT("enter: registration=%08x established=%08x ESP=%08x handler=%08x", f->registration,
              f->establishing_eip, c->r[R_ESP], rd32(f->registration + 4));
    return &f->env;
}

uint64_t recomp_seh_frame_mark(X86 *c) {
    return seh_state(c).generation;
}

void recomp_seh_frame_orphan(X86 *c, uint64_t mark) {
    // One thread-local lookup each: on macOS every access is a call.
    SehState &st = seh_state(c);
    const uint32_t depth = *st.callback_depth;
    for (SehFrame *f : st.frames)
        if (f->cpu == c && f->generation > mark && !f->retired && f->callback_depth == depth &&
            f->registration >= c->r[R_ESP]) {
            f->orphan = true;
            LOGV("SEH orphan: registration=%08x established=%08x EIP=%08x ESP=%08x",
                 f->registration, f->establishing_eip, c->eip, c->r[R_ESP]);
            SEH_EVENT("orphan: registration=%08x established=%08x EIP=%08x ESP=%08x",
                      f->registration, f->establishing_eip, c->eip, c->r[R_ESP]);
        }
}

jmp_buf *recomp_seh_frame_adopt(X86 *c) {
    // One thread-local lookup each: on macOS every access is a call.
    SehState &st = seh_state(c);
    const uint32_t depth = *st.callback_depth;
    for (size_t i = st.frames.size(); i-- > 0;) {
        SehFrame *f = st.frames[i];
        if (f->cpu != c || !f->orphan || f->callback_depth != depth)
            continue;
        if (f->registration < c->r[R_ESP] || chain_head(c) != f->registration)
            return nullptr;
        f->orphan = false;
        f->profile_depth = recomp_profile_depth();
        f->dispatch_depth = st.dispatches.size();
        LOGV("SEH adopt: registration=%08x established=%08x EIP=%08x ESP=%08x", f->registration,
             f->establishing_eip, c->eip, c->r[R_ESP]);
        SEH_EVENT("adopt: registration=%08x established=%08x EIP=%08x ESP=%08x", f->registration,
                  f->establishing_eip, c->eip, c->r[R_ESP]);
        return &f->env;
    }
    return nullptr;
}

void recomp_seh_frame_leave(X86 *c) {
    // One thread-local lookup each: on macOS every access is a call.
    SehState &st = seh_state(c);
    const uint32_t depth = *st.callback_depth;
    recomp_seh_validate_chain(c, "leave", "");
    const uint32_t head = chain_head(c);
    bool removed = false;
    for (size_t i = st.frames.size(); i-- > 0;) {
        SehFrame *f = st.frames[i];
        // Registration links ascend toward older frames. MSVC can unlink
        // one before reclaiming its locals, so ESP has not passed it yet.
        if (f->cpu == c && (f->registration < c->r[R_ESP] || f->registration < head) &&
            (f->callback_depth == depth || f->active_landing)) {
            LOGV("SEH leave: registration=%08x established=%08x EIP=%08x ESP=%08x", f->registration,
                 f->establishing_eip, c->eip, c->r[R_ESP]);
            SEH_EVENT("leave: registration=%08x established=%08x EIP=%08x ESP=%08x",
                      f->registration, f->establishing_eip, c->eip, c->r[R_ESP]);
            if (f->active_landing)
                f->retired = true; // intercept still needs this stable environment
            else {
                st.frames.erase(st.frames.begin() + i);
                st.frame_free(f);
            }
            removed = true;
        }
    }
    if (!removed)
        LOGV("SEH leave: no retired frame at ESP=%08x", c->r[R_ESP]);
}

uint32_t recomp_seh_pending_target(void) {
    // Every computed jump asks; almost always no thread has a target.
    if (!__atomic_load_n(&g_seh_pending_threads, __ATOMIC_RELAXED))
        return 0;
    return seh_state().g_seh_pending_target;
}

// Called only for computed jumps, before even an existing dispatch-table hit.
// The dispatcher keeps its own ESP; the pending registration identifies env.
void recomp_seh_intercept(X86 *c, uint32_t target) {
    sched_attach();
    // An import thunk's JMP [IAT] - RtlUnwind for a nested catch among them -
    // is a call, never a catch continuation, which is always guest code.
    if (target >= GUEST_SHIM_BASE && target < GUEST_SHIM_END)
        return;
    recomp_seh_validate_chain(c, "intercept", "");
    trace_frames(c, "intercept");
    uint32_t reg = seh_state().g_seh_pending_target;
    SehFrame *landing = nullptr;
    for (size_t i = seh_state().frames.size(); i-- > 0;)
        if (seh_state().frames[i]->cpu == c && seh_state().frames[i]->registration == reg) {
            landing = seh_state().frames[i];
            break;
        }
    if (!landing || landing->orphan || seh_state().pending_cpu != c)
        invalid_chain(c, reg, target, "unwind target has no live checkpoint");
    set_pending(0, nullptr);
    landing->active_landing = true;
    landing->landing_depth = recomp_callback_depth();
    c->eip = target;
    // Windows runs the block on the dispatcher's live stack. It may return
    // a disposition to that dispatcher via a callback sentinel, or raise
    // again while both dispatch walks are still live. Only a normal return
    // here has completed the establishing function's guest RET.
    recomp_call(c, target);
    landing->finished = true;
    bool above = true;
    for (size_t i = seh_state().frames.size(); i-- > 0;) {
        SehFrame *f = seh_state().frames[i];
        if (f == landing)
            above = false;
        if (f->cpu == c && above) {
            seh_state().frames.erase(seh_state().frames.begin() + i);
            seh_state().frame_free(f);
        }
    }
    mods_hooks_unwind_to_esp(reg);
    sched_atomic_unwind_to_esp(reg);
    recomp_profile_truncate(landing->profile_depth);
    recomp_callback_truncate(landing->callback_depth);
    // Only now, with the inner block finished, may the outer catch's
    // continuation jump be taken for the landing it is.
    if (!seh_state().outer_pending.empty() && seh_state().outer_pending.back().second == c) {
        set_pending(seh_state().outer_pending.back().first, c);
        seh_state().outer_pending.pop_back();
    }
    seh_state().landing = landing;
    recomp_seh_longjmp(landing->env, 1);
}

void recomp_seh_land(X86 *c) {
    sched_attach();
    trace_frames(c, "landing");
    SehFrame *landing = seh_state().landing;
    if (!landing || landing->cpu != c || !landing->finished)
        invalid_chain(c, 0, c->eip, "landing without a checkpoint");
    size_t depth = landing->dispatch_depth;
    seh_state().landing = nullptr;
    // The block already completed on the dispatcher's stack. The generated
    // checkpoint returns to the establishing function's host caller once.
    for (size_t i = seh_state().frames.size(); i-- > 0;)
        if (seh_state().frames[i] == landing) {
            seh_state().frames.erase(seh_state().frames.begin() + i);
            delete landing;
            break;
        }
    while (seh_state().dispatches.size() > depth) {
        SehDispatch *d = seh_state().dispatches.back();
        seh_state().dispatches.pop_back();
        release_dispatch(d);
    }
}

void recomp_seh_callback_leave(X86 *c, uint32_t depth) {
    for (size_t i = seh_state().frames.size(); i-- > 0;) {
        SehFrame *f = seh_state().frames[i];
        if (f->cpu != c)
            continue;
        if (f->active_landing && f->landing_depth >= depth)
            f->active_landing = false;
        if (f->callback_depth >= depth || (f->retired && !f->active_landing)) {
            seh_state().frames.erase(seh_state().frames.begin() + i);
            seh_state().frame_free(f);
        }
    }
    for (size_t i = seh_state().dispatches.size(); i-- > 0;)
        if (seh_state().dispatches[i]->cpu == c &&
            seh_state().dispatches[i]->callback_depth >= depth) {
            release_dispatch(seh_state().dispatches[i]);
            seh_state().dispatches.erase(seh_state().dispatches.begin() + i);
        }
}

void recomp_seh_reset(X86 *c) {
    if (c)
        seh_state().diagnostics.erase(c);
    else
        seh_state().diagnostics.clear();
    recomp_callback_reset(c);
    for (size_t i = seh_state().frames.size(); i-- > 0;)
        if (!c || seh_state().frames[i]->cpu == c) {
            if (seh_state().landing == seh_state().frames[i])
                seh_state().landing = nullptr;
            delete seh_state().frames[i];
            seh_state().frames.erase(seh_state().frames.begin() + i);
        }
    for (size_t i = seh_state().dispatches.size(); i-- > 0;)
        if (!c || seh_state().dispatches[i]->cpu == c) {
            release_dispatch(seh_state().dispatches[i]);
            seh_state().dispatches.erase(seh_state().dispatches.begin() + i);
        }
    if (!c || seh_state().pending_cpu == c) {
        set_pending(0, nullptr);
    }
    for (size_t i = seh_state().outer_pending.size(); i-- > 0;)
        if (!c || seh_state().outer_pending[i].second == c)
            seh_state().outer_pending.erase(seh_state().outer_pending.begin() + i);
}

int recomp_seh_raise(X86 *c, uint32_t code, uint32_t flags, uint32_t nargs, uint32_t args) {
    sched_attach();
    recomp_seh_validate_chain(c, "raise", "");
    X86 saved = *c;
    if (nargs > 15)
        nargs = 15;
    if (nargs && (!args || !gm_valid(args, nargs * 4)))
        invalid_chain(c, 0, args, "invalid exception information");
    SehDispatch *d = new_dispatch(c);
    wr32(d->record, code);
    wr32(d->record + 4, flags);
    wr32(d->record + 12, rd32(c->r[R_ESP]));
    wr32(d->record + 16, nargs);
    for (uint32_t i = 0; i < nargs; ++i)
        wr32(d->record + 20 + i * 4, rd32(args + i * 4));
    uint8_t original_context[CONTEXT_BYTES];
    memcpy(original_context, g_mem + d->context, CONTEXT_BYTES);
    ChainWalk walk;
    for (uint32_t reg = chain_head(c); reg != END_CHAIN;) {
        walk.visit(c, reg, 0);
        uint32_t next = rd32(reg);
        if (call_handler(c, reg, d) == 0) {
            // A software exception may resume at the RaiseException return
            // when its context is unchanged. Redirecting a translated host
            // frame through a modified CONTEXT needs a separate checkpoint.
            if ((flags & 1) || memcmp(original_context, g_mem + d->context, CONTEXT_BYTES)) {
                LOGW("SEH: cannot resume a noncontinuable exception or changed context (code=%08x)",
                     code);
                fatal_abort();
            }
            *c = saved;
            finish_dispatch(d);
            return 1;
        }
        reg = next;
    }
    *c = saved; // retain the original raise's registers for the existing diagnostics
    int intercepted = 0;
#ifdef POPM_TESTING
    if (unhandled_hook) {
        unhandled_hook(c, d->record, d->context);
        intercepted = 1;
    }
#endif
    if (!intercepted)
        LOGW("SEH: unhandled exception record=%08x context=%08x code=%08x flags=%08x", d->record,
             d->context, code, flags);
    finish_dispatch(d);
    return intercepted;
}

// Delphi passes its own next instruction as TargetIp. Returning through the
// import shim performs that transfer; only its later computed JMP abandons
// the dispatcher and lands on the saved host checkpoint.
void recomp_seh_unwind(X86 *c, uint32_t target, uint32_t target_ip, uint32_t record,
                       uint32_t retval) {
    sched_attach();
    recomp_seh_validate_chain(c, "unwind", "");
    trace_frames(c, "unwind begin");
    SehDispatch *d = new_dispatch(c, record);
    if (!record) {
        wr32(d->record, 0xc0000027u); // STATUS_UNWIND
        wr32(d->record + 12, rd32(c->r[R_ESP]));
    }
    wr32(d->record + 4, rd32(d->record + 4) | 2u);
    ChainWalk walk;
    uint32_t reg = chain_head(c);
    uint32_t end = target ? target : END_CHAIN;
    while (reg != end) {
        if (reg == END_CHAIN)
            invalid_chain(c, reg, target, "unwind target is absent from chain");
        walk.visit(c, reg, target);
        uint32_t next = rd32(reg);
        if (call_handler(c, reg, d) == 0) {
            LOGW("SEH: invalid continue-execution disposition during unwind");
            fatal_abort();
        }
        wr32(c->fs_base, next);
        reg = next;
    }
    if (target)
        validate_registration(c, target, target);
    wr32(c->fs_base, end);
    // Registrations ascend toward older frames. An unwind to a frame nested
    // inside the armed one (a catch that catches again) keeps it waiting; an
    // unwind to an older frame (a rethrow caught further out) abandons it and
    // every waiting target it passes.
    if (target) {
        for (size_t i = seh_state().outer_pending.size(); i-- > 0;)
            if (seh_state().outer_pending[i].second == c &&
                seh_state().outer_pending[i].first <= target)
                seh_state().outer_pending.erase(seh_state().outer_pending.begin() + i);
        if (seh_state().g_seh_pending_target && seh_state().pending_cpu == c &&
            seh_state().g_seh_pending_target > target)
            seh_state().outer_pending.push_back({seh_state().g_seh_pending_target, c});
    }
    set_pending(target, target ? c : nullptr);
    c->r[R_EAX] = retval;
    LOGV("RtlUnwind: registration=%08x target_ip=%08x retval=%08x", target, target_ip, retval);
    SEH_EVENT("RtlUnwind: registration=%08x target_ip=%08x retval=%08x", target, target_ip, retval);
    trace_frames(c, "unwind ready");
    finish_dispatch(d);
}

#ifdef POPM_TESTING
void recomp_seh_test_unhandled_hook(RecompSehUnhandledHook hook) {
    unhandled_hook = hook;
}
uint32_t recomp_seh_test_waiting_landings(X86 *c) {
    uint32_t n = 0;
    for (const auto &w : seh_state().outer_pending)
        if (w.second == c)
            ++n;
    return n;
}
uint32_t recomp_seh_test_frame_count(X86 *c) {
    uint32_t n = 0;
    for (SehFrame *f : seh_state().frames)
        if (f->cpu == c)
            ++n;
    return n;
}
#endif
} // extern "C"
