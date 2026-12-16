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

#import <xpc/objects/service.h>
#import <xpc/objects/service_instance.h>
#import <xpc/private.h>
#import <xpc/private/bundle.h>
#import <xpc/util.h>
#import <xpc/xpc.h>
#include <bootstrap.h>
#include <os/lock.h>
#include <stdio.h>

XPC_CLASS_SYMBOL_DECL(service);

OS_OBJECT_NONLAZY_CLASS
@implementation XPC_CLASS(service)

XPC_CLASS_HEADER(service);

@end

//
// private C API
//

XPC_EXPORT
void xpc_service_attach(xpc_service_t xservice, bool run, bool kill) {
	xpc_stub();
};

XPC_EXPORT
xpc_service_t xpc_service_create(int flags, const char* name, uint64_t handle, dispatch_queue_t queue) {
	xpc_stub();
	return NULL;
};

XPC_EXPORT
xpc_service_t xpc_service_create_from_specifier(const char* specifier, dispatch_queue_t queue) {
	xpc_stub();
	return NULL;
};

XPC_EXPORT
const char* xpc_service_get_rendezvous_token(xpc_service_t xservice) {
	xpc_stub();
	return NULL;
};

XPC_EXPORT
void xpc_service_kickstart(xpc_service_t xservice, bool suspended, bool kill) {
	xpc_stub();
};

XPC_EXPORT
void xpc_service_set_attach_handler(xpc_service_t xservice, void (^handler)(xpc_service_instance_t xinstance)) {
	xpc_stub();
};

XPC_EXPORT
void _xpc_service_last_xref_cancel(xpc_service_t xservice) {
	xpc_stub();
};

XPC_EXPORT
void xpc_handle_service() {
	// i have no clue what the types for the 3 arguments to this function are
	xpc_stub();
};

XPC_EXPORT
void xpc_handle_subservice(const char* name, xpc_connection_handler_t handler) {
	if (!name || !*name || !handler) {
		return;
	}

	@autoreleasepool {
		xpc_object_t bundle = xpc_bundle_create_main();
		if (!bundle) {
			return;
		}
		xpc_bundle_resolve_sync(bundle);
		xpc_object_t info = xpc_bundle_get_info_dictionary(bundle);
		xpc_object_t service = xpc_bundle_get_xpcservice_dictionary(bundle);
		xpc_object_t subservices = xpc_dictionary_get_dictionary(service, "_AdditionalSubServices");
		const char* identifier = xpc_dictionary_get_string(info, "CFBundleIdentifier");
		name_t endpoint;
		bool declared = identifier && xpc_dictionary_get_bool(subservices, name) &&
			snprintf(endpoint, sizeof(endpoint), "%s.%s", identifier, name) < (int)sizeof(endpoint);
		xpc_release(bundle);
		if (!declared) {
			return;
		}

		// Keep the listener for the life of the service and check in only once.
		static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
		static xpc_object_t listeners;
		os_unfair_lock_lock(&lock);
		if (!listeners) {
			listeners = xpc_dictionary_create(NULL, NULL, 0);
		}
		if (!listeners || xpc_dictionary_get_value(listeners, endpoint)) {
			os_unfair_lock_unlock(&lock);
			return;
		}

		xpc_connection_t listener = xpc_connection_create_listener(endpoint, NULL);
		if (!listener) {
			os_unfair_lock_unlock(&lock);
			return;
		}
		xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
			if (xpc_get_type(event) == XPC_TYPE_CONNECTION) {
				handler((xpc_connection_t)event);
			}
		});
		xpc_dictionary_set_value(listeners, endpoint, listener);
		os_unfair_lock_unlock(&lock);

		// XPC dictionaries hold connections weakly. Keep the creation reference.
		xpc_connection_activate(listener);
	}
}
