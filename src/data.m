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

#import <xpc/objects/data.h>
#import <xpc/util.h>
#define __DISPATCH_INDIRECT__
#import <dispatch/data_private.h>
#import <xpc/xpc.h>
#import <xpc/serialization.h>

#include <mach/mach_vm.h>

// Apple's libxpc serializes data objects up to this many bytes inline. A larger data object is sent as a
// memory entry port, and the serialized form holds only the type and the length.
#define XPC_DATA_INLINE_MAX 0x4000

XPC_CLASS_SYMBOL_DECL(data);

OS_OBJECT_NONLAZY_CLASS
@implementation XPC_CLASS(data)

XPC_CLASS_HEADER(data);

- (char*)xpcDescription
{
	char* output = NULL;
	asprintf(&output, "<%s: %p, %zu byte%s>", xpc_class_name(self), self, self.length, self.length == 1 ? "" : "s");
	return output;
}

- (void)dealloc
{
	XPC_THIS_DECL(data);
	dispatch_release(this->data);
	[super dealloc];
}

- (const void*)bytes
{
	XPC_THIS_DECL(data);
	return dispatch_data_get_flattened_bytes_4libxpc(this->data);
}

- (NSUInteger)length
{
	XPC_THIS_DECL(data);
	return dispatch_data_get_size(this->data);
}

- (instancetype)initWithBytes: (const void*)bytes length: (NSUInteger)length
{
	if (self = [super init]) {
		XPC_THIS_DECL(data);
		this->data = dispatch_data_create(bytes, length, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
	}
	return self;
}

- (instancetype)initWithDispatchData: (dispatch_data_t)data
{
	if (self = [super init]) {
		XPC_THIS_DECL(data);
		this->data = data;
		dispatch_retain(this->data);
	}
	return self;
}

- (NSUInteger)getBytes: (void*)buffer length: (NSUInteger)length
{
	XPC_THIS_DECL(data);
	length = MIN(length, self.length);
	memcpy(buffer, self.bytes, length);
	return length;
}

- (void)replaceBytesWithBytes: (const void*)bytes length: (NSUInteger)length
{
	XPC_THIS_DECL(data);
	dispatch_release(this->data);
	this->data = dispatch_data_create(bytes, length, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
}

- (NSUInteger)hash
{
	XPC_THIS_DECL(data);
	__block NSUInteger result = 0;
	dispatch_data_apply(this->data, ^bool (dispatch_data_t region, size_t offset, const void* buffer, size_t size) {
		result += xpc_raw_data_hash(buffer, size);
		return true;
	});
	return result;
}

@end

@implementation XPC_CLASS(data) (XPCSerialization)

- (BOOL)serializable
{
	return YES;
}

- (NSUInteger)serializationLength
{
	NSUInteger inlineLength = self.length > XPC_DATA_INLINE_MAX ? 0 : xpc_serial_padded_length(self.length);
	return xpc_serial_padded_length(sizeof(xpc_serial_type_t)) + xpc_serial_padded_length(sizeof(uint32_t)) + inlineLength;
}

+ (instancetype)deserialize: (XPC_CLASS(deserializer)*)deserializer
{
	XPC_CLASS(data)* result = nil;
	xpc_serial_type_t type = XPC_SERIAL_TYPE_INVALID;
	uint32_t length = 0;
	const void* region = NULL;

	if (![deserializer readU32: &type]) {
		goto error_out;
	}
	if (type != XPC_SERIAL_TYPE_DATA) {
		goto error_out;
	}

	if (![deserializer readU32: &length]) {
		goto error_out;
	}

	if (length > XPC_DATA_INLINE_MAX) {
		// Larger data arrives as a send right to a memory entry instead of inline bytes.
		mach_port_t entry = MACH_PORT_NULL;
		mach_vm_address_t address = 0;
		if (![deserializer readPort: &entry type: MACH_MSG_TYPE_PORT_SEND] || !MACH_PORT_VALID(entry)) {
			goto error_out;
		}
		kern_return_t status = mach_vm_map(mach_task_self(), &address, length, 0, VM_FLAGS_ANYWHERE, entry, 0, FALSE,
		                                   VM_PROT_READ, VM_PROT_READ, VM_INHERIT_NONE);
		xpc_mach_port_release_send_any(entry);
		if (status != KERN_SUCCESS) {
			goto error_out;
		}
		result = [[[self class] alloc] initWithBytes: (const void*)(uintptr_t)address length: length];
		mach_vm_deallocate(mach_task_self(), address, length);
		return result;
	}

	if (![deserializer consume: length region: &region]) {
		goto error_out;
	}

	result = [[[self class] alloc] initWithBytes: region length: length];

	return result;

error_out:
	if (result != nil) {
		[result release];
	}
	return nil;
}

- (BOOL)serialize: (XPC_CLASS(serializer)*)serializer
{
	XPC_THIS_DECL(data);
	uint32_t length = self.length;
	void* region = NULL;

	if (![serializer writeU32: XPC_SERIAL_TYPE_DATA]) {
		goto error_out;
	}

	if (![serializer writeU32: length]) {
		goto error_out;
	}

	if (length > XPC_DATA_INLINE_MAX) {
		// send a copy of the bytes as a read-only memory entry
		mach_vm_address_t address = 0;
		memory_object_size_t entryLength = length;
		mach_port_t entry = MACH_PORT_NULL;
		if (mach_vm_allocate(mach_task_self(), &address, length, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) {
			goto error_out;
		}
		[self getBytes: (void*)(uintptr_t)address length: length];
		kern_return_t status = mach_make_memory_entry_64(mach_task_self(), &entryLength, address, VM_PROT_READ, &entry,
		                                                 MACH_PORT_NULL);
		mach_vm_deallocate(mach_task_self(), address, length);
		if (status != KERN_SUCCESS || !MACH_PORT_VALID(entry)) {
			goto error_out;
		}
		if (entryLength < length || ![serializer writePort: entry type: MACH_MSG_TYPE_MOVE_SEND]) {
			xpc_mach_port_release_send_any(entry);
			goto error_out;
		}
		return YES;
	}

	if (![serializer reserve: length region: &region]) {
		goto error_out;
	}

	[self getBytes: region length: length];

	return YES;

error_out:
	return NO;
}

@end

//
// C API
//

XPC_EXPORT
xpc_object_t xpc_data_create(const void* bytes, size_t length) {
	return [[XPC_CLASS(data) alloc] initWithBytes: bytes length: length];
};

XPC_EXPORT
xpc_object_t xpc_data_create_with_dispatch_data(dispatch_data_t ddata) {
	return [[XPC_CLASS(data) alloc] initWithDispatchData: ddata];
};

XPC_EXPORT
size_t xpc_data_get_length(xpc_object_t xdata) {
	TO_OBJC_CHECKED(data, xdata, data) {
		return data.length;
	}
	return 0;
};

XPC_EXPORT
const void* xpc_data_get_bytes_ptr(xpc_object_t xdata) {
	TO_OBJC_CHECKED(data, xdata, data) {
		return data.bytes;
	}
	return NULL;
};

XPC_EXPORT
size_t xpc_data_get_bytes(xpc_object_t xdata, void* buffer, size_t offset, size_t length) {
	TO_OBJC_CHECKED(data, xdata, data) {
		return [data getBytes: ((char*)buffer + offset) length: length];
	}
	return 0;
};

//
// private C API
//

XPC_EXPORT
void _xpc_data_set_value(xpc_object_t xdata, const void* bytes, size_t length) {
	TO_OBJC_CHECKED(data, xdata, data) {
		[data replaceBytesWithBytes: bytes length: length];
	}
};

XPC_EXPORT
size_t xpc_data_get_inline_max(xpc_object_t xdata) {
	// not a stub
	// just returns 0
	return 0;
};
