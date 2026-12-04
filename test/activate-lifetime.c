// Plain-guest regression test for xpc_connection_activate / xpc_connection_resume
// lifetime against concurrent event delivery and cancellation.
#include <dispatch/dispatch.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>
#include <xpc/xpc.h>

static int failures;
#define CHECK(cond, ...) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL: " __VA_ARGS__); \
		fprintf(stderr, "\n"); \
		failures++; \
	} \
} while (0)

static void run_nonexistent_stress(const char *tag, int iters, int use_resume,
                                   int cancel_in_handler, int release_in_handler,
                                   int release_after_start) {
	dispatch_queue_t q = dispatch_queue_create("activate-lifetime.stress", DISPATCH_QUEUE_CONCURRENT);
	dispatch_group_t grp = dispatch_group_create();
	__block atomic_int invalid_count = 0;

	for (int i = 0; i < iters; i++) {
		char name[128];
		snprintf(name, sizeof(name), "org.darlinghq.test.activate.%s.%d.%d", tag, (int)getpid(), i);
		xpc_connection_t conn = xpc_connection_create_mach_service(name, q, 0);
		if (!conn) {
			CHECK(0, "%s: xpc_connection_create_mach_service returned NULL", tag);
			break;
		}
		dispatch_group_enter(grp);
		xpc_connection_set_event_handler(conn, ^(xpc_object_t event) {
			if (event == XPC_ERROR_CONNECTION_INVALID) {
				atomic_fetch_add(&invalid_count, 1);
				if (cancel_in_handler) {
					xpc_connection_cancel(conn);
				}
				if (release_in_handler) {
					xpc_release(conn);
				}
				dispatch_group_leave(grp);
			}
		});
		if (use_resume) {
			xpc_connection_resume(conn);
		} else {
			xpc_connection_activate(conn);
		}
		if (release_after_start) {
			xpc_release(conn);
		}
	}

	long timed_out = dispatch_group_wait(grp, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC));
	CHECK(!timed_out, "%s: timed out waiting for invalid events", tag);
	CHECK(atomic_load(&invalid_count) == iters, "%s: expected %d invalid events, got %d",
	      tag, iters, atomic_load(&invalid_count));
	dispatch_release(grp);
	dispatch_release(q);
}

// Server peer whose sole external reference is held by the listener calls
// xpc_connection_cancel from its INVALID handler after listener cancellation
// has already released the external reference.
static void test_server_peer_cancel_after_xref_dispose(void) {
	dispatch_queue_t q = dispatch_queue_create("activate-lifetime.server-peer", DISPATCH_QUEUE_SERIAL);
	dispatch_semaphore_t peer_invalid = dispatch_semaphore_create(0);
	__block atomic_int peer_invalid_count = 0;

	xpc_connection_t listener = xpc_connection_create(NULL, q);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t obj) {
		if (xpc_get_type(obj) != XPC_TYPE_CONNECTION) {
			return;
		}
		xpc_connection_t peer = (xpc_connection_t)obj;
		xpc_connection_set_target_queue(peer, q);
		xpc_connection_set_event_handler(peer, ^(xpc_object_t event) {
			if (xpc_get_type(event) == XPC_TYPE_DICTIONARY) {
				xpc_object_t reply = xpc_dictionary_create_reply(event);
				xpc_connection_send_message(peer, reply);
				xpc_release(reply);
			} else if (event == XPC_ERROR_CONNECTION_INVALID) {
				atomic_fetch_add(&peer_invalid_count, 1);
				xpc_connection_cancel(peer);
				dispatch_semaphore_signal(peer_invalid);
			}
		});
		xpc_connection_activate(peer);
	});
	xpc_connection_activate(listener);

	xpc_endpoint_t ep = xpc_endpoint_create(listener);
	xpc_connection_t client = xpc_connection_create_from_endpoint(ep);
	xpc_release(ep);
	xpc_connection_set_event_handler(client, ^(xpc_object_t event) {
		(void)event;
	});
	xpc_connection_activate(client);

	xpc_object_t msg = xpc_dictionary_create(NULL, NULL, 0);
	xpc_object_t reply = xpc_connection_send_message_with_reply_sync(client, msg);
	CHECK(xpc_get_type(reply) == XPC_TYPE_DICTIONARY, "server peer round trip failed");
	xpc_release(reply);
	xpc_release(msg);

	xpc_connection_cancel(client);
	xpc_release(client);

	long timed_out = dispatch_semaphore_wait(peer_invalid, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
	CHECK(!timed_out, "server peer timed out waiting for INVALID");
	dispatch_sync(q, ^{});
	CHECK(atomic_load(&peer_invalid_count) == 1, "server peer: expected 1 invalid event, got %d",
	      atomic_load(&peer_invalid_count));

	xpc_connection_cancel(listener);
	xpc_release(listener);
	dispatch_sync(q, ^{});
	dispatch_release(peer_invalid);
	dispatch_release(q);
}

// Concurrent xpc_connection_activate from two threads while the event handler
// cancels and releases the connection.
static void test_concurrent_activate_stress(void) {
	enum { ITERS = 500 };
	dispatch_queue_t target_q = dispatch_queue_create("activate-lifetime.concurrent.target", DISPATCH_QUEUE_CONCURRENT);
	dispatch_queue_t work_q = dispatch_queue_create("activate-lifetime.concurrent.work", DISPATCH_QUEUE_CONCURRENT);
	dispatch_group_t grp = dispatch_group_create();
	__block atomic_int invalid_count = 0;

	for (int i = 0; i < ITERS; i++) {
		char name[128];
		snprintf(name, sizeof(name), "org.darlinghq.test.activate.conc.%d.%d", (int)getpid(), i);
		xpc_connection_t conn = xpc_connection_create_mach_service(name, target_q, 0);
		if (!conn) {
			CHECK(0, "xpc_connection_create_mach_service returned NULL");
			break;
		}
		// Extra retain for the two concurrent activator calls; the handler releases the third.
		xpc_retain(conn);
		xpc_retain(conn);
		dispatch_group_enter(grp);
		xpc_connection_set_event_handler(conn, ^(xpc_object_t event) {
			if (event == XPC_ERROR_CONNECTION_INVALID) {
				atomic_fetch_add(&invalid_count, 1);
				xpc_connection_cancel(conn);
				xpc_release(conn);
				dispatch_group_leave(grp);
			}
		});
		dispatch_group_async(grp, work_q, ^{
			xpc_connection_activate(conn);
			xpc_release(conn);
		});
		dispatch_group_async(grp, work_q, ^{
			xpc_connection_activate(conn);
			xpc_release(conn);
		});
	}

	long timed_out = dispatch_group_wait(grp, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC));
	CHECK(!timed_out, "timed out waiting for concurrent activate stress");
	CHECK(atomic_load(&invalid_count) == ITERS, "concurrent: expected %d invalid events, got %d",
	      ITERS, atomic_load(&invalid_count));
	dispatch_release(grp);
	dispatch_release(work_q);
	dispatch_release(target_q);
}

// Concurrent suspend -> (activate || cancel) -> balancing resume.
static void test_concurrent_suspend_activate_cancel_stress(void) {
	enum { ITERS = 500 };
	dispatch_queue_t target_q = dispatch_queue_create("activate-lifetime.sac.target", DISPATCH_QUEUE_CONCURRENT);
	dispatch_queue_t work_q = dispatch_queue_create("activate-lifetime.sac.work", DISPATCH_QUEUE_CONCURRENT);
	dispatch_group_t grp = dispatch_group_create();
	__block atomic_int invalid_count = 0;

	for (int i = 0; i < ITERS; i++) {
		char name[128];
		snprintf(name, sizeof(name), "org.darlinghq.test.activate.sac.%d.%d", (int)getpid(), i);
		xpc_connection_t conn = xpc_connection_create_mach_service(name, target_q, 0);
		if (!conn) {
			CHECK(0, "xpc_connection_create_mach_service returned NULL");
			break;
		}
		dispatch_group_enter(grp);
		xpc_connection_set_event_handler(conn, ^(xpc_object_t event) {
			if (event == XPC_ERROR_CONNECTION_INVALID) {
				atomic_fetch_add(&invalid_count, 1);
				dispatch_group_leave(grp);
			}
		});
		xpc_connection_suspend(conn);

		dispatch_group_t step = dispatch_group_create();
		dispatch_group_async(step, work_q, ^{
			xpc_connection_activate(conn);
		});
		dispatch_group_async(step, work_q, ^{
			xpc_connection_cancel(conn);
		});
		dispatch_group_wait(step, DISPATCH_TIME_FOREVER);
		dispatch_release(step);

		xpc_connection_resume(conn);
		xpc_release(conn);
	}

	long timed_out = dispatch_group_wait(grp, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC));
	CHECK(!timed_out, "timed out waiting for suspend/activate/cancel stress");
	CHECK(atomic_load(&invalid_count) == ITERS, "suspend/activate/cancel: expected %d invalid events, got %d",
	      ITERS, atomic_load(&invalid_count));
	dispatch_release(grp);
	dispatch_release(work_q);
	dispatch_release(target_q);
}

// NULL / non-connection inputs and pre-canceled / pre-suspended activation.
static void test_edge_cases(void) {
	xpc_connection_activate(NULL);
	xpc_connection_resume(NULL);
	xpc_connection_suspend(NULL);
	xpc_connection_cancel(NULL);
	xpc_object_t dict = xpc_dictionary_create(NULL, NULL, 0);
	xpc_connection_activate((xpc_connection_t)dict);
	xpc_connection_resume((xpc_connection_t)dict);
	xpc_connection_suspend((xpc_connection_t)dict);
	xpc_connection_cancel((xpc_connection_t)dict);
	xpc_release(dict);

	// Pre-canceled before activate: must deliver INVALID once and not abort.
	dispatch_queue_t q = dispatch_queue_create("activate-lifetime.edge", DISPATCH_QUEUE_SERIAL);
	{
		dispatch_semaphore_t sem = dispatch_semaphore_create(0);
		__block int invalid_events = 0;
		xpc_connection_t conn = xpc_connection_create_mach_service(
			"org.darlinghq.test.activate.precancel", q, 0);
		xpc_connection_set_event_handler(conn, ^(xpc_object_t event) {
			if (event == XPC_ERROR_CONNECTION_INVALID) {
				invalid_events++;
				dispatch_semaphore_signal(sem);
			}
		});
		xpc_connection_cancel(conn);
		xpc_connection_activate(conn);
		xpc_connection_activate(conn);
		long timed_out = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
		CHECK(!timed_out, "pre-canceled activate: timed out waiting for INVALID");
		dispatch_sync(q, ^{});
		CHECK(invalid_events == 1, "pre-canceled activate: expected 1 invalid event, got %d", invalid_events);
		xpc_release(conn);
		dispatch_release(sem);
	}

	// Pre-suspended before activate on nonexistent service, then canceled before resume:
	// INVALID must stay held until the matching xpc_connection_resume.
	{
		dispatch_semaphore_t sem = dispatch_semaphore_create(0);
		__block atomic_int invalid_events = 0;
		xpc_connection_t conn = xpc_connection_create_mach_service(
			"org.darlinghq.test.activate.presuspend", q, 0);
		xpc_connection_set_event_handler(conn, ^(xpc_object_t event) {
			if (event == XPC_ERROR_CONNECTION_INVALID) {
				atomic_fetch_add(&invalid_events, 1);
				dispatch_semaphore_signal(sem);
			}
		});
		xpc_connection_suspend(conn);
		xpc_connection_activate(conn);
		xpc_connection_cancel(conn);
		usleep(100000);
		CHECK(atomic_load(&invalid_events) == 0,
		      "pre-suspended activate delivered %d events before resume", atomic_load(&invalid_events));
		xpc_connection_resume(conn);
		long timed_out = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
		CHECK(!timed_out, "pre-suspended activate: timed out after resume");
		dispatch_sync(q, ^{});
		CHECK(atomic_load(&invalid_events) == 1,
		      "pre-suspended activate: expected 1 invalid event after resume, got %d",
		      atomic_load(&invalid_events));
		xpc_release(conn);
		dispatch_release(sem);
	}

	dispatch_release(q);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	run_nonexistent_stress("cr", 2000, 0, 1, 1, 0);
	run_nonexistent_stress("ro", 500, 0, 0, 1, 0);
	run_nonexistent_stress("ff", 500, 0, 1, 0, 1);
	test_server_peer_cancel_after_xref_dispose();
	test_concurrent_activate_stress();
	test_concurrent_suspend_activate_cancel_stress();
	run_nonexistent_stress("res", 500, 1, 0, 1, 0);
	test_edge_cases();
	if (failures == 0) {
		puts("PASS: activate-lifetime");
	}
	return failures != 0;
}
