/* Copyright (C) 2026 Lubos Dolezel */
#include <stdio.h>
#include <string.h>
#include <xpc/xpc.h>

static int check_name(xpc_connection_t connection, char *original, const char *label)
{
    if (!connection) {
        printf("%s creation failed\n", label);
        return 0;
    }
    strcpy(original, "reused-input-buffer");
    const char *actual = xpc_connection_get_name(connection);
    int matched = actual && strcmp(actual, "org.darling.probe.connection-name") == 0;
    printf("%s name retained=%d\n", label, matched);
    /* The probe never activates its deliberately unregistered connections. */
    return matched;
}

int main(void)
{
    char name[64];
    strcpy(name, "org.darling.probe.connection-name");
    int named = check_name(xpc_connection_create(name, NULL), name, "named client");
    strcpy(name, "org.darling.probe.connection-name");
    int mach = check_name(xpc_connection_create_mach_service(name, NULL, 0), name, "Mach client");
    strcpy(name, "org.darling.probe.connection-name");
    int listener = check_name(xpc_connection_create_mach_service(name, NULL,
                                      XPC_CONNECTION_MACH_SERVICE_LISTENER), name, "Mach listener");
    return named && mach && listener ? 0 : 4;
}
