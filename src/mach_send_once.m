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

#import <xpc/objects/mach_send_once.h>
#import <xpc/xpc.h>
#import <xpc/util.h>

XPC_CLASS_SYMBOL_DECL(mach_send_once);

// The object type that holds a send-once right (the counterpart of mach_send for a right that can be used for one message).
// Only the type exists for now: nothing in libxpc creates one yet, so xpc_get_type() can compare against it.
OS_OBJECT_NONLAZY_CLASS
@implementation XPC_CLASS(mach_send_once)

XPC_CLASS_HEADER(mach_send_once);

- (void)dealloc
{
	XPC_THIS_DECL(mach_send_once);
	if (MACH_PORT_VALID(this->port)) {
		xpc_mach_port_release_send_once(this->port);
	}
	[super dealloc];
}

- (char*)xpcDescription
{
	char* output = NULL;
	asprintf(&output, "<%s: port = %d>", xpc_class_name(self), self.port);
	return output;
}

- (mach_port_t)port
{
	XPC_THIS_DECL(mach_send_once);
	return this->port;
}

- (instancetype)initWithPortNoCopy: (mach_port_t)port
{
	if (self = [super init]) {
		XPC_THIS_DECL(mach_send_once);
		this->port = port;
	}
	return self;
}

- (mach_port_t)extractPort
{
	XPC_THIS_DECL(mach_send_once);
	mach_port_t port = this->port;
	this->port = MACH_PORT_NULL;
	return port;
}

@end
