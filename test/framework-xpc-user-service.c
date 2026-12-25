// Copyright (C) 2026 Lubos Dolezel
//
// A framework's XPC service of ServiceType "User" is shared by the processes
// of a user: once a process has loaded the framework, the service answers by
// name, every process of the user that loaded the framework reaches the same
// instance, and the version of the registered service (its CFBundleVersion) is
// reported by launch_version_for_user_service_4coresim() until it is removed
// with launch_bootout_user_service_4coresim(). CoreSimulator relies
// on this for CoreSimulatorService, which simctl and Simulator reach this way.
//
// Run it as a user other than root, from a process that launchd did not start
// (a shell): such a process's lookups are answered by its per-user launchd,
// while the user's services are kept by the system launchd.
//   framework-xpc-user-service            the test
//   framework-xpc-user-service child      loads the framework, prints the service's pid
#include <xpc/xpc.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define SERVICE "org.darlinghq.libxpc-test.framework-user-service"
#define FRAMEWORK "/usr/libexec/test/xpc/XPCTestFramework.framework/XPCTestFramework"

extern char **environ;
extern char *launch_version_for_user_service_4coresim(const char *name);
extern int launch_bootout_user_service_4coresim(const char *name);

static int failures;
#define CHECK(cond, ...) do { \
	if (!(cond)) { printf("FAIL: " __VA_ARGS__); printf("\n"); failures++; } \
} while (0)

// The pid of the service that answered a message, 0 if none answered in time.
static long long service_pid(void)
{
	xpc_connection_t connection = xpc_connection_create(SERVICE, NULL);
	xpc_connection_set_event_handler(connection, ^(xpc_object_t event) {});
	xpc_connection_resume(connection);

	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	__block long long pid = 0;
	xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
	xpc_dictionary_set_string(message, "value", "hello");
	xpc_connection_send_message_with_reply(connection, message, NULL, ^(xpc_object_t reply) {
		if (xpc_get_type(reply) == XPC_TYPE_DICTIONARY) {
			const char *echo = xpc_dictionary_get_string(reply, "echo");
			if (echo && strcmp(echo, "hello") == 0)
				pid = xpc_dictionary_get_int64(reply, "pid");
		}
		dispatch_semaphore_signal(done);
	});
	xpc_release(message);
	dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
	xpc_connection_cancel(connection);
	xpc_release(connection);
	dispatch_release(done);
	return pid;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc > 1 && strcmp(argv[1], "child") == 0) {
		if (!dlopen(FRAMEWORK, RTLD_NOW))
			return 2;
		printf("%lld\n", service_pid());
		return 0;
	}

	if (getuid() == 0)
		printf("note: running as root, so not through a per-user launchd\n");

	// a service left registered by an earlier run goes first
	(void)launch_bootout_user_service_4coresim(SERVICE);
	CHECK(service_pid() == 0, "the service answers before the framework is loaded");

	CHECK(dlopen(FRAMEWORK, RTLD_NOW) != NULL, "the framework doesn't load: %s", dlerror());

	char *version = launch_version_for_user_service_4coresim(SERVICE);
	CHECK(version && strcmp(version, "7.1") == 0, "the user service's version is %s, not 7.1", version ? version : "(none)");
	free(version);

	long long pid = service_pid();
	CHECK(pid > 0, "the user service doesn't answer once the framework is loaded");

	// another process of the user that loads the framework reaches the same instance
	int fds[2];
	if (pipe(fds) == 0) {
		posix_spawn_file_actions_t actions;
		posix_spawn_file_actions_init(&actions);
		posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
		posix_spawn_file_actions_addclose(&actions, fds[0]);
		char *child_argv[] = { argv[0], "child", NULL };
		pid_t child;
		int err = posix_spawn(&child, argv[0], &actions, NULL, child_argv, environ);
		posix_spawn_file_actions_destroy(&actions);
		close(fds[1]);
		CHECK(err == 0, "posix_spawn: %s", strerror(err));
		char buf[64] = { 0 };
		ssize_t n = err == 0 ? read(fds[0], buf, sizeof(buf) - 1) : -1;
		close(fds[0]);
		int status = 0;
		if (err == 0)
			waitpid(child, &status, 0);
		long long child_pid = n > 0 ? atoll(buf) : 0;
		CHECK(child_pid == pid, "another process reached service pid %lld, not %lld", child_pid, pid);
	}

	CHECK(launch_bootout_user_service_4coresim(SERVICE) == 0, "the user service can't be booted out");
	version = launch_version_for_user_service_4coresim(SERVICE);
	CHECK(version == NULL, "the booted-out service still has version %s", version);
	free(version);

	if (failures == 0)
		printf("PASS\n");
	return failures != 0;
}
