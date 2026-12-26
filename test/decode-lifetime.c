// SPDX-License-Identifier: GPL-3.0-or-later
// A failed decode must relinquish the temporary connection reference just as
// a successful delivery does. Use the two message formats from sim2host-roundtrip.c.
#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stdio.h>
#include <xpc/xpc.h>

extern void xpc_connection_enable_sim2host_4sim(xpc_connection_t connection);

static void finalized(void *context)
{
	dispatch_semaphore_signal(context);
}

int main(void)
{
	dispatch_queue_t queue = dispatch_queue_create("decode-lifetime", DISPATCH_QUEUE_SERIAL);
	dispatch_semaphore_t delivered = dispatch_semaphore_create(0);
	dispatch_semaphore_t released = dispatch_semaphore_create(0);
	xpc_connection_t listener = xpc_connection_create(NULL, queue);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
		if (xpc_get_type(event) != XPC_TYPE_CONNECTION)
			return;
		xpc_connection_t peer = (xpc_connection_t)event;
		xpc_connection_set_event_handler(peer, ^(xpc_object_t message) {});
		xpc_connection_resume(peer);

		// The client expects sim2host. Follow the ordinary message with a
		// matching one on the same channel so delivery also orders the test.
		xpc_object_t first = xpc_dictionary_create(NULL, NULL, 0);
		xpc_connection_send_message(peer, first);
		xpc_release(first);
		xpc_connection_enable_sim2host_4sim(peer);
		xpc_object_t second = xpc_dictionary_create(NULL, NULL, 0);
		xpc_dictionary_set_bool(second, "valid", true);
		xpc_connection_send_message(peer, second);
		xpc_release(second);
	});
	xpc_connection_resume(listener);

	xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
	xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
	xpc_release(endpoint);
	xpc_connection_set_target_queue(client, queue);
	xpc_connection_enable_sim2host_4sim(client);
	xpc_connection_set_context(client, released);
	xpc_connection_set_finalizer_f(client, finalized);
	__block int deliveries = 0;
	xpc_connection_set_event_handler(client, ^(xpc_object_t event) {
		if (xpc_get_type(event) == XPC_TYPE_DICTIONARY) {
			deliveries++;
			if (xpc_dictionary_get_bool(event, "valid"))
				dispatch_semaphore_signal(delivered);
		}
	});
	xpc_connection_resume(client);

	// The first send delivers the check-in to the anonymous listener.
	xpc_object_t start = xpc_dictionary_create(NULL, NULL, 0);
	xpc_connection_send_message(client, start);
	xpc_release(start);

	if (dispatch_semaphore_wait(delivered, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC))) {
		fprintf(stderr, "FAIL: no valid message after decode failure\n");
		return 1;
	}
	xpc_connection_cancel(client);
	xpc_release(client);
	xpc_connection_cancel(listener);
	xpc_release(listener);
	if (dispatch_semaphore_wait(released, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC))) {
		fprintf(stderr, "FAIL: client was not finalized after decode failure\n");
		return 1;
	}
	if (deliveries != 1) {
		fprintf(stderr, "FAIL: expected only the valid message, received %d\n", deliveries);
		return 1;
	}
	dispatch_release(delivered);
	dispatch_release(released);
	dispatch_release(queue);
	return 0;
}
