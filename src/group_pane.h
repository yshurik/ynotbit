#pragma once
// The main view of an open group: header with Chat and Posts tabs, status banners,
// chronological Chat stream (messages, event lines, folded flood lines, inline Post cards,
// outgoing status rows, 4 KB chat cap with "Make it a post"), and Posts master-detail tab with
// rich LetterView rendering and Markdown/image/file post composer.
#include <QSet>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QWidget>
class QFrame;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QToolButton;
class QVBoxLayout;
namespace bm {
class LetterView;
class Session;

class GroupPane : public QWidget {
    Q_OBJECT
  public:
    explicit GroupPane(Session &session, QWidget *parent = nullptr);
    void setGroup(const QString &address);
    QString group() const {
        return group_;
    }
    void refresh();
    void setDark(bool dark);
    void focusComposer();
    int currentTab() const; // 0 = Chat, 1 = Posts
    void showTab(int tab);
    void openPostBySeq(qint64 seq);
    void openNewPostDialog(const QString &initialSubject = {}, const QString &initialBody = {},
                           const QString &note = {});
    void openAskDialog(bool forPublicWrite);
    void openAboutDialog(int initialTab = 0);

  signals:
    void groupRemoved(const QString &address);
    void linkClicked(const QUrl &url);

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

  private:
    void rebuildBanners(const QVariantMap &info);
    void rebuildChat(const QVariantMap &info);
    void rebuildPosts(const QVariantMap &info);
    void showSelectedPost();
    void updateComposerState();
    void sendChat();
    void showUnfolded(const QVariantMap &fold);
    QString lineText(const QVariantMap &line) const;
    QString outgoingStatusText(const QVariantMap &out) const;

    Session &session_;
    QString group_;
    bool dark_ = false;
    bool canWrite_ = false;
    bool isPublic_ = false;
    qint64 switchedToPublicAt_ = 0;
    qint64 chatByteLimit_ = 4096;
    qint64 postByteLimit_ = 261000;
    QSet<QString> revealedHidden_;
    QVariantList postsCache_;
    qint64 selectedPostSeq_ = 0;

    QLabel *lockIcon_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    QLabel *nameLabel_ = nullptr;
    QToolButton *confirmNameBtn_ = nullptr;
    QPushButton *chatTabBtn_ = nullptr;
    QPushButton *postsTabBtn_ = nullptr;
    QPushButton *newPostBtn_ = nullptr;
    QPushButton *aboutBtn_ = nullptr;
    QVBoxLayout *bannersLayout_ = nullptr;
    QStackedWidget *stack_ = nullptr;

    // Chat tab
    QScrollArea *chatScroll_ = nullptr;
    QVBoxLayout *chatLayout_ = nullptr;
    QWidget *tooLongBar_ = nullptr;
    QLabel *tooLongLabel_ = nullptr;
    QPushButton *makePostBtn_ = nullptr;
    QPlainTextEdit *composer_ = nullptr;
    QPushButton *sendBtn_ = nullptr;
    QWidget *composeBox_ = nullptr;
    QFrame *publicSwitchNote_ = nullptr;
    QWidget *followerChatBar_ = nullptr;
    QLabel *followerChatLabel_ = nullptr;
    QPushButton *followerChatAskBtn_ = nullptr;

    // Posts tab
    QListWidget *postList_ = nullptr;
    QLabel *postSubject_ = nullptr;
    QLabel *postMeta_ = nullptr;
    QPushButton *postReplyBtn_ = nullptr;
    QPushButton *postHideBtn_ = nullptr;
    LetterView *postBody_ = nullptr;
    QWidget *followerPostsBar_ = nullptr;
    QLabel *followerPostsLabel_ = nullptr;
    QPushButton *followerPostsAskBtn_ = nullptr;
};
} // namespace bm
