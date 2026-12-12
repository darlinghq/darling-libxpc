/* Copyright (C) 2026 Lubos Dolezel */
#include <dispatch/dispatch.h>
#include <mach/message.h>
#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>
#include <xpc/xpc.h>

extern void xpc_connection_get_audit_token(xpc_connection_t connection, audit_token_t *token);

int main(void)
{
    dispatch_queue_t queue = dispatch_queue_create("org.darling.probe.reply-audit-token", NULL);
    xpc_connection_t listener = xpc_connection_create(NULL, queue);
    if (!listener)
        return 2;

    xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
        if (xpc_get_type(event) != XPC_TYPE_CONNECTION)
            return;
        xpc_connection_t peer = (xpc_connection_t)event;
        xpc_connection_set_event_handler(peer, ^(xpc_object_t message) {
            if (xpc_get_type(message) != XPC_TYPE_DICTIONARY)
                return;
            xpc_object_t reply = xpc_dictionary_create_reply(message);
            if (reply) {
                xpc_dictionary_set_bool(reply, "responded", true);
                xpc_connection_send_message(peer, reply);
                xpc_release(reply);
            }
        });
        xpc_connection_activate(peer);
    });
    xpc_connection_activate(listener);

    xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
    if (!endpoint)
        return 3;
    xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
    xpc_release(endpoint);
    if (!client)
        return 3;
    xpc_connection_set_event_handler(client, ^(xpc_object_t event) { (void)event; });
    xpc_connection_activate(client);

    xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0);
    xpc_object_t reply = xpc_connection_send_message_with_reply_sync(client, request);
    xpc_release(request);
    if (!reply || xpc_get_type(reply) != XPC_TYPE_DICTIONARY ||
        !xpc_dictionary_get_bool(reply, "responded")) {
        fprintf(stderr, "No reply dictionary\n");
        return 4;
    }

    audit_token_t token = {0};
    xpc_connection_get_audit_token(client, &token);
    int matched = token.val[5] == (unsigned)getpid() && xpc_connection_get_pid(client) == getpid();
    printf("Synchronous reply records the authenticated sender PID=%d\n", matched);
    xpc_release(reply);
    xpc_connection_cancel(client);
    xpc_release(client);
    xpc_connection_cancel(listener);
    xpc_release(listener);
    dispatch_release(queue);
    return matched ? 0 : 5;
}
