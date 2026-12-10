#include "boardmodel.h"

#include <QClipboard>
#include <QDirIterator>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonObject>
#include <QMimeData>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QBuffer>
#include <QImage>
#include <QSignalSpy>
#include <QTest>
#include <QTextDocumentFragment>

// Serves /page (an HTML page with a title) and /pic.png on localhost
class TinyServer : public QTcpServer
{
public:
    TinyServer()
    {
        listen(QHostAddress::LocalHost);
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, socket, [socket] {
                    const QByteArray request = socket->readAll();
                    QByteArray body, type = "text/html";
                    if (request.startsWith("GET /pic.png")) {
                        QImage image(8, 6, QImage::Format_RGB32);
                        image.fill(Qt::red);
                        QBuffer buffer(&body);
                        buffer.open(QIODevice::WriteOnly);
                        image.save(&buffer, "PNG");
                        type = "image/png";
                    } else {
                        body = "<html><head><title>Hello &amp; welcome</title></head><body>x</body></html>";
                    }
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: " + type + "\r\nContent-Length: "
                                  + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
                    socket->disconnectFromHost();
                });
            }
        });
    }
    QString url(const char *path) const { return QStringLiteral("http://127.0.0.1:%1%2").arg(serverPort()).arg(QLatin1String(path)); }
};

class TestBoard : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_dir;

    QString project(const char *name)
    {
        const QString path = m_dir.filePath(QString::fromLatin1(name));
        QDir().mkpath(path);
        return path;
    }

private slots:
    // The fonts the app ships with. Qt's Markdown writer asks the font
    // system whether text is bold, and the offscreen platform on Windows
    // finds no fonts of its own.
    void initTestCase()
    {
        QDirIterator fonts(QStringLiteral(CACHE_FONT_DIR), {QStringLiteral("*.ttf")});
        int loaded = 0;
        while (fonts.hasNext())
            loaded += QFontDatabase::addApplicationFont(fonts.next()) >= 0;
        QVERIFY(loaded > 0);
        QFont font(QStringLiteral("Inter"));
        font.setPixelSize(14);
        QGuiApplication::setFont(font);
    }

    // Autosaves write in the background; anything that reads the files
    // (save, loading another project, quitting) waits for them
    void autosaveInBackground()
    {
        const QString path = project("autosave");
        const auto noteText = [&](const QString &id) {
            QFile f(path + QStringLiteral("/notes/%1.md").arg(id));
            return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
        };
        BoardModel board;
        board.load(path);
        const int row = board.addNote(0, 0, QStringLiteral("# First"));
        const QString id = board.get(row).value("id").toString();
        QSignalSpy saved(&board, &BoardModel::saved);
        // The save timer's work, as typing pauses
        board.setText(row, QStringLiteral("# Second"));
        QTRY_COMPARE_WITH_TIMEOUT(noteText(id), QStringLiteral("# Second"), 5000);
        QTRY_VERIFY(saved.count() > 0);

        // An explicit save is done when it returns, background writes first
        board.setText(row, QStringLiteral("# Third"));
        board.save();
        QCOMPARE(noteText(id), QStringLiteral("# Third"));

        // Switching projects writes the old one before reading the new
        board.setText(row, QStringLiteral("# Fourth"));
        board.load(project("autosave-other"));
        QCOMPARE(noteText(id), QStringLiteral("# Fourth"));
    }

    void linksPersist()
    {
        const QString path = project("links");
        QString a, b;
        {
            BoardModel board;
            board.load(path);
            a = board.get(board.addNote(0, 0, QStringLiteral("# A"))).value("id").toString();
            b = board.get(board.addNote(400, 0, QStringLiteral("# B"))).value("id").toString();
            const QString link = board.addLink(a, b);
            QVERIFY(!link.isEmpty());
            board.setLink(link, {{QStringLiteral("label"), QStringLiteral("leads to")},
                                 {QStringLiteral("style"), QStringLiteral("elbow")}});
            board.addItem(QStringLiteral("shape"), 0, 300, 100, 60, QStringLiteral("diamond"), QStringLiteral("Why?"));
            board.save();
        }
        BoardModel board;
        board.load(path);
        QCOMPARE(board.count(), 3);
        QCOMPARE(board.linksVariant().size(), 1);
        const QVariantMap link = board.linksVariant().first().toMap();
        QCOMPARE(link.value("from").toString(), a);
        QCOMPARE(link.value("label").toString(), QStringLiteral("leads to"));
        QCOMPARE(link.value("style").toString(), QStringLiteral("elbow"));
        const int shape = board.indexOf(board.itemsIn(-10, 290, 200, 100).value(0));
        QCOMPARE(board.get(shape).value("shape").toString(), QStringLiteral("diamond"));
        QCOMPARE(board.get(shape).value("text").toString(), QStringLiteral("Why?"));
    }

    void richTextFromOtherApps()
    {
        BoardModel board;
        board.load(project("html"));
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        const QString html = QStringLiteral("<p>Hello <b>bold</b> and <a href=\"https://qt.io\">a link</a></p>"
                                            "<ul><li>one</li><li>two</li></ul>"
                                            "<table><tr><th>A</th><th>B</th></tr><tr><td>1</td><td>2</td></tr></table>"
                                            "<p><img src=\"data:image/png;base64,%1\"></p>").arg(QString::fromLatin1(png.toBase64()));
        const QStringList ids = board.dropData({{"text/html", html.toUtf8()}, {"text/plain", "Hello bold"}}, 0, 0);
        QCOMPARE(ids.size(), 1);
        const QString md = board.getById(ids.first()).value("text").toString();
        QVERIFY2(md.contains(QStringLiteral("**bold**")), qPrintable(md));
        QVERIFY2(md.contains(QStringLiteral("[a link](https://qt.io)")), qPrintable(md));
        QVERIFY2(md.contains(QStringLiteral("- one")), qPrintable(md));
        QVERIFY2(md.contains(QStringLiteral("|A|B|")) || md.contains(QStringLiteral("| A | B |")), qPrintable(md));
        QVERIFY2(md.contains(QStringLiteral("](assets/paste-")), qPrintable(md)); // the image, saved
    }

    void spreadsheetCells()
    {
        BoardModel board;
        board.load(project("cells"));
        // Spreadsheets also offer a picture of the cells: the table wins
        QImage image(4, 4, QImage::Format_RGB32);
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        const QStringList ids = board.dropData({{"text/plain", "Item\tCost\nTea\t3\n"}, {"image/png", png}}, 0, 0);
        QCOMPARE(board.getById(ids.first()).value("text").toString().trimmed(),
                 QStringLiteral("| Item | Cost |\n|---|---|\n| Tea | 3 |"));
    }

    void filesOfAnyKind()
    {
        const QString path = project("files");
        BoardModel board;
        board.load(path);
        const QString pdf = m_dir.filePath("report.pdf");
        QFile f(pdf);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("%PDF-1.4 fake");
        f.close();
        const QString csv = m_dir.filePath("sales.csv");
        QFile c(csv);
        QVERIFY(c.open(QIODevice::WriteOnly));
        c.write("Month,Total\nJan,10\nFeb,12\n");
        c.close();
        const int row = board.importUrls({QUrl::fromLocalFile(pdf), QUrl::fromLocalFile(csv)}, 0, 0);
        QVERIFY(row >= 0);
        QCOMPARE(board.count(), 2); // the table a note of its own, the PDF in another
        QString attachment, table;
        for (int i = 0; i < board.count(); ++i) {
            const QString text = board.get(i).value("text").toString();
            (text.contains(QStringLiteral("report.pdf")) ? attachment : table) = text;
        }
        QCOMPARE(attachment.trimmed(), QStringLiteral("[report.pdf](assets/report.pdf)"));
        QCOMPARE(BoardModel::titleForText(attachment), QStringLiteral("report.pdf"));
        QCOMPARE(BoardModel::titleForText(table), QStringLiteral("sales"));
        QCOMPARE(BoardModel::titleForText(QStringLiteral("| Region | Q1 |\n|---|---|\n| N | 1 |")),
                 QStringLiteral("Region · Q1"));
        QCOMPARE(BoardModel::titleForText(QStringLiteral("See [[Plan]] and [the docs](https://x.org)")),
                 QStringLiteral("See Plan and the docs"));
        QVERIFY(QFile::exists(path + QStringLiteral("/assets/report.pdf")));
        QVERIFY(table.contains(QStringLiteral("| Jan | 10 |")));
        const QVariantMap file = board.renderSegments(attachment, 300, 14, {}).first().toMap();
        QCOMPARE(file.value("kind").toString(), QStringLiteral("file"));
        QCOMPARE(file.value("extension").toString(), QStringLiteral("PDF"));
        QVERIFY(file.value("size").toString().contains(QStringLiteral("bytes")));
        // Into a note being edited: the same Markdown
        QCOMPARE(board.filesMarkdown({QUrl::fromLocalFile(pdf)}), QStringLiteral("[report.pdf](assets/report.pdf)"));
    }

    void webLinksAndImages()
    {
        TinyServer server;
        BoardModel board;
        board.load(project("web"));
        const QString page = server.url("/page");
        // On the canvas, a page on its own is a link card
        QStringList ids = board.dropData({{"text/uri-list", (page + "\r\n").toUtf8()}}, 0, 0);
        QCOMPARE(board.getById(ids.first()).value("type").toString(), QStringLiteral("link"));
        QCOMPARE(board.getById(ids.first()).value("text").toString(), page);
        ids = board.dropData({{"text/plain", "https://example.atlassian.net/browse/IDS5-1341"}}, 0, 0);
        QCOMPARE(board.getById(ids.first()).value("type").toString(), QStringLiteral("link"));

        // Onto a note, it is a link in it: titled once the page is fetched
        const int note = board.addNote(600, 0, QStringLiteral("# Links"));
        const auto text = [&] { return board.get(note).value("text").toString(); };
        board.dropData({{"text/uri-list", (page + "\r\n").toUtf8()}}, 0, 0, note);
        QVERIFY(text().contains(QStringLiteral("[%1](%1)").arg(page)));
        QTRY_VERIFY(text().contains(QStringLiteral("[Hello & welcome](%1)").arg(page)));
        // A link with a name in the drag keeps it
        board.dropData({{"text/uri-list", page.toUtf8()},
                        {"text/html", QStringLiteral("<a href=\"%1\">Named</a>").arg(page).toUtf8()}}, 0, 0, note);
        QVERIFY(text().contains(QStringLiteral("[Named](%1)").arg(page)));
        // An issue: named by its key at once, never by its sign-in page
        board.dropData({{"text/plain", "https://example.atlassian.net/browse/IDS5-1341"}}, 0, 0, note);
        QVERIFY(text().contains(QStringLiteral("[IDS5-1341](https://example.atlassian.net/browse/IDS5-1341)")));
        board.dropData({{"text/plain", "https://example.atlassian.net/jira/software/projects/IDS5/"
                                       "boards/7?selectedIssue=IDS5-99"}}, 0, 0, note);
        QVERIFY(text().contains(QStringLiteral("[IDS5-99](")));

        // An image: fetched into assets, on the canvas too
        ids = board.dropData({{"text/uri-list", server.url("/pic.png").toUtf8()}}, 0, 0);
        QTRY_VERIFY(board.getById(ids.first()).value("text").toString().contains(QStringLiteral("](assets/pic.png)")));
        // One that can't be had: a link to it
        ids = board.dropData({{"text/plain", "http://127.0.0.1:1/gone.png"}}, 0, 0);
        QTRY_COMPARE(board.getById(ids.first()).value("text").toString().trimmed(),
                     QStringLiteral("[gone.png](http://127.0.0.1:1/gone.png)"));
    }

    void linkCardsKeepTheirAddress()
    {
        const QString dir = project("linkcard");
        {
            BoardModel board;
            board.load(dir);
            board.addItem(QStringLiteral("link"), 10, 20, 320, 200, {}, QStringLiteral("https://example.org/a"));
            board.save();
        }
        QFile file(dir + QStringLiteral("/canvas.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonObject item = QJsonDocument::fromJson(file.readAll()).object().value("items").toArray().first().toObject();
        QCOMPARE(item.value("type").toString(), QStringLiteral("link"));
        QCOMPARE(item.value("url").toString(), QStringLiteral("https://example.org/a"));
        QVERIFY(!item.contains("text"));
        BoardModel again;
        again.load(dir);
        QCOMPARE(again.get(0).value("text").toString(), QStringLiteral("https://example.org/a"));
    }

    void arrangeAndJustify()
    {
        BoardModel board;
        board.load(project("arrange"));
        // Reading order: a, b on top, c below
        const int c = board.addNote(0, 300, QStringLiteral("c"), 200, 100);
        const int b = board.addNote(260, 10, QStringLiteral("b"), 160, 120);
        const int a = board.addNote(0, 0, QStringLiteral("a"), 200, 150);
        const QString ia = board.get(a).value("id").toString(), ib = board.get(b).value("id").toString(),
                      ic = board.get(c).value("id").toString();
        const QStringList ids{ic, ib, ia};
        const auto at = [&](const QString &id) {
            const QVariantMap it = board.getById(id);
            return QPointF(it.value("x").toDouble(), it.value("y").toDouble());
        };
        board.arrange(ids, QStringLiteral("row"));
        QCOMPARE(at(ia), QPointF(0, 0));
        QCOMPARE(at(ib), QPointF(224, 0));
        QCOMPARE(at(ic), QPointF(408, 0));
        board.arrange(ids, QStringLiteral("column"));
        QCOMPARE(at(ib), QPointF(0, 174));
        QCOMPARE(at(ic), QPointF(0, 318));
        // A grid of two columns, each as wide as its widest
        board.arrange(ids, QStringLiteral("grid"));
        QCOMPARE(at(ia), QPointF(0, 0));
        QCOMPARE(at(ib), QPointF(224, 0));
        QCOMPARE(at(ic), QPointF(0, 174));
        board.justify(ids, true);
        for (const QString &id : ids)
            QCOMPARE(board.getById(id).value("w").toDouble(), 384.0);
        QCOMPARE(at(ib).x(), 0.0);
        // One undo each
        board.undo();
        QCOMPARE(at(ib), QPointF(224, 0));
    }

    void copyAndMoveIsOneUndo()
    {
        BoardModel board;
        board.load(project("copymove"));
        const int row = board.addNote(0, 0, QStringLiteral("x"));
        const QString id = board.get(row).value("id").toString();
        const QStringList copies = board.duplicateItems({id});
        QVERIFY(board.moveItems({QVariantMap{{"id", copies.first()}, {"x", 500}, {"y", 0}}}));
        board.mergeUndo();
        QCOMPARE(board.rowCount(), 2);
        board.undo();
        QCOMPARE(board.rowCount(), 1);
        // Nothing moved: nothing to merge
        QVERIFY(!board.moveItems({QVariantMap{{"id", id}, {"x", 0}, {"y", 0}}}));
    }

    void linksShowWhatTheirServiceKnows()
    {
        BoardModel board;
        board.load(project("linkinfo"));
        const QString issue = QStringLiteral("https://example.atlassian.net/browse/IDS5-7");
        QStringList asked;
        board.setLinkInfo([&](const QString &url) -> QVariantMap {
            asked << url;
            if (url != issue)
                return {};
            return {{"title", "IDS5-7"}, {"summary", "Fix the crash"}, {"status", "In Progress"}, {"tone", "progress"}};
        });
        const auto html = [&](const QString &md) {
            QString all;
            for (const QVariant &v : board.renderSegments(md, 400, 14, {}))
                all += v.toMap().value("html").toString();
            return QTextDocumentFragment::fromHtml(all).toPlainText();
        };
        // Named by its key: the summary and status after it (the label's
        // no-break spaces read as spaces)
        QCOMPARE(html(QStringLiteral("See [IDS5-7](%1).").arg(issue)),
                 QStringLiteral("See IDS5-7 Fix the crash  IN PROGRESS ."));
        // Named otherwise: its status only
        QCOMPARE(html(QStringLiteral("[the crash](%1) **[IDS5-8](https://example.org/x)**").arg(issue)),
                 QStringLiteral("the crash  IN PROGRESS  IDS5-8"));
        QVERIFY(asked.contains(QStringLiteral("https://example.org/x")));
        // A bare address: the title instead; a page (no status) adds no excerpt
        const QString page = QStringLiteral("https://example.atlassian.net/wiki/spaces/A/pages/1/x");
        board.setLinkInfo([&](const QString &url) -> QVariantMap {
            asked << url;
            if (url == issue)
                return {{"title", "IDS5-7"}, {"summary", "Fix the crash"}, {"status", "Done"}, {"tone", "done"}};
            if (url == page)
                return {{"title", "Variables"}, {"summary", "A long excerpt"}};
            return {};
        });
        QCOMPARE(html(QStringLiteral("<%1> and <%2>").arg(issue, page)),
                 QStringLiteral("IDS5-7 Fix the crash  DONE  and Variables"));
        QVERIFY(board.renderSegments(QStringLiteral("<%1>").arg(page), 400, 14, {}).first().toMap()
                    .value("html").toString().contains(QStringLiteral("href=\"%1\"").arg(page)));

        // Copies stay as written
        asked.clear();
        const int row = board.addNote(0, 0, QStringLiteral("[IDS5-7](%1)").arg(issue));
        board.copyToClipboard(row);
        QVERIFY(!QGuiApplication::clipboard()->mimeData()->html().contains(QStringLiteral("Fix the crash")));
        QVERIFY(asked.isEmpty());
    }

    void ownNotesPasteBackAsTheyAre()
    {
        BoardModel board;
        board.load(project("own"));
        const int row = board.addNote(0, 0, QStringLiteral("# Own\n\n- [ ] task with **bold**"));
        board.setGeometry(row, 0, 0, 512, 333);
        board.setColorOf({board.get(row).value("id").toString()}, QStringLiteral("green"));
        board.copyToClipboard(row);
        QCOMPARE(board.clipboardMarkdown(), QString()); // the editor pastes the text itself
        const QStringList ids = board.pasteFromClipboard(500, 0);
        QCOMPARE(ids.size(), 1);
        const QVariantMap pasted = board.getById(ids.first());
        QCOMPARE(pasted.value("text").toString().trimmed(), QStringLiteral("# Own\n\n- [ ] task with **bold**"));
        // The same note, not a new one made from its text
        QCOMPARE(pasted.value("w").toDouble(), 512.0);
        QCOMPARE(pasted.value("h").toDouble(), 333.0);
        QCOMPARE(pasted.value("color").toString(), QStringLiteral("green"));
        QVERIFY(ids.first() != board.get(row).value("id").toString());
    }

    void reverseConnection()
    {
        BoardModel board;
        board.load(project("reverse"));
        const QString a = board.get(board.addNote(0, 0, QStringLiteral("A"))).value("id").toString();
        const QString b = board.get(board.addNote(400, 0, QStringLiteral("B"))).value("id").toString();
        const QString ab = board.addLink(a, b);
        // B to A along the same route: the same connector, arrows both ways
        QCOMPARE(board.addLink(b, a), ab);
        QCOMPARE(board.linksVariant().size(), 1);
        QCOMPARE(board.linksVariant().first().toMap().value("arrow").toString(), QStringLiteral("both"));
        // Along other sides: a connector of its own
        const QString other = board.addLink(b, a, QStringLiteral("bottom"), QStringLiteral("left"));
        QVERIFY(!other.isEmpty() && other != ab);
        QCOMPARE(board.linksVariant().size(), 2);
        // Twice the same: still two
        QCOMPARE(board.addLink(b, a, QStringLiteral("bottom"), QStringLiteral("left")), other);
        QCOMPARE(board.linksVariant().size(), 2);
    }

    void loopsAndSides()
    {
        const QString path = project("loops");
        QString a, loop;
        {
            BoardModel board;
            board.load(path);
            a = board.get(board.addNote(0, 0, QStringLiteral("A"))).value("id").toString();
            loop = board.addLink(a, a, QStringLiteral("right"), QStringLiteral("top"));
            QVERIFY(!loop.isEmpty());
            QVERIFY(board.addLink(a, a, QStringLiteral("middle"), {}).isEmpty()); // no such side
            // A loop is no mindmap branch
            QCOMPARE(board.childrenOf(a), QStringList());
            QCOMPARE(board.parentOf(a), QString());
            QCOMPARE(board.data(board.index(0), BoardModel::ChildCountRole).toInt(), 0);
            board.save();
        }
        BoardModel board;
        board.load(path);
        const QVariantMap link = board.linksVariant().first().toMap();
        QCOMPARE(link.value("from").toString(), a);
        QCOMPARE(link.value("to").toString(), a);
        QCOMPARE(link.value("fromSide").toString(), QStringLiteral("right"));
        QCOMPARE(link.value("toSide").toString(), QStringLiteral("top"));
    }

    void moveAnEnd()
    {
        BoardModel board;
        board.load(project("relink"));
        const QString a = board.get(board.addNote(0, 0, QStringLiteral("A"))).value("id").toString();
        const QString b = board.get(board.addNote(400, 0, QStringLiteral("B"))).value("id").toString();
        const QString c = board.get(board.addNote(0, 400, QStringLiteral("C"))).value("id").toString();
        const QString link = board.addLink(a, b);
        board.setLink(link, {{"to", c}, {"toSide", "left"}, {"fromSide", "bottom"}});
        QVariantMap l = board.linksVariant().first().toMap();
        QCOMPARE(l.value("to").toString(), c);
        QCOMPARE(l.value("toSide").toString(), QStringLiteral("left"));
        QCOMPARE(board.childrenOf(a), QStringList{c});
        board.setLink(link, {{"to", "no such item"}});
        QCOMPARE(board.linksVariant().first().toMap().value("to").toString(), c);
        board.undo(); // the move of both ends was one step
        QCOMPARE(board.linksVariant().first().toMap().value("to").toString(), b);
    }

    void removingAnItemRemovesItsLinks()
    {
        BoardModel board;
        board.load(project("remove"));
        const QString a = board.get(board.addNote(0, 0, QStringLiteral("A"))).value("id").toString();
        const QString b = board.get(board.addNote(400, 0, QStringLiteral("B"))).value("id").toString();
        board.addLink(a, b);
        board.removeItems({b});
        QCOMPARE(board.linksVariant().size(), 0);
        board.undo();
        QCOMPARE(board.count(), 2);
        QCOMPARE(board.linksVariant().size(), 1);
    }

    void mindmap()
    {
        BoardModel board;
        board.load(project("mindmap"));
        const QString root = board.get(board.addNote(0, 0, QStringLiteral("# Root"))).value("id").toString();
        const QString c1 = board.addChild(root);
        const QString c2 = board.addChild(root);
        const QString sibling = board.addSibling(c1);
        QCOMPARE(board.parentOf(c1), root);
        QCOMPARE(board.parentOf(sibling), root);
        // c1, then its new sibling right under it, then c2 moved down
        QCOMPARE(board.childrenOf(root), (QStringList{c1, sibling, c2}));
        QVERIFY(board.getById(c1).value("x").toDouble() > board.getById(root).value("w").toDouble());

        board.toggleCollapsed(root);
        QVERIFY(board.getById(c1).value("hidden").toBool());
        QCOMPARE(board.data(board.index(board.indexOf(root)), BoardModel::DescendantsRole).toInt(), 3);
        board.toggleCollapsed(root);
        QVERIFY(!board.getById(c1).value("hidden").toBool());
    }

    void tidy()
    {
        BoardModel board;
        board.load(project("tidy"));
        const QString root = board.get(board.addNote(0, 0, QStringLiteral("# Root"))).value("id").toString();
        QStringList kids;
        for (int i = 0; i < 3; ++i)
            kids << board.addChild(root);
        // Scatter them, then tidy
        board.moveItems({QVariantMap{{"id", kids[0]}, {"x", 900.0}, {"y", -700.0}},
                         QVariantMap{{"id", kids[2]}, {"x", -300.0}, {"y", 50.0}}});
        board.tidy(root);
        const double x0 = board.getById(kids[0]).value("x").toDouble();
        for (const QString &kid : kids)
            QCOMPARE(board.getById(kid).value("x").toDouble(), x0);
        const QVariantMap r = board.getById(root);
        QVERIFY(x0 >= r.value("x").toDouble() + r.value("w").toDouble());
        // Children keep their order (kids[0] was dragged to the top, kids[2]
        // above kids[1]), centred on the root and without overlapping
        const QStringList order = board.childrenOf(root);
        QCOMPARE(order, (QStringList{kids[0], kids[2], kids[1]}));
        const double top = board.getById(order.first()).value("y").toDouble();
        const QVariantMap last = board.getById(order.last());
        const double bottom = last.value("y").toDouble() + last.value("h").toDouble();
        QCOMPARE(qRound((top + bottom) / 2), qRound(r.value("y").toDouble() + r.value("h").toDouble() / 2));
        for (int i = 1; i < order.size(); ++i) {
            const QVariantMap above = board.getById(order.at(i - 1));
            QVERIFY(board.getById(order.at(i)).value("y").toDouble()
                    >= above.value("y").toDouble() + above.value("h").toDouble());
        }
    }

    // A note dragged out to a size, and one at the usual size
    // A whole note as a task: open, done, or none; kept with the project
    void noteAsTask()
    {
        const QString path = project("notetask");
        QString id;
        {
            BoardModel board;
            board.load(path);
            const int row = board.addNote(0, 0, QStringLiteral("# Write the report"));
            id = board.get(row).value("id").toString();
            QCOMPARE(board.get(row).value("task").toString(), QString());
            board.setNoteTask(row, QStringLiteral("open"));
            board.setNoteTask(row, QStringLiteral("done"));
            QCOMPARE(board.get(row).value("task").toString(), QStringLiteral("done"));
            board.undo(); // one step each
            QCOMPARE(board.get(row).value("task").toString(), QStringLiteral("open"));
            board.setNoteTask(row, QStringLiteral("nonsense")); // none
            QCOMPARE(board.get(row).value("task").toString(), QString());
            board.setNoteTask(row, QStringLiteral("done"));
            board.save();
        }
        BoardModel board;
        board.load(path);
        QCOMPARE(board.getById(id).value("task").toString(), QStringLiteral("done"));
        // Only notes are tasks
        const int shape = board.addItem(QStringLiteral("shape"), 0, 300, 100, 60, QStringLiteral("rect"), QStringLiteral("x"));
        board.setNoteTask(shape, QStringLiteral("open"));
        QCOMPARE(board.get(shape).value("task").toString(), QString());
    }

    void addNoteWithSize()
    {
        BoardModel board;
        board.load(project("notesize"));
        const int sized = board.addNote(10, 20, QString(), 500, 150);
        QCOMPARE(board.get(sized).value("x").toDouble(), 10.0);
        QCOMPARE(board.get(sized).value("w").toDouble(), 500.0);
        QCOMPARE(board.get(sized).value("h").toDouble(), 150.0);
        const int usual = board.addNote(0, 0);
        QCOMPARE(board.get(usual).value("w").toDouble(), 340.0);
        QCOMPARE(board.get(usual).value("h").toDouble(), 200.0);
        // One undo step each
        board.undo();
        QCOMPARE(board.count(), 1);
        board.undo();
        QCOMPARE(board.count(), 0);
    }

    void matchSize()
    {
        BoardModel board;
        board.load(project("match"));
        const auto id = [&](int row) { return board.get(row).value("id").toString(); };
        const int source = board.addNote(0, 0, QStringLiteral("Source"));
        board.setGeometry(source, 0, 0, 400, 250);
        const int a = board.addNote(500, 0, QStringLiteral("A"));
        board.setGeometry(a, 500, 0, 200, 100);
        const int b = board.addNote(800, 0, QStringLiteral("B"));
        board.setGeometry(b, 800, 0, 300, 120);
        const QStringList ids{id(source), id(a), id(b)};

        QVERIFY(board.matchSize(ids, id(source), QStringLiteral("width")));
        QCOMPARE(board.get(a).value("w").toDouble(), 400.0);
        QCOMPARE(board.get(a).value("h").toDouble(), 100.0); // only the width
        QCOMPARE(board.get(b).value("w").toDouble(), 400.0);
        QCOMPARE(board.get(a).value("x").toDouble(), 500.0); // stays where it was

        QVERIFY(board.matchSize(ids, id(source), QStringLiteral("size")));
        QCOMPARE(board.get(b).value("h").toDouble(), 250.0);
        QVERIFY(!board.matchSize(ids, id(source), QStringLiteral("size"))); // nothing left to do

        // One undo step each
        board.undo();
        QCOMPARE(board.get(b).value("h").toDouble(), 120.0);
        QCOMPARE(board.get(b).value("w").toDouble(), 400.0);
        board.undo();
        QCOMPARE(board.get(b).value("w").toDouble(), 300.0);
    }

    void alignAndDistribute()
    {
        BoardModel board;
        board.load(project("align"));
        QStringList ids;
        for (double x : {0.0, 150.0, 1000.0})
            ids << board.get(board.addNote(x, x / 10, QStringLiteral("n"))).value("id").toString();
        board.align(ids, QStringLiteral("top"));
        for (const QString &id : ids)
            QCOMPARE(board.getById(id).value("y").toDouble(), 0.0);
        board.distribute(ids, true);
        const double w = board.getById(ids[0]).value("w").toDouble();
        const double gap1 = board.getById(ids[1]).value("x").toDouble() - w;
        const double gap2 = board.getById(ids[2]).value("x").toDouble() - board.getById(ids[1]).value("x").toDouble() - w;
        QCOMPARE(qRound(gap1), qRound(gap2));
        // One undo step each
        board.undo();
        QCOMPARE(board.getById(ids[1]).value("x").toDouble(), 150.0);
    }

    void tasks()
    {
        BoardModel board;
        board.load(project("tasks"));
        const int row = board.addNote(0, 0, QStringLiteral("- [ ] a\n- [ ] b"));
        board.toggleTask(row, 1);
        QCOMPARE(board.get(row).value("text").toString(), QStringLiteral("- [ ] a\n- [x] b"));
        const QVariantList segments = board.renderSegments(board.get(row).value("text").toString(), 300, 14, {});
        QCOMPARE(segments.size(), 1);
        const QString html = segments.first().toMap().value("html").toString();
        QVERIFY(html.contains(QStringLiteral("task:0")));
        QVERIFY(html.contains(QStringLiteral("task:1")));
        QVERIFY(html.contains(QStringLiteral("☑")));
    }

    // Formulas and Mermaid diagrams: pictures in the note; tags and due
    // days marked in its text
    void figuresTagsAndDueDays()
    {
        BoardModel board;
        board.load(project("figures"));
        const QString md = QStringLiteral(
            "# T #idea\n\nInline $a_i^2$ and $5 or $10.\n\n$$\n\\frac{1}{2}\n$$\n\n"
            "```mermaid\ngraph LR\n  A --> B\n```\n\n```mermaid\npie\n```\n\n- [ ] ship @2020-01-01\n");
        const QVariantList segments = board.renderSegments(md, 300, 14, {});
        QStringList kinds;
        for (const QVariant &s : segments)
            kinds << s.toMap().value("kind").toString();
        QCOMPARE(kinds, (QStringList{"text", "figure", "figure", "code", "text"}));
        const QString html = segments.at(0).toMap().value("html").toString();
        QVERIFY(html.contains(QStringLiteral("<a href=\"tag:idea\" style=\"text-decoration:none\">")));
        QVERIFY(html.contains(QStringLiteral(".png"))); // the formula
        QVERIFY(html.contains(QStringLiteral("$5 or $10"))); // amounts stay
        const QVariantMap math = segments.at(1).toMap();
        QCOMPARE(math.value("figure").toString(), QStringLiteral("math"));
        QVERIFY(QFile::exists(math.value("path").toString()));
        QVERIFY(math.value("width").toDouble() > 5);
        const QVariantMap diagram = segments.at(2).toMap();
        QCOMPARE(diagram.value("figure").toString(), QStringLiteral("mermaid"));
        QFile svg(diagram.value("path").toString());
        QVERIFY(svg.open(QIODevice::ReadOnly));
        QVERIFY(svg.readAll().contains("<svg"));
        // A kind not drawn: its code, and why
        QVERIFY(!segments.at(3).toMap().value("error").toString().isEmpty());
        // A day gone by: said in words
        QVERIFY(segments.at(4).toMap().value("html").toString().contains(QStringLiteral("due ")));
    }

    void segments()
    {
        BoardModel board;
        board.load(project("segments"));
        const QString md = QStringLiteral("# T\n\n- [ ] first\n\n```cpp\nint x;\n```\n\n- [ ] second\n\n![[Other note]]\n\nSee [[Other note]].");
        const QVariantList segments = board.renderSegments(md, 300, 14, {});
        QStringList kinds;
        for (const QVariant &s : segments)
            kinds << s.toMap().value("kind").toString();
        QCOMPARE(kinds, (QStringList{"text", "code", "text", "embed", "text"}));
        // Task numbers carry on across the code block
        QVERIFY(segments.at(2).toMap().value("html").toString().contains(QStringLiteral("task:1")));
        QCOMPARE(segments.at(1).toMap().value("language").toString(), QStringLiteral("cpp"));
        QCOMPARE(segments.at(3).toMap().value("target").toString(), QStringLiteral("Other note"));
        QVERIFY(segments.at(3).toMap().value("expanded").toBool());
        QVERIFY(segments.at(4).toMap().value("html").toString().contains(QStringLiteral("note:Other%20note")));
        // The paragraph after a list of tasks is none
        const QString after = board.renderSegments(QStringLiteral("- [x] done\n\nPlain."), 300, 14, {})
                                  .at(0).toMap().value("html").toString();
        QVERIFY(after.contains(QStringLiteral("task:0")));
        QVERIFY(!after.contains(QStringLiteral("task:1")));
    }

    void wikiEdges()
    {
        BoardModel board;
        board.load(project("wiki"));
        const QString a = board.get(board.addNote(0, 0, QStringLiteral("# Alpha\n\nSee [[Beta]]"))).value("id").toString();
        const QString b = board.get(board.addNote(0, 300, QStringLiteral("# Beta"))).value("id").toString();
        QCOMPARE(board.noteByTitle(QStringLiteral("beta")), b);
        QCOMPARE(board.wikiEdges().size(), 1);
        QCOMPARE(board.wikiEdges().first().toMap().value("from").toString(), a);
        QCOMPARE(board.wikiEdges().first().toMap().value("to").toString(), b);
    }

    void sections()
    {
        BoardModel board;
        board.load(project("sections"));
        const QString section = board.get(board.addItem(QStringLiteral("section"), 0, 0, 500, 400, {}, QStringLiteral("Backlog")))
                                    .value("id").toString();
        const int inside = board.addNote(50, 50, QStringLiteral("in"));
        board.addNote(800, 50, QStringLiteral("out"));
        QCOMPARE(board.contentsOf(section), QStringList{board.get(inside).value("id").toString()});
        QCOMPARE(board.data(board.index(inside), BoardModel::SectionTitleRole).toString(), QStringLiteral("Backlog"));
        // Sections lie under the rest: a click inside one finds the note
        QCOMPARE(board.itemAt(60, 60), inside);
    }

    void copyAndPasteItems()
    {
        BoardModel board;
        board.load(project("copy"));
        const QString a = board.get(board.addNote(0, 0, QStringLiteral("# A"))).value("id").toString();
        const QString b = board.get(board.addNote(400, 0, QStringLiteral("# B"))).value("id").toString();
        board.addLink(a, b);
        board.copyItems({a, b});
        const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
        QVERIFY(mime->hasFormat(QStringLiteral("application/x-cache-items")));
        QVERIFY(mime->html().contains(QStringLiteral("A")));
        const QStringList pasted = board.pasteFromClipboard(1000, 1000);
        QCOMPARE(pasted.size(), 2);
        QCOMPARE(board.count(), 4);
        QCOMPARE(board.linksVariant().size(), 2);
        QCOMPARE(board.getById(pasted.first()).value("text").toString(), QStringLiteral("# A"));
    }

    void templates()
    {
        BoardModel board;
        board.load(project("templates"));
        const QVariantList list = board.templates({});
        QVERIFY(list.size() >= 7);
        const QString kanban = list.first().toMap().value("path").toString();
        const QStringList added = board.insertTemplate(kanban, 0, 0);
        QVERIFY(added.size() >= 4);
        QVERIFY(board.saveTemplate(added, QStringLiteral("Mine"), m_dir.path()));
        QCOMPARE(board.templates(m_dir.path()).size(), list.size() + 1);
    }

    // Notes for a chat's prompt: their Markdown as it is; their text with
    // the media taken out and mentions of them named after the files; the
    // media as files named after the media
    void copyNotes()
    {
        BoardModel board;
        const QString path = project("copynotes");
        board.load(path);
        QDir(path).mkpath("assets");
        QImage blue(8, 8, QImage::Format_RGB32);
        blue.fill(Qt::blue);
        blue.save(path + "/assets/paste-1.png");
        QImage(8, 8, QImage::Format_RGB32).save(path + "/assets/menu.png");
        QImage(8, 8, QImage::Format_RGB32).save(path + "/assets/b.png");
        QFile video(path + "/assets/clip.mp4");
        QVERIFY(video.open(QIODevice::WriteOnly));
        video.close();
        QFile pdf(path + "/assets/spec.pdf");
        QVERIFY(pdf.open(QIODevice::WriteOnly));
        pdf.write("%PDF-1.4");
        pdf.close();

        const QString first = board.get(board.addNote(0, 0, QStringLiteral(
            "# Toolbar bug\n\n![screenshot123](assets/paste-1.png)\n\n![](assets/menu.png)\n\n![clip](assets/clip.mp4)\n\n\n"
            "As screenshot123 shows (and paste-1.png, menu.png), see [[Other]]. The clip shows it too.\n"
            "Inline ![shot](assets/b.png) here, [The spec](assets/spec.pdf), [spec.pdf](assets/spec.pdf), "
            "[Qt](https://qt.io), ![gone](assets/gone.png)"))).value("id").toString();
        const QString second = board.get(board.addNote(0, 600, QStringLiteral("# Second\n\n![shot](assets/menu.png)"))).value("id").toString();

        // Raw: the Markdown as it is
        QVariantMap result = board.copyNotes({first}, QStringLiteral("markdown"));
        QVERIFY(result.value("text").toString().startsWith(QStringLiteral("# Toolbar bug\n\n![screenshot123](assets/paste-1.png)")));
        QCOMPARE(QGuiApplication::clipboard()->mimeData()->text(), result.value("text").toString());

        // Text only
        result = board.copyNotes({first}, QStringLiteral("text"));
        QCOMPARE(result.value("text").toString(), QStringLiteral(
            "# Toolbar bug\n\n"
            "As screenshot123.png shows (and screenshot123.png, menu.png), see Other. The clip shows it too.\n"
            "Inline shot.png here, The spec.pdf, The spec.pdf, [Qt](https://qt.io), ![gone](assets/gone.png)"));
        QVERIFY(!QGuiApplication::clipboard()->mimeData()->hasUrls());
        QCOMPARE(result.value("attachments").toInt(), 4);

        // Media only: copies named after the media, videos left out
        result = board.copyNotes({first, second}, QStringLiteral("media"));
        const QStringList files = result.value("files").toStringList();
        QStringList names;
        for (const QString &f : files)
            names << QFileInfo(f).fileName();
        // menu.png shows in both notes: once
        // A file link's text names its file, as an image's alt text does
        QCOMPARE(names, (QStringList{"screenshot123.png", "menu.png", "shot.png", "The spec.pdf"}));
        QCOMPARE(QImage(files.first()).pixelColor(1, 1), QColor(Qt::blue)); // the right picture
        const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
        QCOMPARE(mime->urls().size(), 4);
        QVERIFY(mime->hasFormat(QStringLiteral("x-special/gnome-copied-files")));
        QVERIFY(!mime->hasFormat(QStringLiteral("text/plain"))); // files only: a chat attaches them

        // Two media of the same name: the second one numbered
        const QString third = board.get(board.addNote(600, 0, QStringLiteral("![shot](assets/b.png) ![shot](assets/paste-1.png)"))).value("id").toString();
        result = board.copyNotes({third}, QStringLiteral("media"));
        names.clear();
        for (const QString &f : result.value("files").toStringList())
            names << QFileInfo(f).fileName();
        QCOMPARE(names, (QStringList{"shot.png", "shot 2.png"}));
        QCOMPARE(board.copyNotes({third}, QStringLiteral("text")).value("text").toString(), QStringLiteral("shot.png shot 2.png"));

        // Fenced code stays as it is written
        const QString code = board.get(board.addNote(1200, 0, QStringLiteral(
            "See screenshot123.\n\n```markdown\n![screenshot123](assets/paste-1.png)\nscreenshot123\n```\n\nscreenshot123 again"))).value("id").toString();
        QCOMPARE(board.copyNotes({first, code}, QStringLiteral("text")).value("text").toString().section(QStringLiteral("\n\n---\n\n"), 1),
                 QStringLiteral("See screenshot123.png.\n\n```markdown\n![screenshot123](assets/paste-1.png)\nscreenshot123\n```\n\n"
                                "screenshot123.png again"));

        // Nothing to copy
        const QString plain = board.get(board.addNote(900, 0, QStringLiteral("Just words"))).value("id").toString();
        QCOMPARE(board.copyNotes({plain}, QStringLiteral("media")).value("attachments").toInt(), 0);
    }

    // Media a note shows, its own first; their names linked in its text
    void mediaReferences()
    {
        BoardModel board;
        const QString path = project("media");
        board.load(path);
        QDir(path).mkpath("assets");
        for (const char *name : {"toolbar.png", "menu.png", "other.png", "paste-1.png"})
            QImage(4, 4, QImage::Format_RGB32).save(path + "/assets/" + name);
        QFile pdf(path + "/assets/spec.pdf");
        QVERIFY(pdf.open(QIODevice::WriteOnly));
        pdf.close();

        const QString a = board.get(board.addNote(0, 0, QStringLiteral(
            "# A\n\n![](assets/toolbar.png)\n\n![screenshot123](assets/paste-1.png)\n\n[spec](assets/spec.pdf) [web](https://x.org)"))).value("id").toString();
        board.addNote(0, 400, QStringLiteral("# B\n\n![other](assets/other.png) ![](assets/gone.png)"));
        const QString c = board.get(board.addNote(400, 0, QStringLiteral("# C\n\n![menu](assets/menu.png)"))).value("id").toString();

        // From C: its own first, then the others in reading order (A, then B)
        const QVariantList list = board.mediaList(c);
        QStringList names;
        for (const QVariant &v : list)
            names << v.toMap().value("name").toString();
        QCOMPARE(names, (QStringList{"menu", "toolbar.png", "screenshot123", "spec", "other"}));
        QVERIFY(list.first().toMap().value("current").toBool());
        QVERIFY(!list.at(1).toMap().value("current").toBool());
        QCOMPARE(list.at(2).toMap().value("file").toString(), QStringLiteral("paste-1.png"));
        QCOMPARE(list.at(2).toMap().value("noteId").toString(), a);
        QCOMPARE(list.at(3).toMap().value("kind").toString(), QStringLiteral("file"));

        // Names in the text become links; the media's own Markdown, other
        // links, code and parts of longer words stay as they are
        const QList<BoardModel::Media> media = board.mediaOf(board.getById(a).value("text").toString());
        QCOMPARE(BoardModel::linkMediaNames(QStringLiteral("As screenshot123 shows, and toolbar.png."), media),
                 QStringLiteral("As [screenshot123](media:assets/paste-1.png) shows, and [toolbar.png](media:assets/toolbar.png)."));
        QCOMPARE(BoardModel::linkMediaNames(QStringLiteral("SCREENSHOT123 and paste-1.png"), media),
                 QStringLiteral("[SCREENSHOT123](media:assets/paste-1.png) and [paste-1.png](media:assets/paste-1.png)"));
        const QString untouched = QStringLiteral("![screenshot123](assets/paste-1.png) `screenshot123` [[screenshot123]] "
                                                 "myscreenshot123 assets/toolbar.png toolbar.pngs");
        QCOMPARE(BoardModel::linkMediaNames(untouched, media), untouched);
        // An image without alt text shows (Qt drops those), but inline code
        // shows what was written
        QString html;
        for (const QVariant &v : board.renderSegments(QStringLiteral("![](assets/other.png) and `![](x.png)`"), 400, 14, {}))
            html += v.toMap().value("html").toString();
        QVERIFY2(html.contains(QStringLiteral("other.png\" alt=\"other.png")) || html.contains(QStringLiteral("alt=\"other.png\"")), qPrintable(html));
        QVERIFY2(html.contains(QStringLiteral("![](x.png)")), qPrintable(html));
        // Generic alt texts aren't names
        const QList<BoardModel::Media> generic = board.mediaOf(QStringLiteral("![image](assets/other.png)"));
        QCOMPARE(BoardModel::linkMediaNames(QStringLiteral("an image of other.png"), generic),
                 QStringLiteral("an image of [other.png](media:assets/other.png)"));
    }

    void copyingLinks()
    {
        BoardModel board;
        board.load(project("links"));
        // In reading order: rows of 120 px, left to right
        const QString jira = board.get(board.addItem("link", 0, 0, 320, 100, {},
                                                     QStringLiteral("https://qt-project.atlassian.net/browse/QTBUG-1"))).value("id").toString();
        const QString gerrit = board.get(board.addItem("link", 400, 0, 320, 100, {},
                                                       QStringLiteral("https://codereview.qt-project.org/c/qt/qtbase/+/600001"))).value("id").toString();
        const QString note = board.get(board.addNote(0, 300, QStringLiteral(
            "# Links\n\nSee [the spec](https://example.org/spec) and https://example.org/b.\n"
            "Again: https://qt-project.atlassian.net/browse/QTBUG-1"), 320, 200)).value("id").toString();
        const QString field = board.get(board.addItem("field", 400, 300, 200, 44, QStringLiteral(":status"),
                                                      QStringLiteral("https://codereview.qt-project.org/c/qt/qtbase/+/600001"))).value("id").toString();
        const QString shape = board.get(board.addItem("shape", 0, 600, 120, 80, QStringLiteral("rect"))).value("id").toString();
        // Each once, the full stop after one left out; nothing from a shape without
        QCOMPARE(board.linksOf({field, shape, note, gerrit, jira}),
                 (QStringList{QStringLiteral("https://qt-project.atlassian.net/browse/QTBUG-1"),
                              QStringLiteral("https://codereview.qt-project.org/c/qt/qtbase/+/600001"),
                              QStringLiteral("https://example.org/spec"), QStringLiteral("https://example.org/b")}));
        QVERIFY(board.linksOf({shape}).isEmpty());

        // An address a line, and titled links
        board.copyLinks({QVariantMap{{"url", QStringLiteral("https://qt-project.atlassian.net/browse/QTBUG-1")},
                                     {"title", QStringLiteral("QTBUG-1 Fix the crash & more")}},
                         QVariantMap{{"url", QStringLiteral("https://example.org/b")}}});
        const QMimeData *data = QGuiApplication::clipboard()->mimeData();
        QCOMPARE(data->text(), QStringLiteral("https://qt-project.atlassian.net/browse/QTBUG-1\nhttps://example.org/b"));
        QVERIFY(data->html().contains(QStringLiteral("<a href=\"https://qt-project.atlassian.net/browse/QTBUG-1\">QTBUG-1 Fix the crash &amp; more</a>")));
        QVERIFY(data->html().contains(QStringLiteral("<a href=\"https://example.org/b\">https://example.org/b</a>")));
    }

    void clipboardHtmlForTeams()
    {
        BoardModel board;
        board.load(project("clip"));
        const int row = board.addNote(0, 0, QStringLiteral("# T\n\n- [x] done\n\n```python\ndef f(): pass\n```\n\nSee [[Other]]"));
        board.copyToClipboard(row);
        const QString html = QGuiApplication::clipboard()->mimeData()->html();
        QVERIFY(html.contains(QStringLiteral("☑")));
        QVERIFY(!html.contains(QStringLiteral("task:")));
        QVERIFY(html.contains(QStringLiteral("<span style=\"color:#cf222e;\">def</span>")));
        QVERIFY(html.contains(QStringLiteral("Other")));
        QVERIFY(!html.contains(QStringLiteral("[[")));
    }

    void namesWithPercentSigns()
    {
        // A name holding %2 stays as it is when made unique
        BoardModel board;
        const QString dir = project("percent");
        board.load(dir);
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(Qt::blue);
        // Two different pictures of the same name (the same one is reused)
        QDir(m_dir.path()).mkpath(QStringLiteral("other"));
        const QString file = m_dir.filePath(QStringLiteral("50%2off.png"));
        const QString other = m_dir.filePath(QStringLiteral("other/50%2off.png"));
        QVERIFY(image.save(file));
        image.fill(Qt::red);
        QVERIFY(image.save(other));
        board.dropData({{"text/uri-list", QUrl::fromLocalFile(file).toEncoded()}}, 0, 0);
        board.dropData({{"text/uri-list", QUrl::fromLocalFile(other).toEncoded()}}, 400, 0);
        QVERIFY(QFileInfo::exists(dir + QStringLiteral("/assets/50%2off.png")));
        QVERIFY(QFileInfo::exists(dir + QStringLiteral("/assets/50%2off-2.png")));
    }

    void foldedSectionsHideWhatTheyHold()
    {
        const QString dir = project("folded");
        QString section, inside, outside;
        {
            BoardModel board;
            board.load(dir);
            section = board.get(board.addItem("section", 0, 0, 600, 400, {}, QStringLiteral("Tickets"))).value("id").toString();
            inside = board.get(board.addItem("link", 40, 40, 320, 200, {}, QStringLiteral("https://example.org/a"))).value("id").toString();
            outside = board.get(board.addItem("field", 700, 40, 200, 44, QStringLiteral(":status"),
                                               QStringLiteral("https://example.org/a"))).value("id").toString();
            board.toggleCollapsed(section, 36);
            const QVariantMap folded = board.getById(section);
            QVERIFY(folded.value("collapsed").toBool());
            QCOMPARE(folded.value("h").toDouble(), 36.0);
            QCOMPARE(folded.value("fullH").toDouble(), 400.0);
            QVERIFY(board.getById(inside).value("hidden").toBool());
            // A detail pulled out of it stays in sight
            QVERIFY(!board.getById(outside).value("hidden").toBool());
            QCOMPARE(board.data(board.index(board.indexOf(section)), BoardModel::DescendantsRole).toInt(), 1);
            // Moving the strip moves what it holds
            QCOMPARE(board.contentsOf(section), QStringList{inside});
            board.save();
        }
        BoardModel again;
        again.load(dir);
        QVERIFY(again.getById(inside).value("hidden").toBool());
        QCOMPARE(again.getById(outside).value("text").toString(), QStringLiteral("https://example.org/a"));
        QCOMPARE(again.getById(outside).value("shape").toString(), QStringLiteral(":status"));
        again.toggleCollapsed(section);
        QCOMPARE(again.getById(section).value("h").toDouble(), 400.0);
        QVERIFY(!again.getById(inside).value("hidden").toBool());
        again.undo();
        QVERIFY(again.getById(inside).value("hidden").toBool());
    }

    void pulledOutDetailsAreConnectedNotBranches()
    {
        BoardModel board;
        board.load(project("pulledout"));
        const QString section = board.get(board.addItem("section", 0, 0, 600, 400)).value("id").toString();
        const QString card = board.get(board.addItem("link", 40, 40, 320, 200, {}, QStringLiteral("https://example.org/a"))).value("id").toString();
        const int row = board.addField(card, 700, 40, 200, 44, QStringLiteral(":status"));
        const QString field = board.get(row).value("id").toString();
        QCOMPARE(board.get(row).value("type").toString(), QStringLiteral("field"));
        QCOMPARE(board.get(row).value("text").toString(), QStringLiteral("https://example.org/a"));
        const QVariantMap link = board.linksVariant().first().toMap();
        QCOMPARE(link.value("from").toString(), card);
        QCOMPARE(link.value("to").toString(), field);
        QVERIFY(link.value("dashed").toBool());
        QCOMPARE(link.value("arrow").toString(), QStringLiteral("none"));
        // Not a branch: the card's fold doesn't take it
        QVERIFY(board.childrenOf(card).isEmpty());
        QVERIFY(board.parentOf(field).isEmpty());
        // The card's section folded: the card and connector hidden, the detail not
        board.toggleCollapsed(section);
        QVERIFY(board.getById(card).value("hidden").toBool());
        QVERIFY(!board.getById(field).value("hidden").toBool());
        QVERIFY(board.linksVariant().first().toMap().value("hidden").toBool());
        // One step to undo
        board.undo();
        board.undo();
        QCOMPARE(board.indexOf(field), -1);
        QVERIFY(board.linksVariant().isEmpty());
    }

    void linkCardsChooseAndFold()
    {
        const QString dir = project("cardchoices");
        QString id;
        {
            BoardModel board;
            board.load(dir);
            const int row = board.addItem("link", 0, 0, 320, 240, {}, QStringLiteral("https://example.org/a"));
            id = board.get(row).value("id").toString();
            board.setFields(id, {QStringLiteral(":status"), QStringLiteral("Owner")});
            board.setCompact(id, true, 64);
            QCOMPARE(board.getById(id).value("h").toDouble(), 64.0);
            QCOMPARE(board.data(board.index(row), BoardModel::CompactRole).toBool(), true);
            board.save();
        }
        BoardModel again;
        again.load(dir);
        QCOMPARE(again.getById(id).value("fields").toStringList(), (QStringList{QStringLiteral(":status"), QStringLiteral("Owner")}));
        QVERIFY(again.getById(id).value("compact").toBool());
        again.setCompact(id, false);
        QCOMPARE(again.getById(id).value("h").toDouble(), 240.0);
        again.setFields(id, {});
        QVERIFY(again.getById(id).value("fields").toStringList().isEmpty());
        again.undo();
        QCOMPARE(again.getById(id).value("fields").toStringList().size(), 2);
    }

    void lockedItemsStay()
    {
        const QString dir = project("locked");
        QString id;
        {
            BoardModel board;
            board.load(dir);
            const int row = board.addNote(0, 0, QStringLiteral("# Keep"), 300, 200);
            id = board.get(row).value("id").toString();
            board.setLocked({id}, true);
            QVERIFY(board.get(row).value("locked").toBool());
            // Not moved, resized or deleted
            QVERIFY(!board.moveItems({QVariantMap{{"id", id}, {"x", 50}, {"y", 0}}}));
            board.setGeometry(row, 0, 0, 500, 500);
            QCOMPARE(board.get(row).value("w").toDouble(), 300.0);
            board.removeItems({id});
            QCOMPARE(board.rowCount(), 1);
            // A copy is to be placed: not locked
            const QStringList copies = board.duplicateItems({id});
            QVERIFY(!board.getById(copies.first()).value("locked").toBool());
            board.save();
        }
        BoardModel again;
        again.load(dir);
        QVERIFY(again.getById(id).value("locked").toBool());
        again.setLocked({id}, false);
        QVERIFY(again.moveItems({QVariantMap{{"id", id}, {"x", 50}, {"y", 0}}}));
        again.undo();
        again.undo();
        QVERIFY(again.getById(id).value("locked").toBool());
    }

    void linkCardsFindRoom()
    {
        BoardModel board;
        board.load(project("linkroom"));
        const auto rect = [&](const QString &id) {
            const QVariantMap it = board.getById(id);
            return QRectF(it.value("x").toDouble(), it.value("y").toDouble(), it.value("w").toDouble(),
                          it.value("h").toDouble());
        };
        const auto clearOfAll = [&](const QString &id) {
            const QRectF r = rect(id);
            for (int row = 0; row < board.rowCount(); ++row) {
                const QString other = board.get(row).value("id").toString();
                if (other != id && board.get(row).value("type") != QStringLiteral("section") && rect(other).intersects(r))
                    return false;
            }
            return true;
        };
        // Where nothing lies: where it was meant to go
        QCOMPARE(board.freeSpot(0, 0, 100, 100), QPointF(0, 0));
        const QString note = board.get(board.addNote(0, 0, QStringLiteral("# In the way"), 300, 200)).value("id").toString();
        // Taken: the nearest place beside it, a gap away
        const QPointF spot = board.freeSpot(100, 50, 100, 100);
        QVERIFY(!QRectF(spot, QSizeF(100, 100)).adjusted(-23, -23, 23, 23).intersects(rect(note)));
        QVERIFY(QLineF(spot, QPointF(100, 50)).length() <= 200);
        QCOMPARE(board.freeSpot(0, 0, 100, 100, QStringLiteral("down")), QPointF(0, 224));
        QCOMPARE(board.freeSpot(0, 0, 100, 100, QStringLiteral("right")), QPointF(324, 0));
        // Sections hold what lies in them
        board.addItem(QStringLiteral("section"), -1000, -1000, 3000, 3000);
        QCOMPARE(board.freeSpot(0, 0, 100, 100, QStringLiteral("down")), QPointF(0, 224));

        // The same issue pasted twice where the pointer rests: side by side,
        // not on top of each other
        const QString issue = QStringLiteral("https://example.atlassian.net/browse/IDS5-1");
        const QString a = board.dropData({{"text/plain", issue.toUtf8()}}, 150, 100).value(0);
        const QString b = board.dropData({{"text/plain", issue.toUtf8()}}, 150, 100).value(0);
        QVERIFY(clearOfAll(a));
        QVERIFY(clearOfAll(b));
        // With a link card selected, the next goes below it
        const QString c = board.dropData({{"text/plain", "https://example.atlassian.net/browse/IDS5-2"}}, 0, 0,
                                         board.indexOf(b)).value(0);
        QCOMPARE(rect(c).x(), rect(b).x());
        QVERIFY(rect(c).y() >= rect(b).bottom() + 24);
        QVERIFY(clearOfAll(c));

        // Several addresses alone: a card each, in a column, one undo step
        const int before = board.rowCount();
        const QStringList three = board.dropData(
            {{"text/plain", "https://example.atlassian.net/browse/IDS5-3\n"
                            "https://example.atlassian.net/browse/IDS5-4\n"
                            "  https://codereview.qt-project.org/c/qt/qtbase/+/1"}},
            2000, 0);
        QCOMPARE(three.size(), 3);
        for (const QString &id : three) {
            QCOMPARE(board.getById(id).value("type").toString(), QStringLiteral("link"));
            QVERIFY(clearOfAll(id));
        }
        QCOMPARE(rect(three.at(1)).topLeft(), rect(three.at(0)).bottomLeft() + QPointF(0, 24));
        board.undo();
        QCOMPARE(board.rowCount(), before);
        // Many: columns of six
        QStringList urls;
        for (int i = 0; i < 8; ++i)
            urls << QStringLiteral("https://example.org/%1").arg(i);
        const QStringList eight = board.addLinkCards(urls, 5000, 0);
        QCOMPARE(rect(eight.at(3)).x(), rect(eight.at(0)).x());
        QCOMPARE(rect(eight.at(4)).x(), rect(eight.at(0)).x() + 320 + 24);
        QCOMPARE(rect(eight.at(4)).y(), rect(eight.at(0)).y());
        // Words around an address: a note, as ever
        const QStringList words = board.dropData({{"text/plain", "See https://example.org/x please"}}, 9000, 0);
        QCOMPARE(board.getById(words.value(0)).value("type").toString(), QStringLiteral("note"));
    }

    void fittingKeepsWhatIsStackedUnder()
    {
        BoardModel board;
        board.load(project("fitstack"));
        const auto id = [&](int row) { return board.get(row).value("id").toString(); };
        const QString card = id(board.addItem(QStringLiteral("link"), 0, 0, 320, 200, {}, QStringLiteral("https://example.org/a")));
        const QString next = id(board.addItem(QStringLiteral("link"), 0, 224, 320, 200, {}, QStringLiteral("https://example.org/b")));
        const QString last = id(board.addNote(20, 448, QStringLiteral("# Under"), 300, 100));
        const QString beside = id(board.addNote(400, 210, QStringLiteral("# Beside"), 300, 100));
        const QString far = id(board.addNote(0, 1000, QStringLiteral("# Far"), 300, 100));
        const auto y = [&](const QString &i) { return board.getById(i).value("y").toDouble(); };
        const int undoable = board.canUndo();
        // Taller: the column moves down along
        board.fitHeight(card, 260);
        QCOMPARE(board.getById(card).value("h").toDouble(), 260.0);
        QCOMPARE(y(next), 284.0);
        QCOMPARE(y(last), 508.0);
        QCOMPARE(y(beside), 210.0);
        QCOMPARE(y(far), 1000.0);
        // Shorter: it closes up
        board.fitHeight(card, 150);
        QCOMPARE(y(next), 174.0);
        QCOMPARE(y(last), 398.0);
        // Growing past a wide gap still pushes what it would cover
        board.fitHeight(next, 600);
        QCOMPARE(y(last), 798.0);
        QCOMPARE(y(far), 1000.0);
        // Past what lay far below it too, once it would cover that
        board.fitHeight(next, 1000);
        QCOMPARE(y(far), 1400.0);
        // A settling, not a step of its own
        QCOMPARE(int(board.canUndo()), undoable);
    }

    void linkCardsInSectionsByGroup()
    {
        BoardModel board;
        board.load(project("linkgroups"));
        const QStringList urls{QStringLiteral("https://example.org/1"), QStringLiteral("https://example.org/2"),
                               QStringLiteral("https://example.org/3")};
        const QStringList ids = board.addLinkCards(urls, 0, 0, -1,
                                                   {QStringLiteral("To Do"), QStringLiteral("In Progress"), QStringLiteral("To Do")});
        QCOMPARE(ids.size(), 3);
        QCOMPARE(board.rowCount(), 5); // two sections
        const auto item = [&](const QString &id) { return board.getById(id); };
        // Each card in the section of its group, titled by it, the first
        // group's on the left
        const QString todo = item(ids.at(0)).value("section").toString();
        const QString doing = item(ids.at(1)).value("section").toString();
        QCOMPARE(item(todo).value("text").toString(), QStringLiteral("To Do"));
        QCOMPARE(item(doing).value("text").toString(), QStringLiteral("In Progress"));
        QCOMPARE(item(ids.at(2)).value("section").toString(), todo);
        QVERIFY(item(todo).value("x").toDouble() < item(doing).value("x").toDouble());
        QCOMPARE(item(ids.at(2)).value("y").toDouble(), item(ids.at(0)).value("y").toDouble() + 224);
        // The section follows its column as the cards fit
        const double foot = item(todo).value("y").toDouble() + item(todo).value("h").toDouble();
        board.fitHeight(ids.at(0), 150);
        QCOMPARE(item(ids.at(2)).value("y").toDouble(), item(ids.at(0)).value("y").toDouble() + 174);
        QCOMPARE(item(todo).value("y").toDouble() + item(todo).value("h").toDouble(), foot - 50);
        // One undo takes all of it
        board.undo();
        QCOMPARE(board.rowCount(), 0);
    }

    // Notes changed, added or deleted by another program, and a canvas
    // brought in from outside, are taken in; Cache's own saves are not
    // taken for changes
    void changesOutsideCache()
    {
        const QString path = project("outside");
        const auto write = [&](const QString &rel, const QByteArray &data) {
            QFile f(path + QLatin1Char('/') + rel);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(data);
        };
        BoardModel board;
        board.load(path);
        const int row = board.addNote(0, 0, QStringLiteral("# Mine"));
        const QString id = board.get(row).value("id").toString();
        board.save();
        QSignalSpy changed(&board, &BoardModel::noteChangedOnDisk);
        board.checkDisk();
        QCOMPARE(changed.count(), 0); // its own save

        // Edited elsewhere: the note says what the file says, one undo away
        QTest::qWait(20);
        write(QStringLiteral("notes/%1.md").arg(id), "# Theirs\n");
        QTRY_COMPARE_WITH_TIMEOUT(changed.count(), 1, 5000);
        QCOMPARE(board.get(row).value("text").toString(), QStringLiteral("# Theirs\n"));
        QCOMPARE(changed.at(0).at(1).toString(), QStringLiteral("# Mine"));
        board.undo();
        QCOMPARE(board.get(row).value("text").toString(), QStringLiteral("# Mine"));
        board.redo();

        // A new file in notes/ shows up as a note
        write(QStringLiteral("notes/dropped.md"), "# Dropped in\n");
        QTRY_VERIFY_WITH_TIMEOUT(board.indexOf(QStringLiteral("dropped")) >= 0, 5000);
        board.save();

        // A deleted one goes, and undo brings it back with its file
        QSignalSpy removed(&board, &BoardModel::notesRemovedOnDisk);
        QVERIFY(QFile::remove(path + QStringLiteral("/notes/dropped.md")));
        board.checkDisk();
        QCOMPARE(removed.count(), 1);
        QCOMPARE(board.indexOf(QStringLiteral("dropped")), -1);
        board.undo();
        QVERIFY(board.indexOf(QStringLiteral("dropped")) >= 0);
        board.save();
        QVERIFY(QFile::exists(path + QStringLiteral("/notes/dropped.md")));

        // A canvas.json from elsewhere (git pull): the project as it is now
        QFile canvas(path + QStringLiteral("/canvas.json"));
        QVERIFY(canvas.open(QIODevice::ReadOnly));
        QJsonObject root = QJsonDocument::fromJson(canvas.readAll()).object();
        canvas.close();
        QJsonArray items = root.value("items").toArray();
        for (int i = 0; i < items.size(); ++i) {
            QJsonObject o = items.at(i).toObject();
            if (o.value("id").toString() == id) {
                o.insert("x", 500);
                items.replace(i, o);
            }
        }
        root.insert("items", items);
        write(QStringLiteral("canvas.json"), QJsonDocument(root).toJson());
        board.checkDisk();
        QCOMPARE(board.getById(id).value("x").toDouble(), 500.0);
    }

    void boardPreviews()
    {
        // Another project next to this one, with a note and a section
        const QString other = project("other-board");
        {
            BoardModel board;
            board.load(other);
            board.addNote(0, 0, QStringLiteral("# Roadmap\n\nsoon"), 300, 200);
            board.addItem(QStringLiteral("section"), -50, -50, 600, 400, {}, QStringLiteral("Q1"));
            board.save();
        }
        BoardModel board;
        board.load(project("this-board"));
        const QVariantMap preview = board.boardPreview(QStringLiteral("other-board"));
        QVERIFY(preview.value("found").toBool());
        QCOMPARE(preview.value("notes").toInt(), 1);
        QStringList titles;
        for (const QVariant &v : preview.value("items").toList())
            titles << v.toMap().value("title").toString();
        QVERIFY(titles.contains(QStringLiteral("Roadmap")));
        QVERIFY(titles.contains(QStringLiteral("Q1")));
        QCOMPARE(preview.value("bounds").toRectF(), QRectF(-50, -50, 600, 400));
        // Not a project, or not one name
        QVERIFY(!board.boardPreview(QStringLiteral("missing")).value("found").toBool());
        QVERIFY(!board.boardPreview(QStringLiteral("../other-board")).value("found").toBool());
    }
};

QTEST_MAIN(TestBoard)
#include "tst_board.moc"
