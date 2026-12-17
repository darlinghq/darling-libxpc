/* Copyright (C) 2026 Lubos Dolezel */
// SPDX-License-Identifier: GPL-3.0-or-later

#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <xpc/private.h>

#if defined(__XPC_BUILDING_XPC__) && __XPC_BUILDING_XPC__
#include <xpc/connection.h>
#include <xpc/endpoint.h>
#endif

extern void xpc_connection_enable_sim2host_4sim(xpc_connection_t);

enum operation {
	send_marked_reply,
	handoff_block,
	handoff_function,
	ordinary_empty,
	handoff_empty,
	extract_request,
	extract_reply,
};

static int queue_key;
static const char* current_case;

#define CHECK(test) do { \
	if (!(test)) { \
		fprintf(stderr, "FAIL %s at line %d: %s\n", current_case, __LINE__, #test); \
		exit(1); \
	} \
} while (0)

static void send_reply(xpc_object_t request)
{
	xpc_object_t reply = xpc_dictionary_create_reply(request);
	CHECK(reply);
	CHECK(xpc_dictionary_create_reply(request) == NULL);
	xpc_dictionary_set_uint64(reply, "owned-result", 42);
	xpc_dictionary_send_reply(reply);
	CHECK(_xpc_dictionary_extract_reply_port(reply) == MACH_PORT_NULL);
	xpc_dictionary_send_reply(reply);
	xpc_release(reply);
}

static void send_deferred_reply(void* borrowed_request)
{
	xpc_object_t request = borrowed_request;
	CHECK(dispatch_get_specific(&queue_key) == &queue_key);
	CHECK(xpc_dictionary_expects_reply(request));
	send_reply(request);
}

static void extract_and_release(xpc_object_t dictionary)
{
	mach_port_t port = _xpc_dictionary_extract_reply_port(dictionary);
	mach_port_urefs_t refs = 0;
	CHECK(MACH_PORT_VALID(port));
	CHECK(mach_port_get_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND_ONCE, &refs) == KERN_SUCCESS);
	CHECK(refs == 1);
	CHECK(_xpc_dictionary_extract_reply_port(dictionary) == MACH_PORT_NULL);
	CHECK(mach_port_deallocate(mach_task_self(), port) == KERN_SUCCESS);
}

static void handle_request(xpc_object_t request, enum operation operation, dispatch_queue_t deferred_queue)
{
	CHECK(xpc_dictionary_expects_reply(request));
	switch (operation) {
	case send_marked_reply:
		send_reply(request);
		break;
	case handoff_block:
		xpc_dictionary_handoff_reply(request, deferred_queue, ^{
			send_deferred_reply(request);
		});
		break;
	case handoff_function:
		xpc_dictionary_handoff_reply_f(request, deferred_queue, request, send_deferred_reply);
		break;
	case ordinary_empty:
		break;
	case handoff_empty:
		xpc_dictionary_handoff_reply(request, deferred_queue, ^{
			CHECK(dispatch_get_specific(&queue_key) == &queue_key);
		});
		break;
	case extract_request:
		extract_and_release(request);
		CHECK(!xpc_dictionary_expects_reply(request));
		CHECK(xpc_dictionary_create_reply(request) == NULL);
		break;
	case extract_reply: {
		xpc_object_t reply = xpc_dictionary_create_reply(request);
		CHECK(reply);
		extract_and_release(reply);
		xpc_release(reply);
		break;
	}
	}
}

static void run_case(enum operation operation, const char* name)
{
	current_case = name;
	bool deferred = operation == handoff_block || operation == handoff_function || operation == handoff_empty;
	bool expects_value = operation == send_marked_reply || operation == handoff_block || operation == handoff_function;
	bool marked = operation == send_marked_reply;
	dispatch_queue_t listen_queue = dispatch_queue_create("owned.xpc.listen", DISPATCH_QUEUE_SERIAL);
	dispatch_queue_t peer_queue = dispatch_queue_create("owned.xpc.peer", DISPATCH_QUEUE_SERIAL);
	dispatch_queue_t deferred_queue = dispatch_queue_create("owned.xpc.deferred", DISPATCH_QUEUE_SERIAL);
	dispatch_queue_t result_queue = dispatch_queue_create("owned.xpc.result", DISPATCH_QUEUE_SERIAL);
	dispatch_queue_set_specific(deferred_queue, &queue_key, &queue_key, NULL);
	if (deferred)
		dispatch_suspend(deferred_queue);
	dispatch_semaphore_t handled = dispatch_semaphore_create(0);
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	xpc_connection_t listener = xpc_connection_create(NULL, listen_queue);
	CHECK(listener);
	if (marked)
		xpc_connection_enable_sim2host_4sim(listener);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
		if (xpc_get_type(event) != XPC_TYPE_CONNECTION)
			return;
		xpc_connection_t peer = (xpc_connection_t)event;
		xpc_connection_set_target_queue(peer, peer_queue);
		xpc_connection_set_event_handler(peer, ^(xpc_object_t request) {
			if (xpc_get_type(request) != XPC_TYPE_DICTIONARY)
				return;
			handle_request(request, operation, deferred_queue);
			dispatch_semaphore_signal(handled);
		});
		xpc_connection_resume(peer);
	});
	xpc_connection_resume(listener);

	xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
	CHECK(endpoint);
	xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
	CHECK(client);
	if (marked)
		xpc_connection_enable_sim2host_4sim(client);
	xpc_connection_set_event_handler(client, ^(xpc_object_t event) {
		CHECK(xpc_get_type(event) != XPC_TYPE_DICTIONARY);
	});
	xpc_connection_resume(client);
	xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0);
	CHECK(request);
	xpc_connection_send_message_with_reply(client, request, result_queue, ^(xpc_object_t result) {
		if (expects_value) {
			CHECK(xpc_get_type(result) == XPC_TYPE_DICTIONARY);
			CHECK(xpc_dictionary_get_uint64(result, "owned-result") == 42);
		} else {
			CHECK(result == XPC_ERROR_CONNECTION_INTERRUPTED);
		}
		dispatch_semaphore_signal(done);
	});
	xpc_release(request);
	CHECK(dispatch_semaphore_wait(handled, dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_SEC)) == 0);
	dispatch_sync(peer_queue, ^{});
	if (deferred)
		dispatch_resume(deferred_queue);
	CHECK(dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_SEC)) == 0);
	dispatch_sync(deferred_queue, ^{});
	CHECK(dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC)) != 0);

	xpc_connection_cancel(client);
	xpc_connection_cancel(listener);
	xpc_release(client);
	xpc_release(endpoint);
	xpc_release(listener);
	dispatch_release(handled);
	dispatch_release(done);
	dispatch_release(result_queue);
	dispatch_release(deferred_queue);
	dispatch_release(peer_queue);
	dispatch_release(listen_queue);
	printf("PASS: %s\n", name);
}

int main(void)
{
	run_case(send_marked_reply, "one-shot reply over a marked connection");
	run_case(handoff_block, "block handoff to the requested queue");
	run_case(handoff_function, "function handoff retains the borrowed request");
	run_case(ordinary_empty, "ordinary unanswered request is interrupted");
	run_case(handoff_empty, "empty handoff is interrupted");
	run_case(extract_request, "send-once right extracted from the request");
	run_case(extract_reply, "send-once right extracted from the reply");
	return 0;
}
