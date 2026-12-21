/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Lubos Dolezel
 */

// xpc_shmem_create() and xpc_shmem_create_readonly() share the memory that starts at the
// given address, which need not be page aligned: xpc_shmem_map() must return a pointer to
// those bytes, not to the start of the page that contains them.

#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <xpc/xpc.h>

static size_t g_offset;

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "line %d (offset %zu): %s\n", __LINE__, g_offset, #condition); \
		return 1; \
	} \
} while (0)

// Not in the public headers; looked up at run time as the other shared-memory tests do.
static xpc_object_t (*readonlyCreate)(const void*, size_t);

// Unmaps whole pages, so that the test does not depend on how unaligned ranges are unmapped.
static kern_return_t unmap(void* address, size_t length)
{
	mach_vm_address_t start = mach_vm_trunc_page((uintptr_t)address);
	mach_vm_address_t end = mach_vm_round_page((uintptr_t)address + length);
	return mach_vm_deallocate(mach_task_self(), start, end - start);
}

static int checkOffset(size_t offset, size_t length)
{
	const size_t page = vm_page_size;
	mach_vm_address_t address = 0;
	g_offset = offset;
	CHECK(mach_vm_allocate(mach_task_self(), &address, 2 * page, VM_FLAGS_ANYWHERE) == KERN_SUCCESS);
	uint8_t* base = (uint8_t*)(uintptr_t)address;
	uint8_t* source = base + offset;
	for (size_t i = 0; i < 2 * page; i++)
		base[i] = (uint8_t)(i * 7 + 1);

	xpc_object_t writable = xpc_shmem_create(source, length);
	CHECK(writable && xpc_get_type(writable) == XPC_TYPE_SHMEM);
	void* mapped = NULL;
	size_t mappedLength = xpc_shmem_map(writable, &mapped);
	CHECK(mapped && mappedLength >= length);
	CHECK(memcmp(mapped, source, length) == 0);
	// The mapping and the original region are the same memory.
	((uint8_t*)mapped)[0] = 0xa5;
	CHECK(source[0] == 0xa5);
	source[length - 1] = 0x5a;
	CHECK(((uint8_t*)mapped)[length - 1] == 0x5a);
	CHECK(unmap(mapped, mappedLength) == KERN_SUCCESS);
	xpc_release(writable);

	xpc_object_t readonly = readonlyCreate(source, length);
	CHECK(readonly && xpc_get_type(readonly) == XPC_TYPE_SHMEM);
	mapped = NULL;
	mappedLength = xpc_shmem_map(readonly, &mapped);
	CHECK(mapped && mappedLength >= length);
	CHECK(memcmp(mapped, source, length) == 0);
	CHECK(unmap(mapped, mappedLength) == KERN_SUCCESS);
	xpc_release(readonly);

	CHECK(mach_vm_deallocate(mach_task_self(), address, 2 * page) == KERN_SUCCESS);
	return 0;
}

int main(void)
{
	readonlyCreate = dlsym(RTLD_DEFAULT, "xpc_shmem_create_readonly");
	if (!readonlyCreate) {
		fprintf(stderr, "xpc_shmem_create_readonly is missing\n");
		return 1;
	}

	// Page aligned, a small offset, and an offset with a region that continues on the next page.
	if (checkOffset(0, 64) || checkOffset(8, 56) || checkOffset(vm_page_size - 16, 48))
		return 1;

	printf("PASS\n");
	return 0;
}
