# CMake generated Testfile for 
# Source directory: /Users/bed/source/make-slack-great-again/tests/app/mattermost
# Build directory: /Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/mattermost
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test("mattermost_convert" "/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/msga_app_tests" "test_mattermost")
set_tests_properties("mattermost_convert" PROPERTIES  ENVIRONMENT "PLAT_BACKEND=headless" LABELS "mattermost" _BACKTRACE_TRIPLES "/Users/bed/source/make-slack-great-again/tests/CMakeLists.txt;48;add_test;/Users/bed/source/make-slack-great-again/tests/app/mattermost/CMakeLists.txt;11;msga_add_test;/Users/bed/source/make-slack-great-again/tests/app/mattermost/CMakeLists.txt;0;")
