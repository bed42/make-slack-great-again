# CMake generated Testfile for 
# Source directory: /Users/bed/source/make-slack-great-again/tests/app/spell
# Build directory: /Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/spell
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test("spell_tests" "/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/msga_app_tests" "test_spell")
set_tests_properties("spell_tests" PROPERTIES  ENVIRONMENT "PLAT_BACKEND=headless;HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/spell/test-home;XDG_CONFIG_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/spell/test-home/.config;XDG_CACHE_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/spell/test-home/.cache;XDG_DATA_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/spell/test-home/.local/share;XDG_STATE_HOME=/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/spell/test-home/.local/state" LABELS "spell" _BACKTRACE_TRIPLES "/Users/bed/source/make-slack-great-again/tests/CMakeLists.txt;48;add_test;/Users/bed/source/make-slack-great-again/tests/app/spell/CMakeLists.txt;7;msga_add_test;/Users/bed/source/make-slack-great-again/tests/app/spell/CMakeLists.txt;0;")
