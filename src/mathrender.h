#pragma once

#include <QColor>
#include <QFont>
#include <QSizeF>
#include <QString>

#include <memory>

class QPainter;

// Formulas written in TeX, as notes have them between $ and $ (in a line)
// or $$ and $$ (on lines of their own), laid out and drawn without a web
// engine. The common part of LaTeX's math: fractions, roots, sub- and
// superscripts, Greek letters, operators and relations, sums, integrals
// and limits, functions (\sin, \lim), accents, \left( \right), \text,
// \mathbb and the like, and matrices, cases and aligned lines.
// What it doesn't know shows as written, in the error colour.
namespace MathRender {

struct Style {
    QFont font;          // its family and pixel size are the formula's
    QColor color;
    QColor errorColor;   // for what isn't understood
};

struct Box;

class Formula
{
public:
    // display: as a block of its own ($$), with larger operators and
    // limits above and below
    Formula(const QString &tex, const Style &style, bool display);

    // Its size, and where its baseline lies from the top
    QSizeF size() const;
    double ascent() const;
    double descent() const;
    // Whether all of it was understood
    bool ok() const { return m_error.isEmpty(); }
    QString error() const { return m_error; }

    // Draws it with its top left corner at (x, y)
    void paint(QPainter *painter, double x, double y) const;

private:
    std::shared_ptr<Box> m_box;
    QString m_error;
};

} // namespace MathRender
