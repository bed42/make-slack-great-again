# msga_app_discord — the Discord workspace: one server of an account (or its
# direct messages) over the REST API v9 and the gateway WebSocket. Built only
# with -DMSGA_MULTIBACKEND=ON.
add_library(msga_app_discord STATIC
    api.cpp
    convert.cpp
    session.cpp
    backend.cpp
)
# Messages are Markdown: Claude Code's renderer turns them into mrkdwn.
target_link_libraries(msga_app_discord PUBLIC msga_app_core msga_net msga_flags PRIVATE msga_app_claude)
