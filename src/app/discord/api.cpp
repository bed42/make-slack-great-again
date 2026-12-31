#include "app/discord/api.h"

#include "base/log.h"
#include "base/str.h"

#include <algorithm>
#include <utility>

namespace discord {

namespace {

constexpr int              kMaxTries        = 4; // a rate-limited call goes out this often
constexpr int              kUploadTimeoutMs = 300000;
constexpr std::string_view kDmSuffix        = "dm";

// The answer parsed on the net worker (a page of messages is hundreds of KB
// of JSON); the UI thread gets the Document ready.
class Answer final : public net::Handler {
public:
    void finished(net::Response &r) override {
        if (!r.body.empty())
            doc.parse(std::move(r.body), nullptr);
        error  = errorOf(r, doc);
        parsed = true;
    }
    json::Document doc;
    std::string    error;
    bool           parsed = false; // false: cancelled (finished never ran)
};

} // namespace

auth::WorkspaceRecord toRecord(const Credentials &c) {
    json::Writer w;
    w.beginObject();
    w.key("token").value(c.token);
    w.key("user").value(c.userId);
    w.endObject();
    auth::WorkspaceRecord r;
    r.service     = kService;
    r.id          = str::concat({c.userId, ".", c.guildId.empty() ? kDmSuffix : c.guildId});
    r.displayName = c.name;
    r.auth        = w.take();
    return r;
}

std::string directScope(const Credentials &c) {
    return str::concat({"discord:", c.userId});
}

Credentials fromRecord(const auth::WorkspaceRecord &r) {
    Credentials    c;
    json::Document doc;
    doc.parse(r.auth, nullptr);
    c.token  = json::owned(doc.root()["token"]);
    c.userId = json::owned(doc.root()["user"]);
    c.name   = r.displayName;
    if (const size_t dot = r.id.find('.'); dot != std::string::npos)
        c.guildId = r.id.substr(dot + 1);
    if (c.guildId == kDmSuffix)
        c.guildId.clear();
    return c;
}

std::string errorOf(const net::Response &r, const json::Document &doc) {
    if (r.status == 0)
        return r.error.empty() ? std::string("connect") : r.error;
    if (r.ok())
        return {};
    if (r.status == 401)
        return "invalid_auth";
    const std::string_view why = doc.root()["message"].str();
    return why.empty() ? "http_" + str::number(r.status) : std::string(why);
}

struct Calls::Op {
    std::string                                 method, path, body, contentType;
    prim::Fn<void(int64_t sent, int64_t total)> sent;
    JsonDone                                    done;
    int                                         tries = 0;
};

void Calls::run(std::string_view method, std::string path, std::string body, JsonDone done) {
    auto op    = std::make_shared<Op>();
    op->method = std::string(method);
    op->path   = std::move(path);
    op->body   = std::move(body);
    if (!op->body.empty())
        op->contentType = "application/json";
    op->done = std::move(done);
    start(std::move(op));
}

void Calls::upload(
    std::string                                 path,
    std::string                                 contentType,
    std::string                                 body,
    prim::Fn<void(int64_t sent, int64_t total)> sent,
    JsonDone                                    done
) {
    auto op         = std::make_shared<Op>();
    op->method      = "POST";
    op->path        = std::move(path);
    op->contentType = std::move(contentType);
    op->body        = std::move(body);
    op->sent        = std::move(sent);
    op->done        = std::move(done);
    start(std::move(op));
}

void Calls::start(std::shared_ptr<Op> op) {
    net::Request req;
    req.method = op->method;
    req.url    = str::concat({_server, "/api/v9", op->path});
    req.headers.push_back({"Authorization", _token});
    req.headers.push_back({"User-Agent", kUserAgent});
    if (!op->contentType.empty())
        req.headers.push_back({"Content-Type", op->contentType});
    if (op->sent) { // files, held once: a rate-limited upload fails instead of waiting
        req.body           = std::move(op->body);
        req.timeoutMs      = kUploadTimeoutMs;
        req.onSendProgress = op->sent;
    } else {
        req.body = op->body;
    }
    auto answer = std::make_shared<Answer>();
    req.handler = answer;
    auto slot   = std::make_shared<net::RequestId>(0);
    *slot       = _client.send(std::move(req), [this, slot, op, answer](net::Response r) {
        _inflight.erase(*slot);
        if (!answer->parsed)
            answer->error = errorOf(r, answer->doc);
        if (r.status == 429 && !op->sent && ++op->tries < kMaxTries) {
            const double secs = answer->doc.root()["retry_after"].number(1);
            const int    ms   = int(std::clamp(secs, 0.1, 60.0) * 1000) + 50;
            auto         t    = std::make_shared<plat::TimerId>(0);
            *t                = _app.addTimer(ms, false, [this, t, op] {
                _waiting.erase(*t);
                start(op);
            });
            _waiting.insert(*t);
            return;
        }
        if (answer->error == "invalid_auth") {
            if (onAuthLost)
                onAuthLost();
        } else if (!answer->error.empty() && answer->error != "cancelled") {
            LOG_INFO(
                "discord", "%s %s: %s", op->method.c_str(), op->path.c_str(), answer->error.c_str()
            );
        }
        if (op->done)
            op->done(answer->doc, answer->error);
    });
    _inflight.insert(*slot);
}

void Calls::cancelAll() {
    // A cancelled call's captures go with it, and may cancel more.
    for (net::RequestId id : std::exchange(_inflight, {}))
        _client.cancel(id);
    for (plat::TimerId t : std::exchange(_waiting, {}))
        _app.cancelTimer(t);
}

void signIn(
    Calls                                                      &calls,
    std::string                                                 token,
    prim::Fn<void(std::vector<Credentials>, std::string error)> done
) {
    calls.run(
        "GET",
        "/users/@me",
        {},
        [&calls,
         token = std::move(token),
         done  = std::move(done)](json::Document &me, const std::string &err) {
            Credentials dms;
            dms.token  = token;
            dms.userId = json::owned(me.root()["id"]);
            dms.name   = "Discord"; // until its READY
            if (!err.empty() || dms.userId.empty())
                return done({}, err.empty() ? std::string("invalid_auth") : err);
            calls.run(
                "GET",
                "/users/@me/guilds",
                {},
                [dms, done](json::Document &guilds, const std::string &error) {
                    if (!error.empty())
                        return done({}, error);
                    std::vector<Credentials> out{dms};
                    for (json::Value g : guilds.root()) {
                        Credentials c = dms;
                        c.guildId     = json::owned(g["id"]);
                        c.name        = json::owned(g["name"]);
                        if (!c.guildId.empty())
                            out.push_back(std::move(c));
                    }
                    done(std::move(out), {});
                }
            );
        }
    );
}

} // namespace discord
