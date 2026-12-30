/**
 * This file is part of Darling.
 *
 * Copyright (C) 2021 Darling developers
 *
 * Darling is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Darling is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Darling.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <mach/notify.h>
#import <xpc/objects/bundle.h>
#import <xpc/objects/connection.h>
#import <xpc/objects/dictionary.h>
#import <xpc/objects/endpoint.h>
#import <xpc/util.h>
#import <xpc/private.h>
#import <xpc/connection.h>
#include "xpc_requirement.h"
#include <pthread/pthread.h>
#include <bootstrap.h>
#include <xpc/serialization.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <Block.h>
#include <signal.h>
#include <bootstrap_priv.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

XPC_CLASS_SYMBOL_DECL(connection);

XPC_GENARR_DEF(connection, XPC_CLASS(connection)*, /* non-static */);
XPC_GENARR_SEARCH_DEF(connection, XPC_CLASS(connection)*, /* non-static */);
XPC_GENARR_BLOCKS_DEF(connection, XPC_CLASS(connection)*, /* non-static */);

XPC_LOGGER_DEF(connection);

// QUIRK: simulator-to-host connections use the same check-in as ordinary
// connections, but use a different serialization magic on both ends. The
// listener's setting also applies to newly accepted peers. Observed with a
// raw Mach receiver and anonymous XPC connections on macOS 26.7.3 (tier 2).
// Test: test/sim2host-roundtrip.c.
static uint32_t connection_message_magic(struct xpc_connection_s* connection)
{
	return atomic_load_explicit(&connection->sim2host, memory_order_relaxed)
		? XPC_SERIAL_SIM2HOST_MAGIC : XPC_SERIAL_MAGIC;
}

static const char* reason_map[] = {
	"first (invalid)",
	"connected",
	"received",
	"sent",
	"send failed",
	"not sent",
	"barrier completed",
	"disconnected",
	"cancelled",
	"reply received",
	"needs deferred send",
	"sigterm received",
	"async waiter disconnecteed",
	"no senders",
	"last (invalid)",
};

static const char* reason_to_string(dispatch_mach_reason_t reason) {
	if (reason > DISPATCH_MACH_REASON_LAST) {
	return NULL;
	}
	return reason_map[reason];
};

static void server_peer_array_item_dtor(XPC_CLASS(connection)** serverPeer) {
	(*serverPeer).parentServer = nil; // so the server peer doesn't try to remove itself
	[*serverPeer cancel];
	[*serverPeer release];
};

static dispatch_queue_t connection_copy_reply_queue(dispatch_queue_t queue);
static dispatch_queue_t connection_copy_target_queue(XPC_CLASS(connection)* self);

static xpc_connection_reply_context_t* xpc_connection_reply_context_create(XPC_CLASS(connection)* connection, xpc_handler_t handler, dispatch_queue_t queue) {
	xpc_connection_reply_context_t* context = malloc(sizeof(xpc_connection_reply_context_t));

	context->handler = Block_copy(handler);
	context->queue = connection_copy_reply_queue(queue);
	context->connection = connection;
	_os_object_retain_internal(connection);

	xpc_log_debug(connection, "created reply context %p (with handler %p and queue %p)", context, context->handler, context->queue);

	return context;
};

static void xpc_connection_reply_context_destroy(xpc_connection_reply_context_t* context) {
	xpc_log_debug(connection, "destroying reply context %p (with handler %p and queue %p)", context, context->handler, context->queue);
	XPC_CLASS(connection)* connection = context->connection;
	Block_release(context->handler);
	[context->queue release];
	free(context);
	_os_object_release_internal(connection);
};

// returns `true` if there was no error, `false` otherwise
static bool handle_send_result(dispatch_mach_msg_t message, dispatch_mach_reason_t sendResult, mach_error_t sendError, bool expecting_reply) {
	switch (sendResult) {
		case DISPATCH_MACH_MESSAGE_SENT: {
			xpc_log_debug(connection, "message%s successfully sent", expecting_reply ? " expecting reply" : "");
			return true;
		} break;

		case DISPATCH_MACH_NEEDS_DEFERRED_SEND: {
			xpc_log_debug(connection, "message%s needs to be sent later", expecting_reply ? " expecting reply" : "");
			return true;
		} break;

		case DISPATCH_MACH_MESSAGE_NOT_SENT: /* fallthrough */
		case DISPATCH_MACH_MESSAGE_SEND_FAILED: {
			xpc_log_debug(connection, "message%s failed to be sent: err = %d", expecting_reply ? " expecting reply" : "", sendError);

			switch (sendError) {
				case 0: /* fallthrough (occurs with DISPATCH_MACH_MESSAGE_NOT_SENT) */
				case MACH_SEND_NO_BUFFER: /* fallthrough */
				case MACH_SEND_INVALID_DATA: /* fallthrough */
				case MACH_SEND_INVALID_HEADER: /* fallthrough */
				case MACH_SEND_INVALID_DEST: /* fallthrough */
				case MACH_SEND_INVALID_NOTIFY: /* fallthrough */
				case MACH_SEND_INVALID_REPLY: /* fallthrough */
				case MACH_SEND_INVALID_TRAILER: {
					// for these, the message wasn't even touched, so we can safely destroy it
					mach_msg_destroy(dispatch_mach_msg_get_msg(message, NULL));
				} break;

				case MACH_SEND_TIMED_OUT:
				case MACH_SEND_INTERRUPTED: {
					// for these, the kernel has completely consumed the message, so we don't need to do anything
				} break;

				case MACH_SEND_INVALID_MEMORY: /* fallthrough */
				case MACH_SEND_INVALID_RIGHT: /* fallthrough */
				case MACH_SEND_INVALID_TYPE: /* fallthrough */
				case MACH_SEND_MSG_TOO_SMALL: {
					// these are hard to clean up because the message may have been partially consumed by the kernel,
					// so we just don't clean them up
					xpc_log_info(connection, "message%s could not be cleaned up", expecting_reply ? " expecting reply" : "");
				} break;

				default: {
					xpc_log_error(connection, "unexpected error for message%s: %d", expecting_reply ? " expecting reply" : "", sendError);
				} break;
			}
		} break;

		default: {
			xpc_abort("unexpected send result");
		} break;
	}

	return false;
};

// Swaps the handler slot under the lock; the caller releases the returned old block outside it.
static xpc_handler_t exchange_event_handler(XPC_CLASS(connection)* self, xpc_handler_t newHandler) {
	XPC_THIS_DECL(connection);
	xpc_handler_t old = NULL;

	pthread_mutex_lock(&this->event_handler_lock);
	old = this->event_handler;
	this->event_handler = newHandler;
	pthread_mutex_unlock(&this->event_handler_lock);

	return old;
};

static void set_invalidation_reason(XPC_CLASS(connection)* self, const char* text) {
	XPC_THIS_DECL(connection);
	char* reason = strdup(text);
	if (reason == NULL)
		return;
	char* expected = NULL;
	if (!__atomic_compare_exchange_n(&this->invalidation_reason, &expected, reason, false,
				__ATOMIC_RELEASE, __ATOMIC_RELAXED))
		free(reason);
}

// QUIRK: macOS 26.7.3 exposes an unknown bootstrap service as ESRCH in this diagnostic.
static void set_lookup_invalidation(XPC_CLASS(connection)* self, kern_return_t status) {
	int error = 0;
	switch (status) {
		case BOOTSTRAP_UNKNOWN_SERVICE:
			error = ESRCH;
			break;
		case BOOTSTRAP_NOT_PRIVILEGED:
			error = EPERM;
			break;
	}
	char reason[160];
	if (error != 0)
		snprintf(reason, sizeof(reason), "Connection init failed at lookup with error %d - %s", error, strerror(error));
	else
		snprintf(reason, sizeof(reason), "Connection init failed at lookup with Mach error %d", status);
	set_invalidation_reason(self, reason);
}

// The error for a request whose reply cannot come any more. A connection that can connect again is only interrupted: one
// to a named service, and one made from an endpoint that was not cancelled here. A listener that cannot be reached, and
// the end of a server's peer, make it invalid.
static xpc_object_t lost_reply_error(XPC_CLASS(connection)* self) {
	XPC_THIS_DECL(connection);
	if (atomic_load_explicit(&this->lookup_failed, memory_order_acquire)) {
		return XPC_ERROR_CONNECTION_INVALID;
	}
	if (this->service_name) {
		return XPC_ERROR_CONNECTION_INTERRUPTED;
	}
	return (this->is_server_peer || atomic_load_explicit(&this->cancel_called, memory_order_acquire)) ? XPC_ERROR_CONNECTION_INVALID : XPC_ERROR_CONNECTION_INTERRUPTED;
}

// Calls the event handler that is current when the event is delivered. The block is retained under the same lock that
// replacing it takes, so a replacement (from another thread, or from inside the handler itself) cannot free it between
// being read and being retained, and it outlives its own body: what it captured stays alive until it returns.
// A replacement made while a handler runs takes effect from the next event; it does not interrupt the running call.
static void call_event_handler(XPC_CLASS(connection)* self, xpc_object_t event) {
	XPC_THIS_DECL(connection);
	xpc_handler_t handler = NULL;
	bool log_missing = false;

	pthread_mutex_lock(&this->event_handler_lock);
	handler = Block_copy(this->event_handler);
	if (!handler && !this->no_handler_logged) {
		this->no_handler_logged = true;
		log_missing = true;
	}
	pthread_mutex_unlock(&this->event_handler_lock);

	if (handler) {
		handler(event);
		Block_release(handler);
	} else if (log_missing) {
		// Deliberately more lenient than macOS: macOS 26.7.3 traps in xpc_connection_resume when the connection has no
		// event handler (black-box observation, tier 2). Here the event is dropped and the first one is logged, instead of
		// calling a NULL block. Test: test/handler-lifetime.m (no-handler)
		xpc_log_fault(connection, "connection %p (service %s) received an event but has no event handler; dropping events", self, this->service_name ? this->service_name : "(anonymous)");
	}
};

static void dispatch_mach_handler(void* context, dispatch_mach_reason_t reason, dispatch_mach_msg_t message, mach_error_t error) {
	XPC_CLASS(connection)* self = context;
	XPC_THIS_DECL(connection);

	xpc_log_debug(connection, "connection %p: handler got event %lu (%s)\n", self, reason, reason_to_string(reason));

	switch (reason) {
		case DISPATCH_MACH_MESSAGE_RECEIVED: {
			mach_msg_header_t* header = dispatch_mach_msg_get_msg(message, NULL);

			// A connection whose last user reference was released (_xref_dispose) cannot
			// form weak references (objc_storeWeak aborts when xref_cnt == 0).
			if (!((BOOL (*)(id, SEL))objc_msgSend)(self, @selector(retainWeakReference))) {
				xpc_log(connection, "connection %p disposed before message delivery", self);
				mach_msg_destroy(header);
				return;
			}

			if (this->is_listener) {
				XPC_CLASS(deserializer)* deserializer = nil;
				mach_port_t sendPort = MACH_PORT_NULL;
				mach_port_t receivePort = MACH_PORT_NULL;
				XPC_CLASS(connection)* serverPeer = nil;
				audit_token_t* token = NULL;

				if (header->msgh_id != XPC_MSGH_ID_CHECKIN) {
					xpc_log_fault(connection, "server connection received non-checkin message");
					mach_msg_destroy(header);
					xpc_release(self);
					return;
				}

				token = xpc_mach_msg_audit_token(header);

				[message retain]; // because the deserializer consumes a reference on the message
				deserializer = [[[XPC_CLASS(deserializer) alloc] initWithoutHeaderWithMessage: message] autorelease];

				if (![deserializer readPort: &sendPort type: MACH_MSG_TYPE_PORT_SEND]) {
					xpc_abort("failed to read peer send port from checkin message");
				}

				if (![deserializer readPort: &receivePort type: MACH_MSG_TYPE_PORT_RECEIVE]) {
					xpc_abort("failed to read peer receive port from checkin message");
				}

				if (!MACH_PORT_VALID(receivePort) || sendPort == MACH_PORT_NULL) {
					xpc_log(connection, "peer died before their checkin message went through");
					mach_msg_destroy(header);
					xpc_release(self);
					return;
				}

				if (sendPort == MACH_PORT_DEAD) {
					// The peer closed its end after sending (its receive right is gone, so
					// our send right arrived as a dead name). The messages it sent before
					// that are still queued on the receive port, so the peer is set up
					// anyway; it cannot be replied to and is cancelled once those are
					// delivered.
					sendPort = MACH_PORT_NULL;
				}

				serverPeer = [[XPC_CLASS(connection) alloc] initAsServerPeerForServer: self sendPort: sendPort receivePort: receivePort];
				if (token) {
					[serverPeer setRemoteCredentials: token];
				}
				[self addServerPeer: serverPeer]; // takes ownership of the server peer connection

				if (this->peer_requirement && !_xpc_requirement_met(this->peer_requirement, token)) {
					xpc_log(connection, "connection %p: peer does not meet the code signing requirement", self);
					((struct xpc_connection_s*)serverPeer)->peer_refused = true;
					xpc_connection_set_event_handler((xpc_connection_t)serverPeer, ^(xpc_object_t object) {});
					xpc_connection_resume((xpc_connection_t)serverPeer);
				} else {
					call_event_handler(self, serverPeer);
				}
				xpc_release(self);
			} else {
				XPC_CLASS(dictionary)* dict = nil;
				audit_token_t* token = NULL;

				if (header->msgh_id != XPC_MSGH_ID_MESSAGE) {
					xpc_log_fault(connection, "peer connection received non-normal message in normal event handler");
					mach_msg_destroy(header);
					xpc_release(self);
					return;
				}

				token = xpc_mach_msg_audit_token(header);

				if (token) {
					[self setRemoteCredentials: token];
				}

				// Destroying a message ends its reply with an interruption.
				if (this->peer_refused) {
					mach_msg_destroy(header);
					xpc_release(self);
					return;
				}

				if (this->peer_requirement && !_xpc_requirement_met(this->peer_requirement, token)) {
					mach_msg_destroy(header);
					call_event_handler(self, XPC_ERROR_PEER_CODE_SIGNING_REQUIREMENT);
					xpc_release(self);
					return;
				}

				[message retain]; // because the deserializer consumes a reference on the message
				dict = [XPC_CLASS(deserializer) process: message magic: connection_message_magic(this)];
				if (!dict) {
					xpc_release(self);
					return;
				}
				dict.associatedConnection = self;
				if (token) {
					[dict setAssociatedAuditToken: token];
				}

				call_event_handler(self, dict);
				xpc_release(self);
			}
		} break;

		case DISPATCH_MACH_CONNECTED: {
			// this event is sent even when we get (re)connected
			xpc_log_debug(connection, "connection %p: connected (with send port %u and receive port %u)", self, this->send_port, this->recv_port);
		} break;

		case DISPATCH_MACH_MESSAGE_SENT: {
			// The kernel consumed the message's rights on a successful send.
			// Destroying its descriptors here can destroy a transferred receive
			// right when the peer is in this task, or a reused local port name.
		} break;

		case DISPATCH_MACH_CANCELED: {
			// we should only ever receive a single DISPATCH_MACH_CANCELED event
			xpc_assert(!this->is_cancelled);

			this->is_cancelled = true;
			xpc_log_debug(connection, "connection %p: cancelled", self);

			if (__atomic_load_n(&this->invalidation_reason, __ATOMIC_ACQUIRE) == NULL)
				set_invalidation_reason(self, "Connection invalidated");
			call_event_handler(self, XPC_ERROR_CONNECTION_INVALID);

			// we're never going to call the event handler again, so release it;
			// if they were holding a reference on us, it gets released
			Block_release(exchange_event_handler(self, NULL));

			// Keep the parent's external reference through the callback, which
			// may retain the peer to finish handling cancellation asynchronously.
			[self.parentServer removeServerPeer: self];

			// QUIRK: cancelling an anonymous listener also cancels the peers that it accepted, after its own event. The
			// documentation does not say so. Evidence: black-box observation on macOS 26.7.3 (tier 2). Not checked for the
			// listener of a named service, which leaves its peers alone here. Test: test/listener-cancel-ends-peers.c
			if (this->is_listener && !this->service_name) {
				[self cancelServerPeers];
			}

			// the channel is finished with our ports; give them up now rather than in -dealloc, which may be much later
			// if the user keeps their reference. this is what tells the other end that the connection is gone.
			[self releasePortsAfterCancel];

			// we've been cancelled; this is the very last event we'll ever receive, so we can release our internal reference now.
			// note that this doesn't mean we instantly die; the user might still be holding their reference on us
			_os_object_release_internal(self);
		} break;

		// NOTE: earlier, i thought that this event was only ever called once per session and always after the cancellation event (because the comments in mach_private.h seemed to suggest it).
		//       i have discovered this is not the case. this event is fired for each port that needs to be released and can fire before DISPATCH_MACH_CANCELED is fired.
		case DISPATCH_MACH_DISCONNECTED: {
			mach_msg_header_t* header = dispatch_mach_msg_get_msg(message, NULL);

			if (MACH_MSGH_BITS_LOCAL(header->msgh_bits) & MACH_MSG_TYPE_MAKE_SEND_ONCE) {
				// we were expecting a reply, so we need to release the reply port
				xpc_assumes_zero(xpc_mach_port_release_receive(header->msgh_local_port));
			}

			mach_msg_destroy(header);
		} break;

		case DISPATCH_MACH_REPLY_RECEIVED: {
			mach_msg_header_t* header = dispatch_mach_msg_get_msg(message, NULL);

			xpc_assert(MACH_MSGH_BITS_REMOTE(header->msgh_bits) & MACH_MSG_TYPE_MOVE_SEND_ONCE);
			xpc_assumes_zero(xpc_mach_port_release_receive(header->msgh_local_port));

			mach_msg_destroy(header);
		} break;

		case DISPATCH_MACH_NO_SENDERS: {
			// servers don't register for no-senders notifications
			xpc_assert(!this->is_listener);

			if (this->is_server_peer) {
				// server peers cannot reconnect
				set_invalidation_reason(self, "Client is gone");
				dispatch_mach_cancel(this->mach_ctx);
			} else {
				// client of a named server or of an endpoint
				// we can reconnect; the checkin message goes out with the next message
				XPC_CLASS(serializer)* serializer = [[[XPC_CLASS(serializer) alloc] initWithoutHeader] autorelease];
				dispatch_mach_msg_t checkinMessage = NULL;

				// make a new send port to send to the server
				// we can just overwrite the old port because dispatch_mach is supposed to pass it to DISPATCH_MACH_DISCONNECTED for us to clean it up
				this->send_port = xpc_mach_port_create_send_receive();

				if (![serializer writePort: this->send_port type: MACH_MSG_TYPE_MOVE_RECEIVE]) {
					xpc_abort("failed to write server receive port in checkin message");
				}

				if (![serializer writePort: this->recv_port type: MACH_MSG_TYPE_MAKE_SEND]) {
					xpc_abort("failed to write server send port in checkin message");
				}

				checkinMessage = [[[serializer finalizeWithRemotePort: this->checkin_port localPort: MACH_PORT_NULL asReply: NO expectingReply: NO messageID: XPC_MSGH_ID_CHECKIN] retain] autorelease];

				dispatch_mach_reconnect(this->mach_ctx, this->send_port, checkinMessage);

				// let the user know that the connection got wonky
				call_event_handler(self, XPC_ERROR_CONNECTION_INTERRUPTED);
			}
		} break;

		case DISPATCH_MACH_SIGTERM_RECEIVED: {
			call_event_handler(self, XPC_ERROR_TERMINATION_IMMINENT);
		} break;

		default: {
			xpc_log(connection, "connection %p: received unexpected event %lu (%s)", self, reason, reason_to_string(reason));

			if (message) {
				mach_msg_header_t* header = dispatch_mach_msg_get_msg(message, NULL);
				mach_msg_destroy(header);
			}
		} break;
	}
};

static bool dmxh_direct_message_handler(void* context, dispatch_mach_reason_t reason, dispatch_mach_msg_t message, mach_error_t error) {
	XPC_CLASS(connection)* self = context;
	XPC_THIS_DECL(connection);

	xpc_log_debug(connection, "connection %p: direct message handler got event %lu (%s)\n", self, reason, reason_to_string(reason));

	switch (reason) {
		case DISPATCH_MACH_MESSAGE_SEND_FAILED: /* fallthrough */
		case DISPATCH_MACH_MESSAGE_NOT_SENT: {
			mach_msg_header_t* header = dispatch_mach_msg_get_msg(message, NULL);
			if (header->msgh_id == XPC_MSGH_ID_CHECKIN && error == MACH_SEND_INVALID_DEST && !this->service_name) {
				// the listener of the endpoint is gone. the requests that wait for the checkin message fail after this
				atomic_store_explicit(&this->lookup_failed, true, memory_order_release);
				set_invalidation_reason(self, "Server is gone");
				dispatch_mach_cancel(this->mach_ctx);
			}
			handle_send_result(message, reason, error, MACH_MSGH_BITS_LOCAL(header->msgh_bits) & MACH_MSG_TYPE_MAKE_SEND_ONCE);
			return true;
		} break;

		default:
			return false;
	}
};

static dispatch_queue_t dmxh_msg_context_reply_queue(void* msg_context) {
	xpc_connection_reply_context_t* context = msg_context;
	if (context) {
		return context->queue;
	}
	return NULL;
};

static void dmxh_async_reply_handler(void* self_context, dispatch_mach_reason_t reason, dispatch_mach_msg_t message) {
	xpc_connection_reply_context_t* context = dispatch_get_context(message);
	// Not `self_context`: once the last user reference to the connection is
	// released, libdispatch passes a poisoned value there for the replies that
	// were still pending.
	XPC_CLASS(connection)* self = context->connection;
	XPC_THIS_DECL(connection);
	xpc_object_t result = NULL;
	mach_msg_header_t* header = dispatch_mach_msg_get_msg(message, NULL);
	mach_port_t localPort = header->msgh_local_port;
	audit_token_t* token = NULL;
	BOOL retainedForReply = NO;

	xpc_log_debug(connection, "connection %p: async reply handler got event %lu (%s)\n", self, reason, reason_to_string(reason));

	switch (reason) {
		case DISPATCH_MACH_MESSAGE_RECEIVED: {
			token = xpc_mach_msg_audit_token(header);
			bool hasAuditToken = token != NULL;
			// The deserializer consumes the Mach message and its trailer.
			audit_token_t replyAuditToken;

			if (hasAuditToken) {
				replyAuditToken = *token;
				[self setRemoteCredentials: &replyAuditToken];
			}

			if (header->msgh_size == sizeof(mach_msg_header_t)) {
				// A send-once notification ends just this unanswered request.
				bool unanswered = header->msgh_id == MACH_NOTIFY_SEND_ONCE;
				xpc_log(connection, "connection %p: async reply handler received an empty message", this);
				mach_msg_destroy(header);
				if (unanswered && !atomic_load_explicit(&this->lookup_failed, memory_order_acquire)) {
					result = XPC_ERROR_CONNECTION_INTERRUPTED;
				} else {
					result = lost_reply_error(self);
				}
				goto handle_it;
			}

			if (this->peer_requirement &&
			    !_xpc_requirement_met(this->peer_requirement, hasAuditToken ? &replyAuditToken : NULL)) {
				mach_msg_destroy(header);
				result = XPC_ERROR_PEER_CODE_SIGNING_REQUIREMENT;
				goto handle_it;
			}

			[message retain]; // because the deserializer consumes a reference on the message
			XPC_CLASS(dictionary)* reply = [XPC_CLASS(deserializer) process: message magic: connection_message_magic(this)];
			if (!reply) {
				xpc_abort("failed to deserialize reply");
			}
			if (hasAuditToken) {
				[reply setAssociatedAuditToken: &replyAuditToken];
			}
			// QUIRK: a reply reports the connection it arrived on, like a received message does. The documentation covers
			// only dictionaries received by an event handler and created by xpc_dictionary_create_reply. Evidence:
			// black-box observation on macOS 26.7.3 (tier 2): in-process anonymous listener and client, the reply given to
			// a reply handler and the result of xpc_connection_send_message_with_reply_sync both report the client
			// connection. Test: test/reply-remote-connection.c
			retainedForReply = ((BOOL (*)(id, SEL))objc_msgSend)(self, @selector(retainWeakReference));
			if (retainedForReply) {
				reply.associatedConnection = self;
			}
			result = reply;
			// `header` is no longer valid
		} break;

		case DISPATCH_MACH_ASYNC_WAITER_DISCONNECTED: {
			xpc_log(connection, "connection %p: async reply handler was informed that we were cancelled while waiting", this);
			mach_msg_destroy(header);
			result = lost_reply_error(self);
		} break;

		default: {
			xpc_abort("unexpected reason received in async reply handler: %lu", reason);
		} break;
	}

handle_it:
	context->handler(result);
	if (retainedForReply) {
		xpc_release(self);
	}

	xpc_connection_reply_context_destroy(context);

	xpc_assumes_zero(xpc_mach_port_release_receive(localPort));
};

static bool dmxh_enable_sigterm_notification(void* context) {
	XPC_CLASS(connection)* self = context;
	XPC_THIS_DECL(connection);
	return this->is_server_peer || this->is_listener;
};

const struct dispatch_mach_xpc_hooks_s dmxh_hooks = {
	.version = DISPATCH_MACH_XPC_HOOKS_VERSION,
	.dmxh_direct_message_handler = dmxh_direct_message_handler,
	.dmxh_msg_context_reply_queue = dmxh_msg_context_reply_queue,
	.dmxh_async_reply_handler = dmxh_async_reply_handler,
	.dmxh_enable_sigterm_notification = dmxh_enable_sigterm_notification,
};

// the queue a reply handler runs on: the one given to xpc_connection_send_message_with_reply, or, when that is
// NULL, the default global queue (not the connection's target queue), like on macOS
static dispatch_queue_t connection_copy_reply_queue(dispatch_queue_t queue) {
	return [queue ?: dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0) retain];
};

// the connection's target queue (the default global queue when none was set)
static dispatch_queue_t connection_copy_target_queue(XPC_CLASS(connection)* self) {
	XPC_THIS_DECL(connection);
	pthread_mutex_lock(&this->target_queue_lock);
	dispatch_queue_t target = this->target_queue ? [this->target_queue retain] : NULL;
	pthread_mutex_unlock(&this->target_queue_lock);
	return target ?: [dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0) retain];
};

OS_OBJECT_NONLAZY_CLASS
@implementation XPC_CLASS(connection)

XPC_CLASS_HEADER(connection);
OS_OBJECT_USES_XREF_DISPOSE();

+ (void)installXPCHooks
{
	static dispatch_once_t onceToken;
	dispatch_once(&onceToken, ^{
		dispatch_mach_hooks_install_4libxpc(&dmxh_hooks);
	});
}

- (void*)userContext
{
	XPC_THIS_DECL(connection);
	return this->user_context;
}

- (void)setUserContext: (void*)userContext
{
	XPC_THIS_DECL(connection);
	this->user_context = userContext;
}

- (const char*)serviceName
{
	XPC_THIS_DECL(connection);
	return this->service_name;
}

- (xpc_handler_t)eventHandler
{
	XPC_THIS_DECL(connection);
	return this->event_handler;
}

- (void)setEventHandler: (xpc_handler_t)eventHandler
{
	Block_release(exchange_event_handler(self, Block_copy(eventHandler)));
}

- (xpc_finalizer_t)finalizer
{
	XPC_THIS_DECL(connection);
	return this->finalizer;
}

- (void)setFinalizer: (xpc_finalizer_t)finalizer
{
	XPC_THIS_DECL(connection);
	this->finalizer = finalizer;
}

- (mach_port_t)sendPort
{
	XPC_THIS_DECL(connection);
	return this->send_port;
}

- (mach_port_t)copyEndpointPort
{
	XPC_THIS_DECL(connection);
	pthread_rwlock_rdlock(&this->activated_lock);

	// An outbound connection checks in at the listener's persistent port.
	// Its per-peer send port is destroyed when that peer disconnects.
	mach_port_t port = MACH_PORT_VALID(this->checkin_port) ? this->checkin_port : this->send_port;
	if (xpc_mach_port_retain_send(port) != KERN_SUCCESS) {
		port = MACH_PORT_NULL;
	}

	pthread_rwlock_unlock(&this->activated_lock);
	return port;
}

- (mach_port_t)receivePort
{
	XPC_THIS_DECL(connection);
	return this->recv_port;
}

- (dispatch_queue_t)targetQueue
{
	XPC_THIS_DECL(connection);
	pthread_mutex_lock(&this->target_queue_lock);
	dispatch_queue_t q = this->target_queue ? [this->target_queue retain] : NULL;
	pthread_mutex_unlock(&this->target_queue_lock);
	return [q autorelease];
}

- (void)setTargetQueue: (dispatch_queue_t)queue
{
	XPC_THIS_DECL(connection);
	dispatch_queue_t retained = queue ? [queue retain] : NULL;
	pthread_mutex_lock(&this->target_queue_lock);
	dispatch_queue_t old = this->target_queue;
	this->target_queue = retained;
	if (this->mach_ctx) {
		dispatch_set_target_queue(this->mach_ctx, retained);
	}
	pthread_mutex_unlock(&this->target_queue_lock);
	[old release];
}

- (XPC_CLASS(connection)*)parentServer
{
	XPC_THIS_DECL(connection);
	return objc_loadWeak(&this->parent_server);
}

- (void)setParentServer: (XPC_CLASS(connection)*)parentServer
{
	XPC_THIS_DECL(connection);
	objc_storeWeak(&this->parent_server, parentServer);
}

// _xref_dispose is called when all user references to the object have been released,
// but we're not actually dead yet
- (void)_xref_dispose
{
	XPC_THIS_DECL(connection);

	xpc_log_debug(connection, "connection %p: got xref disposed", this);

	if (this->is_server_peer && self.parentServer) {
		// server peer connections can only be released by the server.
		// the `self.parentServer` condition checks for whether the server already released us
		// (it sets `parentServer` to nil when it does; if it already did, then all is fine)
		xpc_abort("server peer connection released by user");
	}

	self.parentServer = nil;

	if (this->suspension_count > 0 && !atomic_load_explicit(&this->cancel_called, memory_order_acquire)) {
		xpc_abort("last reference to a suspended connection was released");
	}

	if (this->mach_ctx) {
		dispatch_mach_cancel(this->mach_ctx);
	}

	_os_object_release_internal(self);
	// we just released the internal user reference,
	// but we might still be alive until we get fully cancelled and disconnected
	// (if we didn't already)
}

// Gives up the rights a client or server-peer connection holds, so that the peer sees the connection
// go away (no-senders on its receive port, dead name on the port it sends to) as soon as this one is
// cancelled, not when the last reference is released. An anonymous listener gives up only its receive right, so
// that a client that connects to one of its endpoints fails instead of waiting: its own port is still asked for
// when making further endpoints.
- (void)releasePortsAfterCancel
{
	XPC_THIS_DECL(connection);

	if (this->is_listener && this->service_name) {
		return;
	}

	pthread_rwlock_wrlock(&this->activated_lock);
	if (this->is_listener) {
		xpc_assumes_zero(xpc_mach_port_release_receive(this->recv_port));
		this->recv_port = MACH_PORT_NULL;
		pthread_rwlock_unlock(&this->activated_lock);
		return;
	}
	xpc_assumes_zero(xpc_mach_port_release_send(this->send_port));
	xpc_assumes_zero(xpc_mach_port_release_send(this->checkin_port));
	xpc_assumes_zero(xpc_mach_port_release_receive(this->recv_port));
	this->send_port = MACH_PORT_NULL;
	this->checkin_port = MACH_PORT_NULL;
	this->recv_port = MACH_PORT_NULL;
	pthread_rwlock_unlock(&this->activated_lock);
}

- (void)dealloc
{
	XPC_THIS_DECL(connection);

	xpc_log_debug(connection, "connection %p: got dealloc'ed", this);

	free(this->service_name);
	free(this->invalidation_reason);
	_xpc_requirement_release(this->peer_requirement);

	pthread_rwlock_destroy(&this->activated_lock);
	pthread_rwlock_destroy(&this->server_peers_lock);
	pthread_rwlock_destroy(&this->remote_credentials_lock);
	pthread_mutex_destroy(&this->event_handler_lock);
	pthread_mutex_destroy(&this->target_queue_lock);

	xpc_assumes_zero(xpc_mach_port_release_send(this->send_port));
	xpc_assumes_zero(xpc_mach_port_release_send(this->checkin_port));
	xpc_assumes_zero(xpc_mach_port_release_receive(this->recv_port));

	[this->mach_ctx release];
	[this->target_queue release];

	// all the server peers should already have been released by DISPATCH_MACH_DISCONNECTED.
	xpc_genarr_connection_destroy(&this->server_peers);

	if (this->event_handler) {
		Block_release(this->event_handler);
	}

	if (this->finalizer) {
		this->finalizer(this->user_context);
	}

	[super dealloc];
}

// not an actual intializer, just a helper
- (void)initCommon: (dispatch_queue_t)targetQueue
{
	XPC_THIS_DECL(connection);

	[[self class] installXPCHooks];

	_os_object_retain_internal(self);

	pthread_rwlock_init(&this->activated_lock, NULL);
	pthread_rwlock_init(&this->server_peers_lock, NULL);
	pthread_rwlock_init(&this->remote_credentials_lock, NULL);
	pthread_mutex_init(&this->event_handler_lock, NULL);
	pthread_mutex_init(&this->target_queue_lock, NULL);

	self.targetQueue = targetQueue;

	this->suspension_count = 1;
	atomic_init(&this->sim2host, false);
	this->initial_suspension_consumed = false;
	atomic_init(&this->cancel_called, false);

	xpc_genarr_connection_init(&this->server_peers, true, server_peer_array_item_dtor);

	// fill it with invalid values
	// the default value of 0 can lead to false positives of root access
	// (this doesn't matter so much for Darling, but we'll do it anyways)
	memset(&this->remote_credentials, 0xff, sizeof(audit_token_t));
}

- (instancetype)init
{
	if (self = [super init]) {
		[self initCommon: NULL];
		// No mach_ctx will deliver DISPATCH_MACH_CANCELED, so drop the channel ref from initCommon:.
		_os_object_release_internal(self);
	}
	return self;
}

// init helper/common init
- (instancetype)initForService: (const char*)serviceName queue: (dispatch_queue_t)queue asServer: (BOOL)asServer
{
	if (self = [super init]) {
		XPC_THIS_DECL(connection);

		[self initCommon: queue];

		this->is_listener = asServer;
		if (serviceName && !(this->service_name = strdup(serviceName))) {
			// No Mach channel exists yet to balance the internal reference from initCommon.
			this->suspension_count = 0;
			_os_object_release_internal(self);
			[self release];
			return nil;
		}
		this->mach_ctx = dispatch_mach_create_4libxpc((asServer ? "org.darlinghq.libxpc.server" : "org.darlinghq.libxpc.client"), queue, self, dispatch_mach_handler);
	}
	return self;
}

- (instancetype)initAsClientForService: (const char*)serviceName queue: (dispatch_queue_t)queue
{
	if (serviceName == NULL) {
		return [self initAsAnonymousServerWithQueue: queue];
	}
	return [self initForService: serviceName queue: queue asServer: NO];
}

- (instancetype)initAsServerForService: (const char*)serviceName queue: (dispatch_queue_t)queue
{
	return [self initForService: serviceName queue: queue asServer: YES];
}

- (instancetype)initWithEndpoint: (XPC_CLASS(endpoint)*)endpoint
{
	if (self = [super init]) {
		XPC_THIS_DECL(connection);

		[self initCommon: NULL];

		this->mach_ctx = dispatch_mach_create_4libxpc("org.darlinghq.libxpc.endpoint-peer", NULL, self, dispatch_mach_handler);

		if (xpc_mach_port_retain_send(endpoint.port) != KERN_SUCCESS) {
			xpc_log_error(connection, "failed to retain endpoint send port %d", endpoint.port);
			[self release];
			return nil;
		}
		this->checkin_port = endpoint.port;
	}
	return self;
}

- (instancetype)initAsAnonymousServerWithQueue: (dispatch_queue_t)queue
{
	if (self = [super init]) {
		XPC_THIS_DECL(connection);
		mach_port_t port = xpc_mach_port_create_send_receive();

		[self initCommon: queue];

		if (!MACH_PORT_VALID(port)) {
			[self release];
			return nil;
		}

		this->is_listener = true;
		this->mach_ctx = dispatch_mach_create_4libxpc("org.darlinghq.libxpc.anonymous-server", queue, self, dispatch_mach_handler);

		this->send_port = port;
		this->recv_port = port;
	}
	return self;
}

- (instancetype)initAsListenerWithReceivePort: (mach_port_t)port queue: (dispatch_queue_t)queue
{
	if (self = [super init]) {
		XPC_THIS_DECL(connection);

		[self initCommon: queue];

		if (!MACH_PORT_VALID(port) || xpc_mach_port_make_send(port) != KERN_SUCCESS) {
			xpc_mach_port_release_receive(port);
			[self release];
			return nil;
		}

		this->is_listener = true;
		this->mach_ctx = dispatch_mach_create_4libxpc("org.darlinghq.libxpc.port-server", queue, self, dispatch_mach_handler);

		this->send_port = port;
		this->recv_port = port;
	}
	return self;
}

- (instancetype)initAsServerPeerForServer: (XPC_CLASS(connection)*)server sendPort: (mach_port_t)sendPort receivePort: (mach_port_t)receivePort
{
	if (self = [super init]) {
		XPC_THIS_DECL(connection);

		[self initCommon: NULL];

		self.parentServer = server;
		atomic_store_explicit(&this->sim2host,
			atomic_load_explicit(&((struct xpc_connection_s*)server)->sim2host, memory_order_relaxed),
			memory_order_relaxed);

		this->is_server_peer = true;
		this->mach_ctx = dispatch_mach_create_4libxpc("org.darlinghq.libxpc.server-peer", NULL, self, dispatch_mach_handler);

		this->send_port = sendPort;
		this->recv_port = receivePort;
	}
	return self;
}

- (void)addServerPeer: (XPC_CLASS(connection)*)serverPeer
{
	XPC_THIS_DECL(connection);
	pthread_rwlock_wrlock(&this->server_peers_lock);
	xpc_genarr_connection_append(&this->server_peers, &serverPeer);
	pthread_rwlock_unlock(&this->server_peers_lock);
}

- (void)removeServerPeer: (XPC_CLASS(connection)*)serverPeer
{
	XPC_THIS_DECL(connection);
	size_t index = SIZE_MAX;

	pthread_rwlock_wrlock(&this->server_peers_lock);
	index = xpc_genarr_connection_find(&this->server_peers, &serverPeer);
	if (index != SIZE_MAX) {
		xpc_genarr_connection_remove(&this->server_peers, index);
	}
	pthread_rwlock_unlock(&this->server_peers_lock);
}

- (void)cancelServerPeers
{
	XPC_THIS_DECL(connection);
	// each peer leaves the array when it handles its own cancellation, which waits for this lock
	pthread_rwlock_rdlock(&this->server_peers_lock);
	for (size_t i = 0; i < this->server_peers.length; i++) {
		[this->server_peers.array[i] cancel];
	}
	pthread_rwlock_unlock(&this->server_peers_lock);
}

// assumes proper locking is performed and it is being called without contention
- (void)activateLocked
{
	XPC_THIS_DECL(connection);
	kern_return_t status = KERN_SUCCESS;
	dispatch_mach_msg_t checkinMessage = NULL;
	mach_port_t checkinPort = MACH_PORT_NULL;

	if (!this->mach_ctx) {
		this->activated = true;
		return;
	}

	if (atomic_load_explicit(&this->cancel_called, memory_order_acquire)) {
		dispatch_mach_connect(this->mach_ctx, MACH_PORT_NULL, MACH_PORT_NULL, NULL);
		dispatch_mach_cancel(this->mach_ctx);
		this->activated = true;
		return;
	}

	if (this->is_listener && this->service_name) {
		// named server
		status = bootstrap_check_in(bootstrap_port, this->service_name, &this->recv_port);
		if (status != KERN_SUCCESS) {
			xpc_log_error(connection, "failed to checkin for service with name \"%s\"", this->service_name);
			goto error_out;
		}
	} else if (this->is_listener) {
		// anonymous server
		// should already have ports set up
		xpc_assert(MACH_PORT_VALID(this->send_port));
		xpc_assert(MACH_PORT_VALID(this->recv_port));
	} else if (this->service_name) {
		// client for named server
		xpc_bundle_services_register_loaded();
		uint64_t lookup_flags = this->requires_privileged_service
			? BOOTSTRAP_PRIVILEGED_SERVER | BOOTSTRAP_STRICT_LOOKUP : 0;
		if (this->has_instance) {
			// launchd starts a process for each instance of a service that
			// declares multiple instances, and gives the same one to all
			// lookups of an instance.
			status = bootstrap_look_up3(bootstrap_port, this->service_name, &this->checkin_port, 0, this->instance, lookup_flags | BOOTSTRAP_SPECIFIC_INSTANCE);
		} else {
			status = bootstrap_look_up2(bootstrap_port, this->service_name, &this->checkin_port, 0, lookup_flags);
		}
		if (status != KERN_SUCCESS) {
			xpc_log_error(connection, "failed to lookup service with name \"%s\"", this->service_name);
			set_lookup_invalidation(self, status);
			goto invalid_out;
		}
	} else if (this->is_server_peer) {
		// server peer
		// should already have ports set up (the send port is null if the peer
		// closed its end before we got its checkin)
		xpc_assert(MACH_PORT_VALID(this->recv_port));
	} else {
		// client for anonymous server
		// the checkin port is dead if the server went away before its endpoint arrived here.
		// if it dies later, sending the checkin message fails (see dmxh_direct_message_handler)
		if (!MACH_PORT_VALID(this->checkin_port)) {
			set_invalidation_reason(self, "Server is gone");
			goto invalid_out;
		}
	}

	// if we have a checkin port, we need to checkin
	if (MACH_PORT_VALID(this->checkin_port)) {
		XPC_CLASS(serializer)* serializer = [[[XPC_CLASS(serializer) alloc] initWithoutHeader] autorelease];

		// okay, i have to admit, i usually say "wtf" when i learn how Apple implements certain things,
		// but for this one, i gotta hand it to them, it's actually pretty smart:
		// clients pass in a receive port and a send port in their checkin message,
		// which the server then uses to create a dedicated peer connection.

		this->send_port = xpc_mach_port_create_send_receive();
		this->recv_port = xpc_mach_port_create_receive();

		// we give the server the receive right and keep the send right
		if (![serializer writePort: this->send_port type: MACH_MSG_TYPE_MOVE_RECEIVE]) {
			xpc_abort("failed to write server receive port in checkin message");
		}

		// we give the server a send right and keep the receive right
		if (![serializer writePort: this->recv_port type: MACH_MSG_TYPE_MAKE_SEND]) {
			xpc_abort("failed to write server send port in checkin message");
		}

		checkinMessage = [[[serializer finalizeWithRemotePort: this->checkin_port localPort: MACH_PORT_NULL asReply: NO expectingReply: NO messageID: XPC_MSGH_ID_CHECKIN] retain] autorelease];
	}

	if (!this->is_listener) {
		// * clients (of both kinds) want to know when their server peers die
		// * server peers want to know when their client peers die
		dispatch_mach_request_no_senders(this->mach_ctx);
	}

	dispatch_mach_connect(this->mach_ctx, this->recv_port, this->send_port, checkinMessage);

out:
	this->activated = true;
	return;

error_out:
	xpc_mach_port_release_send(this->send_port);
	xpc_mach_port_release_receive(this->recv_port);
	this->activated = false;
	return;

invalid_out:
	// the named service doesn't exist or the listener of the endpoint is gone, so this connection can never be established.
	// like on macOS, report it as invalid: activate the channel without any ports and cancel it right away.
	// the DISPATCH_MACH_CANCELED event then delivers XPC_ERROR_CONNECTION_INVALID to the event handler,
	// and messages sent afterwards fail and have their reply handlers called.
	atomic_store_explicit(&this->lookup_failed, true, memory_order_release);
	dispatch_mach_connect(this->mach_ctx, MACH_PORT_NULL, MACH_PORT_NULL, NULL);
	dispatch_mach_cancel(this->mach_ctx);
	this->activated = true;
}

- (BOOL)activateConsumingSuspension: (BOOL)consumeSuspension
{
	_os_object_retain_internal(self);
	XPC_THIS_DECL(connection);

	// read the value first
	pthread_rwlock_rdlock(&this->activated_lock);
	BOOL activated = this->activated;
	pthread_rwlock_unlock(&this->activated_lock);

	if (activated) {
		// we've already been activated
		_os_object_release_internal(self);
		return NO;
	}

	// otherwise, we might need to activate ourselves
	// acquire the lock for writing
	pthread_rwlock_wrlock(&this->activated_lock);

	// make sure we're still not activated
	// someone else might have tried to acquire the lock for writing at the same time as us
	BOOL first_attempt = NO;
	if (!(activated = this->activated)) {
		first_attempt = !this->initial_suspension_consumed;
		this->initial_suspension_consumed = true;
		if (consumeSuspension && first_attempt) {
			// Consume the initial suspension before activateLocked enables the Mach channel,
			// so concurrent event delivery or release cannot see it still pending. If the caller
			// already suspended the connection, suspend the channel before connecting so it stays
			// suspended until the matching resume.
			if (![self decrementSuspensionCount]) {
				if (this->mach_ctx) {
					dispatch_suspend(this->mach_ctx);
				}
			}
		}

		// ok, now we're the only one activating
		[self activateLocked];
	}

	pthread_rwlock_unlock(&this->activated_lock);
	_os_object_release_internal(self);

	// For resume (consumeSuspension == NO), only skip dispatch_resume on the first activation
	// attempt that took over the initial suspension; a retry after a failed checkin where
	// suspend was called in between still needs its balancing dispatch_resume.
	return !activated && (consumeSuspension || first_attempt);
}

- (BOOL)activate
{
	return [self activateConsumingSuspension: NO];
}

- (BOOL)incrementSuspensionCount
{
	XPC_THIS_DECL(connection);
	intmax_t old = atomic_fetch_add_explicit(&this->suspension_count, 1, memory_order_relaxed);
	if (old < 0) {
		xpc_abort("connection was resumed too many times");
	}
	// if the suspension count was 0, it is now 1 (so we are suspended)
	return old == 0;
}

- (BOOL)decrementSuspensionCount
{
	XPC_THIS_DECL(connection);
	intmax_t old = atomic_fetch_sub_explicit(&this->suspension_count, 1, memory_order_relaxed);
	if (old <= 0) {
		xpc_abort("connection was resumed too many times");
	}
	// if the suspension count was 1, it is now 0 (so we are not suspended)
	return old == 1;
}

- (void)resume
{
	_os_object_retain_internal(self);
	XPC_THIS_DECL(connection);

	if (![self decrementSuspensionCount]) {
		// still suspended
		_os_object_release_internal(self);
		return;
	}

	if (![self activate]) {
		if (this->mach_ctx) {
			dispatch_resume(this->mach_ctx);
		}
	}
	_os_object_release_internal(self);
}

- (void)suspend
{
	_os_object_retain_internal(self);
	XPC_THIS_DECL(connection);

	if (![self incrementSuspensionCount]) {
		// we were already suspended
		_os_object_release_internal(self);
		return;
	}

	if (this->mach_ctx) {
		dispatch_suspend(this->mach_ctx);
	}
	_os_object_release_internal(self);
}

- (void)cancel
{
	_os_object_retain_internal(self);
	XPC_THIS_DECL(connection);
	atomic_store_explicit(&this->cancel_called, true, memory_order_release);
	if (this->mach_ctx) {
		dispatch_mach_cancel(this->mach_ctx);
		if (this->is_server_peer) {
			// a peer that is refused before it was resumed never gets DISPATCH_MACH_CANCELED
			pthread_rwlock_rdlock(&this->activated_lock);
			BOOL activated = this->activated;
			pthread_rwlock_unlock(&this->activated_lock);
			if (!activated) {
				[self releasePortsAfterCancel];
			}
		}
	} else {
		// Without a mach channel, DISPATCH_MACH_CANCELED will not run to break a handler retain cycle.
		Block_release(exchange_event_handler(self, NULL));
	}
	_os_object_release_internal(self);
}

- (void)enqueueSendBarrier: (dispatch_block_t)barrier
{
	XPC_THIS_DECL(connection);
	if (!this->mach_ctx) {
		if (barrier) {
			dispatch_queue_t q = connection_copy_target_queue(self);
			dispatch_async(q, barrier);
			[q release];
		}
		return;
	}
	dispatch_mach_send_barrier(this->mach_ctx, barrier);
}

- (void)sendMessage: (XPC_CLASS(dictionary)*)contents
{
	[self sendMessage: contents requiringReply: NO];
}

- (void)sendMessage: (XPC_CLASS(dictionary)*)contents requiringReply: (BOOL)requiringReply
{
	@autoreleasepool {
		XPC_THIS_DECL(connection);
		if (!this->mach_ctx || atomic_load_explicit(&this->lookup_failed, memory_order_acquire)) {
			return;
		}
		XPC_CLASS(serializer)* serializer = [XPC_CLASS(serializer) serializerWithMagic: connection_message_magic(this)];
		dispatch_mach_msg_t message = NULL;
		dispatch_mach_reason_t sendResult = 0;
		mach_error_t sendError = ERR_SUCCESS;

		@synchronized (contents) {
			BOOL asReply = contents.isReply;
			if (requiringReply && !asReply) {
				return;
			}
			if (![serializer writeObject: contents]) {
				xpc_abort("failed to serialize dictionary");
			}
			message = [serializer finalizeWithRemotePort: asReply ? contents.outgoingPort : this->send_port
			                                   localPort: MACH_PORT_NULL
			                                     asReply: asReply
			                              expectingReply: NO];
			if (!message) {
				xpc_abort("failed to finalize message");
			}

			// The serialized message now owns the send-once right.
			if (asReply) {
				contents.outgoingPort = MACH_PORT_NULL;
			}
		}

		dispatch_mach_send_with_result(this->mach_ctx, message, 0, 0, &sendResult, &sendError);

		handle_send_result(message, sendResult, sendError, false);
	}
}

- (void)sendMessage: (XPC_CLASS(dictionary)*)contents queue: (dispatch_queue_t)queue withReply: (xpc_handler_t)handler
{
	@autoreleasepool {
		XPC_THIS_DECL(connection);
		if (!this->mach_ctx || atomic_load_explicit(&this->lookup_failed, memory_order_acquire)) {
			if (handler) {
				dispatch_queue_t q = connection_copy_reply_queue(queue);
				xpc_handler_t copy = Block_copy(handler);
				dispatch_async(q, ^{
					copy(XPC_ERROR_CONNECTION_INVALID);
					Block_release(copy);
				});
				[q release];
			}
			return;
		}
		XPC_CLASS(serializer)* serializer = [XPC_CLASS(serializer) serializerWithMagic: connection_message_magic(this)];
		xpc_connection_reply_context_t* context = NULL;
		dispatch_mach_msg_t message = NULL;
		mach_port_t replyPort = xpc_mach_port_create_receive();
		dispatch_mach_reason_t sendResult = 0;
		mach_error_t sendError = ERR_SUCCESS;

		if (!MACH_PORT_VALID(replyPort)) {
			xpc_abort("failed to allocate reply port");
		}

		if (![serializer writeObject: contents]) {
			xpc_abort("failed to serialize dictionary");
		}

		BOOL asReply = contents.isReply;
		message = [serializer finalizeWithRemotePort: MACH_PORT_VALID(contents.outgoingPort) ? contents.outgoingPort : this->send_port
		                                   localPort: replyPort
		                                     asReply: asReply
		                              expectingReply: YES];
		if (!message) {
			xpc_abort("failed to finalize message");
		}
		// The message now owns the send-once right.
		if (asReply) {
			contents.outgoingPort = MACH_PORT_NULL;
		}

		context = xpc_connection_reply_context_create(self, handler, queue);
		dispatch_set_context(message, context);

		dispatch_mach_send_with_result_and_async_reply_4libxpc(this->mach_ctx, message, 0, 0, &sendResult, &sendError);

		handle_send_result(message, sendResult, sendError, true);
		// no need to call the user handler or destroy the context on error
		// libdispatch will always call async reply handler, with either success or failure
	}
}

- (xpc_object_t)sendMessageWithSynchronousReply: (XPC_CLASS(dictionary)*)contents
{
	XPC_THIS_DECL(connection);
	dispatch_mach_msg_t reply = NULL;
	XPC_CLASS(dictionary)* result = nil;
	mach_msg_header_t* header = NULL;

	if (atomic_load_explicit(&this->lookup_failed, memory_order_acquire) || !this->mach_ctx) {
		// the named service doesn't exist or has no channel, so there is no peer that could ever reply.
		// fail right away instead of relying on the cancelled channel to wake up the reply wait.
		return XPC_ERROR_CONNECTION_INVALID;
	}

	@autoreleasepool {
		XPC_CLASS(serializer)* serializer = [XPC_CLASS(serializer) serializerWithMagic: connection_message_magic(this)];
		dispatch_mach_msg_t message = NULL;
		dispatch_mach_reason_t sendResult = 0;
		mach_error_t sendError = ERR_SUCCESS;

		if (![serializer writeObject: contents]) {
			xpc_abort("failed to serialize dictionary");
		}

		BOOL asReply = contents.isReply;
		message = [serializer finalizeWithRemotePort: MACH_PORT_VALID(contents.outgoingPort) ? contents.outgoingPort : this->send_port
		                                   localPort: MACH_PORT_NULL // let the channel manage the reply port
		                                     asReply: asReply
		                              expectingReply: YES];
		if (!message) {
			xpc_abort("failed to finalize message");
		}
		// The message now owns the send-once right.
		if (asReply) {
			contents.outgoingPort = MACH_PORT_NULL;
		}

		reply = dispatch_mach_send_with_result_and_wait_for_reply(this->mach_ctx, message, 0, 0, &sendResult, &sendError);

		handle_send_result(message, sendResult, sendError, true);
	}

	if (!reply) {
		return lost_reply_error(self);
	}

	header = dispatch_mach_msg_get_msg(reply, NULL);

	if (header->msgh_size == sizeof(mach_msg_header_t)) {
		bool unanswered = header->msgh_id == MACH_NOTIFY_SEND_ONCE;
		mach_msg_destroy(header);
		if (unanswered && !atomic_load_explicit(&this->lookup_failed, memory_order_acquire)) {
			return XPC_ERROR_CONNECTION_INTERRUPTED;
		} else {
			return lost_reply_error(self);
		}
	}

	audit_token_t* token = xpc_mach_msg_audit_token(header);
	bool hasAuditToken = token != NULL;
	// The deserializer consumes the Mach message and its trailer.
	audit_token_t replyAuditToken;
	if (hasAuditToken) {
		replyAuditToken = *token;
		[self setRemoteCredentials: &replyAuditToken];
	}

	if (this->peer_requirement &&
	    !_xpc_requirement_met(this->peer_requirement, hasAuditToken ? &replyAuditToken : NULL)) {
		mach_msg_destroy(header);
		return XPC_ERROR_PEER_CODE_SIGNING_REQUIREMENT;
	}

	@autoreleasepool {
		// give it its own autoreleasepool to reduce memory usage
		// (to ensure that the serializer from before is released)
		result = [[XPC_CLASS(deserializer) process: reply magic: connection_message_magic(this)] retain];
		// QUIRK: see dmxh_async_reply_handler
		result.associatedConnection = self;
		if (hasAuditToken) {
			[result setAssociatedAuditToken: &replyAuditToken];
		}
	}

	return result;
}

- (void)setRemoteCredentials: (audit_token_t*)token
{
	XPC_THIS_DECL(connection);
	pthread_rwlock_wrlock(&this->remote_credentials_lock);
	memcpy(&this->remote_credentials, token, sizeof(audit_token_t));
	pthread_rwlock_unlock(&this->remote_credentials_lock);
}

- (void)copyRemoteCredentials: (audit_token_t*)outToken
{
	XPC_THIS_DECL(connection);
	pthread_rwlock_rdlock(&this->remote_credentials_lock);
	memcpy(outToken, &this->remote_credentials, sizeof(audit_token_t));
	pthread_rwlock_unlock(&this->remote_credentials_lock);
}

@end

//
// C API
//

XPC_EXPORT
xpc_connection_t xpc_connection_create(const char* name, dispatch_queue_t targetq) {
	return [[XPC_CLASS(connection) alloc] initAsClientForService: name queue: targetq];
};

XPC_EXPORT
xpc_connection_t xpc_connection_create_mach_service(const char* name, dispatch_queue_t targetq, uint64_t flags) {
	if (flags & XPC_CONNECTION_MACH_SERVICE_LISTENER) {
		return xpc_connection_create_listener(name, targetq);
	} else {
		xpc_connection_t connection = [[XPC_CLASS(connection) alloc] initAsClientForService: name queue: targetq];
		if (connection) {
			struct xpc_connection_s* storage = (struct xpc_connection_s*)connection;
			storage->requires_privileged_service = (flags & XPC_CONNECTION_MACH_SERVICE_PRIVILEGED) != 0;
		}
		return connection;
	}
};

XPC_EXPORT
xpc_connection_t xpc_connection_create_from_endpoint(xpc_endpoint_t xendpoint) {
	TO_OBJC_CHECKED(endpoint, xendpoint, endpoint) {
		return [[XPC_CLASS(connection) alloc] initWithEndpoint: endpoint];
	}
	return NULL;
};

XPC_EXPORT
void xpc_connection_set_target_queue(xpc_connection_t xconn, dispatch_queue_t targetq) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		conn.targetQueue = targetq;
	}
};

XPC_EXPORT
void xpc_connection_set_event_handler(xpc_connection_t xconn, xpc_handler_t handler) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		conn.eventHandler = handler;
	}
};

XPC_EXPORT
void xpc_connection_suspend(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		return [conn suspend];
	}
};

XPC_EXPORT
void xpc_connection_resume(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		return [conn resume];
	}
};

XPC_EXPORT
void xpc_connection_send_message(xpc_connection_t xconn, xpc_object_t xmsg) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		TO_OBJC_CHECKED(dictionary, xmsg, msg) {
			return [conn sendMessage: msg];
		}
	}
};

XPC_EXPORT
void xpc_connection_send_barrier(xpc_connection_t xconn, dispatch_block_t barrier) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		return [conn enqueueSendBarrier: barrier];
	}
};

XPC_EXPORT
void xpc_connection_send_message_with_reply(xpc_connection_t xconn, xpc_object_t xmsg, dispatch_queue_t replyq, xpc_handler_t handler) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		TO_OBJC_CHECKED(dictionary, xmsg, msg) {
			return [conn sendMessage: msg queue: replyq withReply: handler];
		}
	}
};

XPC_EXPORT
xpc_object_t xpc_connection_send_message_with_reply_sync(xpc_connection_t xconn, xpc_object_t xmsg) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		TO_OBJC_CHECKED(dictionary, xmsg, msg) {
			return [conn sendMessageWithSynchronousReply: msg];
		}
	}
	return NULL;
};

XPC_EXPORT
int xpc_connection_set_peer_code_signing_requirement(xpc_connection_t xconn, const char* requirement) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		struct xpc_connection_s* this = (struct xpc_connection_s*)conn;
		void* compiled = _xpc_requirement_create(requirement);
		if (!compiled) {
			return EINVAL;
		}
		_xpc_requirement_release(this->peer_requirement);
		this->peer_requirement = compiled;
		return 0;
	}
	return EINVAL;
}

// For Foundation's service listener, whose peers arrive from xpc_main already
// connected: whether the process at the other end meets the requirement.
XPC_EXPORT
bool _xpc_connection_peer_meets_requirement(xpc_connection_t xconn, const char* requirement) {
	void* compiled = _xpc_requirement_create(requirement);
	if (!compiled) {
		return false;
	}
	audit_token_t token;
	xpc_connection_get_audit_token(xconn, &token);
	bool met = _xpc_requirement_met(compiled, &token);
	_xpc_requirement_release(compiled);
	return met;
}

XPC_EXPORT
void xpc_connection_cancel(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		set_invalidation_reason(conn, "xpc_connection_cancel()");
		return [conn cancel];
	}
};

XPC_EXPORT
char* xpc_connection_copy_invalidation_reason(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		struct xpc_connection_s* connection = (struct xpc_connection_s*)conn;
		const char* reason = __atomic_load_n(&connection->invalidation_reason, __ATOMIC_ACQUIRE);
		return reason != NULL ? strdup(reason) : NULL;
	}
	return NULL;
}

XPC_EXPORT
const char* xpc_connection_get_name(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		return conn.serviceName;
	}
	return NULL;
};

void audit_token_to_au32(audit_token_t atoken, uid_t* auidp, uid_t* euidp, gid_t* egidp, uid_t* ruidp, gid_t* rgidp, pid_t* pidp, au_asid_t* asidp, au_tid_t* tidp);

XPC_EXPORT
uid_t xpc_connection_get_euid(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		audit_token_t token;
		uid_t euid;
		[conn copyRemoteCredentials: &token];
		audit_token_to_au32(token, NULL, &euid, NULL, NULL, NULL, NULL, NULL, NULL);
		return euid;
	}
	return UID_MAX;
};

XPC_EXPORT
gid_t xpc_connection_get_egid(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		audit_token_t token;
		gid_t egid;
		[conn copyRemoteCredentials: &token];
		audit_token_to_au32(token, NULL, NULL, &egid, NULL, NULL, NULL, NULL, NULL);
		return egid;
	}
	return GID_MAX;
};

XPC_EXPORT
pid_t xpc_connection_get_pid(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		audit_token_t token;
		pid_t pid;
		[conn copyRemoteCredentials: &token];
		audit_token_to_au32(token, NULL, NULL, NULL, NULL, NULL, &pid, NULL, NULL);
		return pid;
	}
	return -1;
};

XPC_EXPORT
au_asid_t xpc_connection_get_asid(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		audit_token_t token;
		au_asid_t asid;
		[conn copyRemoteCredentials: &token];
		audit_token_to_au32(token, NULL, NULL, NULL, NULL, NULL, NULL, &asid, NULL);
		return asid;
	}
	return AU_ASSIGN_ASID;
};

XPC_EXPORT
void xpc_connection_set_context(xpc_connection_t xconn, void* context) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		conn.userContext = context;
	}
};

XPC_EXPORT
void* xpc_connection_get_context(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		return conn.userContext;
	}
	return NULL;
};

XPC_EXPORT
void xpc_connection_set_finalizer_f(xpc_connection_t xconn, xpc_finalizer_t finalizer) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		conn.finalizer = finalizer;
	}
};

XPC_EXPORT
void xpc_connection_set_legacy(xpc_connection_t xconn) {
	xpc_stub();
};

XPC_EXPORT
void xpc_connection_set_privileged(xpc_connection_t xconn) {
	xpc_stub();
};

XPC_EXPORT
void xpc_connection_activate(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		[conn activateConsumingSuspension: YES];
	}
};

XPC_EXPORT
void xpc_connection_set_target_uid(xpc_connection_t xconn, uid_t uid) {
	xpc_stub();
};

// Selects the instance of a service that declares _MultipleInstances, by UUID.
// Connections with the same UUID reach the same process, as on macOS 26.7.3
// (test framework-xpc-instances.c).
static void xpc_connection_select_instance(xpc_connection_t xconn, const uint8_t* uuid) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		struct xpc_connection_s* this = (struct xpc_connection_s*)conn;
		if (uuid == NULL) {
			this->has_instance = false;
			return;
		}
		uuid_copy(this->instance, uuid);
		this->has_instance = true;
	}
}

XPC_EXPORT
void xpc_connection_set_instance(xpc_connection_t xconn, uuid_t uuid) {
	xpc_connection_select_instance(xconn, uuid);
};

XPC_EXPORT
xpc_object_t xpc_connection_copy_entitlement_value(xpc_connection_t xconn, const char* entitlement) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		audit_token_t token;
		[conn copyRemoteCredentials: &token];
		return xpc_copy_entitlement_for_token(entitlement, &token);
	}
	return NULL;
};

//
// private C API
//

XPC_EXPORT
void _xpc_connection_set_event_handler_f(xpc_connection_t xconn, void (*handler)(xpc_object_t event, void* context)) {
	// unsure about the parameters to the handler
	// maybe the second parameter to the handler is actually the connection object?
	xpc_stub();
};

XPC_EXPORT
char* xpc_connection_copy_bundle_id(xpc_connection_t xconn) {
	// returns a string that must be freed
	xpc_stub();
	return NULL;
};

XPC_EXPORT
xpc_connection_t xpc_connection_create_listener(const char* name, dispatch_queue_t queue) {
	return [[XPC_CLASS(connection) alloc] initAsServerForService: name queue: queue];
};

XPC_EXPORT
void xpc_connection_enable_sim2host_4sim(xpc_connection_t xconn) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		struct xpc_connection_s* this = (struct xpc_connection_s*)conn;
		atomic_store_explicit(&this->sim2host, true, memory_order_relaxed);
	}
};

XPC_EXPORT
void xpc_connection_enable_termination_imminent_event(xpc_connection_t xconn) {
	xpc_stub();
};

XPC_EXPORT
void xpc_connection_get_audit_token(xpc_connection_t xconn, audit_token_t* out_token) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		[conn copyRemoteCredentials: out_token];
	}
};

XPC_EXPORT
uint8_t xpc_connection_get_bs_type(xpc_connection_t xconn) {
	xpc_stub();
	return 0;
};

XPC_EXPORT
void xpc_connection_get_instance(xpc_connection_t xconn, uint8_t* out_uuid) {
	TO_OBJC_CHECKED(connection, xconn, conn) {
		struct xpc_connection_s* this = (struct xpc_connection_s*)conn;
		if (this->has_instance) {
			uuid_copy(out_uuid, this->instance);
		} else {
			uuid_clear(out_uuid);
		}
	}
};

XPC_EXPORT
bool xpc_connection_is_extension(xpc_connection_t xconn) {
	return false;
};

// Sends a signal to the process at the other end of the connection
// (test framework-xpc-instances.c). Its process ID is known once a message
// from it has arrived; before that there is nobody to signal.
XPC_EXPORT
void xpc_connection_kill(xpc_connection_t xconn, int signal) {
	pid_t pid = xpc_connection_get_pid(xconn);
	if (pid > 0) {
		kill(pid, signal);
	}
};

XPC_EXPORT
void xpc_connection_send_notification(xpc_connection_t xconn, xpc_object_t details) {
	// TODO: proper no-importance sending
	xpc_connection_send_message(xconn, details);
};

XPC_EXPORT
void xpc_connection_set_bootstrap(xpc_connection_t xconn, xpc_object_t bootstrap) {
	xpc_stub();
};

XPC_EXPORT
void xpc_connection_set_bs_type(xpc_connection_t xconn, uint8_t type) {
	xpc_stub();
};

XPC_EXPORT
void xpc_connection_set_event_channel(xpc_connection_t xconn, const char* channel_name) {
	// parameter 2 is a guess
	xpc_stub();
};

XPC_EXPORT
void xpc_connection_set_non_launching(xpc_connection_t xconn, bool non_launching) {
	xpc_stub();
};

XPC_EXPORT
void __xpc_connection_set_logging(xpc_connection_t xconn, bool enabled) {
	(void)xconn;
	(void)enabled;
};

XPC_EXPORT
void xpc_connection_set_oneshot_instance(xpc_connection_t xconn, const uint8_t* uuid) {
	xpc_connection_select_instance(xconn, uuid);
};

XPC_EXPORT
void xpc_connection_set_qos_class_fallback(xpc_connection_t xconn, dispatch_qos_class_t qos_class) {
	xpc_stub();
};

XPC_EXPORT
void xpc_connection_set_qos_class_floor(xpc_connection_t xconn, dispatch_qos_class_t qos_class, int relative_priority) {
	xpc_stub();
};
