// Plain-guest test: suspend -> activate -> resume on one connection must balance (the resume must not over-resume
// the connection's channel), and the connection must work afterwards. Runs on macOS as well.
#include <dispatch/dispatch.h>
#include <xpc/xpc.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, msg) do { if (cond) printf("PASS: %s\n", msg); else { printf("FAIL: %s\n", msg); failures++; } } while (0)

static volatile int replied;

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	dispatch_queue_t q = dispatch_queue_create("suspend-activate", NULL);

	xpc_connection_t listener = xpc_connection_create(NULL, q);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
		if (xpc_get_type(peer) != XPC_TYPE_CONNECTION)
			return;
		xpc_connection_set_event_handler((xpc_connection_t)peer, ^(xpc_object_t msg) {
			if (xpc_get_type(msg) != XPC_TYPE_DICTIONARY)
				return;
			xpc_object_t reply = xpc_dictionary_create_reply(msg);
			xpc_dictionary_set_string(reply, "answer", "pong");
			xpc_connection_send_message((xpc_connection_t)peer, reply);
			xpc_release(reply);
		});
		xpc_connection_resume((xpc_connection_t)peer);
	});
	xpc_connection_activate(listener);

	xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
	xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
	xpc_connection_set_event_handler(client, ^(xpc_object_t event) { (void)event; });

	xpc_connection_suspend(client);
	xpc_connection_activate(client);

	xpc_object_t msg = xpc_dictionary_create(NULL, NULL, 0);
	xpc_dictionary_set_string(msg, "q", "ping");
	xpc_connection_send_message_with_reply(client, msg, q, ^(xpc_object_t reply) {
		if (xpc_get_type(reply) == XPC_TYPE_DICTIONARY)
			replied = 1;
	});
	xpc_release(msg);

	xpc_connection_resume(client);
	for (int i = 0; i < 200 && !replied; i++)
		usleep(25000);
	CHECK(replied, "a round trip works after suspend, activate, resume");

	xpc_connection_cancel(client);
	xpc_connection_cancel(listener);
	usleep(200000);
	printf("%s\n", failures ? "FAIL" : "PASS");
	return failures != 0;
}
