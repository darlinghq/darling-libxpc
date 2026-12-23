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
#import <xpc/connection.h>
#import <xpc/launchd_defs.h>
#import <xpc/private/pipe.h>
#import <bootstrap.h>

#include <errno.h>
#include <limits.h>
#include <string.h>
#include <bootstrap.h>
#include <os/lock.h>
#include <stdio.h>

XPC_CLASS_SYMBOL_DECL(service);

OS_OBJECT_NONLAZY_CLASS
@implementation XPC_CLASS(service)

XPC_CLASS_HEADER(service);

- (void)dealloc {
	XPC_THIS_DECL(service);
	free(this->name);
	[super dealloc];
}

@end

static xpc_service_t create_service(unsigned int domain, uint64_t handle, const char* name) {
	if (!name || !*name || strnlen(name, NAME_MAX + 1) > NAME_MAX) {
		return NULL;
	}

	char* copy = strdup(name);
	if (!copy) {
		return NULL;
	}

	XPC_CLASS(service)* service = [[XPC_CLASS(service) alloc] init];
	if (!service) {
		free(copy);
		return NULL;
	}

	struct xpc_service_s* storage = (struct xpc_service_s*)service;
	storage->name = copy;
	storage->domain = domain;
	storage->handle = handle;
	return (xpc_service_t)service;
}

//
// private C API
//

XPC_EXPORT
void xpc_service_attach(xpc_service_t xservice, bool run, bool kill) {
	xpc_stub();
};

XPC_EXPORT
xpc_service_t xpc_service_create(int flags, const char* name, uint64_t handle, dispatch_queue_t queue) {
	(void)queue;
	unsigned int domain = flags == 1 ? XPC_SERVICE_DOMAIN_PROCESS : XPC_SERVICE_DOMAIN_CURRENT;
	return create_service(domain, handle, name);
}

XPC_EXPORT
xpc_service_t xpc_service_create_from_specifier(const char* specifier, dispatch_queue_t queue) {
	(void)queue;
	if (!specifier) {
		return NULL;
	}

	const char* separator = strchr(specifier, '/');
	if (!separator) {
		return NULL;
	}

	size_t prefix = separator - specifier;
	const char* rest = separator + 1;
	if (prefix == 6 && memcmp(specifier, "system", 6) == 0) {
		return strchr(rest, '/') ? NULL : create_service(XPC_SERVICE_DOMAIN_SYSTEM, 0, rest);
	}

	unsigned int domain;
	if (prefix == 4 && memcmp(specifier, "user", 4) == 0) {
		domain = XPC_SERVICE_DOMAIN_USER;
	} else if (prefix == 3 && memcmp(specifier, "gui", 3) == 0) {
		domain = XPC_SERVICE_DOMAIN_GUI;
	} else if (prefix == 3 && memcmp(specifier, "pid", 3) == 0) {
		domain = XPC_SERVICE_DOMAIN_PROCESS;
	} else {
		return NULL;
	}

	uint32_t handle = 0;
	const char* digit = rest;
	for (; *digit >= '0' && *digit <= '9'; digit++) {
		unsigned int value = *digit - '0';
		if (handle > (UINT32_MAX - value) / 10) {
			return NULL;
		}
		handle = handle * 10 + value;
	}

	if (digit == rest || *digit != '/' || strchr(digit + 1, '/')) {
		return NULL;
	}
	if (domain == XPC_SERVICE_DOMAIN_PROCESS && (handle == 0 || handle > INT_MAX)) {
		return NULL;
	}

	return create_service(domain, handle, digit + 1);
}

XPC_EXPORT
const char* xpc_service_get_rendezvous_token(xpc_service_t xservice) {
	xpc_stub();
	return NULL;
};

XPC_EXPORT
int xpc_service_kickstart_with_flags(xpc_service_t xservice, uint64_t flags) {
	TO_OBJC_CHECKED_ON_FAIL(service, xservice, service) {
		return EINVAL;
	}

	struct xpc_service_s* storage = (struct xpc_service_s*)service;
	xpc_pipe_t pipe = xpc_pipe_create_from_port(bootstrap_port, 0);
	if (!pipe) {
		return EIO;
	}

	xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0);
	xpc_dictionary_set_uint64(request, XPC_PROCESS_ROUTINE_KEY_OP, XPC_PROCESS_SERVICE_KICKSTART);
	xpc_dictionary_set_uint64(request, XPC_PROCESS_ROUTINE_KEY_TYPE, storage->domain);
	xpc_dictionary_set_uint64(request, XPC_PROCESS_ROUTINE_KEY_HANDLE, storage->handle);
	xpc_dictionary_set_uint64(request, XPC_PROCESS_ROUTINE_KEY_FLAGS, flags);
	xpc_dictionary_set_string(request, XPC_PROCESS_ROUTINE_KEY_NAME, storage->name);

	xpc_object_t reply = NULL;
	int error = xpc_pipe_routine(pipe, request, &reply);
	xpc_release(request);
	xpc_release(pipe);

	if (error) {
		error = EIO;
	} else {
		xpc_object_t status = reply ? xpc_dictionary_get_value(reply, XPC_PROCESS_ROUTINE_KEY_ERROR) : NULL;
		error = status && xpc_get_type(status) == XPC_TYPE_UINT64 ? (int)xpc_uint64_get_value(status) : EIO;
	}
	if (reply) {
		xpc_release(reply);
	}
	return error;
}

XPC_EXPORT
void xpc_service_kickstart(xpc_service_t xservice, bool suspended, bool kill) {
	uint64_t flags = (suspended ? XPC_SERVICE_KICKSTART_SUSPENDED : 0) |
		(kill ? XPC_SERVICE_KICKSTART_REPLACE : 0);
	(void)xpc_service_kickstart_with_flags(xservice, flags);
}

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
