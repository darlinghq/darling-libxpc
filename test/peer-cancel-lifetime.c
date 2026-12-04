// A listener's peer connections, not retained by the program, each get exactly one end-of-connection error
// when the client side goes away, and the peer object survives until a block scheduled from that callback runs.
#include <xpc/xpc.h>
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define N 300

int main(void)
{
	__block int invalid = 0, later = 0, peers = 0;
	dispatch_queue_t q = dispatch_queue_create("peer-cancel", DISPATCH_QUEUE_SERIAL);

	xpc_connection_t listener = xpc_connection_create(NULL, q);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
		if (xpc_get_type(peer) != XPC_TYPE_CONNECTION)
			return;
		__sync_fetch_and_add(&peers, 1);
		xpc_connection_set_event_handler(peer, ^(xpc_object_t event) {
			if (event == XPC_ERROR_CONNECTION_INVALID || event == XPC_ERROR_CONNECTION_INTERRUPTED) {
				__sync_fetch_and_add(&invalid, 1);
				
				dispatch_async(q, ^{
					usleep(2000);

					__sync_fetch_and_add(&later, 1);
				});
			}
		});
		xpc_connection_resume(peer);
	});
	xpc_connection_resume(listener);
	xpc_endpoint_t endpoint = xpc_endpoint_create(listener);

	for (int i = 0; i < N; i++) {
		xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
		xpc_connection_set_event_handler(client, ^(xpc_object_t e) {});
		xpc_connection_resume(client);
		xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
		xpc_connection_send_message(client, m);
		xpc_release(m);
		usleep(1000);
		xpc_connection_cancel(client);
		xpc_release(client);
	}
	// wait until every peer that connected has reported (a client that cancels at once may never connect)
	for (int i = 0; i < 300 && !(peers > 0 && later == peers && invalid == peers); i++)
		usleep(100000);
	usleep(200000);
	int failures = 0;
	if (peers == 0) { printf("FAIL: no peer connected\n"); failures++; }
	else if (invalid != peers || later != peers) { printf("FAIL: %d peers connected, %d reported the end of their connection, %d later blocks ran\n", peers, invalid, later); failures++; }
	if (!failures) printf("PASS\n");
	return failures != 0;
}
