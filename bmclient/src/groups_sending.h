// One tick of what goes out (Groups::tick()), for the core only: which groups are looked at, and
// what a look does with the rows of their outboxes.
#pragma once
#include <bmc/groups.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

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
    int made_ = 0; // the objects that this tick has made, or tried to

    bool caughtUp(const Entry &entry) const;
    bool holdsIdentity(const Entry &entry) const; // whether the vault has its `me`
    bool due(const Entry &entry) const;
    bool pending(int64_t next) const; // whether what a row waits for is still to come
    void look(GroupStore &store, Entry &entry);
    // What becomes of a row by itself, whatever the rows before it do.
    void settle(GroupStore &store, Entry &entry, GroupOut &row);
    // The chats and posts that are left, in their order: each keeps its object or gets one, while
    // the writer's limits have room for it. One that has to wait holds back those behind it.
    void queue(GroupStore &store, Entry &entry, std::vector<GroupOut> &rows);
    // Why what a row says cannot go into the group as it is now.
    std::optional<GroupOut::Why> barred(const Entry &entry, const GroupOut &row) const;
    // Whether the object that a row has still does.
    bool stays(const GroupStore &store, const Entry &entry, const GroupOut &row) const;
    // Whether the row waits for its next try; the next look is due then.
    bool putOff(Entry &entry, const GroupOut &row) const;
    // Makes the object of a row that waits, with a `sent` after `ahead` (seconds) and an id that
    // neither a known message has nor another of `rows`. false: the row waits on.
    bool make(GroupStore &store, Entry &entry, GroupOut &row, const std::string &body,
              int64_t ahead, const std::vector<GroupOut> &rows);
    void unmake(GroupStore &store, GroupOut &row); // its object goes, and it waits again
    void hold(GroupStore &store, GroupOut &row, GroupOut::Why why, int64_t next);
    void fail(GroupStore &store, GroupOut &row, GroupOut::Why why);
    static void wake(Entry &entry, int64_t when); // the next look is due then at the latest
    int64_t stamp(int64_t ahead) const;           // the `sent` of what is made now, in milliseconds
};
} // namespace bmc
