/* Copyright (C) 2026 Lubos Dolezel */
// SPDX-License-Identifier: GPL-3.0-or-later

// The length of a string in a message counts its terminating NUL, as sent by libxpc on macOS 26. A receiver that
// follows it (the libxpc of a Simulator runtime) reads nothing from a dictionary after a string with another length.
// Uses public API to send, so it also runs on macOS.

#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xpc/xpc.h>

#define CHECK(test) do { \
    if (!(test)) { \
        fprintf(stderr, "line %d: %s\n", __LINE__, #test); \
        exit(1); \
    } \
} while (0)

#define CHECKIN_ID 0x77303074
#define MESSAGE_ID 0x10000000

// Returns the port the messages of the connection arrive at, which the first message carries.
static mach_port_t receiveCheckin(mach_port_t port)
{
    struct {
        mach_msg_header_t header;
        mach_msg_body_t body;
        mach_msg_port_descriptor_t ports[2];
        uint8_t rest[256];
    } message = {0};

    CHECK(mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(message), port, 5000, MACH_PORT_NULL) ==
          KERN_SUCCESS);
    CHECK(message.header.msgh_id == CHECKIN_ID && message.body.msgh_descriptor_count == 2);
    for (int i = 0; i < 2; i++) {
        if (message.ports[i].disposition == MACH_MSG_TYPE_MOVE_RECEIVE)
            return message.ports[i].name;
    }
    CHECK(!"a receive right in the first message");
    return MACH_PORT_NULL;
}

static void checkString(xpc_connection_t connection, mach_port_t port, const char* string)
{
    struct {
        mach_msg_header_t header;
        uint32_t words[64];
    } message = {0};
    uint32_t length = (uint32_t)strlen(string) + 1, padded = (length + 3) & ~3u;

    xpc_object_t dictionary = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(dictionary, "key", string);
    xpc_connection_send_message(connection, dictionary);
    xpc_release(dictionary);

    CHECK(mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(message), port, 5000, MACH_PORT_NULL) ==
          KERN_SUCCESS);
    CHECK(message.header.msgh_id == MESSAGE_ID);
    // two words of header; the dictionary's type, length and count; the key; the string's type, length and bytes
    CHECK(message.words[2] == 0xf000 && message.words[3] == 16 + padded && message.words[4] == 1);
    CHECK(memcmp(&message.words[5], "key", 4) == 0);
    CHECK(message.words[6] == 0x9000);
    CHECK(message.words[7] == length);
    CHECK(memcmp(&message.words[8], string, length) == 0);
    CHECK(message.header.msgh_size == sizeof(message.header) + 8 * 4 + padded);
}

int main(void)
{
    char name[64];
    mach_port_t port = MACH_PORT_NULL;

    snprintf(name, sizeof(name), "org.darlinghq.string-wire.%d", getpid());
    CHECK(mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) == KERN_SUCCESS);
    CHECK(mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) == KERN_SUCCESS);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CHECK(bootstrap_register(bootstrap_port, name, port) == KERN_SUCCESS);
#pragma clang diagnostic pop

    xpc_connection_t connection = xpc_connection_create_mach_service(name, NULL, 0);
    xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {});
    xpc_connection_resume(connection);

    // the connection checks in when the first message is sent
    xpc_object_t first = xpc_dictionary_create(NULL, NULL, 0);
    xpc_connection_send_message(connection, first);
    xpc_release(first);
    mach_port_t messages = receiveCheckin(port);
    struct {
        mach_msg_header_t header;
        uint8_t rest[256];
    } ignored;
    CHECK(mach_msg(&ignored.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(ignored), messages, 5000, MACH_PORT_NULL) ==
          KERN_SUCCESS);

    checkString(connection, messages, "");
    checkString(connection, messages, "abc");
    checkString(connection, messages, "abcd");
    checkString(connection, messages, "a longer string");

    printf("PASS\n");
    return 0;
}
