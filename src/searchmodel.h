#pragma once

#include <QAbstractListModel>
#include <QDateTime>
#include <QHash>
#include <QStringList>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include "fuzzy.h"
#include "markdown.h"

class BoardModel;
class Workspace;

// Full-text search over every note of every project in the workspace.
//
// A query is words and "quoted phrases"; a note matches when it contains
// all of them, ignoring case and accents. Words also match despite typos
// and while still being typed (see Fuzzy::match); exact matches rank above
// those. The open project is searched as it is in
// memory, the others from their notes/*.md files, which are cached by
// modification time so repeated searches only read what changed.
class SearchModel : public QAbstractListModel
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Search)
    QML_SINGLETON

    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    // The query's words and phrases, for highlighting matches
    Q_PROPERTY(QStringList terms READ terms NOTIFY queryChanged)
    // The words of the notes that matched, as written there, for
    // highlighting them in the notes: with typos, not the same as terms
    Q_PROPERTY(QStringList highlightWords READ highlightWords NOTIFY resultsChanged)
    Q_PROPERTY(bool active READ active NOTIFY queryChanged)
    Q_PROPERTY(int count READ count NOTIFY resultsChanged)
    Q_PROPERTY(int projectCount READ projectCount NOTIFY resultsChanged)
    // Goes up whenever a note anywhere may have changed: bindings that show
    // backlinks or tasks read it to stay current
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)

public:
    enum Roles {
        ProjectNameRole = Qt::UserRole + 1,
        ProjectPathRole,
        NoteIdRole,
        TitleRole,
        SnippetRole,
        HitsRole,
        CurrentProjectRole,
    };

    explicit SearchModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString query() const { return m_query; }
    void setQuery(const QString &query);
    QStringList terms() const { return m_terms; }
    QStringList highlightWords() const { return m_highlight; }
    bool active() const { return !m_terms.isEmpty(); }
    int count() const { return m_results.size(); }
    int projectCount() const;

    int revision() const { return m_revision; }

    Q_INVOKABLE void refresh();

    // The note a [[link]] names: "Title" in the open project first, then
    // anywhere; "Project/Title" in that project. Returns found, projectPath,
    // projectName, noteId, title, text, current.
    Q_INVOKABLE QVariantMap findNote(const QString &target);
    // Notes whose title starts with or contains `prefix`, for completing
    // [[links]]: title, projectName, projectPath, current, insert (what
    // goes between the brackets)
    Q_INVOKABLE QVariantList suggestNotes(const QString &prefix, int limit = 8);
    // Notes that link to this one: projectPath, projectName, noteId, title,
    // context (the lines with the links, as HTML with each link in bold;
    // up to three), line (the first of them, 0-based)
    Q_INVOKABLE QVariantList backlinks(const QString &projectPath, const QString &noteId);
    Q_INVOKABLE int backlinkCount(const QString &projectPath, const QString &noteId);
    // Every task of every project, the open one first: the checklist items
    // of the notes, and the notes that are tasks themselves. Each:
    // projectName, projectPath, noteId, noteTitle, task (its number in the
    // note, -1 for the note itself), text (without its due date), done,
    // current, due (the day it is due, as 2026-12-15, or "").
    Q_INVOKABLE QVariantList tasks();
    // Every #tag of every project, most used first: tag (as first
    // written), count (of notes)
    Q_INVOKABLE QVariantList tags();
    // Notes with every one of `tags` (or tags under them) whose title has
    // `text`: title, projectName, projectPath, noteId, current, insert
    Q_INVOKABLE QVariantList notesTagged(const QStringList &tags, const QString &text = {}, int limit = 30);
    // Ticks or unticks a checklist item (task >= 0) or a note that is a
    // task (task -1), in the open project or on disk
    Q_INVOKABLE void toggleTask(const QString &projectPath, const QString &noteId, int task);

    static QStringList parseTerms(const QString &query);
    // Markdown reduced to its words, for snippets
    static QString plainText(const QString &markdown);
    // Up to ~170 characters around the first of `words`, HTML-escaped,
    // each of them in <b>
    static QString snippet(const QString &plain, const QStringList &words);

signals:
    void queryChanged();
    void resultsChanged();
    void revisionChanged();

private:
    struct Result {
        QString projectName;
        QString projectPath;
        QString noteId;
        QString title;
        QString snippet;
        int hits = 0;
        bool current = false;
    };
    struct CachedNote {
        QDateTime modified;
        QString text;
        QString title;
        QList<Markdown::Task> tasks;
        QStringList linkTargets; // its [[links]]
        QStringList tags;        // its #tags, without the #
        // Built when a search first needs it, not at every keystroke's save
        mutable Fuzzy::Index index;
        mutable bool indexed = false;
        void setText(const QString &t);
        const Fuzzy::Index &fuzzy() const;
    };
    // A note of the index
    struct Entry {
        QString projectName;
        QString projectPath;
        QString id;
        bool current = false;
        const CachedNote *note = nullptr;
        QString noteTask; // the note as a task: "", "open" or "done"
    };
    // Which notes of a project not open are tasks, from its canvas.json
    struct CanvasTasks {
        QDateTime modified;
        QHash<QString, QString> taskOf; // note id -> "open" or "done"
    };
    QHash<QString, CanvasTasks> m_canvasTasks; // project path -> its note tasks
    const QHash<QString, QString> &noteTasksOn(const QString &projectPath);

    void connectSources();
    void run();
    void touch();
    // Notes on disk may have changed too: another project was open, the
    // workspace changed
    void touchDisk();
    const QList<Entry> &index();
    // The index as it is, for bindings: the rebuild after a change comes
    // with the revision that makes them ask again, not inside them
    const QList<Entry> &currentIndex();
    void scanDisk();
    // The Entry a [[target]] names, or -1; [[Note#Heading]] names the note,
    // and `heading` gets the heading
    int resolve(const QString &target, const QString &fromProject, QString *heading = nullptr);
    int resolveTitle(const QString &target, const QString &fromProject);
    // Whether the note has every term; its score ranks the results and
    // `words` gets what to highlight
    bool match(const QString &title, const Fuzzy::Index &index, const QStringList &tags, int *score,
               QStringList *words) const;

    QString m_query;
    QStringList m_terms;
    QStringList m_folded; // the terms, folded; not the #tags
    QStringList m_tagTerms; // the #tags of the query, without the #
    QStringList m_highlight;
    QList<Result> m_results;
    QHash<QString, CachedNote> m_cache; // .md path -> contents
    QHash<QString, CachedNote> m_openCache; // open project: note id -> contents
    QTimer m_timer;
    QTimer m_touchTimer;
    QList<Entry> m_entries;
    QHash<QString, QList<int>> m_backlinks; // projectPath \n id -> entries linking to it
    QHash<QString, QList<int>> m_byTitle;   // title, lower case -> entries
    // The projects from the last look at the disk: name, path, and the
    // notes of those that weren't open
    struct DiskProject {
        QString name;
        QString path;
        QList<Entry> entries;
    };
    QList<DiskProject> m_disk;
    QString m_diskOpenPath; // the project that was open then
    bool m_indexDirty = true;
    bool m_diskDirty = true;
    qint64 m_diskScannedAt = 0;
    int m_generation = 0; // counts rebuilds of the index
    QVariantList m_tasks;
    int m_tasksGeneration = -1;
    QVariantList m_tags;
    int m_tagsGeneration = -1;
    int m_revision = 0;
    BoardModel *m_board = nullptr;
    Workspace *m_workspace = nullptr;
};
