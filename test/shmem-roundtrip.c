/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Lubos Dolezel
 */

#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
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

static int protectionIsReadOnly(void *address)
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
	return status == KERN_SUCCESS && info.protection == VM_PROT_READ && info.max_protection == VM_PROT_READ;
}

int main(void)
{
	xpc_object_t (*create)(void *, size_t) = dlsym(RTLD_DEFAULT, "xpc_shmem_create");
	size_t (*map)(xpc_object_t, void **) = dlsym(RTLD_DEFAULT, "xpc_shmem_map");
	size_t (*length)(xpc_object_t) = dlsym(RTLD_DEFAULT, "xpc_shmem_get_length");
	xpc_object_t (*readonlyCreate)(const void *, size_t) = dlsym(RTLD_DEFAULT, "xpc_shmem_create_readonly");
	xpc_object_t (*pipeCreate)(mach_port_t, uint64_t) = dlsym(RTLD_DEFAULT, "xpc_pipe_create_from_port");
	int (*send)(xpc_object_t, xpc_object_t) = dlsym(RTLD_DEFAULT, "xpc_pipe_simpleroutine");
	int (*receive)(mach_port_t, xpc_object_t *, uint64_t) = dlsym(RTLD_DEFAULT, "xpc_pipe_receive");
	CHECK(create && map && length && readonlyCreate && pipeCreate && send && receive);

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

	mach_port_t port = MACH_PORT_NULL;
	CHECK(mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) == KERN_SUCCESS);
	CHECK(mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) == KERN_SUCCESS);
	xpc_object_t pipe = pipeCreate(port, 0);
	xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
	xpc_dictionary_set_value(message, "writable", writable);
	xpc_dictionary_set_value(message, "readonly", readonly);
	CHECK(pipe && send(pipe, message) == 0);

	xpc_object_t received = NULL;
	CHECK(receive(port, &received, 1) == 0 && received);
	xpc_object_t remoteWritable = xpc_dictionary_get_value(received, "writable");
	xpc_object_t remoteReadonly = xpc_dictionary_get_value(received, "readonly");
	CHECK(remoteWritable && remoteReadonly && length(remoteWritable) == 2 * page);

	void *rw = NULL, *ro = NULL;
	CHECK(map(remoteWritable, &rw) == 2 * page && rw);
	CHECK(map(remoteReadonly, &ro) == page && ro && protectionIsReadOnly(ro));
	CHECK(((uint8_t *)rw)[page + 8] == 97 && ((const uint8_t *)ro)[5] == 41);
	((uint8_t *)rw)[5] = 52;
	CHECK(source[5] == 52 && ((const uint8_t *)ro)[5] == 52);
	source[5] = 73;
	CHECK(((uint8_t *)rw)[5] == 73 && ((const uint8_t *)ro)[5] == 73);

	munmap(ro, page);
	munmap(rw, 2 * page);
	xpc_release(received);
	xpc_release(message);
	xpc_release(pipe);
	mach_port_deallocate(mach_task_self(), port);
	mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
	xpc_release(writable);
	xpc_release(readonly);
	mach_vm_deallocate(mach_task_self(), address, 2 * page);
	puts("PASS XPC shared memory transport and protection");
	return 0;
}
