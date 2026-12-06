// Q-64 stress: connections to a missing mach service, used and released from many threads at once, the way a client
// that connects on a worker queue and tears down from the event handler does. Public XPC/dispatch API only.
// Contract checked (documented XPC behaviour): every connection delivers XPC_ERROR_CONNECTION_INVALID to its handler exactly
// once, every with-reply send completes its reply handler exactly once, and the process does not crash.
#include <dispatch/dispatch.h>
#include <xpc/xpc.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define THREADS 8
static int ITERS = 300;

static atomic_long created, invalid_events, other_events, replies, sends_with_reply, finalized;
static unsigned base_seed;
static void on_finalize(void* ctx) { (void)ctx; atomic_fetch_add(&finalized, 1); }
static dispatch_group_t pending;

typedef struct { int tid; } arg_t;

static void* worker(void* p) {
    int tid = ((arg_t*)p)->tid;
    unsigned seed = base_seed ^ (tid * 7919);
    dispatch_queue_t serial = dispatch_queue_create("q64.serial", NULL);
    for (int i = 0; i < ITERS; i++) {
        char name[128];
        snprintf(name, sizeof(name), "org.darlinghq.q64.missing.%d.%d.%d", getpid(), tid, i);
        int mode = rand_r(&seed) % 4;
        dispatch_queue_t q = mode == 0 ? dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0)
                           : mode == 1 ? NULL
                           : mode == 2 ? serial
                           : dispatch_get_global_queue(QOS_CLASS_UTILITY, 0);
        xpc_connection_t conn = xpc_connection_create_mach_service(name, q, 0);
        atomic_fetch_add(&created, 1);
        xpc_connection_set_finalizer_f(conn, on_finalize);
        if (rand_r(&seed) % 3 == 0) {
            // handler owns the only reference: after activate this thread must not touch conn (contract)
            if (!q) q = dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0);
            dispatch_group_enter(pending);
            xpc_connection_set_event_handler(conn, ^(xpc_object_t ev) {
                if (ev == XPC_ERROR_CONNECTION_INVALID) {
                    atomic_fetch_add(&invalid_events, 1);
                    xpc_connection_cancel(conn);
                    xpc_release(conn);
                    dispatch_group_leave(pending);
                }
            });
            if (rand_r(&seed) & 1) { xpc_connection_suspend(conn); xpc_connection_activate(conn); xpc_connection_resume(conn); }
            else xpc_connection_activate(conn);
            continue;
        }
        // The extra reference models a transport object whose handler drops it on invalidation.
        __block xpc_connection_t extra = (mode == 3 || (rand_r(&seed) & 1)) ? xpc_retain(conn) : NULL;
        dispatch_group_enter(pending);
        __block _Atomic int got_invalid = 0;
        xpc_connection_set_event_handler(conn, ^(xpc_object_t ev) {
            if (ev == XPC_ERROR_CONNECTION_INVALID) {
                atomic_fetch_add(&invalid_events, 1);
                if (atomic_exchange(&got_invalid, 1)) { fprintf(stderr, "FAIL: second INVALID\n"); abort(); }
                xpc_connection_t e = extra; extra = NULL;
                if (e) xpc_release(e);
                dispatch_group_leave(pending);
            } else {
                atomic_fetch_add(&other_events, 1);
            }
        });
        xpc_connection_activate(conn);
        int nsend = rand_r(&seed) % 3;
        for (int k = 0; k < nsend; k++) {
            xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
            xpc_dictionary_set_int64(m, "k", k);
            if (rand_r(&seed) & 1) {
                atomic_fetch_add(&sends_with_reply, 1);
                dispatch_group_enter(pending);
                __block _Atomic int once = 0;
                xpc_connection_send_message_with_reply(conn, m, q, ^(xpc_object_t r) {
                    if (atomic_exchange(&once, 1)) { fprintf(stderr, "FAIL: reply handler called twice\n"); abort(); }
                    atomic_fetch_add(&replies, 1);
                    dispatch_group_leave(pending);
                });
            } else {
                xpc_connection_send_message(conn, m);
            }
            xpc_release(m);
        }
        if (rand_r(&seed) % 3 == 0) xpc_connection_cancel(conn);
        if (rand_r(&seed) % 4 == 0) usleep(rand_r(&seed) % 300);
        xpc_release(conn);
    }
    return NULL;
}

int main(int argc, char** argv) {
    if (argc > 1) ITERS = atoi(argv[1]);
    base_seed = argc > 2 ? (unsigned)atoi(argv[2]) : (unsigned)time(NULL);
    printf("seed=%u iters=%d\n", base_seed, ITERS);
    pending = dispatch_group_create();
    pthread_t th[THREADS]; arg_t a[THREADS];
    for (int t = 0; t < THREADS; t++) { a[t].tid = t; pthread_create(&th[t], NULL, worker, &a[t]); }
    for (int t = 0; t < THREADS; t++) pthread_join(th[t], NULL);
    long late = dispatch_group_wait(pending, dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC));
    long c = atomic_load(&created), inv = atomic_load(&invalid_events), rep = atomic_load(&replies), sr = atomic_load(&sends_with_reply);
    printf("created=%ld invalid=%ld other=%ld with_reply=%ld replies=%ld late=%ld\n", c, inv, atomic_load(&other_events), sr, rep, late);
    usleep(300000);
    long fin = atomic_load(&finalized);
    printf("finalized=%ld\n", fin);
    if (late || inv != c || rep != sr || fin != c) { puts("FAIL"); return 1; }
    puts("PASS");
    return 0;
}
