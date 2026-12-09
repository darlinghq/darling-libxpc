// Regression test: releasing or cancelling a listener connection concurrently
// with incoming peer checkins must not abort in objc_storeWeak(&parent_server).
#include <dispatch/dispatch.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <xpc/xpc.h>

static _Atomic int accepted_peers = 0;
static _Atomic int client_invalidations = 0;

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
            if (ev == XPC_ERROR_CONNECTION_INVALID || ev == XPC_ERROR_CONNECTION_INTERRUPTED) {
                if (!done) {
                    done = true;
                    atomic_fetch_add_explicit(&client_invalidations, 1, memory_order_relaxed);
                    dispatch_group_leave(grp);
                }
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
    if (timed_out != 0 || invalidations != 300) {
        fprintf(stderr, "FAIL: timed_out=%ld invalidations=%d peers=%d\n", timed_out, invalidations, peers);
        return 1;
    }

    printf("PASS (peers=%d invalidations=%d)\n", peers, invalidations);
    return 0;
}
