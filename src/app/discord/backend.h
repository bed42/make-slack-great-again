// The Discord workspace backend: one server of an account, or its direct
// messages, written into the Store. The workspaces of one account share a
// Session (session.h): one gateway connection.
//
// Connect: the gateway's READY lists the server's channels, roles and
// emoji, what is unread and how it notifies; everything after comes as
// events. Which channels show is worked out here from the roles' and
// channels' permissions, as Discord's own apps do; its categories are the
// sidebar's sections.
//
// Ids: Discord names a message by a number that holds its time; the Store's
// Ts is that time in microseconds plus a small counter that keeps two of
// the same millisecond apart, mapped both ways here.
//
// Threads and replies: a Discord thread is a channel of its own hanging off
// a message, which is a thread here. A Discord reply is a message of the
// channel that quotes another: msga's reply "also sent to the channel". So
// a reply in msga's thread goes to the Discord thread (made when there is
// none), or, with "Also send to channel" and always in a direct message
// (they have no threads), out as a Discord reply.
//
// Not here: voice and video, forum channels, a server's member list, slash
// commands, polls' votes, setting a custom status.
#pragma once

#include "app/discord/api.h"
#include "app/model/backend.h"

#include <memory>
#include <string>
#include <vector>
#include "prim/fn.h"

namespace discord {

class Session;

class Backend final : public model::Backend {
public:
    // `session`: the account's, shared with its other workspaces
    // (Session::forAccount).
    Backend(
        model::Store            &store,
        plat::App               &app,
        net::Client             &client,
        Credentials              creds,
        std::shared_ptr<Session> session
    );
    ~Backend() override; // cancels everything; no callback runs afterwards

    // Fired (UI thread) when a later call finds the token dead.
    prim::Fn<void(const std::string &error)> onAuthLost;

    void         connect(Done done) override;
    void         loadHistory(model::ConvRef conv, model::Ts before, Done done) override;
    void         loadThread(model::ConvRef conv, model::Ts root, Done done) override;
    void         setActiveConversation(model::ConvRef conv, model::Ts thread) override;
    Capabilities capabilities() const override;
    Service      service() const override { return Service::Discord; }

    void send(model::ConvRef conv, std::string text, model::Ts threadTs, Done done) override;
    void sendWithFiles(
        model::ConvRef           conv,
        std::string              text,
        model::Ts                threadTs,
        std::vector<std::string> files,
        Done                     done
    ) override;
    void
    sendBroadcast(model::ConvRef conv, std::string text, model::Ts threadTs, Done done) override;
    void sendFilesBroadcast(
        model::ConvRef           conv,
        std::string              text,
        model::Ts                threadTs,
        std::vector<std::string> files,
        Done                     done
    ) override;
    void edit(model::ConvRef conv, model::Ts ts, std::string text) override;
    void remove(model::ConvRef conv, model::Ts ts) override;
    void react(model::ConvRef conv, model::Ts ts, std::string_view name, bool add) override;
    void setPinned(model::ConvRef conv, model::Ts ts, bool pinned) override;
    void markRead(model::ConvRef conv, model::Ts ts) override;
    void markUnread(model::ConvRef conv, model::Ts ts) override;
    void setStarred(model::ConvRef conv, bool starred) override;
    void setMuted(model::ConvRef conv, bool muted) override;
    void setNotifyLevel(model::ConvRef conv, model::NotifyLevel level) override;
    void leave(model::ConvRef conv) override;
    void openDm(model::UserRef user, prim::Fn<void(model::ConvRef)> done) override;
    void openDmGroup(
        const std::vector<model::UserRef> &users, prim::Fn<void(model::ConvRef)> done
    ) override;
    void        createChannel(std::string name, bool isPrivate, ConvDone done) override;
    // A server's channel: its name and topic, for who may manage it.
    About       about(model::ConvRef conv) const override;
    std::string aboutText(std::string_view raw, bool toEdit) const override;
    void        setAbout(model::ConvRef conv, AboutEdit edit, Done done) override;
    void        userTyping(model::ConvRef conv, model::Ts threadTs) override;
    void        setPresence(bool away, Done done) override;
    void        loadMembers(model::ConvRef conv, MembersDone done) override;
    void        downloadFile(const std::string &url, std::string toPath, Done done) override;
    void        search(
        std::string                            query,
        prim::Fn<void(std::vector<SearchHit>)> done,
        model::ConvRef                         onlyIn = model::kNoConv
    ) override;
    void         loadMessage(model::ConvRef conv, model::Ts ts, MessageDone done) override;
    std::string  messageLink(model::ConvRef conv, model::Ts ts, model::Ts thread) const override;
    bool         resolveLink(const std::string &url, LinkDone done) override;
    void         resolveUser(model::UserRef u) override;
    SelfPresence selfPresence() const override;

    // The sections are the server's categories, changed in Discord.
    void createSection(std::string name, std::string emoji, model::ConvRef first) override;
    void updateSection(const std::string &id, std::string name, std::string emoji) override;
    void deleteSection(const std::string &id) override;
    void moveToSection(model::ConvRef conv, const std::string &id) override;
    void moveSection(const std::string &id, int step) override;

    struct Impl; // backend.cpp

private:
    std::unique_ptr<Impl> _impl;
};

} // namespace discord
