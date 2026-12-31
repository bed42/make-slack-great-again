// Discord: its Markdown ↔ the Store's mrkdwn, ids, the workspace record, the
// backend's READY, events and calls against a fake server, and the gateway's
// handshake over a local WebSocket.
#include "app/discord/api.h"
#include "app/discord/backend.h"
#include "app/discord/convert.h"
#include "app/discord/session.h"
#include "app/model/store.h"
#include "base/file.h"
#include "base/json.h"
#include "base/str.h"
#include "support/test.h"
#ifdef MSGA_DISCORD_FAKE_SERVER
#include "support/fake_llm_server.h"
#include "support/fake_slack_server.h"
#endif

#include <cstdio>
#include <memory>

namespace {

discord::Names names() {
    discord::Names n;
    n.channel     = [](std::string_view id) { return id == "20" ? std::string("general") : ""; };
    n.emoji       = [](std::string_view name, std::string_view, bool) { return std::string(name); };
    n.customEmoji = [](std::string_view name) {
        return name == "blob" ? std::string("blob:77") : name == "spin" ? "a:spin:78" : "";
    };
    return n;
}
std::string in(std::string_view md, bool everyone = false) {
    return discord::toMrkdwn(md, names(), everyone);
}
std::string out(std::string_view mrkdwn) {
    return discord::toMarkdown(mrkdwn, names());
}

} // namespace

TEST("discord toMrkdwn: emphasis, links, tokens") {
    CHECK_STR(in("**bold** and *it*, a < b"), "*bold* and _it_, a &lt; b");
    CHECK_STR(in("<@11> <@!12> in <#20>, <@&30>"), "<@11> <@12> in <#20|general>, <!subteam^30>");
    CHECK_STR(in("<#99> gone"), "<#99> gone");
    CHECK_STR(in("nice <:blob:77> <a:spin:78>"), "nice :blob: :spin:");
    CHECK_STR(in("</play:55> it"), "/play it");
    CHECK_STR(in("**<@11>**"), "*<@11>*");
    CHECK_STR(in("* one\n* two"), in("- one\n- two"));
}

TEST("discord toMrkdwn: @everyone only when the sender may; nothing inside code") {
    CHECK_STR(in("@everyone look", true), "<!everyone> look");
    CHECK_STR(in("@here look", true), "<!here> look");
    CHECK_STR(in("@everyone look"), "@everyone look");
    CHECK_STR(in("`<@11>`"), "`&lt;@11&gt;`");
}

TEST("discord toMarkdown: the composer's mrkdwn back") {
    CHECK_STR(out("*bold* _it_ ~gone~ `code`"), "**bold** _it_ ~~gone~~ `code`");
    CHECK_STR(out("<@11> in <#20|general>"), "<@11> in <#20>");
    CHECK_STR(out(":blob: :spin: :+1:"), "<:blob:77> <a:spin:78> \xF0\x9F\x91\x8D");
    CHECK_STR(out("<!here> <!channel> <!everyone>"), "@here @everyone @everyone");
    CHECK_STR(out(":nosuchemoji:"), ":nosuchemoji:");
}

TEST("discord emoji: a Unicode one's name, with and without its variation mark and tone") {
    CHECK_STR(discord::emojiName("\xF0\x9F\x91\x8D"), "+1");
    CHECK_STR(discord::emojiName("\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD"), "+1::skin-tone-4");
    CHECK_STR(discord::emojiName("\xE2\x9D\xA4"), discord::emojiName("\xE2\x9D\xA4\xEF\xB8\x8F"));
    CHECK(!discord::emojiName("\xE2\x9D\xA4").empty());
    CHECK_STR(discord::emojiName("nothing"), "");
}

TEST("discord ids: a snowflake's time, and an id of a time") {
    // Discord's own example.
    CHECK(discord::snowflakeMs("175928847299117063") == 1462015105796);
    CHECK(discord::snowflakeMs(discord::snowflakeAt(1462015105796)) == 1462015105796);
    CHECK(discord::snowflakeMs("nonsense") == 0);
    CHECK(discord::snowflakeMs("") == 0);
}

TEST("discord credentials: the record round trip, the messages apart from the servers") {
    discord::Credentials c;
    c.token      = "tok";
    c.userId     = "1";
    c.guildId    = "10";
    c.name       = "Guild";
    const auto r = discord::toRecord(c);
    CHECK_STR(r.key(), "discord:1.10");
    const auto back = discord::fromRecord(r);
    CHECK_STR(back.token, "tok");
    CHECK_STR(back.userId, "1");
    CHECK_STR(back.guildId, "10");
    c.guildId.clear();
    CHECK_STR(discord::toRecord(c).key(), "discord:1.dm");
    CHECK(discord::fromRecord(discord::toRecord(c)).guildId.empty());
}

#ifdef MSGA_DISCORD_FAKE_SERVER
namespace {

using fakeslack::app;
using fakeslack::pumpUntil;

void answer(const std::string &path, const std::string &json, int status = 200) {
    json::Writer w;
    w.beginArray().beginObject();
    w.key("__raw").value(json);
    w.key("__status").value(status);
    w.endObject().endArray();
    fakellm::script(app(), path.c_str(), w.take().c_str());
}

// The bodies of the `method` requests to `path` so far ("-" for an empty one).
std::vector<std::string> sent(const char *method, const std::string &path) {
    json::Document d;
    d.parse(fakellm::ctl(app(), "GET", "/_ctl/log").body, nullptr);
    std::vector<std::string> all;
    for (json::Value r : d.root())
        if (r["method"].str() == method && r["path"].str() == path)
            all.emplace_back(r["body"].str().empty() ? "-" : r["body"].str());
    return all;
}

// An id of `minute` minutes into 2026, the n-th of that millisecond.
std::string id(int minute, int n = 0) {
    const uint64_t base = discord::snowflake(discord::snowflakeAt(1767225600000 + minute * 60000));
    return str::number(int64_t(base + uint64_t(n)));
}

// Me (1) in server 10: category 40 with general (20, written last at minute
// 5, read to minute 3, mentioned twice), a read-only one (21), one hidden
// from me (22), one my role 31 opens (23), a voice channel (24). A DM with
// ann (60) and a group (61).
std::string ready() {
    return str::concat(
        {R"({"session_id":"s1","resume_gateway_url":"","user":{"id":"1","username":"me"},
  "user_settings":{"status":"online"},
  "guilds":[{"id":"9","name":"Other","channels":[],"roles":[]},
   {"id":"10","name":"Guild","icon":"abc","owner_id":"2","default_message_notifications":1,
    "roles":[{"id":"10","name":"@everyone","permissions":"3072"},
             {"id":"31","name":"crew","permissions":"0"},{"id":"32","name":"mods","permissions":"0"}],
    "members":[{"user":{"id":"1","username":"me"},"nick":"Mine","roles":["31"]}],
    "emojis":[{"id":"77","name":"blob","animated":false},{"id":"79","name":"fire","animated":true}],
    "channels":[
     {"id":"40","type":4,"name":"Talk","position":1},
     {"id":"24","type":2,"name":"voice","position":0,"parent_id":"40"},
     {"id":"23","type":0,"name":"crew","position":3,"parent_id":"40","permission_overwrites":[
       {"id":"10","type":0,"allow":"0","deny":"1024"},{"id":"31","type":0,"allow":"1024","deny":"0"}]},
     {"id":"22","type":0,"name":"hidden","position":2,"parent_id":"40","permission_overwrites":[
       {"id":"10","type":0,"allow":"0","deny":"1024"},{"id":"32","type":0,"allow":"1024","deny":"0"}]},
     {"id":"21","type":5,"name":"news","position":0,"permission_overwrites":[
       {"id":"10","type":0,"allow":"0","deny":"2048"}]},
     {"id":"20","type":0,"name":"general","topic":"All of it","position":1,"parent_id":"40","last_message_id":")",
         id(5),
         R"("}]}],
  "private_channels":[
   {"id":"60","type":1,"last_message_id":")",
         id(1),
         R"(","recipients":[{"id":"2","username":"ann","global_name":"Ann"}]},
   {"id":"61","type":3,"recipients":[{"id":"2","username":"ann","global_name":"Ann"},{"id":"3","username":"bob"}]}],
  "read_state":{"entries":[{"id":"20","last_message_id":")",
         id(3),
         R"(","mention_count":2}]},
  "user_guild_settings":{"entries":[{"guild_id":"10","muted":false,"message_notifications":3,
    "channel_overrides":[{"channel_id":"23","muted":true,"message_notifications":3},
                         {"channel_id":"21","muted":false,"message_notifications":2}]}]}})"}
    );
}

std::string message(
    const std::string &mid,
    const char        *text,
    const std::string &more    = {},
    const char        *channel = "20"
) {
    return str::concat(
        {R"({"id":")",
         mid,
         R"(","channel_id":")",
         channel,
         R"(","guild_id":"10",)",
         more.find(R"("type":19)") == std::string::npos ? R"("type":0,)" : "",
         R"("content":")",
         text,
         R"(","author":{"id":"2","username":"ann","global_name":"Ann"})",
         more,
         "}"}
    );
}

struct Env {
    model::Store                      store;
    net::Client                       client{app()};
    std::shared_ptr<discord::Session> session;
    std::unique_ptr<discord::Backend> be;
    std::string                       error;
    int                               seq = 1;
    bool                              up  = false;

    explicit Env(const char *guild = "10") {
        fakellm::ctl(app(), "POST", "/_ctl/reset");
        discord::Credentials c;
        c.server    = fakellm::server();
        c.gateway   = "";
        c.token     = "tok";
        c.userId    = "1";
        c.guildId   = guild;
        session     = std::make_shared<discord::Session>(app(), c);
        be          = std::make_unique<discord::Backend>(store, app(), client, c, session);
        be->onError = [this](const std::string &e) { error = e; };
        be->connect([this](bool ok, const std::string &) { up = ok; });
        event("READY", ready());
    }
    void event(const char *type, const std::string &d) {
        session->frameForTest(
            str::concat(
                {R"({"op":0,"s":)", str::number(seq++), R"(,"t":")", type, R"(","d":)", d, "}"}
            )
        );
    }
    const model::Conversation &conv(const char *cid) const {
        return store.conversation(store.findConversation(cid));
    }
    bool history(const char *cid, const std::string &page) {
        answer(str::concat({"/api/v9/channels/", cid, "/messages"}), page);
        bool done = false, ok = false;
        be->loadHistory(store.findConversation(cid), 0, [&](bool o, const std::string &) {
            done = true;
            ok   = o;
        });
        return pumpUntil([&] { return done; }) && ok;
    }
    const model::Message &last(const char *cid) const { return conv(cid).messages.back(); }
};

bool haveServer() {
    if (!fakellm::server().empty() && !fakeslack::server().empty())
        return true;
    std::printf("skip: no python3 for the fake server\n");
    return false;
}

} // namespace

TEST("discord READY: a server's channels as I may see them, with what is unread") {
    if (!haveServer())
        return;
    Env e;
    CHECK(e.up);
    CHECK_STR(e.store.workspaceName, "Guild");
    CHECK(e.store.workspaceIcon.find("/icons/10/abc.png") != std::string::npos);
    CHECK(e.store.conversationCount() == 3); // not the hidden, voice or category ones
    CHECK(e.store.findConversation("22") == model::kNoConv);
    CHECK(e.store.findConversation("24") == model::kNoConv);
    CHECK(e.store.findConversation("60") == model::kNoConv);
    CHECK_STR(e.conv("20").name, "general");
    CHECK_STR(e.conv("20").topic, "All of it");
    CHECK(e.conv("20").unread == 2);
    CHECK(e.conv("20").mentions == 2);
    CHECK(e.conv("20").readOnly.empty());
    CHECK(e.conv("20").notify == model::NotifyLevel::Mentions); // the server's default
    CHECK(!e.conv("21").readOnly.empty());
    CHECK(e.conv("21").notify == model::NotifyLevel::Nothing);
    CHECK(e.conv("23").muted);
    CHECK(e.conv("23").kind == model::ConvKind::Private);
    REQUIRE(e.store.sections().size() == 1);
    CHECK_STR(e.store.sections()[0].name, "Talk");
    CHECK(e.store.sections()[0].convs == std::vector<std::string>({"20", "23"}));
    CHECK_STR(e.store.user(e.store.me).displayName, "Mine");
    CHECK(e.store.findUsergroup("31")->mine);
    CHECK(!e.store.findUsergroup("32")->mine);
    // "fire" is a standard emoji too: the server's goes by another name.
    CHECK(e.store.emojiFor("blob").image.find("/emojis/77.png") != std::string::npos);
    CHECK(e.store.emojiFor("fire").image.empty());
    CHECK(e.store.emojiFor("fire_2").image.find("/emojis/79.gif") != std::string::npos);
}

TEST("discord READY: the direct messages are a workspace of their own") {
    if (!haveServer())
        return;
    Env e("");
    CHECK(e.up);
    CHECK(e.store.conversationCount() == 2);
    CHECK(e.conv("60").kind == model::ConvKind::Dm);
    CHECK_STR(e.store.user(e.conv("60").dmUser).displayName, "Ann");
    CHECK(e.conv("61").kind == model::ConvKind::Group);
    CHECK(e.conv("61").members.size() == 3);
    e.event(
        "MESSAGE_CREATE",
        R"({"id":")" + id(9) +
            R"(","channel_id":"60","type":0,"content":"hi","author":{"id":"2","username":"ann"}})"
    );
    REQUIRE(e.conv("60").messages.size() == 1);
    CHECK(e.conv("60").unread == 1);
    CHECK_STR(e.store.user(e.last("60").user).displayName, "Ann"); // the known name stays
}

TEST("discord: roles and permissions changing show and hide channels") {
    if (!haveServer())
        return;
    Env e;
    e.event(
        "GUILD_MEMBER_UPDATE",
        R"({"guild_id":"10","user":{"id":"1","username":"me"},"roles":["32"]})"
    );
    CHECK(e.conv("22").member);
    CHECK(!e.conv("23").member);
    CHECK(e.conv("20").unread == 2); // what is unread stays
    e.event(
        "GUILD_ROLE_UPDATE",
        R"({"guild_id":"10","role":{"id":"32","name":"mods","permissions":"8"}})"
    );
    CHECK(e.conv("23").member);
    CHECK(e.conv("21").readOnly.empty());
    e.event("CHANNEL_DELETE", R"({"guild_id":"10","id":"22"})");
    CHECK(!e.conv("22").member);
    e.event("CHANNEL_CREATE", R"({"guild_id":"10","id":"25","type":0,"name":"new"})");
    CHECK_STR(e.conv("25").name, "new");
    e.event("CHANNEL_CREATE", R"({"guild_id":"9","id":"26","type":0,"name":"elsewhere"})");
    CHECK(e.store.findConversation("26") == model::kNoConv);
}

TEST("discord: a channel's name and topic, shown and changed") {
    if (!haveServer())
        return;
    Env                  e;
    const model::ConvRef c = e.store.findConversation("20");
    CHECK(e.be->about(c));
    CHECK_STR(e.be->aboutText("see <#23>", false), "see <#23|crew>");
    CHECK_STR(e.be->aboutText("see <#23>", true), "see <#23>");
    answer(
        "/api/v9/channels/20",
        R"({"id":"20","guild_id":"10","type":0,"name":"lobby","topic":"New"})"
    );
    model::Backend::AboutEdit edit;
    edit.name  = "lobby";
    edit.topic = "New";
    bool done  = false;
    e.be->setAbout(c, edit, [&](bool ok, const std::string &) { done = ok; });
    REQUIRE(pumpUntil([&] { return done; }));
    CHECK_STR(sent("PATCH", "/api/v9/channels/20")[0], R"({"name":"lobby","topic":"New"})");
    CHECK_STR(e.conv("20").name, "lobby");
    CHECK_STR(e.conv("20").topic, "New");
}

TEST("discord history: messages with files, previews, reactions, a reply and a thread") {
    if (!haveServer())
        return;
    Env e;
    REQUIRE(e.history(
        "20",
        str::concat(
            {"[",
             message(
                 id(5),
                 "sure",
                 str::concat(
                     {R"(,"type":19,"message_reference":{"message_id":")",
                      id(4),
                      R"("},"mentions":[{"id":"1","username":"me"}])"}
                 )
             ),
             ",",
             message(
                 id(4),
                 "look <:other:88>",
                 R"(,"attachments":[{"id":"a1","filename":"p.png","size":9,"content_type":"image/png","width":1600,"height":400,"url":"https://cdn/p.png?ex=1","proxy_url":"https://media/p.png?ex=1"}],
          "embeds":[{"type":"rich","title":"T","description":"**d**","color":255}],
          "reactions":[{"emoji":{"id":null,"name":"\uD83D\uDC4D"},"count":3,"me":true},{"emoji":{"id":"77","name":"blob"},"count":1,"me":false}])"
             ),
             ",",
             message(
                 id(2),
                 "root",
                 str::concat(
                     {R"(,"thread":{"id":")",
                      id(2),
                      R"(","parent_id":"20","message_count":4,"last_message_id":")",
                      id(3),
                      R"("})"}
                 )
             ),
             "]"}
        )
    ));
    const auto &m = e.conv("20").messages;
    REQUIRE(m.size() == 3);
    CHECK(m[0].replyCount == 4);
    CHECK(m[0].latestReply > m[0].ts);
    CHECK_STR(m[1].text, "look :other:");
    REQUIRE(m[1].files().size() == 1);
    CHECK_STR(m[1].files()[0].path, "https://media/p.png?ex=1&width=800&height=200");
    CHECK_STR(m[1].files()[0].source(), "https://cdn/p.png?ex=1");
    REQUIRE(m[1].attachments().size() == 1);
    CHECK_STR(m[1].attachments()[0].text, "*d*");
    CHECK_STR(m[1].attachments()[0].color, "#0000FF");
    REQUIRE(m[1].reactions.size() == 2);
    CHECK_STR(m[1].reactions[0].name, "+1");
    CHECK(m[1].reactions[0].count == 3);
    CHECK(e.store.reactedByMe(m[1].reactions[0]));
    CHECK_STR(m[1].reactions[1].name, "blob");
    REQUIRE(m[2].extra != nullptr);
    CHECK(m[2].extra->broadcastRoot == m[1].ts);
    CHECK(e.store.mentions(m[2])); // a reply to me, its text silent about it
    CHECK(!e.store.mentions(m[1]));
    // Others' reactions, whose names Discord doesn't list, still count right.
    const std::string who = str::concat(
        {R"({"channel_id":"20","message_id":")",
         id(4),
         R"(","user_id":"3","emoji":{"id":null,"name":"\uD83D\uDC4D"}})"}
    );
    e.event("MESSAGE_REACTION_REMOVE", who);
    CHECK(m[1].reactions[0].count == 2);
    e.event("MESSAGE_REACTION_ADD", who);
    CHECK(m[1].reactions[0].count == 3);
}

TEST("discord history: a gap after a lost connection is filled") {
    if (!haveServer())
        return;
    Env e;
    REQUIRE(e.history("20", "[" + message(id(1), "old") + "]"));
    const auto page = [](int from, int n) {
        std::string s = "[";
        for (int i = 0; i < n; ++i)
            s += (i ? "," : "") + message(id(from - i), "x");
        return s + "]";
    };
    // The connection is lost and comes back with a new READY; a message
    // arrives before the channel is shown again.
    e.event("READY", ready());
    e.event("MESSAGE_CREATE", message(id(81), "live"));
    answer("/api/v9/channels/20/messages", page(81, 50)); // 81…32: full, short of minute 1
    answer("/api/v9/channels/20/messages", page(31, 31)); // 31…1
    e.be->setActiveConversation(e.store.findConversation("20"), 0);
    REQUIRE(pumpUntil([&] { return e.conv("20").messages.size() >= 81; }));
    CHECK(e.conv("20").messages.size() == 81);
    // Closed: shown again, nothing is asked for.
    e.be->setActiveConversation(e.store.findConversation("21"), 0);
    e.be->setActiveConversation(e.store.findConversation("20"), 0);
    fakeslack::pumpFor(200);
    CHECK(sent("GET", "/api/v9/channels/20/messages").size() == 3);
}

TEST("discord history: a refusal is final, a failure is told only after a while") {
    if (!haveServer())
        return;
    Env                  e;
    const model::ConvRef c    = e.store.findConversation("20");
    const std::string    path = "/api/v9/channels/20/messages";
    int                  told = 0;
    const auto           load = [&] {
        e.be->loadHistory(c, 0, [&](bool ok, const std::string &) { told += !ok; });
    };
    answer(path, "bad gateway", 502);
    load();
    fakeslack::pumpFor(1000);
    CHECK(told == 0);
    CHECK(e.conv("20").hasMoreBefore);
    answer(path, R"({"message":"Missing Access","code":50001})", 403);
    load();
    REQUIRE(pumpUntil([&] { return told == 1; }, 1500));
    CHECK(!e.conv("20").hasMoreBefore);
}

TEST("discord events: messages, edits, deletions, reads elsewhere") {
    if (!haveServer())
        return;
    Env e;
    e.event("MESSAGE_CREATE", message(id(6), "one"));
    e.event("MESSAGE_CREATE", message(id(6, 1), "two")); // the same millisecond
    REQUIRE(e.conv("20").messages.size() == 2);
    CHECK_STR(e.last("20").text, "two");
    e.event(
        "MESSAGE_UPDATE", message(id(6), "ONE", R"(,"edited_timestamp":"2026-01-01T00:07:00Z")")
    );
    CHECK_STR(e.conv("20").messages[0].text, "ONE");
    CHECK(e.conv("20").messages[0].edited);
    e.event("MESSAGE_ACK", R"({"channel_id":"20","message_id":")" + id(6, 1) + R"("})");
    CHECK(e.conv("20").unread == 0);
    e.event(
        "MESSAGE_ACK",
        R"({"channel_id":"20","manual":true,"mention_count":0,"message_id":")" + id(6) + R"("})"
    );
    CHECK(e.conv("20").unread == 1);
    e.event("MESSAGE_DELETE", R"({"channel_id":"20","id":")" + id(6) + R"("})");
    CHECK(e.conv("20").messages.size() == 1);
    e.event("MESSAGE_CREATE", message(id(7), "elsewhere", {}, "99")); // no channel of mine
    CHECK(e.store.conversationCount() == 3);
}

TEST("discord events: a webhook's post, a kind msga can't draw") {
    if (!haveServer())
        return;
    Env e;
    e.event(
        "MESSAGE_CREATE",
        str::concat(
            {R"({"id":")",
             id(6),
             R"(","channel_id":"20","type":0,"content":"built","webhook_id":"500","author":{"id":"500","username":"CI","avatar":"ff","bot":true}})"}
        )
    );
    CHECK_STR(e.last("20").subtype(), "bot_message");
    CHECK_STR(e.last("20").extra->botName, "CI");
    CHECK(e.store.findUser("500") == model::kNoUser);
    e.event("MESSAGE_CREATE", message(id(7), ""));
    CHECK(!e.last("20").text.empty());
}

TEST("discord send: files go up as one form") {
    if (!haveServer())
        return;
    Env               e;
    const std::string file = "discord-upload-test.txt";
    REQUIRE(file::writeAtomic(file, "contents"));
    answer(
        "/api/v9/channels/20/messages",
        message(
            id(8),
            "see",
            R"(,"attachments":[{"id":"a1","filename":"t.txt","size":8,"url":"https://cdn/t.txt"}])"
        )
    );
    bool done = false;
    e.be->sendWithFiles(
        e.store.findConversation("20"), "see", 0, {file}, [&](bool ok, const std::string &) {
            done = ok;
        }
    );
    CHECK(e.last("20").files().size() == 1);
    REQUIRE(pumpUntil([&] { return done; }));
    std::remove(file.c_str());
    const std::string form = sent("POST", "/api/v9/channels/20/messages").back();
    CHECK(form.find("payload_json") != std::string::npos);
    CHECK(form.find(R"("content":"see")") != std::string::npos);
    CHECK(form.find(R"(name="files[0]")") != std::string::npos);
    CHECK(form.find("contents") != std::string::npos);
    REQUIRE(e.conv("20").messages.size() == 1);
    CHECK_STR(e.last("20").files()[0].path, "https://cdn/t.txt");
}

TEST("discord threads: a live reply goes under its root, looked up when it isn't loaded") {
    if (!haveServer())
        return;
    Env               e;
    const std::string root = id(2);
    e.event(
        "THREAD_CREATE",
        str::concat({R"({"id":")", root, R"(","guild_id":"10","parent_id":"20","type":11})"})
    );
    answer("/api/v9/channels/20/messages", "[" + message(root, "root") + "]");
    e.event("MESSAGE_CREATE", message(id(6), "in it", {}, root.c_str()));
    const model::ConvRef c = e.store.findConversation("20");
    const model::Ts      t = discord::snowflakeMs(root) * 1000;
    REQUIRE(pumpUntil([&] { return e.store.replies(c, t) && !e.store.replies(c, t)->empty(); }));
    CHECK_STR(e.store.replies(c, t)->front().text, "in it");
    CHECK(e.conv("20").messages.empty()); // not in the channel
}

TEST("discord send: the echo settles it once, a refusal takes it back") {
    if (!haveServer())
        return;
    Env                  e;
    const model::ConvRef c    = e.store.findConversation("20");
    int                  done = 0;
    answer(
        "/api/v9/channels/20/messages",
        str::concat(
            {R"({"id":")",
             id(8),
             R"(","channel_id":"20","type":0,"content":"**hi**","author":{"id":"1","username":"me"}})"}
        )
    );
    e.be->send(c, "*hi*", 0, [&](bool ok, const std::string &) { done += ok; });
    CHECK(e.last("20").pending);
    REQUIRE(pumpUntil([&] { return done; }));
    e.event(
        "MESSAGE_CREATE",
        str::concat(
            {R"({"id":")",
             id(8),
             R"(","channel_id":"20","type":0,"content":"**hi**","author":{"id":"1","username":"me"}})"}
        )
    );
    CHECK(done == 1);
    REQUIRE(e.conv("20").messages.size() == 1);
    CHECK(!e.last("20").pending);
    CHECK_STR(e.last("20").text, "*hi*");
    const auto bodies = sent("POST", "/api/v9/channels/20/messages");
    REQUIRE(bodies.size() == 1);
    CHECK(bodies[0].find(R"("content":"**hi**")") != std::string::npos);

    answer(
        "/api/v9/channels/20/messages", R"({"message":"Missing Permissions","code":50013})", 403
    );
    bool failed = false;
    e.be->send(c, "no", 0, [&](bool ok, const std::string &) { failed = !ok; });
    REQUIRE(pumpUntil([&] { return failed; }));
    CHECK(e.conv("20").messages.size() == 1);
    CHECK(e.error.find("Missing Permissions") != std::string::npos);
}

TEST("discord send: the echo that beats the answer settles it, by its nonce") {
    if (!haveServer())
        return;
    Env               e;
    const std::string path = "/api/v9/channels/20/messages";
    json::Writer      w;
    w.beginArray().beginObject();
    w.key("__raw").value(message(id(8), "hi"));
    w.key("__delay").value(0.5);
    w.endObject().endArray();
    fakellm::script(app(), path.c_str(), w.take().c_str());
    int done = 0;
    e.be->send(e.store.findConversation("20"), "hi", 0, [&](bool ok, const std::string &) {
        done += ok;
    });
    REQUIRE(pumpUntil([&] { return !sent("POST", path).empty(); }));
    json::Document body;
    REQUIRE(body.parse(sent("POST", path)[0], nullptr));
    const std::string nonce(body.root()["nonce"].str());
    e.event("MESSAGE_CREATE", message(id(8), "hi", str::concat({R"(,"nonce":")", nonce, "\""})));
    CHECK(done == 1); // before Discord answered
    REQUIRE(e.conv("20").messages.size() == 1);
    CHECK(!e.last("20").pending);
    fakeslack::pumpFor(800);
    CHECK(done == 1);
    CHECK(e.conv("20").messages.size() == 1);
}

TEST("discord send: a rate limit is waited out") {
    if (!haveServer())
        return;
    Env e;
    answer("/api/v9/channels/20/messages", R"({"message":"slow down","retry_after":0.2})", 429);
    answer("/api/v9/channels/20/messages", message(id(8), "hi"));
    bool done = false;
    e.be->send(e.store.findConversation("20"), "hi", 0, [&](bool ok, const std::string &) {
        done = ok;
    });
    REQUIRE(pumpUntil([&] { return done; }));
    CHECK(sent("POST", "/api/v9/channels/20/messages").size() == 2);
}

TEST("discord send: a thread reply makes the thread; one also to the channel is a Discord reply") {
    if (!haveServer())
        return;
    Env e;
    REQUIRE(e.history("20", "[" + message(id(2), "the root") + "]"));
    const model::ConvRef c    = e.store.findConversation("20");
    const model::Ts      root = e.last("20").ts;
    answer(
        str::concat({"/api/v9/channels/20/messages/", id(2), "/threads"}),
        str::concat({R"({"id":")", id(2), R"(","parent_id":"20"})"})
    );
    answer(
        str::concat({"/api/v9/channels/", id(2), "/messages"}),
        message(id(8), "in", {}, id(2).c_str())
    );
    bool done = false;
    e.be->send(c, "in", root, [&](bool ok, const std::string &) { done = ok; });
    REQUIRE(pumpUntil([&] { return done; }));
    const auto made =
        sent("POST", str::concat({"/api/v9/channels/20/messages/", id(2), "/threads"}));
    REQUIRE(made.size() == 1);
    CHECK(made[0].find(R"("name":"the root")") != std::string::npos);
    CHECK(e.conv("20").messages.size() == 1);
    REQUIRE(e.store.replies(c, root) && e.store.replies(c, root)->size() == 1);

    answer(
        "/api/v9/channels/20/messages",
        message(
            id(9),
            "both",
            str::concat({R"(,"type":19,"message_reference":{"message_id":")", id(2), R"("})"})
        )
    );
    done = false;
    e.be->sendBroadcast(c, "both", root, [&](bool ok, const std::string &) { done = ok; });
    REQUIRE(pumpUntil([&] { return done; }));
    CHECK(
        sent("POST", "/api/v9/channels/20/messages")
            .back()
            .find(str::concat({R"("message_id":")", id(2)})) != std::string::npos
    );
    CHECK(e.conv("20").messages.size() == 2);
    CHECK(e.store.replies(c, root)->size() == 2);
}

TEST("discord: reactions, edits, pins and read marks go to Discord") {
    if (!haveServer())
        return;
    Env e;
    REQUIRE(e.history("20", "[" + message(id(5), "hi") + "]"));
    const model::ConvRef c  = e.store.findConversation("20");
    const model::Ts      ts = e.last("20").ts;
    const std::string    at = str::concat({"/api/v9/channels/20/messages/", id(5)});
    answer(at + "/reactions/%F0%9F%91%8D/@me", "");
    e.be->react(c, ts, "+1", true);
    CHECK(e.last("20").reactions.size() == 1);
    answer(at + "/reactions/blob%3A77/@me", "");
    e.be->react(c, ts, "blob", true);
    answer(at, message(id(5), "new"));
    e.be->edit(c, ts, "_new_");
    answer(str::concat({"/api/v9/channels/20/messages/pins/", id(5)}), "");
    e.be->setPinned(c, ts, true);
    answer(at + "/ack", "{}");
    e.be->markRead(c, ts);
    CHECK(e.conv("20").unread == 0);
    REQUIRE(pumpUntil([&] { return !sent("POST", at + "/ack").empty(); }));
    CHECK(sent("PUT", at + "/reactions/%F0%9F%91%8D/@me").size() == 1);
    CHECK(sent("PUT", at + "/reactions/blob%3A77/@me").size() == 1);
    REQUIRE(sent("PATCH", at).size() == 1);
    CHECK_STR(sent("PATCH", at)[0], R"({"content":"_new_"})");
    CHECK(sent("PUT", str::concat({"/api/v9/channels/20/messages/pins/", id(5)})).size() == 1);
    CHECK_STR(e.error, "");
    // One Discord refuses is taken back.
    answer(at + "/reactions/%F0%9F%8E%89/@me", R"({"message":"Unknown Emoji"})", 400);
    e.be->react(c, ts, "tada", true);
    CHECK(e.last("20").reactions.size() == 3);
    REQUIRE(pumpUntil([&] { return !e.error.empty(); }));
    CHECK(e.last("20").reactions.size() == 2);
}

TEST("discord: the token goes to the API alone; links lead back here") {
    if (!haveServer())
        return;
    Env e;
    REQUIRE(e.history("20", "[" + message(id(5), "hi") + "]"));
    answer("/file.png", "bytes");
    bool done = false;
    e.be->downloadFile(
        fakellm::server() + "/file.png", "/dev/null", [&](bool, const std::string &) {
            done = true;
        }
    );
    REQUIRE(pumpUntil([&] { return done; }));
    json::Document d;
    d.parse(fakellm::ctl(app(), "GET", "/_ctl/log").body, nullptr);
    int with = 0, without = 0;
    for (json::Value r : d.root()) {
        ++(r["headers"]["authorization"].str() == "tok" ? with : without);
        CHECK_STR(r["headers"]["user-agent"].str(), "Mozilla/5.0"); // as every service gets
    }
    CHECK(with == 1);
    CHECK(without == 1);

    const model::ConvRef c    = e.store.findConversation("20");
    const std::string    link = e.be->messageLink(c, e.last("20").ts, 0);
    CHECK_STR(link, "https://discord.com/channels/10/20/" + id(5));
    model::Backend::LinkTarget to;
    done = false;
    CHECK(e.be->resolveLink(link, [&](model::Backend::LinkTarget t, const std::string &) {
        to   = t;
        done = true;
    }));
    REQUIRE(pumpUntil([&] { return done; }));
    CHECK(to.conv == c);
    CHECK(to.ts == e.last("20").ts);
    CHECK(!e.be->resolveLink("https://discord.com/channels/9/20/1", nullptr));
}

TEST("discord sign-in: the direct messages first, then each server; a bad token") {
    if (!haveServer())
        return;
    fakellm::ctl(app(), "POST", "/_ctl/reset");
    net::Client    client(app());
    discord::Calls calls(app(), client, fakellm::server(), "tok");
    answer("/api/v9/users/@me", R"({"id":"1","username":"me"})");
    answer("/api/v9/users/@me/guilds", R"([{"id":"10","name":"Guild"},{"id":"11","name":"Two"}])");
    std::vector<discord::Credentials> got;
    std::string                       error = "?";
    const auto take = [&](std::vector<discord::Credentials> c, std::string e) {
        got   = std::move(c);
        error = std::move(e);
    };
    discord::signIn(calls, "tok", take);
    REQUIRE(pumpUntil([&] { return error != "?"; }));
    CHECK_STR(error, "");
    REQUIRE(got.size() == 3);
    CHECK(got[0].guildId.empty());
    CHECK_STR(got[2].name, "Two");
    CHECK_STR(got[2].token, "tok");
    answer("/api/v9/users/@me", R"({"message":"401: Unauthorized"})", 401);
    error = "?";
    discord::signIn(calls, "bad", take);
    REQUIRE(pumpUntil([&] { return error != "?"; }));
    CHECK_STR(error, "invalid_auth");
    CHECK(got.empty());
}

// ── The gateway, over the fake Slack server's WebSocket ─────────────────────
namespace {

void push(const std::string &frame) {
    json::Writer w;
    w.beginObject();
    w.key("text").value(frame);
    w.endObject();
    fakeslack::ctl("POST", "/_ctl/ws/send", w.take());
}
void hangUp(int code) {
    fakeslack::ctl("POST", "/_ctl/ws/close", str::concat({R"({"code":)", str::number(code), "}"}));
}
// How many sockets were opened, and what was said with opcode `op`.
int sockets() {
    json::Document d;
    d.parse(fakeslack::ctl("GET", "/_ctl/log").body, nullptr);
    int n = 0;
    for (json::Value r : d.root())
        n += r["method"].str() == "ws-open";
    return n;
}
// The code of the last close the client started.
int closedWith() {
    json::Document d;
    d.parse(fakeslack::ctl("GET", "/_ctl/log").body, nullptr);
    int code = 0;
    for (json::Value r : d.root())
        if (r["method"].str() == "ws-close")
            code = int(r["form"]["code"].integer());
    return code;
}
std::vector<std::string> said(int op) {
    json::Document d;
    d.parse(fakeslack::ctl("GET", "/_ctl/log").body, nullptr);
    std::vector<std::string> all;
    for (json::Value r : d.root()) {
        json::Document f;
        if (r["method"].str() == "ws:sm" &&
            f.parse(std::string(r["form"]["text"].str()), nullptr) &&
            f.root()["op"].integer() == op)
            all.push_back(json::write(f.root()["d"]));
    }
    return all;
}

} // namespace

TEST("discord gateway: identifies as msga, beats, resumes, signs in anew, stops at a dead token") {
    if (!haveServer())
        return;
    fakeslack::ctl("POST", "/_ctl/reset");
    discord::Credentials c;
    c.token   = "tok";
    c.gateway = "ws" + fakeslack::server().substr(4) + "/ws/sm-discord";
    std::vector<std::weak_ptr<discord::Session>> pool;
    auto                                         s = discord::Session::forAccount(pool, app(), c);
    CHECK(discord::Session::forAccount(pool, app(), c) == s);
    int                    ready = 0, dead = 0;
    discord::Session::Sink k;
    k.ready        = [&](const json::Value &) { ++ready; };
    k.authLost     = [&] { ++dead; };
    const auto id1 = s->add(k);
    s->start(id1);
    REQUIRE(pumpUntil([&] { return sockets() == 1; }));
    push(R"({"op":10,"d":{"heartbeat_interval":1000}})");
    REQUIRE(pumpUntil([&] { return said(2).size() == 1; }));
    CHECK(said(2)[0].find(R"("browser":"msga")") != std::string::npos);
    CHECK(said(2)[0].find(R"("token":"tok")") != std::string::npos);
    push(
        R"({"op":0,"s":4,"t":"READY","d":{"session_id":"s1","resume_gateway_url":")" + c.gateway +
        R"("}})"
    );
    REQUIRE(pumpUntil([&] { return ready == 1; }));
    // A second workspace gets the same READY, without another sign-in, and
    // what came since.
    int events = 0;
    push(R"({"op":0,"s":4,"t":"MESSAGE_CREATE","d":{}})");
    fakeslack::pumpFor(100);
    int                    later = 0;
    discord::Session::Sink k2;
    k2.ready = [&](const json::Value &) { ++later; };
    k2.event = [&](std::string_view type, const json::Value &) {
        events += type == "MESSAGE_CREATE";
    };
    s->start(s->add(k2));
    REQUIRE(pumpUntil([&] { return later == 1; }));
    CHECK(events == 1);
    CHECK(ready == 1);
    CHECK(said(2).size() == 1);
    // The heartbeat names the last event; unanswered, the connection is given
    // up and resumed where it was.
    REQUIRE(pumpUntil([&] { return said(1).size() >= 1; }));
    CHECK_STR(said(1)[0], "4");
    REQUIRE(pumpUntil([&] { return sockets() == 2; }));
    CHECK(
        pumpUntil([&] { return closedWith() == 4000; }, 2000)
    ); // 1000 would end what is to be resumed
    push(R"({"op":10,"d":{"heartbeat_interval":60000}})");
    REQUIRE(pumpUntil([&] { return said(6).size() == 1; }));
    CHECK(said(6)[0].find(R"("session_id":"s1")") != std::string::npos);
    CHECK(said(6)[0].find(R"("seq":4)") != std::string::npos);
    push(R"({"op":0,"s":5,"t":"RESUMED","d":{}})");
    REQUIRE(pumpUntil([&] { return s->live(); }));
    // Nothing left to resume: a new sign-in.
    push(R"({"op":9,"d":false})");
    REQUIRE(pumpUntil([&] { return sockets() == 3; }));
    push(R"({"op":10,"d":{"heartbeat_interval":60000}})");
    REQUIRE(pumpUntil([&] { return said(2).size() == 2; }));
    // The token refused: every workspace hears, and no more tries.
    hangUp(4004);
    REQUIRE(pumpUntil([&] { return dead == 1; }));
    fakeslack::pumpFor(1500);
    CHECK(sockets() == 3);
    CHECK(discord::Session::forAccount(pool, app(), c) != s); // signed in again: a new one
}
#endif
