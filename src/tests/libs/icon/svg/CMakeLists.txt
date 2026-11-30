# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.

# SVG icons through BIconUtils: inline documents, file:// references and
# the failures that must fall back to other icons. Bitmaps without a server
# link, so no app_server; libroot needs nexus.ko, so CTest skips it when the
# Nexus devices are missing (run it in the guest otherwise).
Test(svg_icon_test
	SOURCES svg_icon_test.cpp
)
add_test(NAME svg_icon_test
	COMMAND sh -c "if [ ! -e /dev/nexus ] || [ ! -e /dev/nexus_area ] || [ ! -e /dev/nexus_node_monitor ]; then echo 'SKIP: /dev/nexus* not present (nexus.ko not loaded)'; exit 77; fi; exec \"$0\"" $<TARGET_FILE:svg_icon_test>)
# libbe and libroot from this build tree, not an installed system
set_tests_properties(svg_icon_test PROPERTIES
	SKIP_RETURN_CODE 77
	ENVIRONMENT "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:be>:$<TARGET_FILE_DIR:root>")
