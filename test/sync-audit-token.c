/* Copyright (C) 2026 Lubos Dolezel */
#include <dispatch/dispatch.h>
#include <mach/message.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <xpc/xpc.h>

// The in-tree build excludes these declarations from the XPC umbrella header.
#if defined(__XPC_BUILDING_XPC__) && __XPC_BUILDING_XPC__
#include <xpc/connection.h>
#include <xpc/endpoint.h>
#endif

extern void xpc_connection_get_audit_token(xpc_connection_t connection, audit_token_t *token);
extern void xpc_dictionary_get_audit_token(xpc_object_t dictionary, audit_token_t *token);
extern xpc_object_t xpc_connection_copy_entitlement_value(xpc_connection_t connection, const char* entitlement);
extern xpc_object_t xpc_copy_entitlement_for_token(const char* entitlement, audit_token_t* token);

// Run with "entitled" after signing with sync-audit-token-entitlements.plist.
int main(int argc, char** argv)
{
    bool entitled = argc == 2 && strcmp(argv[1], "entitled") == 0;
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
    audit_token_t syncReplyToken = {0};
    xpc_dictionary_get_audit_token(reply, &syncReplyToken);
    bool matched = token.val[5] == (unsigned)getpid() &&
        token.val[7] != 0 && xpc_connection_get_pid(client) == getpid();
    bool syncMatched = memcmp(&syncReplyToken, &token, sizeof(token)) == 0;

    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block bool asyncMatched = false;
    request = xpc_dictionary_create(NULL, NULL, 0);
    xpc_connection_send_message_with_reply(client, request, NULL, ^(xpc_object_t asyncReply) {
        if (xpc_get_type(asyncReply) == XPC_TYPE_DICTIONARY && xpc_dictionary_get_bool(asyncReply, "responded")) {
            audit_token_t asyncReplyToken = {0};
            xpc_dictionary_get_audit_token(asyncReply, &asyncReplyToken);
            asyncMatched = memcmp(&asyncReplyToken, &token, sizeof(token)) == 0;
        }
        dispatch_semaphore_signal(done);
    });
    xpc_release(request);
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC))) {
        fprintf(stderr, "No async reply within 10 seconds\n");
        return 4;
    }
    dispatch_release(done);

    const char* key = "com.apple.security.cs.allow-jit";
    xpc_object_t value = xpc_connection_copy_entitlement_value(client, key);
    xpc_object_t missing = xpc_connection_copy_entitlement_value(client, "org.darling.test.absent");
    audit_token_t wrongVersion = token;
    wrongVersion.val[7] ^= 0x80000000u;
    xpc_object_t wrong = xpc_copy_entitlement_for_token(key, &wrongVersion);
    bool correctValue = entitled
        ? value && xpc_get_type(value) == XPC_TYPE_BOOL && xpc_bool_get_value(value)
        : value == NULL;
    bool ok = matched && syncMatched && asyncMatched && correctValue && !missing && !wrong;
    printf("connection identity=%d sync reply token=%d async reply token=%d signed entitlement=%d missing key rejected=%d wrong version rejected=%d\n",
        matched, syncMatched, asyncMatched, correctValue, !missing, !wrong);
    if (value)
        xpc_release(value);
    if (missing)
        xpc_release(missing);
    if (wrong)
        xpc_release(wrong);
    xpc_release(reply);
    xpc_connection_cancel(client);
    xpc_release(client);
    xpc_connection_cancel(listener);
    xpc_release(listener);
    dispatch_release(queue);
    return ok ? 0 : 5;
}
