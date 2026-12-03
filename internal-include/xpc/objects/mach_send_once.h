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

#ifndef _XPC_OBJECTS_MACH_SEND_ONCE_H_
#define _XPC_OBJECTS_MACH_SEND_ONCE_H_

#import <xpc/objects/base.h>
#import <mach/mach_port.h>

XPC_IGNORE_DUPLICATE_PROTOCOL_PUSH;
XPC_CLASS_DECL(mach_send_once);
XPC_IGNORE_DUPLICATE_PROTOCOL_POP;

struct xpc_mach_send_once_s {
	struct xpc_object_s base;
	mach_port_t port;
};

@interface XPC_CLASS_INTERFACE(mach_send_once)

@property(readonly) mach_port_t port;

// NOTE: this initializer takes ownership of the send-once right passed in
- (instancetype)initWithPortNoCopy: (mach_port_t)port;

// Hands the right to the caller; the object no longer owns it.
- (mach_port_t)extractPort;

@end

#endif // _XPC_OBJECTS_MACH_SEND_ONCE_H_
