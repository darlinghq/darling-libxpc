// Copyright (C) 2026 Lubos Dolezel
// SPDX-License-Identifier: GPL-3.0-or-later

#include <dlfcn.h>
#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stdio.h>
#include <xpc/xpc.h>

typedef void (*enable_fn)(xpc_connection_t);

static bool trial(enable_fn enable, bool client_marked, bool listener_marked, bool peer_marked)
{
    dispatch_queue_t queue = dispatch_queue_create("org.darlinghq.sim2host-probe", DISPATCH_QUEUE_SERIAL);
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    xpc_connection_t listener = xpc_connection_create(NULL, queue);
    if (listener_marked)
        enable(listener);
    __block bool request_seen = false;
    __block bool reply_seen = false;
    xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
        if (xpc_get_type(event) != XPC_TYPE_CONNECTION)
            return;
        xpc_connection_t peer = (xpc_connection_t)event;
        if (peer_marked)
            enable(peer);
        xpc_connection_set_event_handler(peer, ^(xpc_object_t request) {
            if (xpc_get_type(request) != XPC_TYPE_DICTIONARY || xpc_dictionary_get_uint64(request, "testValue") != 123)
                return;
            request_seen = true;
            xpc_object_t reply = xpc_dictionary_create_reply(request);
            xpc_dictionary_set_uint64(reply, "testReply", 456);
            xpc_connection_send_message(peer, reply);
            xpc_release(reply);
        });
        xpc_connection_resume(peer);
    });
    xpc_connection_resume(listener);
    xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
    xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
    xpc_connection_set_target_queue(client, queue);
    if (client_marked)
        enable(client);
    xpc_connection_set_event_handler(client, ^(xpc_object_t event) {});
    xpc_connection_resume(client);
    xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_uint64(request, "testValue", 123);
    xpc_connection_send_message_with_reply(client, request, queue, ^(xpc_object_t reply) {
        reply_seen = xpc_get_type(reply) == XPC_TYPE_DICTIONARY && xpc_dictionary_get_uint64(reply, "testReply") == 456;
        dispatch_semaphore_signal(done);
    });
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC));
    bool expected = client_marked == (listener_marked || peer_marked);
    __block bool passed = false;
    dispatch_sync(queue, ^{
        passed = request_seen == expected && reply_seen == expected;
        printf("client=%d listener=%d peer=%d request=%d reply=%d\n", client_marked, listener_marked, peer_marked, request_seen, reply_seen);
    });
    if (passed && expected) {
        xpc_object_t reply = xpc_connection_send_message_with_reply_sync(client, request);
        passed = xpc_get_type(reply) == XPC_TYPE_DICTIONARY && xpc_dictionary_get_uint64(reply, "testReply") == 456;
        if (reply)
            xpc_release(reply);
    }
    xpc_connection_cancel(client);
    xpc_connection_cancel(listener);
    xpc_release(request);
    xpc_release(client);
    xpc_release(endpoint);
    xpc_release(listener);
    return passed;
}

int main(void)
{
    enable_fn enable = (enable_fn)dlsym(RTLD_DEFAULT, "xpc_connection_enable_sim2host_4sim");
    if (!enable)
        return 77;
    bool passed = true;
    for (unsigned flags = 0; flags < 8; flags++)
        passed &= trial(enable, flags & 1, flags & 2, flags & 4);
    return passed ? 0 : 1;
}
