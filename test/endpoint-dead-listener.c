// Copyright (C) 2026 Darling contributors
//
// A connection made from an endpoint whose listener is gone is invalid: its event handler gets
// XPC_ERROR_CONNECTION_INVALID once, and so does every request. It makes no difference when the listener went away:
// before the endpoint arrived in a message, after that, after the connection was made, or while it is being resumed.
// The same calls give the same results on macOS 26.7.3 (arm64).
#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>
#include <xpc/xpc.h>

// public, but missing from <xpc/connection.h> here
void xpc_connection_send_barrier(xpc_connection_t connection, dispatch_block_t barrier);

static int failures;
#define CHECK(cond, ...) do { \
	bool ok = (cond); printf(ok ? "ok: " : "FAIL: "); printf(__VA_ARGS__); printf("\n"); if (!ok) failures++; \
} while (0)

struct events { int interrupted, invalid, other; };

static dispatch_queue_t queue;

static dispatch_time_t seconds(int count) {
	return dispatch_time(DISPATCH_TIME_NOW, count * NSEC_PER_SEC);
}

// a listener that answers every message
static xpc_connection_t new_listener(void) {
	xpc_connection_t listener = xpc_connection_create(NULL, queue);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
		if (xpc_get_type(peer) != XPC_TYPE_CONNECTION)
			return;
		xpc_connection_set_event_handler(peer, ^(xpc_object_t message) {
			if (xpc_get_type(message) != XPC_TYPE_DICTIONARY)
				return;
			xpc_object_t reply = xpc_dictionary_create_reply(message);
			xpc_object_t endpoint = xpc_dictionary_get_value(message, "endpoint");
			if (endpoint)
				xpc_dictionary_set_value(reply, "endpoint", endpoint);
			xpc_connection_send_message(xpc_dictionary_get_remote_connection(message), reply);
			xpc_release(reply);
		});
		xpc_connection_resume(peer);
	});
	xpc_connection_resume(listener);
	return listener;
}

static void end_listener(xpc_connection_t listener) {
	xpc_connection_cancel(listener);
	xpc_release(listener);
	usleep(300000);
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
	return client;
}

// the reply, an error, or NULL if nothing came
static xpc_object_t request(xpc_connection_t client, xpc_endpoint_t endpoint) {
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	__block xpc_object_t result = NULL;
	xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
	if (endpoint)
		xpc_dictionary_set_value(message, "endpoint", endpoint);
	xpc_connection_send_message_with_reply(client, message, NULL, ^(xpc_object_t reply) {
		result = xpc_retain(reply);
		dispatch_semaphore_signal(done);
	});
	xpc_release(message);
	dispatch_semaphore_wait(done, seconds(5));
	return result;
}

static void check_invalid(xpc_connection_t client, struct events *events, const char *when) {
	xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
	dispatch_semaphore_t sent = dispatch_semaphore_create(0);

	xpc_connection_resume(client);
	xpc_connection_send_message(client, message);
	xpc_connection_send_barrier(client, ^{ dispatch_semaphore_signal(sent); });
	CHECK(dispatch_semaphore_wait(sent, seconds(5)) == 0, "%s: a barrier runs", when);
	CHECK(request(client, NULL) == XPC_ERROR_CONNECTION_INVALID, "%s: a request is invalid", when);
	CHECK(xpc_connection_send_message_with_reply_sync(client, message) == XPC_ERROR_CONNECTION_INVALID, "%s: a synchronous request is invalid", when);
	usleep(200000);
	CHECK(events->invalid == 1 && !events->interrupted && !events->other, "%s: the handler gets one invalid event (%d invalid, %d interrupted, %d other)", when, events->invalid, events->interrupted, events->other);
	xpc_connection_cancel(client);
	xpc_release(client);
	xpc_release(message);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	alarm(28);
	queue = dispatch_queue_create("listener", NULL);
	static struct events carrying, arrival, later, made, race;

	// passes endpoints through a message
	xpc_connection_t carrier = new_listener();
	xpc_connection_t client = new_client(xpc_endpoint_create(carrier), &carrying);
	xpc_connection_resume(client);

	xpc_connection_t listener = new_listener();
	xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
	end_listener(listener);
	xpc_object_t reply = request(client, endpoint);
	endpoint = xpc_dictionary_get_value(reply, "endpoint");
	CHECK(endpoint && xpc_get_type(endpoint) == XPC_TYPE_ENDPOINT, "an endpoint arrives without its listener");
	check_invalid(new_client(endpoint, &arrival), &arrival, "ended before the endpoint arrived");

	listener = new_listener();
	reply = request(client, xpc_endpoint_create(listener));
	endpoint = xpc_dictionary_get_value(reply, "endpoint");
	end_listener(listener);
	check_invalid(new_client(endpoint, &later), &later, "ended after the endpoint arrived");

	listener = new_listener();
	xpc_connection_t early = new_client(xpc_endpoint_create(listener), &made);
	end_listener(listener);
	check_invalid(early, &made, "ended after the connection was made");

	int answered = 0, failed = 0, silent = 0;
	for (int i = 0; i < 300; i++) {
		listener = new_listener();
		reply = request(client, xpc_endpoint_create(listener));
		dispatch_async(dispatch_get_global_queue(0, 0), ^{ usleep(i % 30 * 10); xpc_connection_cancel(listener); });
		xpc_connection_t racer = new_client(xpc_dictionary_get_value(reply, "endpoint"), &race);
		xpc_connection_resume(racer);
		xpc_object_t result = request(racer, NULL);
		if (!result)
			silent++;
		else if (xpc_get_type(result) == XPC_TYPE_DICTIONARY)
			answered++;
		else
			failed++;
		xpc_connection_cancel(racer);
	}
	CHECK(!silent, "300 requests while the listener ends: %d answered, %d failed, %d without any reply", answered, failed, silent);

	printf(failures ? "FAIL: %d\n" : "PASS: endpoint-dead-listener\n", failures);
	return failures != 0;
}
