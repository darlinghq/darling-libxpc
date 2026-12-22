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

static int xml_reads(void) {
	id result = parse_xml("<plist version=\"1.0\"><dict><key>i</key><integer>7</integer><key>s</key><string>a&amp;b</string>"
		"<key>a</key><array><true/><dict/><array></array></array><key>d</key><data>YWJj</data></dict></plist>");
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

#define XML_CASES CASE(xml_reads), CASE(value_without_key), CASE(empty_value_without_key), \
	CASE(second_value_without_key), CASE(two_keys), CASE(key_at_the_end), CASE(nested_key_at_the_end), \
	CASE(two_roots), CASE(xml_deep_but_allowed), CASE(xml_too_deep), CASE(xml_very_deep),
