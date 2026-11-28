// A device thread for Direct3D 9 and D3DX effects.
//
// Anno 1404 makes about 35,000 imports a frame looking at a city, nearly all
// of them calls that set state or draw and need no answer, and running them
// is a quarter of its main thread. With [game] d3d9_deferred those calls are
// copied to a queue and run on this thread, in order, by the same shims. The
// guest sees S_OK at once.
//
// A shim reads its arguments from the guest stack and sets EAX, and the
// dispatcher pops them, so the thread gives each call a frame on a stack of
// its own and calls the shim unchanged. Whatever an argument points at is
// copied into a guest ring first, because the guest may change it as soon as
// the call returns. Every other Direct3D call drains the queue before it runs,
// which is what keeps this invisible: nothing reads a result that is not there
// yet, and resources are only ever locked, created or released with the thread
// idle. The thread never holds the baton and calls nothing that needs it.
#include "d3d9_queue.h"

#include "com.h"
#include "game_config.h"
#include "../runtime/guest.h"
#include "../runtime/imports.h"
#include "../runtime/memory.h"
#include "../platform/os.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string.h>
#include <thread>
#include <unordered_map>

bool d3dx9_technique_passes(X86 *c, uint32_t technique, uint32_t *passes);

namespace {
enum : uint8_t {
    CALL_ANY = 0,   // not a Direct3D call: leave it alone
    CALL_DRAIN,     // needs an answer or a resource: runs here, on an idle queue
    CALL_VALUES,    // arguments are values and object references
    CALL_VECTOR,    // (this, h, pVector): 16 bytes behind argument 2
    CALL_MATRIX,    // (this, h, pMatrix): 64 bytes behind argument 2
    CALL_VECTORS,   // (this, h, pVectors, n): 16n bytes behind argument 2
    CALL_TECHNIQUE, // SetTechnique: remembered for Begin
    CALL_BEGIN,     // Begin: the guest gets the pass count now
};
const char *const VALUE_CALLS[] = {
    "ID3DXEffect::SetTexture",
    "ID3DXEffect::CommitChanges",
    "ID3DXEffect::BeginPass",
    "ID3DXEffect::EndPass",
    "ID3DXEffect::End",
    "IDirect3DDevice9::DrawIndexedPrimitive",
    "IDirect3DDevice9::SetStreamSource",
    "IDirect3DDevice9::SetStreamSourceFreq",
    "IDirect3DDevice9::SetIndices",
    "IDirect3DDevice9::SetVertexDeclaration",
};

const uint32_t MAX_ARGS = 7;
struct Entry {
    void (*fn)(X86 *);
    uint32_t argc;
    uint32_t args[MAX_ARGS];
};
const uint32_t ENTRIES = 1u << 17;       // a few frames of calls
const uint32_t PAYLOAD_BYTES = 8u << 20; // several frames of matrices
const uint32_t STACK_BYTES = 4096;

Entry *g_entries = nullptr;
// Each thread writes its own of these thousands of times a frame, so they do
// not share a cache line. g_head is published every PUBLISH_EVERY calls and by
// a drain; g_write is the true next slot, and the baton guards it.
const uint32_t PUBLISH_EVERY = 32;
uint32_t g_write = 0;
alignas(64) std::atomic<uint32_t> g_head{0}; // next to run up to
alignas(64) std::atomic<uint32_t> g_tail{0}; // next to run
alignas(64) std::atomic<bool> g_sleeping{false};
uint32_t g_payload = 0, g_payload_used = 0; // the guest ring; the main thread's
uint32_t g_stack_top = 0;
X86 g_ctx{};
X86 *g_owner = nullptr; // the context that may queue; others run in place
std::unordered_map<uint32_t, uint32_t> g_technique; // effect view -> SetTechnique's handle
std::atomic<uint64_t> g_deferred{0};
std::mutex g_sleep_m;
std::condition_variable g_sleep_cv;
OsThreadId g_thread = 0;

void run_entry(const Entry &e) {
    const uint32_t esp = g_stack_top - 4 * (e.argc + 2);
    wr32(esp, 0);
    for (uint32_t i = 0; i < e.argc; ++i)
        wr32(esp + 4 + 4 * i, e.args[i]);
    g_ctx.r[R_ESP] = esp;
    e.fn(&g_ctx);
}

void *device_main(void *) {
    os_thread_prefer_performance();
    g_thread = os_thread_self();
    uint32_t idle = 0;
    while (true) {
        const uint32_t tail = g_tail.load(std::memory_order_relaxed);
        if (tail != g_head.load(std::memory_order_acquire)) {
            run_entry(g_entries[tail & (ENTRIES - 1)]);
            g_tail.store(tail + 1, std::memory_order_release);
            idle = 0;
            continue;
        }
        // Calls come thousands to a frame: wait the short gaps out awake.
        if (++idle < 4096) {
            std::this_thread::yield();
            continue;
        }
        std::unique_lock lock(g_sleep_m);
        g_sleeping.store(true, std::memory_order_seq_cst);
        if (g_head.load(std::memory_order_seq_cst) == tail)
            g_sleep_cv.wait_for(lock, std::chrono::milliseconds(50));
        g_sleeping.store(false, std::memory_order_relaxed);
        idle = 0;
    }
    return nullptr;
}

void publish() {
    g_head.store(g_write, std::memory_order_seq_cst);
    if (g_sleeping.load(std::memory_order_seq_cst)) {
        std::lock_guard lock(g_sleep_m);
        g_sleep_cv.notify_one();
    }
}

void start_device() {
    g_entries = new Entry[ENTRIES];
    g_payload = heap_alloc(PAYLOAD_BYTES, true, 16);
    g_stack_top = heap_alloc(STACK_BYTES, true, 16) + STACK_BYTES;
    if (OsThread *t = os_thread_create(device_main, nullptr, 8u << 20))
        os_thread_detach(t);
}

// The guest may reuse what it passed: copied to where the queued call reads it.
uint32_t keep_bytes(uint32_t from, uint32_t bytes) {
    if (g_payload_used + bytes > PAYLOAD_BYTES) {
        d3d9_queue_drain();
        g_payload_used = 0;
    }
    const uint32_t to = g_payload + g_payload_used;
    memcpy(gm_ptr(to), gm_ptr(from), bytes);
    g_payload_used += bytes;
    return to;
}

uint8_t classify(const char *desc) {
    const char *name = strchr(desc, '!');
    name = name ? name + 1 : desc;
    const bool device = !strncmp(desc, "d3d9.dll!", 9) || !strncmp(desc, "d3d8", 4);
    const bool d3dx = !strncmp(desc, "d3dx9", 5);
    if (!device && !d3dx)
        return CALL_ANY;
    // D3DX's maths touches neither the device nor an effect.
    static const char *const PURE[] = {"D3DXMatrix", "D3DXVec",   "D3DXQuaternion", "D3DXPlane",
                                       "D3DXColor",  "D3DXFloat", "D3DXSH",         "D3DXFresnel"};
    for (const char *pure : PURE)
        if (!strncmp(name, pure, strlen(pure)))
            return CALL_ANY;
    for (const char *call : VALUE_CALLS)
        if (!strcmp(name, call))
            return CALL_VALUES;
    if (!strcmp(name, "ID3DXEffect::SetVector"))
        return CALL_VECTOR;
    if (!strcmp(name, "ID3DXEffect::SetMatrixTranspose"))
        return CALL_MATRIX;
    if (!strcmp(name, "ID3DXEffect::SetVectorArray"))
        return CALL_VECTORS;
    if (!strcmp(name, "ID3DXEffect::SetTechnique"))
        return CALL_TECHNIQUE;
    if (!strcmp(name, "ID3DXEffect::Begin"))
        return CALL_BEGIN;
    return CALL_DRAIN;
}

bool enter(X86 *c, void (*fn)(X86 *), uint32_t argc, uint8_t device_class) {
    if (!g_owner)
        g_owner = c;
    if (device_class == CALL_DRAIN || c != g_owner || argc > MAX_ARGS) {
        d3d9_queue_drain();
        return false;
    }
    Entry e;
    e.fn = fn;
    e.argc = argc;
    for (uint32_t i = 0; i < argc; ++i)
        e.args[i] = arg(c, (int)i);
    uint32_t bytes = 0;
    switch (device_class) {
    case CALL_VECTOR:
        bytes = 16;
        break;
    case CALL_MATRIX:
        bytes = 64;
        break;
    case CALL_VECTORS:
        bytes = e.args[3] <= PAYLOAD_BYTES / 64 ? e.args[3] * 16 : 0;
        if (!bytes) {
            d3d9_queue_drain();
            return false;
        }
        break;
    case CALL_TECHNIQUE:
        g_technique[e.args[0]] = e.args[1];
        break;
    case CALL_BEGIN: {
        auto it = g_technique.find(e.args[0]);
        uint32_t passes = 0;
        if (it == g_technique.end() || !d3dx9_technique_passes(c, it->second, &passes)) {
            d3d9_queue_drain();
            return false;
        }
        if (e.args[1])
            wr32(e.args[1], passes);
        e.args[1] = 0;
        break;
    }
    default:
        break;
    }
    if (bytes) {
        if (!e.args[2] || !gm_valid(e.args[2], bytes)) {
            d3d9_queue_drain();
            return false;
        }
        e.args[2] = keep_bytes(e.args[2], bytes);
    }
    if (g_write - g_tail.load(std::memory_order_acquire) >= ENTRIES)
        d3d9_queue_drain();
    g_entries[g_write & (ENTRIES - 1)] = e;
    ++g_write;
    if (!(g_write & (PUBLISH_EVERY - 1)))
        publish();
    g_deferred.fetch_add(1, std::memory_order_relaxed);
    return true;
}

const ImportDeviceGate g_gate = {classify, enter};

// The object table may grow here; the device thread reads it. A new effect can
// take a freed effect's address, so what SetTechnique left is forgotten too.
void before_com_new() {
    if (os_thread_self() != g_thread) {
        d3d9_queue_drain();
        g_technique.clear();
    }
}
} // namespace

void d3d9_queue_drain() {
    const uint32_t head = g_write;
    if (g_tail.load(std::memory_order_acquire) == head)
        return;
    publish();
    while (g_tail.load(std::memory_order_acquire) != head)
        std::this_thread::yield();
}

uint64_t d3d9_queue_deferred() {
    return g_deferred.load(std::memory_order_relaxed);
}

void d3d9_queue_enable() {
    if (g_entries)
        return;
    start_device();
    g_com_new_hook = before_com_new;
    imports_set_device_gate(&g_gate);
}

void d3d9_queue_init() {
#ifdef RECOMP_D3D9_DEFERRED
    bool deferred = RECOMP_D3D9_DEFERRED != 0;
#else
    bool deferred = false;
#endif
    if (const char *e = recomp_env("D3D9_DEFERRED"))
        deferred = !strcmp(e, "1");
    if (deferred)
        d3d9_queue_enable();
}
