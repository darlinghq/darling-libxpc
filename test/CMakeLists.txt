add_subdirectory(launchd-service)
add_subdirectory(bundled-service)

set(TEST_SOURCES
	array.m
	base.m
	bool.c
	bundle.c
	data.c
	dictionary.m
	main.c
	plist.c
	string.c
	type.c
)

add_compile_definitions(
	SAMPLE_FRAMEWORK_PATH="/System/Library/Frameworks/Foundation.framework"
	SAMPLE_FRAMEWORK_EXECUTABLE_PATH="/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation"
)

add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/xml_plist_data.h"
	COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/bin2hdr.py" ARGS "xpc_test_xml_plist_data" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/xml-sample.plist" "${CMAKE_CURRENT_BINARY_DIR}/xml_plist_data.h"
	DEPENDS
		"${CMAKE_CURRENT_SOURCE_DIR}/fixtures/xml-sample.plist"
		"${CMAKE_CURRENT_SOURCE_DIR}/../scripts/bin2hdr.py" # if the generation script changes, update the test data
)
add_custom_command(
	OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/binary_plist_data.h"
	COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/bin2hdr.py" ARGS "xpc_test_binary_plist_data" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/binary-sample.plist" "${CMAKE_CURRENT_BINARY_DIR}/binary_plist_data.h"
	DEPENDS
		"${CMAKE_CURRENT_SOURCE_DIR}/fixtures/binary-sample.plist"
		"${CMAKE_CURRENT_SOURCE_DIR}/../scripts/bin2hdr.py"
)

add_custom_target(test_libxpc_generate_test_data DEPENDS
	"${CMAKE_CURRENT_BINARY_DIR}/xml_plist_data.h"
	"${CMAKE_CURRENT_BINARY_DIR}/binary_plist_data.h"
)

include_directories(
	"${CMAKE_CURRENT_BINARY_DIR}"
	"${CMAKE_CURRENT_SOURCE_DIR}"
	"${CMAKE_CURRENT_SOURCE_DIR}/ctest"
)

add_darling_executable(test_libxpc ${TEST_SOURCES})

add_dependencies(test_libxpc test_libxpc_generate_test_data)

target_link_libraries(test_libxpc
	# link statically to ensure we always use our copy of libxpc for testing, not the system's
	xpc_static
	objc
)

install(TARGETS test_libxpc DESTINATION libexec/darling/usr/libexec)


add_darling_executable(libxpc_test_nonexistent_service nonexistent-mach-service.c)

target_link_libraries(libxpc_test_nonexistent_service
	xpc_static
	objc
)

install(TARGETS libxpc_test_nonexistent_service DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_cancel_notifies_peer cancel-notifies-peer.c)

target_link_libraries(libxpc_test_cancel_notifies_peer
	xpc_static
	objc
)

install(TARGETS libxpc_test_cancel_notifies_peer DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_pending_reply_after_release pending-reply-after-release.c)

target_link_libraries(libxpc_test_pending_reply_after_release
	xpc_static
	objc
)

install(TARGETS libxpc_test_pending_reply_after_release DESTINATION libexec/darling/usr/libexec)

add_subdirectory(framework-service)

# Linked with libxpc.dylib, not xpc_static: the framework's services are found
# through the dylib's watch of loaded images.
add_darling_executable(libxpc_test_framework_xpc_services framework-xpc-services.c)

install(TARGETS libxpc_test_framework_xpc_services DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_framework_xpc_instances framework-xpc-instances.c)

install(TARGETS libxpc_test_framework_xpc_instances DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_framework_xpc_user_service framework-xpc-user-service.c)

install(TARGETS libxpc_test_framework_xpc_user_service DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_bs_named bs-named.c)

target_link_libraries(libxpc_test_bs_named
	xpc_static
	objc
)

install(TARGETS libxpc_test_bs_named DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_reply_remote_connection reply-remote-connection.c)

target_link_libraries(libxpc_test_reply_remote_connection
	xpc_static
	objc
)

install(TARGETS libxpc_test_reply_remote_connection DESTINATION libexec/darling/usr/libexec)

# Exercise the installed libxpc and its actual Mach transport.
add_darling_executable(libxpc_test_decode_lifetime decode-lifetime.c)
install(TARGETS libxpc_test_decode_lifetime DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_dictionary_reply dictionary-reply.c)
add_darling_executable(libxpc_test_dictionary_pipe_reply dictionary-pipe-reply.c)
install(TARGETS libxpc_test_dictionary_reply libxpc_test_dictionary_pipe_reply
	DESTINATION libexec/darling/usr/libexec)

# Receives large data laid out as libxpc on macOS sends it, through the installed libxpc.
add_darling_executable(libxpc_test_large_data_wire large-data-wire.c)
add_darling_executable(libxpc_test_string_wire string-wire.c)
install(TARGETS libxpc_test_large_data_wire libxpc_test_string_wire DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_shmem_unaligned shmem-unaligned.c)
install(TARGETS libxpc_test_shmem_unaligned DESTINATION libexec/darling/usr/libexec)


add_darling_executable(libxpc_test_handler_lifetime handler-lifetime.m)

target_link_libraries(libxpc_test_handler_lifetime
	xpc_static
	objc
)

install(TARGETS libxpc_test_handler_lifetime DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_handler_race handler-race.m)

target_link_libraries(libxpc_test_handler_race
	xpc_static
	objc
)

install(TARGETS libxpc_test_handler_race DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_null_mach_ctx null-mach-ctx.m)

target_link_libraries(libxpc_test_null_mach_ctx
	xpc_static
	objc
)

install(TARGETS libxpc_test_null_mach_ctx DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_activate_lifetime activate-lifetime.c)

target_link_libraries(libxpc_test_activate_lifetime
	xpc_static
	objc
)

install(TARGETS libxpc_test_activate_lifetime DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_service_name_ownership service-name-ownership.c)
target_link_libraries(libxpc_test_service_name_ownership xpc_static objc)
install(TARGETS libxpc_test_service_name_ownership DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_sync_audit_token sync-audit-token.c)
target_compile_options(libxpc_test_sync_audit_token PRIVATE
	-Werror=implicit-function-declaration
	-Werror=int-conversion
)
install(TARGETS libxpc_test_sync_audit_token DESTINATION libexec/darling/usr/libexec)
add_darling_executable(libxpc_test_entitlements_for_pid entitlements-for-pid.c)
target_compile_options(libxpc_test_entitlements_for_pid PRIVATE -U__XPC_BUILDING_XPC__ -Werror=implicit-function-declaration)
install(TARGETS libxpc_test_entitlements_for_pid DESTINATION libexec/darling/usr/libexec)
add_darling_executable(libxpc_test_connection_cancel_checkin_race connection-cancel-checkin-race.c)

target_link_libraries(libxpc_test_connection_cancel_checkin_race
	xpc_static
	objc
)

install(TARGETS libxpc_test_connection_cancel_checkin_race DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_connection_cancel_queued_checkin connection-cancel-queued-checkin.c)

target_link_libraries(libxpc_test_connection_cancel_queued_checkin
	xpc_static
	objc
)

install(TARGETS libxpc_test_connection_cancel_queued_checkin DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_uuid_value_equality uuid-value-equality.c)
install(TARGETS libxpc_test_uuid_value_equality DESTINATION libexec/darling/usr/libexec)

add_darling_executable(libxpc_test_send_cancel_race send-cancel-race.c)

target_link_libraries(libxpc_test_send_cancel_race
	xpc_static
	objc
)

install(TARGETS libxpc_test_send_cancel_race DESTINATION libexec/darling/usr/libexec)

# The libxpc build defines __XPC_BUILDING_XPC__, which makes <xpc/xpc.h> skip <xpc/connection.h>. These tests are clients of the
# public API: they need the connection declarations, so they are compiled as a client would.
foreach(xpc_client_test
	nonexistent_service
	pending_reply_after_release
	cancel_notifies_peer
	framework_xpc_services
	framework_xpc_instances
	bs_named
	reply_remote_connection
	handler_lifetime
	handler_race
	service_name_ownership
	activate_lifetime
	null_mach_ctx
	connection_cancel_queued_checkin
	connection_cancel_checkin_race
	decode_lifetime
	send_cancel_race
)
	# An undeclared function returns int, which truncates the object pointers that libxpc returns.
	target_compile_options(libxpc_test_${xpc_client_test} PRIVATE -U__XPC_BUILDING_XPC__ -Werror=implicit-function-declaration)
endforeach()
