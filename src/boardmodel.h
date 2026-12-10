#pragma once

#include <QAbstractListModel>
#include <QColor>
#include <QDateTime>
#include <QFileSystemWatcher>
#include <QHash>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QSizeF>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#include <functional>
#include <QtQml/qqmlregistration.h>

class QImage;
class QJsonObject;
class QMimeData;
class QTextDocument;
class QNetworkAccessManager;

// One thing on the canvas.
struct BoardItem
{
    QString id;
    // "note"    Markdown document, kept in notes/<id>.md
    // "section" a labelled area that groups what lies inside it; text is
    //           its title
    // "shape"   rect, ellipse, diamond or triangle (shape) with a label
    // "text"    a free text label; size is its font size
    // "stroke"  a pen or highlighter line (shape); points are relative to
    //           x/y, size is the line width
    // "link"    a web link as a card; text is its address
    // "field"   one detail of a link (text), pulled out of its card: shape
    //           says which (":status", ":unresolved" or a field's name)
    QString type;
    double x = 0;
    double y = 0;
    double w = 320;
    double h = 220;
    int z = 0;
    QString color;  // palette key
    QString text;
    QString source; // project-relative path; only in files of old versions
    QString shape;
    QList<QPointF> points;
    double size = 0;
    bool collapsed = false; // a mindmap branch folded into its root; a
                            // section folded up, hiding what lies in it
    bool locked = false;    // not to be moved, resized, edited or deleted
    QString task;           // a note that is a task itself: "open" or "done"
    // A link card: the details it shows, by name (":picture",
    // ":description", ":status" and the fields'); empty: as usual
    QStringList fields;
    bool compact = false;   // a link card folded to its title line
    double fullH = 0;       // the height a folded card or section unfolds to
    QStringList members;    // what a folded section hid when it was folded
};

// A connector from one item to another, or from an item back to itself.
// Connectors also make the mindmap: an item's children are what its
// connectors point to (loops don't count, nor connectors to a detail
// pulled out of a link card, which is no branch to fold away).
struct BoardLink
{
    QString id;
    QString from;
    QString to;
    // The sides it leaves and enters by: top, right, bottom or left; empty
    // lets the routing choose
    QString fromSide;
    QString toSide;
    QString label;
    QString style = QStringLiteral("curve"); // curve, straight or elbow
    QString arrow = QStringLiteral("end");   // end, both or none
    QString color;                           // palette key
    bool dashed = false;
};

struct BoardState
{
    QList<BoardItem> items;
    QList<BoardLink> links;
};

// The items placed on the canvas of the currently open project.
//
// A project is a folder:
//   canvas.json      layout of every item, the connectors, and the last view
//   notes/<id>.md    one Markdown document per note
//   assets/          images and videos the notes embed
class BoardModel : public QAbstractListModel
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Board)
    QML_SINGLETON

    Q_PROPERTY(QString projectPath READ projectPath NOTIFY projectChanged)
    Q_PROPERTY(QUrl projectUrl READ projectUrl NOTIFY projectChanged)
    Q_PROPERTY(QString assetsDir READ assetsDir NOTIFY projectChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY undoStateChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY undoStateChanged)
    Q_PROPERTY(bool hasView READ hasView NOTIFY viewRestored)
    Q_PROPERTY(double viewX READ viewX NOTIFY viewRestored)
    Q_PROPERTY(double viewY READ viewY NOTIFY viewRestored)
    Q_PROPERTY(double viewZoom READ viewZoom NOTIFY viewRestored)
    // Every connector: id, from, to, fromSide, toSide, label, style, arrow,
    // color, dashed, hidden (an end is in a folded branch)
    Q_PROPERTY(QVariantList links READ linksVariant NOTIFY linksChanged)
    // [[Wiki links]] between notes of this project: from, to
    Q_PROPERTY(QVariantList wikiEdges READ wikiEdges NOTIFY wikiEdgesChanged)

public:
    enum Roles {
        IdRole = Qt::UserRole + 1,
        TypeRole,
        PosXRole,
        PosYRole,
        WidthRole,
        HeightRole,
        ZRole,
        ColorRole,
        TextRole,
        SourceRole,
        TitleRole,
        SearchRole,
        ShapeRole,
        PointsRole,
        SizeRole,
        CollapsedRole,
        TaskRole,        // a note that is a task: "", "open" or "done"
        LockedRole,
        HiddenRole,      // inside a folded mindmap branch
        DescendantsRole, // how many items a fold hides
        ChildCountRole,
        SectionIdRole,   // the section the item lies in
        SectionTitleRole,
        SectionOrderRole, // that section's place in reading order
        ReadingOrderRole,
        FieldsRole,
        CompactRole,
        SectionDepthRole, // a section's: how many sections it lies in
    };
    Q_ENUM(Roles)

    explicit BoardModel(QObject *parent = nullptr);
    ~BoardModel() override;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString projectPath() const { return m_projectPath; }
    QUrl projectUrl() const;
    QString assetsDir() const;
    int count() const { return m_state.items.size(); }
    bool canUndo() const { return !m_undo.isEmpty(); }
    bool canRedo() const { return !m_redo.isEmpty(); }
    bool hasView() const { return m_hasView; }
    double viewX() const { return m_viewX; }
    double viewY() const { return m_viewY; }
    double viewZoom() const { return m_viewZoom; }
    QVariantList linksVariant() const;
    QVariantList wikiEdges() const { return m_wikiEdges; }

    // Project lifecycle
    Q_INVOKABLE void load(const QString &projectDir);
    Q_INVOKABLE void close();
    // Writes what changed now, after any writes under way in the background
    Q_INVOKABLE void save();
    // Takes in what changed in the project's files outside Cache: notes
    // edited, added or deleted by another program, a canvas.json brought in
    // by git. Runs by itself when the files change, and when the window
    // becomes active again.
    Q_INVOKABLE void checkDisk();

    // Creating items. Media positions are the centre of the new item.
    // w and h: the size it was dragged out to; 0 for the usual size
    Q_INVOKABLE int addNote(double x, double y, const QString &text = {}, double w = 0, double h = 0);
    // type: section, shape, text; kind: the shape. Returns the row.
    Q_INVOKABLE int addItem(const QString &type, double x, double y, double w, double h,
                            const QString &kind = {}, const QString &text = {});
    // A pen or highlighter line through points (canvas coordinates)
    Q_INVOKABLE int addStroke(const QVariantList &points, const QString &kind, const QString &color, double width);
    // The outline of a line through `points`, `width` wide with round ends,
    // as SVG path data to fill (non-zero): a translucent highlighter filled
    // this way covers each spot once, where a stroke darkens wherever it
    // overlaps itself
    Q_INVOKABLE QString strokeOutline(const QVariantList &points, double width) const;
    // A hand-drawn line with the jitter taken out: points closer than
    // `tolerance` to the line dropped, the corners rounded
    static QList<QPointF> smoothStroke(const QList<QPointF> &points, double tolerance);
    // Media always goes into a note: into targetRow if that is a note,
    // otherwise into a new one centred on (cx, cy). Each returns the note's
    // row, or -1 if there was nothing to add.
    Q_INVOKABLE int addMedia(const QVariantList &paths, double cx, double cy, int targetRow = -1);
    Q_INVOKABLE int importUrls(const QVariantList &urls, double cx, double cy, int targetRow = -1);
    Q_INVOKABLE int addImageData(const QByteArray &data, double cx, double cy, int targetRow = -1);
    // Pastes or drops whatever another application offers (see insertMime)
    // onto the canvas. Returns the ids of what it added or changed.
    Q_INVOKABLE QStringList pasteFromClipboard(double cx, double cy, int targetRow = -1);
    // A drop: formats maps each MIME type to its data, as QML's DropArea
    // gives them
    Q_INVOKABLE QStringList dropData(const QVariantMap &formats, double cx, double cy, int targetRow = -1);
    // The same as Markdown to put into a note being edited; empty when the
    // clipboard holds nothing but plain text (the editor pastes that itself)
    Q_INVOKABLE QString clipboardMarkdown();
    Q_INVOKABLE QString dropMarkdown(const QVariantMap &formats);
    Q_INVOKABLE QString filesMarkdown(const QVariantList &urls);

    // Editing one item
    Q_INVOKABLE void setGeometry(int row, double x, double y, double w, double h);
    Q_INVOKABLE void setText(int row, const QString &text);
    Q_INVOKABLE void setColor(int row, const QString &color);
    Q_INVOKABLE void setShape(int row, const QString &shape);
    Q_INVOKABLE void setSize(int row, double size);
    Q_INVOKABLE void raise(int row);
    Q_INVOKABLE void lower(int row);
    Q_INVOKABLE void remove(int row);
    Q_INVOKABLE int duplicate(int row);
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    // Ticks or unticks the n-th "- [ ]" task of a note
    Q_INVOKABLE void toggleTask(int row, int task);
    // The note at `row` as a task of its own: "open", "done", or "" for none
    Q_INVOKABLE void setNoteTask(int row, const QString &state);
    // Locked items stay as they are: not moved, resized, edited or deleted
    // (their tasks can still be ticked, and they connected). One undo.
    Q_INVOKABLE void setLocked(const QStringList &ids, bool locked);

    // Editing several items at once, each one undo step
    // [{id, x, y}]; whether any moved
    Q_INVOKABLE bool moveItems(const QVariantList &positions);
    Q_INVOKABLE void removeItems(const QStringList &ids);
    Q_INVOKABLE QStringList duplicateItems(const QStringList &ids);
    // Makes the last change part of the one before it: one undo takes
    // back both (copying with Alt and moving the copies)
    Q_INVOKABLE void mergeUndo();
    Q_INVOKABLE void setColorOf(const QStringList &ids, const QString &color);
    // left, hcenter, right, top, vcenter, bottom
    Q_INVOKABLE void align(const QStringList &ids, const QString &edge);
    Q_INVOKABLE void distribute(const QStringList &ids, bool horizontally);
    // In a row, a column or a grid ("row", "column", "grid"), in reading
    // order, from where the selection starts, 24 apart
    Q_INVOKABLE void arrange(const QStringList &ids, const QString &layout);
    // Every item as wide (or as tall) as the selection, lined up with it
    Q_INVOKABLE void justify(const QStringList &ids, bool horizontally);
    // The size pipette: the items of `ids` take the width, the height or
    // both ("width", "height", "size") of `sourceId`, in one undo step.
    // Pen lines keep theirs, text keeps the height its font gives it.
    // Whether anything changed.
    Q_INVOKABLE bool matchSize(const QStringList &ids, const QString &sourceId, const QString &what);

    // Connectors. The sides are top, right, bottom, left or empty (any).
    // Connecting what is already connected the other way round, along the
    // same route, gives that connector a second arrowhead instead.
    Q_INVOKABLE QString addLink(const QString &from, const QString &to, const QString &fromSide = {},
                                const QString &toSide = {});
    Q_INVOKABLE void removeLink(const QString &id);
    // Any of from, to, fromSide, toSide, label, style, arrow, color, dashed
    Q_INVOKABLE void setLink(const QString &id, const QVariantMap &values);

    // Mindmaps: each returns the new note's id
    Q_INVOKABLE QString addChild(const QString &parentId);
    Q_INVOKABLE QString addSibling(const QString &id);
    // Connected note at (x, y), as when a connector is dropped on empty space
    Q_INVOKABLE QString addConnectedNote(const QString &from, double x, double y, const QString &fromSide = {});
    Q_INVOKABLE QString parentOf(const QString &id) const;
    Q_INVOKABLE QStringList childrenOf(const QString &id) const; // top to bottom
    // A branch folded into its root, or a section folded to a strip `height`
    // tall, hiding what lies in it (and back)
    Q_INVOKABLE void toggleCollapsed(const QString &id, double height = 36);
    // A link card's details, by name (see BoardItem::fields); empty: as usual
    Q_INVOKABLE void setFields(const QString &id, const QStringList &fields);
    // A link card folded to its title line, `height` tall, or unfolded
    Q_INVOKABLE void setCompact(const QString &id, bool compact, double height = 0);
    // Detail `key` of link card `cardId` pulled out as a "field" item at
    // (x, y), joined to the card by a dashed connector leaving by
    // `fromSide` and entering by `toSide`; one step to undo. Returns its row.
    Q_INVOKABLE int addField(const QString &cardId, double x, double y, double w, double h, const QString &key,
                             const QString &fromSide = {}, const QString &toSide = {});
    // Lays the branch below `rootId` out as a tree to its right
    Q_INVOKABLE void tidy(const QString &rootId);
    // Link cards for `urls`, one undo step; returns their ids. Below link
    // card `belowRow` (as wide), continuing its column, or else around
    // (cx, cy) where nothing lies: in a column, or for many in columns of
    // six, read downwards. With `groups` (one for each address: a status,
    // say), a section for each, titled by it, side by side in the order
    // they first come, each holding a column of its cards.
    Q_INVOKABLE QStringList addLinkCards(const QStringList &urls, double cx, double cy, int belowRow = -1,
                                         const QStringList &groups = {});
    // Item `id` (a link card that fits what it shows) made `h` tall, and
    // what is stacked under it (each lying at most a gap below the one
    // above, side by side with it) moved along, so it keeps its gaps; the
    // sections it lies in that end just below that column follow it. No
    // undo step of its own: it settles what the last one did.
    Q_INVOKABLE void fitHeight(const QString &id, double h);

    // Queries
    Q_INVOKABLE int indexOf(const QString &id) const;
    Q_INVOKABLE QVariantMap get(int row) const;
    Q_INVOKABLE QVariantMap getById(const QString &id) const;
    Q_INVOKABLE QRectF itemsBounds() const;
    Q_INVOKABLE QRectF boundsOf(const QStringList &ids) const;
    // Another project of the workspace, by its folder's name, in miniature
    // for a board card: {found, name, notes, bounds, items: [{x, y, w, h,
    // type, color, title}]} (at most a few hundred items)
    Q_INVOKABLE QVariantMap boardPreview(const QString &project) const;
    Q_INVOKABLE int itemAt(double x, double y) const; // topmost shown, or -1
    // Notes and shapes under (x, y); sections and strokes are skipped
    Q_INVOKABLE QString targetAt(double x, double y, const QString &except = {}) const;
    Q_INVOKABLE QStringList itemsIn(double x, double y, double w, double h) const;
    // Where a w×h item meant for (x, y) lies clear of every item shown
    // (sections and pen lines aside), `gap` from them: with direction ""
    // the nearest such place, with "down" or "right" the first one that
    // way, past what is in the way
    Q_INVOKABLE QPointF freeSpot(double x, double y, double w, double h, const QString &direction = {},
                                 double gap = 24) const;
    // What moves with a section: the items lying wholly inside it
    Q_INVOKABLE QStringList contentsOf(const QString &sectionId) const;
    // The note of this project with that title, or ""
    Q_INVOKABLE QString noteByTitle(const QString &title) const;

    // Clipboard
    Q_INVOKABLE bool clipboardHasImage() const;
    Q_INVOKABLE QString saveClipboardImage();
    Q_INVOKABLE QStringList clipboardMediaFiles() const;
    // One note, as rich text with its images for Teams and mail
    Q_INVOKABLE void copyToClipboard(int row) const;
    // Several items: to paste on a canvas, plus their text as rich text
    Q_INVOKABLE void copyItems(const QStringList &ids) const;
    // The notes of `ids`, in reading order, on the clipboard as `mode` has
    // it, for an AI chat's prompt box and other places that take text:
    //   markdown  their Markdown as it is
    //   text      their text without the media: images and videos left
    //             out, mentions of them by name and links to files named
    //             after the files "media" copies
    //   media     their images and files, as files named after the media
    //             (screenshot123.png for ![screenshot123](assets/…)), to
    //             paste next to the text; a paste takes files or text,
    //             never both. Videos are left out.
    // Returns {text, files, attachments}.
    Q_INVOKABLE QVariantMap copyNotes(const QStringList &ids, const QString &mode);
    struct Attachment {
        QString source; // the asset
        QString name;   // what it is called in the chat
    };
    struct Prompt {
        QString markdown;
        QString text;
        QList<Attachment> attachments;
    };
    Prompt promptOf(const QStringList &ids) const;
    Q_INVOKABLE bool copyImageFile(const QString &path) const;
    Q_INVOKABLE void copyText(const QString &text) const;
    // The web addresses items hold, in reading order, each once: link cards'
    // and pulled-out details', and those written in notes, shapes and text
    Q_INVOKABLE QStringList linksOf(const QStringList &ids) const;
    // Links [{url, title}] to paste: one address a line, and as titled
    // links for what takes rich text
    Q_INVOKABLE void copyLinks(const QVariantList &links) const;
    Q_INVOKABLE QString tempPath(const QString &name) const;
    Q_INVOKABLE bool copyFile(const QString &from, const QString &to) const;
    Q_INVOKABLE bool writePdf(const QString &imagePath, const QString &pdfPath) const;

    // Assets. mediaInfo copies an image or video into the project (if it is
    // not there yet) and returns rel, type ("image"/"video"), width, height.
    Q_INVOKABLE QVariantMap mediaInfo(const QString &pathOrUrl);
    Q_INVOKABLE bool isMediaFile(const QString &pathOrUrl) const;

    // A note for display: a list of
    //   {kind: "text", html}         rich text, images scaled to maxWidth
    //   {kind: "video", url, name}   a video on a line of its own
    //   {kind: "code", html, code, language}  a fenced code block
    //   {kind: "embed", target, line} an ![[embedded]] note preview
    // Tasks become task:<n> links, [[wiki links]] note:<title> links, and
    // occurrences of `highlight` get highlightColor behind them.
    // The images, videos and files the note with `noteId` shows, then
    // those of the other notes in reading order: name (the alt text, or the
    // file name), file, path (as written), url, kind (image, video, file),
    // noteId, noteTitle, current (in that note), at (where its Markdown
    // starts in the note's text)
    // `currentText`: the note's text as being edited, which may hold media
    // not saved to it yet
    Q_INVOKABLE QVariantList mediaList(const QString &noteId, const QString &currentText = QString()) const;
    struct Media {
        QString name;
        QString file;
        QString path;
        QString absolute;
        QString kind;
        qsizetype at = 0;
    };
    QList<Media> mediaOf(const QString &markdown) const;
    // [text](target) and ![alt](target): 1 the "!", 2 the text, 3 the target
    static const QRegularExpression &markdownLink();
    // Every medium of the project's notes; rebuilt after text changes
    const QList<Media> &projectMedia() const;
    mutable QList<Media> m_projectMedia;
    mutable bool m_projectMediaDirty = true;
    // Media names in `markdown` as links to media:<path>, so hovering one in
    // a note shows it; not inside links, images or code
    static QString linkMediaNames(const QString &markdown, const QList<Media> &media);
    // Each media name in `markdown` (by the same rules) as `replace` has it
    static QString replaceMediaNames(const QString &markdown, const QList<Media> &media,
                                     const std::function<QString(const QString &, const Media &)> &replace);
    Q_INVOKABLE QVariantList renderSegments(const QString &markdown, double maxWidth, int pixelSize,
                                            const QVariantMap &colors, const QStringList &highlight = {}) const;
    // What another service knows about a web link (Links::info): a rendered
    // note shows its summary and status after it
    void setLinkInfo(std::function<QVariantMap(const QString &url)> lookup) { m_linkInfo = std::move(lookup); }
    // Shows or hides the preview of the [[link]] on `line` of a note
    Q_INVOKABLE void setEmbed(int row, int line, bool embedded);
    Q_INVOKABLE QString toLocalPath(const QString &pathOrUrl) const;
    Q_INVOKABLE QString exportMarkdown();

    // Templates: built-in ones and those saved to the workspace
    Q_INVOKABLE QVariantList templates(const QString &workspaceRoot) const;
    Q_INVOKABLE QStringList insertTemplate(const QString &path, double cx, double cy);
    Q_INVOKABLE bool saveTemplate(const QStringList &ids, const QString &name, const QString &workspaceRoot);

    // Remembered view: world point at the centre of the viewport plus zoom
    Q_INVOKABLE void setView(double centerX, double centerY, double zoom);

signals:
    void projectChanged();
    void countChanged();
    void undoStateChanged();
    void viewRestored();
    void linksChanged();
    void wikiEdgesChanged();
    void saved();
    // A background download finished: what was put in as `before` (a web
    // image or link) is now `after`, in the notes and in an open editor
    void textReplaced(const QString &before, const QString &after);
    // A note's file was changed outside Cache, and the note took that in:
    // `before` is what it said till then, for an editor open on it
    void noteChangedOnDisk(const QString &id, const QString &before, const QString &after);
    // Notes whose files were deleted outside Cache, taken off the canvas
    // (undo brings them back)
    void notesRemovedOnDisk(int count);

public:
    // For the search, which reads the open project from memory: what is
    // on disk may be up to a save behind
    const QList<BoardItem> &items() const { return m_state.items; }
    static QString titleFor(const BoardItem &item);
    static QString titleForText(const QString &markdown);

private:
    bool valid(int row) const { return row >= 0 && row < m_state.items.size(); }
    // Only the roles that changed: an empty list makes QML treat every role
    // of the item as new, re-running all its bindings
    void emitRow(int row, const QList<int> &roles = {});
    static const QList<int> kTextRoles;     // the text, and the title and search text made of it
    static const QList<int> kGeometryRoles; // where it is and how big
    void emitAll(const QList<int> &roles = {});
    void markDirty();
    void pushUndo(const QString &coalesceKey = {});
    void restore(BoardState state);
    int appendItem(const BoardItem &item);
    void structureChanged(); // links or folds changed
    // Whether a connector makes a branch of the mindmap
    bool branches(const BoardLink &link) const;
    void textsChanged();     // wiki edges may have changed
    void updateDerived();
    QStringList importMedia(const QStringList &paths);
    int placeMediaNote(const QStringList &rels, double cx, double cy);
    void appendMediaToNote(int row, const QStringList &rels);
    // Importing (importer.cpp)
    QStringList insertMime(const QMimeData *mime, double cx, double cy, int targetRow, bool appendText);
    QString markdownFromMime(const QMimeData *mime, bool forEditor, bool *media);
    QString markdownForFile(const QString &abs, bool forEditor);
    QString markdownFromHtml(const QString &html);
    QString webMarkdown(const QUrl &url, const QMimeData *mime, bool *media);
    int placeMarkdownNote(const QString &markdown, double cx, double cy);
    void appendToNote(int row, const QString &markdown);
    double estimateHeight(const QString &markdown, double width) const;
    void fetch(const QUrl &url, qint64 limit, const std::function<void(const QByteArray &, const QString &)> &done);
    void fetchImage(const QString &before, const QUrl &url, const QString &name);
    void fetchTitle(const QString &before, const QUrl &url);
    void replaceInNotes(const QString &before, const QString &after);
    QString saveBytesAsset(const QByteArray &data, const QString &base, const QString &extension);
    double mediaHeight(const QString &rel, double width) const;
    static QString mediaMarkdown(const QString &rel);
    QString resolveLocal(const QString &target) const;
    QString renderHtml(const QString &markdown, double maxWidth, int pixelSize, const QVariantMap &colors,
                       bool forClipboard, const QStringList &highlight = {}, int firstTask = 0) const;
    QString dataUri(const QString &path) const;
    void decorateLinks(QTextDocument &doc, const QVariantMap &colors, int pixelSize) const;
    void decorateDueDates(QTextDocument &doc, const QVariantMap &colors, int pixelSize) const;
    // Formulas ($$, ```math) and Mermaid diagrams: drawn once into Cache's
    // cache folder, as SVG to show at any zoom. Gives url, width, height
    // and error (what wasn't understood).
    QVariantMap figure(const QString &kind, const QString &source, const QVariantMap &colors, int pixelSize) const;
    // The same as a picture `scale` times as large, for the clipboard
    QImage figureImage(const QString &kind, const QString &source, const QVariantMap &colors, int pixelSize,
                       double scale, QSizeF *size) const;
    // A $formula$ in a line: a picture file, its size, and whether it sits
    // centred on the line (else on the baseline)
    struct InlineMath {
        QString path;
        double width = 0;
        double height = 0;
        bool middle = false;
    };
    InlineMath inlineMath(const QString &tex, bool display, const QVariantMap &colors, int pixelSize) const;
    mutable QHash<QByteArray, QVariantMap> m_figures;
    mutable QHash<QByteArray, InlineMath> m_inlineMath;
    QString clipboardHtml(const QString &markdown) const;
    BoardItem makeNote(double x, double y, const QString &text) const;
    QStringList insertState(const BoardState &state, double dx, double dy);
    BoardState stateOf(const QStringList &ids) const;
    int topZ() const;
    int bottomZ() const;
    QString absPath(const QString &rel) const;
    QString importAsset(const QString &absPath);
    QString uniqueAssetPath(const QString &base, const QString &extension) const;
    QString saveImageAsset(const QImage &image, const QString &prefix);
    QSizeF displaySize(const QString &absPath, const QString &type) const;
    void adoptLooseNotes();
    // Watching the project's files (checkDisk)
    void watchProject();
    void rememberWrite(const QString &path, const QByteArray &data);
    bool ownWrite(const QString &path, const QByteArray &data) const;
    static QString mediaType(const QString &path);
    static QJsonObject toJson(const BoardItem &item, bool inlineText);
    static BoardItem itemFromJson(const QJsonObject &o);
    static QJsonObject toJson(const BoardLink &link);
    static BoardLink linkFromJson(const QJsonObject &o);

    QString m_projectPath;
    BoardState m_state;
    QList<BoardItem> &m_items = m_state.items;
    QList<BoardLink> &m_links = m_state.links;
    QList<BoardState> m_undo;
    QList<BoardState> m_redo;
    QString m_lastUndoKey;
    QHash<QString, QString> m_savedTexts; // note id -> text last written to disk
    bool m_dirty = false;
    bool m_hasView = false;
    double m_viewX = 0;
    double m_viewY = 0;
    double m_viewZoom = 1;
    QTimer m_saveTimer;
    // Autosaves write their files here, one after the other, so saving
    // (which syncs every file to disk) never holds up typing
    QThreadPool m_writer;
    struct FileWrite {
        QString path;
        QByteArray data;
        bool remove = false;
    };
    // What has changed since the last save, as files to write or remove;
    // the model counts as saved from here on
    QList<FileWrite> takeWrites();
    static bool writeFiles(const QList<FileWrite> &writes);
    void saveInBackground();
    mutable QHash<QString, QSizeF> m_imageSizes;
    QFileSystemWatcher *m_watcher = nullptr;
    QTimer m_diskTimer;
    // The last few contents Cache wrote to each file, so its own saves
    // aren't taken for changes from outside
    QHash<QString, QList<QByteArray>> m_recentWrites;
    // When each file was last seen as it is: path -> modified time and size
    QHash<QString, QPair<QDateTime, qint64>> m_diskStamps;
    QNetworkAccessManager *m_network = nullptr;
    std::function<QVariantMap(const QString &)> m_linkInfo;

    // Derived from items and links, rebuilt by updateDerived()
    QSet<QString> m_hidden;
    QHash<QString, int> m_descendants;
    QHash<QString, int> m_childCount;
    QHash<QString, QString> m_sectionOf;
    QHash<QString, int> m_sectionOrder;
    QHash<QString, int> m_sectionDepth; // a section's: how many sections it lies in
    QHash<QString, int> m_readingOrder;
    QVariantList m_wikiEdges;
};
