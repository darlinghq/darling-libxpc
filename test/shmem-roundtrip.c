/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Lubos Dolezel
 */

#include <dlfcn.h>
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xpc/xpc.h>

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
		return 1; \
	} \
} while (0)

static bool checkRegion(void *address, vm_prot_t current)
{
	mach_vm_address_t location = (uintptr_t)address;
	mach_vm_size_t size = 0;
	vm_region_basic_info_data_64_t info = {0};
	mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
	mach_port_t name = MACH_PORT_NULL;
	kern_return_t status = mach_vm_region(mach_task_self(), &location, &size, VM_REGION_BASIC_INFO_64,
	                                     (vm_region_info_t)&info, &count, &name);
	if (MACH_PORT_VALID(name))
		mach_port_deallocate(mach_task_self(), name);
	bool valid = status == KERN_SUCCESS && location == (uintptr_t)address &&
	             info.protection == current && info.max_protection == VM_PROT_READ;
	if (!valid)
		fprintf(stderr, "read-only mapping: region=%d protection=%d expected=%d maximum=%d\n",
		        status, info.protection, current, info.max_protection);
	return valid;
}

static bool protectionIsReadOnly(void *address, size_t length)
{
	const mach_vm_address_t location = (uintptr_t)address;
	const mach_port_t task = mach_task_self();
	const bool initial = checkRegion(address, VM_PROT_READ);
	const kern_return_t write = mach_vm_protect(task, location, length, FALSE, VM_PROT_READ | VM_PROT_WRITE);
	const kern_return_t execute = mach_vm_protect(task, location, length, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
	const kern_return_t lower = mach_vm_protect(task, location, length, FALSE, VM_PROT_NONE);
	const bool inaccessible = lower == KERN_SUCCESS && checkRegion(address, VM_PROT_NONE);
	const kern_return_t restore = mach_vm_protect(task, location, length, FALSE, VM_PROT_READ);
	const bool restored = restore == KERN_SUCCESS && checkRegion(address, VM_PROT_READ);
	if (write != KERN_PROTECTION_FAILURE || execute != KERN_PROTECTION_FAILURE)
		fprintf(stderr, "read-only mapping: write upgrade=%d execute upgrade=%d\n", write, execute);
	if (lower != KERN_SUCCESS || restore != KERN_SUCCESS)
		fprintf(stderr, "read-only mapping: remove read=%d restore read=%d\n", lower, restore);
	return initial && inaccessible && restored &&
	       write == KERN_PROTECTION_FAILURE && execute == KERN_PROTECTION_FAILURE;
}

int main(void)
{
	xpc_object_t (*create)(void *, size_t) = dlsym(RTLD_DEFAULT, "xpc_shmem_create");
	size_t (*map)(xpc_object_t, void **) = dlsym(RTLD_DEFAULT, "xpc_shmem_map");
	size_t (*length)(xpc_object_t) = dlsym(RTLD_DEFAULT, "xpc_shmem_get_length");
	xpc_object_t (*readonlyCreate)(const void *, size_t) = dlsym(RTLD_DEFAULT, "xpc_shmem_create_readonly");
	CHECK(create && map && length && readonlyCreate);

	size_t page = (size_t)getpagesize();
	mach_vm_address_t address = 0;
	CHECK(mach_vm_allocate(mach_task_self(), &address, 2 * page, VM_FLAGS_ANYWHERE) == KERN_SUCCESS);
	uint8_t *source = (uint8_t *)(uintptr_t)address;
	source[5] = 41;
	source[page + 8] = 97;
	xpc_object_t writable = create(source, page + 16);
	CHECK(writable && xpc_get_type(writable) == XPC_TYPE_SHMEM);
	CHECK(length(writable) == 2 * page);
	xpc_object_t readonly = readonlyCreate(source, page);
	CHECK(readonly && length(readonly) == page);

	dispatch_queue_t queue = dispatch_queue_create("shmem-roundtrip", DISPATCH_QUEUE_SERIAL);
	xpc_connection_t listener = xpc_connection_create(NULL, queue);
	CHECK(listener);
	xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
		if (xpc_get_type(peer) != XPC_TYPE_CONNECTION)
			return;
		xpc_connection_set_event_handler(peer, ^(xpc_object_t request) {
			if (xpc_get_type(request) != XPC_TYPE_DICTIONARY)
				return;
			xpc_object_t reply = xpc_dictionary_create_reply(request);
			xpc_object_t writableView = xpc_dictionary_get_value(request, "writable");
			xpc_object_t readonlyView = xpc_dictionary_get_value(request, "readonly");
			if (writableView && readonlyView) {
				xpc_dictionary_set_value(reply, "writable", writableView);
				xpc_dictionary_set_value(reply, "readonly", readonlyView);
			}
			xpc_connection_send_message(peer, reply);
			xpc_release(reply);
		});
		xpc_connection_resume(peer);
	});
	xpc_connection_resume(listener);
	xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
	CHECK(endpoint);
	xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
	CHECK(client);
	xpc_connection_set_event_handler(client, ^(xpc_object_t event) { (void)event; });
	xpc_connection_resume(client);
	xpc_release(endpoint);

	xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
	xpc_dictionary_set_value(message, "writable", writable);
	xpc_dictionary_set_value(message, "readonly", readonly);
	xpc_object_t received = xpc_connection_send_message_with_reply_sync(client, message);
	CHECK(received && xpc_get_type(received) == XPC_TYPE_DICTIONARY);
	xpc_object_t remoteWritable = xpc_dictionary_get_value(received, "writable");
	xpc_object_t remoteReadonly = xpc_dictionary_get_value(received, "readonly");
	CHECK(remoteWritable && remoteReadonly && length(remoteWritable) == 2 * page);

	void *rw = NULL, *ro = NULL;
	CHECK(map(remoteWritable, &rw) == 2 * page && rw);
	CHECK(map(remoteReadonly, &ro) == page && ro);
	CHECK(protectionIsReadOnly(ro, page));
	CHECK(((uint8_t *)rw)[page + 8] == 97 && ((const uint8_t *)ro)[5] == 41);
	((uint8_t *)rw)[5] = 52;
	CHECK(source[5] == 52 && ((const uint8_t *)ro)[5] == 52);
	source[5] = 73;
	CHECK(((uint8_t *)rw)[5] == 73 && ((const uint8_t *)ro)[5] == 73);

	munmap(ro, page);
	munmap(rw, 2 * page);
	xpc_release(received);
	xpc_release(message);
	xpc_connection_cancel(client);
	xpc_connection_cancel(listener);
	xpc_release(client);
	xpc_release(listener);
	dispatch_release(queue);
	xpc_release(writable);
	xpc_release(readonly);
	mach_vm_deallocate(mach_task_self(), address, 2 * page);
	puts("PASS XPC shared memory transport and protection");
	return 0;
}
