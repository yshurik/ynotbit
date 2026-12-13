#include "quoting.h"
#include <QRegularExpression>
#include <QStringList>

namespace bm {
bool isPyBitmessageSeparator(const QString &line) {
    const auto trimmed = line.trimmed();
    return trimmed.size() == 54 && trimmed.count('-') == 54;
}
int quoteLevel(const QString &line, int *markerLength) {
    int level = 0, i = 0, end = 0;
    while (i < line.size()) {
        if (line[i] == '>') {
            ++level;
            end = ++i;
        } else if (line[i] == ' ' && level > 0 && i + 1 < line.size() && line[i + 1] == '>') {
            ++i; // "> > x": a space between markers
        } else {
            break;
        }
    }
    if (level > 0 && end < line.size() && line[end] == ' ')
        ++end;
    if (markerLength)
        *markerLength = end;
    return level;
}
QString withoutQuoteMarkers(const QString &body) {
    auto lines = body.split('\n');
    for (auto &line : lines) {
        int length = 0;
        if (quoteLevel(line, &length))
            line = line.mid(length);
    }
    return lines.join('\n');
}
bool hasQuoting(const QString &body) {
    for (const auto &line : body.split('\n'))
        if (quoteLevel(line) > 0 || isPyBitmessageSeparator(line))
            return true;
    return false;
}
QString normalizeQuotes(const QString &body) {
    const auto lines = body.split('\n');
    QStringList out;
    int depth = 0;
    for (const auto &line : lines) {
        if (isPyBitmessageSeparator(line)) {
            // The blank lines PyBitmessage leaves above the separator belong
            // to neither letter.
            const auto blank = [](const QString &line) {
                int length = 0;
                quoteLevel(line, &length);
                return line.mid(length).trimmed().isEmpty();
            };
            while (!out.isEmpty() && blank(out.last()))
                out.removeLast();
            ++depth;
            continue;
        }
        if (depth == 0) {
            out << line;
        } else {
            const QString markers(depth, '>');
            out << (line.isEmpty() ? markers
                    : quoteLevel(line) > 0 ? markers + line
                                           : markers + ' ' + line);
        }
    }
    return out.join('\n');
}
QString quoteForReply(const QString &body, const QString &attribution) {
    auto lines = normalizeQuotes(body).split('\n');
    // Drop the sender's own signature: from a "-- " line, or ynotbit's one-line
    // signature, at the letter's own level up to where quoted history resumes.
    // What ynotbit writes after it stays: the pictures and files the letter
    // carries, defined at its end ("[img1]: data:...").
    static const QRegularExpression carried("^ {0,3}\\[[^\\]\\n]+\\]:[ \\t]*<?data:",
                                            QRegularExpression::CaseInsensitiveOption);
    for (int i = 0; i < lines.size(); ++i) {
        if (quoteLevel(lines[i]) == 0 &&
            (lines[i] == "-- " || lines[i] == "--" || lines[i] == kSignature)) {
            int end = i;
            QStringList kept;
            for (; end < lines.size() && quoteLevel(lines[end]) == 0; ++end)
                if (carried.match(lines[end]).hasMatch())
                    kept << lines[end];
            lines.erase(lines.begin() + i, lines.begin() + end);
            if (!kept.isEmpty() && i > 0 && !lines[i - 1].trimmed().isEmpty())
                kept.prepend(QString());
            for (int k = 0; k < kept.size(); ++k)
                lines.insert(i + k, kept[k]);
            break;
        }
    }
    while (!lines.isEmpty() && lines.first().trimmed().isEmpty())
        lines.removeFirst();
    while (!lines.isEmpty() && lines.last().trimmed().isEmpty())
        lines.removeLast();
    QStringList out{attribution};
    for (const auto &line : lines)
        out << (line.trimmed().isEmpty() ? QString(">")
                : quoteLevel(line) > 0   ? '>' + line
                                         : "> " + line);
    return out.join('\n');
}
} // namespace bm
