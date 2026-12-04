# CMake generated Testfile for 
# Source directory: /Users/bed/source/make-slack-great-again/tests/app/llm
# Build directory: /Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/llm
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test("llm_llm" "/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/msga_app_tests" "test_llm")
set_tests_properties("llm_llm" PROPERTIES  ENVIRONMENT "PLAT_BACKEND=headless" LABELS "llm" _BACKTRACE_TRIPLES "/Users/bed/source/make-slack-great-again/tests/CMakeLists.txt;48;add_test;/Users/bed/source/make-slack-great-again/tests/app/llm/CMakeLists.txt;7;msga_add_test;/Users/bed/source/make-slack-great-again/tests/app/llm/CMakeLists.txt;0;")
add_test("llm_voice" "/Users/bed/source/make-slack-great-again/build-tests-mac-multi/tests/app/msga_app_tests" "test_voice")
set_tests_properties("llm_voice" PROPERTIES  ENVIRONMENT "PLAT_BACKEND=headless" LABELS "llm" _BACKTRACE_TRIPLES "/Users/bed/source/make-slack-great-again/tests/CMakeLists.txt;48;add_test;/Users/bed/source/make-slack-great-again/tests/app/llm/CMakeLists.txt;7;msga_add_test;/Users/bed/source/make-slack-great-again/tests/app/llm/CMakeLists.txt;0;")
