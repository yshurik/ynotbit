// Measures how smoothly the Subscriptions feed scrolls. Builds a throwaway
// mailbox whose followed senders have posted letters with a photo each (sized
// like real ones: data: URLs of about 64, 88 or 112 KB), opens the feed in the
// real window and scrolls it down and back up a step at a time, timing each
// frame: the scroll, the repaint it causes, the flush. The scroll range grows
// as the feed reads more pages, so each sweep goes on until the end is the end.
//
//   feed_scroll_bench [--posts <n>] [--senders <n>] [--feed] [--text-only]
//                     [--step <px>] [--passes <n>]
//
// --posts      how many posts (50, one page of the feed)
// --senders    how many followed senders the posts come from, in turn (1)
// --feed       open the Feed, every sender's posts in one list, instead of the
//              first sender's
// --text-only  the same posts without their photos (what the cards alone cost)
// Not a test: it prints numbers (also the most memory the process has used, when
// the feed opened, when 1000 posts were read, and at the end; the cards made;
// the pictures decoded in each pass). QT_QPA_PLATFORM=offscreen
// QT_SCALE_FACTOR=2 measures a Retina-sized frame without opening a window;
// QT_NO_FAST_MOVE=1 repaints the whole feed at every step, as a Mac window does.
#include "desktop_window.h"
#include "feed_view.h"
#include "letter_document.h"
#include "letter_render.h"
#include "protocol.h"
#include "session.h"
#include <QtWidgets>
#include <algorithm>
#include <iostream>
#include <numeric>
#ifndef Q_OS_WIN
#include <sys/resource.h>
#endif
#ifdef Q_OS_MACOS
#include <mach/mach.h>
#endif

namespace {
// The most memory the process has used so far, in MB (macOS counts bytes, Linux kilobytes).
double peakMemoryMB() {
#ifdef Q_OS_WIN
    return 0;
#else
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
#ifdef Q_OS_MACOS
    return usage.ru_maxrss / (1024.0 * 1024.0);
#else
    return usage.ru_maxrss / 1024.0;
#endif
#endif
}
// The memory the process holds now, in MB: the peak above is set by building the mailbox, which
// can hide what the feed adds afterwards.
double memoryMB() {
#if defined(Q_OS_MACOS)
    mach_task_basic_info_data_t info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                  &count) != KERN_SUCCESS)
        return 0;
    return info.resident_size / (1024.0 * 1024.0);
#elif defined(Q_OS_LINUX)
    QFile statm("/proc/self/statm");
    if (!statm.open(QIODevice::ReadOnly))
        return 0;
    const auto fields = statm.readAll().split(' ');
    return fields.size() > 1 ? fields[1].toLongLong() * sysconf(_SC_PAGESIZE) / (1024.0 * 1024.0)
                             : 0;
#else
    return 0;
#endif
}
// A photo-like picture: smooth light, fine grain, a few shapes -- what JPEG
// sees in a real photo, so the data: URL comes out a realistic size.
QImage photo(int seed) {
    QImage image(1600, 1200, QImage::Format_RGB32);
    QRandomGenerator random(seed);
    for (int y = 0; y < image.height(); ++y) {
        auto line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const int grain = int(random.bounded(24)) - 12;
            const int r = 60 + 120 * y / image.height() + 40 * x / image.width() + grain;
            const int g = 90 + 80 * y / image.height() + grain;
            const int b = 170 - 60 * y / image.height() + 30 * x / image.width() + grain;
            line[x] = qRgb(qBound(0, r, 255), qBound(0, g, 255), qBound(0, b, 255));
        }
    }
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    for (int i = 0; i < 40; ++i) {
        p.setBrush(QColor::fromHsv(int(random.bounded(360)), 90, 200, 120));
        p.drawEllipse(QPointF(random.bounded(1600), random.bounded(1200)), 20 + random.bounded(160),
                      20 + random.bounded(120));
    }
    return image;
}
struct Stats {
    QList<double> frames;
    QList<int> painted;   // rows of the feed repainted per frame
    QList<int> readThen;  // rows of the feed read when the frame ran
    QList<int> movedFrom; // how far the frame moved the scroll bar (a jump to the end is one)
    double at(double q) const {
        auto sorted = frames;
        std::sort(sorted.begin(), sorted.end());
        return sorted.isEmpty() ? 0 : sorted[qMin(int(q * sorted.size()), int(sorted.size()) - 1)];
    }
};
// Counts what a frame repaints: the rows of the feed's cards holder.
class PaintCounter : public QObject {
  public:
    int rows = 0;
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() == QEvent::Paint)
            rows += static_cast<QPaintEvent *>(event)->region().boundingRect().height();
        return QObject::eventFilter(watched, event);
    }
};
} // namespace

int main(int argc, char **argv) {
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    app.setOrganizationName("YnotbitBench");
    app.setApplicationName("FeedScroll");
    const auto args = app.arguments();
    const bool textOnly = args.contains("--text-only"), openFeed = args.contains("--feed");
    const auto value = [&args](const QString &name, int fallback) {
        const int i = args.indexOf(name);
        return i >= 0 && i + 1 < args.size() ? args[i + 1].toInt() : fallback;
    };
    const int step = value("--step", 16), passes = qMax(1, value("--passes", 2)),
              posts = value("--posts", bm::FeedView::kPageSize),
              senders = qMax(1, value("--senders", 1));
    QTemporaryDir temp;

    // A photo per post, each its own.
    QStringList urls;
    if (!textOnly)
        for (int i = 0; i < posts; ++i) {
            const int budget = QList<int>{64, 88, 112}[i % 3];
            urls << bm::imageDataUrl(photo(i), budget * 1024);
        }
    // One decode, on its own: what showing a photo costs the first time.
    for (const auto &url : urls.mid(0, 3)) {
        QElapsedTimer t;
        t.start();
        const auto source = bm::letterImage(QUrl(url));
        std::cout << "photo: " << url.size() / 1024 << " KB data: URL, " << source.width() << "x"
                  << source.height() << " px: decode " << t.nsecsElapsed() / 1e6 << " ms\n";
    }

    // The senders, each followed under the name test1, test2, ...
    QStringList news;
    for (int i = 0; i < senders; ++i)
        news << bm::Protocol::identity(i == 0 ? QString("bench news")
                                              : QString("bench news %1").arg(i))
                    .address;
    bm::Vault vault;
    vault.create(temp.filePath("vault"), "bench password");
    vault.addIdentity("Personal");
    auto key = vault.addMailboxKey();
    bm::Mailbox mailbox;
    mailbox.create(temp.filePath("mailbox"), key, vault.mailboxKey(key));
    for (int i = 0; i < senders; ++i)
        mailbox.subscribe(news[i], "test" + QString::number(i + 1));
    for (int i = 0; i < posts; ++i) {
        QString body = "A few lines about the picture below, as a post would have.\n\n"
                       "Taken on Saturday, from the hill above the harbour.";
        if (!textOnly)
            body += "\n\n![photo][img1]\n\nMore next week.\n\n[img1]: " + urls[i];
        const auto &from = news[i % senders];
        mailbox.store("bench-" + QString::number(i), from, from, "Post " + QString::number(i + 1),
                      body, i + 1, "Broadcasts");
    }
    mailbox.close();
    vault.lock();
    QDir().mkpath(temp.filePath("node"));
    {
        QSettings settings(temp.filePath("node/desktop.ini"), QSettings::IniFormat);
        settings.setValue("vault", temp.filePath("vault"));
        settings.setValue("mailbox", temp.filePath("mailbox"));
    }
    QTimer responder;
    QObject::connect(&responder, &QTimer::timeout, [&] {
        for (auto w : QApplication::topLevelWidgets())
            if (auto d = qobject_cast<QInputDialog *>(w)) {
                d->setTextValue("bench password");
                d->accept();
            }
    });
    responder.start(10);
    bm::Session session(temp.filePath("node"), true);
    session.unlockVault();
    if (!session.mailboxOpen()) {
        std::cerr << "could not open the bench mailbox\n";
        return 1;
    }
    responder.stop();
    bm::DesktopWindow window(session);
    window.resize(1280, 800);
    window.show();
    const auto settle = [](int ms) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    };
    settle(300);
    // What the feed pays for each page it reads, on its own: the mailbox's part of a slow frame.
    for (int offset : {0, qMax(0, posts - bm::FeedView::kPageSize)}) {
        QElapsedTimer t;
        t.start();
        const auto page = session.messagePage("Broadcasts", {}, offset, bm::FeedView::kPageSize, {});
        std::cout << "reading " << page.size() << " rows from row " << offset << ": "
                  << t.nsecsElapsed() / 1e6 << " ms\n";
    }
    window.findChild<QListWidget *>("folders")->setCurrentRow(5);
    settle(200);
    const auto clickChip = [&](const QString &address) {
        for (auto chip : window.findChildren<QPushButton *>("channelChip"))
            if (chip->property("address").toString() == address)
                chip->click();
    };
    // The page opens on the Feed: to time opening it, leave it for the first sender first.
    if (openFeed) {
        clickChip(news[0]);
        settle(300);
    }
    // Opening the feed: the first page read, the cards near the screen made, their text laid out,
    // their photos shown.
    QElapsedTimer opening;
    opening.start();
    clickChip(openFeed ? bm::FeedView::kAll : news[0]);
    QCoreApplication::sendPostedEvents();
    window.repaint();
    const auto opened = opening.elapsed();
    settle(500);
    auto scroll = window.findChild<QScrollArea *>("feedScroll");
    auto feed = window.findChild<bm::FeedView *>("feedView");
    if (!scroll || !feed) {
        std::cerr << "no feed on screen\n";
        return 1;
    }
    PaintCounter counter;
    scroll->widget()->installEventFilter(&counter);
    settle(300);
    auto bar = scroll->verticalScrollBar();
    std::cout << "platform " << QGuiApplication::platformName().toStdString()
              << ", device pixel ratio " << window.devicePixelRatio() << ", feed "
              << scroll->viewport()->width() << "x" << scroll->viewport()->height()
              << ", scroll range " << bar->maximum() << " px, step " << step << " px, " << posts
              << " posts" << (textOnly ? ", text only" : "") << ", " << senders << " sender"
              << (senders == 1 ? "" : "s") << (openFeed ? ", the Feed" : ", one sender")
              << "\nfeed opened in " << opened << " ms; " << feed->loadedCount()
              << " rows read, " << feed->cardCount() << " cards; memory " << memoryMB()
              << " MB (peak " << peakMemoryMB() << " MB)\n";
    if (bar->maximum() <= 0) {
        std::cerr << "nothing to scroll\n";
        return 1;
    }
    Stats stats;
    const auto frame = [&](int to) {
        counter.rows = 0;
        const int from = bar->value();
        QElapsedTimer t;
        t.start();
        bar->setValue(to);
        // The repaint the move asked for, as the next frame would run it.
        QCoreApplication::sendPostedEvents();
        stats.frames << t.nsecsElapsed() / 1e6;
        stats.painted << counter.rows;
        stats.readThen << feed->loadedCount();
        stats.movedFrom << std::abs(to - from);
    };
    const int decodedBefore = bm::pictureDecodes();
    QElapsedTimer total;
    total.start();
    double memoryAt1000 = -1, peakAt1000 = -1;
    QStringList decodedInPass;
    for (int pass = 0; pass < passes; ++pass) {
        const int decodedAtStart = bm::pictureDecodes();
        for (int v = step; v <= bar->maximum(); v += step) {
            frame(v);
            if (memoryAt1000 < 0 && feed->loadedCount() >= 1000) {
                memoryAt1000 = memoryMB();
                peakAt1000 = peakMemoryMB();
            }
        }
        // The range grows as pages are read: go on until the end is the end.
        for (int last = -1; feed->loadedCount() != last;) {
            last = feed->loadedCount();
            frame(bar->maximum());
            settle(30);
        }
        for (int v = bar->maximum() - step; v >= 0; v -= step)
            frame(v);
        decodedInPass << QString::number(bm::pictureDecodes() - decodedAtStart);
    }
    const double sum = std::accumulate(stats.frames.begin(), stats.frames.end(), 0.0);
    auto rows = stats.painted;
    std::sort(rows.begin(), rows.end());
    const int over16 = int(std::count_if(stats.frames.begin(), stats.frames.end(),
                                         [](double ms) { return ms > 16.7; }));
    const int slowest = int(std::max_element(stats.frames.begin(), stats.frames.end()) -
                            stats.frames.begin());
    int stepFrames = 0; // frames that were one step, not a jump; and the slowest of those
    double slowestStep = 0;
    for (int i = 0; i < stats.frames.size(); ++i)
        if (stats.movedFrom[i] <= step) {
            ++stepFrames;
            slowestStep = std::max(slowestStep, stats.frames[i]);
        }
    std::cout << stats.frames.size() << " frames in " << total.elapsed() << " ms: mean "
              << sum / stats.frames.size() << " ms, median " << stats.at(0.5) << " ms, p90 "
              << stats.at(0.9) << " ms, p99 " << stats.at(0.99) << " ms, max " << stats.at(1.0)
              << " ms; " << over16
              << " frames over 16.7 ms (60 fps); rows repainted per frame, median "
              << rows[rows.size() / 2]
              << "; pictures decoded while scrolling: " << bm::pictureDecodes() - decodedBefore
              << " (per pass: " << decodedInPass.join(", ").toStdString() << ")\n"
              << "slowest frame: " << stats.frames[slowest] << " ms, moving " << stats.movedFrom[slowest]
              << " px with " << stats.readThen[slowest] << " rows read; slowest of the " << stepFrames
              << " one-step frames: " << slowestStep << " ms\n"
              << feed->loadedCount() << " rows read, " << feed->cardCount()
              << " cards; memory " << memoryMB() << " MB (peak " << peakMemoryMB()
              << " MB) at the end"
              << (memoryAt1000 >= 0 ? "; when 1000 were read: " + std::to_string(memoryAt1000) +
                                          " MB (peak " + std::to_string(peakAt1000) + " MB)"
                                    : std::string())
              << "\n";
    return 0;
}
