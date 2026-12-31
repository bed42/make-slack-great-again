// Discord text ↔ the Store's mrkdwn.
//
// Discord messages are Markdown with <@user>, <@&role>, <#channel>,
// <:name:id> (a server's emoji), <t:epoch:style> and </command:id> tokens,
// and @everyone / @here. The Store keeps Slack's mrkdwn, so a message comes
// in through Claude Code's Markdown renderer with its tokens set aside, and
// they become <@id>, <!subteam^id>, <#id|name>, :name: and so on; the
// composer's mrkdwn goes out the other way.
#pragma once

#include "prim/fn.h"
#include <cstdint>
#include <string>
#include <string_view>

namespace discord {

struct Names {
    // A channel id → its name ("" = unknown).
    prim::Fn<std::string(std::string_view id)>                                  channel;
    // A server's emoji as msga is to call it (it has the picture then).
    prim::Fn<std::string(std::string_view name, std::string_view id, bool gif)> emoji;
    // The way back: "name:id" ("a:name:id" when it moves), "" = not a
    // server's emoji.
    prim::Fn<std::string(std::string_view name)>                                customEmoji;
};

// `everyone`: @everyone and @here mention here (the sender may use them);
// otherwise they are plain text.
std::string toMrkdwn(std::string_view markdown, const Names &names, bool everyone);
std::string toMarkdown(std::string_view mrkdwn, const Names &names);

// A Unicode emoji ("👍", "👋🏽") as msga names it ("+1", "wave::skin-tone-4");
// "" when msga's table lacks it.
std::string emojiName(std::string_view unicode);

// ── Ids ─────────────────────────────────────────────────────────────────────
// Discord's ids ("snowflakes") are numbers as text that hold their time.
uint64_t    snowflake(std::string_view id); // 0 when it isn't one
int64_t     snowflakeMs(std::string_view id);
// The smallest id of that time: for "before" and "after" a time.
std::string snowflakeAt(int64_t epochMs);

// Discord's permission numbers come as text, too large for a double.
inline constexpr uint64_t kAdministrator = 1ull << 3;
inline constexpr uint64_t kViewChannel   = 1ull << 10;
inline constexpr uint64_t kSendMessages  = 1ull << 11;

} // namespace discord
