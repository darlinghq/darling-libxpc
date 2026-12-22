/* The XML cases of bplist-bounds.m. */

/* parses an exactly sized copy without a terminating NUL */
static id parse_xml(const char* text) {
	size_t length = strlen(text);
	char* exact = malloc(length);
	memcpy(exact, text, length);
	id result = xpc_create_from_plist_xml(exact, length);
	free(exact);
	return result;
}
static int refused_xml(const char* text) {
	id result = parse_xml(text);
	REQUIRE(result == nil);
	REQUIRE(live_objects == 0);
	return 1;
}
#define REFUSED_XML(name, body) static int name(void) { return refused_xml("<plist version=\"1.0\">" body "</plist>"); }

REFUSED_XML(value_without_key, "<dict><string>x</string></dict>")
REFUSED_XML(empty_value_without_key, "<dict><true/></dict>")
REFUSED_XML(second_value_without_key, "<dict><key>a</key><true/><false/></dict>")
REFUSED_XML(two_keys, "<dict><key>a</key><key>b</key><true/></dict>")
REFUSED_XML(key_at_the_end, "<dict><key>a</key><true/><key>b</key></dict>")
REFUSED_XML(nested_key_at_the_end, "<array><dict><key>a</key></dict></array>")
REFUSED_XML(two_roots, "<true/><false/>")

/* whitespace and comments between elements, as files on disk have */
static const char valid_xml[] = "<?xml version=\"1.0\"?>\n<plist version=\"1.0\">\n<dict>\n\t<key>i</key>\n\t<integer>7</integer>\r\n"
	"\t<key>s</key> <string>a&amp;b</string>\n\t<!-- c -->\n\t<key>a</key>\n\t<array>\n\t\t<true/>\n\t\t<dict/>\n\t\t<array>\n\t\t</array>\n\t</array>\n"
	"\t<key>d</key>\n\t<data>\n\tYWJj\n\t</data>\n</dict>\n</plist>\n";
static int xml_reads(void) {
	id result = parse_xml(valid_xml);
	REQUIRE(result != nil && list(result)->count == 4);
	REQUIRE(scalar(lookup(result, "i"))->integer == 7);
	REQUIRE(strcmp(scalar(lookup(result, "s"))->bytes, "a&b") == 0);
	REQUIRE(list(lookup(result, "a"))->count == 3);
	REQUIRE(scalar(lookup(result, "d"))->length == 4);
	return accepted_and_released(result);
}

/* `depth` arrays around a value */
static int xml_chain(int depth, int expect_accepted) {
	char* text = calloc(1, (size_t)depth * 16 + 64);
	char* end = stpcpy(text, "<plist>");
	for (int i = 0; i < depth; i++) end = stpcpy(end, "<array>");
	end = stpcpy(end, "<true/>");
	for (int i = 0; i < depth; i++) end = stpcpy(end, "</array>");
	stpcpy(end, "</plist>");
	int ok = expect_accepted ? accepted_and_released(parse_xml(text)) : refused_xml(text);
	free(text);
	return ok;
}
/* the same number of levels as the binary reader takes */
static int xml_deep_but_allowed(void) { return xml_chain(511, 1); }
static int xml_too_deep(void) { return xml_chain(512, 0); }
static int xml_very_deep(void) { return xml_chain(100000, 0); }

REFUSED_XML(value_without_key_then_space, "<dict><true/>\n</dict>")
REFUSED_XML(second_root_then_space, "<true/><false/>\n")
REFUSED_XML(bad_data_in_array, "<array><data>!!</data></array>")
REFUSED_XML(bad_data_in_dictionary, "<dict><key>a</key><data>!!</data></dict>")
REFUSED_XML(bad_data_at_root, "<data>!!</data>")

/* input that ends in a lone '<'; the short alarm makes a loop fail quickly */
static int ends_in_bracket(const char* text) {
	alarm(5);
	return refused_xml(text);
}
static int lone_bracket(void) { return ends_in_bracket("<plist><"); }
static int bracket_after_element(void) { return ends_in_bracket("<plist><array><true/><"); }
static int bracket_after_root(void) { return ends_in_bracket("<plist><true/></plist><"); }

/* every prefix of a valid file, and random edits of it: no crash, loop or leak */
static int xml_mutations(void) {
	static char text[2 * sizeof(valid_xml)];
	size_t size = sizeof(valid_xml) - 1;
	for (size_t length = 1; length < size; length++) {
		memcpy(text, valid_xml, length);
		text[length] = '\0';
		alarm(5);
		[parse_xml(text) release];
		REQUIRE(live_objects == 0);
	}
	srand(1);
	for (int round = 0; round < 50000; round++) {
		size_t length = size;
		memcpy(text, valid_xml, sizeof(valid_xml));
		for (int changes = 1 + rand() % 3; changes > 0; changes--) {
			size_t at = rand() % length, span = 1 + rand() % 12;
			if (span > length - at) span = length - at;
			switch (rand() % 3) {
				case 0: text[at] = "<>/ \n&!-[]=ak"[rand() % 13]; break;
				case 1: memmove(text + at, text + at + span, length - at - span + 1); length -= span; break;
				default: /* repeat a piece */
					if (length + span >= sizeof(text)) break;
					memmove(text + at + span, text + at, length - at + 1);
					length += span;
			}
			if (length == 0) break;
		}
		alarm(5);
		[parse_xml(text) release];
		if (live_objects != 0) printf("  round %d\n", round);
		REQUIRE(live_objects == 0);
	}
	return 1;
}

/* the items of an array of <data> and integers; the fake decoder keeps the Base64 text */
static int xml_values(void) {
	id result = parse_xml("<plist>\r\n<array>\r\n\t<data>\r\n\tYWJj\r\n\tZGVm\r\n\t</data>\r\n\t<data></data>\r\n\t<data/>\r\n\t<integer>5</integer>\r\n</array>\r\n</plist>\r\n");
	REQUIRE(result != nil && list(result)->count == 4);
	struct value_s* wrapped = scalar(list(result)->values[0]);
	REQUIRE(wrapped->length == 8 && memcmp(wrapped->bytes, "YWJjZGVm", 8) == 0);
	for (int i = 1; i <= 2; i++) {
		REQUIRE(((struct xpc_object_s*)list(result)->values[i])->isa == [xpc_data class]);
		REQUIRE(scalar(list(result)->values[i])->length == 0);
	}
	REQUIRE(scalar(list(result)->values[3])->integer == 5);
	return accepted_and_released(result);
}

#define XML_CASES CASE(xml_reads), CASE(value_without_key), CASE(empty_value_without_key), \
	CASE(second_value_without_key), CASE(two_keys), CASE(key_at_the_end), CASE(nested_key_at_the_end), \
	CASE(two_roots), CASE(xml_deep_but_allowed), CASE(xml_too_deep), CASE(xml_very_deep), \
	CASE(value_without_key_then_space), CASE(second_root_then_space), CASE(bad_data_in_array), \
	CASE(bad_data_in_dictionary), CASE(bad_data_at_root), CASE(lone_bracket), CASE(bracket_after_element), \
	CASE(bracket_after_root), CASE(xml_mutations), CASE(xml_values),
