/**
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Darling developers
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

#include "ctest-plus.h"
#include <xpc/private.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

// private SPI with no public prototype
extern void xpc_service_kickstart_with_flags(void* service, uint64_t flags);
extern void xpc_service_instance_set_use_sec_transition_shims(void* instance);

CTEST(missing_symbols, array_create_empty) {
	xpc_object_t array = xpc_array_create_empty();
	ASSERT_NOT_NULL(array);
	ASSERT_EQUAL_PTR(XPC_TYPE_ARRAY, xpc_get_type(array));
	ASSERT_EQUAL_U(0, xpc_array_get_count(array));
	xpc_array_append_value(array, xpc_null_create());
	ASSERT_EQUAL_U(1, xpc_array_get_count(array));
	xpc_release(array);
};

CTEST(missing_symbols, invalidation_reason_null_until_invalidated) {
	dispatch_queue_t queue = dispatch_queue_create("libxpc.test.invalidation", NULL);
	xpc_connection_t conn = xpc_connection_create(NULL, queue);
	xpc_connection_set_event_handler(conn, ^(xpc_object_t event) {});
	ASSERT_NULL(xpc_connection_copy_invalidation_reason(conn));
	xpc_connection_resume(conn);
	ASSERT_NULL(xpc_connection_copy_invalidation_reason(conn));
	xpc_connection_cancel(conn);
	char* reason = xpc_connection_copy_invalidation_reason(conn);
	ASSERT_NOT_NULL(reason);
	ASSERT_TRUE(strstr(reason, "xpc_connection_cancel") != NULL);
	free(reason);
	// each call returns its own copy
	char* again = xpc_connection_copy_invalidation_reason(conn);
	ASSERT_NOT_NULL(again);
	free(again);
	dispatch_sync(queue, ^{});
	xpc_release(conn);
	dispatch_release(queue);
};

CTEST(missing_symbols, invalidation_reason_names_missing_service) {
	dispatch_queue_t queue = dispatch_queue_create("libxpc.test.invalidation2", NULL);
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	xpc_connection_t conn = xpc_connection_create_mach_service("org.darlinghq.test.no-such-service", queue, 0);
	xpc_connection_set_event_handler(conn, ^(xpc_object_t event) {
		if (event == XPC_ERROR_CONNECTION_INVALID) {
			dispatch_semaphore_signal(done);
		}
	});
	xpc_connection_resume(conn);
	ASSERT_EQUAL(0, dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)));
	char* reason = xpc_connection_copy_invalidation_reason(conn);
	ASSERT_NOT_NULL(reason);
	ASSERT_TRUE(strstr(reason, "could not be found") != NULL);
	free(reason);
	xpc_release(conn);
	dispatch_release(queue);
	dispatch_release(done);
};

CTEST(missing_symbols, peer_code_signing_requirement_error) {
	ASSERT_NOT_NULL(XPC_ERROR_PEER_CODE_SIGNING_REQUIREMENT);
	ASSERT_EQUAL_PTR(XPC_TYPE_ERROR, xpc_get_type(XPC_ERROR_PEER_CODE_SIGNING_REQUIREMENT));
	ASSERT_TRUE(XPC_ERROR_PEER_CODE_SIGNING_REQUIREMENT != XPC_ERROR_CONNECTION_INVALID);
	ASSERT_TRUE(XPC_ERROR_PEER_CODE_SIGNING_REQUIREMENT != XPC_ERROR_CONNECTION_INTERRUPTED);
};

CTEST(missing_symbols, mach_send_once_type_exists) {
	ASSERT_NOT_NULL(XPC_TYPE_MACH_SEND_ONCE);
	ASSERT_STR("OS_xpc_mach_send_once", xpc_type_get_name(XPC_TYPE_MACH_SEND_ONCE));
	ASSERT_TRUE(XPC_TYPE_MACH_SEND_ONCE != XPC_TYPE_MACH_SEND);
};

// the stubs only log; they must not crash or change state
CTEST(missing_symbols, service_stubs_do_not_crash) {
	xpc_service_kickstart_with_flags(NULL, 0);
	xpc_service_instance_set_use_sec_transition_shims(NULL);
};

extern int launch_service_stats_enable(void);
extern int launch_service_stats_disable(void);
extern xpc_object_t _launch_service_stats_copy_impl(void);

// launchd keeps no service statistics: enabling or disabling fails with ENOSYS, and no statistics are returned
CTEST(missing_symbols, launch_service_stats_unsupported) {
	ASSERT_EQUAL(ENOSYS, launch_service_stats_enable());
	ASSERT_EQUAL(ENOSYS, launch_service_stats_disable());
	ASSERT_NULL(_launch_service_stats_copy_impl());
};
