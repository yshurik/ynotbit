#pragma once
// Invitations & Requests pane on the Chats page: contact invitations and stranger requests,
// plus a dialog helper for viewing a kept Inbox invite letter as an invitation card.
#include <QVariantMap>
#include <QWidget>
class QVBoxLayout;
namespace bm {
class Session;

class GroupInvitesPane : public QWidget {
    Q_OBJECT
  public:
    explicit GroupInvitesPane(Session &session, QWidget *parent = nullptr);
    void refresh();
    void setDark(bool dark);

    // Shows a modal invitation card for a kept Inbox invite letter; returns true if joined.
    static bool showInboxInviteDialog(Session &session, const QVariantMap &invite, bool dark,
                                      QWidget *parent = nullptr);

  signals:
    void groupOpened(const QString &groupAddress);

  private:
    QWidget *makeCard(const QVariantMap &inv);
    Session &session_;
    QVBoxLayout *cards_ = nullptr;
    bool dark_ = false;
};
} // namespace bm
