/* Copyright (C) 2026 Lubos Dolezel */
// SPDX-License-Identifier: GPL-3.0-or-later

#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <xpc/private.h>

#define CHECK(test) do { \
    if (!(test)) { \
        fprintf(stderr, "line %d: %s\n", __LINE__, #test); \
        exit(1); \
    } \
} while (0)

int main(void)
{
    mach_port_t task = mach_task_self();
    mach_port_t receiver = MACH_PORT_NULL, once = MACH_PORT_NULL;
    mach_msg_type_name_t kind = 0;
    CHECK(mach_port_allocate(task, MACH_PORT_RIGHT_RECEIVE, &receiver) == KERN_SUCCESS);
    CHECK(mach_port_extract_right(task, receiver, MACH_MSG_TYPE_MAKE_SEND_ONCE, &once, &kind) == KERN_SUCCESS);
    CHECK(kind == MACH_MSG_TYPE_PORT_SEND_ONCE);
    xpc_object_t request = _xpc_dictionary_create_reply_with_port(once);
    CHECK(request && xpc_dictionary_expects_reply(request));
    xpc_object_t reply = xpc_dictionary_create_reply(request);
    CHECK(reply && !xpc_dictionary_get_remote_connection(reply));
    CHECK(xpc_dictionary_create_reply(request) == NULL);
    xpc_release(request);
    xpc_dictionary_set_uint64(reply, "owned-result", 42);
    xpc_dictionary_send_reply(reply);
    CHECK(_xpc_dictionary_extract_reply_port(reply) == MACH_PORT_NULL);
    CHECK(xpc_pipe_routine_reply(reply) != 0);
    xpc_dictionary_send_reply(reply);
    xpc_release(reply);

    xpc_object_t received = NULL;
    CHECK(xpc_pipe_receive(receiver, &received, 0) == 0);
    CHECK(received && xpc_get_type(received) == XPC_TYPE_DICTIONARY);
    CHECK(xpc_dictionary_get_uint64(received, "owned-result") == 42);
    xpc_release(received);

    struct {
        mach_msg_header_t header;
        mach_msg_max_trailer_t trailer;
    } extra = {0};
    CHECK(mach_msg(&extra.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0,
        sizeof(extra), receiver, 100, MACH_PORT_NULL) == MACH_RCV_TIMED_OUT);
    CHECK(mach_port_destroy(task, receiver) == KERN_SUCCESS);
    puts("PASS one-shot reply through the ordinary XPC pipe transport");
    return 0;
}
