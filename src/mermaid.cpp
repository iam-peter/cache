#include "mermaid.h"

#include <QFontMetricsF>
#include <QHash>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace Mermaid {

namespace {

// --- Text -------------------------------------------------------------------

// A label's lines: <br> breaks them, and long ones wrap at `maxWidth`
QStringList wrapLines(const QString &label, const QFont &font, double maxWidth)
{
    static const QRegularExpression br(QStringLiteral(R"(<br\s*/?>|\\n)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tags(QStringLiteral(R"(</?(?:b|i|em|strong|u|code|span)\b[^>]*>)"),
                                         QRegularExpression::CaseInsensitiveOption);
    QString text = label;
    text.remove(tags);
    text.replace(QStringLiteral("&quot;"), QStringLiteral("\""))
        .replace(QStringLiteral("&lt;"), QStringLiteral("<"))
        .replace(QStringLiteral("&gt;"), QStringLiteral(">"))
        .replace(QStringLiteral("&amp;"), QStringLiteral("&"))
        .replace(QStringLiteral("#quot;"), QStringLiteral("\""));
    const QFontMetricsF fm(font);
    QStringList lines;
    for (const QString &part : text.split(br)) {
        const QStringList words = part.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QString line;
        for (const QString &word : words) {
            const QString candidate = line.isEmpty() ? word : line + QLatin1Char(' ') + word;
            if (!line.isEmpty() && fm.horizontalAdvance(candidate) > maxWidth) {
                lines << line;
                line = word;
            } else {
                line = candidate;
            }
        }
        lines << line;
    }
    while (lines.size() > 1 && lines.last().isEmpty())
        lines.removeLast();
    return lines;
}

QSizeF textSize(const QStringList &lines, const QFont &font)
{
    const QFontMetricsF fm(font);
    double w = 0;
    for (const QString &line : lines)
        w = std::max(w, fm.horizontalAdvance(line));
    return QSizeF(w, lines.isEmpty() ? 0 : lines.size() * fm.lineSpacing() - fm.leading());
}

// The lines centred on (cx, cy), drawn as outlines: sharp in a picture
// and in SVG alike
void drawLines(QPainter &p, const QStringList &lines, const QFont &font, const QColor &color, double cx, double cy,
               Qt::Alignment align = Qt::AlignHCenter)
{
    const QFontMetricsF fm(font);
    const double h = lines.size() * fm.lineSpacing() - fm.leading();
    double y = cy - h / 2 + fm.ascent();
    QPainterPath path;
    for (const QString &line : lines) {
        const double w = fm.horizontalAdvance(line);
        const double x = align & Qt::AlignLeft ? cx : align & Qt::AlignRight ? cx - w : cx - w / 2;
        path.addText(x, y, font, line);
        y += fm.lineSpacing();
    }
    p.fillPath(path, color);
}

QColor alpha(QColor c, double a)
{
    c.setAlphaF(float(c.alphaF() * a));
    return c;
}

// --- Flowcharts ---------------------------------------------------------------

enum class Shape { Rect, Round, Stadium, Subroutine, Cylinder, Circle, DoubleCircle, Flag, Diamond, Hexagon,
                   Parallelogram, ParallelogramAlt, Trapezoid, TrapezoidAlt };

struct FNode {
    QString id;
    QString label;
    Shape shape = Shape::Rect;
    bool shaped = false; // given a shape and label somewhere
    QString subgraph;    // the innermost one it is in
    // Laid out
    QStringList lines;
    double w = 0, h = 0; // its size as drawn
    int order = 0;       // when it was first named
};

enum class Head { None, Arrow, Circle, Cross };

struct FEdge {
    QString from;
    QString to;
    QString label;
    Head start = Head::None;
    Head end = Head::Arrow;
    int style = 0; // 0 solid, 1 dotted, 2 thick
    int length = 1; // ranks it spans at least
};

struct FSubgraph {
    QString id;
    QString title;
    QString parent;
    int depth = 0;
};

class FlowParser
{
public:
    QString direction = QStringLiteral("TD");
    QHash<QString, FNode> nodes;
    QStringList order;
    QList<FEdge> edges;
    QHash<QString, FSubgraph> subgraphs;
    QStringList subgraphOrder;
    QString error;

    void parse(const QStringList &statements)
    {
        static const QRegularExpression header(QStringLiteral(R"(^(?:graph|flowchart(?:-elk)?)\b\s*(\w+)?)"),
                                               QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch h = header.match(statements.value(0));
        QString dir = h.captured(1).toUpper();
        if (dir == QLatin1String("TB"))
            dir = QStringLiteral("TD");
        if (dir == QLatin1String("TD") || dir == QLatin1String("BT") || dir == QLatin1String("LR")
            || dir == QLatin1String("RL"))
            direction = dir;
        QStringList stack;
        for (int i = 1; i < statements.size(); ++i) {
            const QString s = statements.at(i).trimmed();
            if (s.isEmpty())
                continue;
            const QString first = s.section(QLatin1Char(' '), 0, 0);
            const QString lower = first.toLower();
            if (lower == QLatin1String("subgraph")) {
                subgraph(s.mid(8).trimmed(), stack);
                continue;
            }
            if (lower == QLatin1String("end") && s.size() == 3) {
                if (!stack.isEmpty())
                    stack.removeLast();
                continue;
            }
            if (lower == QLatin1String("direction") || lower == QLatin1String("classdef")
                || lower == QLatin1String("class") || lower == QLatin1String("style")
                || lower == QLatin1String("linkstyle") || lower == QLatin1String("click")
                || lower.startsWith(QLatin1String("acc")))
                continue;
            chain(s, stack.isEmpty() ? QString() : stack.last());
            if (!error.isEmpty())
                return;
        }
    }

private:
    QString m_s;
    int m_pos = 0;

    void subgraph(const QString &rest, QStringList &stack)
    {
        FSubgraph sg;
        static const QRegularExpression withTitle(QStringLiteral(R"re(^([^\s\[]+)\s*\[\s*"?(.*?)"?\s*\]\s*$)re"));
        const QRegularExpressionMatch m = withTitle.match(rest);
        if (m.hasMatch()) {
            sg.id = m.captured(1);
            sg.title = m.captured(2);
        } else {
            QString title = rest;
            if (title.startsWith(QLatin1Char('"')) && title.endsWith(QLatin1Char('"')) && title.size() > 1)
                title = title.mid(1, title.size() - 2);
            sg.id = title.isEmpty() ? QStringLiteral("subgraph%1").arg(subgraphs.size()) : title;
            sg.title = title;
        }
        sg.parent = stack.isEmpty() ? QString() : stack.last();
        sg.depth = int(stack.size());
        subgraphs.insert(sg.id, sg);
        subgraphOrder << sg.id;
        stack.append(sg.id);
    }

    void skipSpace()
    {
        while (m_pos < m_s.size() && m_s.at(m_pos).isSpace())
            ++m_pos;
    }
    bool idChar(int i) const
    {
        const QChar c = m_s.at(i);
        if (c.isLetterOrNumber() || c == QLatin1Char('_'))
            return true;
        // A - or . inside a name (node-1), not the start of an edge
        if ((c == QLatin1Char('-') || c == QLatin1Char('.')) && i + 1 < m_s.size() && i > 0
            && m_s.at(i + 1).isLetterOrNumber() && m_s.at(i - 1).isLetterOrNumber())
            return true;
        return false;
    }

    // One node: its id and, perhaps, its shape and label
    QString node(const QString &sg)
    {
        skipSpace();
        const int start = m_pos;
        while (m_pos < m_s.size() && idChar(m_pos))
            ++m_pos;
        QString id = m_s.mid(start, m_pos - start);
        if (id.isEmpty())
            return {};
        struct Opener {
            const char *open;
            const char *close;
            Shape shape;
        };
        static const Opener openers[] = {
            {"(((", ")))", Shape::DoubleCircle}, {"((", "))", Shape::Circle}, {"([", "])", Shape::Stadium},
            {"[[", "]]", Shape::Subroutine}, {"[(", ")]", Shape::Cylinder}, {"{{", "}}", Shape::Hexagon},
            {"[/", "/]", Shape::Parallelogram}, {"[/", "\\]", Shape::Trapezoid},
            {"[\\", "\\]", Shape::ParallelogramAlt}, {"[\\", "/]", Shape::TrapezoidAlt},
            {"[", "]", Shape::Rect}, {"(", ")", Shape::Round}, {"{", "}", Shape::Diamond}, {">", "]", Shape::Flag},
        };
        FNode &n = nodes[id];
        if (n.id.isEmpty()) {
            n.id = id;
            n.label = id;
            n.order = int(order.size());
            order << id;
        }
        if (n.subgraph.isEmpty() && !sg.isEmpty())
            n.subgraph = sg;
        for (const Opener &o : openers) {
            const QString open = QLatin1String(o.open);
            if (!m_s.mid(m_pos).startsWith(open))
                continue;
            const QString close = QLatin1String(o.close);
            int textStart = m_pos + int(open.size());
            QString label;
            int end;
            // A "quoted" label may hold the closing brackets
            int q = textStart;
            while (q < m_s.size() && m_s.at(q) == QLatin1Char(' '))
                ++q;
            if (q < m_s.size() && m_s.at(q) == QLatin1Char('"')) {
                const int closeQuote = int(m_s.indexOf(QLatin1Char('"'), q + 1));
                if (closeQuote < 0)
                    continue;
                label = m_s.mid(q + 1, closeQuote - q - 1);
                end = int(m_s.indexOf(close, closeQuote + 1));
            } else {
                end = int(m_s.indexOf(close, textStart));
                label = m_s.mid(textStart, end - textStart).trimmed();
            }
            if (end < 0)
                continue;
            // [/ text \] and [/ text /] share their opening: the closing says
            if ((o.shape == Shape::Parallelogram || o.shape == Shape::ParallelogramAlt)) {
                const int other = int(m_s.indexOf(QLatin1String(o.shape == Shape::Parallelogram ? "\\]" : "/]"), textStart));
                if (other >= 0 && other < end)
                    continue;
            }
            if (label.startsWith(QLatin1Char('`')) && label.endsWith(QLatin1Char('`')) && label.size() > 1)
                label = label.mid(1, label.size() - 2);
            n.label = label;
            n.shape = o.shape;
            n.shaped = true;
            m_pos = end + int(close.size());
            break;
        }
        // :::className
        if (m_s.mid(m_pos).startsWith(QLatin1String(":::"))) {
            m_pos += 3;
            while (m_pos < m_s.size() && (m_s.at(m_pos).isLetterOrNumber() || m_s.at(m_pos) == QLatin1Char('_')
                                          || m_s.at(m_pos) == QLatin1Char('-')))
                ++m_pos;
        }
        return id;
    }

    QStringList group(const QString &sg)
    {
        QStringList ids;
        while (true) {
            const QString id = node(sg);
            if (id.isEmpty())
                break;
            ids << id;
            skipSpace();
            if (m_pos < m_s.size() && m_s.at(m_pos) == QLatin1Char('&')) {
                ++m_pos;
                continue;
            }
            break;
        }
        return ids;
    }

    static Head headOf(QChar c)
    {
        return c == QLatin1Char('>') || c == QLatin1Char('<') ? Head::Arrow
               : c == QLatin1Char('o')                        ? Head::Circle
               : c == QLatin1Char('x')                        ? Head::Cross
                                                              : Head::None;
    }

    // An edge at m_pos; false if there is none
    bool edge(FEdge *e)
    {
        skipSpace();
        // -- text -->, == text ==>, -. text .->
        static const QRegularExpression withText(
            QStringLiteral(R"(([<ox])?(--|==|-\.)\s+(.+?)\s+(-{2,}|={2,}|\.+-)([>ox])?(?=[\s\w"]|$))"));
        static const QRegularExpression plain(
            QStringLiteral(R"(([<ox])?(-{2,}|={2,}|-\.+-)([>ox])?(?=[\s\w"|]|$)(?:\s*\|([^|]*)\|)?)"));
        // The label written into the edge first: "-- yes -->" also starts
        // like an edge of its own
        QRegularExpressionMatch m = withText.match(m_s, m_pos, QRegularExpression::NormalMatch,
                                                   QRegularExpression::AnchorAtOffsetMatchOption);
        QString body, startHead, endHead;
        if (m.hasMatch() && !m.captured(3).contains(QLatin1String("--")) && !m.captured(3).contains(QLatin1String("=="))) {
            startHead = m.captured(1);
            body = m.captured(2) + m.captured(4);
            endHead = m.captured(5);
            e->label = m.captured(3).trimmed();
        } else {
            m = plain.match(m_s, m_pos, QRegularExpression::NormalMatch, QRegularExpression::AnchorAtOffsetMatchOption);
            if (!m.hasMatch())
                return false;
            startHead = m.captured(1);
            body = m.captured(2);
            endHead = m.captured(3);
            e->label = m.captured(4).trimmed();
        }
        // "o" and "x" as an end are heads only before a space or a node
        e->start = startHead.isEmpty() ? Head::None : headOf(startHead.at(0));
        e->end = endHead.isEmpty() ? Head::None : headOf(endHead.at(0));
        e->style = body.contains(QLatin1Char('.')) ? 1 : body.contains(QLatin1Char('=')) ? 2 : 0;
        const int dashes = int(body.count(QLatin1Char('-')) + body.count(QLatin1Char('=')) + body.count(QLatin1Char('.')));
        e->length = std::max(1, dashes - (endHead.isEmpty() ? 2 : 1) - (e->style == 1 ? 1 : 0));
        if (e->label.startsWith(QLatin1Char('"')) && e->label.endsWith(QLatin1Char('"')) && e->label.size() > 1)
            e->label = e->label.mid(1, e->label.size() - 2);
        m_pos = int(m.capturedEnd());
        return true;
    }

    void chain(const QString &statement, const QString &sg)
    {
        m_s = statement;
        m_pos = 0;
        QStringList left = group(sg);
        if (left.isEmpty()) {
            error = QStringLiteral("Can't read “%1”").arg(statement.left(60));
            return;
        }
        while (true) {
            FEdge e;
            if (!edge(&e))
                break;
            const QStringList right = group(sg);
            if (right.isEmpty()) {
                error = QStringLiteral("An edge without an end in “%1”").arg(statement.left(60));
                return;
            }
            for (const QString &a : std::as_const(left)) {
                for (const QString &b : right) {
                    FEdge one = e;
                    one.from = a;
                    one.to = b;
                    edges << one;
                }
            }
            left = right;
        }
        skipSpace();
        if (m_pos < m_s.size() && error.isEmpty())
            error = QStringLiteral("Can't read “%1”").arg(m_s.mid(m_pos).left(60));
    }
};

QPainterPath shapePath(Shape shape, const QRectF &r)
{
    QPainterPath p;
    const double x = r.x(), y = r.y(), w = r.width(), h = r.height();
    switch (shape) {
    case Shape::Rect:
    case Shape::Subroutine:
        p.addRect(r);
        break;
    case Shape::Round:
        p.addRoundedRect(r, 7, 7);
        break;
    case Shape::Stadium:
        p.addRoundedRect(r, h / 2, h / 2);
        break;
    case Shape::Circle:
        p.addEllipse(r);
        break;
    case Shape::DoubleCircle:
        p.addEllipse(r);
        p.addEllipse(r.adjusted(4, 4, -4, -4));
        break;
    case Shape::Cylinder: {
        const double ry = std::min(10.0, h * 0.15);
        p.moveTo(x, y + ry);
        p.arcTo(QRectF(x, y, w, 2 * ry), 180, -180);
        p.lineTo(x + w, y + h - ry);
        p.arcTo(QRectF(x, y + h - 2 * ry, w, 2 * ry), 0, -180);
        p.closeSubpath();
        p.moveTo(x, y + ry);
        p.arcTo(QRectF(x, y, w, 2 * ry), 180, 180);
        break;
    }
    case Shape::Flag:
        p.moveTo(x, y);
        p.lineTo(x + w, y);
        p.lineTo(x + w, y + h);
        p.lineTo(x, y + h);
        p.lineTo(x + h * 0.35, y + h / 2);
        p.closeSubpath();
        break;
    case Shape::Diamond:
        p.moveTo(x + w / 2, y);
        p.lineTo(x + w, y + h / 2);
        p.lineTo(x + w / 2, y + h);
        p.lineTo(x, y + h / 2);
        p.closeSubpath();
        break;
    case Shape::Hexagon: {
        const double d = std::min(h * 0.4, w * 0.25);
        p.moveTo(x + d, y);
        p.lineTo(x + w - d, y);
        p.lineTo(x + w, y + h / 2);
        p.lineTo(x + w - d, y + h);
        p.lineTo(x + d, y + h);
        p.lineTo(x, y + h / 2);
        p.closeSubpath();
        break;
    }
    case Shape::Parallelogram:
    case Shape::ParallelogramAlt: {
        const double d = h * 0.4 * (shape == Shape::Parallelogram ? 1 : -1);
        p.moveTo(x + std::max(0.0, d), y);
        p.lineTo(x + w + std::min(0.0, d), y);
        p.lineTo(x + w - std::max(0.0, d), y + h);
        p.lineTo(x - std::min(0.0, d), y + h);
        p.closeSubpath();
        break;
    }
    case Shape::Trapezoid:
    case Shape::TrapezoidAlt: {
        const double d = h * 0.4;
        const bool wideBottom = shape == Shape::Trapezoid;
        p.moveTo(x + (wideBottom ? d : 0), y);
        p.lineTo(x + w - (wideBottom ? d : 0), y);
        p.lineTo(x + w - (wideBottom ? 0 : d), y + h);
        p.lineTo(x + (wideBottom ? 0 : d), y + h);
        p.closeSubpath();
        break;
    }
    }
    return p;
}

void drawHead(QPainter &p, Head head, QPointF tip, QPointF from, const QColor &color, double width)
{
    if (head == Head::None)
        return;
    QLineF dir(tip, from);
    if (dir.length() < 0.01)
        return;
    dir.setLength(1);
    const QPointF u(dir.dx(), dir.dy()); // from the tip backwards
    const QPointF n(-u.y(), u.x());
    const double size = 7 + width;
    p.save();
    if (head == Head::Arrow) {
        QPainterPath arrow;
        arrow.moveTo(tip);
        arrow.lineTo(tip + u * size * 1.3 + n * size * 0.55);
        arrow.lineTo(tip + u * size * 1.3 - n * size * 0.55);
        arrow.closeSubpath();
        p.fillPath(arrow, color);
    } else if (head == Head::Circle) {
        p.setPen(QPen(color, width));
        p.setBrush(color);
        p.drawEllipse(tip + u * 4, 4, 4);
    } else {
        p.setPen(QPen(color, width + 0.6));
        const QPointF c = tip + u * 6;
        p.drawLine(c + (u + n) * 4.5, c - (u + n) * 4.5);
        p.drawLine(c + (u - n) * 4.5, c - (u - n) * 4.5);
    }
    p.restore();
}

// Crossings between two neighbouring layers, as ordered
int crossings(const QList<int> &upper, const QList<int> &lower, const QList<QPair<int, int>> &edges,
              const QList<int> &position)
{
    QList<QPair<int, int>> between;
    const QSet<int> up(upper.cbegin(), upper.cend()), down(lower.cbegin(), lower.cend());
    for (const auto &e : edges) {
        if (up.contains(e.first) && down.contains(e.second))
            between.append({position.at(e.first), position.at(e.second)});
    }
    int count = 0;
    for (int i = 0; i < between.size(); ++i)
        for (int j = i + 1; j < between.size(); ++j)
            if ((between[i].first - between[j].first) * (between[i].second - between[j].second) < 0)
                ++count;
    return count;
}

bool layoutFlowchart(FlowParser &f, const Style &style, QSizeF *size, std::function<void(QPainter &)> *paint)
{
    if (f.order.isEmpty())
        return false;
    QFont font = style.font;
    QFont labelFont = font;
    labelFont.setPixelSize(std::max(8, int(std::lround(font.pixelSize() * 0.88))));
    QFont titleFont = labelFont;
    titleFont.setBold(true);
    const QFontMetricsF fm(font);
    const bool horizontal = f.direction == QLatin1String("LR") || f.direction == QLatin1String("RL");
    const double maxText = fm.averageCharWidth() * 26;

    // Edges to a subgraph go to its first node
    QHash<QString, QString> firstOf;
    for (const QString &id : std::as_const(f.order)) {
        QString sg = f.nodes.value(id).subgraph;
        while (!sg.isEmpty()) {
            if (!firstOf.contains(sg))
                firstOf.insert(sg, id);
            sg = f.subgraphs.value(sg).parent;
        }
    }
    QList<FEdge> edges;
    for (FEdge e : std::as_const(f.edges)) {
        if (f.subgraphs.contains(e.from) && !f.nodes.value(e.from).shaped && firstOf.contains(e.from)) {
            if (f.nodes.value(e.from).order == f.order.size() - 1 || true) {
                f.order.removeAll(e.from);
                f.nodes.remove(e.from);
            }
            e.from = firstOf.value(e.from);
        }
        if (f.subgraphs.contains(e.to) && !f.nodes.value(e.to).shaped && firstOf.contains(e.to)) {
            f.order.removeAll(e.to);
            f.nodes.remove(e.to);
            e.to = firstOf.value(e.to);
        }
        if (f.nodes.contains(e.from) && f.nodes.contains(e.to))
            edges << e;
    }

    // Sizes
    const double padX = 14, padY = 9;
    for (const QString &id : std::as_const(f.order)) {
        FNode &n = f.nodes[id];
        n.lines = wrapLines(n.label, font, maxText);
        const QSizeF t = textSize(n.lines, font);
        double w = t.width() + 2 * padX, h = t.height() + 2 * padY;
        switch (n.shape) {
        case Shape::Stadium:
            w += h * 0.5;
            break;
        case Shape::Subroutine:
            w += 16;
            break;
        case Shape::Cylinder:
            h += 14;
            break;
        case Shape::Circle:
        case Shape::DoubleCircle:
            w = h = std::max(t.width() + 2 * padY, t.height() + 2 * padY) + (n.shape == Shape::DoubleCircle ? 8 : 0);
            break;
        case Shape::Diamond:
            w = t.width() * 1.35 + 2 * padX + t.height() * 0.6;
            h = t.height() * 1.6 + 2 * padY + t.width() * 0.12;
            break;
        case Shape::Hexagon:
            w += h * 0.6;
            break;
        case Shape::Parallelogram:
        case Shape::ParallelogramAlt:
        case Shape::Trapezoid:
        case Shape::TrapezoidAlt:
        case Shape::Flag:
            w += h * 0.6;
            break;
        default:
            break;
        }
        n.w = std::max(w, 50.0);
        n.h = std::max(h, 34.0);
    }

    // The graph: nodes, then dummies (one at each rank an edge passes),
    // in index space. Every edge spans two ranks at least, so that a label
    // has a rank of its own.
    struct V {
        QString id;    // a node's; empty for dummies
        double cross;  // size across the ranks
        double along;  // size along them
        int rank = 0;
        int edge = -1; // a dummy's edge
        bool label = false;
        QString subgraph;
    };
    QList<V> vs;
    QHash<QString, int> index;
    for (const QString &id : std::as_const(f.order)) {
        const FNode &n = f.nodes.value(id);
        index.insert(id, int(vs.size()));
        vs.append({id, horizontal ? n.h : n.w, horizontal ? n.w : n.h, 0, -1, false, n.subgraph});
    }
    const int nodeCount = int(vs.size());

    // Cycles broken: an edge back to a node being visited is reversed
    QList<bool> reversed(edges.size(), false);
    {
        QList<QList<int>> out(nodeCount);
        for (int i = 0; i < edges.size(); ++i)
            out[index.value(edges.at(i).from)].append(i);
        QList<int> state(nodeCount, 0);
        std::function<void(int)> visit = [&](int v) {
            state[v] = 1;
            for (int ei : out.at(v)) {
                const int w = index.value(edges.at(ei).to);
                if (w == v)
                    continue;
                if (state.at(w) == 1)
                    reversed[ei] = true;
                else if (state.at(w) == 0)
                    visit(w);
            }
            state[v] = 2;
        };
        for (int v = 0; v < nodeCount; ++v)
            if (state.at(v) == 0)
                visit(v);
    }
    // Ranks: the longest path from a source
    {
        QList<QList<QPair<int, int>>> preds(nodeCount);
        QList<int> indegree(nodeCount, 0);
        QList<QList<int>> succ(nodeCount);
        for (int i = 0; i < edges.size(); ++i) {
            int a = index.value(edges.at(i).from), b = index.value(edges.at(i).to);
            if (a == b)
                continue;
            if (reversed.at(i))
                std::swap(a, b);
            preds[b].append({a, 2 * edges.at(i).length});
            succ[a].append(b);
            ++indegree[b];
        }
        QList<int> queue;
        for (int v = 0; v < nodeCount; ++v)
            if (indegree.at(v) == 0)
                queue << v;
        for (int qi = 0; qi < queue.size(); ++qi) {
            const int v = queue.at(qi);
            for (const auto &p : preds.at(v))
                vs[v].rank = std::max(vs.at(v).rank, vs.at(p.first).rank + p.second);
            for (int w : succ.at(v))
                if (--indegree[w] == 0)
                    queue << w;
        }
        // Pull sources down next to what they lead to
        for (int v = nodeCount - 1; v >= 0; --v) {
            if (!preds.at(v).isEmpty() || succ.at(v).isEmpty())
                continue;
            int lowest = INT_MAX;
            for (int i = 0; i < edges.size(); ++i) {
                int a = index.value(edges.at(i).from), b = index.value(edges.at(i).to);
                if (reversed.at(i))
                    std::swap(a, b);
                if (a == v && b != v)
                    lowest = std::min(lowest, vs.at(b).rank - 2 * edges.at(i).length);
            }
            if (lowest != INT_MAX && lowest > vs.at(v).rank)
                vs[v].rank = lowest;
        }
    }

    // Chains of dummies; the label sits on the middle one
    struct Route {
        QList<int> points; // vertices from the edge's upper end to its lower
    };
    QList<Route> routes(edges.size());
    QList<QPair<int, int>> links; // upper -> lower, between neighbouring ranks
    for (int i = 0; i < edges.size(); ++i) {
        int a = index.value(edges.at(i).from), b = index.value(edges.at(i).to);
        if (a == b)
            continue;
        if (reversed.at(i))
            std::swap(a, b);
        Route &route = routes[i];
        route.points << a;
        const int top = vs.at(a).rank, bottom = vs.at(b).rank;
        const int labelRank = top + std::max(1, (bottom - top) / 2);
        QStringList labelLines;
        QSizeF labelSize;
        if (!edges.at(i).label.isEmpty()) {
            labelLines = wrapLines(edges.at(i).label, labelFont, maxText * 0.8);
            labelSize = textSize(labelLines, labelFont) + QSizeF(10, 6);
        }
        int prev = a;
        for (int r = top + 1; r < bottom; ++r) {
            V d;
            d.edge = i;
            d.rank = r;
            d.label = r == labelRank && !labelLines.isEmpty();
            d.cross = d.label ? (horizontal ? labelSize.height() : labelSize.width()) : 0;
            d.along = d.label ? (horizontal ? labelSize.width() : labelSize.height()) : 0;
            // Dummies of an edge inside a subgraph stay in it
            if (vs.at(a).subgraph == vs.at(b).subgraph)
                d.subgraph = vs.at(a).subgraph;
            const int di = int(vs.size());
            vs.append(d);
            links.append({prev, di});
            route.points << di;
            prev = di;
        }
        links.append({prev, b});
        route.points << b;
    }

    // Layers, ordered to cross little
    int maxRank = 0;
    for (const V &v : std::as_const(vs))
        maxRank = std::max(maxRank, v.rank);
    QList<QList<int>> layers(maxRank + 1);
    // First order: as the nodes were named, dummies after what they leave
    {
        QList<int> seq;
        QSet<int> seen;
        std::function<void(int)> walk = [&](int v) {
            if (seen.contains(v))
                return;
            seen.insert(v);
            seq << v;
            for (const auto &l : std::as_const(links))
                if (l.first == v)
                    walk(l.second);
        };
        for (int v = 0; v < nodeCount; ++v)
            walk(v);
        for (int v = 0; v < vs.size(); ++v)
            walk(v);
        for (int v : std::as_const(seq))
            layers[vs.at(v).rank].append(v);
    }
    QList<int> position(vs.size(), 0);
    const auto number = [&] {
        for (const QList<int> &layer : std::as_const(layers))
            for (int i = 0; i < layer.size(); ++i)
                position[layer.at(i)] = i;
    };
    number();
    QList<QList<int>> up(vs.size()), down(vs.size());
    for (const auto &l : std::as_const(links)) {
        down[l.first].append(l.second);
        up[l.second].append(l.first);
    }
    // What a vertex's subgraphs are, outermost first
    const auto chainOf = [&](int v) {
        QStringList chain;
        QString sg = vs.at(v).subgraph;
        while (!sg.isEmpty()) {
            chain.prepend(sg);
            sg = f.subgraphs.value(sg).parent;
        }
        return chain;
    };
    QList<QStringList> chains(vs.size());
    for (int v = 0; v < vs.size(); ++v)
        chains[v] = chainOf(v);
    // Keeps each subgraph's vertices of a layer together, where the
    // subgraph lies on average
    // Where each subgraph lies across all layers, from 0 (left) to 1
    const auto clusterPlaces = [&] {
        QHash<QString, QPair<double, int>> sums;
        for (const QList<int> &layer : std::as_const(layers)) {
            for (int i = 0; i < layer.size(); ++i) {
                for (const QString &sg : chains.at(layer.at(i))) {
                    sums[sg].first += (i + 0.5) / layer.size();
                    sums[sg].second += 1;
                }
            }
        }
        return sums;
    };
    const auto cluster = [&](QList<int> &layer, const QList<double> &key) {
        // The subgraphs keep to their place in every layer: the others
        // around them as their own keys say
        const QHash<QString, QPair<double, int>> global = clusterPlaces();
        QHash<QString, QPair<double, int>> sums;
        for (int v : std::as_const(layer)) {
            for (const QString &sg : chains.at(v)) {
                const double place = global.value(sg).first / std::max(1, global.value(sg).second);
                sums[sg].first += place * std::max<qsizetype>(1, layer.size() - 1);
                sums[sg].second += 1;
            }
        }
        std::stable_sort(layer.begin(), layer.end(), [&](int a, int b) {
            const QStringList &ca = chains.at(a), &cb = chains.at(b);
            for (int level = 0;; ++level) {
                const double ka = level < ca.size() ? sums.value(ca.at(level)).first / sums.value(ca.at(level)).second
                                                    : key.at(a);
                const double kb = level < cb.size() ? sums.value(cb.at(level)).first / sums.value(cb.at(level)).second
                                                    : key.at(b);
                if (level < ca.size() && level < cb.size() && ca.at(level) == cb.at(level))
                    continue;
                if (ka != kb)
                    return ka < kb;
                return false;
            }
        });
    };
    const auto totalCrossings = [&] {
        int c = 0;
        for (int r = 0; r + 1 < layers.size(); ++r)
            c += crossings(layers.at(r), layers.at(r + 1), links, position);
        return c;
    };
    QList<QList<int>> best = layers;
    int bestCrossings = totalCrossings();
    for (int pass = 0; pass < 16 && bestCrossings > 0; ++pass) {
        const bool downward = pass % 2 == 0;
        for (int step = 1; step < layers.size(); ++step) {
            const int r = downward ? step : int(layers.size()) - 1 - step;
            QList<double> key(vs.size(), 0);
            for (int v : std::as_const(layers[r])) {
                const QList<int> &nb = downward ? up.at(v) : down.at(v);
                if (nb.isEmpty()) {
                    key[v] = position.at(v);
                    continue;
                }
                QList<int> ps;
                for (int w : nb)
                    ps << position.at(w);
                std::sort(ps.begin(), ps.end());
                key[v] = ps.size() % 2 ? ps.at(ps.size() / 2) : (ps.at(ps.size() / 2 - 1) + ps.at(ps.size() / 2)) / 2.0;
            }
            std::stable_sort(layers[r].begin(), layers[r].end(), [&](int a, int b) { return key.at(a) < key.at(b); });
            cluster(layers[r], key);
            for (int i = 0; i < layers.at(r).size(); ++i)
                position[layers.at(r).at(i)] = i;
        }
        const int c = totalCrossings();
        if (c < bestCrossings) {
            bestCrossings = c;
            best = layers;
        }
    }
    layers = best;
    number();

    // Across the ranks: each vertex near what it connects to, in order,
    // apart enough
    const double nodeGap = 28, dummyGap = 14, clusterGap = 22;
    const auto separation = [&](int a, int b) {
        const bool dummy = vs.at(a).id.isEmpty() || vs.at(b).id.isEmpty();
        double gap = dummy ? dummyGap : nodeGap;
        const QStringList &ca = chains.at(a), &cb = chains.at(b);
        int common = 0;
        while (common < ca.size() && common < cb.size() && ca.at(common) == cb.at(common))
            ++common;
        gap += clusterGap * ((ca.size() - common) + (cb.size() - common));
        return (vs.at(a).cross + vs.at(b).cross) / 2 + gap;
    };
    QList<double> x(vs.size(), 0);
    for (const QList<int> &layer : std::as_const(layers)) {
        double at = 0;
        for (int i = 0; i < layer.size(); ++i) {
            if (i > 0)
                at += separation(layer.at(i - 1), layer.at(i));
            x[layer.at(i)] = at;
        }
    }
    const auto place = [&](QList<int> &layer, const QList<double> &want) {
        const int n = int(layer.size());
        QList<double> fwd(n), bwd(n);
        for (int i = 0; i < n; ++i)
            fwd[i] = i == 0 ? want.at(layer.at(i)) : std::max(want.at(layer.at(i)), fwd.at(i - 1) + separation(layer.at(i - 1), layer.at(i)));
        for (int i = n - 1; i >= 0; --i)
            bwd[i] = i == n - 1 ? want.at(layer.at(i)) : std::min(want.at(layer.at(i)), bwd.at(i + 1) - separation(layer.at(i), layer.at(i + 1)));
        for (int i = 0; i < n; ++i) {
            double v = (fwd.at(i) + bwd.at(i)) / 2;
            if (i > 0)
                v = std::max(v, x.at(layer.at(i - 1)) + separation(layer.at(i - 1), layer.at(i)));
            x[layer.at(i)] = v;
        }
    };
    for (int pass = 0; pass < 24; ++pass) {
        const bool downward = pass % 2 == 0;
        for (int step = 0; step < layers.size(); ++step) {
            const int r = downward ? step : int(layers.size()) - 1 - step;
            QList<double> want = x;
            for (int v : std::as_const(layers[r])) {
                QList<double> ps;
                for (int w : up.at(v))
                    ps << x.at(w);
                for (int w : down.at(v))
                    ps << x.at(w);
                if (ps.isEmpty())
                    continue;
                std::sort(ps.begin(), ps.end());
                // Dummies follow straight lines; nodes the middle of their neighbours
                const double median = ps.size() % 2 ? ps.at(ps.size() / 2) : (ps.at(ps.size() / 2 - 1) + ps.at(ps.size() / 2)) / 2;
                want[v] = vs.at(v).id.isEmpty() ? median : (median + x.at(v)) / 2;
            }
            place(layers[r], want);
        }
    }

    // Along the ranks
    QList<double> rankSize(layers.size(), 0), rankStart(layers.size(), 0);
    for (const V &v : std::as_const(vs))
        rankSize[v.rank] = std::max(rankSize.at(v.rank), v.along);
    // Room for subgraphs' titles above their first rank, and padding below
    QHash<QString, QPair<int, int>> sgRanks;
    for (int v = 0; v < nodeCount; ++v) {
        for (const QString &sg : chains.at(v)) {
            auto it = sgRanks.find(sg);
            if (it == sgRanks.end())
                sgRanks.insert(sg, {vs.at(v).rank, vs.at(v).rank});
            else
                *it = {std::min(it->first, vs.at(v).rank), std::max(it->second, vs.at(v).rank)};
        }
    }
    const QFontMetricsF tfm(titleFont);
    const double titleRoom = tfm.height() + 14;
    QList<double> extraBefore(layers.size(), 0), extraAfter(layers.size(), 0);
    for (auto it = sgRanks.cbegin(); it != sgRanks.cend(); ++it) {
        extraBefore[it->first] += horizontal ? 18 : titleRoom;
        extraAfter[it->second] += 14;
    }
    const double rankGap = 16;
    double along = 0;
    for (int r = 0; r < layers.size(); ++r) {
        along += extraBefore.at(r);
        rankStart[r] = along;
        along += rankSize.at(r) + (rankSize.at(r) > 0 || r % 2 == 0 ? rankGap : 4) + extraAfter.at(r);
    }
    const double totalAlong = along;

    // Into the diagram's direction
    const auto toPoint = [&](double cross, double a) {
        if (f.direction == QLatin1String("BT"))
            return QPointF(cross, totalAlong - a);
        if (f.direction == QLatin1String("LR"))
            return QPointF(a, cross);
        if (f.direction == QLatin1String("RL"))
            return QPointF(totalAlong - a, cross);
        return QPointF(cross, a);
    };
    const auto center = [&](int v) {
        return toPoint(x.at(v), rankStart.at(vs.at(v).rank) + rankSize.at(vs.at(v).rank) / 2);
    };
    // A vertex's ends along the ranks, upper (-1) or lower (+1)
    const auto end = [&](int v, int side, double offset) {
        const double a = rankStart.at(vs.at(v).rank) + rankSize.at(vs.at(v).rank) / 2 + side * vs.at(v).along / 2;
        return toPoint(x.at(v) + offset, a);
    };
    QHash<QString, QRectF> nodeRect;
    for (int v = 0; v < nodeCount; ++v) {
        const FNode &n = f.nodes.value(vs.at(v).id);
        const QPointF c = center(v);
        nodeRect.insert(n.id, QRectF(c.x() - n.w / 2, c.y() - n.h / 2, n.w, n.h));
    }

    // Edges as curves; where several leave or enter one side, spread out
    struct Drawn {
        QPainterPath path;
        QPointF startTip, startFrom, endTip, endFrom;
        Head start, end;
        int style;
        QStringList label;
        QPointF labelAt;
    };
    QList<Drawn> drawn;
    QHash<QPair<int, int>, QList<int>> sideEdges; // (vertex, side) -> edges, for spreading
    for (int i = 0; i < edges.size(); ++i) {
        if (routes.at(i).points.size() < 2)
            continue;
        const QList<int> &pts = routes.at(i).points;
        sideEdges[{pts.first(), 1}].append(i);
        sideEdges[{pts.last(), -1}].append(i);
    }
    const auto spread = [&](int v, int side, int edge) {
        QList<int> list = sideEdges.value({v, side});
        if (list.size() < 2 || vs.at(v).id.isEmpty())
            return 0.0;
        // Pointed and round shapes: their tip is the one place on the edge
        const Shape shape = f.nodes.value(vs.at(v).id).shape;
        if (shape == Shape::Diamond || shape == Shape::Circle || shape == Shape::DoubleCircle)
            return 0.0;
        // Ordered by where the other end goes
        std::sort(list.begin(), list.end(), [&](int a, int b) {
            const QList<int> &pa = routes.at(a).points, &pb = routes.at(b).points;
            const int na = side > 0 ? pa.at(1) : pa.at(pa.size() - 2);
            const int nb = side > 0 ? pb.at(1) : pb.at(pb.size() - 2);
            return x.at(na) < x.at(nb);
        });
        const int k = int(list.indexOf(edge));
        const double room = std::min(16.0, vs.at(v).cross * 0.7 / list.size());
        return (k - (list.size() - 1) / 2.0) * room;
    };
    for (int i = 0; i < edges.size(); ++i) {
        const FEdge &e = edges.at(i);
        Drawn d;
        d.style = e.style;
        d.start = reversed.at(i) ? e.end : e.start;
        d.end = reversed.at(i) ? e.start : e.end;
        const QList<int> &pts = routes.at(i).points;
        if (pts.isEmpty()) { // a loop onto itself: out of one side and back
            const QRectF r = nodeRect.value(e.from);
            const QPointF a = horizontal ? QPointF(r.center().x() - r.width() / 4, r.bottom())
                                         : QPointF(r.right(), r.center().y() - r.height() / 4);
            const QPointF b = horizontal ? QPointF(r.center().x() + r.width() / 4, r.bottom())
                                         : QPointF(r.right(), r.center().y() + r.height() / 4);
            const QPointF out = horizontal ? QPointF(0, 30) : QPointF(30, 0);
            d.path.moveTo(a);
            d.path.cubicTo(a + out, b + out, b);
            d.startTip = a;
            d.startFrom = a + out;
            d.endTip = b;
            d.endFrom = b + out;
            if (!e.label.isEmpty()) {
                d.label = wrapLines(e.label, labelFont, maxText * 0.8);
                d.labelAt = (a + b) / 2 + out * 1.3;
            }
            drawn << d;
            continue;
        }
        // Points along the way, in layout space: (cross, along)
        struct P {
            double cross, along;
            bool breakAfter;
        };
        QList<P> path;
        const int first = pts.first(), last = pts.last();
        const auto alongOf = [&](int v, int side) {
            return rankStart.at(vs.at(v).rank) + rankSize.at(vs.at(v).rank) / 2 + side * vs.at(v).along / 2;
        };
        path.append({x.at(first) + spread(first, 1, i), alongOf(first, 1), false});
        for (int k = 1; k + 1 < pts.size(); ++k) {
            const int v = pts.at(k);
            if (vs.at(v).label) {
                path.append({x.at(v), alongOf(v, -1), true});
                path.append({x.at(v), alongOf(v, 1), false});
                d.label = wrapLines(e.label, labelFont, maxText * 0.8);
                d.labelAt = center(v);
            } else {
                path.append({x.at(v), alongOf(v, 0), false});
            }
        }
        path.append({x.at(last) + spread(last, -1, i), alongOf(last, -1), false});
        // Points that lie (nearly) on the line between their neighbours
        // only make the curve wobble
        for (int k = 1; k + 1 < path.size();) {
            const P &a = path.at(k - 1), &b = path.at(k), &c = path.at(k + 1);
            if (a.breakAfter || b.breakAfter || (k >= 1 && path.at(k - 1).breakAfter)) {
                ++k;
                continue;
            }
            const bool labelEnd = k + 1 < path.size() && b.along == c.along; // never: keeps the shape
            const double t = (b.along - a.along) / std::max(1e-6, c.along - a.along);
            const double onLine = a.cross + t * (c.cross - a.cross);
            if (!labelEnd && std::abs(onLine - b.cross) < 14 && !(k > 0 && path.at(k - 1).breakAfter)) {
                // A label's lower point must stay
                bool labelPoint = false;
                for (int v : pts)
                    if (vs.at(v).label && std::abs(x.at(v) - b.cross) < 1e-6)
                        labelPoint = true;
                if (!labelPoint) {
                    path.removeAt(k);
                    continue;
                }
            }
            ++k;
        }
        // A node of round or pointed shape: the curve to its edge, not the
        // box around it
        Q_UNUSED(end)
        bool moved = false;
        for (int k = 0; k + 1 < path.size(); ++k) {
            const P &p0 = path.at(k), &p1 = path.at(k + 1);
            const QPointF a = toPoint(p0.cross, p0.along), b = toPoint(p1.cross, p1.along);
            if (!moved) {
                d.path.moveTo(a);
                moved = true;
            }
            if (p0.breakAfter) {
                d.path.moveTo(b);
                continue;
            }
            const double mid = (p0.along + p1.along) / 2;
            const QPointF c1 = toPoint(p0.cross, mid), c2 = toPoint(p1.cross, mid);
            d.path.cubicTo(c1, c2, b);
            if (k == 0) {
                d.startTip = a;
                d.startFrom = c1;
            }
            if (k + 2 == path.size()) {
                d.endTip = b;
                d.endFrom = c2;
            }
        }
        drawn << d;
    }

    // Subgraphs: around what they hold, the inner ones first
    struct Box {
        QRectF rect;
        QString title;
        int depth;
    };
    QHash<QString, QRectF> sgRect;
    QStringList byDepth = f.subgraphOrder;
    std::sort(byDepth.begin(), byDepth.end(),
              [&](const QString &a, const QString &b) { return f.subgraphs.value(a).depth > f.subgraphs.value(b).depth; });
    for (const QString &sg : std::as_const(byDepth)) {
        QRectF r;
        for (int v = 0; v < nodeCount; ++v)
            if (vs.at(v).subgraph == sg)
                r = r.isNull() ? nodeRect.value(vs.at(v).id) : r.united(nodeRect.value(vs.at(v).id));
        for (const QString &child : std::as_const(f.subgraphOrder))
            if (f.subgraphs.value(child).parent == sg && sgRect.contains(child))
                r = r.isNull() ? sgRect.value(child) : r.united(sgRect.value(child));
        if (r.isNull())
            continue;
        r.adjust(-14, -(horizontal ? titleRoom - 4 : titleRoom - 4), 14, 12);
        sgRect.insert(sg, r);
    }
    QList<Box> boxes;
    for (const QString &sg : std::as_const(f.subgraphOrder))
        if (sgRect.contains(sg))
            boxes.append({sgRect.value(sg), f.subgraphs.value(sg).title, f.subgraphs.value(sg).depth});

    // Everything in view, with a margin
    QRectF bounds;
    for (const QRectF &r : std::as_const(nodeRect))
        bounds = bounds.isNull() ? r : bounds.united(r);
    for (const Box &b : std::as_const(boxes))
        bounds = bounds.united(b.rect);
    for (const Drawn &d : std::as_const(drawn)) {
        bounds = bounds.united(d.path.boundingRect());
        if (!d.label.isEmpty()) {
            const QSizeF s = textSize(d.label, labelFont);
            bounds = bounds.united(QRectF(d.labelAt - QPointF(s.width() / 2 + 6, s.height() / 2 + 4), s + QSizeF(12, 8)));
        }
    }
    const double margin = 6;
    const QPointF shift(margin - bounds.left(), margin - bounds.top());
    *size = QSizeF(std::ceil(bounds.width() + 2 * margin), std::ceil(bounds.height() + 2 * margin));

    QList<FNode> nodes;
    for (const QString &id : std::as_const(f.order))
        nodes << f.nodes.value(id);
    *paint = [=](QPainter &p) {
        p.save();
        p.translate(shift);
        p.setRenderHint(QPainter::Antialiasing);
        for (const Box &b : boxes) {
            p.setPen(QPen(alpha(style.muted, 0.55), 1));
            p.setBrush(alpha(style.muted, 0.07));
            p.drawRoundedRect(b.rect, 8, 8);
            if (!b.title.isEmpty()) {
                const QStringList lines = wrapLines(b.title, titleFont, b.rect.width() - 20);
                drawLines(p, lines.mid(0, 1), titleFont, style.muted, b.rect.left() + 10, b.rect.top() + titleRoom / 2 - 1,
                          Qt::AlignLeft);
            }
        }
        for (const Drawn &d : drawn) {
            const double width = d.style == 2 ? 2.6 : 1.4;
            QPen pen(style.line, width);
            pen.setCapStyle(Qt::FlatCap);
            if (d.style == 1)
                pen.setDashPattern({3, 3});
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            // Short of the tips, so the heads end in points
            QPainterPath path = d.path;
            p.drawPath(path);
            drawHead(p, d.end, d.endTip, d.endFrom, style.line, width);
            drawHead(p, d.start, d.startTip, d.startFrom, style.line, width);
            if (!d.label.isEmpty())
                drawLines(p, d.label, labelFont, style.text, d.labelAt.x(), d.labelAt.y());
        }
        for (const FNode &n : nodes) {
            const QRectF r = nodeRect.value(n.id);
            p.setPen(QPen(alpha(style.accent, 0.8), 1.3));
            p.setBrush(alpha(style.accent, 0.12));
            p.drawPath(shapePath(n.shape, r));
            if (n.shape == Shape::Subroutine) {
                p.drawLine(QPointF(r.left() + 7, r.top()), QPointF(r.left() + 7, r.bottom()));
                p.drawLine(QPointF(r.right() - 7, r.top()), QPointF(r.right() - 7, r.bottom()));
            }
            const double dy = n.shape == Shape::Cylinder ? 5 : 0;
            const double dx = n.shape == Shape::Flag ? r.height() * 0.15 : 0;
            drawLines(p, n.lines, font, style.text, r.center().x() + dx, r.center().y() + dy);
        }
        p.restore();
    };
    return true;
}

// --- Sequence diagrams -------------------------------------------------------

struct Participant {
    QString id;
    QString label;
    bool actor = false;
};

struct Event {
    enum Kind { Message, Note, BlockStart, BlockDivider, BlockEnd };
    Kind kind = Message;
    int from = -1, to = -1;
    QString text;
    QString arrow;   // a message's
    QString where;   // a note's: left, right, over
    QString block;   // loop, alt, ...
};

Event blockEnd()
{
    Event e;
    e.kind = Event::BlockEnd;
    return e;
}

bool layoutSequence(const QStringList &statements, const Style &style, QSizeF *size,
                    std::function<void(QPainter &)> *paint, QString *error)
{
    QList<Participant> participants;
    QHash<QString, int> byId;
    QList<Event> events;
    bool autonumber = false;
    const auto participant = [&](const QString &rawId) {
        const QString id = rawId.trimmed();
        if (!byId.contains(id)) {
            byId.insert(id, int(participants.size()));
            participants.append({id, id, false});
        }
        return byId.value(id);
    };
    static const QRegularExpression declare(QStringLiteral(R"(^(participant|actor)\s+(.+?)(?:\s+as\s+(.+))?$)"),
                                            QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression message(
        QStringLiteral(R"(^(.+?)\s*(<<-->>|<<->>|-->>|->>|-->|->|--x|-x|--\)|-\))\s*([+-]?)\s*(.+?)\s*:(.*)$)"));
    static const QRegularExpression note(
        QStringLiteral(R"(^note\s+(left of|right of|over)\s+([^:,]+?)(?:\s*,\s*([^:]+?))?\s*:(.*)$)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression block(QStringLiteral(R"(^(loop|alt|opt|par|critical|break|rect|box)\b\s*(.*)$)"),
                                          QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression divider(QStringLiteral(R"(^(else|and|option)\b\s*(.*)$)"),
                                            QRegularExpression::CaseInsensitiveOption);
    int open = 0;
    for (int i = 1; i < statements.size(); ++i) {
        const QString s = statements.at(i).trimmed();
        if (s.isEmpty())
            continue;
        const QString lower = s.toLower();
        if (lower == QLatin1String("autonumber") || lower.startsWith(QLatin1String("autonumber "))) {
            autonumber = true;
            continue;
        }
        if (lower.startsWith(QLatin1String("activate ")) || lower.startsWith(QLatin1String("deactivate "))
            || lower.startsWith(QLatin1String("title")) || lower.startsWith(QLatin1String("acc"))
            || lower.startsWith(QLatin1String("link ")) || lower.startsWith(QLatin1String("links ")))
            continue;
        QRegularExpressionMatch m = declare.match(s);
        if (m.hasMatch()) {
            const int p = participant(m.captured(2));
            participants[p].actor = m.captured(1).toLower() == QLatin1String("actor");
            if (!m.captured(3).isEmpty())
                participants[p].label = m.captured(3).trimmed();
            continue;
        }
        if (lower == QLatin1String("end")) {
            if (open > 0) {
                --open;
                events.append(blockEnd());
            }
            continue;
        }
        m = note.match(s);
        if (m.hasMatch()) {
            Event e;
            e.kind = Event::Note;
            e.where = m.captured(1).toLower().section(QLatin1Char(' '), 0, 0);
            e.from = participant(m.captured(2));
            e.to = m.captured(3).isEmpty() ? e.from : participant(m.captured(3));
            e.text = m.captured(4).trimmed();
            events << e;
            continue;
        }
        m = block.match(s);
        if (m.hasMatch()) {
            Event e;
            e.kind = Event::BlockStart;
            e.block = m.captured(1).toLower();
            e.text = e.block == QLatin1String("rect") || e.block == QLatin1String("box") ? QString() : m.captured(2).trimmed();
            events << e;
            ++open;
            continue;
        }
        m = divider.match(s);
        if (m.hasMatch() && open > 0) {
            Event e;
            e.kind = Event::BlockDivider;
            e.block = m.captured(1).toLower();
            e.text = m.captured(2).trimmed();
            events << e;
            continue;
        }
        m = message.match(s);
        if (m.hasMatch()) {
            Event e;
            e.kind = Event::Message;
            e.from = participant(m.captured(1));
            e.arrow = m.captured(2);
            e.to = participant(m.captured(4));
            e.text = m.captured(5).trimmed();
            events << e;
            continue;
        }
        *error = QStringLiteral("Can't read “%1”").arg(s.left(60));
        return false;
    }
    while (open-- > 0)
        events.append(blockEnd());
    if (participants.isEmpty()) {
        *error = QStringLiteral("No participants");
        return false;
    }

    QFont font = style.font;
    QFont small = font;
    small.setPixelSize(std::max(8, int(std::lround(font.pixelSize() * 0.88))));
    QFont bold = small;
    bold.setBold(true);
    const QFontMetricsF fm(font), sm(small);
    const double maxText = fm.averageCharWidth() * 30;
    const int n = int(participants.size());

    // Participants' boxes
    QList<QStringList> names(n);
    QList<QSizeF> boxSize(n);
    double headHeight = 0;
    for (int i = 0; i < n; ++i) {
        names[i] = wrapLines(participants.at(i).label, font, maxText);
        const QSizeF t = textSize(names.at(i), font);
        boxSize[i] = QSizeF(std::max(t.width() + 28, 70.0), t.height() + 18 + (participants.at(i).actor ? 34 : 0));
        headHeight = std::max(headHeight, boxSize.at(i).height());
    }
    // How far apart the lifelines must be
    QList<QList<QPair<int, double>>> needs(n); // right end -> (left end, distance)
    for (int i = 1; i < n; ++i)
        needs[i].append({i - 1, (boxSize.at(i - 1).width() + boxSize.at(i).width()) / 2 + 24});
    QList<QStringList> texts(events.size());
    for (int k = 0; k < events.size(); ++k) {
        const Event &e = events.at(k);
        if (e.kind == Event::Message) {
            texts[k] = wrapLines((autonumber ? QStringLiteral("%1 ").arg(0) : QString()) + e.text, small, maxText);
            const double w = textSize(texts.at(k), small).width() + (autonumber ? 18 : 0);
            const int a = std::min(e.from, e.to), b = std::max(e.from, e.to);
            if (a == b) {
                if (a + 1 < n)
                    needs[a + 1].append({a, w + 46});
            } else {
                needs[b].append({a, w + 28});
            }
            if (autonumber)
                texts[k] = wrapLines(e.text, small, maxText);
        } else if (e.kind == Event::Note) {
            texts[k] = wrapLines(e.text, small, maxText * 0.8);
            const double w = textSize(texts.at(k), small).width() + 20;
            const int a = std::min(e.from, e.to), b = std::max(e.from, e.to);
            if (e.where == QLatin1String("right") && a + 1 < n)
                needs[a + 1].append({a, w + 24});
            else if (e.where == QLatin1String("left") && a > 0)
                needs[a].append({a - 1, w + 24});
            else if (e.where == QLatin1String("over") && b > a)
                needs[b].append({a, w - 20});
        } else if (e.kind == Event::BlockStart || e.kind == Event::BlockDivider) {
            texts[k] = wrapLines(e.text, small, maxText);
        }
    }
    QList<double> cx(n, 0);
    cx[0] = boxSize.at(0).width() / 2;
    for (int i = 1; i < n; ++i) {
        double at = cx.at(i - 1);
        for (const auto &need : needs.at(i))
            at = std::max(at, cx.at(need.first) + need.second);
        cx[i] = at;
    }
    // Room on the outer sides for notes and loops
    double leftRoom = 0, rightRoom = 0;
    for (int k = 0; k < events.size(); ++k) {
        const Event &e = events.at(k);
        const double w = textSize(texts.at(k), small).width() + 24;
        if (e.kind == Event::Note && e.where == QLatin1String("left") && e.from == 0)
            leftRoom = std::max(leftRoom, w - boxSize.at(0).width() / 2 + 6);
        if (e.kind == Event::Note && e.where == QLatin1String("right") && e.from == n - 1)
            rightRoom = std::max(rightRoom, w - boxSize.at(n - 1).width() / 2 + 6);
        if (e.kind == Event::Message && e.from == e.to && e.from == n - 1)
            rightRoom = std::max(rightRoom, w + 30 - boxSize.at(n - 1).width() / 2);
    }

    // Down the page
    struct Row {
        int event;
        double y;      // where its line or box is
        double height;
    };
    QList<Row> rows;
    const double lineH = sm.lineSpacing();
    double y = headHeight + 20;
    struct OpenBlock {
        int start;
        double top;
        int lo, hi;
        QList<QPair<double, int>> dividers; // y, event
        int depth;
        double right = -1e9; // what sticks out to the right: a message to itself
    };
    QList<OpenBlock> stack;
    struct BlockDrawn {
        QRectF rect;
        QString kind;
        QStringList title;
        QList<QPair<double, QStringList>> dividers;
        int depth;
    };
    QList<BlockDrawn> blocks;
    int number = 0;
    QList<int> numbers(events.size(), 0);
    const auto involve = [&](int a, int b) {
        for (OpenBlock &ob : stack) {
            ob.lo = std::min({ob.lo, a, b});
            ob.hi = std::max({ob.hi, a, b});
        }
    };
    for (int k = 0; k < events.size(); ++k) {
        const Event &e = events.at(k);
        const double textH = texts.at(k).isEmpty() ? 0 : texts.at(k).size() * lineH;
        switch (e.kind) {
        case Event::Message: {
            numbers[k] = ++number;
            const bool self = e.from == e.to;
            y += textH + 4;
            rows.append({k, y, self ? 22.0 : 0.0});
            y += (self ? 30 : 0) + 18;
            involve(e.from, e.to);
            if (self) {
                const double reach = cx.at(e.from) + 8 + textSize(texts.at(k), small).width() + 16;
                for (OpenBlock &ob : stack)
                    ob.right = std::max(ob.right, reach);
            }
            break;
        }
        case Event::Note: {
            const double h = textH + 12;
            rows.append({k, y, h});
            y += h + 14;
            involve(e.from, e.to);
            break;
        }
        case Event::BlockStart:
            stack.append({k, y, INT_MAX, INT_MIN, {}, int(stack.size()), -1e9});
            y += std::max(lineH, textH) + 14;
            break;
        case Event::BlockDivider:
            if (!stack.isEmpty())
                stack.last().dividers.append({y, k});
            y += std::max(lineH, textH) + 14;
            break;
        case Event::BlockEnd: {
            if (stack.isEmpty())
                break;
            const OpenBlock ob = stack.takeLast();
            const int lo = ob.lo == INT_MAX ? 0 : ob.lo, hi = ob.hi == INT_MIN ? n - 1 : ob.hi;
            const double pad = 14 + 8 * (int(stack.size()) >= 0 ? 0 : 0);
            BlockDrawn b;
            b.kind = events.at(ob.start).block;
            b.title = texts.at(ob.start);
            b.depth = ob.depth;
            const double left = cx.at(lo) - std::max(boxSize.at(lo).width() / 2, 40.0) - pad + ob.depth * 0;
            double right = cx.at(hi) + std::max(boxSize.at(hi).width() / 2, 40.0) + pad;
            // A loop onto the last one sticks out to the right
            right = std::max({right, left + 120, ob.right + ob.depth * 8});
            b.rect = QRectF(left, ob.top - 6, right - left, y - ob.top + 2);
            for (const auto &d : ob.dividers)
                b.dividers.append({d.first - 6, texts.at(d.second)});
            blocks.append(b);
            y += 10;
            // The outer ones take in the inner
            for (OpenBlock &outer : stack) {
                outer.lo = std::min(outer.lo, lo);
                outer.hi = std::max(outer.hi, hi);
                outer.right = std::max(outer.right, right + 8);
            }
            break;
        }
        }
    }
    // Inner blocks a little inside the outer
    for (BlockDrawn &b : blocks)
        b.rect.adjust(b.depth * 8, 0, -b.depth * 8, 0);
    const double bottom = y + 6;

    double minX = -leftRoom, maxX = cx.at(n - 1) + boxSize.at(n - 1).width() / 2 + rightRoom;
    for (const BlockDrawn &b : std::as_const(blocks)) {
        minX = std::min(minX, b.rect.left());
        maxX = std::max(maxX, b.rect.right());
    }
    minX = std::min(minX, cx.at(0) - boxSize.at(0).width() / 2);
    const double margin = 6;
    const double shiftX = margin - minX;
    *size = QSizeF(std::ceil(maxX - minX + 2 * margin), std::ceil(bottom + headHeight + 2 * margin));

    *paint = [=](QPainter &p) {
        p.save();
        p.translate(shiftX, margin);
        p.setRenderHint(QPainter::Antialiasing);
        // Blocks under everything
        for (const BlockDrawn &b : blocks) {
            const bool rect = b.kind == QLatin1String("rect") || b.kind == QLatin1String("box");
            p.setPen(rect ? Qt::NoPen : QPen(alpha(style.muted, 0.6), 1));
            p.setBrush(alpha(style.muted, rect ? 0.1 : 0.04));
            p.drawRoundedRect(b.rect, 4, 4);
            if (rect)
                continue;
            // Its kind in a tab, its condition beside it
            const double tabW = QFontMetricsF(bold).horizontalAdvance(b.kind) + 16;
            const double tabH = QFontMetricsF(bold).height() + 6;
            QPainterPath tab;
            tab.moveTo(b.rect.topLeft());
            tab.lineTo(b.rect.left() + tabW, b.rect.top());
            tab.lineTo(b.rect.left() + tabW, b.rect.top() + tabH - 5);
            tab.lineTo(b.rect.left() + tabW - 5, b.rect.top() + tabH);
            tab.lineTo(b.rect.left(), b.rect.top() + tabH);
            tab.closeSubpath();
            p.fillPath(tab, alpha(style.muted, 0.18));
            drawLines(p, {b.kind}, bold, style.text, b.rect.left() + 8, b.rect.top() + tabH / 2, Qt::AlignLeft);
            if (!b.title.isEmpty() && !b.title.first().isEmpty()) {
                QStringList t = b.title;
                t[0] = QLatin1Char('[') + t.first();
                t.last() += QLatin1Char(']');
                drawLines(p, t, small, style.text, b.rect.left() + tabW + 8,
                          b.rect.top() + tabH / 2 + (t.size() - 1) * lineH / 2, Qt::AlignLeft);
            }
            for (const auto &d : b.dividers) {
                QPen dash(alpha(style.muted, 0.6), 1);
                dash.setDashPattern({4, 3});
                p.setPen(dash);
                p.drawLine(QPointF(b.rect.left(), d.first), QPointF(b.rect.right(), d.first));
                if (!d.second.isEmpty() && !d.second.first().isEmpty()) {
                    QStringList t = d.second;
                    t[0] = QLatin1Char('[') + t.first();
                    t.last() += QLatin1Char(']');
                    drawLines(p, t, small, style.text, b.rect.left() + 8, d.first + 4 + t.size() * lineH / 2, Qt::AlignLeft);
                }
            }
        }
        // Lifelines
        QPen life(alpha(style.line, 0.6), 1);
        life.setDashPattern({4, 4});
        p.setPen(life);
        for (int i = 0; i < n; ++i)
            p.drawLine(QPointF(cx.at(i), headHeight), QPointF(cx.at(i), bottom));
        // Participants, at the top and the bottom
        const auto drawParticipant = [&](int i, double top) {
            const QSizeF s = boxSize.at(i);
            const QRectF r(cx.at(i) - s.width() / 2, top + headHeight - s.height(), s.width(), s.height());
            if (participants.at(i).actor) {
                p.setPen(QPen(style.accent, 1.5));
                p.setBrush(Qt::NoBrush);
                const double fx = cx.at(i), fy = r.top() + 4;
                p.drawEllipse(QPointF(fx, fy + 5), 5, 5);
                p.drawLine(QPointF(fx, fy + 10), QPointF(fx, fy + 22));
                p.drawLine(QPointF(fx - 9, fy + 14), QPointF(fx + 9, fy + 14));
                p.drawLine(QPointF(fx, fy + 22), QPointF(fx - 7, fy + 31));
                p.drawLine(QPointF(fx, fy + 22), QPointF(fx + 7, fy + 31));
                const QRectF label(r.left(), r.top() + 34, r.width(), r.height() - 34);
                drawLines(p, names.at(i), font, style.text, label.center().x(), label.center().y());
            } else {
                p.setPen(QPen(alpha(style.accent, 0.8), 1.3));
                p.setBrush(alpha(style.accent, 0.12));
                p.drawRoundedRect(r, 5, 5);
                drawLines(p, names.at(i), font, style.text, r.center().x(), r.center().y());
            }
        };
        for (int i = 0; i < n; ++i) {
            drawParticipant(i, 0);
            drawParticipant(i, bottom);
        }
        // Messages and notes
        for (const Row &row : rows) {
            const Event &e = events.at(row.event);
            const QStringList &t = texts.at(row.event);
            if (e.kind == Event::Note) {
                const double w = textSize(t, small).width() + 20;
                const int a = std::min(e.from, e.to), b = std::max(e.from, e.to);
                double left;
                double width = w;
                if (e.where == QLatin1String("left"))
                    left = cx.at(a) - 12 - w;
                else if (e.where == QLatin1String("right"))
                    left = cx.at(a) + 12;
                else {
                    left = std::min(cx.at(a), cx.at(b)) - 20;
                    width = std::max(w, cx.at(b) - cx.at(a) + 40);
                    left = (cx.at(a) + cx.at(b)) / 2 - width / 2;
                }
                const QRectF r(left, row.y, width, row.height);
                p.setPen(QPen(alpha(style.note, 0.7), 1));
                p.setBrush(alpha(style.note, 0.16));
                p.drawRect(r);
                drawLines(p, t, small, style.text, r.center().x(), r.center().y());
                continue;
            }
            const bool dashed = e.arrow.startsWith(QLatin1String("--")) || e.arrow.startsWith(QLatin1String("<<--"));
            QPen pen(style.line, 1.4);
            if (dashed)
                pen.setDashPattern({4, 3});
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            const double x1 = cx.at(e.from), x2 = cx.at(e.to);
            const Head head = e.arrow.endsWith(QLatin1String(">>")) ? Head::Arrow
                              : e.arrow.endsWith(QLatin1Char('x'))   ? Head::Cross
                              : e.arrow.endsWith(QLatin1Char(')'))   ? Head::Circle
                                                                     : Head::None;
            const bool both = e.arrow.startsWith(QLatin1String("<<"));
            QPointF tip, from;
            double labelX;
            if (e.from == e.to) {
                QPainterPath loop;
                loop.moveTo(x1, row.y);
                loop.lineTo(x1 + 34, row.y);
                loop.lineTo(x1 + 34, row.y + row.height);
                loop.lineTo(x1 + 2, row.y + row.height);
                p.drawPath(loop);
                tip = QPointF(x1 + 2, row.y + row.height);
                from = QPointF(x1 + 34, row.y + row.height);
                labelX = x1 + 8 + textSize(t, small).width() / 2;
            } else {
                const double dir = x2 > x1 ? 1 : -1;
                p.drawLine(QPointF(x1, row.y), QPointF(x2 - dir * 2, row.y));
                tip = QPointF(x2 - dir * 1, row.y);
                from = QPointF(x1, row.y);
                labelX = (x1 + x2) / 2;
                if (both)
                    drawHead(p, Head::Arrow, QPointF(x1 + dir, row.y), QPointF(x2, row.y), style.line, 1.4);
            }
            if (head == Head::Circle) { // async: an open arrow
                QPen open(style.line, 1.4);
                p.setPen(open);
                QLineF back(tip, from);
                back.setLength(9);
                const QLineF a = QLineF(tip, back.p2()).normalVector();
                QLineF side1(back.p2(), back.p2() + (a.p2() - a.p1()) * 0.5);
                QLineF side2(back.p2(), back.p2() - (a.p2() - a.p1()) * 0.5);
                p.drawLine(tip, side1.p2());
                p.drawLine(tip, side2.p2());
            } else {
                drawHead(p, head, tip, from, style.line, 1.4);
            }
            const double textTop = row.y - 4 - t.size() * lineH;
            if (autonumber) {
                const QString num = QString::number(numbers.at(row.event));
                const double r = 8;
                const QPointF c(x1 + (e.from == e.to || x2 > x1 ? -0 : 0), row.y);
                p.setPen(Qt::NoPen);
                p.setBrush(style.accent);
                p.drawEllipse(c, r, r);
                drawLines(p, {num}, small, QColor(255, 255, 255), c.x(), c.y());
            }
            drawLines(p, t, small, style.text, labelX, textTop + t.size() * lineH / 2);
        }
        p.restore();
    };
    return true;
}

} // namespace

Diagram::Diagram(const QString &code, const Style &style)
{
    // Statements: lines, and ; in a flowchart's; no comments
    QStringList lines;
    for (QString line : code.split(QLatin1Char('\n'))) {
        const qsizetype comment = line.indexOf(QLatin1String("%%"));
        if (comment >= 0)
            line.truncate(comment);
        line = line.trimmed();
        if (!line.isEmpty())
            lines << line;
    }
    // Front matter (--- title: ... ---) left out
    if (!lines.isEmpty() && lines.first() == QLatin1String("---")) {
        const qsizetype close = lines.indexOf(QStringLiteral("---"), 1);
        lines = close > 0 ? lines.mid(close + 1) : QStringList();
    }
    if (lines.isEmpty()) {
        m_error = QStringLiteral("Nothing to draw");
        return;
    }
    const QString kind = lines.first().section(QLatin1Char(' '), 0, 0).toLower();
    if (kind == QLatin1String("graph") || kind == QLatin1String("flowchart") || kind == QLatin1String("flowchart-elk")) {
        QStringList statements;
        for (const QString &line : std::as_const(lines)) {
            // ; ends a statement, outside quotes
            QString current;
            bool quoted = false;
            for (const QChar c : line) {
                if (c == QLatin1Char('"'))
                    quoted = !quoted;
                if (c == QLatin1Char(';') && !quoted) {
                    statements << current;
                    current.clear();
                } else {
                    current += c;
                }
            }
            statements << current;
        }
        FlowParser parser;
        parser.parse(statements);
        if (!parser.error.isEmpty()) {
            m_error = parser.error;
            return;
        }
        if (!layoutFlowchart(parser, style, &m_size, &m_paint))
            m_error = QStringLiteral("Nothing to draw");
        return;
    }
    if (kind == QLatin1String("sequencediagram")) {
        if (!layoutSequence(lines, style, &m_size, &m_paint, &m_error) && m_error.isEmpty())
            m_error = QStringLiteral("Nothing to draw");
        return;
    }
    m_error = QStringLiteral("Only flowcharts and sequence diagrams are drawn, not “%1”").arg(lines.first().left(40));
}

void Diagram::paint(QPainter *painter) const
{
    if (m_paint)
        m_paint(*painter);
}

} // namespace Mermaid
