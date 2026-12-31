// Discord: credentials, the REST v9 calls, sign-in.
//
// A workspace is one server ("guild") of an account, or the account's direct
// messages, which belong to no server: Discord's own apps keep them apart
// too. Its record (auth::WorkspaceRecord): service "discord", id =
// "<user id>.<guild id>" ("<user id>.dm"), auth = {"token", "user"}.
//
// Discord's terms allow no third-party client on a user's account, and it
// may suspend one that uses it: the sign-in dialog says so. msga says what
// it is ("msga" as the user agent and to the gateway) and doesn't pose as
// Discord's app.
//
// Calls send the account's token as it is (no "Bearer"), to Discord's API
// host alone: never to the CDN its pictures and files come from. An HTTP 401
// is reported as "invalid_auth" (what the accounts controller treats as
// signed out); a 429 waits as long as Discord asks and goes out again.
#pragma once

#include "app/auth/workspaces.h"
#include "base/json.h"
#include "net/net.h"
#include "plat/plat.h"

#include "prim/fn.h"
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace discord {

inline constexpr const char *kService    = "discord";
inline constexpr const char *kServer     = "https://discord.com";
inline constexpr const char *kCdn        = "https://cdn.discordapp.com";
inline constexpr const char *kClientName = "msga"; // what the gateway is told

struct Credentials {
    std::string token;
    std::string userId;  // me
    std::string guildId; // "" = the direct messages
    std::string name;    // the record's displayName
    // Others only in tests; not in the record. gateway "" = none is opened.
    std::string server  = kServer;
    std::string gateway = "wss://gateway.discord.gg";
};

auth::WorkspaceRecord toRecord(const Credentials &c);
Credentials           fromRecord(const auth::WorkspaceRecord &r);
// What the account's direct messages keep their sidebar choices under
// (Store::directScope).
std::string           directScope(const Credentials &c);

// "invalid_auth" for 401, Discord's own words ("Missing Permissions") or
// "http_<status>" for another failure, the transport's error with no answer;
// "" on success.
std::string errorOf(const net::Response &r, const json::Document &doc);

// `doc` is the parsed answer; a callback that keeps it may move it out.
using JsonDone = prim::Fn<void(json::Document &doc, const std::string &error)>;

// The calls of one owner: whatever is in flight or waiting out a rate limit
// is cancelled with it, so no answer comes after.
class Calls {
public:
    Calls(plat::App &app, net::Client &client, std::string server, std::string token)
        : _app(app), _client(client), _server(std::move(server)), _token(std::move(token)) {}
    ~Calls() { cancelAll(); }
    Calls(const Calls &)            = delete;
    Calls &operator=(const Calls &) = delete;

    // `path` under /api/v9, an optional JSON body.
    void run(std::string_view method, std::string path, std::string body, JsonDone done);
    // A body of another type (an upload's form), `sent` hearing how much of
    // it is up.
    void upload(
        std::string                                 path,
        std::string                                 contentType,
        std::string                                 body,
        prim::Fn<void(int64_t sent, int64_t total)> sent,
        JsonDone                                    done
    );
    void cancelAll();

    prim::Fn<void()> onAuthLost;

private:
    struct Op;
    void start(std::shared_ptr<Op> op);

    plat::App                         &_app;
    net::Client                       &_client;
    const std::string                  _server, _token;
    std::unordered_set<net::RequestId> _inflight;
    std::unordered_set<plat::TimerId>  _waiting; // rate limited, going out again
};

// Signing in with the account's token: users/@me, then its servers. One
// record per server, the direct messages first. error: "invalid_auth" or
// Discord's own. `calls` outlives the answer or cancels it.
void signIn(
    Calls                                                      &calls,
    std::string                                                 token,
    prim::Fn<void(std::vector<Credentials>, std::string error)> done
);

} // namespace discord
