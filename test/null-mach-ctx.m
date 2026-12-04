// Plain-guest test for connection operations when mach_ctx is NULL or
// bootstrap lookup fails, and regression check for pre-resume sends.
#import <objc/NSObject.h>
#import <objc/runtime.h>
#include <Block.h>
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <pthread.h>
#include <xpc/xpc.h>
#include <stdio.h>
#include <unistd.h>

// declared here because include/xpc/connection.h omits it
void xpc_connection_send_barrier(xpc_connection_t connection, dispatch_block_t barrier);

static int failures;
#define CHECK(cond, ...) do { \
	if (!(cond)) { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); failures++; } \
} while (0)

static char reply_queue_key;
static char target_queue_key;

@interface ReplyCanary : NSObject { @public volatile int* dealloc_count; }
@end
@implementation ReplyCanary
- (void)dealloc {
	if (dealloc_count) __sync_fetch_and_add(dealloc_count, 1);
	[super dealloc];
}
@end

static void finalizer_cb(void* ctx) { __sync_fetch_and_add((int*)ctx, 1); }

static int mach_port_count(void) {
	mach_port_name_array_t names = NULL;
	mach_msg_type_number_t names_count = 0, types_count = 0;
	mach_port_type_array_t types = NULL;
	if (mach_port_names(mach_task_self(), &names, &names_count, &types, &types_count) != KERN_SUCCESS) return -1;
	vm_deallocate(mach_task_self(), (vm_address_t)names, names_count * sizeof(*names));
	vm_deallocate(mach_task_self(), (vm_address_t)types, types_count * sizeof(*types));
	return (int)names_count;
}

static void check_invalid_reply(const char* label, xpc_connection_t conn, dispatch_queue_t replyq, dispatch_queue_t expected_queue, void* expected_key, void* forbidden_key) {
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	__block xpc_object_t got = NULL;
	__block int on_expected_queue = 0;
	__block int on_forbidden_queue = 0;
	volatile int canary_deallocs = 0;

	ReplyCanary* canary = [[ReplyCanary alloc] init];
	canary->dealloc_count = &canary_deallocs;
	xpc_object_t msg = xpc_dictionary_create(NULL, NULL, 0);
	xpc_dictionary_set_int64(msg, "k", 1);

	xpc_handler_t heap_handler = Block_copy(^(xpc_object_t reply) {
		(void)canary;
		got = reply;
		on_expected_queue = !expected_key || (dispatch_get_specific(expected_key) == expected_key);
		on_forbidden_queue = forbidden_key && (dispatch_get_specific(forbidden_key) == forbidden_key);
		dispatch_semaphore_signal(done);
	});
	[canary release];
	xpc_connection_send_message_with_reply(conn, msg, replyq, heap_handler);
	Block_release(heap_handler);
	xpc_release(msg);

	long timed_out = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC));
	CHECK(!timed_out, "%s: reply handler timed out", label);
	if (!timed_out) {
		CHECK(got == XPC_ERROR_CONNECTION_INVALID, "%s: expected XPC_ERROR_CONNECTION_INVALID, got %p", label, got);
		CHECK(on_expected_queue, "%s: reply handler did not run on expected queue", label);
		CHECK(!on_forbidden_queue, "%s: reply handler ran on the connection's target queue", label);
	}
	if (expected_queue) dispatch_sync(expected_queue, ^{});
	for (int i = 0; i < 200 && canary_deallocs == 0; i++) usleep(5000);
	CHECK(canary_deallocs == 1, "%s: reply block leaked captured object (deallocs=%d)", label, canary_deallocs);
	dispatch_release(done);
}

static void test_null_mach_ctx(void) {
	Class conn_cls = objc_lookUpClass("OS_xpc_connection");
	CHECK(conn_cls != Nil, "OS_xpc_connection class lookup failed");
	if (conn_cls == Nil) return;

	xpc_connection_t conn = (xpc_connection_t)[[conn_cls alloc] init];
	CHECK(conn != NULL, "OS_xpc_connection alloc/init returned NULL");
	if (!conn) return;

	// Verify initCommon: ran (remote credentials initialized to invalid, not 0).
	CHECK(xpc_connection_get_pid(conn) == -1, "null mach_ctx: expected pid -1, got %d", (int)xpc_connection_get_pid(conn));

	int finalized = 0;
	xpc_connection_set_context(conn, &finalized);
	xpc_connection_set_finalizer_f(conn, finalizer_cb);

	dispatch_queue_t targetq = dispatch_queue_create("null-mach-ctx.target", NULL);
	dispatch_queue_set_specific(targetq, &target_queue_key, &target_queue_key, NULL);
	dispatch_queue_t replyq = dispatch_queue_create("null-mach-ctx.reply", NULL);
	dispatch_queue_set_specific(replyq, &reply_queue_key, &reply_queue_key, NULL);

	xpc_connection_set_target_queue(conn, targetq);

	// Initial resume directly (suspension_count starts at 1) + suspend/resume after activation.
	xpc_connection_resume(conn);
	xpc_connection_suspend(conn);
	xpc_connection_resume(conn);

	// Also verify xpc_connection_activate and handler retain-cycle break on cancel for a bare connection.
	int finalized2 = 0;
	xpc_connection_t conn2 = (xpc_connection_t)[[conn_cls alloc] init];
	xpc_connection_set_context(conn2, &finalized2);
	xpc_connection_set_finalizer_f(conn2, finalizer_cb);
	xpc_connection_set_event_handler(conn2, ^(xpc_object_t event) {
		(void)conn2;
		(void)event;
	});
	xpc_connection_activate(conn2);
	xpc_connection_cancel(conn2);
	xpc_release(conn2);
	CHECK(finalized2 == 1, "null mach_ctx: cancel did not break handler retain cycle (finalized2=%d)", finalized2);

	xpc_object_t msg = xpc_dictionary_create(NULL, NULL, 0);
	xpc_connection_send_message(conn, msg);

	dispatch_semaphore_t barrier_sem = dispatch_semaphore_create(0);
	__block int barrier_on_target = 0;
	xpc_connection_send_barrier(conn, ^{
		barrier_on_target = (dispatch_get_specific(&target_queue_key) == &target_queue_key);
		dispatch_semaphore_signal(barrier_sem);
	});
	CHECK(dispatch_semaphore_wait(barrier_sem, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0,
		"null mach_ctx: send_barrier did not run");
	CHECK(barrier_on_target, "null mach_ctx: send_barrier did not run on target queue");

	check_invalid_reply("null mach_ctx explicit replyq", conn, replyq, replyq, &reply_queue_key, NULL);
	// like on macOS, a NULL replyq means the default global queue, not the connection's target queue
	check_invalid_reply("null mach_ctx NULL replyq", conn, NULL, NULL, NULL, &target_queue_key);

	// NULL handler must also not crash.
	xpc_connection_send_message_with_reply(conn, msg, replyq, NULL);

	xpc_object_t sync_reply = xpc_connection_send_message_with_reply_sync(conn, msg);
	CHECK(sync_reply == XPC_ERROR_CONNECTION_INVALID,
		"null mach_ctx sync reply: expected INVALID, got %p", sync_reply);

	// Concurrent set_target_queue vs send_barrier / send_message_with_reply with NULL replyq.
	dispatch_group_t grp = dispatch_group_create();
	dispatch_queue_t q_a = dispatch_queue_create("null-mach-ctx.race-a", NULL);
	dispatch_queue_t q_b = dispatch_queue_create("null-mach-ctx.race-b", NULL);
	dispatch_group_async(grp, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
		for (int i = 0; i < 200; i++) {
			dispatch_queue_t tmp = dispatch_queue_create("null-mach-ctx.ephemeral", NULL);
			xpc_connection_set_target_queue(conn, (i & 1) ? tmp : q_a);
			dispatch_release(tmp);
		}
		xpc_connection_set_target_queue(conn, q_b);
	});
	for (int i = 0; i < 100; i++) {
		dispatch_group_enter(grp);
		xpc_connection_send_barrier(conn, ^{ dispatch_group_leave(grp); });
		dispatch_group_enter(grp);
		xpc_connection_send_message_with_reply(conn, msg, NULL, ^(xpc_object_t reply) {
			(void)reply;
			dispatch_group_leave(grp);
		});
	}
	CHECK(dispatch_group_wait(grp, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)) == 0,
		"null mach_ctx: concurrent target_queue race timed out");
	dispatch_sync(q_a, ^{});
	dispatch_sync(q_b, ^{});
	dispatch_release(q_a);
	dispatch_release(q_b);
	dispatch_release(grp);

	xpc_connection_cancel(conn);
	xpc_release(msg);
	xpc_release(conn);
	CHECK(finalized == 1, "null mach_ctx: dealloc/finalizer did not run (finalized=%d)", finalized);
	dispatch_release(barrier_sem);
	dispatch_release(replyq);
	dispatch_release(targetq);
}

static void test_lookup_failed(void) {
	char name[160];
	snprintf(name, sizeof(name), "org.darlinghq.test.null-mach-ctx-missing.%ld", (long)getpid());

	dispatch_queue_t targetq = dispatch_queue_create("lookup-failed.target", NULL);
	dispatch_queue_set_specific(targetq, &target_queue_key, &target_queue_key, NULL);
	dispatch_queue_t replyq = dispatch_queue_create("lookup-failed.reply", NULL);
	dispatch_queue_set_specific(replyq, &reply_queue_key, &reply_queue_key, NULL);
	dispatch_semaphore_t invalid_sem = dispatch_semaphore_create(0);

	xpc_connection_t conn = xpc_connection_create_mach_service(name, targetq, 0);
	xpc_connection_set_event_handler(conn, ^(xpc_object_t event) {
		if (event == XPC_ERROR_CONNECTION_INVALID) dispatch_semaphore_signal(invalid_sem);
	});
	xpc_connection_resume(conn);
	CHECK(dispatch_semaphore_wait(invalid_sem, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0,
		"lookup_failed: did not receive INVALID event");

	xpc_object_t msg = xpc_dictionary_create(NULL, NULL, 0);
	xpc_connection_send_message(conn, msg);

	dispatch_semaphore_t barrier_sem = dispatch_semaphore_create(0);
	xpc_connection_send_barrier(conn, ^{ dispatch_semaphore_signal(barrier_sem); });
	CHECK(dispatch_semaphore_wait(barrier_sem, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0,
		"lookup_failed: send_barrier did not run");

	check_invalid_reply("lookup_failed explicit replyq", conn, replyq, replyq, &reply_queue_key, NULL);
	check_invalid_reply("lookup_failed NULL replyq", conn, NULL, NULL, NULL, &target_queue_key);
	xpc_connection_send_message_with_reply(conn, msg, replyq, NULL);

	xpc_object_t sync_reply = xpc_connection_send_message_with_reply_sync(conn, msg);
	CHECK(sync_reply == XPC_ERROR_CONNECTION_INVALID,
		"lookup_failed sync reply: expected INVALID, got %p", sync_reply);

	xpc_connection_suspend(conn);
	xpc_connection_resume(conn);
	xpc_connection_cancel(conn);
	xpc_release(msg);
	xpc_release(conn);
	dispatch_release(barrier_sem);
	dispatch_release(invalid_sem);
	dispatch_release(replyq);
	dispatch_release(targetq);
}

struct sync_send_ctx {
	xpc_connection_t conn;
	xpc_object_t reply;
};

static void* sync_send_thread(void* arg) {
	struct sync_send_ctx* ctx = (struct sync_send_ctx*)arg;
	xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
	xpc_dictionary_set_int64(m, "kind", 2);
	ctx->reply = xpc_connection_send_message_with_reply_sync(ctx->conn, m);
	xpc_release(m);
	return NULL;
}

static void test_pre_resume_sends(void) {
	// 1. Pre-resume sends on valid anonymous endpoint must succeed once resumed.
	dispatch_queue_t srvq = dispatch_queue_create("pre-resume.srv", NULL);
	dispatch_queue_t replyq = dispatch_queue_create("pre-resume.reply", NULL);
	dispatch_queue_set_specific(replyq, &reply_queue_key, &reply_queue_key, NULL);
	dispatch_semaphore_t oneway_sem = dispatch_semaphore_create(0);
	__block xpc_connection_t srv_peer = NULL;

	xpc_connection_t listener = xpc_connection_create(NULL, srvq);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
		if (xpc_get_type(event) != XPC_TYPE_CONNECTION) return;
		xpc_connection_t peer = (xpc_connection_t)event;
		srv_peer = xpc_retain(peer);
		xpc_connection_set_target_queue(peer, srvq);
		xpc_connection_set_event_handler(peer, ^(xpc_object_t req) {
			if (xpc_get_type(req) != XPC_TYPE_DICTIONARY) return;
			if (xpc_dictionary_get_bool(req, "oneway")) {
				dispatch_semaphore_signal(oneway_sem);
				return;
			}
			xpc_object_t r = xpc_dictionary_create_reply(req);
			xpc_dictionary_set_bool(r, "ok", true);
			xpc_connection_send_message(peer, r);
			xpc_release(r);
		});
		xpc_connection_resume(peer);
	});
	xpc_connection_resume(listener);

	xpc_endpoint_t ep = xpc_endpoint_create(listener);
	xpc_connection_t client = xpc_connection_create_from_endpoint(ep);
	xpc_release(ep);
	xpc_connection_set_event_handler(client, ^(xpc_object_t event) {});

	dispatch_semaphore_t replied = dispatch_semaphore_create(0);
	dispatch_semaphore_t barrier_sem = dispatch_semaphore_create(0);
	__block bool ok = false;

	xpc_object_t oneway = xpc_dictionary_create(NULL, NULL, 0);
	xpc_dictionary_set_bool(oneway, "oneway", true);
	xpc_connection_send_message(client, oneway);
	xpc_release(oneway);

	xpc_object_t msg = xpc_dictionary_create(NULL, NULL, 0);
	xpc_connection_send_message_with_reply(client, msg, replyq, ^(xpc_object_t reply) {
		if (xpc_get_type(reply) == XPC_TYPE_DICTIONARY) ok = xpc_dictionary_get_bool(reply, "ok");
		dispatch_semaphore_signal(replied);
	});
	xpc_connection_send_barrier(client, ^{ dispatch_semaphore_signal(barrier_sem); });
	xpc_release(msg);

	struct sync_send_ctx sync_ctx = { .conn = client, .reply = NULL };
	pthread_t th;
	CHECK(pthread_create(&th, NULL, sync_send_thread, &sync_ctx) == 0, "pthread_create failed");
	usleep(20000);

	xpc_connection_resume(client);

	CHECK(dispatch_semaphore_wait(oneway_sem, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0,
		"pre-resume valid endpoint: oneway message timed out");
	CHECK(dispatch_semaphore_wait(replied, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0,
		"pre-resume valid endpoint: reply timed out");
	CHECK(ok, "pre-resume valid endpoint: expected ok=true reply");
	CHECK(dispatch_semaphore_wait(barrier_sem, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0,
		"pre-resume valid endpoint: barrier did not run");

	pthread_join(th, NULL);
	CHECK(sync_ctx.reply && xpc_get_type(sync_ctx.reply) == XPC_TYPE_DICTIONARY &&
		xpc_dictionary_get_bool(sync_ctx.reply, "ok"),
		"pre-resume valid endpoint: sync reply did not return ok=true");
	if (sync_ctx.reply) xpc_release(sync_ctx.reply);

	xpc_connection_cancel(client);
	xpc_release(client);
	dispatch_sync(srvq, ^{
		if (srv_peer) {
			xpc_connection_cancel(srv_peer);
			xpc_release(srv_peer);
			srv_peer = NULL;
		}
	});
	xpc_connection_cancel(listener);
	xpc_release(listener);
	dispatch_sync(srvq, ^{});
	dispatch_release(oneway_sem);
	dispatch_release(replied);
	dispatch_release(barrier_sem);

	// 2. Batch of pre-resume sends on nonexistent Mach service must deliver INVALID and not leak Mach reply ports.
	char missing[160];
	snprintf(missing, sizeof(missing), "org.darlinghq.test.pre-resume-missing.%ld", (long)getpid());
	xpc_connection_t bad = xpc_connection_create_mach_service(missing, NULL, 0);
	xpc_connection_set_event_handler(bad, ^(xpc_object_t event) {});

	int ports_before = mach_port_count();
	dispatch_semaphore_t batch_sem = dispatch_semaphore_create(0);
	__block volatile int bad_replies = 0;
	xpc_object_t m2 = xpc_dictionary_create(NULL, NULL, 0);
	for (int i = 0; i < 100; i++) {
		xpc_connection_send_message_with_reply(bad, m2, replyq, ^(xpc_object_t reply) {
			if (reply != XPC_ERROR_CONNECTION_INVALID) __sync_fetch_and_add(&bad_replies, 1);
			dispatch_semaphore_signal(batch_sem);
		});
	}
	xpc_release(m2);

	xpc_connection_resume(bad);
	for (int i = 0; i < 100; i++) {
		CHECK(dispatch_semaphore_wait(batch_sem, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0,
			"pre-resume missing service batch reply %d timed out", i);
	}
	CHECK(bad_replies == 0, "pre-resume missing service: %d replies were not INVALID", bad_replies);
	dispatch_sync(replyq, ^{});
	int ports_after = mach_port_count();
	CHECK(ports_before >= 0 && ports_after <= ports_before + 4,
		"pre-resume missing service leaked Mach reply ports: before=%d after=%d", ports_before, ports_after);

	check_invalid_reply("post-resume missing service", bad, replyq, replyq, &reply_queue_key, NULL);

	xpc_connection_cancel(bad);
	xpc_release(bad);
	dispatch_release(batch_sem);
	dispatch_release(replyq);
	dispatch_release(srvq);
}

// A reply to a message sent with a NULL replyq is delivered on the default global queue, not on the
// connection's target queue (observed on macOS 10.14.4 and 26.7.3), also on a working connection.
static void test_null_replyq_default_queue(void) {
	dispatch_queue_t srvq = dispatch_queue_create("null-replyq.srv", NULL);
	dispatch_queue_t targetq = dispatch_queue_create("null-replyq.target", NULL);
	dispatch_queue_set_specific(targetq, &target_queue_key, &target_queue_key, NULL);

	xpc_connection_t listener = xpc_connection_create(NULL, srvq);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
		if (xpc_get_type(event) != XPC_TYPE_CONNECTION) return;
		xpc_connection_t peer = (xpc_connection_t)xpc_retain(event);
		xpc_connection_set_target_queue(peer, srvq);
		xpc_connection_set_event_handler(peer, ^(xpc_object_t req) {
			if (xpc_get_type(req) != XPC_TYPE_DICTIONARY) return;
			xpc_object_t reply = xpc_dictionary_create_reply(req);
			if (reply) {
				xpc_connection_send_message(peer, reply);
				xpc_release(reply);
			}
		});
		xpc_connection_resume(peer);
	});
	xpc_connection_resume(listener);

	xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
	xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
	xpc_release(endpoint);
	xpc_connection_set_event_handler(client, ^(xpc_object_t event) { (void)event; });
	xpc_connection_set_target_queue(client, targetq);
	xpc_connection_resume(client);

	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	__block int on_target = -1;
	__block int got_dictionary = 0;
	xpc_object_t msg = xpc_dictionary_create(NULL, NULL, 0);
	xpc_connection_send_message_with_reply(client, msg, NULL, ^(xpc_object_t reply) {
		got_dictionary = (xpc_get_type(reply) == XPC_TYPE_DICTIONARY);
		on_target = (dispatch_get_specific(&target_queue_key) == &target_queue_key);
		dispatch_semaphore_signal(done);
	});
	xpc_release(msg);
	CHECK(dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0,
		"null replyq: the reply handler was not called");
	CHECK(got_dictionary, "null replyq: expected a dictionary reply");
	CHECK(on_target == 0, "null replyq: the reply handler ran on the connection's target queue");

	xpc_connection_cancel(client);
	xpc_release(client);
	xpc_connection_cancel(listener);
	xpc_release(listener);
	dispatch_release(done);
	dispatch_release(targetq);
	dispatch_release(srvq);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	test_null_mach_ctx();
	test_lookup_failed();
	test_pre_resume_sends();
	test_null_replyq_default_queue();
	if (failures) {
		printf("FAIL: %d failure(s)\n", failures);
		return 1;
	}
	puts("PASS: null mach_ctx, lookup_failed, and pre-resume send checks passed");
	return 0;
}
