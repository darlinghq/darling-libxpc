/* Copyright (C) 2026 Lubos Dolezel */
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <stdio.h>
#include <unistd.h>
#include <xpc/xpc.h>

static mach_port_t (*copy_listener_port)(xpc_endpoint_t);

static xpc_connection_t connect_and_reply(xpc_endpoint_t endpoint, bool *replied)
{
    xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
    xpc_connection_set_event_handler(client, ^(xpc_object_t value) { (void)value; });
    xpc_connection_activate(client);
    xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0);
    xpc_object_t reply = xpc_connection_send_message_with_reply_sync(client, request);
    *replied = reply && xpc_get_type(reply) == XPC_TYPE_DICTIONARY;
    if (reply)
        xpc_release(reply);
    xpc_release(request);
    return client;
}

int main(void)
{
    alarm(9);
    setvbuf(stdout, NULL, _IOLBF, 0);
    copy_listener_port = dlsym(RTLD_DEFAULT, "xpc_endpoint_copy_listener_port_4sim");
    if (!copy_listener_port)
        return 2;
    xpc_connection_t listener = xpc_connection_create(NULL, NULL);
    xpc_connection_set_event_handler(listener, ^(xpc_object_t value) {
        if (xpc_get_type(value) != XPC_TYPE_CONNECTION)
            return;
        xpc_connection_t peer = (xpc_connection_t)value;
        xpc_connection_set_event_handler(peer, ^(xpc_object_t request) {
            if (xpc_get_type(request) != XPC_TYPE_DICTIONARY)
                return;
            xpc_object_t reply = xpc_dictionary_create_reply(request);
            xpc_connection_send_message(peer, reply);
            xpc_release(reply);
        });
        xpc_connection_activate(peer);
    });
    xpc_connection_activate(listener);
    xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
    mach_port_t listener_port = copy_listener_port(endpoint);
    if (!MACH_PORT_VALID(listener_port))
        return 2;
    bool replied = false;
    xpc_connection_t client = connect_and_reply(endpoint, &replied);
    if (!replied)
        return 1;
    xpc_endpoint_t from_client = xpc_endpoint_create(client);
    if (!from_client)
        return 1;
    mach_port_t port = copy_listener_port(from_client);
    bool same_listener = port == listener_port;
    if (MACH_PORT_VALID(port))
        mach_port_deallocate(mach_task_self(), port);
    mach_port_deallocate(mach_task_self(), listener_port);
    xpc_connection_cancel(client);
    xpc_release(client);

    replied = false;
    if (same_listener) {
        client = connect_and_reply(from_client, &replied);
        xpc_connection_cancel(client);
        xpc_release(client);
    }
    bool passed = same_listener && replied;
    printf("%s: client endpoint reaches the listener after the client disconnects\n",
           passed ? "PASS" : "FAIL");
    xpc_release(from_client);
    xpc_connection_cancel(listener);
    xpc_release(listener);
    xpc_release(endpoint);
    return passed ? 0 : 1;
}
