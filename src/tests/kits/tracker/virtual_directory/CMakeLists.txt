# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.

# Tracker's virtual directories with a "mount" of freedesktop.org
# applications directories, the way Deskbar's Applications menu lists them.
# Needs nexus.ko (attributes, libroot) and a writable directory with
# attribute support: CTest skips it without the Nexus devices.
Test(virtual_directory_mount_test
	SOURCES virtual_directory_mount_test.cpp
	LIBS tracker
)
target_include_directories(virtual_directory_mount_test PRIVATE
	${PROJECT_SOURCE_DIR}/src/kits/tracker)
UsePrivateHeaders(virtual_directory_mount_test tracker shared storage)
add_test(NAME virtual_directory_mount_test
	COMMAND sh -c "if [ ! -e /dev/nexus ] || [ ! -e /dev/nexus_area ] || [ ! -e /dev/nexus_node_monitor ]; then echo 'SKIP: /dev/nexus* not present (nexus.ko not loaded)'; exit 77; fi; exec \"$0\"" $<TARGET_FILE:virtual_directory_mount_test>)
set_tests_properties(virtual_directory_mount_test PROPERTIES
	SKIP_RETURN_CODE 77
	ENVIRONMENT "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:be>:$<TARGET_FILE_DIR:root>:$<TARGET_FILE_DIR:tracker>")

# A desktop entry's Model: name, type without an attribute, drop targets.
Test(desktop_entry_model_test
	SOURCES desktop_entry_model_test.cpp
	LIBS tracker
)
target_include_directories(desktop_entry_model_test PRIVATE
	${PROJECT_SOURCE_DIR}/src/kits/tracker)
UsePrivateHeaders(desktop_entry_model_test tracker shared storage)
add_test(NAME desktop_entry_model_test
	COMMAND sh -c "if [ ! -e /dev/nexus ] || [ ! -e /dev/nexus_area ] || [ ! -e /dev/nexus_node_monitor ]; then echo 'SKIP: /dev/nexus* not present (nexus.ko not loaded)'; exit 77; fi; exec \"$0\"" $<TARGET_FILE:desktop_entry_model_test>)
set_tests_properties(desktop_entry_model_test PROPERTIES
	SKIP_RETURN_CODE 77
	ENVIRONMENT "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:be>:$<TARGET_FILE_DIR:root>:$<TARGET_FILE_DIR:tracker>")
