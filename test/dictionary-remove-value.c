// CFLAGS: -fblocks
/* Removing a value from a dictionary releases it. Checked on macOS 26.7.3. */
#include <malloc/malloc.h>
#include <stdio.h>
#include <xpc/xpc.h>

static size_t inUse(void)
{
	malloc_statistics_t statistics;
	malloc_zone_statistics(NULL, &statistics);
	return statistics.size_in_use;
}

int main(void)
{
	size_t before = 0;
	xpc_object_t dictionary = xpc_dictionary_create(NULL, NULL, 0);
	static char bytes[1000];
	for (int i = 0; i < 1100; i++) {
		if (i == 100)
			before = inUse();
		xpc_object_t data = xpc_data_create(bytes, sizeof(bytes));
		xpc_dictionary_set_value(dictionary, "data", data);
		xpc_release(data);
		xpc_dictionary_set_value(dictionary, "data", NULL);
	}
	double kept = ((double)inUse() - (double)before) / 1000;
	int ok = kept < 50 && xpc_dictionary_get_count(dictionary) == 0;
	printf("%s %.1f bytes kept per removed value\n", ok ? "PASS" : "FAIL", kept);
	return !ok;
}
