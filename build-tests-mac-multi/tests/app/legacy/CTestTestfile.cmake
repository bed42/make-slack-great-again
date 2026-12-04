# CMake generated Testfile for 
# Source directory: /Users/bed/source/make-slack-great-again/tests/app/legacy
# Build directory: /Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/legacy
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test("legacy_tests" "/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/msga_app_tests" "test_legacy")
set_tests_properties("legacy_tests" PROPERTIES  ENVIRONMENT "PLAT_BACKEND=headless;HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/legacy/test-home;XDG_CONFIG_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/legacy/test-home/.config;XDG_CACHE_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/legacy/test-home/.cache;XDG_DATA_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/legacy/test-home/.local/share;XDG_STATE_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/legacy/test-home/.local/state" LABELS "legacy" _BACKTRACE_TRIPLES "/Users/bed/source/make-slack-great-again/tests/CMakeLists.txt;48;add_test;/Users/bed/source/make-slack-great-again/tests/app/legacy/CMakeLists.txt;6;msga_add_test;/Users/bed/source/make-slack-great-again/tests/app/legacy/CMakeLists.txt;0;")
