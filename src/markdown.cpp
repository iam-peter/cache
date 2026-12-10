#include "markdown.h"

#include <QRegularExpression>
#include <QUrl>

#include <functional>

namespace Markdown {

namespace {

const QRegularExpression kTask(QStringLiteral(R"(^(\s*)(?:[-*+]|\d+[.)])\s+\[( |x|X)\]\s+(.*)$)"));
const QRegularExpression kWiki(QStringLiteral(R"((!?)\[\[([^\[\]|]+)(?:\|([^\[\]]*))?\]\])"));
const QRegularExpression kFenceOpen(QStringLiteral(R"(^\s{0,3}(```+|~~~+)\s*([^`\s]*)?.*$)"));
const QRegularExpression kTag(QStringLiteral(R"((?<![\w#&/\\])#([\p{L}_][\p{L}\p{N}_/-]*))"),
                              QRegularExpression::UseUnicodePropertiesOption);
// What #words in it are no tags: code, links, [[links]], HTML, addresses
const QRegularExpression kNoTags(QStringLiteral(R"(`[^`]*`?|!?\[[^\]]*\]\([^)]*\)|\[\[[^\]]*\]\]|<[^>]*>|\b[a-z][a-z0-9+.-]*://\S+)"),
                                 QRegularExpression::CaseInsensitiveOption);
const QRegularExpression kDue(QStringLiteral(R"((?<![\w@.])@(\d{4}-\d{2}-\d{2})(?![\w-]))"));

struct TagAt {
    qsizetype start = 0;  // of the #
    qsizetype length = 0; // with the #
    QString tag;          // without it
};

// The #tags of one line of prose
QList<TagAt> tagsOfLine(const QString &line)
{
    QList<TagAt> found;
    if (!line.contains(QLatin1Char('#')))
        return found;
    QString masked = line;
    for (auto it = kNoTags.globalMatch(line); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        masked.replace(m.capturedStart(), m.capturedLength(), QString(m.capturedLength(), QLatin1Char(' ')));
    }
    for (auto it = kTag.globalMatch(masked); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        QString tag = m.captured(1);
        while (tag.endsWith(QLatin1Char('/')) || tag.endsWith(QLatin1Char('-')))
            tag.chop(1);
        if (!tag.isEmpty())
            found.append({m.capturedStart(), tag.size() + 1, tag});
    }
    return found;
}

// Runs f(lineIndex, line) for each line outside fenced code
template<typename F>
void forProseLines(const QStringList &lines, F f)
{
    QString fence;
    for (int i = 0; i < lines.size(); ++i) {
        const QString trimmed = lines.at(i).trimmed();
        if (fence.isEmpty()) {
            const QRegularExpressionMatch m = kFenceOpen.match(lines.at(i));
            if (m.hasMatch()) {
                fence = m.captured(1);
                continue;
            }
            f(i, lines.at(i));
        } else if (trimmed.startsWith(fence) && trimmed.count(fence.at(0)) == trimmed.size()) {
            fence.clear();
        }
    }
}

// Replaces wiki links outside `inline code` on one line
template<typename F>
QString replaceLinks(const QString &line, F replacement)
{
    QString out;
    qsizetype at = 0;
    bool inCode = false;
    QString plain;
    const auto flush = [&] {
        qsizetype pos = 0;
        for (auto it = kWiki.globalMatch(plain); it.hasNext();) {
            const QRegularExpressionMatch m = it.next();
            out += plain.mid(pos, m.capturedStart() - pos);
            out += replacement(m);
            pos = m.capturedEnd();
        }
        out += plain.mid(pos);
        plain.clear();
    };
    for (; at < line.size(); ++at) {
        const QChar c = line.at(at);
        if (c == QLatin1Char('`')) {
            if (!inCode)
                flush();
            inCode = !inCode;
            out += c;
            continue;
        }
        if (inCode)
            out += c;
        else
            plain += c;
    }
    flush();
    return out;
}

QString transform(const QString &markdown, const std::function<QString(const QRegularExpressionMatch &)> &f)
{
    QStringList lines = markdown.split(QLatin1Char('\n'));
    forProseLines(lines, [&](int i, const QString &line) {
        if (line.contains(QLatin1String("[[")))
            lines[i] = replaceLinks(line, f);
    });
    return lines.join(QLatin1Char('\n'));
}

} // namespace

QList<Task> tasks(const QString &markdown)
{
    QList<Task> result;
    forProseLines(markdown.split(QLatin1Char('\n')), [&](int i, const QString &line) {
        const QRegularExpressionMatch m = kTask.match(line);
        if (m.hasMatch())
            result.append({i, m.captured(2) != QLatin1String(" "), int(m.captured(1).size()), m.captured(3),
                           dueDate(m.captured(3))});
    });
    return result;
}

QString toggleTask(const QString &markdown, int n)
{
    const QList<Task> all = tasks(markdown);
    if (n < 0 || n >= all.size())
        return markdown;
    QStringList lines = markdown.split(QLatin1Char('\n'));
    QString &line = lines[all.at(n).line];
    const qsizetype box = line.indexOf(QLatin1Char('['));
    if (box >= 0 && box + 2 < line.size())
        line[box + 1] = all.at(n).done ? QLatin1Char(' ') : QLatin1Char('x');
    return lines.join(QLatin1Char('\n'));
}

QList<WikiLink> wikiLinks(const QString &markdown)
{
    QList<WikiLink> result;
    forProseLines(markdown.split(QLatin1Char('\n')), [&](int i, const QString &line) {
        if (!line.contains(QLatin1String("[[")))
            return;
        replaceLinks(line, [&](const QRegularExpressionMatch &m) {
            WikiLink link;
            link.embed = !m.captured(1).isEmpty();
            link.target = m.captured(2).trimmed();
            link.alias = m.captured(3).trimmed();
            link.line = i;
            link.standalone = line.trimmed() == m.captured();
            result.append(link);
            return m.captured();
        });
    });
    return result;
}

namespace {

const QRegularExpression kHeading(QStringLiteral(R"(^(#{1,6})\s+(.*?)\s*#*\s*$)"));

} // namespace

QStringList headings(const QString &markdown)
{
    QStringList result;
    forProseLines(markdown.split(QLatin1Char('\n')), [&](int, const QString &line) {
        const QRegularExpressionMatch m = kHeading.match(line);
        if (m.hasMatch() && !m.captured(2).isEmpty())
            result << m.captured(2);
    });
    return result;
}

QString section(const QString &markdown, const QString &heading)
{
    const QStringList lines = markdown.split(QLatin1Char('\n'));
    const QString wanted = heading.trimmed();
    int first = -1, level = 0, end = int(lines.size());
    forProseLines(lines, [&](int i, const QString &line) {
        if (end < lines.size())
            return;
        const QRegularExpressionMatch m = kHeading.match(line);
        if (!m.hasMatch())
            return;
        const int depth = int(m.captured(1).size());
        if (first < 0) {
            if (m.captured(2).compare(wanted, Qt::CaseInsensitive) == 0) {
                first = i;
                level = depth;
            }
        } else if (depth <= level) {
            end = i;
        }
    });
    if (first < 0)
        return {};
    return lines.mid(first, end - first).join(QLatin1Char('\n')).trimmed();
}

QString setEmbed(const QString &markdown, int line, bool embed)
{
    QStringList lines = markdown.split(QLatin1Char('\n'));
    if (line < 0 || line >= lines.size())
        return markdown;
    QString &text = lines[line];
    const qsizetype at = text.indexOf(QLatin1String("[["));
    if (at < 0)
        return markdown;
    const bool isEmbed = at > 0 && text.at(at - 1) == QLatin1Char('!');
    if (embed && !isEmbed)
        text.insert(at, QLatin1Char('!'));
    else if (!embed && isEmbed)
        text.remove(at - 1, 1);
    return lines.join(QLatin1Char('\n'));
}

QString linkify(const QString &markdown)
{
    return transform(markdown, [](const QRegularExpressionMatch &m) {
        const QString target = m.captured(2).trimmed();
        QString shown = m.captured(3).trimmed();
        if (shown.isEmpty())
            shown = target;
        shown.replace(QLatin1Char('['), QLatin1Char('(')).replace(QLatin1Char(']'), QLatin1Char(')'));
        return QStringLiteral("[%1](note:%2)").arg(shown, QString::fromUtf8(QUrl::toPercentEncoding(target, "/")));
    });
}

QString unlinkify(const QString &markdown)
{
    return transform(markdown, [](const QRegularExpressionMatch &m) {
        const QString shown = m.captured(3).trimmed();
        return shown.isEmpty() ? m.captured(2).trimmed() : shown;
    });
}

QStringList tags(const QString &markdown)
{
    QStringList result;
    forProseLines(markdown.split(QLatin1Char('\n')), [&](int, const QString &line) {
        for (const TagAt &t : tagsOfLine(line)) {
            if (!result.contains(t.tag, Qt::CaseInsensitive))
                result << t.tag;
        }
    });
    return result;
}

bool hasTag(const QStringList &tags, const QString &tag)
{
    for (const QString &t : tags) {
        if (t.compare(tag, Qt::CaseInsensitive) == 0
            || (t.size() > tag.size() && t.at(tag.size()) == QLatin1Char('/')
                && t.startsWith(tag, Qt::CaseInsensitive)))
            return true;
    }
    return false;
}

bool isTag(const QString &word)
{
    const QList<TagAt> found = tagsOfLine(word);
    return found.size() == 1 && found.first().start == 0 && found.first().length == word.size();
}

QString linkTags(const QString &markdown)
{
    QStringList lines = markdown.split(QLatin1Char('\n'));
    forProseLines(lines, [&](int i, const QString &line) {
        const QList<TagAt> found = tagsOfLine(line);
        if (found.isEmpty())
            return;
        QString out = line;
        for (auto t = found.crbegin(); t != found.crend(); ++t) {
            out.replace(t->start, t->length,
                        QStringLiteral("[#%1](tag:%2)")
                            .arg(t->tag, QString::fromUtf8(QUrl::toPercentEncoding(t->tag, "/"))));
        }
        lines[i] = out;
    });
    return lines.join(QLatin1Char('\n'));
}

QList<MathSpan> mathSpans(const QString &line)
{
    QList<MathSpan> spans;
    if (!line.contains(QLatin1Char('$')))
        return spans;
    const qsizetype n = line.size();
    qsizetype i = 0;
    while (i < n) {
        const QChar c = line.at(i);
        if (c == QLatin1Char('\\')) { // \$ and the like
            i += 2;
            continue;
        }
        if (c == QLatin1Char('`')) { // code: to its end
            qsizetype ticks = 0;
            while (i + ticks < n && line.at(i + ticks) == QLatin1Char('`'))
                ++ticks;
            const qsizetype close = line.indexOf(QString(ticks, QLatin1Char('`')), i + ticks);
            i = close < 0 ? i + ticks : close + ticks;
            continue;
        }
        if (c != QLatin1Char('$')) {
            ++i;
            continue;
        }
        const bool display = i + 1 < n && line.at(i + 1) == QLatin1Char('$');
        const qsizetype open = display ? 2 : 1;
        const qsizetype from = i + open;
        if (from >= n || line.at(from).isSpace() || line.at(from) == QLatin1Char('$')) {
            i += open;
            continue;
        }
        // Its closing $ (or $$)
        qsizetype j = from;
        qsizetype found = -1;
        while (j < n) {
            if (line.at(j) == QLatin1Char('\\')) {
                j += 2;
                continue;
            }
            if (line.at(j) == QLatin1Char('$')) {
                if (display) {
                    if (j + 1 < n && line.at(j + 1) == QLatin1Char('$')) {
                        found = j;
                        break;
                    }
                } else if (!line.at(j - 1).isSpace() && !(j + 1 < n && line.at(j + 1).isDigit())) {
                    found = j;
                    break;
                } else {
                    break; // "$5 and $10": an amount, not a formula
                }
            }
            ++j;
        }
        if (found < 0) {
            i = from;
            continue;
        }
        spans.append({i, found + open - i, line.mid(from, found - from), display});
        i = found + open;
    }
    return spans;
}

QDate dueDate(const QString &text)
{
    const QRegularExpressionMatch m = kDue.match(text);
    return m.hasMatch() ? QDate::fromString(m.captured(1), Qt::ISODate) : QDate();
}

QString withoutDueDate(const QString &text)
{
    QString out = text;
    out.remove(kDue);
    return out.simplified();
}

QList<Fence> fences(const QString &markdown)
{
    QList<Fence> result;
    const QStringList lines = markdown.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        const QRegularExpressionMatch m = kFenceOpen.match(lines.at(i));
        if (!m.hasMatch())
            continue;
        const QString marker = m.captured(1);
        Fence fence;
        fence.startLine = i;
        fence.language = m.captured(2).trimmed().toLower();
        QStringList code;
        int j = i + 1;
        for (; j < lines.size(); ++j) {
            const QString trimmed = lines.at(j).trimmed();
            if (trimmed.startsWith(marker) && trimmed.count(marker.at(0)) == trimmed.size())
                break;
            code << lines.at(j);
        }
        fence.endLine = std::min<int>(j, int(lines.size()) - 1);
        fence.code = code.join(QLatin1Char('\n'));
        result.append(fence);
        i = j;
    }
    return result;
}

namespace {

// One line of CSV into its cells: quotes may hold separators and "" quotes
QStringList splitCsv(const QString &line, QChar separator)
{
    QStringList cells;
    QString cell;
    bool quoted = false;
    for (qsizetype i = 0; i < line.size(); ++i) {
        const QChar c = line.at(i);
        if (quoted) {
            if (c == QLatin1Char('"') && i + 1 < line.size() && line.at(i + 1) == QLatin1Char('"')) {
                cell += c;
                ++i;
            } else if (c == QLatin1Char('"')) {
                quoted = false;
            } else {
                cell += c;
            }
        } else if (c == QLatin1Char('"') && cell.trimmed().isEmpty()) {
            quoted = true;
            cell.clear();
        } else if (c == separator) {
            cells << cell;
            cell.clear();
        } else {
            cell += c;
        }
    }
    cells << cell;
    return cells;
}

} // namespace

QString tableFromCells(const QString &text, QChar separator)
{
    QStringList lines = text.split(QLatin1Char('\n'));
    for (QString &line : lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
    }
    while (!lines.isEmpty() && lines.last().trimmed().isEmpty())
        lines.removeLast();
    if (lines.size() < 2 || lines.size() > 500)
        return {};
    QList<QStringList> rows;
    for (const QString &line : std::as_const(lines)) {
        const QStringList cells = separator == QLatin1Char('\t') ? line.split(separator) : splitCsv(line, separator);
        if (cells.size() < 2 || (!rows.isEmpty() && cells.size() != rows.first().size()))
            return {};
        rows << cells;
    }
    const auto row = [](const QStringList &cells) {
        QStringList safe;
        for (QString c : cells)
            safe << c.trimmed().replace(QLatin1Char('|'), QStringLiteral("\\|"));
        return QStringLiteral("| ") + safe.join(QStringLiteral(" | ")) + QStringLiteral(" |");
    };
    QStringList out{row(rows.first())};
    out << QStringLiteral("|") + QStringList(rows.first().size(), QStringLiteral("---")).join(QLatin1Char('|'))
               + QStringLiteral("|");
    for (qsizetype i = 1; i < rows.size(); ++i)
        out << row(rows.at(i));
    return out.join(QLatin1Char('\n'));
}

QString issueKey(const QString &url)
{
    static const QRegularExpression issue(
        QStringLiteral(R"((?:/browse/|[?&]selectedIssue=)([A-Z][A-Z0-9_]*-\d+)\b)"));
    const QRegularExpressionMatch m = issue.match(url);
    return m.hasMatch() ? m.captured(1) : QString();
}

bool isWebUrl(const QString &text)
{
    const QString t = text.trimmed();
    if (t.contains(QLatin1Char(' ')) || t.contains(QLatin1Char('\n')))
        return false;
    const QUrl url(t, QUrl::StrictMode);
    return url.isValid() && (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https"))
           && !url.host().isEmpty();
}

QString link(const QString &text, const QString &url)
{
    QString shown = text.simplified();
    shown.replace(QLatin1Char('['), QLatin1Char('(')).replace(QLatin1Char(']'), QLatin1Char(')'));
    QString target = url;
    target.replace(QLatin1Char(' '), QStringLiteral("%20")).replace(QLatin1Char(')'), QStringLiteral("%29"));
    return QStringLiteral("[%1](%2)").arg(shown.isEmpty() ? url : shown, target);
}

namespace {

// One line's inline Markdown as Jira's: outside `code`, which is {{code}}
QString jiraInline(const QString &text)
{
    static const QRegularExpression image(QStringLiteral(R"(!\[([^\]]*)\]\(([^)\s]+)(?:\s+"[^"]*")?\))"));
    static const QRegularExpression link(QStringLiteral(R"(\[([^\]]+)\]\(([^)\s]+)(?:\s+"[^"]*")?\))"));
    static const QRegularExpression strong(QStringLiteral(R"((\*\*|__)(?=\S)(.+?)(?<=\S)\1)"));
    static const QRegularExpression em(QStringLiteral(R"((?<![\w*])\*(?=\S)([^*]+?)(?<=\S)\*(?![\w*]))"));
    static const QRegularExpression strike(QStringLiteral(R"(~~(?=\S)(.+?)(?<=\S)~~)"));
    const QStringList parts = text.split(QLatin1Char('`'));
    QString out;
    for (qsizetype i = 0; i < parts.size(); ++i) {
        QString part = parts.at(i);
        if (i % 2 == 1 && i + 1 < parts.size()) {
            out += QStringLiteral("{{") + part + QStringLiteral("}}");
            continue;
        }
        if (i % 2 == 1)
            out += QLatin1Char('`'); // an unclosed one, as it was
        // Pictures on the web show; those in the project can't go along
        QString done;
        qsizetype from = 0;
        auto it = image.globalMatch(part);
        while (it.hasNext()) {
            const auto m = it.next();
            done += part.mid(from, m.capturedStart() - from);
            const QString src = m.captured(2);
            done += src.startsWith(QLatin1String("http")) ? QStringLiteral("!%1!").arg(src)
                                                          : QStringLiteral("(%1)").arg(m.captured(1).isEmpty()
                                                                                           ? src.section(QLatin1Char('/'), -1)
                                                                                           : m.captured(1));
            from = m.capturedEnd();
        }
        part = done + part.mid(from);
        part.replace(link, QStringLiteral("[\\1|\\2]"));
        // Bold as a mark first, so its stars aren't taken for italics
        part.replace(strong, QStringLiteral("\x01\\2\x01"));
        part.replace(em, QStringLiteral("_\\1_"));
        part.replace(QLatin1Char('\x01'), QLatin1Char('*'));
        part.replace(strike, QStringLiteral("-\\1-"));
        out += part;
    }
    return out;
}

} // namespace

QString toJiraWiki(const QString &markdown)
{
    static const QRegularExpression heading(QStringLiteral(R"(^(#{1,6})\s+(.*?)\s*#*\s*$)"));
    static const QRegularExpression bullet(QStringLiteral(R"(^(\s*)[-*+]\s+(?:\[([ xX])\]\s+)?(.*)$)"));
    static const QRegularExpression numbered(QStringLiteral(R"(^(\s*)\d+[.)]\s+(.*)$)"));
    static const QRegularExpression quote(QStringLiteral(R"(^>\s?(.*)$)"));
    static const QRegularExpression rule(QStringLiteral(R"(^\s*([-*_])(\s*\1){2,}\s*$)"));
    static const QRegularExpression separator(QStringLiteral(R"(^\s*\|?\s*:?-{3,}:?\s*(\|\s*:?-{3,}:?\s*)*\|?\s*$)"));
    const QStringList lines = unlinkify(markdown).split(QLatin1Char('\n'));
    QStringList out;
    bool inFence = false;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QString &line = lines.at(i);
        const QString trimmed = line.trimmed();
        if (trimmed.startsWith(QLatin1String("```"))) {
            const QString language = trimmed.mid(3).trimmed();
            out << (inFence || language.isEmpty() ? QStringLiteral("{code}") : QStringLiteral("{code:%1}").arg(language));
            inFence = !inFence;
            continue;
        }
        if (inFence) {
            out << line;
            continue;
        }
        // Tables: the header's cells as ||these||, the line under it gone
        if (trimmed.startsWith(QLatin1Char('|'))) {
            if (separator.match(trimmed).hasMatch())
                continue;
            QStringList cells = trimmed.mid(1).split(QLatin1Char('|'));
            if (!cells.isEmpty() && cells.last().trimmed().isEmpty())
                cells.removeLast();
            const bool header = i + 1 < lines.size() && separator.match(lines.at(i + 1).trimmed()).hasMatch();
            const QString bar = header ? QStringLiteral("||") : QStringLiteral("|");
            QString row = bar;
            for (const QString &cell : std::as_const(cells))
                row += jiraInline(cell.trimmed()) + bar;
            out << row;
            continue;
        }
        if (rule.match(line).hasMatch()) {
            out << QStringLiteral("----");
            continue;
        }
        if (const auto m = heading.match(line); m.hasMatch()) {
            out << QStringLiteral("h%1. %2").arg(m.captured(1).size()).arg(jiraInline(m.captured(2)));
            continue;
        }
        if (const auto m = bullet.match(line); m.hasMatch()) {
            const int depth = int(m.captured(1).size()) / 2 + 1;
            const QString box = m.captured(2).isEmpty() ? QString()
                              : m.captured(2) == QLatin1String(" ") ? QStringLiteral("☐ ") : QStringLiteral("☑ ");
            out << QString(depth, QLatin1Char('*')) + QLatin1Char(' ') + box + jiraInline(m.captured(3));
            continue;
        }
        if (const auto m = numbered.match(line); m.hasMatch()) {
            const int depth = int(m.captured(1).size()) / 2 + 1;
            out << QString(depth, QLatin1Char('#')) + QLatin1Char(' ') + jiraInline(m.captured(2));
            continue;
        }
        if (const auto m = quote.match(line); m.hasMatch()) {
            out << QStringLiteral("bq. ") + jiraInline(m.captured(1));
            continue;
        }
        out << jiraInline(line);
    }
    return out.join(QLatin1Char('\n')).trimmed();
}

} // namespace Markdown
