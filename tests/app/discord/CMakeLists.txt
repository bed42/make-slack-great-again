# msga_app_discord (Multibackend builds): text conversion, the workspace
# record, the backend against the fake server and the gateway over a local
# WebSocket. A suite of msga_app_tests (../CMakeLists.txt).
target_link_libraries(msga_app_tests PRIVATE msga_app_discord)
if(TARGET msga_llm_testkit)
    target_link_libraries(msga_app_tests PRIVATE msga_llm_testkit)
    target_compile_definitions(msga_app_tests PRIVATE MSGA_DISCORD_FAKE_SERVER)
endif()
target_sources(msga_app_tests PRIVATE test_discord.cpp)
msga_add_test(discord COMMAND msga_app_tests test_discord LABELS discord)
