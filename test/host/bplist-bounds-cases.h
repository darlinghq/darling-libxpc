/* The cases of bplist-bounds.m. */

/* A file is "bplist00", the objects, a table of their offsets and a trailer. */
static uint8_t* file;
static size_t file_size, file_capacity, offsets[1 << 17];
static unsigned objects;

static void append(const void* bytes, size_t length) {
	if (file_size + length > file_capacity) {
		file_capacity = 2 * (file_size + length);
		file = realloc(file, file_capacity);
	}
	memcpy(file + file_size, bytes, length);
	file_size += length;
}
static void append_int(uint64_t value, int bytes) {
	while (bytes--) {
		uint8_t byte = value >> (8 * bytes);
		append(&byte, 1);
	}
}
static void begin(void) {
	file_size = 0;
	objects = 0;
	append("bplist00", 8);
}
/* starts the next object with the given bytes; returns its number */
static unsigned object(const void* bytes, size_t length) {
	offsets[objects] = file_size;
	append(bytes, length);
	return objects++;
}
#define OBJECT(literal) object(literal, sizeof(literal) - 1)

static const int reference_size = 4;
static unsigned container(uint8_t marker, const unsigned* references, size_t count) {
	size_t listed = marker == 0xd0 ? count / 2 : count;
	uint8_t head[6] = { marker | 0x0f, 0x12 };
	unsigned number = object(head, 2);
	append_int(listed, 4);
	for (size_t i = 0; i < count; i++) append_int(references[i], reference_size);
	return number;
}

struct trailer { int offset_size, ref_size; uint64_t count, root, table; };
static struct trailer finish(unsigned root) {
	struct trailer t = { 4, reference_size, objects, root, file_size };
	for (unsigned i = 0; i < objects; i++) append_int(offsets[i], 4);
	return t;
}
static void seal(struct trailer t) {
	uint8_t head[8] = { 0, 0, 0, 0, 0, 0, t.offset_size, t.ref_size };
	append(head, 8);
	append_int(t.count, 8);
	append_int(t.root, 8);
	append_int(t.table, 8);
}

/* parses an exactly sized copy, so that AddressSanitizer sees any read past it */
static id parse(const uint8_t* bytes, size_t length) {
	uint8_t* exact = malloc(length);
	memcpy(exact, bytes, length);
	id result = xpc_create_from_plist_binary_v0(exact, length);
	free(exact);
	return result;
}

static struct list_s* list(id object) { return (struct list_s*)object; }
static struct value_s* scalar(id object) { return (struct value_s*)object; }
static id lookup(id dictionary, const char* key) {
	for (size_t i = 0; i < list(dictionary)->count; i++)
		if (strcmp(list(dictionary)->keys[i], key) == 0) return list(dictionary)->values[i];
	return nil;
}

#define REQUIRE(condition) do { if (!(condition)) { printf("  not true: %s\n", #condition); return 0; } } while (0)
/* the file built so far must be refused without leaving an object behind */
static int refused(void) {
	id result = parse(file, file_size);
	REQUIRE(result == nil);
	REQUIRE(live_objects == 0);
	return 1;
}
static int accepted_and_released(id result) {
	REQUIRE(result != nil);
	[result release];
	REQUIRE(live_objects == 0);
	return 1;
}

/* one root object */
static int lone(const void* bytes, size_t length) {
	begin();
	object(bytes, length);
	seal(finish(0));
	return refused();
}
#define REFUSED_OBJECT(name, literal) static int name(void) { return lone(literal, sizeof(literal) - 1); }

REFUSED_OBJECT(truncated_integer, "\x13\x00\x00")
REFUSED_OBJECT(oversized_integer, "\x14" "0123456789abcdef")
REFUSED_OBJECT(truncated_real, "\x23\x00\x00\x00")
REFUSED_OBJECT(truncated_date, "\x33\x00\x00\x00")
REFUSED_OBJECT(truncated_uuid, "\x8f\x00\x00")
REFUSED_OBJECT(data_past_end, "\x4e" "ab")
REFUSED_OBJECT(string_past_end, "\x5e" "ab")
REFUSED_OBJECT(utf16_past_end, "\x63\x00\x41")
REFUSED_OBJECT(no_length_marker, "\x4f")
REFUSED_OBJECT(truncated_length, "\x4f\x13\x00\x00")
REFUSED_OBJECT(oversized_length_of_length, "\x4f\x14\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0")
REFUSED_OBJECT(huge_data_length, "\x4f\x13\xff\xff\xff\xff\xff\xff\xff\xff")
REFUSED_OBJECT(overflowing_utf16_length, "\x6f\x13\x80\x00\x00\x00\x00\x00\x00\x01")
REFUSED_OBJECT(array_past_end, "\xaf\x12\x00\x10\x00\x00")
REFUSED_OBJECT(dictionary_past_end, "\xdf\x12\x00\x10\x00\x00")
REFUSED_OBJECT(unknown_type, "\x70")
REFUSED_OBJECT(unknown_singleton, "\x05")

/* sixteen bytes with nothing in the upper eight: an unsigned 64-bit value */
static int unsigned_integer(void) {
	begin();
	unsigned refs[] = {
		OBJECT("\x14\0\0\0\0\0\0\0\0\x80\0\0\0\0\0\0\0"),
		OBJECT("\x14\0\0\0\0\0\0\0\0\xff\xff\xff\xff\xff\xff\xff\xff"),
	};
	unsigned root = container(0xa0, refs, 2);
	seal(finish(root));
	id result = parse(file, file_size);
	REQUIRE(result != nil && list(result)->count == 2);
	REQUIRE(((struct xpc_object_s*)list(result)->values[0])->isa == [xpc_uint64 class]);
	REQUIRE((uint64_t)scalar(list(result)->values[0])->integer == 1ULL << 63);
	REQUIRE((uint64_t)scalar(list(result)->values[1])->integer == ~0ULL);
	return accepted_and_released(result);
}
REFUSED_OBJECT(truncated_wide_integer, "\x14\0\0\0\0\0\0\0\0\0\0\0\0")

/* a valid one-integer file whose trailer is then changed */
static int bad_trailer(int field, uint64_t value) {
	begin();
	OBJECT("\x10\x07");
	struct trailer t = finish(0);
	if (field == 0) t.offset_size = value;
	if (field == 1) t.ref_size = value;
	if (field == 2) t.count = value;
	if (field == 3) t.root = value;
	if (field == 4) t.table = value;
	seal(t);
	return refused();
}
static int short_file(void) {
	begin();
	return refused();
}
static int offset_size_zero(void) { return bad_trailer(0, 0); }
static int offset_size_three(void) { return bad_trailer(0, 3); }
static int reference_size_zero(void) { return bad_trailer(1, 0); }
static int reference_size_nine(void) { return bad_trailer(1, 9); }
static int count_zero(void) { return bad_trailer(2, 0); }
static int count_past_table(void) { return bad_trailer(2, 1000); }
/* times the offset size this wraps to 0 */
static int count_overflows(void) { return bad_trailer(2, 1ULL << 62); }
static int root_out_of_range(void) { return bad_trailer(3, 1); }
static int table_past_end(void) { return bad_trailer(4, 4096); }
static int table_offset_huge(void) { return bad_trailer(4, ~0ULL - 1); }
static int table_in_header(void) { return bad_trailer(4, 4); }

static int object_offset(size_t offset) {
	begin();
	OBJECT("\x10\x07");
	offsets[0] = offset;
	seal(finish(0));
	return refused();
}
static int object_past_end(void) { return object_offset(100000); }
static int object_in_table(void) { return object_offset(10); }
static int object_in_header(void) { return object_offset(0); }

/* an array holding a string and then something broken */
static int nested(const void* bytes, size_t length, unsigned reference) {
	begin();
	unsigned good = OBJECT("\x51" "a");
	unsigned bad = object(bytes, length);
	unsigned refs[] = { good, reference ? reference : bad };
	unsigned root = container(0xa0, refs, 2);
	seal(finish(root));
	return refused();
}
static int reference_out_of_range(void) { return nested("\x09", 1, 99); }
static int broken_element(void) { return nested("\x70", 1, 0); }

static int dictionary(const void* key, size_t key_length, const void* value, size_t value_length) {
	begin();
	unsigned k1 = OBJECT("\x51" "a"), v1 = OBJECT("\x51" "b");
	unsigned k2 = object(key, key_length), v2 = object(value, value_length);
	unsigned refs[] = { k1, k2, v1, v2 };
	unsigned root = container(0xd0, refs, 4);
	seal(finish(root));
	return refused();
}
static int key_not_a_string(void) { return dictionary("\x10\x01", 2, "\x09", 1); }
static int broken_key(void) { return dictionary("\x70", 1, "\x09", 1); }
static int broken_dictionary_value(void) { return dictionary("\x51" "c", 2, "\x70", 1); }

/* depth arrays inside each other, referencing the next one `width` times */
static int chain(unsigned depth, unsigned width, int expect_accepted) {
	begin();
	unsigned previous = OBJECT("\x09");
	for (unsigned i = 0; i < depth; i++) {
		unsigned refs[2] = { previous, previous };
		previous = container(0xa0, refs, width);
	}
	seal(finish(previous));
	return expect_accepted ? accepted_and_released(parse(file, file_size)) : refused();
}
static int deep_but_allowed(void) { return chain(511, 1, 1); }
static int too_deep(void) { return chain(512, 1, 0); }
static int very_deep(void) { return chain(100000, 1, 0); }
static int doubling(void) { return chain(60, 2, 0); }

static int self_reference(void) {
	begin();
	unsigned refs[] = { 0 };
	container(0xa0, refs, 1);
	seal(finish(0));
	return refused();
}
static int mutual_reference(void) {
	begin();
	unsigned first[] = { 1 }, second[] = { 0 };
	container(0xa0, first, 1);
	container(0xa0, second, 1);
	seal(finish(0));
	return refused();
}

/* `references` references to one data object of `size` bytes */
static int shared_data(unsigned size, unsigned references, int expect_accepted) {
	begin();
	uint8_t head[2] = { 0x4f, 0x12 };
	unsigned data = object(head, 2);
	append_int(size, 4);
	for (unsigned i = 0; i < size; i++) append("x", 1);
	unsigned* refs = calloc(references, sizeof(*refs));
	for (unsigned i = 0; i < references; i++) refs[i] = data;
	unsigned root = container(0xa0, refs, references);
	free(refs);
	seal(finish(root));
	return expect_accepted ? accepted_and_released(parse(file, file_size)) : refused();
}
static int shared_within_budget(void) { return shared_data(1000, 10000, 1); }
static int amplification(void) { return shared_data(1 << 16, 1 << 14, 0); }

/* every type, in a dictionary */
static unsigned sample(void) {
	begin();
	unsigned refs[] = {
		OBJECT("\x51" "i"), OBJECT("\x51" "n"), OBJECT("\x51" "d"), OBJECT("\x51" "r"), OBJECT("\x51" "t"),
		OBJECT("\x51" "u"), OBJECT("\x51" "x"), OBJECT("\x62\x00\x6b\x00\xe9"),
		OBJECT("\x11\x01\x00"), OBJECT("\x00"), OBJECT("\x43" "abc"), OBJECT("\x23\x40\x45\x00\x00\x00\x00\x00\x00"),
		OBJECT("\x09"), OBJECT("\x8f" "0123456789abcdef"), OBJECT("\x33\x40\x45\x00\x00\x00\x00\x00\x00"),
		OBJECT("\x5f\x10\x10" "0123456789abcdef"),
	};
	unsigned root = container(0xd0, refs, 16);
	seal(finish(root));
	return root;
}
static int every_type(void) {
	sample();
	id result = parse(file, file_size);
	REQUIRE(result != nil && list(result)->count == 8);
	REQUIRE(scalar(lookup(result, "i"))->integer == 256);
	REQUIRE(lookup(result, "n") == (id)&null_object);
	REQUIRE(scalar(lookup(result, "d"))->length == 3 && memcmp(scalar(lookup(result, "d"))->bytes, "abc", 3) == 0);
	REQUIRE(scalar(lookup(result, "r"))->real == 42);
	REQUIRE(lookup(result, "t") == (id)&true_object);
	REQUIRE(memcmp(scalar(lookup(result, "u"))->bytes, "0123456789abcdef", 16) == 0);
	REQUIRE(scalar(lookup(result, "x"))->real == 42);
	REQUIRE(strcmp(scalar(lookup(result, "k\xc3\xa9"))->bytes, "0123456789abcdef") == 0);
	return accepted_and_released(result);
}

/* test/fixtures/binary-sample.plist */
static uint8_t fixture[1 << 16];
static size_t fixture_size;
static int fixture_reads(void) {
	id result = parse(fixture, fixture_size);
	REQUIRE(result != nil && list(result)->count == 10);
	REQUIRE(strcmp(scalar(lookup(result, "name"))->bytes, "Foo Bar") == 0);
	REQUIRE(scalar(lookup(result, "size"))->integer == 500);
	REQUIRE(list(lookup(result, "favorite-colors"))->count == 3);
	return accepted_and_released(result);
}

/* every prefix of a valid file, and random byte changes: no crash, no leak */
static int mutations(void) {
	static uint8_t copy[1 << 16];
	sample();
	const uint8_t* seeds[] = { file, fixture };
	size_t sizes[] = { file_size, fixture_size };
	srand(1);
	for (int seed = 0; seed < 2; seed++) {
		for (size_t length = 8; length < sizes[seed]; length++) {
			[parse(seeds[seed], length) release];
			REQUIRE(live_objects == 0);
		}
		for (int round = 0; round < 20000; round++) {
			memcpy(copy, seeds[seed], sizes[seed]);
			for (int changes = 1 + rand() % 4; changes > 0; changes--)
				copy[8 + rand() % (sizes[seed] - 8)] = rand() % 4 ? rand() : 0xff;
			[parse(copy, sizes[seed]) release];
			if (live_objects != 0) printf("  seed %d round %d\n", seed, round);
			REQUIRE(live_objects == 0);
		}
	}
	return 1;
}

#include "plist-xml-cases.h"

#define CASE(name) { #name, name }
static const struct { const char* name; int (*run)(void); } cases[] = {
	CASE(fixture_reads), CASE(every_type), CASE(deep_but_allowed), CASE(shared_within_budget), CASE(unsigned_integer), CASE(truncated_wide_integer),
	CASE(short_file), CASE(offset_size_zero), CASE(offset_size_three), CASE(reference_size_zero),
	CASE(reference_size_nine), CASE(count_zero), CASE(count_past_table), CASE(count_overflows),
	CASE(root_out_of_range), CASE(table_past_end), CASE(table_offset_huge), CASE(table_in_header),
	CASE(object_past_end), CASE(object_in_table), CASE(object_in_header),
	CASE(truncated_integer), CASE(oversized_integer), CASE(truncated_real), CASE(truncated_date),
	CASE(truncated_uuid), CASE(data_past_end), CASE(string_past_end), CASE(utf16_past_end),
	CASE(no_length_marker), CASE(truncated_length), CASE(oversized_length_of_length),
	CASE(huge_data_length), CASE(overflowing_utf16_length), CASE(array_past_end),
	CASE(dictionary_past_end), CASE(unknown_type), CASE(unknown_singleton),
	CASE(reference_out_of_range), CASE(broken_element), CASE(key_not_a_string), CASE(broken_key),
	CASE(broken_dictionary_value), CASE(too_deep), CASE(very_deep), CASE(doubling),
	CASE(self_reference), CASE(mutual_reference), CASE(amplification), CASE(mutations),
	XML_CASES
};

int main(int argc, char** argv) {
	null_object.base = (struct xpc_object_s){ [xpc_null class], -1 };
	true_object.base = false_object.base = (struct xpc_object_s){ [xpc_bool class], -1 };
	FILE* stream = argc == 2 ? fopen(argv[1], "rb") : NULL;
	if (!stream) return 2;
	fixture_size = fread(fixture, 1, sizeof(fixture), stream);
	fclose(stream);

	int checks = 0, failures = 0;
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		fflush(stdout);
		/* a child each, so that a crash or a hang fails one case only */
		pid_t child = fork();
		if (child == 0) {
			alarm(60);
			int ok = cases[i].run();
			fflush(stdout);
			_exit(ok ? 0 : 1);
		}
		int status;
		if (child < 0 || waitpid(child, &status, 0) != child) return 2;
		checks++;
		if (status != 0) {
			failures++;
			printf("FAIL: %s%s\n", cases[i].name, WIFEXITED(status) && WEXITSTATUS(status) == 1 ? "" : " (crashed or hung)");
		}
	}
	printf("%d checks, %d failures\n", checks, failures);
	return failures != 0;
}
