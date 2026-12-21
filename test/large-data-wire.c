/* Copyright (C) 2026 Lubos Dolezel */
// SPDX-License-Identifier: GPL-3.0-or-later

// Receives messages laid out the way libxpc on macOS 26 sends large data: a message whose serialized body does not
// fit inline arrives as one out-of-line region and no inline bytes, and a data object over 16384 bytes is
// serialized as its type and length only, with its bytes in a memory entry send right.

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xpc/private.h>

#define CHECK(test) do { \
    if (!(test)) { \
        fprintf(stderr, "line %d: %s\n", __LINE__, #test); \
        exit(1); \
    } \
} while (0)

#define MESSAGE_ID 0x10000000

static void put32(uint8_t* bytes, size_t* offset, uint32_t value)
{
    memcpy(bytes + *offset, &value, 4);
    *offset += 4;
}

// Writes the header and a one-entry dictionary {"d": data of `length` bytes}. The data bytes follow inline
// only when `inlineBytes` is set. Returns the serialized length.
static size_t serialize(uint8_t* bytes, uint32_t length, int inlineBytes, uint8_t fill)
{
    size_t offset = 0;
    uint32_t padded = (length + 3) & ~3u;
    put32(bytes, &offset, 0x40585043);
    put32(bytes, &offset, 5);
    put32(bytes, &offset, 0xf000);
    put32(bytes, &offset, 16 + (inlineBytes ? padded : 0));
    put32(bytes, &offset, 1);
    memcpy(bytes + offset, "d\0\0\0", 4);
    offset += 4;
    put32(bytes, &offset, 0x8000);
    put32(bytes, &offset, length);
    if (inlineBytes) {
        memset(bytes + offset, fill, length);
        memset(bytes + offset + length, 0, padded - length);
        offset += padded;
    }
    return offset;
}

static void checkReceived(mach_port_t port, size_t length, uint8_t fill)
{
    xpc_object_t received = NULL;
    CHECK(xpc_pipe_receive(port, &received, 0) == 0);
    CHECK(received && xpc_get_type(received) == XPC_TYPE_DICTIONARY);
    size_t receivedLength = 0;
    const uint8_t* bytes = xpc_dictionary_get_data(received, "d", &receivedLength);
    CHECK(bytes && receivedLength == length);
    for (size_t i = 0; i < length; i++)
        CHECK(bytes[i] == fill);
    xpc_release(received);
}

struct ool_message {
    mach_msg_header_t header;
    mach_msg_body_t body;
    mach_msg_ool_descriptor_t region;
};

struct port_message {
    mach_msg_header_t header;
    mach_msg_body_t body;
    mach_msg_port_descriptor_t entry;
    uint8_t inline_body[32];
};

int main(void)
{
    mach_port_t task = mach_task_self();
    mach_port_t port = MACH_PORT_NULL;
    CHECK(mach_port_allocate(task, MACH_PORT_RIGHT_RECEIVE, &port) == KERN_SUCCESS);

    // The whole serialized body in an out-of-line region, as for a 16000-byte data object.
    const uint32_t oolDataLength = 16000;
    uint8_t* serialized = malloc(oolDataLength + 64);
    CHECK(serialized);
    size_t serializedLength = serialize(serialized, oolDataLength, 1, 0x5a);
    struct ool_message ool = {0};
    ool.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
    ool.header.msgh_size = sizeof(ool);
    ool.header.msgh_remote_port = port;
    ool.header.msgh_id = MESSAGE_ID;
    ool.body.msgh_descriptor_count = 1;
    ool.region.type = MACH_MSG_OOL_DESCRIPTOR;
    ool.region.address = serialized;
    ool.region.size = (mach_msg_size_t)serializedLength;
    ool.region.copy = MACH_MSG_VIRTUAL_COPY;
    ool.region.deallocate = 0;
    CHECK(mach_msg(&ool.header, MACH_SEND_MSG, sizeof(ool), 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) == KERN_SUCCESS);
    checkReceived(port, oolDataLength, 0x5a);
    free(serialized);

    // A 20000-byte data object in a memory entry.
    const uint32_t entryDataLength = 20000;
    mach_vm_address_t address = 0;
    CHECK(mach_vm_allocate(task, &address, entryDataLength, VM_FLAGS_ANYWHERE) == KERN_SUCCESS);
    memset((void*)(uintptr_t)address, 0xc3, entryDataLength);
    memory_object_size_t entryLength = entryDataLength;
    mach_port_t entry = MACH_PORT_NULL;
    CHECK(mach_make_memory_entry_64(task, &entryLength, address, VM_PROT_READ, &entry, MACH_PORT_NULL) == KERN_SUCCESS);
    CHECK(mach_vm_deallocate(task, address, entryDataLength) == KERN_SUCCESS);
    struct port_message withEntry = {0};
    size_t inlineLength = serialize(withEntry.inline_body, entryDataLength, 0, 0);
    CHECK(inlineLength == sizeof(withEntry.inline_body));
    withEntry.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
    withEntry.header.msgh_size = sizeof(withEntry);
    withEntry.header.msgh_remote_port = port;
    withEntry.header.msgh_id = MESSAGE_ID;
    withEntry.body.msgh_descriptor_count = 1;
    withEntry.entry.type = MACH_MSG_PORT_DESCRIPTOR;
    withEntry.entry.name = entry;
    withEntry.entry.disposition = MACH_MSG_TYPE_MOVE_SEND;
    CHECK(mach_msg(&withEntry.header, MACH_SEND_MSG, sizeof(withEntry), 0, MACH_PORT_NULL, 0, MACH_PORT_NULL) ==
          KERN_SUCCESS);
    checkReceived(port, entryDataLength, 0xc3);

    // Our own sender: data at and above the inline limit both arrive intact.
    const size_t sizes[] = {16384, 16385, 70000};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
        mach_port_t once = MACH_PORT_NULL;
        mach_msg_type_name_t kind = 0;
        CHECK(mach_port_extract_right(task, port, MACH_MSG_TYPE_MAKE_SEND_ONCE, &once, &kind) == KERN_SUCCESS);
        xpc_object_t request = _xpc_dictionary_create_reply_with_port(once);
        CHECK(request);
        xpc_object_t reply = xpc_dictionary_create_reply(request);
        CHECK(reply);
        xpc_release(request);
        uint8_t* bytes = malloc(sizes[i]);
        CHECK(bytes);
        memset(bytes, 0x17 + (int)i, sizes[i]);
        xpc_dictionary_set_data(reply, "d", bytes, sizes[i]);
        free(bytes);
        xpc_dictionary_send_reply(reply);
        xpc_release(reply);
        checkReceived(port, sizes[i], 0x17 + (int)i);
    }

    printf("PASS\n");
    return 0;
}
