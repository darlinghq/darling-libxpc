// Regression test: releasing or cancelling a listener connection concurrently
// with incoming peer checkins must not abort in objc_storeWeak(&parent_server),
// and the process must stay healthy afterwards.
//
// Phase 1 (race): listeners are released (odd) or cancelled and released (even)
// while checkins arrive. Only survival is asserted here; that every client also
// gets its final INVALID in this race is connection-cancel-queued-checkin.c,
// which needs the libdispatch mach-channel cancel fix and passes with it.
// Phase 2 (alive): while the listeners are alive, each client that cancels
// itself gets XPC_ERROR_CONNECTION_INVALID as its last event (INTERRUPTED may
// precede it).
#include <dispatch/dispatch.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <xpc/xpc.h>

#define N 300

static _Atomic int unexpected_events;

static void checkin_handler(xpc_connection_t listener, dispatch_queue_t q)
{
    (void)q;
    xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
        if (xpc_get_type(peer) != XPC_TYPE_CONNECTION)
            return;
        xpc_connection_set_event_handler(peer, ^(xpc_object_t msg) {
            (void)msg;
        });
        xpc_connection_resume(peer);
    });
}

static xpc_connection_t make_client(xpc_connection_t listener, dispatch_group_t grp, _Atomic int *seen)
{
    xpc_endpoint_t ep = xpc_endpoint_create(listener);
    xpc_connection_t client = xpc_connection_create_from_endpoint(ep);
    xpc_release(ep);
    __block bool done = false;
    if (grp)
        dispatch_group_enter(grp);
    xpc_connection_set_event_handler(client, ^(xpc_object_t ev) {
        if (done || (ev != XPC_ERROR_CONNECTION_INVALID && ev != XPC_ERROR_CONNECTION_INTERRUPTED)) {
            // INVALID is the last event; anything after it, or any other event, is wrong
            atomic_fetch_add_explicit(&unexpected_events, 1, memory_order_relaxed);
            return;
        }
        if (ev == XPC_ERROR_CONNECTION_INVALID) {
            done = true;
            if (seen)
                atomic_fetch_add_explicit(seen, 1, memory_order_relaxed);
            if (grp)
                dispatch_group_leave(grp);
        }
    });
    xpc_connection_resume(client);
    xpc_object_t msg = xpc_dictionary_create(NULL, NULL, 0);
    xpc_connection_send_message(client, msg);
    xpc_release(msg);
    return client;
}

int main(void) {
    dispatch_queue_t q = dispatch_queue_create("cancel-checkin-race", DISPATCH_QUEUE_CONCURRENT);

    for (int i = 0; i < N; i++) {
        xpc_connection_t listener = xpc_connection_create(NULL, q);
        checkin_handler(listener, q);
        xpc_connection_resume(listener);
        xpc_connection_t client = make_client(listener, NULL, NULL);
        if (i & 1) {
            // Release without cancelling first so xref_cnt drops to 0 while checkins arrive.
            usleep((useconds_t)(i % 50));
            xpc_release(listener);
        } else {
            xpc_connection_cancel(listener);
            xpc_release(listener);
        }
        xpc_connection_cancel(client);
        xpc_release(client);
    }
    sleep(2);
    dispatch_barrier_sync(q, ^{});

    dispatch_group_t grp = dispatch_group_create();
    static _Atomic int seen;
    xpc_connection_t listeners[N];
    for (int i = 0; i < N; i++) {
        listeners[i] = xpc_connection_create(NULL, q);
        checkin_handler(listeners[i], q);
        xpc_connection_resume(listeners[i]);
        xpc_connection_t client = make_client(listeners[i], grp, &seen);
        xpc_connection_cancel(client);
        xpc_release(client);
    }
    long timed_out = dispatch_group_wait(grp, dispatch_time(DISPATCH_TIME_NOW, 10LL * NSEC_PER_SEC));
    for (int i = 0; i < N; i++) {
        xpc_connection_cancel(listeners[i]);
        xpc_release(listeners[i]);
    }
    dispatch_barrier_sync(q, ^{});

    int got = atomic_load_explicit(&seen, memory_order_relaxed);
    int unexpected = atomic_load_explicit(&unexpected_events, memory_order_relaxed);
    if (timed_out != 0 || got != N || unexpected != 0) {
        fprintf(stderr, "FAIL: timed_out=%ld invalidations=%d/%d unexpected=%d\n", timed_out, got, N, unexpected);
        return 1;
    }
    printf("PASS (race phase survived, alive phase invalidations=%d)\n", got);
    return 0;
}
