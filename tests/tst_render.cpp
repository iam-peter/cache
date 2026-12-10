#include "mathrender.h"

#include <QDir>
#include <QDirIterator>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QTest>

// Formulas drawn. CACHE_RENDER_OUT=<folder> keeps the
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
};

QTEST_MAIN(TestRender)
#include "tst_render.moc"
