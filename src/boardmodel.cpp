#include "boardmodel.h"

#include "highlight.h"
#include "markdown.h"
#include "mathrender.h"
#include "mermaid.h"

#include <QBuffer>
#include <QClipboard>
#include <QRegularExpression>
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMimeData>
#include <QPointer>
#include <QSaveFile>
#include <QStandardPaths>
#include <QSvgGenerator>
#include <QPainter>
#include <QSet>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextImageFormat>
#include <QTextList>
#include <QUuid>

#include <functional>

#include <algorithm>
#include <cmath>

namespace {

const QStringList kImageExt = {"png", "jpg", "jpeg", "gif", "webp", "bmp", "svg", "tif", "tiff"};
const QStringList kVideoExt = {"mp4", "webm", "mkv", "mov", "avi", "m4v", "ogv"};
// Attached like any file, but played in the note
const QStringList kAudioExt = {"mp3", "wav", "ogg", "oga", "opus", "m4a", "aac", "flac"};
const QStringList kTextExt = {"md", "markdown", "txt", "text"};
constexpr int kUndoLimit = 200;
// A line holding only ![name](target): embedded media
const QRegularExpression kMediaLine(QStringLiteral(R"(^\s*!\[([^\]]*)\]\(([^)\s]+)\)\s*$)"));
// ![name](video) anywhere in the text
const QRegularExpression kVideoImage(QStringLiteral(R"(!\[([^\]]*)\]\(([^)\s]+\.(?:mp4|webm|mkv|mov|avi|m4v|ogv))\))"),
                                     QRegularExpression::CaseInsensitiveOption);

constexpr double kMaxMediaSide = 720.0;

QString newId()
{
    return QUuid::createUuid().toString(QUuid::Id128).left(12);
}

QString timestamp()
{
    return QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss"));
}

bool differs(double a, double b)
{
    return std::abs(a - b) > 0.01;
}

QByteArray fileHash(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha1);
    hash.addData(&file);
    return hash.result();
}

bool sameContent(const QString &a, const QString &b)
{
    const QFileInfo fa(a), fb(b);
    return fa.isFile() && fb.isFile() && fa.size() == fb.size() && fileHash(a) == fileHash(b);
}

} // namespace

BoardModel::BoardModel(QObject *parent)
    : QAbstractListModel(parent)
{
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(700);
    m_writer.setMaxThreadCount(1);
    connect(&m_saveTimer, &QTimer::timeout, this, &BoardModel::saveInBackground);
    // Another program's save often comes as several changes (a temporary
    // file, a rename): looked at once they have settled
    m_diskTimer.setSingleShot(true);
    m_diskTimer.setInterval(300);
    connect(&m_diskTimer, &QTimer::timeout, this, &BoardModel::checkDisk);
    m_watcher = new QFileSystemWatcher(this);
    connect(m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_diskTimer.start(); });
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_diskTimer.start(); });
    connect(qApp, &QCoreApplication::aboutToQuit, this, &BoardModel::save);
}

BoardModel::~BoardModel()
{
    save();
}

int BoardModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_items.size();
}

QVariant BoardModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || !valid(index.row()))
        return {};
    const BoardItem &it = m_items.at(index.row());
    switch (role) {
    case IdRole: return it.id;
    case TypeRole: return it.type;
    case PosXRole: return it.x;
    case PosYRole: return it.y;
    case WidthRole: return it.w;
    case HeightRole: return it.h;
    case ZRole: return it.z;
    case ColorRole: return it.color;
    case TextRole: return it.text;
    case SourceRole:
        return it.source.isEmpty() ? QUrl() : QUrl::fromLocalFile(absPath(it.source));
    case TitleRole: return titleFor(it);
    case SearchRole: return titleFor(it) + QLatin1Char('\n') + it.text;
    case ShapeRole: return it.shape;
    case PointsRole: {
        QVariantList points;
        points.reserve(it.points.size());
        for (const QPointF &p : it.points)
            points.append(p);
        return points;
    }
    case SizeRole: return it.size;
    case CollapsedRole: return it.collapsed;
    case TaskRole: return it.task;
    case LockedRole: return it.locked;
    case HiddenRole: return m_hidden.contains(it.id);
    case DescendantsRole: return m_descendants.value(it.id);
    case ChildCountRole: return m_childCount.value(it.id);
    case SectionIdRole: return m_sectionOf.value(it.id);
    case SectionTitleRole: {
        const int section = indexOf(m_sectionOf.value(it.id));
        return section >= 0 ? m_items.at(section).text : QString();
    }
    case SectionOrderRole: // a section's own place; for the rest, that of their section
        return it.type == QLatin1String("section") ? m_sectionOrder.value(it.id, -1)
                                                   : m_sectionOrder.value(m_sectionOf.value(it.id), -1);
    case ReadingOrderRole: return m_readingOrder.value(it.id);
    case FieldsRole: return it.fields;
    case CompactRole: return it.compact;
    case SectionDepthRole: return m_sectionDepth.value(it.id);
    default: return {};
    }
}

QHash<int, QByteArray> BoardModel::roleNames() const
{
    return {
        {IdRole, "itemId"},
        {TypeRole, "itemType"},
        {PosXRole, "posX"},
        {PosYRole, "posY"},
        {WidthRole, "itemWidth"},
        {HeightRole, "itemHeight"},
        {ZRole, "itemZ"},
        {ColorRole, "itemColor"},
        {TextRole, "itemText"},
        {SourceRole, "itemSource"},
        {TitleRole, "title"},
        {SearchRole, "searchText"},
        {ShapeRole, "itemShape"},
        {PointsRole, "itemPoints"},
        {SizeRole, "itemSize"},
        {CollapsedRole, "itemCollapsed"},
        {TaskRole, "itemTask"},
        {FieldsRole, "itemFields"},
        {CompactRole, "itemCompact"},
        {SectionDepthRole, "sectionDepth"},
        {LockedRole, "itemLocked"},
        {HiddenRole, "itemHidden"},
        {DescendantsRole, "descendants"},
        {ChildCountRole, "childCount"},
        {SectionIdRole, "sectionId"},
        {SectionTitleRole, "sectionTitle"},
        {SectionOrderRole, "sectionOrder"},
        {ReadingOrderRole, "readingOrder"},
    };
}

QUrl BoardModel::projectUrl() const
{
    return m_projectPath.isEmpty() ? QUrl() : QUrl::fromLocalFile(m_projectPath);
}

QString BoardModel::assetsDir() const
{
    if (m_projectPath.isEmpty())
        return {};
    QDir dir(m_projectPath);
    dir.mkpath(QStringLiteral("assets"));
    return dir.filePath(QStringLiteral("assets"));
}

// ---------------------------------------------------------------------------
// Loading and saving

void BoardModel::load(const QString &projectDir)
{
    save();
    m_projectMediaDirty = true;

    beginResetModel();
    m_items.clear();
    m_links.clear();
    m_undo.clear();
    m_redo.clear();
    m_lastUndoKey.clear();
    m_savedTexts.clear();
    m_dirty = false;
    m_hasView = false;
    m_viewX = m_viewY = 0;
    m_viewZoom = 1;
    m_projectPath = projectDir.isEmpty() ? QString() : QDir(projectDir).absolutePath();

    if (!m_projectPath.isEmpty()) {
        const QDir dir(m_projectPath);
        QFile file(dir.filePath(QStringLiteral("canvas.json")));
        if (file.open(QIODevice::ReadOnly)) {
            const QByteArray bytes = file.readAll();
            rememberWrite(file.fileName(), bytes);
            const QJsonObject root = QJsonDocument::fromJson(bytes).object();
            const QJsonObject view = root.value(QStringLiteral("view")).toObject();
            if (!view.isEmpty()) {
                m_hasView = true;
                m_viewX = view.value(QStringLiteral("x")).toDouble();
                m_viewY = view.value(QStringLiteral("y")).toDouble();
                m_viewZoom = view.value(QStringLiteral("zoom")).toDouble(1.0);
            }
            const QJsonArray items = root.value(QStringLiteral("items")).toArray();
            for (const QJsonValue &value : items) {
                const QJsonObject o = value.toObject();
                BoardItem it = itemFromJson(o);
                if (it.type == QLatin1String("note")) {
                    const QString rel = o.value(QStringLiteral("file"))
                                            .toString(QStringLiteral("notes/%1.md").arg(it.id));
                    QFile md(dir.filePath(rel));
                    if (md.open(QIODevice::ReadOnly))
                        it.text = QString::fromUtf8(md.readAll());
                    m_savedTexts.insert(it.id, it.text);
                } else if (it.type == QLatin1String("image") || it.type == QLatin1String("video")) {
                    // Earlier versions put media on the canvas as cards of
                    // their own; now media lives inside notes
                    it.text = mediaMarkdown(it.source) + QLatin1Char('\n');
                    it.type = QStringLiteral("note");
                    it.source.clear();
                    it.w = std::max(it.w + 32, 200.0);
                    it.h += 32;
                    m_dirty = true;
                }
                m_items.append(it);
            }
            const QJsonArray links = root.value(QStringLiteral("links")).toArray();
            QSet<QString> ids;
            for (const BoardItem &it : std::as_const(m_items))
                ids.insert(it.id);
            for (const QJsonValue &value : links) {
                const BoardLink link = linkFromJson(value.toObject());
                if (ids.contains(link.from) && ids.contains(link.to))
                    m_links.append(link);
            }
        }
        adoptLooseNotes();
    }
    updateDerived();
    endResetModel();
    watchProject();

    emit projectChanged();
    emit countChanged();
    emit undoStateChanged();
    emit linksChanged();
    textsChanged();
    emit viewRestored();
}

// Markdown files dropped into notes/ from outside the app show up on the canvas.
void BoardModel::adoptLooseNotes()
{
    const QDir notes(QDir(m_projectPath).filePath(QStringLiteral("notes")));
    if (!notes.exists())
        return;
    QSet<QString> known;
    for (const BoardItem &it : std::as_const(m_items))
        known.insert(it.id);

    const QRectF bounds = itemsBounds();
    double x = bounds.isEmpty() ? 0 : bounds.right() + 60;
    double y = bounds.isEmpty() ? 0 : bounds.top();
    const QFileInfoList files = notes.entryInfoList({QStringLiteral("*.md")}, QDir::Files, QDir::Name);
    for (const QFileInfo &fi : files) {
        const QString id = fi.completeBaseName();
        if (known.contains(id))
            continue;
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly))
            continue;
        BoardItem it = makeNote(x, y, QString::fromUtf8(f.readAll()));
        it.id = id;
        m_savedTexts.insert(id, it.text);
        m_items.append(it);
        y += it.h + 30;
        m_dirty = true;
    }
    if (m_dirty)
        m_saveTimer.start();
}

void BoardModel::close()
{
    save();
    beginResetModel();
    m_items.clear();
    m_links.clear();
    m_undo.clear();
    m_redo.clear();
    m_savedTexts.clear();
    m_projectPath.clear();
    m_hasView = false;
    watchProject();
    updateDerived();
    endResetModel();
    emit projectChanged();
    emit countChanged();
    emit undoStateChanged();
    emit linksChanged();
    textsChanged();
}

void BoardModel::save()
{
    m_saveTimer.stop();
    m_writer.waitForDone();
    const QList<FileWrite> writes = takeWrites();
    if (!writes.isEmpty() && writeFiles(writes))
        emit saved();
}

void BoardModel::saveInBackground()
{
    m_saveTimer.stop();
    const QList<FileWrite> writes = takeWrites();
    if (writes.isEmpty())
        return;
    const QPointer<BoardModel> self(this);
    m_writer.start([writes, self] {
        const bool ok = writeFiles(writes);
        QMetaObject::invokeMethod(qApp, [self, ok] {
            if (!self)
                return;
            if (ok) {
                emit self->saved();
            } else { // try again, writing every note
                self->m_savedTexts.clear();
                self->markDirty();
            }
        }, Qt::QueuedConnection);
    });
}

bool BoardModel::writeFiles(const QList<FileWrite> &writes)
{
    bool ok = true;
    for (const FileWrite &w : writes) {
        if (w.remove) {
            QFile::remove(w.path);
            continue;
        }
        QDir().mkpath(QFileInfo(w.path).absolutePath());
        QSaveFile file(w.path);
        ok = file.open(QIODevice::WriteOnly) && file.write(w.data) == w.data.size() && file.commit() && ok;
    }
    return ok;
}

QList<BoardModel::FileWrite> BoardModel::takeWrites()
{
    if (!m_dirty || m_projectPath.isEmpty())
        return {};
    QDir dir(m_projectPath);
    m_dirty = false;
    if (!dir.exists()) // project was removed underneath us
        return {};

    QList<FileWrite> writes;
    QSet<QString> liveNotes;
    QJsonArray items;
    for (const BoardItem &it : std::as_const(m_items)) {
        if (it.type == QLatin1String("note")) {
            liveNotes.insert(it.id);
            const auto saved = m_savedTexts.constFind(it.id);
            const QString path = dir.filePath(QStringLiteral("notes/%1.md").arg(it.id));
            if (saved == m_savedTexts.cend() || *saved != it.text || !QFile::exists(path)) {
                writes.append({path, it.text.toUtf8()});
                rememberWrite(path, writes.last().data);
                m_savedTexts.insert(it.id, it.text);
            }
        }
        items.append(toJson(it, false));
    }

    // Notes deleted from the canvas lose their Markdown file. Assets are kept,
    // so undo and duplicates never point at a missing file.
    for (auto i = m_savedTexts.begin(); i != m_savedTexts.end();) {
        if (!liveNotes.contains(i.key())) {
            writes.append({dir.filePath(QStringLiteral("notes/%1.md").arg(i.key())), {}, true});
            i = m_savedTexts.erase(i);
        } else {
            ++i;
        }
    }

    QJsonArray links;
    for (const BoardLink &link : std::as_const(m_links))
        links.append(toJson(link));
    QJsonObject root{
        {QStringLiteral("version"), 2},
        {QStringLiteral("items"), items},
        {QStringLiteral("links"), links},
    };
    if (m_hasView) {
        root.insert(QStringLiteral("view"), QJsonObject{
                                                {QStringLiteral("x"), m_viewX},
                                                {QStringLiteral("y"), m_viewY},
                                                {QStringLiteral("zoom"), m_viewZoom},
                                            });
    }
    writes.append({dir.filePath(QStringLiteral("canvas.json")), QJsonDocument(root).toJson(QJsonDocument::Indented)});
    rememberWrite(writes.last().path, writes.last().data);
    return writes;
}

// ---------------------------------------------------------------------------
// Changes made outside Cache

void BoardModel::rememberWrite(const QString &path, const QByteArray &data)
{
    QList<QByteArray> &recent = m_recentWrites[path];
    recent.append(QCryptographicHash::hash(data, QCryptographicHash::Sha1));
    while (recent.size() > 4)
        recent.removeFirst();
}

bool BoardModel::ownWrite(const QString &path, const QByteArray &data) const
{
    return m_recentWrites.value(path).contains(QCryptographicHash::hash(data, QCryptographicHash::Sha1));
}

void BoardModel::watchProject()
{
    if (!m_watcher->files().isEmpty())
        m_watcher->removePaths(m_watcher->files());
    if (!m_watcher->directories().isEmpty())
        m_watcher->removePaths(m_watcher->directories());
    m_diskStamps.clear();
    if (m_projectPath.isEmpty()) {
        m_recentWrites.clear();
        return;
    }
    const QDir dir(m_projectPath);
    const QString notes = dir.filePath(QStringLiteral("notes"));
    QStringList paths{m_projectPath};
    if (QFileInfo(notes).isDir())
        paths << notes;
    const QString canvas = dir.filePath(QStringLiteral("canvas.json"));
    QList<QFileInfo> files;
    if (QFileInfo::exists(canvas))
        files << QFileInfo(canvas);
    files += QDir(notes).entryInfoList({QStringLiteral("*.md")}, QDir::Files);
    for (const QFileInfo &fi : std::as_const(files)) {
        paths << fi.absoluteFilePath();
        m_diskStamps.insert(fi.absoluteFilePath(), {fi.lastModified(), fi.size()});
    }
    m_watcher->addPaths(paths);
}

void BoardModel::checkDisk()
{
    if (m_projectPath.isEmpty())
        return;
    // Changes of its own still to be written, or being written: their
    // files would look changed, or deleted, from outside. Later.
    if (m_dirty || m_writer.activeThreadCount() > 0) {
        m_diskTimer.start();
        return;
    }
    const QDir dir(m_projectPath);
    if (!dir.exists())
        return;
    const auto changed = [this](const QFileInfo &fi) {
        const auto stamp = m_diskStamps.constFind(fi.absoluteFilePath());
        return stamp == m_diskStamps.cend() || stamp->first != fi.lastModified() || stamp->second != fi.size();
    };
    const auto read = [this](const QFileInfo &fi, QByteArray *bytes) {
        m_diskStamps.insert(fi.absoluteFilePath(), {fi.lastModified(), fi.size()});
        QFile file(fi.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly))
            return false;
        *bytes = file.readAll();
        return true;
    };

    // The canvas brought in from outside (a git pull, say): the project as
    // it is now on disk
    const QFileInfo canvas(dir.filePath(QStringLiteral("canvas.json")));
    QByteArray bytes;
    if (canvas.exists() && changed(canvas) && read(canvas, &bytes) && !ownWrite(canvas.absoluteFilePath(), bytes)
        && !QJsonDocument::fromJson(bytes).isNull()) {
        const double x = m_viewX, y = m_viewY, zoom = m_viewZoom;
        const bool hadView = m_hasView;
        load(m_projectPath);
        // Where one was looking stays
        if (hadView) {
            m_hasView = true;
            m_viewX = x;
            m_viewY = y;
            m_viewZoom = zoom;
            emit viewRestored();
        }
        return;
    }

    QHash<QString, QFileInfo> files; // note id -> its file
    for (const QFileInfo &fi :
         QDir(dir.filePath(QStringLiteral("notes"))).entryInfoList({QStringLiteral("*.md")}, QDir::Files))
        files.insert(fi.completeBaseName(), fi);

    bool undoPushed = false;
    const auto undoStep = [&] {
        if (!undoPushed)
            pushUndo();
        undoPushed = true;
    };
    struct Change {
        QString id;
        QString before;
        QString after;
    };
    QList<Change> changes;
    QStringList removed;
    for (int row = 0; row < m_items.size(); ++row) {
        const BoardItem &it = m_items.at(row);
        if (it.type != QLatin1String("note"))
            continue;
        const auto file = files.constFind(it.id);
        if (file == files.cend()) {
            // Written once and gone now: deleted outside
            if (m_savedTexts.contains(it.id) && !it.locked)
                removed << it.id;
            continue;
        }
        if (!changed(*file) || !read(*file, &bytes) || ownWrite(file->absoluteFilePath(), bytes))
            continue;
        const QString text = QString::fromUtf8(bytes);
        if (text == m_savedTexts.value(it.id) && text == it.text)
            continue;
        m_savedTexts.insert(it.id, text);
        if (text == it.text)
            continue;
        undoStep();
        changes.append({it.id, it.text, text});
        m_items[row].text = text;
        emitRow(row, kTextRoles);
    }

    // Notes put into notes/ from outside: on the canvas, beside the rest
    QSet<QString> known;
    for (const BoardItem &it : std::as_const(m_items))
        known.insert(it.id);
    QList<QFileInfo> added;
    for (auto f = files.cbegin(); f != files.cend(); ++f) {
        if (!known.contains(f.key()) && !m_savedTexts.contains(f.key()))
            added << f.value();
    }
    std::sort(added.begin(), added.end(),
              [](const QFileInfo &a, const QFileInfo &b) { return a.fileName() < b.fileName(); });
    if (!added.isEmpty()) {
        const QRectF bounds = itemsBounds();
        double y = bounds.isEmpty() ? 0 : bounds.top();
        const double x = bounds.isEmpty() ? 0 : bounds.right() + 60;
        for (const QFileInfo &fi : std::as_const(added)) {
            if (!read(fi, &bytes))
                continue;
            undoStep();
            BoardItem note = makeNote(x, y, QString::fromUtf8(bytes));
            note.id = fi.completeBaseName();
            m_savedTexts.insert(note.id, note.text);
            y += note.h + 30;
            appendItem(note); // canvas.json takes it in
        }
    }

    if (!removed.isEmpty()) {
        undoStep();
        for (const QString &id : std::as_const(removed)) {
            m_savedTexts.remove(id); // nothing left to delete
            const int row = indexOf(id);
            if (row < 0)
                continue;
            beginRemoveRows({}, row, row);
            m_items.removeAt(row);
            endRemoveRows();
        }
        m_links.erase(std::remove_if(m_links.begin(), m_links.end(),
                                     [this](const BoardLink &l) { return indexOf(l.from) < 0 || indexOf(l.to) < 0; }),
                      m_links.end());
        emit countChanged();
        updateDerived();
        emit linksChanged();
        markDirty();
    }
    if (!changes.isEmpty() || !removed.isEmpty())
        textsChanged();
    for (const Change &c : std::as_const(changes))
        emit noteChangedOnDisk(c.id, c.before, c.after);
    if (!removed.isEmpty())
        emit notesRemovedOnDisk(int(removed.size()));

    // Paths replaced by a rename (as most programs save) drop out of the
    // watch: back in, with the files that are new
    QStringList watch;
    const QStringList watched = m_watcher->files() + m_watcher->directories();
    const QString notesDir = dir.filePath(QStringLiteral("notes"));
    if (QFileInfo(notesDir).isDir() && !watched.contains(notesDir))
        watch << notesDir;
    if (canvas.exists() && !watched.contains(canvas.absoluteFilePath()))
        watch << canvas.absoluteFilePath();
    for (const QFileInfo &fi : std::as_const(files)) {
        if (!watched.contains(fi.absoluteFilePath()))
            watch << fi.absoluteFilePath();
    }
    if (!watch.isEmpty())
        m_watcher->addPaths(watch);
}

void BoardModel::markDirty()
{
    m_dirty = true;
    m_saveTimer.start();
}

const QList<int> BoardModel::kTextRoles{TextRole, TitleRole, SearchRole};
const QList<int> BoardModel::kGeometryRoles{PosXRole, PosYRole, WidthRole, HeightRole};

void BoardModel::emitRow(int row, const QList<int> &roles)
{
    if (roles.isEmpty() || roles.contains(TextRole))
        m_projectMediaDirty = true;
    const QModelIndex idx = index(row);
    emit dataChanged(idx, idx, roles);
}

// ---------------------------------------------------------------------------
// Undo

void BoardModel::pushUndo(const QString &coalesceKey)
{
    if (!coalesceKey.isEmpty() && coalesceKey == m_lastUndoKey)
        return;
    m_undo.append(m_state);
    if (m_undo.size() > kUndoLimit)
        m_undo.removeFirst();
    m_redo.clear();
    m_lastUndoKey = coalesceKey;
    emit undoStateChanged();
}

void BoardModel::restore(BoardState state)
{
    beginResetModel();
    m_state = std::move(state);
    updateDerived();
    endResetModel();
    m_lastUndoKey.clear();
    emit countChanged();
    emit undoStateChanged();
    emit linksChanged();
    textsChanged();
    markDirty();
}

void BoardModel::undo()
{
    if (m_undo.isEmpty())
        return;
    m_redo.append(m_state);
    restore(m_undo.takeLast());
}

void BoardModel::redo()
{
    if (m_redo.isEmpty())
        return;
    m_undo.append(m_state);
    restore(m_redo.takeLast());
}

// ---------------------------------------------------------------------------
// Creating items

BoardItem BoardModel::makeNote(double x, double y, const QString &text) const
{
    BoardItem it;
    it.id = newId();
    it.type = QStringLiteral("note");
    it.x = x;
    it.y = y;
    it.w = 340;
    it.text = text;
    it.z = topZ() + 1;
    if (text.isEmpty()) {
        it.h = 200;
    } else {
        // Rough fit: ~42 characters per line at the default width
        int lines = 0;
        for (const QString &line : text.split(QLatin1Char('\n')))
            lines += 1 + line.size() / 42;
        it.h = std::clamp(48.0 + lines * 21.0, 120.0, 520.0);
    }
    return it;
}

int BoardModel::appendItem(const BoardItem &item)
{
    const int row = m_items.size();
    beginInsertRows({}, row, row);
    m_items.append(item);
    endInsertRows();
    emit countChanged();
    updateDerived();
    if (item.type == QLatin1String("note"))
        textsChanged();
    markDirty();
    return row;
}

int BoardModel::addNote(double x, double y, const QString &text, double w, double h)
{
    if (m_projectPath.isEmpty())
        return -1;
    BoardItem note = makeNote(x, y, text);
    if (w > 0 && h > 0) {
        note.w = w;
        note.h = h;
    }
    pushUndo();
    return appendItem(note);
}

// Markdown that embeds a project file: ![name](assets/name.png). Videos use
// the same syntax; the note shows a player for them.
QString BoardModel::mediaMarkdown(const QString &rel)
{
    QString name = QFileInfo(rel).fileName();
    name.replace(QLatin1Char('['), QLatin1Char('(')).replace(QLatin1Char(']'), QLatin1Char(')'));
    return QStringLiteral("![%1](%2)").arg(name, QString::fromUtf8(QUrl::toPercentEncoding(rel, "/")));
}

// Height a piece of media takes up in a note `width` wide
double BoardModel::mediaHeight(const QString &rel, double width) const
{
    if (mediaType(rel) == QLatin1String("video"))
        return width * 9.0 / 16.0 + 12;
    const QSizeF size = displaySize(absPath(rel), QStringLiteral("image"));
    return std::min(size.width(), width) * size.height() / std::max(1.0, size.width()) + 12;
}

QStringList BoardModel::importMedia(const QStringList &paths)
{
    QStringList rels;
    for (const QString &path : paths) {
        const QString abs = toLocalPath(path);
        if (mediaType(abs).isEmpty() || !QFileInfo(abs).isFile())
            continue;
        const QString rel = importAsset(abs);
        if (!rel.isEmpty())
            rels << rel;
    }
    return rels;
}

// A new note holding the media, sized to show it
int BoardModel::placeMediaNote(const QStringList &rels, double cx, double cy)
{
    const QSizeF first = displaySize(absPath(rels.first()), mediaType(rels.first()));
    const double w = std::clamp(first.width() + 32, 300.0, 560.0);
    double h = 32;
    QStringList parts;
    for (const QString &rel : rels) {
        parts << mediaMarkdown(rel);
        h += mediaHeight(rel, w - 32);
    }
    BoardItem it = makeNote(0, 0, parts.join(QStringLiteral("\n\n")) + QLatin1Char('\n'));
    it.w = w;
    it.h = std::clamp(h, 120.0, 900.0);
    it.x = cx - it.w / 2;
    it.y = cy - it.h / 2;
    return appendItem(it);
}

// Adds the media to the end of an existing note, growing it to fit
void BoardModel::appendMediaToNote(int row, const QStringList &rels)
{
    BoardItem &it = m_items[row];
    QStringList parts;
    double grow = 0;
    for (const QString &rel : rels) {
        parts << mediaMarkdown(rel);
        grow += mediaHeight(rel, it.w - 32);
    }
    QString text = it.text;
    while (text.endsWith(QLatin1Char('\n')))
        text.chop(1);
    it.text = (text.isEmpty() ? QString() : text + QStringLiteral("\n\n")) + parts.join(QStringLiteral("\n\n"))
              + QLatin1Char('\n');
    it.h = std::min(it.h + grow, std::max(it.h, 1200.0));
    emitRow(row, kTextRoles + QList<int>{HeightRole});
    updateDerived();
    markDirty();
}

int BoardModel::addMedia(const QVariantList &paths, double cx, double cy, int targetRow)
{
    if (m_projectPath.isEmpty())
        return -1;
    QStringList list;
    for (const QVariant &v : paths)
        list << (v.typeId() == QMetaType::QUrl ? v.toUrl().toString() : v.toString());
    const QStringList rels = importMedia(list);
    if (rels.isEmpty())
        return -1;
    pushUndo();
    if (valid(targetRow)) {
        appendMediaToNote(targetRow, rels);
        return targetRow;
    }
    return placeMediaNote(rels, cx, cy);
}

int BoardModel::addImageData(const QByteArray &data, double cx, double cy, int targetRow)
{
    if (m_projectPath.isEmpty())
        return -1;
    QImage image;
    if (!image.loadFromData(data))
        return -1;
    const QString rel = saveImageAsset(image, QStringLiteral("drop"));
    if (rel.isEmpty())
        return -1;
    pushUndo();
    if (valid(targetRow)) {
        appendMediaToNote(targetRow, {rel});
        return targetRow;
    }
    return placeMediaNote({rel}, cx, cy);
}

int BoardModel::itemAt(double x, double y) const
{
    int found = -1;
    for (int i = 0; i < m_items.size(); ++i) {
        const BoardItem &it = m_items.at(i);
        if (m_hidden.contains(it.id) || !QRectF(it.x, it.y, it.w, it.h).contains(x, y))
            continue;
        // Sections lie under everything else
        const auto depth = [](const BoardItem &b) {
            return b.type == QLatin1String("section") ? qint64(b.z) - (qint64(1) << 40) : qint64(b.z);
        };
        if (found < 0 || depth(it) >= depth(m_items.at(found)))
            found = i;
    }
    return found;
}

// ---------------------------------------------------------------------------
// Editing items

void BoardModel::setGeometry(int row, double x, double y, double w, double h)
{
    if (!valid(row) || m_items.at(row).locked)
        return;
    const BoardItem &cur = m_items.at(row);
    if (!differs(cur.x, x) && !differs(cur.y, y) && !differs(cur.w, w) && !differs(cur.h, h))
        return;
    pushUndo(); // before taking a mutable reference: pushing detaches m_items
    BoardItem &it = m_items[row];
    it.x = x;
    it.y = y;
    it.w = w;
    it.h = h;
    emitRow(row, kGeometryRoles);
    updateDerived();
    markDirty();
}

void BoardModel::setText(int row, const QString &text)
{
    if (!valid(row) || m_items.at(row).text == text)
        return;
    // Consecutive autosaves of one editing session form a single undo step
    pushUndo(QStringLiteral("text:") + m_items.at(row).id);
    m_items[row].text = text;
    emitRow(row, kTextRoles);
    if (m_items.at(row).type == QLatin1String("section"))
        emitAll({SectionTitleRole});
    textsChanged();
    markDirty();
}

void BoardModel::setColor(int row, const QString &color)
{
    if (!valid(row) || m_items.at(row).color == color)
        return;
    pushUndo();
    m_items[row].color = color;
    emitRow(row, {ColorRole});
    markDirty();
}

void BoardModel::raise(int row)
{
    if (!valid(row))
        return;
    const int top = topZ();
    const int z = m_items.at(row).z;
    const bool alone = std::count_if(m_items.cbegin(), m_items.cend(),
                                     [top](const BoardItem &i) { return i.z == top; }) == 1;
    if (z == top && alone)
        return;
    m_items[row].z = top + 1;
    emitRow(row, {ZRole});
    markDirty();
}

void BoardModel::lower(int row)
{
    if (!valid(row))
        return;
    m_items[row].z = bottomZ() - 1;
    emitRow(row, {ZRole});
    markDirty();
}

void BoardModel::remove(int row)
{
    if (!valid(row))
        return;
    removeItems({m_items.at(row).id});
}

int BoardModel::duplicate(int row)
{
    if (!valid(row))
        return -1;
    pushUndo();
    BoardItem copy = m_items.at(row);
    copy.id = newId();
    copy.x += 28;
    copy.y += 28;
    copy.z = topZ() + 1;
    return appendItem(copy);
}

int BoardModel::topZ() const
{
    int z = 0;
    for (const BoardItem &it : m_items)
        z = std::max(z, it.z);
    return z;
}

int BoardModel::bottomZ() const
{
    int z = 0;
    for (const BoardItem &it : m_items)
        z = std::min(z, it.z);
    return z;
}

// ---------------------------------------------------------------------------
// Queries

int BoardModel::indexOf(const QString &id) const
{
    for (int i = 0; i < m_items.size(); ++i) {
        if (m_items.at(i).id == id)
            return i;
    }
    return -1;
}

QVariantMap BoardModel::get(int row) const
{
    if (!valid(row))
        return {};
    const BoardItem &it = m_items.at(row);
    return {
        {QStringLiteral("id"), it.id},
        {QStringLiteral("type"), it.type},
        {QStringLiteral("x"), it.x},
        {QStringLiteral("y"), it.y},
        {QStringLiteral("w"), it.w},
        {QStringLiteral("h"), it.h},
        {QStringLiteral("z"), it.z},
        {QStringLiteral("color"), it.color},
        {QStringLiteral("text"), it.text},
        {QStringLiteral("title"), titleFor(it)},
        {QStringLiteral("shape"), it.shape},
        {QStringLiteral("size"), it.size},
        {QStringLiteral("collapsed"), it.collapsed},
        {QStringLiteral("task"), it.task},
        {QStringLiteral("locked"), it.locked},
        {QStringLiteral("hidden"), m_hidden.contains(it.id)},
        {QStringLiteral("childCount"), m_childCount.value(it.id)},
        {QStringLiteral("fields"), it.fields},
        {QStringLiteral("compact"), it.compact},
        {QStringLiteral("fullH"), it.fullH},
        {QStringLiteral("section"), m_sectionOf.value(it.id)},
    };
}

QRectF BoardModel::itemsBounds() const
{
    QRectF bounds;
    for (const BoardItem &it : m_items)
        bounds = bounds.united(QRectF(it.x, it.y, it.w, it.h));
    return bounds;
}

QString BoardModel::titleFor(const BoardItem &item)
{
    if (item.type == QLatin1String("note"))
        return titleForText(item.text);
    if (item.type == QLatin1String("stroke"))
        return QCoreApplication::translate("BoardModel", "Drawing");
    if (item.type == QLatin1String("link")) {
        const QString host = QUrl(item.text).host();
        return host.isEmpty() ? QCoreApplication::translate("BoardModel", "Link") : host;
    }
    const QString first = item.text.trimmed().section(QLatin1Char('\n'), 0, 0).left(80);
    if (!first.isEmpty())
        return first;
    if (item.type == QLatin1String("section"))
        return QCoreApplication::translate("BoardModel", "Section");
    if (item.type == QLatin1String("shape"))
        return QCoreApplication::translate("BoardModel", "Shape");
    return QCoreApplication::translate("BoardModel", "Text");
}

QString BoardModel::titleForText(const QString &markdown)
{
    const QStringList lines = markdown.split(QLatin1Char('\n'));
    QString media;
    QString table;
    for (QString line : lines) {
        line = line.trimmed();
        while (line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1Char('>')))
            line.remove(0, 1);
        line = line.trimmed();
        if (line.startsWith(QLatin1String("- ")) || line.startsWith(QLatin1String("* ")))
            line = line.mid(2).trimmed();
        if (line.startsWith(QLatin1String("[ ] ")) || line.startsWith(QLatin1String("[x] "))
            || line.startsWith(QLatin1String("[X] ")))
            line = line.mid(4).trimmed(); // a task
        if (line.startsWith(QLatin1String("```")))
            continue; // a code fence
        line.remove(QStringLiteral("**"));
        line.remove(QLatin1Char('`'));
        if (line.startsWith(QLatin1Char('<'))) // raw HTML such as an <img> tag
            continue;
        if (line.startsWith(QLatin1String("!["))) { // embedded media
            if (media.isEmpty())
                media = line.mid(2, line.indexOf(QLatin1Char(']')) - 2);
            continue;
        }
        if (line.startsWith(QLatin1Char('|'))) { // a table: its header, failing all else
            if (table.isEmpty() && !line.contains(QStringLiteral("---"))) {
                QStringList cells = line.split(QLatin1Char('|'));
                for (QString &cell : cells)
                    cell = cell.trimmed();
                cells.removeAll(QString());
                table = cells.join(QStringLiteral(" · "));
            }
            continue;
        }
        // Links read as their text
        static const QRegularExpression link(QStringLiteral(R"(\[([^\]]*)\]\([^)]*\))"));
        line.replace(link, QStringLiteral("\\1"));
        line.remove(QStringLiteral("[["));
        line.remove(QStringLiteral("]]"));
        if (!line.isEmpty())
            return line.left(80);
    }
    if (!media.isEmpty())
        return media;
    return table.isEmpty() ? QCoreApplication::translate("BoardModel", "Untitled note") : table.left(80);
}

// ---------------------------------------------------------------------------
// Clipboard

bool BoardModel::clipboardHasImage() const
{
    const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
    return mime && mime->hasImage();
}

QString BoardModel::saveClipboardImage()
{
    if (m_projectPath.isEmpty())
        return {};
    const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasImage())
        return {};
    const QString rel = saveImageAsset(qvariant_cast<QImage>(mime->imageData()), QStringLiteral("paste"));
    return rel.isEmpty() ? QString() : absPath(rel);
}

QStringList BoardModel::clipboardMediaFiles() const
{
    QStringList files;
    const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasUrls())
        return files;
    const QList<QUrl> urls = mime->urls();
    for (const QUrl &url : urls) {
        if (url.isLocalFile() && !mediaType(url.toLocalFile()).isEmpty())
            files << url.toLocalFile();
    }
    return files;
}

// Rich text with the images inside, for pasting into Teams, mail or an
// office document; Markdown for plain-text editors. A note that is only one
// image also goes as that image, for applications that only take images.
void BoardModel::copyToClipboard(int row) const
{
    if (!valid(row))
        return;
    const BoardItem &it = m_items.at(row);
    auto *mime = new QMimeData;
    mime->setHtml(clipboardHtml(it.text));
    mime->setText(it.text);
    // Pasted back into the app, the Markdown is taken as it is, and on a
    // canvas the note comes back whole: its size and colour too
    mime->setData(QStringLiteral("application/x-cache-markdown"), QByteArray());
    mime->setData(QStringLiteral("application/x-cache-items"),
                  QJsonDocument(QJsonObject{{QStringLiteral("items"), QJsonArray{toJson(it, true)}},
                                            {QStringLiteral("links"), QJsonArray()}})
                      .toJson(QJsonDocument::Compact));

    QStringList images;
    QString rest = it.text;
    for (const QString &line : it.text.split(QLatin1Char('\n'))) {
        const QRegularExpressionMatch match = kMediaLine.match(line);
        if (!match.hasMatch())
            continue;
        const QString local = resolveLocal(match.captured(2));
        if (mediaType(local) == QLatin1String("image"))
            images << local;
        rest.remove(line);
    }
    if (images.size() == 1 && rest.trimmed().isEmpty())
        mime->setImageData(QImage(images.first()));
    QGuiApplication::clipboard()->setMimeData(mime);
}

// ---------------------------------------------------------------------------
// Assets

QString BoardModel::absPath(const QString &rel) const
{
    if (rel.isEmpty() || QDir::isAbsolutePath(rel))
        return rel;
    return QDir(m_projectPath).filePath(rel);
}

QString BoardModel::toLocalPath(const QString &pathOrUrl) const
{
    if (pathOrUrl.startsWith(QLatin1String("file:")))
        return QUrl(pathOrUrl).toLocalFile();
    return absPath(pathOrUrl);
}

QString BoardModel::mediaType(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (kImageExt.contains(suffix))
        return QStringLiteral("image");
    if (kVideoExt.contains(suffix))
        return QStringLiteral("video");
    return {};
}

QString BoardModel::uniqueAssetPath(const QString &base, const QString &extension) const
{
    const QDir dir(m_projectPath);
    QString rel = QStringLiteral("assets/%1.%2").arg(base, extension);
    for (int n = 2; QFileInfo::exists(dir.filePath(rel)); ++n)
        rel = QStringLiteral("assets/%1-%2.%3").arg(base, QString::number(n), extension);
    return rel;
}

// Copies a file into assets/ unless it already lives inside the project.
QString BoardModel::importAsset(const QString &abs)
{
    const QFileInfo fi(abs);
    const QString root = QDir(m_projectPath).absolutePath() + QLatin1Char('/');
    if (fi.absoluteFilePath().startsWith(root))
        return fi.absoluteFilePath().mid(root.size());
    QDir(m_projectPath).mkpath(QStringLiteral("assets"));
    QString base = fi.completeBaseName();
    if (base.isEmpty())
        base = QStringLiteral("file");
    // Adding the same file twice reuses the copy already in assets/
    const QString suffix = fi.suffix().toLower();
    const QDir assets(absPath(QStringLiteral("assets")));
    const QStringList candidates = assets.entryList({base + QLatin1Char('.') + suffix,
                                                     base + QStringLiteral("-*.") + suffix},
                                                    QDir::Files);
    for (const QString &name : candidates) {
        if (sameContent(abs, assets.filePath(name)))
            return QStringLiteral("assets/") + name;
    }
    const QString rel = uniqueAssetPath(base, suffix);
    if (!QFile::copy(abs, absPath(rel)))
        return {};
    return rel;
}

QString BoardModel::saveImageAsset(const QImage &image, const QString &prefix)
{
    if (image.isNull() || m_projectPath.isEmpty())
        return {};
    QDir(m_projectPath).mkpath(QStringLiteral("assets"));
    const QString rel = uniqueAssetPath(prefix + QLatin1Char('-') + timestamp(), QStringLiteral("png"));
    return image.save(absPath(rel), "PNG") ? rel : QString();
}

QSizeF BoardModel::displaySize(const QString &abs, const QString &type) const
{
    QSizeF size(640, 360);
    if (type == QLatin1String("image")) {
        const QSize native = QImageReader(abs).size();
        if (native.isValid()) {
            const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
            size = QSizeF(native) / dpr;
        } else {
            size = QSizeF(400, 300);
        }
    }
    const double scale = std::min(1.0, kMaxMediaSide / std::max(size.width(), size.height()));
    size *= scale;
    return QSizeF(std::max(40.0, size.width()), std::max(30.0, size.height()));
}

bool BoardModel::isMediaFile(const QString &pathOrUrl) const
{
    return !mediaType(toLocalPath(pathOrUrl)).isEmpty();
}

QVariantMap BoardModel::mediaInfo(const QString &pathOrUrl)
{
    const QString abs = toLocalPath(pathOrUrl);
    const QString type = mediaType(abs);
    if (m_projectPath.isEmpty() || type.isEmpty() || !QFileInfo::exists(abs))
        return {};
    const QString rel = importAsset(abs);
    if (rel.isEmpty())
        return {};
    QSizeF size(640, 360);
    if (type == QLatin1String("image")) {
        const QSize native = QImageReader(absPath(rel)).size();
        const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
        size = native.isValid() ? QSizeF(native) / dpr : QSizeF(400, 300);
    }
    return {
        {QStringLiteral("rel"), rel},
        {QStringLiteral("type"), type},
        {QStringLiteral("name"), QFileInfo(rel).fileName()},
        {QStringLiteral("width"), size.width()},
        {QStringLiteral("height"), size.height()},
    };
}

QString BoardModel::resolveLocal(const QString &target) const
{
    const QUrl url(target);
    if (url.isLocalFile())
        return url.toLocalFile();
    if (!url.scheme().isEmpty() && url.scheme().size() > 1) // http: and friends; not C:
        return {};
    return absPath(QUrl::fromPercentEncoding(target.toUtf8()));
}

namespace {

QString bodyOf(const QString &html)
{
    const qsizetype open = html.indexOf(QLatin1String("<body"));
    const qsizetype start = html.indexOf(QLatin1Char('>'), open) + 1;
    const qsizetype end = html.lastIndexOf(QLatin1String("</body>"));
    return open >= 0 && start > 0 && end > start ? html.mid(start, end - start) : html;
}

// Colours for code pasted elsewhere, which is usually light: GitHub's
const QVariantMap &pasteCodeColors()
{
    static const QVariantMap colors{
        {QStringLiteral("keyword"), QColor(0xcf, 0x22, 0x2e)},
        {QStringLiteral("type"), QColor(0x95, 0x38, 0x00)},
        {QStringLiteral("string"), QColor(0x0a, 0x30, 0x69)},
        {QStringLiteral("number"), QColor(0x05, 0x50, 0xae)},
        {QStringLiteral("comment"), QColor(0x6e, 0x77, 0x81)},
        {QStringLiteral("preprocessor"), QColor(0xcf, 0x22, 0x2e)},
        {QStringLiteral("function"), QColor(0x82, 0x50, 0xdf)},
    };
    return colors;
}

const QRegularExpression kWikiLine(QStringLiteral(R"(^\s*(!?)\[\[([^\[\]|]+)(?:\|([^\[\]]*))?\]\]\s*$)"));

} // namespace

// Markdown -> HTML through QTextDocument. On screen images are file URLs
// scaled to maxWidth, tasks are task:<n> links (n counted from firstTask)
// and [[wiki links]] note: links. For the clipboard images are embedded as
// data: URIs, as other applications (Teams, mail) cannot read the
// project's files, and tasks and links are plain text.
QString BoardModel::renderHtml(const QString &markdown, double maxWidth, int pixelSize, const QVariantMap &colors,
                               bool forClipboard, const QStringList &highlight, int firstTask) const
{
    const QColor linkColor = colors.value(QStringLiteral("link")).value<QColor>();
    const QColor mutedColor = colors.value(QStringLiteral("muted")).value<QColor>();
    const QColor highlightColor = colors.value(QStringLiteral("highlight")).value<QColor>();

    // A video can't show inside text: there it is a link that plays it
    QString source = forClipboard ? Markdown::unlinkify(markdown) : Markdown::linkTags(Markdown::linkify(markdown));
    // Qt's Markdown reader drops images without alt text: their file name
    // (not in inline code, which shows what was written)
    static const QRegularExpression unnamed(QStringLiteral(R"((`[^`]*`)|!\[\]\(([^)\s]*?)([^/)\s]+)\))"));
    {
        QString named;
        qsizetype last = 0;
        for (auto m = unnamed.globalMatch(source); m.hasNext();) {
            const QRegularExpressionMatch match = m.next();
            named += source.mid(last, match.capturedStart() - last);
            named += match.capturedLength(1) > 0
                         ? match.captured(1)
                         : QStringLiteral("![%1](%2%1)").arg(match.captured(3), match.captured(2));
            last = match.capturedEnd();
        }
        source = named + source.mid(last);
    }
    source.replace(kVideoImage, QStringLiteral("[▶ \\1](\\2)"));

    // $formulas$: a mark of their own here, a picture once the Markdown is
    // read (it would take their _ and * for emphasis)
    QList<Markdown::MathSpan> formulas;
    if (source.contains(QLatin1Char('$'))) {
        QStringList lines = source.split(QLatin1Char('\n'));
        for (QString &line : lines) {
            const QList<Markdown::MathSpan> spans = Markdown::mathSpans(line);
            for (auto span = spans.crbegin(); span != spans.crend(); ++span) {
                line.replace(span->start, span->length,
                             QChar(0xE000) + QString::number(formulas.size() + (spans.crend() - span) - 1) + QChar(0xE001));
            }
            formulas += spans;
        }
        source = lines.join(QLatin1Char('\n'));
    }

    QTextDocument doc;
    QFont font = QGuiApplication::font();
    font.setPixelSize(pixelSize);
    doc.setDefaultFont(font);
    doc.setMarkdown(source);

    // Task list items: out of their list, a box to tick in front
    int task = firstTask;
    for (QTextBlock block = doc.begin(); block.isValid(); block = block.next()) {
        const QTextBlockFormat::MarkerType marker = block.blockFormat().marker();
        // Qt's Markdown reader leaves the marker on the paragraphs after a
        // task list as well: only items of a list are tasks
        if (marker == QTextBlockFormat::MarkerType::NoMarker || !block.textList())
            continue;
        const bool done = marker == QTextBlockFormat::MarkerType::Checked;
        int indent = block.blockFormat().indent();
        if (QTextList *list = block.textList()) {
            indent = list->format().indent();
            list->remove(block);
        }
        // The format as it is now, out of the list (the old one would put
        // the block back into it)
        QTextBlockFormat format = block.blockFormat();
        format.clearProperty(QTextFormat::ObjectIndex);
        format.setIndent(indent);
        format.setMarker(QTextBlockFormat::MarkerType::NoMarker);
        QTextCursor cursor(block);
        cursor.setBlockFormat(format);
        if (done) { // the text of a done task fades and is struck out
            cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            QTextCharFormat struck;
            struck.setFontStrikeOut(true);
            if (mutedColor.isValid())
                struck.setForeground(mutedColor);
            cursor.mergeCharFormat(struck);
            cursor.clearSelection();
            cursor.movePosition(QTextCursor::StartOfBlock);
        }
        QTextCharFormat box;
        if (!forClipboard) {
            box.setAnchor(true);
            box.setAnchorHref(QStringLiteral("task:%1").arg(task));
            if (linkColor.isValid())
                box.setForeground(done ? linkColor : QColor(colors.value(QStringLiteral("text")).value<QColor>()));
        }
        box.setFontWeight(QFont::Bold);
        cursor.insertText(done ? QStringLiteral("☑") : QStringLiteral("☐"), box);
        cursor.insertText(QStringLiteral(" "), QTextCharFormat());
        ++task;
    }

    if (!formulas.isEmpty()) {
        static const QRegularExpression mark(QStringLiteral("\uE000(\\d+)\uE001"));
        for (QTextCursor found = doc.find(mark); !found.isNull(); found = doc.find(mark, found)) {
            const int n = found.selectedText().mid(1).chopped(1).toInt();
            if (n < 0 || n >= formulas.size())
                continue;
            const InlineMath math = inlineMath(formulas.at(n).tex, formulas.at(n).display, colors, pixelSize);
            if (math.path.isEmpty())
                continue;
            QTextImageFormat image;
            image.setName(QUrl::fromLocalFile(math.path).toString());
            image.setWidth(math.width);
            image.setHeight(math.height);
            image.setProperty(QTextFormat::ImageAltText, formulas.at(n).tex);
            if (math.middle)
                image.setVerticalAlignment(QTextCharFormat::AlignMiddle);
            found.removeSelectedText();
            found.insertImage(image);
        }
    }

    struct Run {
        int position;
        int length;
        QTextCharFormat format;
    };
    QList<Run> runs;
    const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
    for (QTextBlock block = doc.begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            if (!fragment.isValid())
                continue;
            QTextCharFormat format = fragment.charFormat();
            if (format.isAnchor() && !format.isImageFormat()) {
                if (format.anchorHref().startsWith(QLatin1String("task:")))
                    continue;
                if (linkColor.isValid())
                    format.setForeground(linkColor);
                else
                    format.clearForeground(); // the pasting app's link colour
                if (format.anchorHref().startsWith(QLatin1String("note:")))
                    format.setFontUnderline(false);
                // A #tag: a label to click, which finds the notes it is on
                if (format.anchorHref().startsWith(QLatin1String("tag:"))) {
                    format.setFontUnderline(false);
                    if (linkColor.isValid()) {
                        QColor tint = linkColor;
                        tint.setAlphaF(0.12f);
                        format.setBackground(tint);
                    }
                }
                if (forClipboard) {
                    const QString local = resolveLocal(format.anchorHref());
                    if (!local.isEmpty())
                        format.setAnchorHref(QUrl::fromLocalFile(local).toString());
                }
                runs.append({fragment.position(), fragment.length(), format});
                continue;
            }
            if (!format.isImageFormat())
                continue;
            QTextImageFormat image = format.toImageFormat();
            const QString local = resolveLocal(image.name());
            if (local.isEmpty())
                continue; // remote image: leave it alone

            auto cached = m_imageSizes.constFind(local);
            if (cached == m_imageSizes.cend()) {
                const QSize native = QImageReader(local).size();
                cached = m_imageSizes.insert(local, native.isValid() ? QSizeF(native) / dpr : QSizeF());
            }
            const QSizeF native = *cached;
            const double limit = forClipboard ? std::min(maxWidth, 720.0) : maxWidth;
            if (native.width() > 0) {
                const double w = std::min(image.width() > 0 ? image.width() : native.width(), limit);
                image.setWidth(std::round(w));
                image.setHeight(std::round(w * native.height() / native.width()));
            }
            image.setName(forClipboard ? dataUri(local) : QUrl::fromLocalFile(local).toString());
            runs.append({fragment.position(), fragment.length(), image});
        }
    }

    // Paragraph spacing: toHtml() keeps only explicit margins, so give
    // paragraphs and the end of each list some room
    const double gap = pixelSize * 0.55;
    for (QTextBlock block = doc.begin(); block.isValid(); block = block.next()) {
        const QTextBlock next = block.next();
        const bool inList = block.textList() != nullptr;
        const bool listEnds = inList && (!next.isValid() || next.textList() != block.textList());
        const bool taskRun = next.isValid() && !inList && block.blockFormat().indent() > 0
                             && next.blockFormat().indent() > 0;
        if ((inList && !listEnds) || taskRun || QTextCursor(block).currentTable())
            continue;
        QTextBlockFormat format = block.blockFormat();
        if (format.bottomMargin() < gap) {
            format.setBottomMargin(gap);
            QTextCursor(block).setBlockFormat(format);
        }
    }
    for (const Run &run : std::as_const(runs)) {
        QTextCursor cursor(&doc);
        cursor.setPosition(run.position);
        cursor.setPosition(run.position + run.length, QTextCursor::KeepAnchor);
        cursor.setCharFormat(run.format);
    }

    if (!forClipboard)
        decorateDueDates(doc, colors, pixelSize);
    if (!forClipboard && m_linkInfo)
        decorateLinks(doc, colors, pixelSize);

    if (highlightColor.isValid()) {
        QTextCharFormat mark;
        mark.setBackground(highlightColor);
        for (const QString &term : highlight) {
            if (term.isEmpty())
                continue;
            for (QTextCursor found = doc.find(term); !found.isNull(); found = doc.find(term, found))
                found.mergeCharFormat(mark);
        }
    }

    QString html = doc.toHtml();
    // Links to notes and #tags without an underline: toHtml() leaves out
    // "not underlined", and read back an <a> is underlined unless told
    if (!forClipboard) {
        static const QRegularExpression plainAnchor(QStringLiteral(R"((<a href="(?:note|tag):[^"]*")>)"));
        html.replace(plainAnchor, QStringLiteral(R"(\1 style="text-decoration:none">)"));
    }
    // For the clipboard only the body, without Qt's fonts, so the text takes
    // on the look of wherever it is pasted
    return forClipboard ? bodyOf(html) : html;
}

// Web links another service knows: a bare address shows the title (an
// issue's key, a page's name); an issue's summary follows when the link
// shows just its key, and its status in a label
void BoardModel::decorateLinks(QTextDocument &doc, const QVariantMap &colors, int pixelSize) const
{
    struct Anchor {
        int start;
        int end;
        QString href;
        QString text;
        QTextCharFormat format;
    };
    QList<Anchor> anchors;
    for (QTextBlock block = doc.begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            if (!fragment.isValid() || !fragment.charFormat().isAnchor() || fragment.charFormat().isImageFormat())
                continue;
            const QString href = fragment.charFormat().anchorHref();
            // One link in several pieces (part of it bold, say)
            if (!anchors.isEmpty() && anchors.last().href == href && anchors.last().end == fragment.position()) {
                anchors.last().end += fragment.length();
                anchors.last().text += fragment.text();
            } else if (href.startsWith(QLatin1String("http"))) {
                anchors.append({fragment.position(), fragment.position() + fragment.length(), href, fragment.text(),
                                fragment.charFormat()});
            }
        }
    }

    const QColor muted = colors.value(QStringLiteral("muted")).value<QColor>();
    // From the end, so the places before stay where they are
    for (auto a = anchors.crbegin(); a != anchors.crend(); ++a) {
        const QVariantMap info = m_linkInfo(a->href);
        if (info.isEmpty())
            continue;
        const QString title = info.value(QStringLiteral("title")).toString();
        QString text = a->text.trimmed();
        int end = a->end;
        // A bare address: its title instead, still the link
        if (!title.isEmpty() && (text == a->href || QUrl(text) == QUrl(a->href))) {
            QTextCursor bare(&doc);
            bare.setPosition(a->start);
            bare.setPosition(a->end, QTextCursor::KeepAnchor);
            bare.insertText(title, a->format);
            text = title;
            end = a->start + int(title.size());
        }
        QTextCursor cursor(&doc);
        cursor.setPosition(end);
        const QString status = info.value(QStringLiteral("status")).toString();
        // The summary of an issue (a status says it is one); a page's
        // excerpt would be too long in a note
        const QString summary = status.isEmpty() ? QString() : info.value(QStringLiteral("summary")).toString();
        if (!summary.isEmpty() && text == title) {
            QTextCharFormat format;
            if (muted.isValid())
                format.setForeground(muted);
            cursor.insertText(QStringLiteral(" ") + summary, format);
        }
        if (status.isEmpty())
            continue;
        const QString tone = info.value(QStringLiteral("tone")).toString();
        QColor color = colors.value(tone == QLatin1String("done")       ? QStringLiteral("toneDone")
                                    : tone == QLatin1String("progress") ? QStringLiteral("toneProgress")
                                    : tone == QLatin1String("failed")   ? QStringLiteral("toneFailed")
                                                                        : QStringLiteral("toneTodo"))
                           .value<QColor>();
        if (!color.isValid())
            color = muted;
        cursor.insertText(QStringLiteral(" "), QTextCharFormat());
        QTextCharFormat label;
        label.setFontWeight(QFont::DemiBold);
        label.setProperty(QTextFormat::FontPixelSize, std::max(8, int(std::round(pixelSize * 0.8))));
        if (color.isValid()) {
            label.setForeground(color);
            QColor background = color;
            background.setAlphaF(0.16f);
            label.setBackground(background);
        }
        cursor.insertText(QStringLiteral("\u00a0%1\u00a0").arg(status.toUpper()), label);
    }
}

// "@2026-12-15" in a note: the day as a label, in the colour of how near
// it is: past (and not done) red, today amber, later as a plain label
void BoardModel::decorateDueDates(QTextDocument &doc, const QVariantMap &colors, int pixelSize) const
{
    static const QRegularExpression due(QStringLiteral(R"((?<![\w@.])@(\d{4}-\d{2}-\d{2})(?![\w-]))"));
    if (!doc.toPlainText().contains(QLatin1Char('@')))
        return;
    const QDate today = QDate::currentDate();
    const QColor muted = colors.value(QStringLiteral("muted")).value<QColor>();
    for (QTextCursor found = doc.find(due); !found.isNull(); found = doc.find(due, found)) {
        const QTextCharFormat current = found.charFormat();
        if (current.isAnchor() || current.fontFixedPitch()
            || current.fontFamilies().toStringList().join(QLatin1Char(' ')).contains(QLatin1String("Mono")))
            continue; // in a link or code
        const QDate date = QDate::fromString(found.selectedText().mid(1), Qt::ISODate);
        if (!date.isValid())
            continue;
        const bool done = current.fontStrikeOut();
        QColor color = done ? muted
                       : date < today  ? colors.value(QStringLiteral("toneFailed")).value<QColor>()
                       : date == today ? colors.value(QStringLiteral("toneDue")).value<QColor>()
                                       : colors.value(QStringLiteral("toneTodo")).value<QColor>();
        if (!color.isValid())
            color = muted;
        QTextCharFormat label = current;
        label.setFontWeight(QFont::DemiBold);
        label.setProperty(QTextFormat::FontPixelSize, std::max(8, int(std::round(pixelSize * 0.85))));
        if (color.isValid()) {
            label.setForeground(color);
            QColor background = color;
            background.setAlphaF(0.16f);
            label.setBackground(background);
        }
        const QString day = date == today                ? tr("today")
                            : date == today.addDays(1)   ? tr("tomorrow")
                            : date == today.addDays(-1)  ? tr("yesterday")
                            : date.year() == today.year() ? QLocale().toString(date, QStringLiteral("d MMM"))
                                                          : QLocale().toString(date, QStringLiteral("d MMM yyyy"));
        found.insertText(QStringLiteral("\u00a0%1\u00a0").arg(tr("due %1").arg(day)), label);
    }
}

// --- Formulas and diagrams ---------------------------------------------------

namespace {

QString renderFolder()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/rendered");
    QDir().mkpath(dir);
    return dir;
}

QColor colorIn(const QVariantMap &colors, const char *key, const QColor &fallback)
{
    const QColor c = colors.value(QLatin1String(key)).value<QColor>();
    return c.isValid() ? c : fallback;
}

QFont figureFont(int pixelSize)
{
    QFont font = QGuiApplication::font();
    font.setPixelSize(pixelSize);
    font.setHintingPreference(QFont::PreferNoHinting);
    return font;
}

// What a drawing depends on: changes to any of it draw it anew
QByteArray figureKey(const QString &kind, const QString &source, const QVariantMap &colors, int pixelSize,
                     const QString &extra = {})
{
    QCryptographicHash hash(QCryptographicHash::Sha1);
    hash.addData(QByteArrayLiteral("figures-1\n"));
    hash.addData(kind.toUtf8() + '\n' + source.toUtf8() + '\n' + extra.toUtf8() + '\n');
    for (const char *key : {"text", "muted", "link", "toneDue", "toneFailed"})
        hash.addData(colorIn(colors, key, Qt::black).name(QColor::HexArgb).toLatin1());
    hash.addData(QGuiApplication::font().family().toUtf8() + QByteArray::number(pixelSize));
    return hash.result().toHex().left(24);
}

// Something drawn: its size, and how to draw it
struct Drawing {
    QSizeF size;
    QString error;
    std::function<void(QPainter &)> paint;
};

Drawing draw(const QString &kind, const QString &source, const QVariantMap &colors, int pixelSize)
{
    Drawing d;
    const QFont font = figureFont(pixelSize);
    const QColor text = colorIn(colors, "text", QColor(0x1f, 0x23, 0x28));
    if (kind == QLatin1String("math")) {
        auto formula = std::make_shared<MathRender::Formula>(
            source, MathRender::Style{font, text, colorIn(colors, "toneFailed", QColor(0xcf, 0x22, 0x2e))}, true);
        const double pad = 2;
        d.size = formula->size() + QSizeF(2 * pad, 2 * pad);
        d.error = formula->error();
        d.paint = [formula, pad](QPainter &p) { formula->paint(&p, pad, pad); };
        return d;
    }
    const Mermaid::Style style{font, text, colorIn(colors, "muted", QColor(0x59, 0x63, 0x6e)),
                               colorIn(colors, "link", QColor(0x09, 0x69, 0xda)),
                               colorIn(colors, "muted", QColor(0x59, 0x63, 0x6e)),
                               colorIn(colors, "toneDue", QColor(0xbf, 0x87, 0x00))};
    auto diagram = std::make_shared<Mermaid::Diagram>(source, style);
    d.error = diagram->error();
    if (diagram->ok()) {
        d.size = diagram->size();
        d.paint = [diagram](QPainter &p) { diagram->paint(&p); };
    }
    return d;
}

} // namespace

QVariantMap BoardModel::figure(const QString &kind, const QString &source, const QVariantMap &colors,
                               int pixelSize) const
{
    const QByteArray key = figureKey(kind, source, colors, pixelSize);
    const auto cached = m_figures.constFind(key);
    if (cached != m_figures.cend() && QFileInfo::exists(cached->value(QStringLiteral("path")).toString()))
        return *cached;
    const Drawing d = draw(kind, source, colors, pixelSize);
    QVariantMap result{{QStringLiteral("error"), d.error}};
    if (d.paint) {
        const QString path = renderFolder() + QLatin1Char('/') + QString::fromLatin1(key) + QStringLiteral(".svg");
        if (!QFileInfo::exists(path)) {
            QByteArray svg;
            QBuffer buffer(&svg);
            buffer.open(QIODevice::WriteOnly);
            QSvgGenerator generator;
            generator.setOutputDevice(&buffer);
            generator.setSize(QSize(int(std::ceil(d.size.width())), int(std::ceil(d.size.height()))));
            generator.setViewBox(QRectF(QPointF(0, 0), d.size));
            generator.setTitle(kind);
            {
                QPainter painter(&generator);
                painter.setRenderHint(QPainter::Antialiasing);
                d.paint(painter);
            }
            QSaveFile file(path);
            if (file.open(QIODevice::WriteOnly)) {
                file.write(svg);
                file.commit();
            }
        }
        result.insert(QStringLiteral("path"), path);
        result.insert(QStringLiteral("url"), QUrl::fromLocalFile(path));
        result.insert(QStringLiteral("width"), d.size.width());
        result.insert(QStringLiteral("height"), d.size.height());
    }
    if (m_figures.size() > 2000)
        m_figures.clear();
    m_figures.insert(key, result);
    return result;
}

QImage BoardModel::figureImage(const QString &kind, const QString &source, const QVariantMap &colors, int pixelSize,
                               double scale, QSizeF *size) const
{
    const Drawing d = draw(kind, source, colors, pixelSize);
    if (!d.paint)
        return {};
    QImage image(QSize(int(std::ceil(d.size.width() * scale)), int(std::ceil(d.size.height() * scale))),
                 QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.scale(scale, scale);
    d.paint(painter);
    painter.end();
    if (size)
        *size = d.size;
    return image;
}

BoardModel::InlineMath BoardModel::inlineMath(const QString &tex, bool display, const QVariantMap &colors,
                                              int pixelSize) const
{
    const QByteArray key = figureKey(display ? QStringLiteral("inline-display") : QStringLiteral("inline"), tex,
                                     colors, pixelSize);
    const auto cached = m_inlineMath.constFind(key);
    if (cached != m_inlineMath.cend() && QFileInfo::exists(cached->path))
        return *cached;
    const QFont font = figureFont(pixelSize);
    const MathRender::Formula formula(
        tex, MathRender::Style{font, colorIn(colors, "text", QColor(0x1f, 0x23, 0x28)),
                               colorIn(colors, "toneFailed", QColor(0xcf, 0x22, 0x2e))},
        display);
    InlineMath math;
    const double asc = formula.ascent(), desc = formula.descent();
    // Its baseline on the line's. Standing on the baseline when nothing
    // hangs below it; else centred as Qt centres a picture on a line (on
    // a quarter of the x-height), with room made so the baselines meet
    const double halfX = QFontMetrics(font).xHeight() / 2.0;
    double top; // where its baseline is, from the picture's top
    if (desc < 0.5) {
        math.height = std::ceil(asc + 1);
        top = math.height - 1;
    } else {
        math.middle = true;
        top = std::max(asc + 1, desc + halfX + 1);
        math.height = 2 * top - halfX;
    }
    math.width = std::ceil(formula.size().width() + 2);
    const double scale = 4; // sharp when the canvas is zoomed in
    QImage image(QSize(int(std::ceil(math.width * scale)), int(std::ceil(math.height * scale))),
                 QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.scale(scale, scale);
    formula.paint(&painter, 1, top - asc);
    painter.end();
    math.path = renderFolder() + QLatin1Char('/') + QString::fromLatin1(key) + QStringLiteral(".png");
    if (!QFileInfo::exists(math.path))
        image.save(math.path, "PNG");
    if (m_inlineMath.size() > 4000)
        m_inlineMath.clear();
    m_inlineMath.insert(key, math);
    return math;
}

QString BoardModel::dataUri(const QString &path) const
{
    QImage image(path);
    if (image.isNull())
        return QUrl::fromLocalFile(path).toString();
    if (image.width() > 1600)
        image = image.scaledToWidth(1600, Qt::SmoothTransformation);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    const bool opaque = !image.hasAlphaChannel();
    // Photos as JPEG keep the clipboard small; screenshots stay sharp as PNG
    const bool photo = opaque && QFileInfo(path).suffix().toLower().startsWith(QLatin1String("jp"));
    image.save(&buffer, photo ? "JPEG" : "PNG", photo ? 90 : -1);
    return QStringLiteral("data:image/%1;base64,").arg(photo ? QStringLiteral("jpeg") : QStringLiteral("png"))
           + QString::fromLatin1(bytes.toBase64());
}

// The note as pieces for display, see the header. `emit` gets each
// piece: text runs as Markdown, the rest as they are.
namespace {

struct Piece {
    // Figure: a formula (language "math") or a Mermaid diagram ("mermaid")
    enum Kind { Text, Video, Code, Embed, File, Figure } kind = Text;
    QString markdown;
    QString target; // video file, or wiki link target
    QString name;
    QString language;
    int line = 0;
    bool expanded = false;
};

QList<Piece> piecesOf(const QString &markdown, const std::function<QString(const QString &)> &resolve,
                      const std::function<bool(const QString &)> &isVideo)
{
    QList<Piece> pieces;
    QStringList chunk;
    const auto flush = [&] {
        const QString md = chunk.join(QLatin1Char('\n'));
        chunk.clear();
        if (!md.trimmed().isEmpty())
            pieces.append({Piece::Text, md});
    };
    const QStringList lines = markdown.split(QLatin1Char('\n'));
    const QList<Markdown::Fence> fences = Markdown::fences(markdown);
    qsizetype fence = 0;
    for (int i = 0; i < lines.size(); ++i) {
        if (fence < fences.size() && fences.at(fence).startLine == i) {
            const Markdown::Fence &f = fences.at(fence++);
            flush();
            Piece code{f.language == QLatin1String("mermaid") || f.language == QLatin1String("math") ? Piece::Figure
                                                                                                     : Piece::Code,
                       f.code};
            code.language = f.language;
            code.line = f.startLine;
            pieces.append(code);
            i = f.endLine;
            continue;
        }
        const QString &line = lines.at(i);
        // $$ on a line of its own, or starting one: a formula shown large,
        // up to the line that ends with $$
        if (line.trimmed().startsWith(QLatin1String("$$"))) {
            const QString first = line.trimmed().mid(2);
            QStringList tex;
            int end = -1;
            if (first.endsWith(QLatin1String("$$")) && first.size() >= 2) {
                tex << first.chopped(2);
                end = i;
            } else {
                tex << first;
                for (int j = i + 1; j < lines.size(); ++j) {
                    const QString t = lines.at(j).trimmed();
                    if (t.endsWith(QLatin1String("$$"))) {
                        tex << t.chopped(2);
                        end = j;
                        break;
                    }
                    tex << lines.at(j);
                }
            }
            if (end >= 0 && !tex.join(QString()).trimmed().isEmpty()) {
                flush();
                Piece math{Piece::Figure, tex.join(QLatin1Char('\n')).trimmed()};
                math.language = QStringLiteral("math");
                math.line = i;
                pieces.append(math);
                i = end;
                continue;
            }
        }
        const QRegularExpressionMatch media = kMediaLine.match(line);
        if (media.hasMatch()) {
            const QString local = resolve(media.captured(2));
            if (!local.isEmpty() && isVideo(local)) {
                flush();
                Piece video{Piece::Video};
                video.target = local;
                video.name = media.captured(1);
                pieces.append(video);
                continue;
            }
        }
        // A link alone on its line to a file of the project: an attachment
        static const QRegularExpression fileLine(QStringLiteral(R"(^\s*\[([^\]]+)\]\(([^)\s]+)\)\s*$)"));
        const QRegularExpressionMatch file = fileLine.match(line);
        if (file.hasMatch() && !file.captured(2).contains(QLatin1Char(':'))) {
            const QString local = resolve(file.captured(2));
            if (!local.isEmpty() && QFileInfo(local).isFile() && !isVideo(local)) {
                flush();
                Piece attachment{Piece::File};
                attachment.target = local;
                attachment.name = file.captured(1);
                attachment.line = i;
                pieces.append(attachment);
                continue;
            }
        }
        const QRegularExpressionMatch wiki = kWikiLine.match(line);
        if (wiki.hasMatch()) {
            flush();
            Piece embed{Piece::Embed};
            embed.target = wiki.captured(2).trimmed();
            embed.name = wiki.captured(3).trimmed();
            embed.line = i;
            embed.expanded = !wiki.captured(1).isEmpty();
            pieces.append(embed);
            continue;
        }
        chunk << line;
    }
    flush();
    return pieces;
}

} // namespace

const QRegularExpression &BoardModel::markdownLink()
{
    static const QRegularExpression link(QStringLiteral(R"((!?)\[([^\]]*)\]\(([^)\s]+)\))"));
    return link;
}

QList<BoardModel::Media> BoardModel::mediaOf(const QString &markdown) const
{
    QList<Media> list;
    for (auto m = markdownLink().globalMatch(markdown); m.hasNext();) {
        const QRegularExpressionMatch match = m.next();
        const QString local = resolveLocal(match.captured(3));
        const QFileInfo fi(local);
        if (local.isEmpty() || !fi.isFile())
            continue;
        const bool image = !match.captured(1).isEmpty();
        // A plain link counts when it is to one of the project's files
        if (!image && !fi.absoluteFilePath().startsWith(QDir(m_projectPath).absolutePath() + QLatin1Char('/')))
            continue;
        const QString type = mediaType(local);
        Media media;
        media.file = fi.fileName();
        media.name = match.captured(2).trimmed().isEmpty() ? media.file : match.captured(2).trimmed();
        media.path = match.captured(3);
        media.absolute = fi.absoluteFilePath();
        media.kind = type.isEmpty() ? QStringLiteral("file") : type;
        media.at = match.capturedStart();
        list << media;
    }
    return list;
}

const QList<BoardModel::Media> &BoardModel::projectMedia() const
{
    if (m_projectMediaDirty) {
        m_projectMedia.clear();
        for (const BoardItem &it : m_items) {
            if (it.type == QLatin1String("note") && it.text.contains(QLatin1Char('(')))
                m_projectMedia += mediaOf(it.text);
        }
        m_projectMediaDirty = false;
    }
    return m_projectMedia;
}

QVariantList BoardModel::mediaList(const QString &noteId, const QString &currentText) const
{
    QList<const BoardItem *> notes;
    for (const BoardItem &it : m_items) {
        if (it.type == QLatin1String("note") && (it.id == noteId || it.text.contains(QLatin1Char('('))))
            notes << &it;
    }
    std::sort(notes.begin(), notes.end(), [this, &noteId](const BoardItem *a, const BoardItem *b) {
        if ((a->id == noteId) != (b->id == noteId))
            return a->id == noteId;
        return m_readingOrder.value(a->id) < m_readingOrder.value(b->id);
    });
    QVariantList list;
    QSet<QString> seen;
    for (const BoardItem *it : std::as_const(notes)) {
        const bool current = it->id == noteId;
        for (const Media &m : mediaOf(current && !currentText.isNull() ? currentText : it->text)) {
            if (seen.contains(it->id + m.absolute))
                continue;
            seen.insert(it->id + m.absolute);
            list.append(QVariantMap{
                {QStringLiteral("name"), m.name},
                {QStringLiteral("file"), m.file},
                {QStringLiteral("path"), m.path},
                {QStringLiteral("url"), QUrl::fromLocalFile(m.absolute)},
                {QStringLiteral("kind"), m.kind},
                {QStringLiteral("noteId"), it->id},
                {QStringLiteral("noteTitle"), titleFor(*it)},
                {QStringLiteral("current"), current},
                {QStringLiteral("at"), int(m.at)},
            });
        }
    }
    return list;
}

QString BoardModel::replaceMediaNames(const QString &markdown, const QList<Media> &media,
                                      const std::function<QString(const QString &, const Media &)> &replace)
{
    // Alt texts that are no names: they'd match every such word
    static const QStringList generic{QStringLiteral("image"), QStringLiteral("img"), QStringLiteral("picture"),
                                     QStringLiteral("photo"), QStringLiteral("video"), QStringLiteral("screenshot"),
                                     QStringLiteral("file")};
    // Names of three letters or more: shorter ones turn up in ordinary words
    QList<Media> names;
    for (const Media &m : media) {
        if (m.name.size() >= 3 && !generic.contains(m.name.toLower()))
            names << m;
        if (m.file != m.name && m.file.size() >= 3)
            names << Media{m.file, m.file, m.path, m.absolute, m.kind, m.at};
    }
    if (names.isEmpty())
        return markdown;
    // Longest first, so "shot 2" isn't taken as "shot"
    std::sort(names.begin(), names.end(), [](const Media &a, const Media &b) { return a.name.size() > b.name.size(); });
    QStringList alternatives;
    for (const Media &m : std::as_const(names))
        alternatives << QRegularExpression::escape(m.name);
    // A name on its own: not part of a longer word or path. Compiled once
    // for each set of names, not each time a note renders
    static QHash<QString, QRegularExpression> compiled;
    const QString pattern = QStringLiteral(R"((?<![\w/.@-])(%1)(?![\w/-]|\.\w))").arg(alternatives.join(QLatin1Char('|')));
    auto found = compiled.constFind(pattern);
    if (found == compiled.cend()) {
        if (compiled.size() > 256)
            compiled.clear();
        found = compiled.insert(pattern, QRegularExpression(pattern, QRegularExpression::CaseInsensitiveOption
                                                                         | QRegularExpression::UseUnicodePropertiesOption));
    }
    const QRegularExpression &nameRe = *found;
    // What stays as it is: links, images, [[links]], code
    static const QRegularExpression keep(QStringLiteral(R"(!?\[[^\]]*\]\([^)]*\)|\[\[[^\]]*\]\]|`[^`]*`|<[^>]*>)"));
    QString out;
    qsizetype last = 0;
    const auto linkIn = [&](const QString &part) {
        QString result;
        qsizetype from = 0;
        for (auto m = nameRe.globalMatch(part); m.hasNext();) {
            const QRegularExpressionMatch match = m.next();
            result += part.mid(from, match.capturedStart(1) - from);
            const QString found = match.captured(1);
            for (const Media &n : std::as_const(names)) {
                if (n.name.compare(found, Qt::CaseInsensitive) == 0) {
                    result += replace(found, n);
                    break;
                }
            }
            from = match.capturedEnd(1);
        }
        return result + part.mid(from);
    };
    for (auto m = keep.globalMatch(markdown); m.hasNext();) {
        const QRegularExpressionMatch match = m.next();
        out += linkIn(markdown.mid(last, match.capturedStart() - last)) + match.captured(0);
        last = match.capturedEnd();
    }
    return out + linkIn(markdown.mid(last));
}

QString BoardModel::linkMediaNames(const QString &markdown, const QList<Media> &media)
{
    return replaceMediaNames(markdown, media, [](const QString &found, const Media &m) {
        return QStringLiteral("[%1](media:%2)").arg(found, QString::fromLatin1(QUrl::toPercentEncoding(m.path, "/")));
    });
}

namespace {

// How an attached file shows in a note: audio plays, a PDF shows its
// pages (with Qt PDF), the rest are cards that open them
QString segmentKindOf(const QString &suffix)
{
    if (kAudioExt.contains(suffix))
        return QStringLiteral("audio");
#ifdef CACHE_HAVE_PDF
    if (suffix == QLatin1String("pdf"))
        return QStringLiteral("pdf");
#endif
    return QStringLiteral("file");
}

} // namespace

QVariantList BoardModel::renderSegments(const QString &markdown, double maxWidth, int pixelSize,
                                        const QVariantMap &colors, const QStringList &highlight) const
{
    QVariantList segments;
    int task = 0;
    // Its own media by name and file name; the other notes' by file name,
    // which is distinctive where a name like "other" is a word
    QList<Media> media = mediaOf(markdown);
    QSet<QString> own;
    for (const Media &m : std::as_const(media))
        own.insert(m.absolute);
    for (const Media &m : projectMedia()) {
        if (!own.contains(m.absolute)) {
            own.insert(m.absolute);
            Media byFile = m;
            byFile.name = m.file;
            media << byFile;
        }
    }
    const QList<Piece> pieces = piecesOf(
        markdown, [this](const QString &t) { return resolveLocal(t); },
        [](const QString &path) { return mediaType(path) == QLatin1String("video"); });
    for (const Piece &piece : pieces) {
        switch (piece.kind) {
        case Piece::Text:
            segments.append(QVariantMap{
                {QStringLiteral("kind"), QStringLiteral("text")},
                {QStringLiteral("html"), renderHtml(linkMediaNames(piece.markdown, media), maxWidth, pixelSize, colors, false,
                                                    highlight, task)}});
            task += int(Markdown::tasks(piece.markdown).size());
            break;
        case Piece::Video:
            segments.append(QVariantMap{{QStringLiteral("kind"), QStringLiteral("video")},
                                        {QStringLiteral("url"), QUrl::fromLocalFile(piece.target)},
                                        {QStringLiteral("name"), piece.name}});
            break;
        case Piece::Code: {
            const QString language = Highlight::language(piece.language, piece.markdown);
            segments.append(QVariantMap{
                {QStringLiteral("kind"), QStringLiteral("code")},
                {QStringLiteral("code"), piece.markdown},
                {QStringLiteral("language"), piece.language.isEmpty() ? QString() : language},
                {QStringLiteral("html"), QStringLiteral("<pre style=\"margin:0; white-space:pre-wrap;\">")
                                             + Highlight::toHtml(piece.markdown, language, colors)
                                             + QStringLiteral("</pre>")}});
            break;
        }
        case Piece::Figure: {
            const QVariantMap fig = figure(piece.language, piece.markdown, colors, pixelSize);
            // A diagram that can't be drawn: its code, and why
            if (piece.language == QLatin1String("mermaid") && fig.value(QStringLiteral("url")).toString().isEmpty()) {
                segments.append(QVariantMap{
                    {QStringLiteral("kind"), QStringLiteral("code")},
                    {QStringLiteral("code"), piece.markdown},
                    {QStringLiteral("language"), piece.language},
                    {QStringLiteral("error"), fig.value(QStringLiteral("error"))},
                    {QStringLiteral("html"), QStringLiteral("<pre style=\"margin:0; white-space:pre-wrap;\">")
                                                 + piece.markdown.toHtmlEscaped() + QStringLiteral("</pre>")}});
                break;
            }
            QVariantMap segment = fig;
            segment.insert(QStringLiteral("kind"), QStringLiteral("figure"));
            segment.insert(QStringLiteral("figure"), piece.language);
            segment.insert(QStringLiteral("code"), piece.markdown);
            segments.append(segment);
            break;
        }
        case Piece::File: {
            const QFileInfo fi(piece.target);
            segments.append(QVariantMap{
                {QStringLiteral("kind"), segmentKindOf(fi.suffix().toLower())},
                {QStringLiteral("name"), piece.name},
                {QStringLiteral("url"), QUrl::fromLocalFile(piece.target)},
                {QStringLiteral("folder"), QUrl::fromLocalFile(fi.absolutePath())},
                {QStringLiteral("extension"), fi.suffix().toUpper()},
                {QStringLiteral("size"), QLocale().formattedDataSize(fi.size(), 1, QLocale::DataSizeTraditionalFormat)}});
            break;
        }
        case Piece::Embed:
            segments.append(QVariantMap{{QStringLiteral("kind"), QStringLiteral("embed")},
                                        {QStringLiteral("target"), piece.target},
                                        {QStringLiteral("alias"), piece.name},
                                        {QStringLiteral("line"), piece.line},
                                        {QStringLiteral("expanded"), piece.expanded}});
            break;
        }
    }
    return segments;
}

void BoardModel::setEmbed(int row, int line, bool embedded)
{
    if (!valid(row))
        return;
    setText(row, Markdown::setEmbed(m_items.at(row).text, line, embedded));
}

// A note as HTML for other applications: rich text with the images
// inside, code in coloured blocks, tasks as ☐ and ☑
static QString clipboardHtmlOf(const BoardModel *board, const QString &markdown,
                               const std::function<QString(const QString &, bool)> &render,
                               const std::function<QString(const QString &)> &resolve,
                               const std::function<bool(const QString &)> &isVideo,
                               const std::function<QString(const QString &, const QString &)> &figure)
{
    Q_UNUSED(board)
    QString html;
    for (const Piece &piece : piecesOf(markdown, resolve, isVideo)) {
        switch (piece.kind) {
        case Piece::Text:
            html += render(piece.markdown, false);
            break;
        case Piece::Video:
            html += QStringLiteral("<p><a href=\"%1\">▶ %2</a></p>")
                        .arg(QUrl::fromLocalFile(piece.target).toString(), piece.name.toHtmlEscaped());
            break;
        case Piece::Code: {
            const QString language = Highlight::language(piece.language, piece.markdown);
            html += QStringLiteral("<pre style=\"background:#f6f8fa; border:1px solid #d0d7de; border-radius:6px; "
                                   "padding:8px 12px; font-family:Consolas,'JetBrains Mono',monospace; "
                                   "font-size:13px; color:#1f2328; white-space:pre-wrap;\">")
                    + Highlight::toHtml(piece.markdown, language, pasteCodeColors()) + QStringLiteral("</pre>");
            break;
        }
        case Piece::Figure:
            html += figure(piece.language, piece.markdown);
            break;
        case Piece::File:
            html += QStringLiteral("<p><a href=\"%1\">📎 %2</a></p>")
                        .arg(QUrl::fromLocalFile(piece.target).toString(), piece.name.toHtmlEscaped());
            break;
        case Piece::Embed:
            html += QStringLiteral("<p><b>↪ %1</b></p>")
                        .arg((piece.name.isEmpty() ? piece.target : piece.name).toHtmlEscaped());
            break;
        }
    }
    return QStringLiteral("<html><body>") + html + QStringLiteral("</body></html>");
}

QString BoardModel::clipboardHtml(const QString &markdown) const
{
    return clipboardHtmlOf(
        this, markdown,
        [this](const QString &md, bool) { return renderHtml(md, 720, 14, {}, true); },
        [this](const QString &t) { return resolveLocal(t); },
        [](const QString &path) { return mediaType(path) == QLatin1String("video"); },
        [this](const QString &kind, const QString &source) {
            // A picture, as the pasting app can't draw it; a diagram that
            // can't be drawn stays code
            QSizeF size;
            const QImage image = figureImage(kind, source, {}, 14, 2, &size);
            if (image.isNull())
                return QStringLiteral("<pre>") + source.toHtmlEscaped() + QStringLiteral("</pre>");
            QByteArray bytes;
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::WriteOnly);
            image.save(&buffer, "PNG");
            return QStringLiteral("<p><img src=\"data:image/png;base64,%1\" width=\"%2\" height=\"%3\" alt=\"%4\"></p>")
                .arg(QString::fromLatin1(bytes.toBase64()))
                .arg(int(std::round(size.width())))
                .arg(int(std::round(size.height())))
                .arg(source.toHtmlEscaped());
        });
}

// Writes every card into one Markdown file, in reading order (top to bottom,
// left to right), so a canvas can be shared as a plain document.
QString BoardModel::exportMarkdown()
{
    if (m_projectPath.isEmpty())
        return {};
    save();
    QList<BoardItem> ordered;
    for (const BoardItem &it : std::as_const(m_items)) {
        if (it.type != QLatin1String("stroke") && it.type != QLatin1String("section"))
            ordered.append(it);
    }
    // Section by section, then reading order inside each
    std::stable_sort(ordered.begin(), ordered.end(), [this](const BoardItem &a, const BoardItem &b) {
        const int sa = m_sectionOrder.value(m_sectionOf.value(a.id), -1);
        const int sb = m_sectionOrder.value(m_sectionOf.value(b.id), -1);
        if (sa != sb)
            return sa < sb;
        return m_readingOrder.value(a.id) < m_readingOrder.value(b.id);
    });
    QStringList parts;
    QString section = QStringLiteral("\x01");
    for (const BoardItem &it : std::as_const(ordered)) {
        const QString in = m_sectionOf.value(it.id);
        if (in != section) {
            section = in;
            const int row = indexOf(in);
            if (row >= 0)
                parts << QStringLiteral("## ") + titleFor(m_items.at(row));
        }
        if (!it.text.trimmed().isEmpty())
            parts << it.text.trimmed();
    }
    const QString path = QDir(m_projectPath).filePath(QStringLiteral("export.md"));
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return {};
    file.write(parts.join(QStringLiteral("\n\n")).toUtf8() + '\n');
    return file.commit() ? path : QString();
}

void BoardModel::setView(double centerX, double centerY, double zoom)
{
    if (m_projectPath.isEmpty())
        return;
    if (m_hasView && !differs(m_viewX, centerX) && !differs(m_viewY, centerY) && !differs(m_viewZoom, zoom))
        return;
    m_hasView = true;
    m_viewX = centerX;
    m_viewY = centerY;
    m_viewZoom = zoom;
    markDirty();
}
