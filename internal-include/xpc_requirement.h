#ifndef _XPC_REQUIREMENT_H_
#define _XPC_REQUIREMENT_H_

#include <stdbool.h>
#include <mach/message.h>

// A compiled code requirement (SecRequirementRef), or NULL if the string is not one.
void* _xpc_requirement_create(const char* string);
void _xpc_requirement_release(void* requirement);
bool _xpc_requirement_met(void* requirement, const audit_token_t* token);

#endif
