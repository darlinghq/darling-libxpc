/* Just enough of <xpc/objects/base.h> to build the binary plist reader of
 * src/plist.m on Linux, with clang's support for the GCC Objective-C runtime. */
#ifndef BPLIST_STUB_BASE_H
#define BPLIST_STUB_BASE_H

#include <stddef.h>
#include <stdint.h>

typedef unsigned long NSUInteger;
typedef signed char BOOL;
#define YES ((BOOL)1)
#define NO ((BOOL)0)
#define nil ((id)0)
#define NSUIntegerMax (~0UL)
#define XPC_PACKED __attribute__((packed))
#define OS_ENUM(name, type, ...) typedef type name##_t; enum { __VA_ARGS__ }

struct xpc_object_s {
	Class isa;
	long refs; /* negative: a global object */
};

extern long live_objects;

__attribute__((objc_root_class))
@interface xpc_object {
@public
	Class isa;
}
+ (instancetype)alloc;
+ (instancetype)new;
+ (Class)class;
+ (NSUInteger)instanceSize;
- (instancetype)init;
- (instancetype)retain;
- (void)release;
- (void)dealloc;
- (BOOL)isKindOfClass: (Class)aClass;
@end

#define XPC_CLASS(name) xpc_##name
#define XPC_CLASS_DECL(name) @class xpc_##name
#define XPC_CAST(name, object) ((XPC_CLASS(name)*)object)
#define XPC_CLASS_INTERFACE(name) XPC_CLASS(name) : XPC_CLASS(object)
#define XPC_CLASS_HEADER(name) + (NSUInteger)instanceSize { return sizeof(struct xpc_##name##_s); }
#define XPC_THIS_DECL(name) struct xpc_##name##_s* this = (struct xpc_##name##_s*)self

#endif
