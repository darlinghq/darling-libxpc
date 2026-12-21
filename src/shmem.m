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

#import <xpc/objects/shmem.h>
#import <xpc/serialization.h>
#import <xpc/util.h>
#import <xpc/xpc.h>
#include <mach/mach_vm.h>

XPC_CLASS_SYMBOL_DECL(shmem);

OS_OBJECT_NONLAZY_CLASS
@implementation XPC_CLASS(shmem)

XPC_CLASS_HEADER(shmem);

- (instancetype)initWithMemoryEntry: (mach_port_t)port length: (size_t)length
{
	if (self = [super init]) {
		XPC_THIS_DECL(shmem);
		this->port = port;
		this->length = length;
	}
	return self;
}

- (void)dealloc
{
	XPC_THIS_DECL(shmem);
	xpc_mach_port_release_send_any(this->port);
	[super dealloc];
}

@end

@implementation XPC_CLASS(shmem) (XPCSerialization)

- (BOOL)serializable
{
	return YES;
}

- (NSUInteger)serializationLength
{
	return xpc_serial_padded_length(sizeof(xpc_serial_type_t) + sizeof(uint64_t));
}

+ (instancetype)deserialize: (XPC_CLASS(deserializer)*)deserializer
{
	uint32_t type;
	uint64_t length;
	mach_port_t port;
	if (![deserializer readU32: &type] || type != XPC_SERIAL_TYPE_SHMEM ||
	    ![deserializer readU64: &length] || length == 0 || length > SIZE_MAX ||
	    ![deserializer readPort: &port type: MACH_MSG_TYPE_PORT_SEND] || !MACH_PORT_VALID(port))
		return nil;

	XPC_CLASS(shmem)* object = [[self alloc] initWithMemoryEntry: port length: (size_t)length];
	if (!object)
		xpc_mach_port_release_send_any(port);
	return object;
}

- (BOOL)serialize: (XPC_CLASS(serializer)*)serializer
{
	XPC_THIS_DECL(shmem);
	return [serializer writeU32: XPC_SERIAL_TYPE_SHMEM] &&
	       [serializer writeU64: this->length] &&
	       [serializer writePort: this->port type: MACH_MSG_TYPE_COPY_SEND];
}

@end

static xpc_object_t createSharedMemory(const void* region, size_t length, vm_prot_t protection)
{
	if (!region || !length)
		return NULL;

	mach_port_t entry = MACH_PORT_NULL;
	memory_object_size_t entryLength = length;
	// The region need not start on a page boundary. Record its offset into the first page in the entry, so that a
	// peer mapping the object sees the bytes at region rather than the start of the page that contains it.
	kern_return_t status = mach_make_memory_entry_64(mach_task_self(), &entryLength, (uintptr_t)region,
	                                                protection | MAP_MEM_USE_DATA_ADDR, &entry, MACH_PORT_NULL);
	if (status != KERN_SUCCESS)
		return NULL;
	// Never expose a truncated range as though it described the full region.
	if (!MACH_PORT_VALID(entry) || entryLength < length || entryLength > SIZE_MAX) {
		xpc_mach_port_release_send_any(entry);
		return NULL;
	}

	XPC_CLASS(shmem)* object = [[XPC_CLASS(shmem) alloc] initWithMemoryEntry: entry length: (size_t)entryLength];
	if (!object)
		xpc_mach_port_release_send_any(entry);
	return object;
}

XPC_EXPORT
xpc_object_t xpc_shmem_create(void* region, size_t length)
{
	return createSharedMemory(region, length, VM_PROT_READ | VM_PROT_WRITE);
}

XPC_EXPORT
size_t xpc_shmem_map(xpc_object_t xshmem, void** region)
{
	if (!region)
		return 0;
	*region = NULL;
	TO_OBJC_CHECKED(shmem, xshmem, shmem) {
		struct xpc_shmem_s* memory = (struct xpc_shmem_s*)shmem;
		mach_vm_address_t address = 0;
		vm_prot_t protection = VM_PROT_READ | VM_PROT_WRITE | VM_PROT_IS_MASK;
		kern_return_t status = mach_vm_map(mach_task_self(), &address, memory->length, 0,
		                                   VM_FLAGS_ANYWHERE | VM_FLAGS_RETURN_DATA_ADDR,
		                                   memory->port, 0, FALSE,
		                                   protection, protection, VM_INHERIT_DEFAULT);
		if (status == KERN_SUCCESS) {
			*region = (void*)(uintptr_t)address;
			return memory->length;
		}
	}
	return 0;
}

XPC_EXPORT
mach_port_t _xpc_shmem_get_mach_port(xpc_object_t xshmem)
{
	TO_OBJC_CHECKED(shmem, xshmem, shmem) {
		return ((struct xpc_shmem_s*)shmem)->port;
	}
	return MACH_PORT_NULL;
}

XPC_EXPORT
xpc_object_t xpc_shmem_create_readonly(const void* region, size_t length)
{
	return createSharedMemory(region, length, VM_PROT_READ);
}

XPC_EXPORT
size_t xpc_shmem_get_length(xpc_object_t xshmem)
{
	TO_OBJC_CHECKED(shmem, xshmem, shmem) {
		return ((struct xpc_shmem_s*)shmem)->length;
	}
	return 0;
}
