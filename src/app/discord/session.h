// One Discord account's gateway connection, shared by its workspaces (each a
// Backend with its own Store): Discord keeps one per client, whose first
// answer (READY) lists every server and direct message with what is unread,
// and which then brings everything that happens.
//
// READY is what the workspaces boot from. They start one after another, so
// its parsed document stays for a few minutes, with the events since; a workspace that comes later
// (added again) has the session sign in anew.
//
// A dropped connection resumes where it was: Discord replays what was
// missed. When it can't, a new READY comes and every workspace takes it in.
#pragma once

#include "app/discord/api.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "prim/fn.h"

namespace discord {

class Session {
public:
    Session(plat::App &app, const Credentials &account);
    ~Session(); // closes; no sink callback runs afterwards
    Session(const Session &)            = delete;
    Session &operator=(const Session &) = delete;

    // The live session in `pool` of `c`'s account (its token), or a new one,
    // put there. Expired entries are dropped.
    static std::shared_ptr<Session>
    forAccount(std::vector<std::weak_ptr<Session>> &pool, plat::App &app, const Credentials &c);

    // A workspace's side, all on the UI thread. A sink may remove itself or
    // another from inside a callback.
    struct Sink {
        prim::Fn<void(const json::Value &ready)>                   ready; // READY's data
        prim::Fn<void(std::string_view type, const json::Value &)> event;
        prim::Fn<void(const std::string &error)>                   down; // it can't connect now
        prim::Fn<void()>                                           authLost;
        prim::Fn<void()>                                           statusChanged; // mine
    };
    using SinkId = uint32_t;
    SinkId add(Sink sink);
    void   remove(SinkId id);

    // The sink is to get a READY: the one at hand (later, never inside the
    // call) or the next. Opens the connection.
    void start(SinkId id);
    // The token was refused: no more reconnecting.
    void tokenDead();
    bool live() const { return _live; }
    // A command to the gateway (its opcode); dropped while it is down.
    void send(int op, prim::Fn<void(json::Writer &)> data);

    // Mine: "online", "idle", "dnd", "invisible"; "" while unknown. It holds
    // for this connection; the account's setting stays.
    const std::string &status() const { return _status; }
    void               setStatus(std::string status);

    void frameForTest(std::string text) { frame(std::move(text)); }

private:
    struct Entry {
        SinkId id;
        Sink   sink;
        bool   gone = false; // removed while dispatching
    };
    template <class F>
    void each(F f);
    void open();
    void frame(std::string text);
    void identify();
    void beat();
    void dropped(int code);
    void reopen(int delayMs);
    void cancel(plat::TimerId &t);
    bool has(SinkId id) const;

    plat::App                          &_app;
    const std::string                   _token;
    const std::string                   _gateway; // "" in tests: frames come by hand
    std::shared_ptr<bool>               _alive = std::make_shared<bool>(true);
    std::vector<std::unique_ptr<Entry>> _sinks;
    int                                 _dispatching = 0;
    SinkId                              _nextId      = 1;

    std::unique_ptr<net::WebSocket> _ws;
    bool                            _live = false, _dead = false;
    bool                            _chosen  = false; // _status was set here
    bool                            _closing = false; // given up: nothing more is heard from it
    bool                            _acked   = true;  // the last heartbeat was answered
    int                             _backoff = 1000, _beatMs = 0;
    int64_t                         _beatAt = 0, _seq = 0;
    std::string                     _id, _resumeUrl, _status;
    plat::TimerId                   _openTimer = 0, _beatTimer = 0, _dropTimer = 0;
    std::shared_ptr<json::Document> _ready;              // READY's frame, for a few minutes
    std::vector<std::shared_ptr<json::Document>> _since; // the events after it, as long
};

} // namespace discord
