#pragma once

#include <QColor>
#include <QFont>
#include <QSizeF>
#include <QString>

#include <functional>
#include <memory>

class QPainter;

// Mermaid diagrams, as notes have them in ```mermaid blocks, laid out and
// drawn without a web engine: flowcharts (graph, flowchart) and sequence
// diagrams. Other kinds report an error and stay code.
//
// Flowcharts: the node shapes ([ ], ( ), ([ ]), [[ ]], [( )], (( )),
// ((( ))), > ], { }, {{ }}, [/ /], [\ \], [/ \], [\ /]), edges (-->, ---,
// -.->, ==>, --o, --x, <-->, longer ones) with |labels| or -- labels -->,
// chains (A --> B --> C) and & (A & B --> C), subgraphs and the four
// directions. Styling (classDef, style, click) is left out.
//
// Sequence diagrams: participants and actors (as), messages (->, ->>,
// -->, -->>, -x, --x, -), --)), notes (left of, right of, over), loop,
// alt / else, opt, par / and, critical / option, break, rect and
// autonumber.
namespace Mermaid {

struct Style {
    QFont font;
    QColor text;
    QColor line;     // edges, lifelines
    QColor accent;   // nodes, participants
    QColor muted;    // subgraphs, blocks
    QColor note;     // sequence diagrams' notes
};

class Diagram
{
public:
    Diagram(const QString &code, const Style &style);

    bool ok() const { return m_error.isEmpty(); }
    // Why it can't be drawn
    QString error() const { return m_error; }
    QSizeF size() const { return m_size; }
    // Draws it with its top left corner at (0, 0)
    void paint(QPainter *painter) const;

private:
    QString m_error;
    QSizeF m_size;
    std::function<void(QPainter &)> m_paint;
};

} // namespace Mermaid
