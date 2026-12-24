// One tick of what goes out (Groups::tick()), for the core only: which groups are looked at, and
// what a look does with the rows of their outboxes.
#pragma once
#include <bmc/groups.h>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace bmc {
class Groups::Sending {
  public:
    Sending(Groups &groups, Mailbox &mailbox, const Vault &vault, int64_t now)
        : groups_(groups), mailbox_(mailbox), vault_(vault), now_(now) {}
    // Looks at the groups that are due, in one commit. Of one that is not due nothing is read.
    void run();
    // Where a message of this row goes, as the group is now; nullopt where it goes nowhere.
    static std::optional<std::string> chanFor(const Group &shown, const GroupOut &row);

  private:
    Groups &groups_;
    Mailbox &mailbox_;
    const Vault &vault_;
    const int64_t now_;
    // Objects are made until this moment. Unset until the first: one is made in any case.
    std::optional<std::chrono::steady_clock::time_point> until_;

    bool caughtUp(const Entry &entry) const;
    bool due(const Entry &entry) const;
    void look(GroupStore &store, Entry &entry);
    // A chat or a post.
    void message(GroupStore &store, Entry &entry, GroupOut &row);
    void make(GroupStore &store, Entry &entry, GroupOut &row, const std::string &chan);
    // The row's job goes, if it has one, with what the node would still send of it.
    void endJob(GroupOut &row);
    void fail(GroupStore &store, GroupOut &row, GroupOut::Why why);
    static void wake(Entry &entry, int64_t when); // the next look is due then at the latest
    int64_t stamp();                              // the `sent` of what is made now, in milliseconds
};
} // namespace bmc
