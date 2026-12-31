#include "app/discord/session.h"

#include "base/log.h"
#include "base/str.h"
#include "base/time.h"

#include <algorithm>
#include <utility>

namespace discord {

namespace {

constexpr int kMaxBackoffMs   = 60000;
// The accounts controller starts the workspaces 1.5 s apart.
constexpr int kKeepReadyMs    = 3 * 60'000;
constexpr int kInvalidRetryMs = 3000; // Discord asks for 1 to 5 s
constexpr int kCloseToResume  = 4000;
constexpr int kCloseBadToken  = 4004;

constexpr int kCloseMs = 200;

// The gateway's opcodes.
enum Op {
    kDispatch     = 0,
    kHeartbeat    = 1,
    kIdentify     = 2,
    kPresence     = 3,
    kResume       = 6,
    kReconnect    = 7,
    kInvalid      = 9,
    kHello        = 10,
    kHeartbeatAck = 11,
};

} // namespace

Session::Session(plat::App &app, const Credentials &account)
    : _app(app), _token(account.token), _gateway(account.gateway) {}

Session::~Session() {
    cancel(_openTimer);
    cancel(_beatTimer);
    cancel(_dropTimer);
}

std::shared_ptr<Session> Session::forAccount(
    std::vector<std::weak_ptr<Session>> &pool, plat::App &app, const Credentials &c
) {
    std::erase_if(pool, [](const auto &w) { return w.expired(); });
    for (const auto &w : pool)
        if (auto s = w.lock(); s && s->_token == c.token && !s->_dead)
            return s;
    auto s = std::make_shared<Session>(app, c);
    pool.push_back(s);
    return s;
}

template <class F>
void Session::each(F f) {
    ++_dispatching;
    for (size_t i = 0, n = _sinks.size(); i < n; ++i) // not those added meanwhile
        if (Entry *e = _sinks[i].get(); !e->gone)
            f(e->sink);
    if (--_dispatching == 0)
        std::erase_if(_sinks, [](const auto &e) { return e->gone; });
}

Session::SinkId Session::add(Sink sink) {
    _sinks.push_back(std::make_unique<Entry>(Entry{_nextId, std::move(sink)}));
    return _nextId++;
}

void Session::remove(SinkId id) {
    for (const auto &e : _sinks)
        if (e->id == id)
            e->gone = true;
    if (!_dispatching)
        std::erase_if(_sinks, [](const auto &e) { return e->gone; });
}

bool Session::has(SinkId id) const {
    return std::any_of(_sinks.begin(), _sinks.end(), [id](const auto &e) {
        return e->id == id && !e->gone;
    });
}

void Session::cancel(plat::TimerId &t) {
    if (t)
        _app.cancelTimer(std::exchange(t, 0));
}

void Session::start(SinkId id) {
    if (_dead || _gateway.empty())
        return;
    if (_live && _ready)
        return _app.post([this, id, doc = _ready, a = std::weak_ptr<bool>(_alive)] {
            if (a.expired())
                return;
            for (const auto &e : _sinks)
                if (e->id == id && !e->gone) {
                    const Sink sink = e->sink; // it may go meanwhile
                    sink.ready(doc->root()["d"]);
                    // …and what came since, which it wasn't there to hear.
                    for (const auto &f : std::vector(_since))
                        if (!a.expired() && has(id))
                            sink.event(f->root()["t"].str(), f->root()["d"]);
                    return;
                }
        });
    if (_live) { // its READY is gone: sign in anew
        _id.clear();
        _live = false;
        return reopen(0);
    }
    if (!_ws && !_openTimer)
        open();
}

void Session::tokenDead() {
    if (std::exchange(_dead, true))
        return;
    _live = false;
    cancel(_openTimer);
    cancel(_beatTimer);
    // Not from inside the socket's own callback.
    _app.post([this, a = std::weak_ptr<bool>(_alive)] {
        if (a.expired())
            return;
        _ws.reset();
        each([](Sink &s) {
            if (s.authLost)
                s.authLost();
        });
    });
}

void Session::open() {
    cancel(_openTimer);
    if (_gateway.empty())
        return;
    _closing    = false;
    _ws         = std::make_unique<net::WebSocket>(_app);
    _ws->onText = [this](std::string text) {
        if (!_closing)
            frame(std::move(text));
    };
    _ws->onClosed = [this](int code, const std::string &reason) {
        if (_closing)
            return;
        LOG_INFO("discord", "gateway closed (%d %s)", code, reason.c_str());
        dropped(code);
    };
    const bool resume = !_id.empty() && !_resumeUrl.empty();
    _ws->open(
        str::concat({resume ? _resumeUrl : _gateway, "/?v=9&encoding=json"}),
        {{"User-Agent", "Mozilla/5.0"}} // net's own, which Linux's sockets don't send
    );
}

// The connection ended by itself.
void Session::dropped(int code) {
    if (code == kCloseBadToken)
        return tokenDead();
    // From 4000 on Discord closed it for a reason: only a few of them leave
    // a session to resume (4000 unknown, 4008 too fast).
    if (code >= 4000 && code != 4000 && code != 4008)
        _id.clear();
    const int wait = _backoff;
    _backoff       = std::min(_backoff * 2, kMaxBackoffMs);
    reopen(wait);
    each([](Sink &s) {
        if (s.down)
            s.down("connect");
    });
}

void Session::reopen(int delayMs) {
    if (_dead)
        return;
    _live = false;
    cancel(_beatTimer);
    cancel(_openTimer);
    // Given up with a code of ours: a normal close (1000) ends the session,
    // and nothing would be left to resume. The socket itself goes in the
    // timer, not inside its own callback.
    _closing = true;
    if (_ws && _ws->isOpen()) {
        _ws->close(kCloseToResume);
        delayMs = std::max(delayMs, kCloseMs); // it is still to go out
    }
    _openTimer = _app.addTimer(delayMs, false, [this] {
        _openTimer = 0;
        _ws.reset();
        open();
    });
}

void Session::send(int op, prim::Fn<void(json::Writer &)> data) {
    if (!_ws || !_ws->isOpen())
        return;
    json::Writer w;
    w.beginObject();
    w.key("op").value(op);
    w.key("d");
    data(w);
    w.endObject();
    _ws->sendText(w.str());
}

void Session::identify() {
    if (!_id.empty())
        return send(kResume, [this](json::Writer &w) {
            w.beginObject();
            w.key("token").value(_token);
            w.key("session_id").value(_id);
            w.key("seq").value(_seq);
            w.endObject();
        });
    _seq = 0;
    send(kIdentify, [this](json::Writer &w) {
        w.beginObject();
        w.key("token").value(_token);
        w.key("properties").beginObject();
        w.key("os").value("");
        w.key("browser").value(kClientName);
        w.key("device").value(kClientName);
        w.endObject();
        w.key("compress").value(false);
        w.endObject();
    });
}

void Session::beat() {
    const int64_t now  = base::nowMicros();
    // Unanswered, or the computer slept meanwhile: the connection is dead,
    // though the system may take minutes to notice.
    const bool    late = _beatAt && now - _beatAt > int64_t(_beatMs) * 1500;
    if (!_acked || late)
        return reopen(0);
    _beatAt = now;
    _acked  = false;
    send(kHeartbeat, [this](json::Writer &w) { _seq ? w.value(_seq) : w.null(); });
}

void Session::frame(std::string text) {
    auto doc = std::make_shared<json::Document>();
    if (!doc->parse(std::move(text), nullptr))
        return;
    const json::Value root = doc->root(), d = root["d"];
    switch (int(root["op"].integer(-1))) {
    case kHello:
        _beatMs = int(std::clamp<int64_t>(d["heartbeat_interval"].integer(), 1000, 600'000));
        _acked  = true;
        _beatAt = 0;
        cancel(_beatTimer);
        _beatTimer = _app.addTimer(_beatMs, true, [this] { beat(); });
        return identify();
    case kHeartbeat:
        return send(kHeartbeat, [this](json::Writer &w) { _seq ? w.value(_seq) : w.null(); });
    case kHeartbeatAck:
        _acked = true;
        return;
    case kReconnect:
        return reopen(0);
    case kInvalid:
        if (!d.boolean())
            _id.clear();
        return reopen(kInvalidRetryMs);
    case kDispatch:
        break;
    default:
        return;
    }
    if (const int64_t s = root["s"].integer())
        _seq = s;
    const std::string_view type = root["t"].str();
    if (type == "RESUMED") {
        _live    = true;
        _backoff = 1000;
        return;
    }
    if (type == "READY") {
        _live      = true;
        _backoff   = 1000;
        _id        = json::owned(d["session_id"]);
        _resumeUrl = json::owned(d["resume_gateway_url"]);
        if (_chosen) { // set here: this new connection's too
            setStatus(_status);
        } else {
            _status = json::owned(d["user_settings"]["status"]);
            if (_status.empty())
                _status = json::owned(d["sessions"][0]["status"]);
        }
        _ready = doc;
        _since.clear();
        cancel(_dropTimer);
        _dropTimer = _app.addTimer(kKeepReadyMs, false, [this] {
            _dropTimer = 0;
            _ready.reset();
            _since = {};
        });
        each([&d](Sink &s) {
            if (s.ready)
                s.ready(d);
        });
        return;
    }
    if (_ready && type != "PRESENCE_UPDATE" && type != "TYPING_START")
        _since.push_back(doc);
    each([&](Sink &s) {
        if (s.event)
            s.event(type, d);
    });
}

void Session::setStatus(std::string status) {
    _status = std::move(status);
    _chosen = true;
    send(kPresence, [this](json::Writer &w) {
        w.beginObject();
        w.key("since").value(0);
        w.key("activities").beginArray().endArray();
        w.key("status").value(_status);
        w.key("afk").value(false);
        w.endObject();
    });
    each([](Sink &s) {
        if (s.statusChanged)
            s.statusChanged();
    });
}

} // namespace discord
