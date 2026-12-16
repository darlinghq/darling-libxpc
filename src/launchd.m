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

#import <xpc/xpc.h>
#import <launch.h>
#import <xpc/util.h>
#import <xpc/private.h>
#import <xpc/launchd.h>
#import <xpc/launch-errors.h>
#import <xpc/private/pipe.h>
#include <bootstrap.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#import <xpc/launchd_defs.h>
#import <xpc/objects/bundle.h>
#import <xpc/private/pipe.h>
#import <servers/bootstrap.h>
#include <errno.h>
#include <string.h>

/* Launchd owns this request and identifies the user from the Mach audit token. */
static int user_service_request(const char* name, unsigned int operation, xpc_object_t* reply) {
	if (!name || !*name) {
		return EINVAL;
	}

	xpc_bundle_services_register_loaded();
	xpc_pipe_t pipe = xpc_pipe_create_from_port(bootstrap_port, 0);
	if (!pipe) {
		return EPIPE;
	}

	xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0);
	if (!request) {
		xpc_release(pipe);
		return ENOMEM;
	}
	xpc_dictionary_set_uint64(request, XPC_PROCESS_ROUTINE_KEY_OP, operation);
	xpc_dictionary_set_string(request, XPC_PROCESS_ROUTINE_KEY_NAME, name);

	int status = xpc_pipe_routine(pipe, request, reply);
	xpc_release(request);
	xpc_release(pipe);
	if (status == 0) {
		status = *reply ? (int)xpc_dictionary_get_uint64(*reply, XPC_PROCESS_ROUTINE_KEY_ERROR) : EIO;
	}
	return status;
}

//
// private C API
//

struct some_launch_service_stats_struct;

XPC_EXPORT
xpc_object_t _launch_msg2(xpc_object_t request, int type, uint64_t handle) {
	// `request` is probably a dictionary
	// valid values for `type`: 0, 1, 2, 3
	// `handle` can be a normal value or it can be UINT64_MAX (only matters when `type` == )
	// returns a uint64 object
	xpc_stub();
	return NULL;
};

static int launchServiceStatsRequest(enum xpc_launch_service_stats_routine operation,
		const char* monitor, uint32_t capacity, uint32_t version, xpc_object_t* output) {
	if (!monitor || !*monitor || (operation != XPC_LAUNCH_SERVICE_STATS_DISABLE && !capacity)) {
		return EINVAL;
	}
	xpc_pipe_t pipe = xpc_pipe_create_from_port(bootstrap_port, 0);
	if (!pipe) {
		return EIO;
	}
	xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0);
	if (!request) {
		xpc_release(pipe);
		return ENOMEM;
	}
	xpc_dictionary_set_uint64(request, XPC_PROCESS_ROUTINE_KEY_OP, operation);
	xpc_dictionary_set_string(request, XPC_LAUNCH_SERVICE_STATS_MONITOR, monitor);
	if (operation != XPC_LAUNCH_SERVICE_STATS_DISABLE) {
		xpc_dictionary_set_uint64(request, XPC_LAUNCH_SERVICE_STATS_CAPACITY, capacity);
	}
	if (operation == XPC_LAUNCH_SERVICE_STATS_COPY) {
		xpc_dictionary_set_uint64(request, XPC_LAUNCH_SERVICE_STATS_VERSION, version);
	}

	xpc_object_t reply = NULL;
	int transport = xpc_pipe_routine(pipe, request, &reply);
	xpc_release(request);
	xpc_release(pipe);
	if (transport || !reply) {
		if (reply) {
			xpc_release(reply);
		}
		return EIO;
	}

	xpc_object_t status = xpc_dictionary_get_value(reply, XPC_PROCESS_ROUTINE_KEY_ERROR);
	uint64_t error = status && xpc_get_type(status) == XPC_TYPE_UINT64 ? xpc_uint64_get_value(status) : EIO;
	if (error || !output) {
		xpc_release(reply);
	} else {
		*output = reply;
	}
	return error <= INT_MAX ? (int)error : EIO;
}

XPC_EXPORT
int launch_service_stats_enable(const char* monitor, uint32_t capacity) {
	return launchServiceStatsRequest(XPC_LAUNCH_SERVICE_STATS_ENABLE, monitor, capacity, 0, NULL);
}

XPC_EXPORT
int launch_service_stats_disable(const char* monitor) {
	return launchServiceStatsRequest(XPC_LAUNCH_SERVICE_STATS_DISABLE, monitor, 0, 0, NULL);
}

struct launchServiceStatsRecordV6 {
	uint64_t spawnTimestamp;
	uint64_t exitTimestamp;
	uint32_t labelIndex;
	int32_t pid;
	uint32_t timeToRelaunch;
	uint8_t exitNamespace;
	uint64_t exitCode;
	uint32_t lifetimePeakFootprint;
	uint32_t intervalPeakFootprint;
	uint8_t reserved[14];
} __attribute__((packed));

_Static_assert(sizeof(struct launchServiceStatsRecordV6) == 59, "version 6 record size");

struct launchServiceStatsResultV6 {
	xpc_object_t labels;
	struct launchServiceStatsRecordV6* records;
	uint32_t count;
	uint32_t dropped;
};

XPC_EXPORT
int _launch_service_stats_copy_impl(const char* monitor, uint32_t capacity, void* result, uint32_t version) {
	if (!result || version < 2 || version > 6) {
		return EINVAL;
	}
	xpc_object_t reply = NULL;
	int error = launchServiceStatsRequest(XPC_LAUNCH_SERVICE_STATS_COPY, monitor, capacity, version, &reply);
	if (error) {
		return error;
	}
	if (version != 6) {
		xpc_release(reply);
		return XPC_LAUNCH_ERROR_ROUTINE_UNAVAILABLE;
	}

	xpc_object_t labels = xpc_dictionary_get_value(reply, XPC_LAUNCH_SERVICE_STATS_LABELS);
	xpc_object_t records = xpc_dictionary_get_value(reply, XPC_LAUNCH_SERVICE_STATS_RECORDS);
	if (!labels || xpc_get_type(labels) != XPC_TYPE_ARRAY || !records || xpc_get_type(records) != XPC_TYPE_ARRAY) {
		xpc_release(reply);
		return EIO;
	}
	size_t count = xpc_array_get_count(records);
	size_t labelCount = xpc_array_get_count(labels);
	uint64_t dropped = xpc_dictionary_get_uint64(reply, XPC_LAUNCH_SERVICE_STATS_DROPPED);
	if (count > capacity || dropped > UINT32_MAX) {
		xpc_release(reply);
		return EIO;
	}

	struct launchServiceStatsRecordV6* decoded = count ? calloc(count, sizeof(*decoded)) : NULL;
	if (count && !decoded) {
		xpc_release(reply);
		return ENOMEM;
	}
	for (size_t i = 0; i < count; ++i) {
		xpc_object_t record = xpc_array_get_value(records, i);
		if (!record || xpc_get_type(record) != XPC_TYPE_DICTIONARY) {
			error = EIO;
			break;
		}
		uint64_t label = xpc_dictionary_get_uint64(record, XPC_LAUNCH_SERVICE_STATS_LABEL_INDEX);
		uint64_t pid = xpc_dictionary_get_uint64(record, XPC_PROCESS_ROUTINE_KEY_PID);
		uint64_t exitNamespace = xpc_dictionary_get_uint64(record, XPC_LAUNCH_SERVICE_STATS_EXIT_NAMESPACE);
		uint64_t timeToRelaunch = xpc_dictionary_get_uint64(record, XPC_LAUNCH_SERVICE_STATS_TIME_TO_RELAUNCH);
		if (label >= labelCount || label > UINT32_MAX || pid > INT32_MAX || !pid ||
				exitNamespace > UINT8_MAX || timeToRelaunch > UINT32_MAX || !xpc_array_get_string(labels, label)) {
			error = EIO;
			break;
		}
		decoded[i] = (struct launchServiceStatsRecordV6){
			.spawnTimestamp = xpc_dictionary_get_uint64(record, XPC_LAUNCH_SERVICE_STATS_SPAWN_TIME),
			.exitTimestamp = xpc_dictionary_get_uint64(record, XPC_LAUNCH_SERVICE_STATS_EXIT_TIME),
			.labelIndex = (uint32_t)label,
			.pid = (int32_t)pid,
			.timeToRelaunch = (uint32_t)timeToRelaunch,
			.exitNamespace = (uint8_t)exitNamespace,
			.exitCode = xpc_dictionary_get_uint64(record, XPC_LAUNCH_SERVICE_STATS_EXIT_CODE),
		};
	}
	if (error) {
		free(decoded);
	} else {
		*(struct launchServiceStatsResultV6*)result = (struct launchServiceStatsResultV6){
			.labels = xpc_retain(labels),
			.records = decoded,
			.count = (uint32_t)count,
			.dropped = (uint32_t)dropped,
		};
	}
	xpc_release(reply);
	return error;
}

XPC_EXPORT
int _launch_service_stats_copy_4ppse_impl(struct some_launch_service_stats_struct* launch_service_stats, int type) {
	// no clue what the structure layout is
	// `type` MUST be 2 or else the function crashes
	// the return type seems to be a status code
	xpc_stub();
	return -1;
};

XPC_EXPORT
int launch_activate_socket(const char* key, int** fds, size_t* count) {
	xpc_stub();
	return -1;
};

XPC_EXPORT
int launch_add_external_service(int handle, const char* path, xpc_object_t overlay) {
	// `overlay` is probably a dictionary
	// no clue what type of value `handle` is other than some integer
	xpc_stub();
	return -1;
};

XPC_EXPORT
int launch_bootout_user_service_4coresim(const char* name) {
	xpc_object_t reply = NULL;
	int status = user_service_request(name, XPC_PROCESS_REMOVE_USER_SERVICE, &reply);
	if (reply) {
		xpc_release(reply);
	}
	return status;
};

XPC_EXPORT
xpc_object_t launch_copy_busy_extension_instances(const char** names, size_t name_count) {
	// returns an array
	xpc_stub();
	return NULL;
};

XPC_EXPORT
xpc_object_t launch_copy_endpoints_properties_for_pid(pid_t pid) {
	// returns a dictionary
	xpc_stub();
	return NULL;
};

XPC_EXPORT
xpc_object_t launch_copy_extension_properties(xpc_connection_t xconn) {
	// returns a dictionary
	xpc_stub();
	return NULL;
};

XPC_EXPORT
xpc_object_t launch_copy_extension_properties_for_pid(pid_t pid) {
	// returns a dictionary
	xpc_stub();
	return NULL;
};

XPC_EXPORT
xpc_object_t launch_copy_properties_for_pid_4assertiond(pid_t pid) {
	// returns a dictionary
	xpc_stub();
	return NULL;
};

XPC_EXPORT
int launch_create_persona(uid_t uid, uint64_t flags) {
	xpc_stub();
	return -1;
};

XPC_EXPORT
int launch_destroy_persona(int handle) {
	xpc_stub();
	return -1;
};

XPC_EXPORT
int launch_disable_directory(const char* path) {
	xpc_stub();
	return -1;
};

XPC_EXPORT
int launch_enable_directory(const char* path) {
	xpc_stub();
	return -1;
};

XPC_EXPORT
void launch_extension_check_in_live_4UIKit(void) {
	xpc_stub();
};

XPC_EXPORT const char* launch_extension_property_bundle_id = "XPCExtensionBundleIdentifier";
XPC_EXPORT const char* launch_extension_property_host_bundle_id = "XPCExtensionHostBundleIdentifier";
XPC_EXPORT const char* launch_extension_property_host_pid = "XPCExtensionHostPID";
XPC_EXPORT const char* launch_extension_property_path = "XPCExtensionPath";
XPC_EXPORT const char* launch_extension_property_pid = "XPCExtensionPID";
XPC_EXPORT const char* launch_extension_property_version = "XPCExtensionBundleVersion";
XPC_EXPORT const char* launch_extension_property_xpc_bundle = "XPCExtensionXPCBundle";

XPC_EXPORT
int launch_get_service_enabled(const char* name, bool* out_loaded, bool* out_enabled) {
	xpc_stub();
	return -1;
};

XPC_EXPORT
int launch_get_system_service_enabled(const char* name, bool* out_loaded, bool* out_enabled) {
	xpc_stub();
	return -1;
};

XPC_EXPORT
char* launch_path_for_user_service_4coresim(const char* name) {
	// returns a string that must be freed
	xpc_stub();
	return NULL;
};

XPC_EXPORT const char* launch_perfcheck_property_endpoint_active = "XPCServiceEndpointActive";
XPC_EXPORT const char* launch_perfcheck_property_endpoint_event = "XPCServiceEndpointEvent";
XPC_EXPORT const char* launch_perfcheck_property_endpoint_name = "XPCServiceEndpointName";
XPC_EXPORT const char* launch_perfcheck_property_endpoint_needs_activation = "XPCServiceEndpointNeedsActivation";
XPC_EXPORT const char* launch_perfcheck_property_endpoints = "XPCServiceEndpoints";

XPC_EXPORT
void launch_remove_external_service(const char* name, const char* version, dispatch_queue_t queue, void (^callback)(int error)) {
	xpc_stub();
};

XPC_EXPORT
int launch_service_stats_disable_4ppse(void) {
	xpc_stub();
	return -1;
};

XPC_EXPORT
int launch_service_stats_enable_4ppse(void) {
	xpc_stub();
	return -1;
};

XPC_EXPORT
bool launch_service_stats_is_enabled_4ppse() {
	xpc_stub();
	return -1;
};

XPC_EXPORT
int launch_set_service_enabled(const char* name, bool enabled) {
	xpc_stub();
	return -1;
};

XPC_EXPORT
int launch_set_system_service_enabled(const char* name, bool enabled) {
	xpc_stub();
	return -1;
};

XPC_EXPORT
char* launch_version_for_user_service_4coresim(const char* name) {
	xpc_object_t reply = NULL;
	int status = user_service_request(name, XPC_PROCESS_GET_USER_SERVICE_VERSION, &reply);
	char* result = NULL;
	if (status == 0) {
		const char* version = xpc_dictionary_get_string(reply, XPC_PROCESS_ROUTINE_KEY_VERSION);
		if (version) {
			result = strdup(version);
		}
	}
	if (reply) {
		xpc_release(reply);
	}
	return result;
};

xpc_object_t ld2xpc(launch_data_t data);

static void launch_data_dict_iterator(launch_data_t value, const char* key, void* context) {
	xpc_object_t* result = context;
	xpc_object_t xpc_value = ld2xpc(value);
	xpc_dictionary_set_value(*result, key, xpc_value);
};

// this function isn't present in the official libxpc,
// so i'm guessing that it's actually an inline function
XPC_EXPORT
xpc_object_t ld2xpc(launch_data_t data) {
	xpc_object_t result = NULL;

	switch (launch_data_get_type(data)) {
		case LAUNCH_DATA_DICTIONARY: {
			result = xpc_dictionary_create(NULL, NULL, 0);
			launch_data_dict_iterate(data, launch_data_dict_iterator, &result);
		} break;

		case LAUNCH_DATA_ARRAY: {
			size_t length = launch_data_array_get_count(data);
			result = xpc_array_create(NULL, 0);
			for (size_t i = 0; i < length; ++i) {
				xpc_array_append_value(result, ld2xpc(launch_data_array_get_index(data, i)));
			}
		} break;

		case LAUNCH_DATA_FD: {
			result = xpc_fd_create(launch_data_get_fd(data));
		} break;

		case LAUNCH_DATA_INTEGER: {
			result = xpc_int64_create(launch_data_get_integer(data));
		} break;

		case LAUNCH_DATA_REAL: {
			result = xpc_double_create(launch_data_get_real(data));
		} break;

		case LAUNCH_DATA_BOOL: {
			result = xpc_bool_create(launch_data_get_bool(data));
		} break;

		case LAUNCH_DATA_STRING: {
			result = xpc_string_create(launch_data_get_string(data));
		} break;

		case LAUNCH_DATA_OPAQUE: {
			result = xpc_data_create(launch_data_get_opaque(data), launch_data_get_opaque_size(data));
		} break;

		case LAUNCH_DATA_ERRNO: {
			result = xpc_int64_create(launch_data_get_errno(data));
		} break;

		case LAUNCH_DATA_MACHPORT: {
			// NOTE: i have verified that the contained port does in fact always hold a receive right, so this is the right XPC class to use
			result = xpc_mach_recv_create(launch_data_get_machport(data));
		} break;
	}

	return result;
};

XPC_EXPORT
kern_return_t xpc_call_wakeup(mach_port_t port, int status) {
	xpc_stub();
	return -1;
};
