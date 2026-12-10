#pragma once

#include <QDate>
#include <QList>
#include <QString>
#include <QStringList>

// What the app reads out of a note's Markdown beyond what QTextDocument
// renders: task lists, [[wiki links]] and fenced code. Plain functions,
// so the tests can use them on their own.
namespace Markdown {

// "- [ ] buy milk" and "1. [x] done": the task lists of GitHub Markdown.
// Lines inside fenced code don't count.
struct Task {
    int line = 0;   // 0-based line of the note
    bool done = false;
    int indent = 0; // leading spaces
    QString text;
    QDate due;      // "@2026-12-15" in its text; invalid if none
};
QList<Task> tasks(const QString &markdown);
// The note with its n-th task (0-based) ticked or unticked
QString toggleTask(const QString &markdown, int n);

// [[Target]], [[Target|shown text]] and ![[Target]] (an embed: the note
// shows a preview of the target). Target may be "Project/Title".
struct WikiLink {
    QString target;
    QString alias;
    int line = 0;
    bool embed = false;      // written with "!"
    bool standalone = false; // alone on its line
};
QList<WikiLink> wikiLinks(const QString &markdown);

// The headings of a note, outside code, as written ("Next steps")
QStringList headings(const QString &markdown);
// What lies under `heading` (any case): its line and what follows, up to
// the next heading of the same or a higher level. Empty when there is no
// such heading. [[Note#Heading]] shows this.
QString section(const QString &markdown, const QString &heading);
// Turns the link on `line` into an embed or back into a plain link
QString setEmbed(const QString &markdown, int line, bool embed);
// [[links]] as Markdown links to note:<target>, for rendering; left alone
// in code
QString linkify(const QString &markdown);
// [[links]] as just their text, for the clipboard
QString unlinkify(const QString &markdown);

// #tags: a # and a letter (or _), then letters, digits, _, - and /, the
// last for tags under others (#project/cache). Not in code, links or web
// addresses, nor after a letter (page#part) or another # (## heading).
// Each once, as first written.
QStringList tags(const QString &markdown);
// Whether `tags` has `tag` (any case), or one under it: #project/cache is
// also a #project
bool hasTag(const QStringList &tags, const QString &tag);
// Whether `word` is a #tag as a whole ("#release"; not "#1" or "#")
bool isTag(const QString &word);
// The #tags as links to tag:<tag>, for rendering
QString linkTags(const QString &markdown);

// When a task is due: "@2026-12-15" in its text. Invalid if it has none.
QDate dueDate(const QString &text);
// The text without its due date, for showing it apart
QString withoutDueDate(const QString &text);

// Formulas in a line of prose: $x^2$, and $$x^2$$ shown large. Not in
// `code`, nor \$ or amounts ("$5 and $10"): the opening $ is followed by
// something other than a space, the closing one follows something other
// than a space and no digit comes after it.
struct MathSpan {
    qsizetype start = 0;  // of the opening $
    qsizetype length = 0; // with the $s
    QString tex;
    bool display = false; // $$...$$
};
QList<MathSpan> mathSpans(const QString &line);

// ```language ... ``` blocks
struct Fence {
    int startLine = 0; // the opening ``` line
    int endLine = 0;   // the closing one, or the last line if unclosed
    QString language;
    QString code;
};
QList<Fence> fences(const QString &markdown);

// Cells copied from a spreadsheet (tab-separated, one row per line), or a
// CSV file's text, as a Markdown table with the first row as its header.
// Empty when the text isn't such a grid: at least two rows of at least two
// cells, every row the same width.
QString tableFromCells(const QString &text, QChar separator = QLatin1Char('\t'));

// A single http(s) URL and nothing else, as one is when copied or dragged
// from a browser's address bar
bool isWebUrl(const QString &text);
// The issue a tracker's address names: KEY-123 from Jira's /browse/KEY-123
// or a board's ?selectedIssue=KEY-123; empty for any other address
QString issueKey(const QString &url);

// [text](url), the brackets in the text made safe
QString link(const QString &text, const QString &url);

// A note's Markdown as Jira's wiki markup, for an issue's description or
// a comment: headings, lists, quotes, tables, code, links and emphasis.
// Pictures on the web stay; those of the project become their name, as
// they can't go along.
QString toJiraWiki(const QString &markdown);

} // namespace Markdown
