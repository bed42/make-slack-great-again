// The composer's mrkdwn as Markdown, for the services that speak it
// (Mattermost, Discord), and what their Markdown needs on its way in.
#pragma once

#include "app/mrkdwn/mrkdwn.h"

#include "prim/fn.h"
#include <string>
#include <string_view>

namespace mrkdwn {

// What the service writes for a mention, a channel, @here, an emoji, a user
// group or a message link; `shown` is its text here.
using TokenFn = prim::FnRef<std::string(const Entity &e, std::string_view shown)>;
std::string toMarkdown(std::string_view mrkdwn, TokenFn token);

// Markdown's backslash escapes ("\_", "\*": the character itself, never a
// mark) outside code, each as a private-use character (U+E000 + the ASCII
// code) that claude::renderMarkdown passes through untouched; restoreEscapes
// makes them msga's literal "&#NN;" references afterwards.
std::string protectEscapes(std::string_view markdown);
std::string restoreEscapes(const std::string &rendered);

} // namespace mrkdwn
