#include "app/mrkdwn/to_markdown.h"

#include "base/str.h"

#include <vector>

namespace mrkdwn {

namespace {

bool asciiPunct(char c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') ||
           (c >= '{' && c <= '~');
}

} // namespace

std::string protectEscapes(std::string_view md) {
    std::string out;
    out.reserve(md.size());
    bool         fence = false, span = false;
    const size_t n = md.size();
    for (size_t i = 0; i < n; ++i) {
        const char c = md[i];
        if (c == '`' && i + 2 < n && md[i + 1] == '`' && md[i + 2] == '`') {
            fence = !fence;
            out.append("```");
            i += 2;
            continue;
        }
        if (!fence && c == '`')
            span = !span;
        if (!fence && !span && c == '\\' && i + 1 < n && asciiPunct(md[i + 1])) {
            const unsigned char p = static_cast<unsigned char>(md[++i]);
            out += char(0xEE);
            out += char(0x80 | (p >> 6));
            out += char(0x80 | (p & 0x3F));
            continue;
        }
        out += c;
    }
    return out;
}

std::string restoreEscapes(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        if (b == 0xEE && i + 2 < s.size() &&
            (static_cast<unsigned char>(s[i + 1]) & 0xFE) == 0x80) {
            const int p = ((static_cast<unsigned char>(s[i + 1]) & 1) << 6) |
                          (static_cast<unsigned char>(s[i + 2]) & 0x3F);
            out += str::concat({"&#", str::number(p), ";"});
            i += 2;
            continue;
        }
        out += s[i];
    }
    return out;
}

std::string toMarkdown(std::string_view mrkdwnText, TokenFn tokenOf) {
    const Rich         rich = parse(mrkdwnText);
    const std::string &text = rich.text;
    using K                 = Kind;
    // Where each entity opens; replacing ones (mentions, emoji, bare links)
    // stand for their whole range, wrappers close where they end.
    std::vector<std::vector<const Entity *>> opens(text.size() + 1);
    for (const Entity &e : rich.entities)
        if (e.start <= text.size())
            opens[e.start].push_back(&e);
    std::string                 out;
    std::vector<const Entity *> stack; // open wrappers, innermost last
    int                         quote = 0;
    size_t                      i     = 0;
    while (i <= text.size()) {
        // Close what ends here, innermost first.
        while (!stack.empty() && stack.back()->end() <= i) {
            const Entity &e = *stack.back();
            stack.pop_back();
            switch (e.kind) {
            case K::Bold:
                out += "**";
                break;
            case K::Italic:
                out += '_';
                break;
            case K::Strike:
                out += "~~";
                break;
            case K::Code:
                out += '`';
                break;
            case K::Pre:
                if (!out.empty() && out.back() != '\n')
                    out += '\n';
                out += "```";
                if (i < text.size() && text[i] != '\n') // text after it: a line of its own
                    out += '\n';
                break;
            case K::Link:
                if (text.compare(e.start, e.length, e.data) != 0)
                    out += "](" + e.data + ")";
                break;
            case K::Quote:
                --quote;
                break;
            default:
                break;
            }
        }
        if (i == text.size())
            break;
        bool replaced = false;
        for (const Entity *e : opens[i]) {
            std::string token;
            switch (e->kind) {
            case K::User:
            case K::Channel:
            case K::Here:
            case K::ChannelCmd:
            case K::Emoji:
            case K::Usergroup:
            case K::MessageLink:
                token = tokenOf(*e, std::string_view(text).substr(e->start, e->length));
                break;
            case K::Link:
                if (text.compare(e->start, e->length, e->data) == 0) {
                    token = e->data;
                    break;
                }
                out += '[';
                stack.push_back(e);
                continue;
            case K::Bold:
                out += "**";
                stack.push_back(e);
                continue;
            case K::Italic:
                out += '_';
                stack.push_back(e);
                continue;
            case K::Strike:
                out += "~~";
                stack.push_back(e);
                continue;
            case K::Code:
                out += '`';
                stack.push_back(e);
                continue;
            case K::Pre:
                if (!out.empty() && out.back() != '\n')
                    out += '\n';
                out += "```";
                if (e->start >= text.size() || text[e->start] != '\n')
                    out += '\n';
                stack.push_back(e);
                continue;
            case K::Quote:
                if (!out.empty() && out.back() != '\n') // the parser keeps no newline before it
                    out += '\n';
                out += "> ";
                ++quote;
                stack.push_back(e);
                continue;
            case K::Underline:
                stack.push_back(e);
                continue;
            }
            out += token;
            i        = e->end();
            replaced = true;
            break;
        }
        if (replaced)
            continue;
        const char c = text[i++];
        out += c;
        if (c == '\n' && quote > 0)
            out += "> ";
    }
    // A quote's range takes its line break along: an empty quoted line, or a
    // break the message didn't end with, goes.
    if (out.size() >= 3 && out.compare(out.size() - 3, 3, "\n> ") == 0)
        out.resize(out.size() - 3);
    if (!out.empty() && out.back() == '\n' && (mrkdwnText.empty() || mrkdwnText.back() != '\n'))
        out.pop_back();
    return out;
}

} // namespace mrkdwn
