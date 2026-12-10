#include "searchmodel.h"

#include "boardmodel.h"
#include "markdown.h"
#include "workspace.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlEngine>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include <algorithm>

namespace {

constexpr int kMaxResults = 500;

} // namespace

SearchModel::SearchModel(QObject *parent)
    : QAbstractListModel(parent)
{
    // Typing and edits to the open project re-run the search once things
    // settle, not on every keystroke
    m_timer.setSingleShot(true);
    m_timer.setInterval(150);
    connect(&m_timer, &QTimer::timeout, this, &SearchModel::run);
    m_touchTimer.setSingleShot(true);
    m_touchTimer.setInterval(300);
    connect(&m_touchTimer, &QTimer::timeout, this, [this] {
        m_indexDirty = true;
        index();
        ++m_revision;
        emit revisionChanged();
    });
}

int SearchModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_results.size();
}

QVariant SearchModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_results.size())
        return {};
    const Result &r = m_results.at(index.row());
    switch (role) {
    case ProjectNameRole: return r.projectName;
    case ProjectPathRole: return r.projectPath;
    case NoteIdRole: return r.noteId;
    case TitleRole: return r.title;
    case SnippetRole: return r.snippet;
    case HitsRole: return r.hits;
    case CurrentProjectRole: return r.current;
    default: return {};
    }
}

QHash<int, QByteArray> SearchModel::roleNames() const
{
    return {
        {ProjectNameRole, "projectName"},
        {ProjectPathRole, "projectPath"},
        {NoteIdRole, "noteId"},
        {TitleRole, "title"},
        {SnippetRole, "snippet"},
        {HitsRole, "hits"},
        {CurrentProjectRole, "currentProject"},
    };
}

int SearchModel::projectCount() const
{
    QSet<QString> projects;
    for (const Result &r : m_results)
        projects.insert(r.projectPath);
    return projects.size();
}

void SearchModel::setQuery(const QString &query)
{
    if (m_query == query)
        return;
    m_query = query;
    const QStringList terms = parseTerms(query);
    if (terms != m_terms) {
        m_terms = terms;
        m_folded.clear();
        m_tagTerms.clear();
        for (const QString &term : terms) {
            if (Markdown::isTag(term))
                m_tagTerms << term.mid(1);
            else
                m_folded << Fuzzy::fold(term);
        }
        // Someone searching: notes changed on disk in the meantime count
        if (QDateTime::currentMSecsSinceEpoch() - m_diskScannedAt > 3000)
            m_diskDirty = true;
        m_timer.start();
    }
    emit queryChanged();
}

void SearchModel::refresh()
{
    if (active())
        m_timer.start();
}

// Something changed: the index is rebuilt on its next use, and bindings
// that read revision ask again
void SearchModel::touchDisk()
{
    m_diskDirty = true;
    touch();
}

void SearchModel::touch()
{
    m_indexDirty = true;
    if (active())
        m_timer.start();
    m_touchTimer.start();
}

QStringList SearchModel::parseTerms(const QString &query)
{
    static const QRegularExpression token(QStringLiteral(R"("([^"]*)\"?|(\S+))"));
    QStringList terms;
    for (auto it = token.globalMatch(query); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        const QString term = (m.hasCaptured(1) ? m.captured(1) : m.captured(2)).trimmed();
        if (!term.isEmpty() && !terms.contains(term, Qt::CaseInsensitive))
            terms << term;
    }
    return terms;
}

QString SearchModel::plainText(const QString &markdown)
{
    static const QRegularExpression image(QStringLiteral(R"(!\[([^\]]*)\]\([^)]*\))"));
    static const QRegularExpression link(QStringLiteral(R"(\[([^\]]*)\]\([^)]*\))"));
    static const QRegularExpression marker(QStringLiteral(R"(^\s{0,3}(#{1,6}|>|[-*+]|\d+\.|\|)\s*)"),
                                           QRegularExpression::MultilineOption);
    static const QRegularExpression emphasis(QStringLiteral(R"(\*\*|__|`+|~~|<[^>]+>|\|\s*-+\s*)"));
    static const QRegularExpression space(QStringLiteral(R"(\s+)"));
    QString text = markdown;
    text.replace(image, QStringLiteral("\\1"));
    text.replace(link, QStringLiteral("\\1"));
    text.replace(marker, QString());
    text.replace(emphasis, QStringLiteral(" "));
    text.replace(QLatin1Char('|'), QLatin1Char(' '));
    text.replace(space, QStringLiteral(" "));
    return text.trimmed();
}

QString SearchModel::snippet(const QString &plain, const QStringList &words)
{
    // Longest first, so "deployment" wins over "deploy" where both match
    QStringList sorted = words;
    std::sort(sorted.begin(), sorted.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
    QStringList escaped;
    for (const QString &word : std::as_const(sorted))
        escaped << QRegularExpression::escape(word);
    const QRegularExpression any(escaped.join(QLatin1Char('|')), QRegularExpression::CaseInsensitiveOption);

    const qsizetype first = std::max<qsizetype>(0, plain.indexOf(any));
    qsizetype start = std::max<qsizetype>(0, first - 50);
    if (start > 0) { // begin at a word
        const qsizetype space = plain.indexOf(QLatin1Char(' '), start);
        if (space >= 0 && space < first)
            start = space + 1;
    }
    qsizetype end = std::min<qsizetype>(plain.size(), start + 170);
    if (end < plain.size()) {
        const qsizetype space = plain.lastIndexOf(QLatin1Char(' '), end);
        if (space > first)
            end = space;
    }
    const QString window = plain.mid(start, end - start);

    QString html = start > 0 ? QStringLiteral("…") : QString();
    qsizetype at = 0;
    for (auto it = any.globalMatch(window); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        html += window.mid(at, m.capturedStart() - at).toHtmlEscaped();
        html += QStringLiteral("<b>") + m.captured().toHtmlEscaped() + QStringLiteral("</b>");
        at = m.capturedEnd();
    }
    html += window.mid(at).toHtmlEscaped();
    if (end < plain.size())
        html += QStringLiteral("…");
    return html;
}

bool SearchModel::match(const QString &title, const Fuzzy::Index &index, const QStringList &tags, int *score,
                        QStringList *words) const
{
    int total = 0;
    // #tags have to be there, as they are
    for (const QString &tag : m_tagTerms) {
        if (!Markdown::hasTag(tags, tag))
            return false;
        total += 100;
        for (const QString &t : tags) {
            if (Markdown::hasTag({t}, tag))
                words->append(QLatin1Char('#') + t);
        }
    }
    const Fuzzy::Index titleIndex = Fuzzy::index(title);
    for (const QString &term : m_folded) {
        const Fuzzy::Match found = Fuzzy::match(term, index, words);
        if (found == Fuzzy::Match::None)
            return false;
        // Exact beats typo; each occurrence and a match in the title count
        // on top
        total += found == Fuzzy::Match::Exact ? 100 + int(index.folded.count(term)) : 40;
        const Fuzzy::Match inTitle = Fuzzy::match(term, titleIndex);
        total += inTitle == Fuzzy::Match::Exact ? 1000 : inTitle == Fuzzy::Match::Typo ? 500 : 0;
    }
    *score = total;
    return true;
}

// The open project and the project list come from the app's own
// singletons; edits to either re-run the search.
void SearchModel::connectSources()
{
    if (m_board && m_workspace)
        return;
    QQmlEngine *engine = qmlEngine(this);
    if (!engine)
        return;
    m_board = engine->singletonInstance<BoardModel *>("Cache", "Board");
    m_workspace = engine->singletonInstance<Workspace *>("Cache", "Workspace");
    if (m_board) {
        connect(m_board, &QAbstractItemModel::dataChanged, this,
                [this](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
                    // Only text matters; moving notes around doesn't
                    if (roles.isEmpty() || roles.contains(BoardModel::TextRole) || roles.contains(BoardModel::TaskRole))
                        touch();
                });
        connect(m_board, &QAbstractItemModel::rowsInserted, this, &SearchModel::touch);
        connect(m_board, &QAbstractItemModel::rowsRemoved, this, &SearchModel::touch);
        // Another project: the one open before is on disk now
        connect(m_board, &QAbstractItemModel::modelReset, this, &SearchModel::touchDisk);
    }
    if (m_workspace) {
        connect(m_workspace, &Workspace::rootPathChanged, this, &SearchModel::touchDisk);
        connect(m_workspace, &QAbstractItemModel::modelReset, this, &SearchModel::touchDisk);
    }
}

void SearchModel::CachedNote::setText(const QString &t)
{
    text = t;
    title = BoardModel::titleForText(t);
    tasks = Markdown::tasks(t);
    linkTargets.clear();
    tags = t.contains(QLatin1Char('#')) ? Markdown::tags(t) : QStringList();
    if (t.contains(QLatin1String("[[")))
        for (const Markdown::WikiLink &link : Markdown::wikiLinks(t))
            linkTargets << link.target;
    indexed = false;
}

const Fuzzy::Index &SearchModel::CachedNote::fuzzy() const
{
    if (!indexed) {
        index = Fuzzy::index(text);
        indexed = true;
    }
    return index;
}

// The notes of the projects that aren't open, from disk; unchanged files
// come from the cache
void SearchModel::scanDisk()
{
    m_diskDirty = false;
    m_diskScannedAt = QDateTime::currentMSecsSinceEpoch();
    m_disk.clear();
    if (!m_workspace)
        return;
    m_diskOpenPath = m_board ? QDir(m_board->projectPath()).absolutePath() : QString();
    QSet<QString> seen;
    const QFileInfoList projects = QDir(m_workspace->rootPath())
                                       .entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &project : projects) {
        if (project.fileName().startsWith(QLatin1Char('.')))
            continue;
        DiskProject dp{project.fileName(), project.absoluteFilePath(), {}};
        const QHash<QString, QString> &noteTasks = noteTasksOn(dp.path);
        if (dp.path != m_diskOpenPath) {
            const QFileInfoList notes = QDir(QDir(dp.path).filePath(QStringLiteral("notes")))
                                            .entryInfoList({QStringLiteral("*.md")}, QDir::Files);
            for (const QFileInfo &note : notes) {
                const QString file = note.absoluteFilePath();
                seen.insert(file);
                CachedNote &cached = m_cache[file];
                if (cached.modified != note.lastModified() || cached.title.isEmpty()) {
                    QFile f(file);
                    cached.setText(f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString());
                    cached.modified = note.lastModified();
                }
                dp.entries.append({dp.name, dp.path, note.completeBaseName(), false, nullptr,
                                   noteTasks.value(note.completeBaseName())});
            }
        }
        m_disk.append(dp);
    }
    for (auto it = m_cache.begin(); it != m_cache.end();)
        it = seen.contains(it.key()) ? std::next(it) : m_cache.erase(it);
    // Only now that the cache is done growing and shrinking: where each
    // entry's note is
    for (DiskProject &dp : m_disk) {
        for (Entry &e : dp.entries)
            e.note = &m_cache[QDir(QDir(dp.path).filePath(QStringLiteral("notes"))).filePath(e.id + QStringLiteral(".md"))];
    }
}

// Every note of every project, the open project's from memory. After an
// edit only the open project is looked at again; the disk when another
// project was opened, the workspace changed, or half a minute passed
// (files may have changed underneath).
const QList<SearchModel::Entry> &SearchModel::index()
{
    connectSources();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QString open = m_board ? QDir(m_board->projectPath()).absolutePath() : QString();
    const bool stale = now - m_diskScannedAt > 30000;
    if (!m_indexDirty && !m_diskDirty && !stale)
        return m_entries;
    if (m_diskDirty || stale || open != m_diskOpenPath)
        scanDisk();
    m_indexDirty = false;
    ++m_generation;

    // The open project, from the board
    QList<Entry> openEntries;
    if (m_board) {
        QSet<QString> live;
        for (const BoardItem &it : m_board->items()) {
            if (it.type != QLatin1String("note"))
                continue;
            live.insert(it.id);
            CachedNote &cached = m_openCache[it.id];
            if (cached.text != it.text || cached.title.isEmpty())
                cached.setText(it.text);
        }
        for (auto it = m_openCache.begin(); it != m_openCache.end();)
            it = live.contains(it.key()) ? std::next(it) : m_openCache.erase(it);
        const QString name = QFileInfo(open).fileName();
        for (const BoardItem &it : m_board->items()) {
            if (it.type == QLatin1String("note"))
                openEntries.append({name, open, it.id, true, &m_openCache[it.id], it.task});
        }
    }

    m_entries.clear();
    m_backlinks.clear();
    m_byTitle.clear();
    for (const DiskProject &dp : std::as_const(m_disk)) {
        if (dp.path == open)
            m_entries += openEntries;
        else
            m_entries += dp.entries;
    }
    for (int i = 0; i < m_entries.size(); ++i)
        m_byTitle[m_entries.at(i).note->title.toLower()].append(i);

    // Who links to whom
    for (int i = 0; i < m_entries.size(); ++i) {
        const Entry &e = m_entries.at(i);
        QSet<int> targets;
        for (const QString &linkTarget : e.note->linkTargets) {
            const int target = resolve(linkTarget, e.projectPath);
            if (target >= 0 && target != i && !targets.contains(target)) {
                targets.insert(target);
                const Entry &t = m_entries.at(target);
                m_backlinks[t.projectPath + QLatin1Char('\n') + t.id].append(i);
            }
        }
    }
    return m_entries;
}

const QList<SearchModel::Entry> &SearchModel::currentIndex()
{
    return m_generation > 0 ? m_entries : index();
}

int SearchModel::resolve(const QString &target, const QString &fromProject, QString *heading)
{
    // [[Note#Heading]]: the note, unless one is called that in full
    const int whole = resolveTitle(target, fromProject);
    const qsizetype hash = target.indexOf(QLatin1Char('#'));
    if (whole >= 0 || hash <= 0)
        return whole;
    const int note = resolveTitle(target.left(hash), fromProject);
    if (note >= 0 && heading)
        *heading = target.mid(hash + 1).trimmed();
    return note;
}

int SearchModel::resolveTitle(const QString &target, const QString &fromProject)
{
    QString project;
    QString title = target.trimmed();
    const qsizetype slash = title.indexOf(QLatin1Char('/'));
    if (slash > 0) {
        const QString maybe = title.left(slash).trimmed();
        for (const Entry &e : std::as_const(m_entries)) {
            if (e.projectName.compare(maybe, Qt::CaseInsensitive) == 0) {
                project = e.projectPath;
                title = title.mid(slash + 1).trimmed();
                break;
            }
        }
    }
    int elsewhere = -1;
    for (const int i : m_byTitle.value(title.toLower())) {
        const Entry &e = m_entries.at(i);
        if (e.note->title.compare(title, Qt::CaseInsensitive) != 0)
            continue;
        if (!project.isEmpty()) {
            if (e.projectPath == project)
                return i;
            continue;
        }
        if (e.projectPath == fromProject)
            return i;
        if (elsewhere < 0)
            elsewhere = i;
    }
    return project.isEmpty() ? elsewhere : -1;
}

QVariantMap SearchModel::findNote(const QString &target)
{
    currentIndex();
    const QString open = m_board ? QDir(m_board->projectPath()).absolutePath() : QString();
    QString heading;
    const int i = resolve(target, open, &heading);
    if (i < 0)
        return {{QStringLiteral("found"), false}, {QStringLiteral("title"), target}};
    const Entry &e = m_entries.at(i);
    // Under a heading: just that part, as long as the note has it
    const QString part = heading.isEmpty() ? QString() : Markdown::section(e.note->text, heading);
    return {
        {QStringLiteral("found"), true},
        {QStringLiteral("projectPath"), e.projectPath},
        {QStringLiteral("projectName"), e.projectName},
        {QStringLiteral("noteId"), e.id},
        {QStringLiteral("title"), heading.isEmpty() ? e.note->title : e.note->title + QStringLiteral(" › ") + heading},
        {QStringLiteral("heading"), heading},
        {QStringLiteral("headingFound"), heading.isEmpty() || !part.isEmpty()},
        {QStringLiteral("text"), part.isEmpty() ? e.note->text : part},
        {QStringLiteral("current"), e.current},
    };
}

QVariantList SearchModel::suggestNotes(const QString &prefix, int limit)
{
    index();
    // [[Note#…: the note's headings
    const qsizetype hash = prefix.indexOf(QLatin1Char('#'));
    if (hash > 0) {
        const QString base = prefix.left(hash);
        const int note = resolveTitle(base, m_board ? QDir(m_board->projectPath()).absolutePath() : QString());
        if (note < 0)
            return {};
        const QString wanted = Fuzzy::fold(prefix.mid(hash + 1).trimmed());
        QVariantList list;
        for (const QString &heading : Markdown::headings(m_entries.at(note).note->text)) {
            if (list.size() >= limit)
                break;
            if (!wanted.isEmpty() && !Fuzzy::fold(heading).contains(wanted))
                continue;
            list.append(QVariantMap{
                {QStringLiteral("title"), m_entries.at(note).note->title + QStringLiteral(" › ") + heading},
                {QStringLiteral("current"), true},
                {QStringLiteral("insert"), base + QLatin1Char('#') + heading},
            });
        }
        return list;
    }
    const QString wanted = Fuzzy::fold(prefix.trimmed());
    struct Hit {
        int entry;
        int rank;
    };
    QList<Hit> hits;
    for (int i = 0; i < m_entries.size(); ++i) {
        const QString title = Fuzzy::fold(m_entries.at(i).note->title);
        int rank = -1;
        if (wanted.isEmpty())
            rank = 2;
        else if (title.startsWith(wanted))
            rank = 0;
        else if (title.contains(wanted))
            rank = 1;
        else if (wanted.size() >= 4 && Fuzzy::match(wanted, Fuzzy::index(m_entries.at(i).note->title)) != Fuzzy::Match::None)
            rank = 2;
        if (rank >= 0)
            hits.append({i, rank * 2 + (m_entries.at(i).current ? 0 : 1)});
    }
    std::stable_sort(hits.begin(), hits.end(), [&](const Hit &a, const Hit &b) {
        if (a.rank != b.rank)
            return a.rank < b.rank;
        return m_entries.at(a.entry).note->title.compare(m_entries.at(b.entry).note->title, Qt::CaseInsensitive) < 0;
    });
    QVariantList list;
    for (const Hit &hit : std::as_const(hits)) {
        if (list.size() >= limit)
            break;
        const Entry &e = m_entries.at(hit.entry);
        list.append(QVariantMap{
            {QStringLiteral("title"), e.note->title},
            {QStringLiteral("projectName"), e.projectName},
            {QStringLiteral("projectPath"), e.projectPath},
            {QStringLiteral("current"), e.current},
            {QStringLiteral("insert"), e.current ? e.note->title : e.projectName + QLatin1Char('/') + e.note->title},
        });
    }
    return list;
}

QVariantList SearchModel::backlinks(const QString &projectPath, const QString &noteId)
{
    index();
    QVariantList list;
    const QString path = QDir(projectPath).absolutePath();
    for (int i : m_backlinks.value(path + QLatin1Char('\n') + noteId)) {
        const Entry &e = m_entries.at(i);
        // Where it says so: each line with a link here, the link in bold
        const QStringList lines = e.note->text.split(QLatin1Char('\n'));
        QStringList context;
        int first = -1;
        int lastLine = -1;
        for (const Markdown::WikiLink &link : Markdown::wikiLinks(e.note->text)) {
            if (link.line == lastLine || context.size() >= 3)
                continue;
            const int target = resolve(link.target, e.projectPath);
            if (target < 0 || m_entries.at(target).projectPath != path || m_entries.at(target).id != noteId)
                continue;
            lastLine = link.line;
            if (first < 0)
                first = link.line;
            // The link as its text, marked so it can be told apart once
            // the line is plain text
            static const QRegularExpression wiki(QStringLiteral(R"(!?\[\[([^\[\]|]+)(?:\|([^\[\]]*))?\]\])"));
            QString line = lines.value(link.line);
            line.replace(wiki, QStringLiteral("\x01\\2\x02\x03\\1\x04"));
            static const QRegularExpression shown(QStringLiteral("\x01([^\x02]*)\x02\x03([^\x04]*)\x04"));
            QString marked;
            qsizetype at = 0;
            for (auto m = shown.globalMatch(line); m.hasNext();) {
                const QRegularExpressionMatch match = m.next();
                marked += line.mid(at, match.capturedStart() - at);
                marked += QStringLiteral("\x01") + (match.captured(1).trimmed().isEmpty() ? match.captured(2).trimmed()
                                                                                          : match.captured(1).trimmed())
                          + QStringLiteral("\x02");
                at = match.capturedEnd();
            }
            marked += line.mid(at);
            QString html = plainText(marked).toHtmlEscaped();
            html.replace(QLatin1Char('\x01'), QStringLiteral("<b>")).replace(QLatin1Char('\x02'), QStringLiteral("</b>"));
            if (html.size() > 400)
                html = html.left(400) + QStringLiteral("…");
            if (!html.trimmed().isEmpty())
                context << html;
        }
        list.append(QVariantMap{
            {QStringLiteral("projectPath"), e.projectPath},
            {QStringLiteral("projectName"), e.projectName},
            {QStringLiteral("noteId"), e.id},
            {QStringLiteral("title"), e.note->title},
            {QStringLiteral("current"), e.current},
            {QStringLiteral("context"), context},
            {QStringLiteral("line"), first},
        });
    }
    // This project's first, then by title
    std::stable_sort(list.begin(), list.end(), [](const QVariant &a, const QVariant &b) {
        const QVariantMap ma = a.toMap(), mb = b.toMap();
        if (ma.value(QStringLiteral("current")).toBool() != mb.value(QStringLiteral("current")).toBool())
            return ma.value(QStringLiteral("current")).toBool();
        return ma.value(QStringLiteral("title")).toString().compare(mb.value(QStringLiteral("title")).toString(),
                                                                    Qt::CaseInsensitive) < 0;
    });
    return list;
}

int SearchModel::backlinkCount(const QString &projectPath, const QString &noteId)
{
    currentIndex();
    return int(m_backlinks.value(QDir(projectPath).absolutePath() + QLatin1Char('\n') + noteId).size());
}

const QHash<QString, QString> &SearchModel::noteTasksOn(const QString &projectPath)
{
    const QFileInfo canvas(QDir(projectPath).filePath(QStringLiteral("canvas.json")));
    CanvasTasks &cached = m_canvasTasks[projectPath];
    if (cached.modified != canvas.lastModified()) {
        cached.modified = canvas.lastModified();
        cached.taskOf.clear();
        QFile f(canvas.absoluteFilePath());
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonArray items = QJsonDocument::fromJson(f.readAll()).object().value(QStringLiteral("items")).toArray();
            for (const QJsonValue &v : items) {
                const QJsonObject o = v.toObject();
                const QString task = o.value(QStringLiteral("task")).toString();
                if (task == QLatin1String("open") || task == QLatin1String("done"))
                    cached.taskOf.insert(o.value(QStringLiteral("id")).toString(), task);
            }
        }
    }
    return cached.taskOf;
}

QVariantList SearchModel::tasks()
{
    currentIndex();
    // The same list for every binding that asks before the next change
    if (m_tasksGeneration == m_generation)
        return m_tasks;
    QList<Entry> entries = m_entries;
    std::stable_sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        if (a.current != b.current)
            return a.current;
        return a.projectName.compare(b.projectName, Qt::CaseInsensitive) < 0;
    });
    QVariantList list;
    const auto add = [&list](const Entry &e, int task, const QString &text, bool done) {
        const QDate due = Markdown::dueDate(text);
        list.append(QVariantMap{
            {QStringLiteral("projectName"), e.projectName},
            {QStringLiteral("projectPath"), e.projectPath},
            {QStringLiteral("noteId"), e.id},
            {QStringLiteral("noteTitle"), e.note->title},
            {QStringLiteral("task"), task},
            {QStringLiteral("text"), plainText(due.isValid() ? Markdown::withoutDueDate(text) : text)},
            {QStringLiteral("due"), due.isValid() ? due.toString(Qt::ISODate) : QString()},
            {QStringLiteral("done"), done},
            {QStringLiteral("current"), e.current},
        });
    };
    for (const Entry &e : std::as_const(entries)) {
        if (!e.noteTask.isEmpty())
            add(e, -1, e.note->title, e.noteTask == QLatin1String("done"));
        const QList<Markdown::Task> &tasks = e.note->tasks;
        for (int n = 0; n < tasks.size(); ++n)
            add(e, n, tasks.at(n).text, tasks.at(n).done);
    }
    m_tasks = list;
    m_tasksGeneration = m_generation;
    return list;
}

QVariantList SearchModel::tags()
{
    currentIndex();
    if (m_tagsGeneration == m_generation)
        return m_tags;
    QHash<QString, int> counts; // lower case -> notes
    QHash<QString, QString> shown;
    for (const Entry &e : std::as_const(m_entries)) {
        for (const QString &tag : e.note->tags) {
            const QString key = tag.toLower();
            ++counts[key];
            if (!shown.contains(key))
                shown.insert(key, tag);
        }
    }
    QStringList keys = counts.keys();
    std::sort(keys.begin(), keys.end(), [&](const QString &a, const QString &b) {
        if (counts.value(a) != counts.value(b))
            return counts.value(a) > counts.value(b);
        return a < b;
    });
    QVariantList list;
    for (const QString &key : std::as_const(keys))
        list.append(QVariantMap{{QStringLiteral("tag"), shown.value(key)}, {QStringLiteral("count"), counts.value(key)}});
    m_tags = list;
    m_tagsGeneration = m_generation;
    return list;
}

QVariantList SearchModel::notesTagged(const QStringList &tags, const QString &text, int limit)
{
    index();
    QVariantList list;
    QList<const Entry *> found;
    for (const Entry &e : std::as_const(m_entries)) {
        bool all = true;
        for (const QString &tag : tags)
            all = all && Markdown::hasTag(e.note->tags, tag.startsWith(QLatin1Char('#')) ? tag.mid(1) : tag);
        if (all && (text.isEmpty() || e.note->title.contains(text, Qt::CaseInsensitive)))
            found << &e;
    }
    std::stable_sort(found.begin(), found.end(), [](const Entry *a, const Entry *b) {
        if (a->current != b->current)
            return a->current;
        return a->note->title.compare(b->note->title, Qt::CaseInsensitive) < 0;
    });
    for (const Entry *e : std::as_const(found)) {
        if (list.size() >= limit)
            break;
        list.append(QVariantMap{
            {QStringLiteral("title"), e->note->title},
            {QStringLiteral("projectName"), e->projectName},
            {QStringLiteral("projectPath"), e->projectPath},
            {QStringLiteral("noteId"), e->id},
            {QStringLiteral("current"), e->current},
            {QStringLiteral("insert"), e->current ? e->note->title : e->projectName + QLatin1Char('/') + e->note->title},
        });
    }
    return list;
}

void SearchModel::toggleTask(const QString &projectPath, const QString &noteId, int task)
{
    connectSources();
    if (m_board && QDir(m_board->projectPath()).absolutePath() == QDir(projectPath).absolutePath()) {
        const int row = m_board->indexOf(noteId);
        if (task < 0)
            m_board->setNoteTask(row, m_board->get(row).value(QStringLiteral("task")).toString() == QLatin1String("done")
                                          ? QStringLiteral("open") : QStringLiteral("done"));
        else
            m_board->toggleTask(row, task);
        return;
    }
    if (task < 0) { // a note of a project that isn't open: its canvas.json
        const QString path = QDir(projectPath).filePath(QStringLiteral("canvas.json"));
        QFile in(path);
        if (!in.open(QIODevice::ReadOnly))
            return;
        QJsonObject root = QJsonDocument::fromJson(in.readAll()).object();
        in.close();
        QJsonArray items = root.value(QStringLiteral("items")).toArray();
        bool changed = false;
        for (qsizetype i = 0; i < items.size(); ++i) {
            QJsonObject o = items.at(i).toObject();
            if (o.value(QStringLiteral("id")).toString() != noteId || !o.contains(QStringLiteral("task")))
                continue;
            o.insert(QStringLiteral("task"), o.value(QStringLiteral("task")).toString() == QLatin1String("done")
                                                 ? QStringLiteral("open") : QStringLiteral("done"));
            items[i] = o;
            changed = true;
        }
        if (!changed)
            return;
        root.insert(QStringLiteral("items"), items);
        QSaveFile out(path);
        if (out.open(QIODevice::WriteOnly)) {
            out.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
            out.commit();
        }
        touchDisk();
        return;
    }
    // A note of a project that isn't open: change its file
    const QString file = QDir(QDir(projectPath).filePath(QStringLiteral("notes"))).filePath(noteId + QStringLiteral(".md"));
    QFile in(file);
    if (!in.open(QIODevice::ReadOnly))
        return;
    const QString before = QString::fromUtf8(in.readAll());
    in.close();
    const QString after = Markdown::toggleTask(before, task);
    if (after == before)
        return;
    QSaveFile out(file);
    if (out.open(QIODevice::WriteOnly)) {
        out.write(after.toUtf8());
        out.commit();
    }
    touch();
}

void SearchModel::run()
{
    QList<Result> results;
    if (active()) {
        QStringList highlight;
        for (const Entry &e : index()) {
            const CachedNote &note = *e.note;
            int score = 0;
            QStringList words;
            if (!match(note.title, note.fuzzy(), note.tags, &score, &words))
                continue;
            words.removeDuplicates();
            for (const QString &word : std::as_const(words)) {
                if (highlight.size() < 300 && !highlight.contains(word))
                    highlight << word;
            }
            QString plain = plainText(note.text);
            const QString plainTitle = plainText(note.title);
            if (plain.startsWith(plainTitle))
                plain = plain.mid(plainTitle.size()).trimmed();
            results.append({e.projectName, e.projectPath, e.id, note.title, snippet(plain, words), score, e.current});
        }
        std::stable_sort(results.begin(), results.end(), [](const Result &a, const Result &b) {
            if (a.current != b.current)
                return a.current;
            if (a.projectPath != b.projectPath)
                return a.projectName.compare(b.projectName, Qt::CaseInsensitive) < 0;
            if (a.hits != b.hits)
                return a.hits > b.hits;
            return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
        });
        if (results.size() > kMaxResults)
            results.resize(kMaxResults);
        m_highlight = highlight;
    } else {
        m_highlight.clear();
    }

    beginResetModel();
    m_results = std::move(results);
    endResetModel();
    emit resultsChanged();
}
