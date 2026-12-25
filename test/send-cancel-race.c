// Copyright (C) 2026 Lubos Dolezel
//
// Sends racing cancellation, on connections whose callers hold a reference the whole time (the documented contract).
// Public XPC/dispatch API only. Each worker thread loops until the time budget (argv[1] seconds, default 20) runs out
// over these scenarios, picked at random:
//   missing:  a service that does not exist; another thread cancels while this one sends with reply and without
//   cancel:   a live in-process peer; another thread cancels while this one has sends with reply in flight
//   dying:    the peer cancels or drops its handler retain on the first message, replying to none
//   release:  the reply handler drops the sender's retain (last reference once the caller releases)
//   listener: the listener is cancelled and released while clients connect, send with reply and cancel
// argv: [budget seconds] [seed] [scenario bit mask] [threads].
// Checked: no crash, every reply handler is called exactly once, every connection handler gets
// XPC_ERROR_CONNECTION_INVALID at most once and nothing after it.
#include <xpc/xpc.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static int THREADS = 6;
static unsigned scenario_mask = ~0u;
#define MAX_THREADS 16
enum { SC_MISSING, SC_CANCEL, SC_DYING, SC_RELEASE, SC_LISTENER, SC_COUNT };

static atomic_long scenario_runs[SC_COUNT];
static atomic_long sent_with_reply, replies, invalid_events, events_after_invalid, double_replies;
static dispatch_group_t pending;
static atomic_int wait_failed;
static struct timespec deadline;
static unsigned base_seed;

static int expired(void)
{
	if (atomic_load(&wait_failed)) {
		return 1;
	}
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return now.tv_sec > deadline.tv_sec || (now.tv_sec == deadline.tv_sec && now.tv_nsec >= deadline.tv_nsec);
}

// A connection event handler state: counts INVALID events and anything that arrives after one.
typedef struct { _Atomic int invalid; } conn_state_t;

static void note_event(conn_state_t *st, xpc_object_t ev)
{
	if (ev == XPC_ERROR_CONNECTION_INVALID) {
		atomic_fetch_add(&invalid_events, 1);
		if (atomic_exchange(&st->invalid, 1)) {
			atomic_fetch_add(&events_after_invalid, 1);
		}
	} else if (atomic_load(&st->invalid)) {
		atomic_fetch_add(&events_after_invalid, 1);
	}
}

// Sends one message with reply; the handler runs exactly once. If release_in_handler is set the handler drops a reference.
static void send_reply(xpc_connection_t c, dispatch_queue_t q, xpc_connection_t release_in_handler)
{
	xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
	xpc_dictionary_set_int64(m, "k", 1);
	atomic_fetch_add(&sent_with_reply, 1);
	dispatch_group_enter(pending);
	__block _Atomic int once = 0;
	xpc_connection_send_message_with_reply(c, m, q, ^(xpc_object_t r) {
		if (atomic_exchange(&once, 1)) {
			atomic_fetch_add(&double_replies, 1);
			return;
		}
		atomic_fetch_add(&replies, 1);
		if (release_in_handler) {
			xpc_release(release_in_handler);
		}
		dispatch_group_leave(pending);
	});
	xpc_release(m);
}

static void cancel_later(xpc_connection_t c, unsigned *seed)
{
	useconds_t us = rand_r(seed) % 400;
	xpc_retain(c);
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
		usleep(us);
		xpc_connection_cancel(c);
		xpc_release(c);
	});
}

// An in-process listener. peer_mode: 0 echoes every message, 1 never replies, 2 cancels the peer on the first message,
// 3 drops the handler's extra retain on the first message (the listener keeps its own retain until dealloc),
// 4 echoes and cancels the peer after the reply.
static xpc_connection_t make_listener(dispatch_queue_t q, int peer_mode)
{
	xpc_connection_t listener = xpc_connection_create(NULL, q);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
		if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) {
			return;
		}
		xpc_retain(peer);
		__block _Atomic int dropped = 0;
		conn_state_t *st = calloc(1, sizeof(*st));
		xpc_connection_set_target_queue(peer, q);
		xpc_connection_set_event_handler(peer, ^(xpc_object_t m) {
			note_event(st, m);
			if (m == XPC_ERROR_CONNECTION_INVALID) {
				if (!atomic_exchange(&dropped, 1)) {
					xpc_release(peer);
				}
				return;
			}
			if (xpc_get_type(m) != XPC_TYPE_DICTIONARY) {
				return;
			}
			if (peer_mode == 0 || peer_mode == 4) {
				xpc_object_t r = xpc_dictionary_create_reply(m);
				if (r) {
					xpc_connection_send_message(peer, r);
					xpc_release(r);
				}
			}
			if (peer_mode == 2 || peer_mode == 4) {
				xpc_connection_cancel(peer);
			} else if (peer_mode == 3 && !atomic_exchange(&dropped, 1)) {
				xpc_release(peer);
			}
		});
		xpc_connection_resume(peer);
	});
	xpc_connection_resume(listener);
	return listener;
}

static xpc_connection_t make_client(xpc_connection_t listener, dispatch_queue_t q, conn_state_t *st)
{
	xpc_endpoint_t ep = xpc_endpoint_create(listener);
	xpc_connection_t c = xpc_connection_create_from_endpoint(ep);
	xpc_release(ep);
	xpc_connection_set_target_queue(c, q);
	xpc_connection_set_event_handler(c, ^(xpc_object_t ev) { note_event(st, ev); });
	xpc_connection_resume(c);
	return c;
}

static void scenario_missing(unsigned *seed, int tid, int i, dispatch_queue_t q)
{
	char name[128];
	snprintf(name, sizeof(name), "org.darlinghq.libxpc-test.race.missing.%d.%d.%d", getpid(), tid, i);
	conn_state_t *st = calloc(1, sizeof(*st));
	xpc_connection_t c = xpc_connection_create_mach_service(name, q, 0);
	xpc_connection_set_event_handler(c, ^(xpc_object_t ev) { note_event(st, ev); });
	if (rand_r(seed) & 1) {
		cancel_later(c, seed);
	}
	xpc_connection_activate(c);
	int n = 1 + rand_r(seed) % 4;
	for (int k = 0; k < n; k++) {
		if (rand_r(seed) & 1) {
			send_reply(c, q, NULL);
		} else {
			xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
			xpc_connection_send_message(c, m);
			xpc_release(m);
		}
		if (rand_r(seed) % 4 == 0) {
			xpc_connection_cancel(c);
		}
	}
	xpc_release(c);
}

static void scenario_cancel(unsigned *seed, dispatch_queue_t q, int peer_mode)
{
	xpc_connection_t listener = make_listener(q, peer_mode);
	conn_state_t *st = calloc(1, sizeof(*st));
	xpc_connection_t c = make_client(listener, q, st);
	cancel_later(c, seed);
	int n = 1 + rand_r(seed) % 6;
	for (int k = 0; k < n; k++) {
		send_reply(c, rand_r(seed) & 1 ? q : NULL, NULL);
		if (rand_r(seed) % 3 == 0) {
			usleep(rand_r(seed) % 200);
		}
	}
	xpc_release(c);
	xpc_connection_cancel(listener);
	xpc_release(listener);
}

static void scenario_release(unsigned *seed, dispatch_queue_t q)
{
	xpc_connection_t listener = make_listener(q, rand_r(seed) & 1 ? 0 : 1);
	conn_state_t *st = calloc(1, sizeof(*st));
	xpc_connection_t c = make_client(listener, q, st);
	xpc_retain(c);
	// the reply handler owns this retain (dropping 2->1 if still inside send_reply, or 1->0 after our release)
	send_reply(c, q, c);
	if (rand_r(seed) & 1) {
		// the handler now holds the only reference
		xpc_release(c);
	} else {
		if (rand_r(seed) & 1) {
			xpc_connection_cancel(c);
		}
		send_reply(c, q, NULL);
		xpc_release(c);
	}
	xpc_connection_cancel(listener);
	xpc_release(listener);
}

static void scenario_listener(unsigned *seed, dispatch_queue_t q)
{
	xpc_connection_t listener = make_listener(q, rand_r(seed) % 5);
	xpc_connection_t clients[3];
	for (int k = 0; k < 3; k++) {
		conn_state_t *st = calloc(1, sizeof(conn_state_t));
		clients[k] = make_client(listener, q, st);
		send_reply(clients[k], q, NULL);
	}
	if (rand_r(seed) & 1) {
		usleep(rand_r(seed) % 300);
	}
	xpc_connection_cancel(listener);
	xpc_release(listener);
	for (int k = 0; k < 3; k++) {
		send_reply(clients[k], q, NULL);
		if (rand_r(seed) & 1) {
			xpc_connection_cancel(clients[k]);
		}
		xpc_release(clients[k]);
	}
}

typedef struct { int tid; } arg_t;

static void *worker(void *p)
{
	int tid = ((arg_t *)p)->tid;
	unsigned seed = base_seed ^ (tid * 7919);
	dispatch_queue_t serial = dispatch_queue_create("race.serial", NULL);
	dispatch_queue_t conc = dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0);
	for (int i = 0; !expired(); i++) {
		dispatch_queue_t q = rand_r(&seed) & 1 ? serial : conc;
		int sc = rand_r(&seed) % SC_COUNT;
		if (!(scenario_mask & (1u << sc))) {
			continue;
		}
		atomic_fetch_add(&scenario_runs[sc], 1);
		switch (sc) {
		case SC_MISSING: scenario_missing(&seed, tid, i, q); break;
		case SC_CANCEL: scenario_cancel(&seed, q, rand_r(&seed) & 1 ? 0 : 1); break;
		case SC_DYING: scenario_cancel(&seed, q, 2 + rand_r(&seed) % 3); break;
		case SC_RELEASE: scenario_release(&seed, q); break;
		case SC_LISTENER: scenario_listener(&seed, q); break;
		}
		if (i % 50 == 49) {
			if (dispatch_group_wait(pending, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC))) {
				atomic_store(&wait_failed, 1);
				break;
			}
		}
	}
	dispatch_release(serial);
	return NULL;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	int budget = argc > 1 ? atoi(argv[1]) : 20;
	if (budget <= 0) {
		fprintf(stderr, "invalid budget: %d\n", budget);
		return 2;
	}
	base_seed = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : (unsigned)time(NULL);
	clock_gettime(CLOCK_MONOTONIC, &deadline);
	deadline.tv_sec += budget;
	pending = dispatch_group_create();
	printf("seed=%u budget=%ds\n", base_seed, budget);

	if (argc > 3) {
		scenario_mask = (unsigned)strtoul(argv[3], NULL, 0);
	}
	if (!(scenario_mask & ((1u << SC_COUNT) - 1))) {
		fprintf(stderr, "scenario_mask 0x%x selects no scenarios\n", scenario_mask);
		return 2;
	}
	if (argc > 4) {
		THREADS = atoi(argv[4]);
		if (THREADS < 1 || THREADS > MAX_THREADS) {
			THREADS = 6;
		}
	}
	pthread_t th[MAX_THREADS];
	arg_t a[MAX_THREADS];
	int started = 0;
	for (int t = 0; t < THREADS; t++) {
		a[t].tid = t;
		if (pthread_create(&th[t], NULL, worker, &a[t]) != 0) {
			perror("pthread_create");
			atomic_store(&wait_failed, 1);
			break;
		}
		started++;
	}
	for (int t = 0; t < started; t++) {
		pthread_join(th[t], NULL);
	}
	long late = dispatch_group_wait(pending, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
	usleep(300000);

	printf("runs: missing=%ld cancel=%ld dying=%ld release=%ld listener=%ld\n",
	       atomic_load(&scenario_runs[SC_MISSING]), atomic_load(&scenario_runs[SC_CANCEL]), atomic_load(&scenario_runs[SC_DYING]),
	       atomic_load(&scenario_runs[SC_RELEASE]), atomic_load(&scenario_runs[SC_LISTENER]));
	long sent = atomic_load(&sent_with_reply), got = atomic_load(&replies);
	printf("with_reply=%ld replies=%ld double=%ld late=%ld wait_failed=%d started=%d/%d invalid=%ld after_invalid=%ld\n", sent, got,
	       atomic_load(&double_replies), late, atomic_load(&wait_failed), started, THREADS,
	       atomic_load(&invalid_events), atomic_load(&events_after_invalid));
	if (started != THREADS || atomic_load(&wait_failed) || late || sent != got || atomic_load(&double_replies) || atomic_load(&events_after_invalid)) {
		puts("FAIL");
		return 1;
	}
	puts("PASS");
	return 0;
}
