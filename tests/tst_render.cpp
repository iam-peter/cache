#include "mathrender.h"
#include "mermaid.h"

#include <QDir>
#include <QDirIterator>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QTest>

// Formulas and diagrams drawn. CACHE_RENDER_OUT=<folder> keeps the
// pictures, to look at.
class TestRender : public QObject
{
    Q_OBJECT

    QFont m_font;

    void keep(const QString &name, const QSizeF &size, const std::function<void(QPainter &)> &paint)
    {
        const QString out = qEnvironmentVariable("CACHE_RENDER_OUT");
        if (out.isEmpty())
            return;
        QDir().mkpath(out);
        QImage image((size * 2).toSize() + QSize(16, 16), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        QPainter p(&image);
        p.scale(2, 2);
        p.translate(4, 4);
        paint(p);
        p.end();
        image.save(out + QLatin1Char('/') + name + QStringLiteral(".png"));
    }

    MathRender::Style mathStyle() const { return {m_font, QColor(30, 30, 30), QColor(200, 0, 0)}; }
    Mermaid::Style diagramStyle() const
    {
        return {m_font, QColor(30, 30, 30), QColor(90, 90, 90), QColor(40, 100, 220), QColor(110, 110, 110),
                QColor(220, 160, 0)};
    }

private slots:
    void initTestCase()
    {
        QDirIterator fonts(QStringLiteral(CACHE_FONT_DIR), {QStringLiteral("*.ttf")});
        while (fonts.hasNext())
            QFontDatabase::addApplicationFont(fonts.next());
        m_font = QFont(QStringLiteral("Inter"));
        m_font.setPixelSize(14);
    }

    void formulas_data()
    {
        QTest::addColumn<QString>("tex");
        QTest::addColumn<bool>("display");
        QTest::newRow("quadratic") << QStringLiteral(R"(x = \frac{-b \pm \sqrt{b^2 - 4ac}}{2a})") << true;
        QTest::newRow("sum") << QStringLiteral(R"(\sum_{i=1}^{n} i = \frac{n(n+1)}{2})") << true;
        QTest::newRow("integral") << QStringLiteral(R"(\int_0^\infty e^{-x^2}\,dx = \frac{\sqrt{\pi}}{2})") << true;
        QTest::newRow("limit") << QStringLiteral(R"(\lim_{x \to 0} \frac{\sin x}{x} = 1)") << true;
        QTest::newRow("matrix") << QStringLiteral(R"(A = \begin{pmatrix} a & b \\ c & d \end{pmatrix}, \det A = ad - bc)") << true;
        QTest::newRow("cases") << QStringLiteral(R"(|x| = \begin{cases} x & x \geq 0 \\ -x & x < 0 \end{cases})") << true;
        QTest::newRow("fenced") << QStringLiteral(R"(\left( \frac{a}{b} \right)^2 \leq \left\{ x \in \mathbb{R} : x^2 < 1 \right\})") << true;
        QTest::newRow("accents") << QStringLiteral(R"(\vec{v} \cdot \hat{n} = \bar{x} + \tilde{y} + \dot{z} + \overline{AB})") << true;
        QTest::newRow("aligned") << QStringLiteral(R"(f(x) &= (x+1)^2 \\ &= x^2 + 2x + 1)") << true;
        QTest::newRow("inline") << QStringLiteral(R"(E = mc^2, \alpha_i^2 + \beta', \sqrt[3]{8} = 2)") << false;
        QTest::newRow("text") << QStringLiteral(R"(P(A \mid B) = \frac{P(B \mid A)\,P(A)}{P(B)} \text{ if } P(B) > 0)") << true;
        QTest::newRow("binom") << QStringLiteral(R"(\binom{n}{k} = \frac{n!}{k!\,(n-k)!})") << false;
    }
    void formulas()
    {
        QFETCH(QString, tex);
        QFETCH(bool, display);
        const MathRender::Formula f(tex, mathStyle(), display);
        QVERIFY2(f.ok(), qPrintable(f.error()));
        QVERIFY(f.size().width() > 20);
        QVERIFY(f.size().height() > 10);
        QVERIFY(f.ascent() > 0);
        keep(QStringLiteral("math-") + QString::fromLatin1(QTest::currentDataTag()), f.size(),
             [&](QPainter &p) { f.paint(&p, 0, 0); });
    }

    void unknownCommands()
    {
        const MathRender::Formula f(QStringLiteral(R"(\foo{x} + 1)"), mathStyle(), false);
        QVERIFY(!f.ok());
        QCOMPARE(f.error(), QStringLiteral("\\foo"));
        QVERIFY(f.size().width() > 10); // shown as written
    }

    void diagrams_data()
    {
        QTest::addColumn<QString>("code");
        QTest::newRow("flow-td") << QStringLiteral(
            "graph TD\n"
            "  A[Christmas] -->|Get money| B(Go shopping)\n"
            "  B --> C{Let me think}\n"
            "  C -->|One| D[Laptop]\n"
            "  C -->|Two| E[iPhone]\n"
            "  C -->|Three| F[fa:fa-car Car]\n");
        QTest::newRow("flow-lr") << QStringLiteral(
            "flowchart LR\n"
            "  start([Start]) --> read[/Read input/] --> valid{Valid?}\n"
            "  valid -- yes --> save[(Database)]\n"
            "  valid -- no --> err>Show error] -.-> read\n"
            "  save ==> done((Done))\n");
        QTest::newRow("flow-subgraphs") << QStringLiteral(
            "flowchart TB\n"
            "  c1-->a2\n"
            "  subgraph one\n    a1-->a2\n  end\n"
            "  subgraph two\n    b1-->b2\n  end\n"
            "  subgraph three [Third one]\n    c1-->c2\n  end\n"
            "  one --> two\n  three --> two\n  two --> c2\n");
        QTest::newRow("flow-shapes") << QStringLiteral(
            "graph LR\n  a[[sub]] --- b{{hex}} --o c[\\alt/] --x d[/trap\\]\n  a & b --> e(round); e <--> a\n");
        QTest::newRow("sequence") << QStringLiteral(
            "sequenceDiagram\n"
            "  autonumber\n"
            "  actor U as User\n"
            "  participant A as App\n"
            "  participant S as Server\n"
            "  U->>A: Open the board\n"
            "  A->>+S: GET /notes\n"
            "  loop Every note\n"
            "    S->>S: Read the file\n"
            "  end\n"
            "  alt cached\n    S-->>A: 304 Not modified\n  else changed\n    S-->>-A: 200 with the notes\n  end\n"
            "  Note right of A: Renders them<br>one by one\n"
            "  Note over U,A: Done\n"
            "  A-)U: Shows the canvas\n");
    }
    void diagrams()
    {
        QFETCH(QString, code);
        const Mermaid::Diagram d(code, diagramStyle());
        QVERIFY2(d.ok(), qPrintable(d.error()));
        QVERIFY(d.size().width() > 50);
        QVERIFY(d.size().height() > 50);
        keep(QStringLiteral("mermaid-") + QString::fromLatin1(QTest::currentDataTag()), d.size(),
             [&](QPainter &p) { d.paint(&p); });
    }

    void otherDiagramsAreErrors()
    {
        const Mermaid::Diagram pie(QStringLiteral("pie\n  \"a\" : 1"), diagramStyle());
        QVERIFY(!pie.ok());
        const Mermaid::Diagram broken(QStringLiteral("graph TD\n  A --> "), diagramStyle());
        QVERIFY(!broken.ok());
    }
};

QTEST_MAIN(TestRender)
#include "tst_render.moc"
