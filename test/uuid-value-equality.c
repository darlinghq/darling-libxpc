/* Copyright (C) 2026 Lubos Dolezel */
// SPDX-License-Identifier: GPL-3.0-or-later

#include <stdio.h>
#include <xpc/xpc.h>

int main(void)
{
    const uuid_t first = {0, 0x71, 0x8c, 0x93, 0xd1, 0, 0xbb, 0x40, 0x80, 0x4c, 3, 0x56, 0x78, 0x90, 0x12, 0x25};
    const uuid_t second = {0, 0x71, 0x8c, 0x93, 0xd1, 0, 0xbb, 0x40, 0x80, 0x4c, 3, 0x56, 0x78, 0x90, 0x12, 0x92};

    xpc_object_t identifier = xpc_uuid_create(first);
    xpc_object_t copy = xpc_uuid_create(first);
    xpc_object_t distinct = xpc_uuid_create(second);
    xpc_object_t data = xpc_data_create(first, sizeof(first));

    const bool match = xpc_equal(identifier, copy) && xpc_hash(identifier) == xpc_hash(copy);
    const bool collision = xpc_equal(identifier, distinct) || xpc_equal(distinct, identifier);
    const bool type_mismatch = xpc_equal(identifier, data) || xpc_equal(data, identifier);
    xpc_release(data);
    xpc_release(distinct);
    xpc_release(copy);
    xpc_release(identifier);

    if (!match || collision || type_mismatch) {
        fputs("UUID equality must compare all bytes and the XPC type\n", stderr);
        return 1;
    }
    puts("PASS XPC UUID value equality");
    return 0;
}
