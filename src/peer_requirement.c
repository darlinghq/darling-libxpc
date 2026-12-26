/**
 * This file is part of Darling.
 *
 * Copyright (C) 2026 Lubos Dolezel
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
// Peer code signing requirements, evaluated by Security. libxpc is far below
// Security, which is therefore only loaded when a requirement is set.
#include <dlfcn.h>
#include <pthread.h>
#include <stddef.h>
#include <CoreFoundation/CoreFoundation.h>
#include "xpc_requirement.h"

static const char security_path[] = "/System/Library/Frameworks/Security.framework/Security";
static const char cf_path[] = "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation";

static struct {
	int32_t (*requirement_create)(CFStringRef, uint32_t, void**);
	int32_t (*copy_guest)(void*, CFDictionaryRef, uint32_t, void**);
	int32_t (*check_validity)(void*, uint32_t, void*);
	CFStringRef* audit_attribute;
	CFStringRef (*string_create)(CFAllocatorRef, const char*, CFStringEncoding);
	CFDataRef (*data_create)(CFAllocatorRef, const UInt8*, CFIndex);
	CFDictionaryRef (*dictionary_create)(CFAllocatorRef, const void**, const void**, CFIndex,
		const CFDictionaryKeyCallBacks*, const CFDictionaryValueCallBacks*);
	void (*release)(CFTypeRef);
	const CFDictionaryKeyCallBacks* key_callbacks;
	const CFDictionaryValueCallBacks* value_callbacks;
	bool loaded;
} api;

static void load(void) {
	void* security = dlopen(security_path, RTLD_LAZY);
	void* cf = dlopen(cf_path, RTLD_LAZY);
	if (!security || !cf) {
		return;
	}
	api.requirement_create = dlsym(security, "SecRequirementCreateWithString");
	api.copy_guest = dlsym(security, "SecCodeCopyGuestWithAttributes");
	api.check_validity = dlsym(security, "SecCodeCheckValidity");
	api.audit_attribute = dlsym(security, "kSecGuestAttributeAudit");
	api.string_create = dlsym(cf, "CFStringCreateWithCString");
	api.data_create = dlsym(cf, "CFDataCreate");
	api.dictionary_create = dlsym(cf, "CFDictionaryCreate");
	api.release = dlsym(cf, "CFRelease");
	api.key_callbacks = dlsym(cf, "kCFTypeDictionaryKeyCallBacks");
	api.value_callbacks = dlsym(cf, "kCFTypeDictionaryValueCallBacks");
	api.loaded = api.requirement_create && api.copy_guest && api.check_validity && api.audit_attribute &&
		api.string_create && api.data_create && api.dictionary_create && api.release &&
		api.key_callbacks && api.value_callbacks;
}

static bool available(void) {
	static pthread_once_t once = PTHREAD_ONCE_INIT;
	pthread_once(&once, load);
	return api.loaded;
}

void* _xpc_requirement_create(const char* string) {
	if (!string || !available()) {
		return NULL;
	}
	CFStringRef text = api.string_create(NULL, string, kCFStringEncodingUTF8);
	void* requirement = NULL;
	if (text) {
		if (api.requirement_create(text, 0, &requirement) != 0) {
			requirement = NULL;
		}
		api.release(text);
	}
	return requirement;
}

void _xpc_requirement_release(void* requirement) {
	if (requirement) {
		api.release(requirement);
	}
}

// Anything that keeps the peer from being identified counts as not meeting the requirement.
bool _xpc_requirement_met(void* requirement, const audit_token_t* token) {
	bool met = false;
	CFDataRef audit = token ? api.data_create(NULL, (const UInt8*)token, sizeof(*token)) : NULL;
	if (!audit) {
		return false;
	}
	const void* keys[] = { *api.audit_attribute };
	const void* values[] = { audit };
	CFDictionaryRef attributes = api.dictionary_create(NULL, keys, values, 1, api.key_callbacks, api.value_callbacks);
	void* code = NULL;
	if (attributes && api.copy_guest(NULL, attributes, 0, &code) == 0 && code) {
		met = api.check_validity(code, 0, requirement) == 0;
		api.release(code);
	}
	if (attributes) {
		api.release(attributes);
	}
	api.release(audit);
	return met;
}
