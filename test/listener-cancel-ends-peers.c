// Copyright (C) 2026 Darling contributors
//
// Cancelling an anonymous listener also cancels the connections that it accepted: first its own handler gets
// XPC_ERROR_CONNECTION_INVALID, then those of the peers, and the clients are interrupted. Releasing the last reference
// ends the peers as well; releasing another reference does nothing. Not documented; observed on macOS 26.7.3 (arm64) with
// the same calls.
#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>
#include <xpc/xpc.h>

static int failures;
#define CHECK(cond, ...) do { \
	bool ok = (cond); printf(ok ? "ok: " : "FAIL: "); printf(__VA_ARGS__); printf("\n"); if (!ok) failures++; \
} while (0)

#define COUNT 3

static dispatch_queue_t queue;
static bool hold;
// what the handlers got, in the listener's own queue; a peer runs on it too
static int step, listenerEnded, accepted, peerEnded[COUNT];
static xpc_connection_t peers[COUNT];
static int interrupted, invalid;

static xpc_connection_t new_listener(void) {
	step = listenerEnded = accepted = interrupted = invalid = 0;
	for (int i = 0; i < COUNT; i++)
		peerEnded[i] = 0;
	xpc_connection_t listener = xpc_connection_create(NULL, queue);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t object) {
		if (object == XPC_ERROR_CONNECTION_INVALID)
			listenerEnded = ++step;
		if (xpc_get_type(object) != XPC_TYPE_CONNECTION)
			return;
		int index = accepted++;
		peers[index] = object;
		xpc_connection_set_target_queue(object, queue);
		xpc_connection_set_event_handler(object, ^(xpc_object_t message) {
			if (message == XPC_ERROR_CONNECTION_INVALID)
				peerEnded[index] = ++step;
			if (xpc_get_type(message) != XPC_TYPE_DICTIONARY)
				return;
			if (hold) {
				// kept until the program ends, so that only the end of the connection ends the request
				xpc_retain(message);
				return;
			}
			xpc_object_t reply = xpc_dictionary_create_reply(message);
			xpc_connection_send_message(xpc_dictionary_get_remote_connection(message), reply);
			xpc_release(reply);
		});
		xpc_connection_resume(object);
	});
	xpc_connection_resume(listener);
	return listener;
}

static xpc_connection_t new_client(xpc_endpoint_t endpoint) {
	xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
	xpc_connection_set_event_handler(client, ^(xpc_object_t event) {
		if (event == XPC_ERROR_CONNECTION_INTERRUPTED)
			__sync_add_and_fetch(&interrupted, 1);
		else if (event == XPC_ERROR_CONNECTION_INVALID)
			__sync_add_and_fetch(&invalid, 1);
	});
	xpc_connection_resume(client);
	return client;
}

static bool answered(xpc_connection_t client) {
	xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
	xpc_object_t reply = xpc_connection_send_message_with_reply_sync(client, message);
	xpc_release(message);
	return xpc_get_type(reply) == XPC_TYPE_DICTIONARY;
}

static int ended(void) {
	__block int count = 0;
	dispatch_sync(queue, ^{
		for (int i = 0; i < COUNT; i++)
			count += peerEnded[i] != 0;
	});
	return count;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	alarm(60);
	queue = dispatch_queue_create("listener", NULL);
	xpc_connection_t clients[COUNT];

	xpc_connection_t listener = new_listener();
	xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
	bool all = true;
	for (int i = 0; i < COUNT; i++)
		all = answered(clients[i] = new_client(endpoint)) && all;
	CHECK(all && accepted == COUNT, "%d clients are connected", accepted);
	dispatch_sync(queue, ^{ xpc_connection_suspend(peers[2]); });
	xpc_connection_cancel(listener);
	usleep(500000);
	CHECK(ended() == 2 && listenerEnded == 1 && peerEnded[0] > 1 && peerEnded[1] > 1, "cancelling the listener ends the listener, then its peers (%d ended)", ended());
	CHECK(interrupted == 2 && !invalid, "their clients are interrupted (%d, %d invalid)", interrupted, invalid);
	xpc_connection_resume(peers[2]);
	usleep(500000);
	CHECK(peerEnded[2] == 4 && interrupted == 3, "a suspended peer ends when it is resumed");
	CHECK(!answered(clients[0]), "there is no listener to connect to again");

	listener = new_listener();
	endpoint = xpc_endpoint_create(listener);
	hold = true;
	xpc_connection_t client = new_client(endpoint);
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	__block xpc_object_t result = NULL;
	xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
	xpc_connection_send_message_with_reply(client, message, NULL, ^(xpc_object_t reply) {
		result = xpc_retain(reply);
		dispatch_semaphore_signal(done);
	});
	usleep(300000);
	xpc_connection_cancel(listener);
	dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC));
	CHECK(result == XPC_ERROR_CONNECTION_INTERRUPTED, "a request that waits for a peer is interrupted");
	usleep(300000);
	hold = false;

	listener = new_listener();
	endpoint = xpc_endpoint_create(listener);
	client = new_client(endpoint);
	CHECK(answered(client), "a client is connected");
	xpc_retain(listener);
	xpc_release(listener);
	usleep(300000);
	CHECK(ended() == 0 && answered(client), "it stays connected while a reference to the listener is left");
	xpc_release(listener);
	usleep(500000);
	CHECK(ended() == 1 && interrupted == 1, "releasing the last one ends the peer");

	printf(failures ? "FAIL: %d\n" : "PASS: listener-cancel-ends-peers\n", failures);
	return failures != 0;
}
