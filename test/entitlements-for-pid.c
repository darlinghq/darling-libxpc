/* Guest test of xpc_copy_entitlements_for_pid. Run plain, and with "entitled"
 * after signing with sync-audit-token-entitlements.plist. */
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xpc/xpc.h>

extern xpc_object_t xpc_copy_entitlements_for_pid(pid_t pid);

static bool as_expected(pid_t pid, bool entitled, const char* what) {
	xpc_object_t all = xpc_copy_entitlements_for_pid(pid);
	bool ok = entitled
		? all != NULL && xpc_get_type(all) == XPC_TYPE_DICTIONARY &&
			xpc_dictionary_get_bool(all, "com.apple.security.cs.allow-jit")
		: all == NULL;
	printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
	if (all)
		xpc_release(all);
	return ok;
}

int main(int argc, char** argv) {
	if (argc == 2 && strcmp(argv[1], "wait") == 0) {
		pause();
		return 0;
	}
	bool entitled = argc == 2 && strcmp(argv[1], "entitled") == 0;
	int ready[2];
	char byte;
	if (pipe(ready) != 0)
		return 2;

	bool ok = as_expected(getpid(), entitled, "own pid");
	ok &= as_expected(0, false, "pid 0");
	ok &= as_expected(-1, false, "pid -1");

	/* another process running the same image */
	pid_t child = fork();
	if (child < 0)
		return 2;
	if (child == 0) {
		execl(argv[0], argv[0], "wait", (char*)NULL);
		_exit(2);
	}
	sleep(2);
	ok &= as_expected(child, entitled, "pid of a child running this program");
	kill(child, SIGKILL);
	waitpid(child, NULL, 0);
	ok &= as_expected(child, false, "pid that is gone");

	/* a child without the entitlement: answering for the caller would show here */
	pid_t other = fork();
	if (other < 0)
		return 2;
	if (other == 0) {
		execl("/bin/sleep", "sleep", "60", (char*)NULL);
		_exit(2);
	}
	sleep(2);
	if (waitpid(other, NULL, WNOHANG) != 0)
		return 2;
	ok &= as_expected(other, false, "pid of a child without entitlements");
	kill(other, SIGKILL);
	waitpid(other, NULL, 0);
	return ok ? 0 : 1;
}
