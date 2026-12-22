/* Host test of the entitlement reading code of src/misc.m, with csops() and the
 * XPC objects replaced by fakes. run-entitlements-for-pid.sh extracts the code. */
#include <arpa/inet.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

typedef struct { unsigned int val[8]; } audit_token_t;
typedef struct { uint32_t magic, length; char data[]; } CS_GenericBlob;
#define CS_OPS_ENTITLEMENTS_BLOB 7
#define CSMAGIC_EMBEDDED_ENTITLEMENTS 0xfade7171

typedef struct fake_object { const void* type; int refs; char key[16]; struct fake_object* value; } *xpc_object_t;
typedef const void* xpc_type_t;
static const char dictionary_type, array_type, string_type;
#define XPC_TYPE_DICTIONARY (&dictionary_type)
#define XPC_EXPORT
#define xpc_stub() ((void)0)

static int live;

static xpc_object_t make(const void* type) {
	xpc_object_t o = calloc(1, sizeof(*o));
	o->type = type;
	o->refs = 1;
	live++;
	return o;
}
static void xpc_retain(xpc_object_t o) { o->refs++; }
static void xpc_release(xpc_object_t o) {
	if (--o->refs == 0) {
		if (o->value) xpc_release(o->value);
		live--;
		free(o);
	}
}
static xpc_type_t xpc_get_type(xpc_object_t o) { return o->type; }
static xpc_object_t xpc_dictionary_get_value(xpc_object_t o, const char* key) {
	return strcmp(o->key, key) == 0 ? o->value : NULL;
}
/* "dict:<key>" is a dictionary with one string, "array" an array, the rest garbage */
static xpc_object_t xpc_create_from_plist(const void* data, size_t length) {
	const char* text = data;
	if (length > 5 && memcmp(text, "dict:", 5) == 0 && length - 5 < 16) {
		xpc_object_t o = make(&dictionary_type);
		memcpy(o->key, text + 5, length - 5);
		o->value = make(&string_type);
		return o;
	}
	if (length == 5 && memcmp(text, "array", 5) == 0)
		return make(&array_type);
	return NULL;
}

/* what the kernel holds for the process being asked about */
static struct process {
	pid_t pid;
	int error;              /* every call fails with this */
	const char* plist;      /* NULL: no entitlements, the call succeeds and writes nothing */
	uint32_t magic;
	uint32_t header_length; /* 0: the true length */
	int second_call;        /* 1: entitlements gone, 2: blob shrunk, 3: blob grown */
} process;
static int calls;
static pid_t asked_pid;
static int asked_with_token;

static int answer(void* buffer, size_t size) {
	calls++;
	if (process.error) {
		errno = process.error;
		return -1;
	}
	if (!process.plist || (calls > 1 && process.second_call == 1))
		return 0;
	uint32_t length = 8 + (uint32_t)strlen(process.plist);
	uint32_t stated = process.header_length ? process.header_length : length;
	if (calls > 1 && process.second_call == 2)
		length = stated = length - 1;
	if (calls > 1 && process.second_call == 3)
		length = stated = length + 1;
	CS_GenericBlob header = { htonl(process.magic), htonl(stated) };
	if (size < length) {
		memcpy(buffer, &header, sizeof(header));
		((CS_GenericBlob*)buffer)->magic = 0;
		errno = ERANGE;
		return -1;
	}
	memcpy(buffer, &header, sizeof(header));
	memcpy((char*)buffer + 8, process.plist, length - 8);
	return 0;
}
static int csops(pid_t pid, unsigned int ops, void* buffer, size_t size) {
	asked_pid = pid;
	asked_with_token = 0;
	if (ops != CS_OPS_ENTITLEMENTS_BLOB) abort();
	/* as on macOS, 0 is the caller */
	if (pid != 0 && pid != process.pid) {
		calls++;
		errno = ESRCH;
		return -1;
	}
	return answer(buffer, size);
}
static int csops_audittoken(pid_t pid, unsigned int ops, void* buffer, size_t size, audit_token_t* token) {
	(void)token;
	int ret = csops(pid, ops, buffer, size);
	asked_with_token = 1;
	return ret;
}

/* A heap block that still holds an earlier, valid blob: what an unzeroed
 * allocation may contain when the second read writes nothing. */
static void* stale_malloc(size_t size) {
	char* p = malloc(size);
	if (p && size > 8 && process.plist) {
		CS_GenericBlob header = { htonl(CSMAGIC_EMBEDDED_ENTITLEMENTS), htonl((uint32_t)size) };
		memcpy(p, &header, sizeof(header));
		memcpy(p + 8, process.plist, size - 8);
	}
	return p;
}
#define malloc(size) stale_malloc(size)
#include EXTRACTED
#undef malloc

static int failures, checks;
static void check(int ok, const char* what) {
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}
static void setup(const char* plist) {
	memset(&process, 0, sizeof(process));
	process.pid = 100;
	process.plist = plist;
	process.magic = CSMAGIC_EMBEDDED_ENTITLEMENTS;
	calls = 0;
	asked_pid = -100;
}
static void refused(pid_t pid, const char* what) {
	calls = 0;
	xpc_object_t result = xpc_copy_entitlements_for_pid(pid);
	check(result == NULL, what);
	if (result) xpc_release(result);
	check(live == 0, "nothing leaked");
}

int main(void) {
	setup("dict:k");
	xpc_object_t all = xpc_copy_entitlements_for_pid(100);
	check(all != NULL && all->type == XPC_TYPE_DICTIONARY && xpc_dictionary_get_value(all, "k"), "dictionary of the pid");
	check(all != NULL && all->refs == 1, "caller owns the dictionary");
	check(asked_pid == 100 && !asked_with_token, "csops asked about the pid");
	if (all) xpc_release(all);
	check(live == 0, "released dictionary is gone");

	setup("dict:k");
	refused(0, "pid 0");
	check(calls == 0, "pid 0 must not reach csops");
	refused(-1, "negative pid");
	check(calls == 0, "negative pid must not reach csops");
	refused(101, "pid that is gone");
	process.error = EPERM;
	refused(100, "process that may not be asked about");

	setup(NULL);
	refused(100, "unsigned program or signature without entitlements");

	setup("dict:k");
	process.header_length = 8;
	refused(100, "header only");
	process.header_length = 3;
	refused(100, "length shorter than the header");

	setup("dict:k");
	process.magic = 0xfade0c02;
	refused(100, "wrong magic");

	setup("dict:k");
	process.second_call = 1;
	refused(100, "entitlements gone between the two reads");
	setup("dict:k");
	process.second_call = 2;
	refused(100, "blob shorter than announced");
	setup("dict:k");
	process.second_call = 3;
	refused(100, "blob longer than announced");

	setup("garbage");
	refused(100, "unparsable property list");
	setup("array");
	refused(100, "property list that is not a dictionary");

	/* the existing single-entitlement calls run on the same code */
	setup("dict:k");
	xpc_object_t value = xpc_copy_entitlement_for_self("k");
	check(value != NULL && value->refs == 1 && live == 1, "for_self returns an owned value");
	check(asked_pid == 0 && !asked_with_token, "for_self asks about the caller");
	if (value) xpc_release(value);
	setup("dict:k");
	audit_token_t token = { { 0, 0, 0, 0, 0, 100, 0, 1 } };
	value = xpc_copy_entitlement_for_token("k", &token);
	check(value != NULL && asked_pid == 100 && asked_with_token, "for_token uses the token");
	if (value) xpc_release(value);
	setup("dict:k");
	check(xpc_copy_entitlement_for_self("other") == NULL, "missing entitlement");
	check(live == 0, "nothing leaked");

	printf("%d checks, %d failures\n", checks, failures);
	/* LeakSanitizer exits without flushing */
	fflush(stdout);
	return failures != 0;
}
