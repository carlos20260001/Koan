# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.

# BPrivate::DesktopEntry (freedesktop.org desktop entries) on its own: no
# app_server or registrar. libroot needs nexus.ko, so CTest skips it when
# the Nexus devices are missing (run it in the guest otherwise).
Test(desktop_entry_test
	SOURCES desktop_entry_test.cpp
)
add_test(NAME desktop_entry_test
	COMMAND sh -c "if [ ! -e /dev/nexus ] || [ ! -e /dev/nexus_area ] || [ ! -e /dev/nexus_node_monitor ]; then echo 'SKIP: /dev/nexus* not present (nexus.ko not loaded)'; exit 77; fi; exec \"$0\"" $<TARGET_FILE:desktop_entry_test>)
set_tests_properties(desktop_entry_test PROPERTIES
	SKIP_RETURN_CODE 77
	ENVIRONMENT "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:be>:$<TARGET_FILE_DIR:root>")
