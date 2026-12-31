#include "app/discord/convert.h"

#include "app/claude/render.h"
#include "app/mrkdwn/emoji.h"
#include "app/mrkdwn/markdown.h"
#include "app/mrkdwn/to_markdown.h"
#include "base/str.h"

#include <ctime>
#include <unordered_map>
#include <vector>

namespace discord {

namespace {

constexpr int64_t kEpochMs = 1420070400000; // 2015: where Discord's ids start

bool digits(std::string_view s) {
    return !s.empty() && s.find_first_not_of("0123456789") == std::string_view::npos;
}

// "<t:1735689600:R>": the time, in the reader's zone (one form for every
// style; "R" would have to count).
std::string timeText(std::string_view secs) {
    const std::time_t t = std::time_t(snowflake(secs));
    std::tm           tm{};
#ifdef _WIN32
    if (localtime_s(&tm, &t) != 0)
        return {};
#else
    if (!localtime_r(&t, &tm))
        return {};
#endif
    char buf[32];
    return std::string(buf, std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tm));
}

// The mrkdwn for Discord's token `body` ("@123" of "<@123>"); "" = not one.
std::string tokenText(std::string_view body, const Names &names) {
    const auto after = [&](std::string_view prefix) {
        return str::startsWith(body, prefix) ? body.substr(prefix.size()) : std::string_view();
    };
    if (const auto id = after("@&"); digits(id))
        return str::concat({"<!subteam^", id, ">"});
    if (const auto id = after("@!"); digits(id)) // the old form, with a nickname
        return str::concat({"<@", id, ">"});
    if (const auto id = after("@"); digits(id))
        return str::concat({"<@", id, ">"});
    if (const auto id = after("#"); digits(id)) {
        const std::string name = names.channel ? names.channel(id) : std::string();
        return name.empty() ? str::concat({"<#", id, ">"})
                            : str::concat({"<#", id, "|", mrkdwn::escapeEntities(name), ">"});
    }
    if (const auto t = after("t:"); !t.empty()) {
        const std::string_view secs = t.substr(0, t.find(':'));
        return digits(secs) ? timeText(secs) : std::string();
    }
    if (const auto cmd = after("/"); !cmd.empty()) {
        const size_t colon = cmd.rfind(':');
        return colon != std::string_view::npos && digits(cmd.substr(colon + 1))
                   ? "/" + mrkdwn::escapeEntities(cmd.substr(0, colon))
                   : std::string();
    }
    const bool gif = str::startsWith(body, "a:");
    if (const auto e = after(gif ? "a:" : ":"); !e.empty()) {
        const size_t colon = e.find(':');
        if (colon == 0 || colon == std::string_view::npos || !digits(e.substr(colon + 1)))
            return {};
        const std::string_view name = e.substr(0, colon);
        const std::string      ours =
            names.emoji ? names.emoji(name, e.substr(colon + 1), gif) : std::string(name);
        return str::concat({":", ours, ":"});
    }
    return {};
}

// A token set aside while the Markdown is rendered: its index between two
// private-use characters, apart from protectEscapes' U+E000…E07F.
constexpr std::string_view kOpen = "\xEE\x84\x80", kClose = "\xEE\x84\x81"; // U+E100, U+E101

} // namespace

uint64_t snowflake(std::string_view id) {
    uint64_t v = 0;
    if (id.size() > 20)
        return 0;
    for (char c : id) {
        if (c < '0' || c > '9')
            return 0;
        v = v * 10 + uint64_t(c - '0');
    }
    return v;
}

int64_t snowflakeMs(std::string_view id) {
    const uint64_t v = snowflake(id);
    return v ? int64_t(v >> 22) + kEpochMs : 0;
}

std::string snowflakeAt(int64_t epochMs) {
    return str::number(epochMs > kEpochMs ? (epochMs - kEpochMs) << 22 : int64_t(0));
}

std::string toMrkdwn(std::string_view md, const Names &names, bool everyone) {
    std::vector<std::string> tokens;
    std::string              text;
    text.reserve(md.size());
    const auto aside = [&](std::string t) {
        text.append(kOpen).append(str::number(int64_t(tokens.size()))).append(kClose);
        tokens.push_back(std::move(t));
    };
    bool fence = false, span = false;
    for (size_t i = 0; i < md.size(); ++i) {
        const std::string_view rest = md.substr(i);
        if (str::startsWith(rest, "```")) {
            fence = !fence;
            text += "```";
            i += 2;
            continue;
        }
        const char c = md[i];
        if (!fence && c == '`')
            span = !span;
        if (!fence && !span) {
            if (c == '\\' && i + 1 < md.size()) { // protectEscapes' business
                text += c;
                text += md[++i];
                continue;
            }
            if (c == '<')
                if (const size_t end = rest.find('>'); end != std::string_view::npos && end < 128)
                    if (std::string t = tokenText(rest.substr(1, end - 1), names); !t.empty()) {
                        aside(std::move(t));
                        i += end;
                        continue;
                    }
            if (c == '@' && everyone) {
                const bool all = str::startsWith(rest, "@everyone");
                if (all || str::startsWith(rest, "@here")) {
                    aside(all ? "<!everyone>" : "<!here>");
                    i += all ? 8 : 4;
                    continue;
                }
            }
        }
        text += c;
    }
    text = mrkdwn::restoreEscapes(
        claude::renderMarkdown(mrkdwn::markdownItalics(mrkdwn::protectEscapes(text)))
    );
    if (tokens.empty())
        return text;
    std::string out;
    out.reserve(text.size() + 16 * tokens.size());
    size_t at = 0;
    for (size_t open; (open = text.find(kOpen, at)) != std::string::npos;) {
        const size_t from = open + kOpen.size(), close = text.find(kClose, from);
        if (close == std::string::npos)
            break;
        out.append(text, at, open - at);
        const std::string_view n = std::string_view(text).substr(from, close - from);
        if (digits(n) && snowflake(n) < tokens.size())
            out += tokens[size_t(snowflake(n))];
        at = close + kClose.size();
    }
    return out.append(text, at, std::string::npos);
}

std::string toMarkdown(std::string_view text, const Names &names) {
    using K = mrkdwn::Kind;
    return mrkdwn::toMarkdown(
        text, [&names](const mrkdwn::Entity &e, std::string_view shown) -> std::string {
            switch (e.kind) {
            case K::User:
                return str::concat({"<@", e.data, ">"});
            case K::Usergroup:
                return str::concat({"<@&", e.data, ">"});
            case K::Channel:
                return str::concat({"<#", e.data, ">"});
            case K::Here:
                return e.data.empty() || e.data == "here" ? "@here" : "@everyone";
            case K::ChannelCmd:
                return "@everyone";
            case K::Emoji: {
                const std::string own = names.customEmoji ? names.customEmoji(e.data) : "";
                if (!own.empty()) // "a:name:id" is <a:name:id>, "name:id" <:name:id>
                    return str::concat({str::startsWith(own, "a:") ? "<" : "<:", own, ">"});
                const std::string u = emoji::toUnicode(e.data);
                return u.empty() ? std::string(shown) : u;
            }
            default:
                return std::string(shown);
            }
        }
    );
}

std::string emojiName(std::string_view unicode) {
    // Compared without U+FE0F ("as a picture"), which not every sender
    // writes; a skin tone (U+1F3FB…F) is a suffix of the name.
    const auto plain = [](std::string_view s, char *tone) {
        std::string out;
        for (size_t i = 0; i < s.size();) {
            if (s.compare(i, 3, "\xEF\xB8\x8F") == 0) {
                i += 3;
            } else if (
                tone && i > 0 && s.compare(i, 3, "\xF0\x9F\x8F") == 0 && i + 3 < s.size() &&
                uint8_t(s[i + 3]) >= 0xBB && uint8_t(s[i + 3]) <= 0xBF
            ) {
                *tone = char('2' + (uint8_t(s[i + 3]) - 0xBB));
                i += 4;
            } else {
                out += s[i++];
            }
        }
        return out;
    };
    // The few a workspace uses, found once each: the table has no index
    // this way round.
    static std::unordered_map<std::string, std::string> seen;
    char                                                tone = 0;
    const std::string                                   want = plain(unicode, &tone);
    auto [it, added]                                         = seen.try_emplace(want);
    if (added)
        emoji::forEach([&, &found = it->second](std::string_view name, const std::string &u) {
            if (plain(u, nullptr) != want)
                return true;
            found = std::string(name);
            return false;
        });
    if (it->second.empty() || !tone)
        return it->second;
    return str::concat({it->second, "::skin-tone-", std::string_view(&tone, 1)});
}

} // namespace discord
