// Every client that cancels itself must get XPC_ERROR_CONNECTION_INVALID as its
// last event (documented in xpc/connection.h; INTERRUPTED may come first), even
// when the listener it checked in with is released, or cancelled and released,
// while the checkin is still queued.
//
// Needs the libdispatch fix that lets a cancelled mach channel finish when its
// receive-right EV_DELETE was deferred (EINPROGRESS): without it a few clients
// per run never get any event.
#include <dispatch/dispatch.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <xpc/xpc.h>

static _Atomic int accepted_peers = 0;
static _Atomic int client_invalidations = 0;
static _Atomic int unexpected_events = 0;

int main(void) {
    dispatch_queue_t q = dispatch_queue_create("cancel-checkin-race", DISPATCH_QUEUE_CONCURRENT);
    dispatch_group_t grp = dispatch_group_create();

    for (int i = 0; i < 300; i++) {
        xpc_connection_t listener = xpc_connection_create(NULL, q);
        xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
            if (xpc_get_type(peer) != XPC_TYPE_CONNECTION)
                return;
            atomic_fetch_add_explicit(&accepted_peers, 1, memory_order_relaxed);
            xpc_connection_set_event_handler(peer, ^(xpc_object_t msg) {
                (void)msg;
            });
            xpc_connection_resume(peer);
        });
        xpc_connection_resume(listener);

        xpc_endpoint_t ep = xpc_endpoint_create(listener);
        xpc_connection_t client = xpc_connection_create_from_endpoint(ep);
        xpc_release(ep);

        __block bool done = false;
        dispatch_group_enter(grp);
        xpc_connection_set_event_handler(client, ^(xpc_object_t ev) {
            if (done || (ev != XPC_ERROR_CONNECTION_INVALID && ev != XPC_ERROR_CONNECTION_INTERRUPTED)) {
                // INVALID is the last event; anything after it, or any other event, is wrong
                atomic_fetch_add_explicit(&unexpected_events, 1, memory_order_relaxed);
                return;
            }
            if (ev == XPC_ERROR_CONNECTION_INVALID) {
                done = true;
                atomic_fetch_add_explicit(&client_invalidations, 1, memory_order_relaxed);
                dispatch_group_leave(grp);
            }
        });
        xpc_connection_resume(client);

        xpc_object_t msg = xpc_dictionary_create(NULL, NULL, 0);
        xpc_connection_send_message(client, msg);
        xpc_release(msg);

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

    long timed_out = dispatch_group_wait(grp, dispatch_time(DISPATCH_TIME_NOW, 10LL * NSEC_PER_SEC));
    dispatch_barrier_sync(q, ^{});
    dispatch_release(grp);
    dispatch_release(q);

    int invalidations = atomic_load_explicit(&client_invalidations, memory_order_relaxed);
    int peers = atomic_load_explicit(&accepted_peers, memory_order_relaxed);
    int unexpected = atomic_load_explicit(&unexpected_events, memory_order_relaxed);
    if (timed_out != 0 || invalidations != 300 || unexpected != 0) {
        fprintf(stderr, "FAIL: timed_out=%ld invalidations=%d unexpected=%d peers=%d\n", timed_out, invalidations, unexpected, peers);
        return 1;
    }

    printf("PASS (peers=%d invalidations=%d)\n", peers, invalidations);
    return 0;
}
