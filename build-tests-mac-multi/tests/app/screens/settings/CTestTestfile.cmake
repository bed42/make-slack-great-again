# CMake generated Testfile for 
# Source directory: /Users/bed/source/make-slack-great-again/tests/app/screens/settings
# Build directory: /Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/screens/settings
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test("settings_tests" "/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/msga_app_tests" "test_settings")
set_tests_properties("settings_tests" PROPERTIES  ENVIRONMENT "PLAT_BACKEND=headless;TZ=Europe/Stockholm;HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/screens/settings/test-home;XDG_CONFIG_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/screens/settings/test-home/.config;XDG_CACHE_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/screens/settings/test-home/.cache;XDG_DATA_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/screens/settings/test-home/.local/share;XDG_STATE_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/screens/settings/test-home/.local/state" LABELS "settings" _BACKTRACE_TRIPLES "/Users/bed/source/make-slack-great-again/tests/CMakeLists.txt;48;add_test;/Users/bed/source/make-slack-great-again/tests/app/screens/settings/CMakeLists.txt;5;msga_add_test;/Users/bed/source/make-slack-great-again/tests/app/screens/settings/CMakeLists.txt;0;")
