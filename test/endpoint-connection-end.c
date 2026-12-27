// Copyright (C) 2026 Darling contributors
//
// How a connection made from the endpoint of an anonymous listener learns that the other end went away. Observed on
// macOS 26.7.3 (arm64) with the same calls:
//
// - the listener's side cancels its peer connection: XPC_ERROR_CONNECTION_INTERRUPTED, for the event handler and for the
//   requests that wait for a reply. The connection stays usable: the next message reaches the listener as a new peer;
// - the listener cancels a peer that it never resumed: the same;
// - the listener was cancelled: XPC_ERROR_CONNECTION_INVALID.
#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>
#include <xpc/xpc.h>

enum { ANSWER, HOLD, REFUSE };

static int failures;
#define CHECK(cond, ...) do { \
	bool ok = (cond); printf(ok ? "ok: " : "FAIL: "); printf(__VA_ARGS__); printf("\n"); if (!ok) failures++; \
} while (0)

static dispatch_queue_t queue;
static dispatch_semaphore_t held;
static int behavior;
static xpc_connection_t peer;

// what the event handler of a client got
struct events { int interrupted, invalid, other; };

static bool within(double seconds, bool (^met)(void)) {
	for (int i = 0; i < seconds * 100; i++) {
		if (met())
			return true;
		usleep(10000);
	}
	return met();
}

static xpc_connection_t new_listener(void) {
	xpc_connection_t listener = xpc_connection_create(NULL, queue);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t object) {
		if (xpc_get_type(object) != XPC_TYPE_CONNECTION)
			return;
		if (behavior == REFUSE) {
			xpc_connection_cancel(object);
			return;
		}
		xpc_connection_t accepted = xpc_retain(object);
		peer = accepted;
		xpc_connection_set_event_handler(accepted, ^(xpc_object_t message) {
			if (xpc_get_type(message) != XPC_TYPE_DICTIONARY)
				return;
			if (behavior == HOLD) {
				// kept until the program ends, so that only the end of the connection ends the request
				xpc_retain(message);
				dispatch_semaphore_signal(held);
				return;
			}
			xpc_object_t reply = xpc_dictionary_create_reply(message);
			xpc_connection_send_message(accepted, reply);
			xpc_release(reply);
		});
		xpc_connection_resume(accepted);
	});
	xpc_connection_resume(listener);
	return listener;
}

static xpc_connection_t new_client(xpc_endpoint_t endpoint, struct events *events) {
	xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
	xpc_connection_set_event_handler(client, ^(xpc_object_t event) {
		if (event == XPC_ERROR_CONNECTION_INTERRUPTED)
			events->interrupted++;
		else if (event == XPC_ERROR_CONNECTION_INVALID)
			events->invalid++;
		else
			events->other++;
	});
	xpc_connection_resume(client);
	return client;
}

// sends a request and runs the block, if any, while it waits; returns the reply, an error, or NULL if nothing came
static xpc_object_t request(xpc_connection_t client, dispatch_block_t meanwhile) {
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	__block xpc_object_t result = NULL;
	xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
	xpc_connection_send_message_with_reply(client, message, NULL, ^(xpc_object_t reply) {
		result = xpc_retain(reply);
		dispatch_semaphore_signal(done);
	});
	xpc_release(message);
	if (meanwhile)
		meanwhile();
	dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC));
	return result;
}

static bool answered(xpc_object_t reply) {
	return reply && xpc_get_type(reply) == XPC_TYPE_DICTIONARY;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	alarm(60);
	queue = dispatch_queue_create("listener", NULL);
	held = dispatch_semaphore_create(0);
	static struct events first, waiting, refused, own, late;
	xpc_object_t reply;

	xpc_connection_t listener = new_listener();
	xpc_endpoint_t endpoint = xpc_endpoint_create(listener);

	xpc_connection_t client = new_client(endpoint, &first);
	CHECK(answered(request(client, NULL)), "a request is answered");
	for (int i = 1; i <= 3; i++) {
		xpc_connection_cancel(peer);
		CHECK(within(3, ^bool { return first.interrupted == i; }) && !first.invalid, "end %d of the peer interrupts the client (%d interrupted, %d invalid)", i, first.interrupted, first.invalid);
		CHECK(answered(request(client, NULL)), "the client connects again for the next request");
	}

	behavior = HOLD;
	client = new_client(endpoint, &waiting);
	reply = request(client, ^{ dispatch_semaphore_wait(held, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)); xpc_connection_cancel(peer); });
	CHECK(reply == XPC_ERROR_CONNECTION_INTERRUPTED, "a waiting request is interrupted");
	CHECK(within(3, ^bool { return waiting.interrupted == 1; }) && !waiting.invalid, "and so is its connection");

	dispatch_async(dispatch_get_global_queue(0, 0), ^{ dispatch_semaphore_wait(held, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)); xpc_connection_cancel(peer); });
	xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
	reply = xpc_connection_send_message_with_reply_sync(client, message);
	CHECK(reply == XPC_ERROR_CONNECTION_INTERRUPTED, "a waiting synchronous request is interrupted");

	client = new_client(endpoint, &own);
	reply = request(client, ^{ dispatch_semaphore_wait(held, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)); xpc_connection_cancel(client); });
	CHECK(reply == XPC_ERROR_CONNECTION_INVALID, "a request is invalid when its own connection is cancelled");
	CHECK(within(3, ^bool { return own.invalid == 1; }) && !own.interrupted, "and so is the connection");

	behavior = REFUSE;
	client = new_client(endpoint, &refused);
	CHECK(request(client, NULL) == XPC_ERROR_CONNECTION_INTERRUPTED, "a request to a listener that refuses the peer is interrupted");
	CHECK(within(3, ^bool { return refused.interrupted == 1; }) && !refused.invalid, "and so is the connection");
	behavior = ANSWER;
	CHECK(answered(request(client, NULL)), "the refused client can try again");

	xpc_connection_cancel(listener);
	usleep(300000);
	client = new_client(endpoint, &late);
	CHECK(request(client, NULL) == XPC_ERROR_CONNECTION_INVALID, "a request to a cancelled listener is invalid");
	CHECK(within(3, ^bool { return late.invalid == 1; }) && !late.interrupted, "and so is the connection");
	reply = xpc_connection_send_message_with_reply_sync(client, message);
	CHECK(reply == XPC_ERROR_CONNECTION_INVALID, "and every later request");

	printf(failures ? "FAIL: %d\n" : "PASS: endpoint-connection-end\n", failures);
	return failures != 0;
}
