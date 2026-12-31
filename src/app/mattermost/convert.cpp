#include "app/mattermost/convert.h"

#include "app/claude/render.h"
#include "app/mrkdwn/mrkdwn.h"
#include "app/mrkdwn/to_markdown.h"
#include "base/str.h"

namespace mattermost {

namespace {

bool nameChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
           c == '_' || c == '-';
}

bool wordChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// The token for "@word" / "~word" at the start of `rest` (the marker
// excluded), and how many bytes of it it used; "" when nothing matched.
// Mattermost lets a sentence's full stop or dash follow a name, so those
// come off the end until a name is known.
std::string mention(char marker, std::string_view rest, const Names &names, size_t *used) {
    size_t n = 0;
    while (n < rest.size() && nameChar(rest[n]))
        ++n;
    while (n > 0) {
        const std::string_view word = rest.substr(0, n);
        std::string            token;
        if (marker == '@') {
            if (word == "here")
                token = "<!here>";
            else if (word == "channel")
                token = "<!channel>";
            else if (word == "all")
                token = "<!everyone>";
            else if (names.userId)
                if (const std::string id = names.userId(word); !id.empty())
                    token = "<@" + id + ">";
        } else if (names.channel) {
            if (const std::string ch = names.channel(word); !ch.empty())
                token = "<#" + ch + ">";
        }
        if (!token.empty()) {
            *used = n;
            return token;
        }
        const char last = word.back();
        if (last != '.' && last != '-' && last != '_')
            break;
        --n;
    }
    return {};
}

// Mattermost names a skin tone by a suffix ("+1_light_skin_tone"), msga's
// emoji table the way Slack does ("+1::skin-tone-2"). Longest first.
struct Tone {
    std::string_view mm;
    char             n;
};
constexpr Tone kTones[] = {
    {"_medium_light_skin_tone", '3'},
    {"_medium_dark_skin_tone", '5'},
    {"_medium_skin_tone", '4'},
    {"_light_skin_tone", '2'},
    {"_dark_skin_tone", '6'},
};

// ":name_light_skin_tone:" in text → ":name::skin-tone-2:".
std::string tonesToMsga(std::string s) {
    for (const Tone &t : kTones) {
        const std::string from = std::string(t.mm) + ":";
        const std::string to   = std::string("::skin-tone-") + t.n + ":";
        for (size_t at = 0; (at = s.find(from, at)) != std::string::npos; at += to.size())
            s.replace(at, from.size(), to);
    }
    return s;
}

} // namespace

std::string emojiToMsga(std::string_view name) {
    for (const Tone &t : kTones)
        if (name.size() > t.mm.size() && name.substr(name.size() - t.mm.size()) == t.mm)
            return std::string(name.substr(0, name.size() - t.mm.size())) + "::skin-tone-" + t.n;
    return std::string(name);
}

std::string emojiToMattermost(std::string_view name) {
    const size_t at = name.find("::skin-tone-");
    if (at == std::string_view::npos || at + 12 >= name.size())
        return std::string(name);
    for (const Tone &t : kTones)
        if (name[at + 12] == t.n)
            return std::string(name.substr(0, at)) + std::string(t.mm);
    return std::string(name.substr(0, at));
}

std::string toMrkdwn(std::string_view markdown, const Names &names) {
    const std::string rendered = claude::renderMarkdown(mrkdwn::protectEscapes(markdown));
    std::string       out;
    out.reserve(rendered.size() + 16);
    bool         fence = false, span = false, token = false;
    const size_t n = rendered.size();
    for (size_t i = 0; i < n; ++i) {
        const char c = rendered[i];
        if (c == '`' && i + 2 < n && rendered[i + 1] == '`' && rendered[i + 2] == '`') {
            fence = !fence;
            out.append("```");
            i += 2;
            continue;
        }
        if (!fence && c == '`')
            span = !span;
        if (!fence && !span) {
            if (c == '<')
                token = true;
            else if (c == '>')
                token = false;
        }
        const bool                        plain  = !fence && !span && !token;
        // The renderer writes a lone '~' as "&#126;" (literal, not a strike).
        static constexpr std::string_view kTilde = "&#126;";
        if (plain && rendered.compare(i, kTilde.size(), kTilde) == 0 &&
            (i == 0 || !wordChar(rendered[i - 1]))) {
            size_t            used = 0;
            const std::string t =
                mention('~', std::string_view(rendered).substr(i + kTilde.size()), names, &used);
            if (!t.empty()) {
                out += t;
                i += kTilde.size() - 1 + used;
                continue;
            }
        }
        // (A raw '~' is a strikethrough mark: lone ones came as "&#126;".)
        if (plain && c == '@' && (i == 0 || !wordChar(rendered[i - 1]))) {
            size_t            used = 0;
            const std::string t =
                mention(c, std::string_view(rendered).substr(i + 1), names, &used);
            if (!t.empty()) {
                out += t;
                i += used;
                continue;
            }
        }
        out += c;
    }
    return tonesToMsga(mrkdwn::restoreEscapes(out));
}

std::string toMarkdown(std::string_view mrkdwnText, const Names &names) {
    using K         = mrkdwn::Kind;
    std::string out = mrkdwn::toMarkdown(
        mrkdwnText, [&names](const mrkdwn::Entity &e, std::string_view shown) -> std::string {
            switch (e.kind) {
            case K::User: {
                const std::string u = names.username ? names.username(e.data) : std::string();
                return u.empty() ? std::string(shown) : "@" + u;
            }
            case K::Channel: {
                const std::string c = names.channelSlug ? names.channelSlug(e.data) : std::string();
                return c.empty() ? std::string(shown) : "~" + c;
            }
            case K::Here:
                return e.data.empty() || e.data == "here" ? "@here" : "@all";
            case K::ChannelCmd:
                return "@channel";
            default:
                return std::string(shown);
            }
        }
    );
    // ":+1::skin-tone-2:" (the parser sees two emoji) → ":+1_light_skin_tone:".
    for (const Tone &t : kTones) {
        const std::string from = std::string("::skin-tone-") + t.n + ":";
        const std::string to   = std::string(t.mm) + ":";
        for (size_t at = 0; (at = out.find(from, at)) != std::string::npos; at += to.size())
            out.replace(at, from.size(), to);
    }
    return out;
}

} // namespace mattermost
