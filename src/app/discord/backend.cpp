#include "app/discord/backend.h"

#include "app/claude/render.h"
#include "app/discord/convert.h"
#include "app/discord/session.h"
#include "app/model/download.h"
#include "app/model/image_size.h"
#include "app/model/jobs.h"
#include "app/model/upload_jobs.h"
#include "app/mrkdwn/mrkdwn.h"
#include "base/file.h"
#include "base/i18n.h"
#include "base/log.h"
#include "base/mime.h"
#include "base/str.h"
#include "base/time.h"

#include "prim/sort.h"
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace discord {

using i18n::tr;
using model::ConvRef;
using model::kNoConv;
using model::kNoUser;
using model::Ts;
using model::UserRef;

namespace {

constexpr int     kPageSize        = 50;
constexpr int     kThreadPage      = 100;
constexpr int     kMaxThreadPages  = 5;
// Pages fetched to close a gap between the history held and the newest page;
// past them the old part goes, to be paged in again.
constexpr int     kMaxGapPages     = 4;
constexpr int     kRetryMs         = 5000;  // a failed page may be asked for again
constexpr int     kReadDelayMs     = 800;   // read marks gathered this long
constexpr int     kTypingMs        = 10000; // someone typing shows this long without a repeat
constexpr int64_t kTypingSendUs    = 8'000'000;
constexpr int     kTrimMs          = 10 * 60'000; // Store::trimIdleHistory, this often
constexpr int64_t kTrimQuietUs     = 60 * 60'000'000ll;
constexpr int     kDownloadMs      = 300000;
constexpr int     kThumbMax        = 800; // px: an inline picture is scaled by Discord
constexpr size_t  kThreadNameBytes = 90;  // of Discord's 100 characters
constexpr size_t  kMemberBatch     = 100; // user ids per member request
constexpr int     kThreadExists    = 160004;

enum ChannelType {
    kText         = 0,
    kDm           = 1,
    kGroupDm      = 3,
    kCategory     = 4,
    kAnnouncement = 5,
};
enum MessageType {
    kDefault       = 0,
    kRecipientAdd  = 1,
    kRecipientGone = 2,
    kCall          = 3,
    kNameChange    = 4,
    kIconChange    = 5,
    kPinned        = 6,
    kJoin          = 7,
    kBoost         = 8, // 8 to 11
    kThreadCreated = 18,
    kReply         = 19,
    kThreadStarter = 21,
};
enum GatewayOp { kRequestMembers = 8, kSubscribe = 14 };
enum Level { kAll = 0, kMentions = 1, kNothing = 2, kInherit = 3 };

std::string own(json::Value v) {
    return std::string(v.str());
}

uint64_t bits(json::Value v) {
    return snowflake(v.str()); // a number as text
}

template <class F>
std::string object(F members) {
    json::Writer w;
    w.beginObject();
    members(w);
    w.endObject();
    return w.take();
}

// Some lists come as they are, or as {"entries": […]}.
json::Value entries(json::Value v) {
    return v.isArray() ? v : v["entries"];
}

// A server's own fields sit in it, or in its "properties".
json::Value guildField(json::Value g, const char *key) {
    const json::Value v = g[key];
    return v.exists() ? v : g["properties"][key];
}

std::string hexColor(int64_t rgb) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string           out    = "#";
    for (int shift = 20; shift >= 0; shift -= 4)
        out += kHex[(rgb >> shift) & 15];
    return out;
}

// A picture's URL scaled to fit kThumbMax ("" for none).
std::string scaled(std::string url, int width, int height, const char *more = "") {
    if (url.empty() || width <= 0 || height <= 0)
        return url;
    const double k = std::min(1.0, double(kThumbMax) / std::max(width, height));
    return str::concat(
        {url,
         url.find('?') == std::string::npos ? "?" : "&",
         "width=",
         str::number(std::max(1, int(width * k))),
         "&height=",
         str::number(std::max(1, int(height * k))),
         more}
    );
}

} // namespace

struct Backend::Impl {
    struct Overwrite {
        std::string id;
        uint64_t    allow = 0, deny = 0;
    };
    struct Channel { // of the server, seen or not
        std::string            id, parent, name, topic, last;
        int                    type = kText, position = 0;
        std::vector<Overwrite> overwrites;
    };
    struct Role {
        std::string name;
        uint64_t    permissions = 0;
    };
    struct Prefs { // how a channel, category or server notifies
        bool muted = false;
        int  level = kInherit;
    };
    struct ThreadRef { // a Discord thread: the channel and message it hangs off
        std::string channel, root;
    };
    struct Send {
        ConvRef               conv   = kNoConv;
        Ts                    thread = 0, local = 0;
        bool                  reply   = false; // a Discord reply, not into a thread
        bool                  settled = false;
        std::string           nonce;
        Done                  done;
        model::UploadJobs::Id job = 0;
    };
    struct TypingMark {
        ConvRef       conv;
        UserRef       user;
        Ts            thread;
        plat::TimerId timer;
    };

    Backend                 &b;
    model::Store            &store;
    plat::App               &app;
    net::Client             &client;
    const Credentials        creds;
    std::shared_ptr<Session> session;
    Session::SinkId          sink = 0;
    Calls                    calls;
    Names                    names;
    std::shared_ptr<bool>    alive = std::make_shared<bool>(true);
    Done                     connecting;
    bool                     authLost = false;

    std::unordered_map<std::string, Ts> tsOf;
    std::unordered_map<Ts, std::string> idOf;

    // The server.
    std::string                                  ownerId;
    int                                          defaultLevel = kAll;
    std::unordered_map<std::string, Channel>     channels;
    std::unordered_map<std::string, Role>        roles;
    std::vector<std::string>                     myRoles;
    Prefs                                        guildPrefs;
    std::unordered_map<std::string, Prefs>       channelPrefs;
    std::unordered_map<std::string, ThreadRef>   threads;   // by the thread's id
    std::unordered_map<std::string, std::string> threadOf;  // a message → its thread, ids differing
    std::unordered_map<std::string, std::string> emojiName; // an emoji's id → its name here
    std::unordered_map<std::string, std::string> emojiId;   // that name → "name:id" / "a:name:id"
    std::unordered_set<std::string>              named;     // members whose nickname is known
    std::vector<std::string>                     toName;    // …to ask for
    bool                                         usersTouched = false, subscribed = false;

    ConvRef                            active       = kNoConv;
    Ts                                 activeThread = 0;
    std::vector<std::shared_ptr<Send>> sends;
    model::UploadJobs                  uploads{store};
    std::vector<std::shared_ptr<Done>> downloads;
    std::unique_ptr<net::Client>       transfers; // files: apart from the calls
    std::vector<TypingMark>            typing;
    std::unordered_map<ConvRef, Ts>    toRead;
    // Conversations a lost connection may have left a gap in → the newest
    // message held then. Closed when next shown.
    std::unordered_map<ConvRef, Ts>    stale;
    std::unordered_set<plat::TimerId>  retries; // failed pages, to be told
    plat::TimerId                      readTimer = 0, trimTimer = 0;
    std::pair<std::string, int64_t>    typingSent; // where and when I last said so
    int64_t                            lastNonce = 0;

    Impl(
        Backend                 &backend,
        model::Store            &s,
        plat::App               &a,
        net::Client             &c,
        Credentials              cr,
        std::shared_ptr<Session> ss
    )
        : b(backend), store(s), app(a), client(c), creds(std::move(cr)), session(std::move(ss)),
          calls(a, c, creds.server, creds.token) {
        calls.onAuthLost = [this] { session->tokenDead(); };
        names.channel    = [this](std::string_view id) { return channelName(std::string(id)); };
        names.emoji      = [this](std::string_view name, std::string_view id, bool gif) {
            return addEmoji(std::string(name), std::string(id), gif);
        };
        names.customEmoji = [this](std::string_view name) {
            const auto it = emojiId.find(std::string(name));
            return it == emojiId.end() ? std::string() : it->second;
        };
        Session::Sink k;
        k.ready         = [this](const json::Value &d) { onReady(d); };
        k.event         = [this](std::string_view type, const json::Value &d) { onEvent(type, d); };
        k.down          = [this](const std::string &error) { connected(false, error); };
        k.authLost      = [this] { loseAuth(); };
        k.statusChanged = [this] { store.usersChanged(store.me); };
        sink            = session->add(std::move(k));
    }

    ~Impl() {
        session->remove(sink);
        *alive = false;
        calls.cancelAll();
        for (plat::TimerId t : {readTimer, trimTimer})
            if (t)
                app.cancelTimer(t);
        for (plat::TimerId t : retries)
            app.cancelTimer(t);
        for (const TypingMark &m : typing)
            app.cancelTimer(m.timer);
        transfers.reset();
        for (const auto &d : downloads)
            if (Done done = std::exchange(*d, nullptr))
                done(false, "cancelled");
    }

    bool dms() const { return creds.guildId.empty(); }

    // ── Calls ───────────────────────────────────────────────────────────────
    // A write whose answer matters only when it fails: Discord's words then.
    void fire(std::string_view method, std::string path, std::string json = {}) {
        calls.run(
            method,
            std::move(path),
            std::move(json),
            [this](json::Document &, const std::string &err) {
                if (!err.empty())
                    say(err);
            }
        );
    }
    void say(const std::string &what) {
        if (b.onError)
            b.onError(what);
    }
    // `fn` on a later loop turn (never inside the call that was given it).
    template <class F>
    void later(F fn) {
        app.post([fn = std::move(fn), a = std::weak_ptr<bool>(alive)] {
            if (!a.expired())
                fn();
        });
    }
    void later(Done done, bool ok, std::string error) {
        if (done)
            later([done = std::move(done), ok, error = std::move(error)] { done(ok, error); });
    }
    void connected(bool ok, const std::string &error) {
        if (Done done = std::exchange(connecting, nullptr))
            done(ok, error);
    }
    void loseAuth() {
        if (std::exchange(authLost, true))
            return;
        if (connecting)
            return connected(false, "invalid_auth");
        if (b.onAuthLost)
            later([this] { b.onAuthLost("invalid_auth"); });
    }
    net::Client &transferClient() {
        if (!transfers)
            transfers = std::make_unique<net::Client>(app);
        return *transfers;
    }

    // ── Ids ─────────────────────────────────────────────────────────────────
    Ts tsFor(const std::string &id) {
        if (const auto it = tsOf.find(id); it != tsOf.end())
            return it->second;
        Ts ts = snowflakeMs(id) * 1000;
        if (!ts)
            return 0;
        while (idOf.count(ts) || pendingAt(ts))
            ++ts;
        tsOf.emplace(id, ts);
        idOf.emplace(ts, id);
        return ts;
    }
    bool pendingAt(Ts ts) const {
        return std::any_of(sends.begin(), sends.end(), [ts](const auto &s) {
            return s->local == ts;
        });
    }
    Ts knownTs(json::Value id) const {
        const auto it = tsOf.find(own(id));
        return it == tsOf.end() ? 0 : it->second;
    }
    const std::string &messageId(Ts ts) const { // "" when it isn't one of Discord's
        static const std::string none;
        const auto               it = idOf.find(ts);
        return it == idOf.end() ? none : it->second;
    }
    // The message's id, or one of its time.
    std::string idAt(Ts ts) const {
        const std::string &id = messageId(ts);
        return id.empty() ? snowflakeAt(ts / 1000 + 1) : id;
    }
    const std::string &convId(ConvRef c) const { return store.conversation(c).id; }
    std::string        channelPath(ConvRef c, std::string_view more = {}) const {
        return str::concat({"/channels/", convId(c), more});
    }
    // The channel a message lives in: its thread's, for a reply there.
    std::string messagePath(ConvRef c, Ts ts) const {
        const model::Message *m    = store.findMessage(c, ts);
        std::string           home = convId(c);
        if (m && m->isReply() && !(m->extra && m->subtype() == "thread_broadcast"))
            if (const std::string t = threadAt(m->threadTs); !t.empty())
                home = t;
        return str::concat({"/channels/", home, "/messages/", messageId(ts)});
    }
    std::string channelName(const std::string &id) const {
        if (const auto it = channels.find(id); it != channels.end())
            return it->second.name;
        const ConvRef c = store.findConversation(id);
        return c == kNoConv ? std::string() : store.conversation(c).name;
    }

    // The Discord thread that hangs off the message at `root`; "" = none known.
    std::string threadAt(Ts root) const {
        const std::string &id = messageId(root);
        if (const auto it = threadOf.find(id); it != threadOf.end())
            return it->second;
        return threads.count(id) ? id : std::string(); // one made from a message has its id
    }
    void noteThread(json::Value t, const std::string &root = {}) {
        const std::string id = own(t["id"]);
        if (id.empty())
            return;
        ThreadRef &ref = threads[id];
        if (const std::string_view parent = t["parent_id"].str(); !parent.empty())
            ref.channel = std::string(parent);
        if (!root.empty() && root != id) {
            ref.root       = root;
            threadOf[root] = id;
        } else if (ref.root.empty()) {
            ref.root = id;
        }
    }

    // ── People ──────────────────────────────────────────────────────────────
    // `member`: their membership of the server (nickname), where it came.
    UserRef mergeUser(json::Value u, json::Value member = {}) {
        const std::string id = own(u["id"]);
        if (id.empty())
            return kNoUser;
        const UserRef      ref  = store.findUser(id);
        const bool         held = ref != kNoUser && !store.user(ref).placeholder;
        const model::User &old  = store.user(ref);
        const std::string  nick = own(member["nick"]);
        if (member.isObject())
            named.insert(id);
        else if (!dms() && named.insert(id).second)
            toName.push_back(id);
        model::User x = held ? old : model::User();
        x.id          = id;
        if (!held || u.has("username")) { // else their membership alone came
            x.name                      = own(u["username"]);
            x.bot                       = u["bot"].boolean();
            const std::string_view hash = u["avatar"].str();
            x.avatar = !hash.empty()
                           ? str::concat({kCdn, "/avatars/", id, "/", hash, ".png?size=128"})
                           : str::concat(
                                 {kCdn,
                                  "/embed/avatars/",
                                  str::number(int64_t((snowflake(id) >> 22) % 6)),
                                  ".png"}
                             );
        }
        if (member.isObject() || !held) {
            x.displayName = !nick.empty() ? nick : own(u["global_name"]);
            if (x.displayName.empty())
                x.displayName = x.name;
        }
        if (held && x.name == old.name && x.displayName == old.displayName &&
            x.avatar == old.avatar)
            return ref;
        usersTouched = true;
        return store.addUser(std::move(x));
    }
    void setActive(UserRef u, std::string_view status) {
        if (u == kNoUser)
            return;
        const bool on = status == "online" || status == "dnd", dnd = status == "dnd";
        if (store.user(u).active == on && store.user(u).dnd == dnd)
            return;
        const bool  blank = store.user(u).placeholder;
        model::User x     = store.user(u);
        x.active          = on;
        x.dnd             = dnd;
        if (blank) // not known yet: its status comes again with its name
            return;
        store.addUser(std::move(x));
        usersTouched = true;
    }
    void presences(json::Value list) {
        for (json::Value p : list)
            setActive(
                store.findUser(p["user"].exists() ? p["user"]["id"].str() : p["user_id"].str()),
                p["status"].str()
            );
    }
    // After a batch of messages or members: the views told once, and the
    // nicknames REST answers leave out asked for (with who is online).
    void settleUsers() {
        if (std::exchange(usersTouched, false))
            store.usersTouched();
        for (size_t at = 0; at < toName.size(); at += kMemberBatch)
            session->send(kRequestMembers, [this, at](json::Writer &w) {
                w.beginObject();
                w.key("guild_id").beginArray().value(creds.guildId).endArray();
                w.key("user_ids").beginArray();
                for (size_t i = at; i < std::min(toName.size(), at + kMemberBatch); ++i)
                    w.value(toName[i]);
                w.endArray();
                w.key("presences").value(true);
                w.endObject();
            });
        toName.clear();
    }

    // ── Emoji ───────────────────────────────────────────────────────────────
    static std::string emojiUrl(const std::string &id, bool gif) {
        return str::concat({kCdn, "/emojis/", id, gif ? ".gif" : ".png", "?size=64"});
    }
    // Its name here: Discord's, numbered when another emoji has it.
    std::string nameEmoji(const std::string &name, const std::string &id, bool gif) {
        if (const auto it = emojiName.find(id); it != emojiName.end())
            return it->second;
        std::string ours = name;
        for (int n = 2; emojiId.count(ours) || !store.emojiFor(ours).unicode.empty(); ++n)
            ours = str::concat({name, "_", str::number(n)});
        emojiName[id] = ours;
        emojiId[ours] = str::concat({gif ? "a:" : "", name, ":", id});
        return ours;
    }
    // One met in a message or a reaction (of any server).
    std::string addEmoji(const std::string &name, const std::string &id, bool gif) {
        std::string ours = nameEmoji(name, id, gif);
        store.setCustomEmoji(ours, emojiUrl(id, gif));
        return ours;
    }
    void loadEmoji(json::Value list) {
        std::unordered_map<std::string, std::string> all = store.customEmoji();
        for (json::Value e : list) {
            const std::string id  = own(e["id"]);
            const bool        gif = e["animated"].boolean();
            if (!id.empty())
                all[nameEmoji(own(e["name"]), id, gif)] = emojiUrl(id, gif);
        }
        store.replaceCustomEmoji(std::move(all));
    }
    std::string reactionName(json::Value e) {
        const std::string name = own(e["name"]), id = own(e["id"]);
        if (!id.empty())
            return addEmoji(
                name.empty() ? std::string("emoji") : name, id, e["animated"].boolean()
            );
        const std::string known = discord::emojiName(name);
        return known.empty() ? name : known;
    }
    std::string reactionKey(std::string_view name) {
        std::string own = names.customEmoji(name);
        if (str::startsWith(own, "a:"))
            own.erase(0, 2);
        if (own.empty())
            own = store.emojiFor(name).unicode;
        return net::percentEncode(own.empty() ? std::string(name) : own);
    }

    // ── The server ──────────────────────────────────────────────────────────
    static Channel readChannel(json::Value c) {
        Channel x;
        x.id       = own(c["id"]);
        x.parent   = own(c["parent_id"]);
        x.name     = own(c["name"]);
        x.topic    = own(c["topic"]);
        x.last     = own(c["last_message_id"]);
        x.type     = int(c["type"].integer());
        x.position = int(c["position"].integer());
        for (json::Value o : c["permission_overwrites"])
            x.overwrites.push_back({own(o["id"]), bits(o["allow"]), bits(o["deny"])});
        return x;
    }
    void readRole(json::Value r) { roles[own(r["id"])] = {own(r["name"]), bits(r["permissions"])}; }
    void readMyRoles(json::Value member) {
        myRoles.clear();
        for (json::Value r : member["roles"])
            myRoles.push_back(own(r));
    }

    // What I may do in a channel (Discord's documented order: the server's
    // role for everyone, my roles, then the channel's own for everyone, for
    // my roles together, and for me).
    uint64_t permissions(const Channel &c) const {
        if (creds.userId == ownerId)
            return ~0ull;
        const auto of = [this](const std::string &id) {
            const auto it = roles.find(id);
            return it == roles.end() ? uint64_t(0) : it->second.permissions;
        };
        uint64_t p = of(creds.guildId); // @everyone has the server's id
        for (const std::string &r : myRoles)
            p |= of(r);
        if (p & kAdministrator)
            return ~0ull;
        const Overwrite *mine  = nullptr;
        uint64_t         allow = 0, deny = 0;
        for (const Overwrite &o : c.overwrites) {
            if (o.id == creds.guildId) {
                p = (p & ~o.deny) | o.allow;
            } else if (o.id == creds.userId) {
                mine = &o;
            } else if (std::find(myRoles.begin(), myRoles.end(), o.id) != myRoles.end()) {
                allow |= o.allow;
                deny |= o.deny;
            }
        }
        p = (p & ~deny) | allow;
        return mine ? (p & ~mine->deny) | mine->allow : p;
    }

    void readPrefs(json::Value g) {
        guildPrefs = {g["muted"].boolean(), int(g["message_notifications"].integer(kInherit))};
        channelPrefs.clear();
        for (json::Value o : entries(g["channel_overrides"]))
            channelPrefs[own(o["channel_id"])] = {
                o["muted"].boolean(), int(o["message_notifications"].integer(kInherit))
            };
    }
    // The channel's own, else its category's, else the server's.
    void applyPrefs(model::Conversation &c, const std::string &category) const {
        Prefs      p{guildPrefs.muted, kInherit};
        const auto take = [&](const std::string &id) {
            const auto it = channelPrefs.find(id);
            if (it == channelPrefs.end())
                return;
            p.muted = p.muted || it->second.muted;
            if (p.level == kInherit)
                p.level = it->second.level;
        };
        take(c.id);
        if (!category.empty())
            take(category);
        if (p.level == kInherit)
            p.level = guildPrefs.level;
        // Left to the server, "all" is msga's own default.
        if (p.level == kInherit && defaultLevel == kMentions && !c.isDirect())
            p.level = kMentions;
        c.muted  = p.muted;
        c.notify = p.level == kAll        ? model::NotifyLevel::All
                   : p.level == kMentions ? model::NotifyLevel::Mentions
                   : p.level == kNothing  ? model::NotifyLevel::Nothing
                                          : model::NotifyLevel::Default;
    }

    // The server's channels as `channels`, the roles and the settings have
    // them now, into the Store: the ones I may see, by category and place.
    void rebuild() {
        std::vector<const Channel *> order;
        for (const auto &[id, c] : channels)
            order.push_back(&c);
        const auto rank = [this](const Channel &c) {
            const auto cat = channels.find(c.parent);
            return cat == channels.end() ? -1 : cat->second.position;
        };
        prim::sort(order.begin(), order.end(), [&](const Channel *a, const Channel *z) {
            if (const int x = rank(*a), y = rank(*z); x != y)
                return x < y;
            if (a->parent != z->parent)
                return a->parent < z->parent;
            return a->position != z->position ? a->position < z->position
                                              : snowflake(a->id) < snowflake(z->id);
        });
        std::vector<model::Conversation>   convs;
        std::vector<model::Store::Section> sections;
        std::unordered_set<std::string>    shown;
        for (const Channel *c : order) {
            if (c->type != kText && c->type != kAnnouncement)
                continue;
            const uint64_t can = permissions(*c);
            if (!(can & kViewChannel))
                continue;
            shown.insert(c->id);
            model::Conversation x;
            x.id    = c->id;
            x.name  = c->name;
            x.topic = c->topic;
            if (const ConvRef old = store.findConversation(c->id); old != kNoConv) {
                const model::Conversation &o = store.conversation(old);
                x.unread                     = o.unread;
                x.mentions                   = o.mentions;
                x.lastRead                   = o.lastRead;
                x.latest                     = o.latest;
                x.localName                  = o.localName;
            }
            // Seen by some only: a private channel.
            for (const Overwrite &o : c->overwrites)
                if (o.id == creds.guildId && (o.deny & kViewChannel))
                    x.kind = model::ConvKind::Private;
            if (!(can & kSendMessages))
                x.readOnly = tr("You can't send messages in this channel.");
            applyPrefs(x, c->parent);
            convs.push_back(std::move(x));
            if (const auto cat = channels.find(c->parent); cat != channels.end()) {
                if (sections.empty() || sections.back().id != cat->first)
                    sections.push_back({cat->first, cat->second.name, {}, {}});
                sections.back().convs.push_back(c->id);
            }
        }
        store.addConversations(std::move(convs));
        for (ConvRef c = 0; c < store.conversationCount(); ++c)
            if (const model::Conversation &x = store.conversation(c);
                x.member && !x.isDirect() && !shown.count(x.id))
                store.updateConversation(c, [](model::Conversation &y) { y.member = false; });
        store.setSections(std::move(sections), true);

        std::vector<model::Store::Usergroup> groups;
        for (const auto &[id, r] : roles)
            if (id != creds.guildId)
                groups.push_back({
                    id,
                    r.name,
                    r.name,
                    {},
                    std::find(myRoles.begin(), myRoles.end(), id) != myRoles.end(),
                });
        prim::sort(groups.begin(), groups.end(), [](const auto &a, const auto &z) {
            return a.id < z.id;
        });
        store.setUsergroups(std::move(groups));
    }

    // `people`: READY's users by id, where the channel names them so.
    model::Conversation
    toDirect(json::Value c, const std::unordered_map<std::string_view, json::Value> &people = {}) {
        model::Conversation x;
        x.id   = own(c["id"]);
        x.kind = c["type"].integer() == kGroupDm ? model::ConvKind::Group : model::ConvKind::Dm;
        for (json::Value u : c["recipients"])
            x.members.push_back(mergeUser(u));
        if (x.members.empty())
            for (json::Value id : c["recipient_ids"]) {
                const auto it = people.find(id.str());
                x.members.push_back(
                    it == people.end() ? store.internUser(id.str()) : mergeUser(it->second)
                );
            }
        if (x.kind == model::ConvKind::Dm) {
            x.dmUser = x.members.empty() ? kNoUser : x.members.front();
            x.name   = store.user(x.dmUser).name;
            x.members.clear();
        } else {
            x.name = own(c["name"]);
            for (UserRef u : x.members)
                if (c["name"].str().empty())
                    x.name += str::concat({x.name.empty() ? "" : ", ", store.user(u).label()});
            x.members.push_back(store.me);
            x.memberCount = uint32_t(x.members.size());
        }
        x.latest = x.lastRead = tsFor(own(c["last_message_id"]));
        applyPrefs(x, {});
        return x;
    }
    ConvRef addDirect(json::Value c) {
        model::Conversation x = toDirect(c);
        if (const ConvRef old = store.findConversation(x.id); old != kNoConv) {
            const model::Conversation &o = store.conversation(old);
            x.unread                     = o.unread;
            x.mentions                   = o.mentions;
            x.lastRead                   = o.lastRead;
            x.latest                     = std::max(x.latest, o.latest);
        }
        settleUsers();
        return x.id.empty() ? kNoConv : store.addConversation(std::move(x));
    }

    // ── READY ───────────────────────────────────────────────────────────────
    void onReady(json::Value d) {
        store.me          = mergeUser(d["user"]);
        store.workspaceId = dms() ? creds.userId : creds.guildId;
        subscribed        = false;
        json::Value prefs;
        for (json::Value g : entries(d["user_guild_settings"]))
            if (g["guild_id"].str() == creds.guildId) // the direct messages': null
                prefs = g;
        readPrefs(prefs);
        if (dms()) {
            readDirect(d);
        } else {
            json::Value guild, members;
            size_t      at = 0;
            for (json::Value g : d["guilds"]) {
                if (g["id"].str() == creds.guildId) {
                    guild   = g;
                    members = d["merged_members"][at];
                    break;
                }
                ++at;
            }
            if (!guild.exists())
                return connected(false, tr("This account isn't in that server any more."));
            if (guild["unavailable"].boolean())
                return; // an outage there: GUILD_CREATE brings it
            readGuild(guild, d["user"], members);
        }
        readMarks(entries(d["read_state"]));
        presences(d["presences"]);
        finishReady();
    }

    void readDirect(json::Value d) {
        store.workspaceName = tr("Discord messages");
        store.workspaceUrl  = str::concat({kServer, "/channels/@me/"});
        store.directScope   = discord::directScope(creds);
        std::unordered_map<std::string_view, json::Value> people;
        for (json::Value u : d["users"])
            people[u["id"].str()] = u;
        std::vector<model::Conversation> convs;
        std::unordered_set<std::string>  open;
        for (json::Value c : d["private_channels"]) {
            const int64_t type = c["type"].integer();
            if (type != kDm && type != kGroupDm)
                continue;
            convs.push_back(toDirect(c, people));
            open.insert(convs.back().id);
        }
        store.addConversations(std::move(convs));
        for (ConvRef c = 0; c < store.conversationCount(); ++c) // closed meanwhile
            if (!open.count(convId(c)) && store.conversation(c).member)
                store.updateConversation(c, [](model::Conversation &x) { x.member = false; });
    }

    // `user`: me, `members`: where READY has my membership apart.
    void readGuild(json::Value g, json::Value user, json::Value members) {
        store.workspaceName = own(guildField(g, "name"));
        store.workspaceUrl  = str::concat({kServer, "/channels/", creds.guildId, "/"});
        store.setDirectElsewhere(true); // one opened from here is the other workspace's to announce
        const std::string_view icon = guildField(g, "icon").str();
        store.workspaceIcon =
            icon.empty()
                ? std::string()
                : str::concat({kCdn, "/icons/", creds.guildId, "/", icon, ".png?size=128"});
        ownerId      = own(guildField(g, "owner_id"));
        defaultLevel = int(guildField(g, "default_message_notifications").integer(kAll));
        roles.clear();
        for (json::Value r : g["roles"])
            readRole(r);
        // READY has mine alone, beside the servers or in each.
        for (json::Value list : {members, g["members"]})
            for (json::Value m : list) {
                const std::string_view id =
                    m["user_id"].str().empty() ? m["user"]["id"].str() : m["user_id"].str();
                if (id == creds.userId) {
                    readMyRoles(m);
                    mergeUser(user.isObject() ? user : m["user"], m);
                } else if (m["user"].isObject()) {
                    mergeUser(m["user"], m);
                }
            }
        channels.clear();
        for (json::Value c : g["channels"]) {
            Channel x = readChannel(c);
            channels.insert_or_assign(x.id, std::move(x));
        }
        for (json::Value t : g["threads"])
            noteThread(t);
        loadEmoji(g["emojis"]);
        rebuild();
        presences(g["presences"]);
    }

    // What is unread: Discord says where I read to and how often I was
    // mentioned since, not how many messages came.
    void readMarks(json::Value list) {
        std::unordered_map<std::string_view, json::Value> marks;
        for (json::Value r : list)
            if (r["read_state_type"].integer() == 0) // others are of events and the like
                marks[r["id"].str()] = r;
        for (ConvRef c = 0; c < store.conversationCount(); ++c) {
            const std::string id = convId(c);
            const auto        ch = channels.find(id);
            const Ts          latest =
                ch == channels.end() ? store.conversation(c).latest : tsFor(ch->second.last);
            const auto it = marks.find(id);
            // Never opened: nothing to say it is unread since.
            const Ts read = it == marks.end() ? latest : tsFor(own(it->second["last_message_id"]));
            const uint32_t mentions =
                it == marks.end()
                    ? 0
                    : uint32_t(std::max<int64_t>(0, it->second["mention_count"].integer()));
            store.updateConversation(c, [&](model::Conversation &x) {
                x.latest   = std::max(latest, x.latest);
                x.lastRead = read;
                x.mentions = mentions;
                x.unread   = x.latest > read ? std::max(1u, mentions) : 0;
            });
        }
    }

    void finishReady() {
        settleUsers();
        connected(true, {});
        for (ConvRef c = 0; c < store.conversationCount(); ++c)
            if (const Ts held = newest(c))
                stale.try_emplace(c, held);
        if (active != kNoConv) { // what came while the connection was gone
            loadHistory(active, 0, nullptr);
            subscribe();
        }
        if (!trimTimer)
            trimTimer = app.addTimer(kTrimMs, true, [this] { trimHistory(); });
    }

    // Typing and the threads of a server come only to who asks.
    void subscribe() {
        if (dms() || std::exchange(subscribed, true))
            return;
        session->send(kSubscribe, [this](json::Writer &w) {
            w.beginObject();
            w.key("guild_id").value(creds.guildId);
            w.key("typing").value(true);
            w.key("threads").value(true);
            w.key("activities").value(true);
            w.endObject();
        });
    }

    void trimHistory() {
        std::vector<std::pair<ConvRef, Ts>> dropped;
        store.trimIdleHistory(base::nowMicros() - kTrimQuietUs, &dropped);
        for (const auto &d : dropped)
            if (const auto it = idOf.find(d.second); it != idOf.end()) {
                tsOf.erase(it->second);
                idOf.erase(it);
            }
    }

    // ── Messages ────────────────────────────────────────────────────────────
    std::string systemText(int64_t type, json::Value m, const std::string &content) {
        std::string who;
        for (json::Value u : m["mentions"])
            if (who.empty())
                who = str::concat({"<@", u["id"].str(), ">"});
        switch (type) {
        case kRecipientAdd:
            return i18n::arg(tr("added %1 to the group"), who);
        case kRecipientGone:
            return i18n::arg(tr("removed %1 from the group"), who);
        case kCall:
            return tr("started a call");
        case kNameChange:
            return i18n::arg(tr("renamed the group to %1"), content);
        case kIconChange:
            return tr("changed the group's picture");
        case kPinned:
            return tr("pinned a message");
        case kJoin:
            return tr("joined the server");
        case kThreadCreated:
            return i18n::arg(tr("started a thread: %1"), content);
        default:
            return type >= kBoost && type <= kBoost + 3 ? tr("boosted the server") : content;
        }
    }

    model::File toFile(json::Value a) {
        model::File f;
        f.id    = own(a["id"]);
        f.name  = own(a["filename"]);
        f.title = own(a["title"]);
        f.mime  = own(a["content_type"]);
        f.mime  = f.mime.substr(0, f.mime.find(';'));
        if (f.mime.empty())
            f.mime = std::string(mime::fromNameOr(f.name));
        f.size                  = a["size"].integer();
        f.width                 = int32_t(a["width"].integer());
        f.height                = int32_t(a["height"].integer());
        f.durationMs            = int64_t(a["duration_secs"].number() * 1000);
        f.prettyType            = str::asciiUpper(mime::extension(f.mime));
        f.path                  = own(a["url"]);
        const std::string proxy = own(a["proxy_url"]);
        if (f.isImage() && !f.isAnimatable() && !proxy.empty()) {
            f.original = f.path;
            f.path     = scaled(proxy, f.width, f.height);
        } else if (str::startsWith(f.mime, "video/") && f.width > 0) {
            f.thumb = scaled(proxy, f.width, f.height, "&format=jpeg"); // its first frame
        }
        return f;
    }

    void addEmbeds(model::Message &m, json::Value list) {
        for (json::Value e : list) {
            const std::string_view type = e["type"].str();
            model::Attachment      at;
            at.linkPreview = type != "rich";
            at.title       = own(e["title"]);
            at.link        = own(e["url"]);
            at.text        = toMrkdwn(e["description"].str(), names, false);
            at.service     = own(e["provider"]["name"]);
            at.author      = own(e["author"]["name"]);
            at.authorIcon  = own(e["author"]["icon_url"]);
            at.footer      = own(e["footer"]["text"]);
            if (e["color"].isInt())
                at.color = hexColor(e["color"].integer());
            for (json::Value f : e["fields"])
                at.fields.push_back({own(f["name"]), toMrkdwn(f["value"].str(), names, false)});
            const json::Value img = e["image"].isObject() ? e["image"] : e["thumbnail"];
            at.imageWidth         = int32_t(img["width"].integer());
            at.imageHeight        = int32_t(img["height"].integer());
            at.image              = own(img["proxy_url"]);
            if (at.image.empty())
                at.image = own(img["url"]);
            at.image = scaled(std::move(at.image), at.imageWidth, at.imageHeight);
            if (!at.title.empty() || !at.text.empty() || !at.image.empty() || !at.author.empty() ||
                !at.fields.empty())
                m.extras().attachments.push_back(std::move(at));
        }
    }

    // A message as the Store keeps it; its thread, when it is a reply in
    // one, is the caller's to set.
    model::Message toMessage(json::Value p) {
        model::Message m;
        m.ts                   = tsFor(own(p["id"]));
        const int64_t     type = p["type"].integer();
        const json::Value who  = p["author"];
        for (json::Value u : p["mentions"]) {
            mergeUser(u, u["member"]);
            if (u["id"].str() == creds.userId)
                m.extras().pinged = true;
        }
        if (!p["webhook_id"].str().empty() && !p["interaction"].isObject()) {
            m.extras().subtype = "bot_message";
            m.extras().botName = own(who["username"]);
            if (const std::string_view hash = who["avatar"].str(); !hash.empty())
                m.extras().botAvatar =
                    str::concat({kCdn, "/avatars/", who["id"].str(), "/", hash, ".png?size=128"});
        } else {
            m.user = mergeUser(who, p["member"]);
        }
        m.edited = !p["edited_timestamp"].str().empty();
        m.pinned = p["pinned"].boolean();
        if (p["mention_everyone"].boolean())
            m.extras().pinged = true;
        if (m.extra && m.user == store.me)
            m.extra->pinged = false;

        const std::string_view content = p["content"].str();
        m.text                         = toMrkdwn(content, names, p["mention_everyone"].boolean());
        if (type != kDefault && type != kReply && type < kReply)
            m.text = systemText(type, p, m.text);
        if (type == kJoin)
            m.extras().subtype = "channel_join";
        if (const auto blocks = claude::markdownBlocks(content); !blocks.empty())
            m.extras().blocks = blocks;
        if (const json::Value poll = p["poll"]; poll.isObject()) {
            m.text += str::concat(
                {m.text.empty() ? "" : "\n",
                 "*",
                 mrkdwn::escapeEntities(poll["question"]["text"].str()),
                 "*"}
            );
            for (json::Value a : poll["answers"])
                m.text += str::concat(
                    {"\n\xE2\x80\xA2 ", mrkdwn::escapeEntities(a["poll_media"]["text"].str())}
                );
        }
        for (json::Value a : p["attachments"])
            m.extras().files.push_back(toFile(a));
        for (json::Value s : p["sticker_items"]) {
            const int64_t format = s["format_type"].integer(); // 3: an animation msga can't draw
            if (format == 3) {
                m.text += str::concat(
                    {m.text.empty() ? "" : "\n", "[", mrkdwn::escapeEntities(s["name"].str()), "]"}
                );
                continue;
            }
            model::File f;
            f.id   = own(s["id"]);
            f.name = own(s["name"]);
            f.mime = format == 4 ? "image/gif" : "image/png";
            f.path = str::concat(
                {"https://media.discordapp.net/stickers/", f.id, format == 4 ? ".gif" : ".png"}
            );
            f.width = f.height = 160;
            m.extras().files.push_back(std::move(f));
        }
        addEmbeds(m, p["embeds"]);
        for (json::Value s : p["message_snapshots"]) { // forwarded here
            const json::Value q = s["message"];
            model::Attachment at;
            at.text = toMrkdwn(q["content"].str(), names, false);
            for (json::Value a : q["attachments"])
                at.files.push_back(toFile(a));
            at.footer = tr("Forwarded");
            if (!at.text.empty() || !at.files.empty())
                m.extras().attachments.push_back(std::move(at));
            addEmbeds(m, q["embeds"]);
        }
        // A kind msga can't draw (an app's own layout, a new sort of message).
        if (m.text.empty() && m.files().empty() && m.attachments().empty())
            m.text = tr("_This message can only be seen in Discord._");
        for (json::Value r : p["reactions"]) {
            model::Reaction x{reactionName(r["emoji"]), uint32_t(r["count"].integer()), {}};
            if (r["me"].boolean())
                x.users.push_back(store.me);
            m.reactions.push_back(std::move(x));
        }
        const json::Value ref = p["message_reference"];
        if (type == kReply && !ref["message_id"].str().empty()) {
            m.extras().subtype       = "thread_broadcast";
            m.extras().broadcastRoot = tsFor(own(ref["message_id"]));
        } else if (type == kThreadCreated) {
            // A thread of its own: this message stands for its root.
            if (const std::string id = own(ref["channel_id"]); !id.empty()) {
                ThreadRef &t           = threads[id];
                t                      = {own(p["channel_id"]), own(p["id"])};
                threadOf[own(p["id"])] = id;
                m.replyCount           = 1; // Discord doesn't say here: enough to open it
            }
        }
        if (const json::Value t = p["thread"]; t.isObject()) {
            noteThread(t, own(p["id"]));
            m.replyCount  = uint32_t(std::max<int64_t>(0, t["message_count"].integer()));
            m.latestReply = snowflakeMs(t["last_message_id"].str()) * 1000;
        }
        return m;
    }

    std::vector<model::Message> toPage(json::Value list) {
        std::vector<model::Message> out;
        for (json::Value p : list)
            if (p["type"].integer() != kThreadStarter) // the root again, in its thread
                out.push_back(toMessage(p));
        return out;
    }

    Ts newest(ConvRef conv) const { // of the messages held
        const auto &all = store.conversation(conv).messages;
        for (auto it = all.rbegin(); it != all.rend(); ++it)
            if (!it->pending)
                return it->ts;
        return 0;
    }
    void loadHistory(ConvRef conv, Ts before, Done done) {
        if (conv >= store.conversationCount())
            return later(std::move(done), false, "channel_not_found");
        Ts held = 0;
        if (const auto it = stale.find(conv); !before && it != stale.end())
            held = std::exchange(it->second, 0), stale.erase(it);
        else if (!before)
            held = newest(conv);
        loadPage(conv, before ? idAt(before) : std::string(), held, kMaxGapPages, std::move(done));
    }
    // `held`: the newest message the Store has already; pages follow until
    // one reaches it.
    void loadPage(ConvRef conv, std::string before, Ts held, int left, Done done) {
        std::string path =
            channelPath(conv, str::concat({"/messages?limit=", str::number(kPageSize)}));
        if (!before.empty())
            path += str::concat({"&before=", before});
        calls.run(
            "GET",
            std::move(path),
            {},
            [this, conv, held, left, done = std::move(done)](
                json::Document &doc, const std::string &err
            ) {
                if (!err.empty())
                    return pageFailed(conv, held, doc.root().has("message"), err, done);
                std::vector<model::Message> page   = toPage(doc.root());
                const bool                  full   = doc.root().size() >= size_t(kPageSize);
                Ts                          oldest = 0;
                for (const model::Message &m : page)
                    oldest = oldest ? std::min(oldest, m.ts) : m.ts;
                const bool gap = held && full && oldest > held;
                store.addPage(conv, std::move(page));
                settleUsers();
                if (gap && left > 0)
                    return loadPage(conv, idAt(oldest), held, left - 1, done);
                if (gap) { // too much between: what was held goes, to be paged in again
                    std::vector<Ts> old;
                    for (const model::Message &m : store.conversation(conv).messages)
                        if (m.ts < oldest)
                            old.push_back(m.ts);
                    for (Ts ts : old)
                        store.removeMessage(conv, ts, false);
                }
                if (gap || !held)
                    store.updateConversation(conv, [full](model::Conversation &c) {
                        c.hasMoreBefore = full;
                    });
                if (done)
                    done(true, {});
            }
        );
    }

    // The list asks again as soon as it hears of a failure. Discord's refusal
    // won't change, so there is no more to ask for; anything else (offline, an
    // outage) is told only after a while.
    void pageFailed(ConvRef conv, Ts held, bool refused, const std::string &err, const Done &done) {
        if (held)
            stale.try_emplace(conv, held);
        if (refused)
            store.updateConversation(conv, [](model::Conversation &c) { c.hasMoreBefore = false; });
        if (!done)
            return;
        if (refused)
            return done(false, err);
        const auto t = std::make_shared<plat::TimerId>(0);
        *t           = app.addTimer(kRetryMs, false, [this, t, done, err] {
            retries.erase(*t);
            done(false, err);
        });
        retries.insert(*t);
    }

    // One message (Discord lets only bots ask for it by its id).
    void
    fetchOne(const std::string &channel, const std::string &id, prim::Fn<void(json::Value)> then) {
        calls.run(
            "GET",
            str::concat({"/channels/", channel, "/messages?limit=1&around=", id}),
            {},
            [id, then = std::move(then)](json::Document &doc, const std::string &) {
                const json::Value m = doc.root()[0];
                then(m["id"].str() == id ? m : json::Value());
            }
        );
    }

    void loadThread(ConvRef conv, Ts root, Done done) {
        const std::string &rootId = messageId(root);
        if (rootId.empty())
            return later(std::move(done), false, "thread_not_found");
        // Discord's replies to it, as far as the channel is loaded.
        std::vector<model::Message> replies;
        for (const model::Message &m : store.conversation(conv).messages)
            if (m.extra && m.extra->broadcastRoot == root)
                replies.push_back(asReply(m, root));
        store.addPage(conv, std::move(replies));
        const std::string thread = threadAt(root);
        const auto        pages  = [this, conv, root, thread, done] {
            if (thread.empty())
                return later(done, true, {});
            loadReplies(conv, root, thread, {}, kMaxThreadPages, done);
        };
        if (store.findMessage(conv, root))
            return pages();
        fetchOne(convId(conv), rootId, [this, conv, pages](json::Value p) {
            if (p.exists())
                store.setThreadRoot(conv, toMessage(p));
            pages();
        });
    }
    void loadReplies(
        ConvRef            conv,
        Ts                 root,
        const std::string &thread,
        const std::string &before,
        int                left,
        Done               done
    ) {
        std::string path =
            str::concat({"/channels/", thread, "/messages?limit=", str::number(kThreadPage)});
        if (!before.empty())
            path += str::concat({"&before=", before});
        calls.run(
            "GET",
            std::move(path),
            {},
            [this, conv, root, thread, left, first = before.empty(), done](
                json::Document &doc, const std::string &err
            ) {
                if (!err.empty())
                    return done ? done(false, err) : void();
                const json::Value           list = doc.root();
                std::vector<model::Message> page = toPage(list);
                for (model::Message &m : page)
                    intoThread(m, root);
                store.addPage(conv, std::move(page));
                settleUsers();
                if (first)
                    ack(thread, own(list[0]["id"]));
                if (list.size() >= size_t(kThreadPage) && left > 1)
                    return loadReplies(
                        conv, root, thread, own(list[list.size() - 1]["id"]), left - 1, done
                    );
                if (done)
                    done(true, {});
            }
        );
    }
    // A message of a Discord thread, as a reply of `root`'s. One that quotes
    // another there is in one list only: no copy of it in the channel.
    static void intoThread(model::Message &m, Ts root) {
        m.threadTs = root;
        if (m.extra && std::exchange(m.extra->broadcastRoot, 0))
            m.extra->subtype.clear();
    }
    // The thread's copy of a Discord reply the channel has.
    static model::Message asReply(const model::Message &m, Ts root) {
        model::Message r         = m.clone();
        r.threadTs               = root;
        r.extras().broadcastRoot = 0;
        return r;
    }

    // ── Events ──────────────────────────────────────────────────────────────
    void onEvent(std::string_view type, json::Value d) {
        if (!store.workspaceId.empty() || type == "GUILD_CREATE")
            dispatch(type, d);
        settleUsers();
    }

    void dispatch(std::string_view type, json::Value d) {
        if (type == "MESSAGE_CREATE")
            return onMessage(d);
        if (type == "MESSAGE_UPDATE")
            return onUpdated(d);
        if (type == "MESSAGE_DELETE")
            return onDeleted(d["channel_id"].str(), d["id"]);
        if (type == "MESSAGE_DELETE_BULK") {
            for (json::Value id : d["ids"])
                onDeleted(d["channel_id"].str(), id);
            return;
        }
        if (type == "MESSAGE_REACTION_ADD" || type == "MESSAGE_REACTION_REMOVE")
            return onReaction(d, type == "MESSAGE_REACTION_ADD");
        if (type == "MESSAGE_REACTION_REMOVE_ALL" || type == "MESSAGE_REACTION_REMOVE_EMOJI") {
            const std::string one =
                d["emoji"].isObject() ? reactionName(d["emoji"]) : std::string();
            return updateMessage(d["channel_id"].str(), d["message_id"], [&](model::Message &m) {
                std::erase_if(m.reactions, [&](const auto &r) {
                    return one.empty() || r.name == one;
                });
            });
        }
        if (type == "MESSAGE_ACK")
            return onAck(d);
        if (type == "TYPING_START")
            return onTyping(d);
        if (type == "PRESENCE_UPDATE") {
            if (d["guild_id"].str().empty() == dms())
                setActive(store.findUser(d["user"]["id"].str()), d["status"].str());
            return;
        }
        if (type == "READY_SUPPLEMENTAL") {
            presences(d["merged_presences"]["friends"]);
            return;
        }
        if (type == "USER_GUILD_SETTINGS_UPDATE") {
            if (d["guild_id"].str() != creds.guildId)
                return;
            readPrefs(d);
            for (ConvRef c = 0; c < store.conversationCount(); ++c) {
                const auto it = channels.find(convId(c));
                store.updateConversation(c, [&](model::Conversation &x) {
                    applyPrefs(x, it == channels.end() ? std::string() : it->second.parent);
                });
            }
            return;
        }
        if (str::startsWith(type, "GUILD_"))
            return onGuild(type, d);
        if (str::startsWith(type, "CHANNEL_") || str::startsWith(type, "THREAD_"))
            return onChannel(type, d);
    }

    void onGuild(std::string_view type, json::Value d) {
        const bool whole =
            type == "GUILD_CREATE" || type == "GUILD_UPDATE" || type == "GUILD_DELETE";
        if (dms() || d[whole ? "id" : "guild_id"].str() != creds.guildId)
            return;
        if (type == "GUILD_CREATE") { // back from an outage, or joined again
            if (d["unavailable"].boolean())
                return;
            readGuild(d, {}, {});
            return finishReady();
        }
        if (type == "GUILD_DELETE") {
            if (d["unavailable"].boolean()) // an outage: what is here stays
                return;
            channels.clear();
            return rebuild();
        }
        if (type == "GUILD_MEMBERS_CHUNK") {
            for (json::Value m : d["members"])
                mergeUser(m["user"], m);
            return presences(d["presences"]);
        }
        if (type == "GUILD_EMOJIS_UPDATE")
            return loadEmoji(d["emojis"]);
        if (type == "GUILD_MEMBER_UPDATE") {
            mergeUser(d["user"], d);
            if (d["user"]["id"].str() != creds.userId)
                return;
            readMyRoles(d);
        } else if (type == "GUILD_ROLE_CREATE" || type == "GUILD_ROLE_UPDATE") {
            readRole(d["role"]);
        } else if (type == "GUILD_ROLE_DELETE") {
            roles.erase(own(d["role_id"]));
        } else if (type == "GUILD_UPDATE") {
            store.workspaceName = own(guildField(d, "name"));
            ownerId             = own(guildField(d, "owner_id"));
            defaultLevel =
                int(guildField(d, "default_message_notifications").integer(defaultLevel));
        } else {
            return;
        }
        rebuild();
    }

    void onChannel(std::string_view type, json::Value d) {
        if (type == "THREAD_LIST_SYNC") {
            if (d["guild_id"].str() == creds.guildId)
                for (json::Value t : d["threads"])
                    noteThread(t);
            return;
        }
        if (d["guild_id"].str() != creds.guildId)
            return;
        if (type == "THREAD_CREATE" || type == "THREAD_UPDATE")
            return noteThread(d);
        const std::string id = own(d["id"]);
        if (type == "CHANNEL_CREATE" || type == "CHANNEL_UPDATE") {
            if (dms()) {
                addDirect(d);
                return;
            }
            Channel    x  = readChannel(d);
            const auto it = channels.find(id);
            if (x.last.empty() && it != channels.end())
                x.last = it->second.last;
            channels.insert_or_assign(id, std::move(x));
            return rebuild();
        }
        if (type != "CHANNEL_DELETE")
            return;
        if (!dms()) {
            channels.erase(id);
            return rebuild();
        }
        if (const ConvRef c = store.findConversation(id); c != kNoConv)
            store.updateConversation(c, [](model::Conversation &x) { x.member = false; });
    }

    // Where a message's channel shows here: the channel (root 0), or the
    // thread off a message. conv kNoConv: not in this workspace.
    struct Place {
        ConvRef     conv = kNoConv;
        Ts          root = 0;
        std::string channel, rootId;
    };
    Place placeOf(std::string_view channelId) {
        Place p;
        p.conv = store.findConversation(channelId);
        if (p.conv != kNoConv)
            return p;
        const auto it = threads.find(std::string(channelId));
        if (it == threads.end())
            return p;
        p.conv = store.findConversation(it->second.channel);
        if (p.conv == kNoConv)
            return p;
        p.channel = it->second.channel;
        p.rootId  = it->second.root;
        p.root    = tsFor(p.rootId);
        return p;
    }

    void onMessage(json::Value d) {
        const Place at = placeOf(d["channel_id"].str());
        if (at.conv == kNoConv || d["type"].integer() == kThreadStarter)
            return;
        if (const std::string_view nonce = d["nonce"].str(); !nonce.empty())
            for (const auto &s : sends)
                if (s->nonce == nonce)
                    return confirm(std::shared_ptr<Send>(s), d); // my own, back
        if (at.root && !store.findMessage(at.conv, at.root) && !store.replies(at.conv, at.root)) {
            // Its root is older than what is loaded.
            auto doc = std::make_shared<json::Document>();
            doc->parse(json::write(d), nullptr);
            return fetchOne(at.channel, at.rootId, [this, at, doc](json::Value p) {
                if (!p.exists()) // a thread not started from a message
                    return;
                store.setThreadRoot(at.conv, toMessage(p));
                deliver(at, doc->root());
                settleUsers();
            });
        }
        deliver(at, d);
    }

    void deliver(const Place &at, json::Value d) {
        model::Message m = toMessage(d);
        if (at.root)
            intoThread(m, at.root);
        const model::Conversation &conv = store.conversation(at.conv);
        if (!conv.member && conv.isDirect()) // a closed one comes back
            store.updateConversation(at.conv, [](model::Conversation &x) { x.member = true; });
        // A Discord reply shows in the thread it quotes too, while that is loaded.
        const Ts quoted = m.extra ? m.extra->broadcastRoot : 0;
        if (quoted && store.replies(at.conv, quoted)) {
            std::vector<model::Message> copy;
            copy.push_back(asReply(m, quoted));
            store.addPage(at.conv, std::move(copy));
        }
        store.addMessage(at.conv, std::move(m));
        if (at.root && at.conv == active && at.root == activeThread)
            ack(own(d["channel_id"]), own(d["id"]));
    }

    template <class F>
    void updateMessage(std::string_view channelId, json::Value id, F change) {
        const Place at = placeOf(channelId);
        const Ts    ts = knownTs(id);
        if (at.conv != kNoConv && ts)
            store.updateMessage(at.conv, ts, [&](model::Message &m) { change(m); });
    }

    void onUpdated(json::Value d) {
        const std::string_view channel = d["channel_id"].str();
        if (placeOf(channel).conv == kNoConv || !knownTs(d["id"]))
            return;
        if (!d["author"].isObject()) // a link's preview alone, come later
            return updateMessage(channel, d["id"], [&](model::Message &x) {
                if (x.extra)
                    x.extra->attachments.clear();
                addEmbeds(x, d["embeds"]);
            });
        model::Message m = toMessage(d);
        updateMessage(channel, d["id"], [&](model::Message &x) {
            m.threadTs = x.threadTs;
            m.saved    = x.saved;
            if (x.threadTs && m.extra) // the same list(s) as before
                m.extra->broadcastRoot = x.extra ? x.extra->broadcastRoot : 0;
            if (!d.has("thread")) {
                m.replyCount  = x.replyCount;
                m.latestReply = x.latestReply;
            }
            m.replyUsers = std::move(x.replyUsers);
            if (!d.has("reactions"))
                m.reactions = std::move(x.reactions);
            x = std::move(m);
        });
    }

    void onDeleted(std::string_view channelId, json::Value id) {
        const Place at = placeOf(channelId);
        const Ts    ts = knownTs(id);
        if (at.conv != kNoConv && ts)
            store.removeMessage(at.conv, ts);
    }

    // Discord counts a message's reactions without naming who made them, so
    // the count is kept here, not from the list.
    void onReaction(json::Value d, bool on) {
        const std::string name = reactionName(d["emoji"]);
        const UserRef     u = d["member"].isObject() ? mergeUser(d["member"]["user"], d["member"])
                                                     : store.internUser(d["user_id"].str());
        updateMessage(d["channel_id"].str(), d["message_id"], [&](model::Message &m) {
            react(m, name, u, on);
        });
    }
    void react(model::Message &m, std::string_view name, UserRef u, bool on) const {
        auto it = std::find_if(m.reactions.begin(), m.reactions.end(), [&](const auto &r) {
            return r.name == name;
        });
        if (it == m.reactions.end()) {
            if (on)
                m.reactions.push_back({std::string(name), 1, {u}});
            return;
        }
        const auto who = std::find(it->users.begin(), it->users.end(), u);
        const bool had = who != it->users.end();
        if (had == on || (!on && u == store.me && !had)) // mine shows before Discord says so
            if (on || u == store.me)
                return;
        if (on) {
            it->users.push_back(u);
            ++it->count;
            return;
        }
        if (had)
            it->users.erase(who);
        if (it->count <= 1)
            m.reactions.erase(it);
        else
            --it->count;
    }

    void onTyping(json::Value d) {
        const Place at = placeOf(d["channel_id"].str());
        if (at.conv == kNoConv || d["user_id"].str() == creds.userId)
            return;
        const UserRef u      = d["member"].isObject() ? mergeUser(d["member"]["user"], d["member"])
                                                      : store.internUser(d["user_id"].str());
        const ConvRef c      = at.conv;
        const Ts      thread = at.root;
        const auto    forget = [this, c, u] {
            std::erase_if(typing, [&](const TypingMark &m) { return m.conv == c && m.user == u; });
        };
        for (const TypingMark &m : typing)
            if (m.conv == c && m.user == u)
                app.cancelTimer(m.timer);
        forget();
        store.setTyping(c, u, thread, true);
        typing.push_back(
            {c, u, thread, app.addTimer(kTypingMs, false, [this, forget, c, u, thread] {
                 forget();
                 store.setTyping(c, u, thread, false);
             })}
        );
    }

    // ── Read marks ──────────────────────────────────────────────────────────
    void ack(const std::string &channel, const std::string &message) {
        if (!channel.empty() && !message.empty())
            calls.run(
                "POST",
                str::concat({"/channels/", channel, "/messages/", message, "/ack"}),
                R"({"token":null})",
                nullptr
            );
    }
    void markRead(ConvRef c, Ts ts) {
        if (c >= store.conversationCount())
            return;
        const model::Conversation &x = store.conversation(c);
        if (x.unread || x.lastRead < ts)
            toRead[c] = std::max(toRead[c], ts);
        store.markRead(c, ts);
        if (readTimer || toRead.empty())
            return;
        readTimer = app.addTimer(kReadDelayMs, false, [this] {
            readTimer = 0;
            for (const auto &[conv, at] : std::exchange(toRead, {}))
                ack(convId(conv), idAt(at));
        });
    }
    void markUnread(ConvRef c, Ts ts) {
        const uint64_t id = snowflake(messageId(ts));
        if (!id)
            return;
        toRead.erase(c);
        store.markUnread(c, ts);
        calls.run(
            "POST",
            str::concat(
                {"/channels/", convId(c), "/messages/", str::number(int64_t(id - 1)), "/ack"}
            ),
            object([&](json::Writer &w) {
                w.key("manual").value(true);
                w.key("mention_count").value(int64_t(store.conversation(c).mentions));
            }),
            nullptr
        );
    }
    // Read, or marked unread, in another of my clients.
    void onAck(json::Value d) {
        const ConvRef c = store.findConversation(d["channel_id"].str());
        if (c == kNoConv)
            return;
        const std::string id = own(d["message_id"]);
        const Ts          ts = tsOf.count(id) ? tsOf[id] : snowflakeMs(id) * 1000;
        if (ts >= store.conversation(c).lastRead)
            return store.markRead(c, ts);
        if (!d["manual"].boolean())
            return;
        store.markUnread(c, ts + 1);
        store.updateConversation(c, [&](model::Conversation &x) {
            x.mentions = uint32_t(std::max<int64_t>(0, d["mention_count"].integer()));
            if (x.latest > ts)
                x.unread = std::max({x.unread, x.mentions, 1u});
        });
    }

    // ── Sending ─────────────────────────────────────────────────────────────
    void send(
        ConvRef                  c,
        std::string              text,
        Ts                       thread,
        bool                     broadcast,
        std::vector<std::string> files,
        Done                     done
    ) {
        if (c >= store.conversationCount())
            return later(std::move(done), false, "channel_not_found");
        auto s    = std::make_shared<Send>();
        s->conv   = c;
        s->thread = thread;
        s->reply  = thread && (broadcast || store.conversation(c).isDirect());
        s->done   = std::move(done);
        s->local  = std::max(base::nowMicros(), store.conversation(c).latest + 1);
        while (idOf.count(s->local) || pendingAt(s->local) || store.findMessage(c, s->local))
            ++s->local;
        // An id of now, as Discord's own apps make them: unique per send.
        lastNonce =
            std::max(lastNonce + 1, int64_t(snowflake(snowflakeAt(base::nowMicros() / 1000))));
        s->nonce = str::number(lastNonce);
        model::Message m;
        m.ts       = s->local;
        m.threadTs = thread;
        m.user     = store.me;
        m.text     = text;
        m.pending  = true;
        for (const std::string &f : files)
            m.extras().files.push_back(model::fileFromPath(f));
        s->reply ? store.addBroadcast(c, std::move(m)) : store.addMessage(c, std::move(m));
        sends.push_back(s);
        std::string markdown = toMarkdown(text, names);
        if (thread && !s->reply)
            return intoThreadOf(s, std::move(markdown), std::move(files));
        post(s, convId(c), std::move(markdown), std::move(files));
    }

    // The thread off the message, made when it has none.
    void intoThreadOf(std::shared_ptr<Send> s, std::string text, std::vector<std::string> files) {
        const std::string root = messageId(s->thread), thread = threadAt(s->thread);
        if (!thread.empty())
            return post(s, thread, std::move(text), std::move(files));
        std::string name = str::simplified(rootTitle(s));
        if (name.size() > kThreadNameBytes) {
            size_t n = kThreadNameBytes;
            while (n && (uint8_t(name[n]) & 0xC0) == 0x80)
                --n;
            name.resize(n);
        }
        calls.run(
            "POST",
            str::concat({"/channels/", convId(s->conv), "/messages/", root, "/threads"}),
            object([&](json::Writer &w) {
                w.key("name").value(name.empty() ? std::string(tr("Thread")) : name);
                w.key("auto_archive_duration").value(1440);
            }),
            [this, s, root, text = std::move(text), files = std::move(files)](
                json::Document &doc, const std::string &err
            ) {
                const bool there = doc.root()["code"].integer() == kThreadExists;
                if (!err.empty() && !there)
                    return fail(s, err);
                if (there)
                    threads[root] = {convId(s->conv), root};
                else
                    noteThread(doc.root(), root);
                post(s, threadAt(s->thread), text, files);
            }
        );
    }
    std::string rootTitle(const std::shared_ptr<Send> &s) const {
        const model::Message *m = store.findMessage(s->conv, s->thread);
        return m ? mrkdwn::parse(m->text).text : std::string();
    }

    void post(
        std::shared_ptr<Send>    s,
        const std::string       &channel,
        const std::string       &text,
        std::vector<std::string> files
    ) {
        std::string body = object([&](json::Writer &w) {
            w.key("content").value(text);
            w.key("nonce").value(s->nonce);
            w.key("tts").value(false);
            if (s->reply) {
                w.key("message_reference").beginObject();
                w.key("channel_id").value(channel);
                w.key("message_id").value(messageId(s->thread));
                w.endObject();
            }
        });
        std::string path = str::concat({"/channels/", channel, "/messages"});
        JsonDone    then = [this, s](json::Document &doc, const std::string &err) {
            err.empty() ? confirm(s, doc.root()) : fail(s, err);
        };
        if (files.empty())
            return calls.run("POST", std::move(path), std::move(body), std::move(then));
        // The files are read off the UI thread, each held once, in the form.
        struct Form {
            std::string type, body;
            bool        read = true;
        };
        s->job    = uploads.begin(s->conv, files);
        auto form = std::make_shared<Form>();
        model::runInBackground(
            app,
            [form,
             files    = std::move(files),
             body     = std::move(body),
             boundary = "msga-" + s->nonce] {
                net::Multipart mp(boundary);
                mp.field("payload_json", body);
                for (size_t i = 0; i < files.size() && form->read; ++i) {
                    std::string data;
                    form->read                  = file::readAll(files[i], &data);
                    const std::string_view name = file::baseName(files[i]);
                    mp.file(
                        str::concat({"files[", str::number(int64_t(i)), "]"}),
                        name,
                        mime::fromNameOr(name),
                        data
                    );
                }
                form->type = mp.contentType();
                form->body = mp.body();
            },
            [this,
             a = std::weak_ptr<bool>(alive),
             s,
             form,
             path = std::move(path),
             then = std::move(then)] {
                if (a.expired())
                    return;
                if (!form->read)
                    return fail(s, "file_unreadable");
                calls.upload(
                    path,
                    std::move(form->type),
                    std::move(form->body),
                    [this, job = s->job](int64_t sent, int64_t total) {
                        uploads.progress(job, sent, total);
                    },
                    then
                );
            }
        );
    }

    void confirm(std::shared_ptr<Send> s, json::Value p) {
        if (std::exchange(s->settled, true))
            return;
        std::erase(sends, s);
        uploads.done(s->job);
        model::Message m  = toMessage(p);
        const Ts       ts = m.ts;
        store.removeMessage(s->conv, s->local);
        if (s->thread)
            intoThread(m, s->thread);
        if (s->reply)
            store.addBroadcast(s->conv, std::move(m));
        else
            store.addMessage(s->conv, std::move(m));
        if (!s->thread || s->reply) // Discord reads to my own message itself
            store.markRead(s->conv, ts);
        if (s->done)
            s->done(true, {});
    }

    void fail(const std::shared_ptr<Send> &s, const std::string &err) {
        if (std::exchange(s->settled, true))
            return;
        std::erase(sends, s);
        store.removeMessage(s->conv, s->local);
        uploads.failed(s->job, err);
        say(i18n::arg(s->job ? tr("Upload failed: %1") : tr("Couldn't send message: %1"), err));
        if (s->done)
            s->done(false, err);
    }

    void openDirect(const std::vector<UserRef> &users, prim::Fn<void(ConvRef)> done) {
        calls.run(
            "POST",
            "/users/@me/channels",
            object([&](json::Writer &w) {
                w.key("recipients").beginArray();
                for (UserRef u : users)
                    w.value(store.user(u).id);
                w.endArray();
            }),
            [this, done = std::move(done)](json::Document &doc, const std::string &err) {
                if (!err.empty())
                    say(err);
                const ConvRef c = err.empty() ? addDirect(doc.root()) : kNoConv;
                if (done)
                    done(c);
            }
        );
    }

    // A channel's (or DM's) notification setting.
    template <class F>
    void setPref(ConvRef c, F member) {
        fire(
            "PATCH",
            str::concat({"/users/@me/guilds/", dms() ? "@me" : creds.guildId, "/settings"}),
            object([&](json::Writer &w) {
                w.key("channel_overrides").beginObject();
                w.key(convId(c)).beginObject();
                member(w);
                w.endObject();
                w.endObject();
            })
        );
    }

    void sectionsAreDiscords() {
        say(tr("This server's categories can only be changed in Discord."));
    }
};

Backend::Backend(
    model::Store            &store,
    plat::App               &app,
    net::Client             &client,
    Credentials              creds,
    std::shared_ptr<Session> session
)
    : model::Backend(store),
      _impl(
          std::make_unique<Impl>(*this, store, app, client, std::move(creds), std::move(session))
      ) {}

Backend::~Backend() = default;

void Backend::connect(Done done) {
    _impl->connecting = std::move(done);
    _impl->session->start(_impl->sink);
}

void Backend::loadHistory(ConvRef conv, Ts before, Done done) {
    _impl->loadHistory(conv, before, std::move(done));
}

void Backend::loadThread(ConvRef conv, Ts root, Done done) {
    _impl->loadThread(conv, root, std::move(done));
}

void Backend::setActiveConversation(ConvRef conv, Ts thread) {
    _impl->active       = conv;
    _impl->activeThread = thread;
    if (conv != kNoConv)
        _impl->subscribe();
    if (_impl->stale.count(conv))
        _impl->loadHistory(conv, 0, nullptr);
}

Backend::Capabilities Backend::capabilities() const {
    Capabilities c;
    c.replyBroadcast = !_impl->dms();
    c.memberList     = _impl->dms();
    c.groupDms       = _impl->dms();
    c.customSections = !_impl->dms();
    c.fileUpload     = true;
    c.selfStatus     = false;
    c.profileContact = false;
    return c;
}

void Backend::send(ConvRef conv, std::string text, Ts threadTs, Done done) {
    _impl->send(conv, std::move(text), threadTs, false, {}, std::move(done));
}

void Backend::sendWithFiles(
    ConvRef conv, std::string text, Ts threadTs, std::vector<std::string> files, Done done
) {
    _impl->send(conv, std::move(text), threadTs, false, std::move(files), std::move(done));
}

void Backend::sendBroadcast(ConvRef conv, std::string text, Ts threadTs, Done done) {
    _impl->send(conv, std::move(text), threadTs, true, {}, std::move(done));
}

void Backend::sendFilesBroadcast(
    ConvRef conv, std::string text, Ts threadTs, std::vector<std::string> files, Done done
) {
    _impl->send(conv, std::move(text), threadTs, true, std::move(files), std::move(done));
}

void Backend::edit(ConvRef conv, Ts ts, std::string text) {
    if (_impl->messageId(ts).empty())
        return;
    _impl->fire("PATCH", _impl->messagePath(conv, ts), object([&](json::Writer &w) {
                    w.key("content").value(toMarkdown(text, _impl->names));
                }));
    _store.updateMessage(conv, ts, [&](model::Message &m) {
        m.text   = std::move(text);
        m.edited = true;
    });
}

void Backend::remove(ConvRef conv, Ts ts) {
    if (_impl->messageId(ts).empty())
        return;
    // Gone from here once Discord agrees: it may not be mine to delete.
    _impl->calls.run(
        "DELETE",
        _impl->messagePath(conv, ts),
        {},
        [this, conv, ts](json::Document &, const std::string &err) {
            err.empty() ? void(_store.removeMessage(conv, ts)) : _impl->say(err);
        }
    );
}

void Backend::react(ConvRef conv, Ts ts, std::string_view name, bool add) {
    if (_impl->messageId(ts).empty())
        return;
    const std::string shown(name);
    const auto        show = [this, conv, ts, shown](bool on) {
        _store.updateMessage(conv, ts, [&](model::Message &m) {
            _impl->react(m, shown, _store.me, on);
        });
    };
    show(add);
    _impl->calls.run(
        add ? "PUT" : "DELETE",
        str::concat(
            {_impl->messagePath(conv, ts), "/reactions/", _impl->reactionKey(name), "/@me"}
        ),
        {},
        [this, show, add](json::Document &, const std::string &err) {
            if (err.empty())
                return;
            show(!add);
            _impl->say(err);
        }
    );
}

void Backend::setPinned(ConvRef conv, Ts ts, bool pinned) {
    std::string path = _impl->messagePath(conv, ts);
    if (_impl->messageId(ts).empty())
        return;
    path.insert(path.rfind('/'), "/pins"); // /channels/<c>/messages/pins/<m>
    _impl->fire(pinned ? "PUT" : "DELETE", std::move(path));
    _store.updateMessage(conv, ts, [&](model::Message &m) { m.pinned = pinned; });
}

void Backend::markRead(ConvRef conv, Ts ts) {
    _impl->markRead(conv, ts);
}

void Backend::markUnread(ConvRef conv, Ts ts) {
    _impl->markUnread(conv, ts);
}

void Backend::setStarred(ConvRef, bool) {
    _impl->say(tr("Discord has no starred conversations."));
}

void Backend::setMuted(ConvRef conv, bool muted) {
    _impl->setPref(conv, [muted](json::Writer &w) { w.key("muted").value(muted); });
    _store.updateConversation(conv, [&](model::Conversation &c) { c.muted = muted; });
}

void Backend::setNotifyLevel(ConvRef conv, model::NotifyLevel level) {
    const int n = level == model::NotifyLevel::All        ? kAll
                  : level == model::NotifyLevel::Mentions ? kMentions
                  : level == model::NotifyLevel::Nothing  ? kNothing
                                                          : kInherit;
    _impl->setPref(conv, [n](json::Writer &w) { w.key("message_notifications").value(n); });
    _store.updateConversation(conv, [&](model::Conversation &c) { c.notify = level; });
}

void Backend::leave(ConvRef conv) {
    if (!_store.conversation(conv).isDirect())
        return _impl->say(tr("Discord channels can't be left. You can mute this one instead."));
    _impl->fire("DELETE", _impl->channelPath(conv)); // a DM closes, a group is left
    _store.updateConversation(conv, [](model::Conversation &c) { c.member = false; });
}

void Backend::openDm(UserRef user, prim::Fn<void(ConvRef)> done) {
    for (ConvRef c = 0; c < _store.conversationCount(); ++c)
        if (const model::Conversation &x = _store.conversation(c);
            x.kind == model::ConvKind::Dm && x.dmUser == user && x.member)
            return _impl->later([done = std::move(done), c] {
                if (done)
                    done(c);
            });
    _impl->openDirect({user}, std::move(done));
}

void Backend::openDmGroup(const std::vector<UserRef> &users, prim::Fn<void(ConvRef)> done) {
    if (users.size() == 1)
        return openDm(users.front(), std::move(done));
    _impl->openDirect(users, std::move(done));
}

void Backend::createChannel(std::string name, bool isPrivate, ConvDone done) {
    if (_impl->dms())
        return model::Backend::createChannel(std::move(name), isPrivate, std::move(done));
    const std::string &guild = _impl->creds.guildId;
    _impl->calls.run(
        "POST",
        str::concat({"/guilds/", guild, "/channels"}),
        object([&](json::Writer &w) {
            w.key("name").value(name);
            w.key("type").value(int(kText));
            if (!isPrivate)
                return;
            // Hidden from everyone but me (and the server's administrators).
            w.key("permission_overwrites").beginArray();
            for (const bool me : {false, true}) {
                w.beginObject();
                w.key("id").value(me ? _impl->creds.userId : guild);
                w.key("type").value(me ? 1 : 0);
                w.key(me ? "allow" : "deny").value(str::number(int64_t(kViewChannel)));
                w.endObject();
            }
            w.endArray();
        }),
        [this, done = std::move(done)](json::Document &doc, const std::string &err) {
            ConvRef c = kNoConv;
            if (err.empty()) {
                Impl::Channel     x  = Impl::readChannel(doc.root());
                const std::string id = x.id;
                _impl->channels.insert_or_assign(id, std::move(x));
                _impl->rebuild();
                c = _store.findConversation(id);
            }
            if (done)
                done(c, err);
        }
    );
}

Backend::About Backend::about(ConvRef conv) const {
    if (conv >= _store.conversationCount() || _store.conversation(conv).isDirect())
        return {};
    return {{N_("Channel name"), 100}, {N_("Channel topic"), 1024}, {}};
}

std::string Backend::aboutText(std::string_view raw, bool toEdit) const {
    return toEdit ? std::string(raw) : toMrkdwn(raw, _impl->names, false);
}

void Backend::setAbout(ConvRef conv, AboutEdit edit, Done done) {
    _impl->calls.run(
        "PATCH",
        _impl->channelPath(conv),
        object([&](json::Writer &w) {
            if (edit.name)
                w.key("name").value(*edit.name);
            if (edit.topic)
                w.key("topic").value(*edit.topic);
        }),
        [this, done = std::move(done)](json::Document &doc, const std::string &err) {
            if (err.empty()) // as its CHANNEL_UPDATE says too
                _impl->onChannel("CHANNEL_UPDATE", doc.root());
            if (done)
                done(err.empty(), err);
        }
    );
}

void Backend::userTyping(ConvRef conv, Ts threadTs) {
    std::string   channel = threadTs && !_store.conversation(conv).isDirect()
                                ? _impl->threadAt(threadTs)
                                : _impl->convId(conv);
    const int64_t now     = base::nowMicros();
    if (channel.empty() ||
        (_impl->typingSent.first == channel && now - _impl->typingSent.second < kTypingSendUs))
        return;
    _impl->calls.run("POST", str::concat({"/channels/", channel, "/typing"}), {}, nullptr);
    _impl->typingSent = {std::move(channel), now};
}

void Backend::setPresence(bool away, Done done) {
    _impl->session->setStatus(away ? "idle" : "online");
    _impl->later(std::move(done), true, {});
}

void Backend::loadMembers(ConvRef conv, MembersDone done) {
    const model::Conversation &c   = _store.conversation(conv);
    std::vector<UserRef>       all = c.members;
    if (c.kind == model::ConvKind::Dm)
        all = {c.dmUser, _store.me};
    _impl->later([done = std::move(done), all = std::move(all)] {
        if (done)
            done(all, {});
    });
}

void Backend::downloadFile(const std::string &url, std::string toPath, Done done) {
    net::Request req; // the CDN: the link is enough, and the token stays home
    req.url       = url;
    req.timeoutMs = kDownloadMs;
    model::downloadToFile(
        _impl->transferClient(),
        std::move(req),
        std::move(toPath),
        _impl->downloads,
        std::move(done)
    );
}

void Backend::search(
    std::string query, prim::Fn<void(std::vector<SearchHit>)> done, ConvRef onlyIn
) {
    std::string path;
    if (!_impl->dms())
        path = str::concat({"/guilds/", _impl->creds.guildId});
    else if (onlyIn != kNoConv) // no search over every direct message at once
        path = _impl->channelPath(onlyIn);
    if (path.empty())
        return _impl->later([done = std::move(done)] {
            if (done)
                done({});
        });
    path += str::concat({"/messages/search?content=", net::percentEncode(query)});
    if (!_impl->dms() && onlyIn != kNoConv)
        path += str::concat({"&channel_id=", _impl->convId(onlyIn)});
    _impl->calls.run(
        "GET",
        std::move(path),
        {},
        [this, done = std::move(done), onlyIn](json::Document &doc, const std::string &) {
            std::vector<SearchHit> hits;
            for (json::Value t : doc.root()["threads"])
                _impl->noteThread(t);
            for (json::Value group : doc.root()["messages"]) // each a hit, once with its neighbours
                for (json::Value p : group) {
                    const Impl::Place at = _impl->placeOf(p["channel_id"].str());
                    if (at.conv == kNoConv || (onlyIn != kNoConv && at.conv != onlyIn))
                        continue;
                    hits.push_back(
                        {at.conv,
                         _impl->tsFor(own(p["id"])),
                         at.root,
                         toMrkdwn(p["content"].str(), _impl->names, false)}
                    );
                }
            if (done)
                done(std::move(hits));
        }
    );
}

void Backend::loadMessage(ConvRef conv, Ts ts, MessageDone done) {
    const std::string &id = _impl->messageId(ts);
    if (_store.findMessage(conv, ts) || id.empty())
        return model::Backend::loadMessage(conv, ts, std::move(done));
    _impl->fetchOne(_impl->convId(conv), id, [this, done = std::move(done)](json::Value p) {
        model::Message m = p.exists() ? _impl->toMessage(p) : model::Message();
        _impl->settleUsers();
        if (done)
            done(p.exists(), std::move(m));
    });
}

std::string Backend::messageLink(ConvRef conv, Ts ts, Ts thread) const {
    const std::string home = thread && thread != ts ? _impl->threadAt(thread) : std::string();
    return str::concat(
        {kServer,
         "/channels/",
         _store.conversation(conv).isDirect() ? "@me" : _impl->creds.guildId,
         "/",
         home.empty() ? _impl->convId(conv) : home,
         "/",
         _impl->messageId(ts)}
    );
}

bool Backend::resolveLink(const std::string &url, LinkDone done) {
    const std::string prefix =
        str::concat({kServer, "/channels/", _impl->dms() ? "@me" : _impl->creds.guildId, "/"});
    if (!str::startsWith(url, prefix))
        return false;
    std::string_view rest          = std::string_view(url).substr(prefix.size());
    rest                           = rest.substr(0, rest.find_first_of("?#"));
    const size_t           slash   = rest.find('/');
    const std::string_view channel = rest.substr(0, slash);
    const std::string      message(slash == std::string_view::npos ? "" : rest.substr(slash + 1));
    const Impl::Place      at = _impl->placeOf(channel);
    LinkTarget t{at.conv, snowflake(message) ? _impl->tsFor(message) : at.root, at.root};
    _impl->later([done = std::move(done), t] {
        done(t, t.conv == kNoConv ? "channel_not_found" : "");
    });
    return true;
}

void Backend::resolveUser(UserRef u) {
    const std::string &id = _store.user(u).id;
    if (_impl->dms() || id.empty() || !_impl->named.insert(id).second)
        return;
    _impl->toName.push_back(id);
    _impl->settleUsers();
}

Backend::SelfPresence Backend::selfPresence() const {
    const std::string &s = _impl->session->status();
    return {!s.empty(), s == "online" || s == "dnd", s != "invisible", s == "idle"};
}

void Backend::createSection(std::string, std::string, ConvRef) {
    _impl->sectionsAreDiscords();
}

void Backend::updateSection(const std::string &, std::string, std::string) {
    _impl->sectionsAreDiscords();
}

void Backend::deleteSection(const std::string &) {
    _impl->sectionsAreDiscords();
}

void Backend::moveToSection(ConvRef, const std::string &) {
    _impl->sectionsAreDiscords();
}

void Backend::moveSection(const std::string &, int) {
    _impl->sectionsAreDiscords();
}

} // namespace discord
