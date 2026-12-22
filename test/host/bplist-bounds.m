/* Host test of the property list readers of src/plist.m. The XPC classes they
 * fill are replaced by the fakes below, which store but do not convert: Base64
 * text is kept as it is. The parser, its element class and the binary reader are
 * the real ones, extracted by run-bplist-bounds.sh. */
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <xpc/objects/base.h>

long live_objects;
/* A reader without limits expands shared references until memory runs out, and
 * a forked child has no AddressSanitizer RSS limit: end the case here instead. */
static size_t live_bytes;
#define MAX_LIVE_OBJECTS (1 << 19)
#define MAX_LIVE_BYTES ((size_t)1 << 28)

@implementation xpc_object
+ (instancetype)alloc {
	struct xpc_object_s* object = calloc(1, [self instanceSize]);
	object->isa = self;
	object->refs = 1;
	if (++live_objects > MAX_LIVE_OBJECTS) abort();
	return (id)object;
}
+ (instancetype)new { return [[self alloc] init]; }
+ (Class)class { return self; }
+ (NSUInteger)instanceSize { return sizeof(struct xpc_object_s); }
- (instancetype)init { return self; }
- (instancetype)retain {
	struct xpc_object_s* object = (struct xpc_object_s*)self;
	if (object->refs > 0) object->refs++;
	return self;
}
- (void)release {
	struct xpc_object_s* object = (struct xpc_object_s*)self;
	if (object->refs > 0 && --object->refs == 0) [self dealloc];
}
- (void)dealloc {
	live_objects--;
	free(self);
}
- (BOOL)isKindOfClass: (Class)aClass { return ((struct xpc_object_s*)self)->isa == aClass; }
@end

/* a value of any scalar kind, and the bytes of data, strings and UUIDs */
struct value_s { struct xpc_object_s base; int64_t integer; double real; size_t length; char* bytes; };
@interface xpc_value : xpc_object
- (void)setBytes: (const void*)bytes length: (size_t)length;
@end
@implementation xpc_value
+ (NSUInteger)instanceSize { return sizeof(struct value_s); }
- (void)setBytes: (const void*)bytes length: (size_t)length {
	struct value_s* this = (struct value_s*)self;
	if ((live_bytes += length) > MAX_LIVE_BYTES) abort();
	this->length = length;
	this->bytes = calloc(1, length + 1);
	memcpy(this->bytes, bytes, length);
}
- (void)dealloc {
	if (((struct value_s*)self)->bytes) live_bytes -= ((struct value_s*)self)->length;
	free(((struct value_s*)self)->bytes);
	[super dealloc];
}
@end

static struct value_s null_object, true_object, false_object;

@interface xpc_null : xpc_value
+ (instancetype)null;
@end
@implementation xpc_null
+ (instancetype)null { return (id)&null_object; }
@end
@interface xpc_bool : xpc_value
+ (instancetype)boolForValue: (BOOL)value;
@end
@implementation xpc_bool
+ (instancetype)boolForValue: (BOOL)value { return (id)(value ? &true_object : &false_object); }
@end
@interface xpc_int64 : xpc_value
- (instancetype)initWithValue: (int64_t)value;
@end
@implementation xpc_int64
- (instancetype)initWithValue: (int64_t)value { ((struct value_s*)self)->integer = value; return self; }
@end
@interface xpc_uint64 : xpc_value
- (instancetype)initWithValue: (uint64_t)value;
@end
@implementation xpc_uint64
- (instancetype)initWithValue: (uint64_t)value { ((struct value_s*)self)->integer = value; return self; }
@end
@interface xpc_double : xpc_value
- (instancetype)initWithValue: (double)value;
@end
@implementation xpc_double
- (instancetype)initWithValue: (double)value { ((struct value_s*)self)->real = value; return self; }
@end
@interface xpc_date : xpc_value
- (instancetype)initWithAbsoluteValue: (double)value;
- (instancetype)initWithValue: (int64_t)value;
@end
@implementation xpc_date
- (instancetype)initWithAbsoluteValue: (double)value { ((struct value_s*)self)->real = value; return self; }
- (instancetype)initWithValue: (int64_t)value { ((struct value_s*)self)->integer = value; return self; }
@end
@class fake_dispatch_data;
@interface xpc_data : xpc_value
- (instancetype)initWithBytes: (const void*)bytes length: (NSUInteger)length;
- (instancetype)initWithDispatchData: (fake_dispatch_data*)data;
@end
@implementation xpc_data
- (instancetype)initWithBytes: (const void*)bytes length: (NSUInteger)length { [self setBytes: bytes length: length]; return self; }
- (instancetype)initWithDispatchData: (fake_dispatch_data*)data {
	struct value_s* source = (struct value_s*)data;
	[self setBytes: source->bytes length: source->length];
	return self;
}
@end
@interface xpc_string : xpc_value
- (instancetype)initWithCString: (const char*)string byteLength: (NSUInteger)length;
- (const char*)CString;
- (NSUInteger)byteLength;
- (void)appendString: (const char*)string length: (NSUInteger)length;
@end
@implementation xpc_string
- (instancetype)initWithCString: (const char*)string byteLength: (NSUInteger)length { [self setBytes: string length: length]; return self; }
- (const char*)CString { return ((struct value_s*)self)->bytes; }
- (instancetype)init { [self setBytes: "" length: 0]; return self; }
- (NSUInteger)byteLength { return ((struct value_s*)self)->length; }
- (void)appendString: (const char*)string length: (NSUInteger)length {
	struct value_s* this = (struct value_s*)self;
	live_bytes += length;
	this->bytes = realloc(this->bytes, this->length + length + 1);
	memcpy(this->bytes + this->length, string, length);
	this->length += length;
	this->bytes[this->length] = '\0';
}
@end
typedef unsigned char uuid_t[16];
@interface xpc_uuid : xpc_value
- (instancetype)initWithBytes: (const unsigned char*)bytes;
@end
@implementation xpc_uuid
- (instancetype)initWithBytes: (const unsigned char*)bytes { [self setBytes: bytes length: 16]; return self; }
@end

struct list_s { struct xpc_object_s base; size_t count; id* values; char** keys; };
@interface xpc_array : xpc_object
- (void)addObject: (id)object;
- (void)append: (id)object key: (const char*)key;
@end
@implementation xpc_array
+ (NSUInteger)instanceSize { return sizeof(struct list_s); }
- (void)append: (id)object key: (const char*)key {
	struct list_s* this = (struct list_s*)self;
	/* doubling, so that large containers stay quick */
	if ((this->count & (this->count - 1)) == 0) {
		size_t capacity = this->count ? this->count * 2 : 1;
		this->values = realloc(this->values, capacity * sizeof(id));
		this->keys = realloc(this->keys, capacity * sizeof(char*));
	}
	this->values[this->count] = [object retain];
	this->keys[this->count] = key ? strdup(key) : NULL;
	this->count++;
}
- (void)addObject: (id)object { [self append: object key: NULL]; }
- (void)dealloc {
	struct list_s* this = (struct list_s*)self;
	for (size_t i = 0; i < this->count; i++) {
		[this->values[i] release];
		free(this->keys[i]);
	}
	free(this->values);
	free(this->keys);
	[super dealloc];
}
@end
@interface xpc_dictionary : xpc_array
- (void)setObject: (id)object forKey: (const char*)key;
@end
@implementation xpc_dictionary
/* the real dictionary takes strlen() of the key, so a NULL key crashes it */
- (void)setObject: (id)object forKey: (const char*)key { if (!key) abort(); [self append: object key: key]; }
@end

#define TO_OBJC_CHECKED(className, origName, objcName) \
	xpc_##className* objcName = (xpc_##className*)origName; \
	if ([objcName isKindOfClass: [xpc_##className class]])

/* big-endian reads */
static uint64_t big_endian(const void* base, size_t offset, int bytes) {
	const uint8_t* p = (const uint8_t*)base + offset;
	uint64_t value = 0;
	for (int i = 0; i < bytes; i++) value = value << 8 | p[i];
	return value;
}
/* assertions as in a release build */
#define xpc_assert(x)
#define OS_OBJECT_NONLAZY_CLASS
#define NSEC_PER_SEC 1000000000LL
static const char* strnstr(const char* haystack, const char* needle, size_t length) {
	size_t wanted = strlen(needle);
	for (; length >= wanted && *haystack; haystack++, length--)
		if (memcmp(haystack, needle, wanted) == 0) return haystack;
	return NULL;
}

#define OSReadBigInt16(base, offset) ((uint16_t)big_endian(base, offset, 2))
#define OSReadBigInt32(base, offset) ((uint32_t)big_endian(base, offset, 4))
#define OSReadBigInt64(base, offset) big_endian(base, offset, 8)
#define OSSwapBigToHostInt32(value) __builtin_bswap32(value)
#define OSSwapBigToHostInt64(value) __builtin_bswap64(value)
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

/* the two conversions libdispatch does for the reader */
@interface fake_dispatch_data : xpc_value
@end
@implementation fake_dispatch_data
@end
typedef fake_dispatch_data* dispatch_data_t;
#define DISPATCH_DATA_DESTRUCTOR_NONE 0
#define DISPATCH_DATA_FORMAT_TYPE_UTF16BE 0
#define DISPATCH_DATA_FORMAT_TYPE_UTF8 1
#define DISPATCH_DATA_FORMAT_TYPE_BASE64 2
#define DISPATCH_DATA_FORMAT_TYPE_NONE 3
#define dispatch_release(data) [data release]
static dispatch_data_t dispatch_data_create(const void* bytes, size_t length, void* queue, int destructor) {
	(void)queue; (void)destructor;
	dispatch_data_t data = [fake_dispatch_data new];
	[data setBytes: bytes length: length];
	return data;
}
static dispatch_data_t dispatch_data_create_with_transform(dispatch_data_t data, int from, int to) {
	(void)to;
	struct value_s* in = (struct value_s*)data;
	char* out = malloc(in->length * 2 + 1);
	size_t n = 0;
	if (from == DISPATCH_DATA_FORMAT_TYPE_BASE64) {
		/* as libdispatch: skips '\n', '\t' and ' ', fails on other characters; the text is kept undecoded */
		for (size_t i = 0; i < in->length; i++) {
			char c = in->bytes[i];
			if (c == '\n' || c == '\t' || c == ' ') continue;
			if (!c || !strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=", c)) { free(out); return nil; }
			out[n++] = c;
		}
		dispatch_data_t text = dispatch_data_create(out, n, NULL, 0);
		free(out);
		return text;
	}
	for (size_t i = 0; i + 1 < in->length; i += 2) {
		uint32_t c = (uint32_t)big_endian(in->bytes, i, 2);
		if (c >= 0xd800 && c < 0xe000) { free(out); return nil; } /* surrogates: not needed here */
		if (c < 0x80) {
			out[n++] = c;
		} else if (c < 0x800) {
			out[n++] = 0xc0 | c >> 6; out[n++] = 0x80 | (c & 0x3f);
		} else {
			out[n++] = 0xe0 | c >> 12; out[n++] = 0x80 | (c >> 6 & 0x3f); out[n++] = 0x80 | (c & 0x3f);
		}
	}
	dispatch_data_t result = dispatch_data_create(out, n, NULL, 0);
	free(out);
	return result;
}
static const void* dispatch_data_get_flattened_bytes_4libxpc(dispatch_data_t data) { return ((struct value_s*)data)->bytes; }
static size_t dispatch_data_get_size(dispatch_data_t data) { return ((struct value_s*)data)->length; }

typedef id xpc_object_t;

#include <xpc/plist.h>
#include EXTRACTED

#include "bplist-bounds-cases.h"
