#include "mathrender.h"

#include <QFontMetricsF>
#include <QHash>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <functional>

namespace MathRender {

// What a piece of a formula is, for the space around it (TeX's classes)
enum class Cls { Ord, Op, Bin, Rel, Open, Close, Punct, None };

struct Box {
    double w = 0;
    double asc = 0;  // above the baseline
    double desc = 0; // below it
    // Draws it with its baseline's left end at (x, y)
    std::function<void(QPainter &, double x, double y)> paint;
};
using BoxPtr = std::shared_ptr<Box>;

namespace {

// --- What the TeX says ------------------------------------------------------

enum class Font { Italic, Upright, Bold, BoldItalic, Blackboard, Script, Fraktur };

struct Node {
    enum Kind { Glyph, Text, Space, Group, Frac, Sqrt, Scripts, Accent, Fenced, Matrix, BigOp, Func, Under, Error };
    Kind kind = Group;
    Cls cls = Cls::Ord;
    QString text;   // Glyph, Text, BigOp, Func, Accent (which), Fenced (left), Error
    QString text2;  // Fenced (right), Matrix (environment)
    Font font = Font::Italic;
    double amount = 0;   // Space: in em; Glyph: a \big's scale
    bool limits = false; // BigOp, Func: limits above and below when shown large
    bool bar = true;     // Frac: \binom has none
    int fracStyle = 0;   // 1 \dfrac, 2 \tfrac
    bool hasSub = false;
    bool hasSup = false;
    QList<Node> kids;    // Group: items; Frac: num, den; Sqrt: body (, index);
                         // Scripts: base, sub, sup; Accent, Fenced: body;
                         // Under (\overset): body, over, under
    QList<QList<Node>> rows; // Matrix: rows of cells (each a Group)
};

struct Sym {
    QString glyph;
    Cls cls;
};

const QHash<QString, Sym> &symbols()
{
    static const QHash<QString, Sym> table = [] {
        QHash<QString, Sym> t;
        const auto ord = [&](const char *name, const char16_t *g) { t.insert(QLatin1String(name), {QString::fromUtf16(g), Cls::Ord}); };
        const auto bin = [&](const char *name, const char16_t *g) { t.insert(QLatin1String(name), {QString::fromUtf16(g), Cls::Bin}); };
        const auto rel = [&](const char *name, const char16_t *g) { t.insert(QLatin1String(name), {QString::fromUtf16(g), Cls::Rel}); };
        const auto open = [&](const char *name, const char16_t *g) { t.insert(QLatin1String(name), {QString::fromUtf16(g), Cls::Open}); };
        const auto close = [&](const char *name, const char16_t *g) { t.insert(QLatin1String(name), {QString::fromUtf16(g), Cls::Close}); };
        // Greek
        ord("alpha", u"α"); ord("beta", u"β"); ord("gamma", u"γ"); ord("delta", u"δ"); ord("epsilon", u"ϵ");
        ord("varepsilon", u"ε"); ord("zeta", u"ζ"); ord("eta", u"η"); ord("theta", u"θ"); ord("vartheta", u"ϑ");
        ord("iota", u"ι"); ord("kappa", u"κ"); ord("lambda", u"λ"); ord("mu", u"μ"); ord("nu", u"ν");
        ord("xi", u"ξ"); ord("omicron", u"ο"); ord("pi", u"π"); ord("varpi", u"ϖ"); ord("rho", u"ρ");
        ord("varrho", u"ϱ"); ord("sigma", u"σ"); ord("varsigma", u"ς"); ord("tau", u"τ"); ord("upsilon", u"υ");
        ord("phi", u"ϕ"); ord("varphi", u"φ"); ord("chi", u"χ"); ord("psi", u"ψ"); ord("omega", u"ω");
        ord("Gamma", u"Γ"); ord("Delta", u"Δ"); ord("Theta", u"Θ"); ord("Lambda", u"Λ"); ord("Xi", u"Ξ");
        ord("Pi", u"Π"); ord("Sigma", u"Σ"); ord("Upsilon", u"Υ"); ord("Phi", u"Φ"); ord("Psi", u"Ψ");
        ord("Omega", u"Ω");
        // Other letters and signs
        ord("infty", u"∞"); ord("partial", u"∂"); ord("nabla", u"∇"); ord("hbar", u"ℏ"); ord("ell", u"ℓ");
        ord("Re", u"ℜ"); ord("Im", u"ℑ"); ord("aleph", u"ℵ"); ord("emptyset", u"∅"); ord("varnothing", u"∅");
        ord("forall", u"∀"); ord("exists", u"∃"); ord("nexists", u"∄"); ord("neg", u"¬"); ord("lnot", u"¬");
        ord("angle", u"∠"); ord("triangle", u"△"); ord("prime", u"′"); ord("degree", u"°"); ord("top", u"⊤");
        ord("bot", u"⊥"); ord("ldots", u"…"); ord("dots", u"…"); ord("cdots", u"⋯"); ord("vdots", u"⋮");
        ord("ddots", u"⋱"); ord("checkmark", u"✓"); ord("square", u"□"); ord("Box", u"□");
        ord("%", u"%"); ord("$", u"$"); ord("#", u"#"); ord("&", u"&"); ord("_", u"_");
        ord("|", u"‖"); ord("Vert", u"‖"); ord("vert", u"|"); ord("backslash", u"\\");
        // Binary operators
        bin("pm", u"±"); bin("mp", u"∓"); bin("times", u"×"); bin("div", u"÷"); bin("cdot", u"·");
        bin("ast", u"∗"); bin("star", u"⋆"); bin("circ", u"∘"); bin("bullet", u"∙"); bin("oplus", u"⊕");
        bin("ominus", u"⊖"); bin("otimes", u"⊗"); bin("odot", u"⊙"); bin("cup", u"∪"); bin("cap", u"∩");
        bin("setminus", u"∖"); bin("wedge", u"∧"); bin("land", u"∧"); bin("vee", u"∨"); bin("lor", u"∨");
        bin("dagger", u"†"); bin("amalg", u"⨿");
        // Relations and arrows
        rel("leq", u"≤"); rel("le", u"≤"); rel("geq", u"≥"); rel("ge", u"≥"); rel("neq", u"≠"); rel("ne", u"≠");
        rel("ll", u"≪"); rel("gg", u"≫"); rel("approx", u"≈"); rel("equiv", u"≡"); rel("sim", u"∼");
        rel("simeq", u"≃"); rel("cong", u"≅"); rel("propto", u"∝"); rel("in", u"∈"); rel("notin", u"∉");
        rel("ni", u"∋"); rel("subset", u"⊂"); rel("subseteq", u"⊆"); rel("supset", u"⊃"); rel("supseteq", u"⊇");
        rel("perp", u"⊥"); rel("parallel", u"∥"); rel("mid", u"∣"); rel("to", u"→"); rel("rightarrow", u"→");
        rel("leftarrow", u"←"); rel("gets", u"←"); rel("leftrightarrow", u"↔"); rel("Rightarrow", u"⇒");
        rel("Leftarrow", u"⇐"); rel("Leftrightarrow", u"⇔"); rel("implies", u"⟹"); rel("impliedby", u"⟸");
        rel("iff", u"⟺"); rel("mapsto", u"↦"); rel("longrightarrow", u"⟶"); rel("longleftarrow", u"⟵");
        rel("uparrow", u"↑"); rel("downarrow", u"↓"); rel("vdash", u"⊢"); rel("models", u"⊨");
        rel("prec", u"≺"); rel("succ", u"≻"); rel("preceq", u"⪯"); rel("succeq", u"⪰"); rel("doteq", u"≐");
        rel("coloneqq", u"≔"); rel("triangleq", u"≜"); rel("asymp", u"≍"); rel("nsim", u"≁");
        // Delimiters
        open("{", u"{"); close("}", u"}"); open("lbrace", u"{"); close("rbrace", u"}");
        open("langle", u"⟨"); close("rangle", u"⟩"); open("lfloor", u"⌊"); close("rfloor", u"⌋");
        open("lceil", u"⌈"); close("rceil", u"⌉"); open("lvert", u"|"); close("rvert", u"|");
        open("lVert", u"‖"); close("rVert", u"‖");
        return t;
    }();
    return table;
}

// Large operators: the glyph, and whether limits go above and below
const QHash<QString, QPair<QString, bool>> &bigOperators()
{
    static const QHash<QString, QPair<QString, bool>> table{
        {QStringLiteral("sum"), {QStringLiteral("∑"), true}},
        {QStringLiteral("prod"), {QStringLiteral("∏"), true}},
        {QStringLiteral("coprod"), {QStringLiteral("∐"), true}},
        {QStringLiteral("bigcup"), {QStringLiteral("⋃"), true}},
        {QStringLiteral("bigcap"), {QStringLiteral("⋂"), true}},
        {QStringLiteral("bigoplus"), {QStringLiteral("⨁"), true}},
        {QStringLiteral("bigotimes"), {QStringLiteral("⨂"), true}},
        {QStringLiteral("bigvee"), {QStringLiteral("⋁"), true}},
        {QStringLiteral("bigwedge"), {QStringLiteral("⋀"), true}},
        {QStringLiteral("int"), {QStringLiteral("∫"), false}},
        {QStringLiteral("iint"), {QStringLiteral("∬"), false}},
        {QStringLiteral("iiint"), {QStringLiteral("∭"), false}},
        {QStringLiteral("oint"), {QStringLiteral("∮"), false}},
    };
    return table;
}

// Functions written upright; those with limits under them when large
const QHash<QString, bool> &functions()
{
    static const QHash<QString, bool> table = [] {
        QHash<QString, bool> t;
        for (const char *name : {"sin", "cos", "tan", "cot", "sec", "csc", "arcsin", "arccos", "arctan", "sinh",
                                 "cosh", "tanh", "coth", "log", "ln", "lg", "exp", "arg", "deg", "dim", "ker", "hom",
                                 "gcd", "lcm", "det", "Pr", "mod", "sgn", "tr", "rank"})
            t.insert(QLatin1String(name), false);
        for (const char *name : {"lim", "liminf", "limsup", "max", "min", "sup", "inf", "argmax", "argmin"})
            t.insert(QLatin1String(name), true);
        return t;
    }();
    return table;
}

Cls classOf(QChar c)
{
    static const QString bins = QStringLiteral("+−×÷±∓·∗∘∙∪∩∧∨⊕⊗");
    static const QString rels = QStringLiteral("=<>≤≥≠≈≡∼≃≅∝∈∉∋⊂⊆⊃⊇→←↔⇒⇐⇔↦:");
    if (bins.contains(c))
        return Cls::Bin;
    if (rels.contains(c))
        return Cls::Rel;
    if (c == QLatin1Char(',') || c == QLatin1Char(';'))
        return Cls::Punct;
    if (c == QLatin1Char('(') || c == QLatin1Char('[') || c == QChar(0x27E8))
        return Cls::Open;
    if (c == QLatin1Char(')') || c == QLatin1Char(']') || c == QChar(0x27E9) || c == QLatin1Char('!')
        || c == QLatin1Char('?'))
        return Cls::Close;
    return Cls::Ord;
}

// Letters in \mathbb, \mathcal and \mathfrak: Unicode's mathematical
// alphanumerics, with the older letterlike forms where those are the ones
QString styled(const QString &text, Font font)
{
    if (font != Font::Blackboard && font != Font::Script && font != Font::Fraktur)
        return text;
    static const QHash<QChar, QString> bbSpecial{{u'C', QStringLiteral("ℂ")}, {u'H', QStringLiteral("ℍ")},
                                                 {u'N', QStringLiteral("ℕ")}, {u'P', QStringLiteral("ℙ")},
                                                 {u'Q', QStringLiteral("ℚ")}, {u'R', QStringLiteral("ℝ")},
                                                 {u'Z', QStringLiteral("ℤ")}};
    static const QHash<QChar, QString> scriptSpecial{
        {u'B', QStringLiteral("ℬ")}, {u'E', QStringLiteral("ℰ")}, {u'F', QStringLiteral("ℱ")},
        {u'H', QStringLiteral("ℋ")}, {u'I', QStringLiteral("ℐ")}, {u'L', QStringLiteral("ℒ")},
        {u'M', QStringLiteral("ℳ")}, {u'R', QStringLiteral("ℛ")}, {u'e', QStringLiteral("ℯ")},
        {u'g', QStringLiteral("ℊ")}, {u'o', QStringLiteral("ℴ")}};
    static const QHash<QChar, QString> frakSpecial{{u'C', QStringLiteral("ℭ")}, {u'H', QStringLiteral("ℌ")},
                                                   {u'I', QStringLiteral("ℑ")}, {u'R', QStringLiteral("ℜ")},
                                                   {u'Z', QStringLiteral("ℨ")}};
    const auto &special = font == Font::Blackboard ? bbSpecial : font == Font::Script ? scriptSpecial : frakSpecial;
    const char32_t upper = font == Font::Blackboard ? 0x1D538 : font == Font::Script ? 0x1D49C : 0x1D504;
    const char32_t lower = font == Font::Blackboard ? 0x1D552 : font == Font::Script ? 0x1D4B6 : 0x1D51E;
    QString out;
    for (const QChar c : text) {
        if (special.contains(c)) {
            out += special.value(c);
        } else if (c >= QLatin1Char('A') && c <= QLatin1Char('Z')) {
            const char32_t code = upper + (c.unicode() - u'A');
            out += QString::fromUcs4(&code, 1);
        } else if (c >= QLatin1Char('a') && c <= QLatin1Char('z')) {
            const char32_t code = lower + (c.unicode() - u'a');
            out += QString::fromUcs4(&code, 1);
        } else if (font == Font::Blackboard && c >= QLatin1Char('0') && c <= QLatin1Char('9')) {
            const char32_t code = 0x1D7D8 + (c.unicode() - u'0');
            out += QString::fromUcs4(&code, 1);
        } else {
            out += c;
        }
    }
    return out;
}

class Parser
{
public:
    explicit Parser(const QString &source) : m_src(source) {}

    Node parse()
    {
        // Lines (\\) or & at the outermost level: aligned lines
        if (topLevelBreaks()) {
            Node m = matrix(QStringLiteral("aligned"));
            return m;
        }
        return list(Stop::End);
    }
    QString error;

private:
    enum class Stop { End, Brace, Right, Cell };

    QString m_src;
    int m_pos = 0;

    bool atEnd() const { return m_pos >= m_src.size(); }
    QChar peek(int ahead = 0) const
    {
        return m_pos + ahead < m_src.size() ? m_src.at(m_pos + ahead) : QChar();
    }
    void skipSpace()
    {
        while (!atEnd() && m_src.at(m_pos).isSpace())
            ++m_pos;
    }
    bool topLevelBreaks() const
    {
        int depth = 0;
        int env = 0;
        for (int i = 0; i < m_src.size(); ++i) {
            const QChar c = m_src.at(i);
            if (c == QLatin1Char('\\') && i + 1 < m_src.size()) {
                if (m_src.mid(i, 6) == QLatin1String("\\begin"))
                    ++env;
                else if (m_src.mid(i, 4) == QLatin1String("\\end"))
                    --env;
                else if (m_src.at(i + 1) == QLatin1Char('\\') && depth == 0 && env == 0)
                    return true;
                ++i;
                continue;
            }
            if (c == QLatin1Char('{'))
                ++depth;
            else if (c == QLatin1Char('}'))
                --depth;
            else if (c == QLatin1Char('&') && depth == 0 && env == 0)
                return true;
        }
        return false;
    }
    // \name: the name; for \{ and the like, the one character
    QString command()
    {
        ++m_pos; // the backslash
        if (atEnd())
            return QStringLiteral("\\");
        if (!m_src.at(m_pos).isLetter())
            return QString(m_src.at(m_pos++));
        const int start = m_pos;
        while (!atEnd() && m_src.at(m_pos).isLetter() && m_src.at(m_pos).unicode() < 128)
            ++m_pos;
        return m_src.mid(start, m_pos - start);
    }
    QString peekCommand() const
    {
        if (peek() != QLatin1Char('\\'))
            return {};
        int p = m_pos + 1;
        if (p >= m_src.size())
            return {};
        if (!m_src.at(p).isLetter())
            return QString(m_src.at(p));
        const int start = p;
        while (p < m_src.size() && m_src.at(p).isLetter() && m_src.at(p).unicode() < 128)
            ++p;
        return m_src.mid(start, p - start);
    }
    // {what is between}, as written
    QString rawGroup()
    {
        skipSpace();
        if (peek() != QLatin1Char('{')) {
            if (atEnd())
                return {};
            return QString(m_src.at(m_pos++));
        }
        ++m_pos;
        int depth = 1;
        const int start = m_pos;
        while (!atEnd()) {
            const QChar c = m_src.at(m_pos);
            if (c == QLatin1Char('\\')) {
                m_pos += 2;
                continue;
            }
            if (c == QLatin1Char('{'))
                ++depth;
            else if (c == QLatin1Char('}') && --depth == 0)
                break;
            ++m_pos;
        }
        const QString inside = m_src.mid(start, std::min<int>(m_pos, m_src.size()) - start);
        if (!atEnd())
            ++m_pos;
        return inside;
    }
    // [what is between], if there is one
    QString optional()
    {
        skipSpace();
        if (peek() != QLatin1Char('['))
            return {};
        ++m_pos;
        int depth = 0;
        const int start = m_pos;
        while (!atEnd() && !(m_src.at(m_pos) == QLatin1Char(']') && depth == 0)) {
            if (m_src.at(m_pos) == QLatin1Char('{'))
                ++depth;
            else if (m_src.at(m_pos) == QLatin1Char('}'))
                --depth;
            ++m_pos;
        }
        const QString inside = m_src.mid(start, m_pos - start);
        if (!atEnd())
            ++m_pos;
        return inside;
    }

    // A list of atoms, up to what ends it
    Node list(Stop stop)
    {
        Node group;
        group.kind = Node::Group;
        while (true) {
            skipSpace();
            if (atEnd())
                break;
            const QChar c = peek();
            if (c == QLatin1Char('}')) {
                ++m_pos;
                if (stop == Stop::Brace)
                    break;
                continue; // one too many
            }
            if (stop == Stop::Cell && (c == QLatin1Char('&') || (c == QLatin1Char('\\') && peek(1) == QLatin1Char('\\'))))
                break;
            const QString cmd = peekCommand();
            if (cmd == QLatin1String("right") && stop == Stop::Right)
                break;
            if (cmd == QLatin1String("end") && stop == Stop::Cell)
                break;
            if (c == QLatin1Char('&') || (c == QLatin1Char('\\') && peek(1) == QLatin1Char('\\'))) {
                m_pos += c == QLatin1Char('&') ? 1 : 2;
                continue;
            }
            if (c == QLatin1Char('^') || c == QLatin1Char('_')) {
                ++m_pos;
                attachScript(group, c == QLatin1Char('^'), argument());
                continue;
            }
            if (c == QLatin1Char('\'')) {
                ++m_pos;
                Node prime;
                prime.kind = Node::Glyph;
                prime.text = QStringLiteral("′");
                prime.font = Font::Upright;
                attachScript(group, true, prime);
                continue;
            }
            if (cmd == QLatin1String("limits") || cmd == QLatin1String("nolimits")) {
                command();
                if (!group.kids.isEmpty()) {
                    Node &last = group.kids.last();
                    Node &base = last.kind == Node::Scripts ? last.kids[0] : last;
                    base.limits = cmd == QLatin1String("limits");
                }
                continue;
            }
            Node a = atom();
            if (a.kind == Node::Group && a.kids.isEmpty() && a.text.isEmpty() && a.cls == Cls::None)
                continue; // \displaystyle and the like
            group.kids.append(a);
        }
        return group;
    }

    void attachScript(Node &group, bool sup, const Node &script)
    {
        if (group.kids.isEmpty() || (group.kids.last().kind == Node::Scripts
                                     && (sup ? group.kids.last().hasSup : group.kids.last().hasSub)
                                     && !(sup && script.text == QStringLiteral("′")))) {
            Node empty;
            empty.kind = Node::Glyph;
            group.kids.append(empty);
        }
        Node &last = group.kids.last();
        if (last.kind != Node::Scripts) {
            Node s;
            s.kind = Node::Scripts;
            s.cls = last.cls == Cls::Op ? Cls::Op : last.cls;
            Node emptySub, emptySup;
            s.kids = {last, emptySub, emptySup};
            last = s;
        }
        Node &target = last.kids[sup ? 2 : 1];
        if (sup ? last.hasSup : last.hasSub) { // a second prime: next to the first
            if (target.kind != Node::Group) {
                Node g;
                g.kids = {target};
                target = g;
            }
            target.kids.append(script);
        } else {
            target = script;
        }
        (sup ? last.hasSup : last.hasSub) = true;
    }

    // What ^, _ or a command takes: {a group} or one atom
    Node argument()
    {
        skipSpace();
        if (peek() == QLatin1Char('{')) {
            ++m_pos;
            return list(Stop::Brace);
        }
        if (atEnd())
            return {};
        if (peek() == QLatin1Char('\\'))
            return atom();
        Node g;
        g.kind = Node::Glyph;
        const QChar c = m_src.at(m_pos++);
        g.text = c;
        g.font = c.isLetter() ? Font::Italic : Font::Upright;
        g.cls = classOf(c);
        return g;
    }

    // A delimiter after \left, \right or \big
    QString delimiter()
    {
        skipSpace();
        if (atEnd())
            return {};
        if (peek() == QLatin1Char('\\')) {
            const QString name = command();
            if (name == QLatin1String("{") || name == QLatin1String("lbrace"))
                return QStringLiteral("{");
            if (name == QLatin1String("}") || name == QLatin1String("rbrace"))
                return QStringLiteral("}");
            if (name == QLatin1String("|") || name == QLatin1String("Vert") || name == QLatin1String("lVert")
                || name == QLatin1String("rVert"))
                return QStringLiteral("‖");
            if (name == QLatin1String("vert") || name == QLatin1String("lvert") || name == QLatin1String("rvert")
                || name == QLatin1String("mid"))
                return QStringLiteral("|");
            const auto sym = symbols().constFind(name);
            if (sym != symbols().cend())
                return sym->glyph;
            return {};
        }
        const QChar c = m_src.at(m_pos++);
        if (c == QLatin1Char('.'))
            return {};
        if (c == QLatin1Char('<'))
            return QStringLiteral("⟨");
        if (c == QLatin1Char('>'))
            return QStringLiteral("⟩");
        return QString(c);
    }

    void applyFont(Node &n, Font font)
    {
        if (n.kind == Node::Glyph && n.text.size() > 0 && (n.text.at(0).isLetterOrNumber()))
            n.font = font;
        for (Node &k : n.kids)
            applyFont(k, font);
        for (QList<Node> &row : n.rows)
            for (Node &cell : row)
                applyFont(cell, font);
    }

    Node matrix(const QString &env)
    {
        Node m;
        m.kind = Node::Matrix;
        m.text2 = env;
        QList<Node> row;
        while (true) {
            Node cell = list(Stop::Cell);
            row.append(cell);
            skipSpace();
            if (atEnd())
                break;
            if (peek() == QLatin1Char('&')) {
                ++m_pos;
                continue;
            }
            if (peek() == QLatin1Char('\\') && peek(1) == QLatin1Char('\\')) {
                m_pos += 2;
                optional(); // \\[2pt]
                m.rows.append(row);
                row.clear();
                continue;
            }
            if (peekCommand() == QLatin1String("end")) {
                command();
                rawGroup();
                break;
            }
        }
        // A last \\ leaves an empty row
        if (!(row.size() == 1 && row.first().kids.isEmpty()) || m.rows.isEmpty())
            m.rows.append(row);
        return m;
    }

    Node atom()
    {
        Node n;
        const QChar c = peek();
        if (c == QLatin1Char('{')) {
            ++m_pos;
            return list(Stop::Brace);
        }
        if (c != QLatin1Char('\\')) {
            ++m_pos;
            n.kind = Node::Glyph;
            if (c.isDigit() || c == QLatin1Char('.')) {
                // A number as one piece
                QString number(c);
                while (!atEnd() && (peek().isDigit() || (peek() == QLatin1Char('.') && peek(1).isDigit())))
                    number += m_src.at(m_pos++);
                n.text = number;
                n.font = Font::Upright;
                return n;
            }
            if (c.isLetter()) {
                n.text = c;
                n.font = Font::Italic;
                return n;
            }
            if (c.isHighSurrogate() && !atEnd()) {
                n.text = QString(c) + m_src.at(m_pos++);
                n.font = Font::Upright;
                return n;
            }
            n.font = Font::Upright;
            n.text = c == QLatin1Char('-') ? QStringLiteral("−") : c == QLatin1Char('*') ? QStringLiteral("∗") : QString(c);
            if (c == QLatin1Char('~')) {
                n.kind = Node::Space;
                n.amount = 0.33;
                n.text.clear();
                return n;
            }
            n.cls = classOf(n.text.at(0));
            return n;
        }

        const QString name = command();
        // Spaces
        static const QHash<QString, double> spaces{
            {QStringLiteral(","), 3.0 / 18}, {QStringLiteral(":"), 4.0 / 18}, {QStringLiteral(">"), 4.0 / 18},
            {QStringLiteral(";"), 5.0 / 18}, {QStringLiteral("!"), -3.0 / 18}, {QStringLiteral(" "), 0.33},
            {QStringLiteral("quad"), 1.0}, {QStringLiteral("qquad"), 2.0}, {QStringLiteral("thinspace"), 3.0 / 18},
            {QStringLiteral("enspace"), 0.5}};
        if (spaces.contains(name)) {
            n.kind = Node::Space;
            n.amount = spaces.value(name);
            n.cls = Cls::None;
            return n;
        }
        const auto sym = symbols().constFind(name);
        if (sym != symbols().cend()) {
            n.kind = Node::Glyph;
            n.text = sym->glyph;
            n.cls = sym->cls;
            // Lower-case Greek is italic, as TeX has it; the rest upright
            n.font = sym->glyph.size() == 1 && sym->glyph.at(0).unicode() >= 0x3B1 && sym->glyph.at(0).unicode() <= 0x3F5
                         ? Font::Italic : Font::Upright;
            return n;
        }
        const auto op = bigOperators().constFind(name);
        if (op != bigOperators().cend()) {
            n.kind = Node::BigOp;
            n.text = op->first;
            n.limits = op->second;
            n.cls = Cls::Op;
            return n;
        }
        const auto fn = functions().constFind(name);
        if (fn != functions().cend()) {
            n.kind = Node::Func;
            n.text = name == QLatin1String("argmax")   ? QStringLiteral("arg max")
                     : name == QLatin1String("argmin") ? QStringLiteral("arg min")
                     : name == QLatin1String("liminf") ? QStringLiteral("lim inf")
                     : name == QLatin1String("limsup") ? QStringLiteral("lim sup")
                                                       : name;
            n.limits = *fn;
            n.cls = Cls::Op;
            return n;
        }
        if (name == QLatin1String("frac") || name == QLatin1String("dfrac") || name == QLatin1String("tfrac")
            || name == QLatin1String("cfrac")) {
            n.kind = Node::Frac;
            n.fracStyle = name == QLatin1String("dfrac") || name == QLatin1String("cfrac") ? 1
                          : name == QLatin1String("tfrac")                                 ? 2 : 0;
            n.kids = {argument(), argument()};
            return n;
        }
        if (name == QLatin1String("binom") || name == QLatin1String("dbinom") || name == QLatin1String("tbinom")) {
            Node frac;
            frac.kind = Node::Frac;
            frac.bar = false;
            frac.fracStyle = name == QLatin1String("dbinom") ? 1 : name == QLatin1String("tbinom") ? 2 : 0;
            frac.kids = {argument(), argument()};
            n.kind = Node::Fenced;
            n.text = QStringLiteral("(");
            n.text2 = QStringLiteral(")");
            n.kids = {frac};
            return n;
        }
        if (name == QLatin1String("sqrt")) {
            n.kind = Node::Sqrt;
            const QString index = optional();
            n.kids = {argument()};
            if (!index.isEmpty())
                n.kids.append(Parser(index).parse());
            return n;
        }
        if (name == QLatin1String("left")) {
            n.kind = Node::Fenced;
            n.text = delimiter();
            n.kids = {list(Stop::Right)};
            if (peekCommand() == QLatin1String("right")) {
                command();
                n.text2 = delimiter();
            }
            n.cls = Cls::Ord;
            return n;
        }
        if (name == QLatin1String("right")) {
            delimiter();
            return emptyNode();
        }
        if (name == QLatin1String("middle")) {
            n.kind = Node::Glyph;
            n.text = delimiter();
            n.font = Font::Upright;
            n.cls = Cls::Rel;
            return n;
        }
        static const QHash<QString, double> bigs{
            {QStringLiteral("big"), 1.2}, {QStringLiteral("Big"), 1.6}, {QStringLiteral("bigg"), 2.0},
            {QStringLiteral("Bigg"), 2.5}};
        QString bigName = name;
        Cls bigCls = Cls::Ord;
        if (bigName.endsWith(QLatin1Char('l')) && bigs.contains(bigName.chopped(1))) {
            bigName.chop(1);
            bigCls = Cls::Open;
        } else if (bigName.endsWith(QLatin1Char('r')) && bigs.contains(bigName.chopped(1))) {
            bigName.chop(1);
            bigCls = Cls::Close;
        } else if (bigName.endsWith(QLatin1Char('m')) && bigs.contains(bigName.chopped(1))) {
            bigName.chop(1);
            bigCls = Cls::Rel;
        }
        if (bigs.contains(bigName)) {
            n.kind = Node::Fenced;
            n.text = delimiter();
            n.amount = bigs.value(bigName);
            n.cls = bigCls;
            n.kids = {Node()};
            return n;
        }
        if (name == QLatin1String("text") || name == QLatin1String("textrm") || name == QLatin1String("mbox")
            || name == QLatin1String("textnormal") || name == QLatin1String("textup") || name == QLatin1String("textsf")
            || name == QLatin1String("texttt")) {
            n.kind = Node::Text;
            n.text = rawGroup();
            n.font = Font::Upright;
            return n;
        }
        if (name == QLatin1String("textbf") || name == QLatin1String("textit")) {
            n.kind = Node::Text;
            n.text = rawGroup();
            n.font = name == QLatin1String("textbf") ? Font::Bold : Font::Italic;
            return n;
        }
        if (name == QLatin1String("operatorname")) {
            n.kind = Node::Func;
            n.limits = false;
            if (peek() == QLatin1Char('*')) {
                ++m_pos;
                n.limits = true;
            }
            n.text = rawGroup();
            n.cls = Cls::Op;
            return n;
        }
        static const QHash<QString, Font> fonts{
            {QStringLiteral("mathrm"), Font::Upright}, {QStringLiteral("mathup"), Font::Upright},
            {QStringLiteral("mathsf"), Font::Upright}, {QStringLiteral("mathtt"), Font::Upright},
            {QStringLiteral("mathbf"), Font::Bold}, {QStringLiteral("boldsymbol"), Font::BoldItalic},
            {QStringLiteral("bm"), Font::BoldItalic}, {QStringLiteral("mathit"), Font::Italic},
            {QStringLiteral("mathbb"), Font::Blackboard}, {QStringLiteral("mathcal"), Font::Script},
            {QStringLiteral("mathscr"), Font::Script}, {QStringLiteral("mathfrak"), Font::Fraktur}};
        if (fonts.contains(name)) {
            Node body = argument();
            applyFont(body, fonts.value(name));
            return body;
        }
        static const QHash<QString, QString> accents{
            {QStringLiteral("hat"), QStringLiteral("hat")}, {QStringLiteral("widehat"), QStringLiteral("hat")},
            {QStringLiteral("check"), QStringLiteral("check")}, {QStringLiteral("bar"), QStringLiteral("bar")},
            {QStringLiteral("overline"), QStringLiteral("bar")}, {QStringLiteral("vec"), QStringLiteral("vec")},
            {QStringLiteral("overrightarrow"), QStringLiteral("vec")},
            {QStringLiteral("overleftarrow"), QStringLiteral("lvec")}, {QStringLiteral("dot"), QStringLiteral("dot")},
            {QStringLiteral("ddot"), QStringLiteral("ddot")}, {QStringLiteral("tilde"), QStringLiteral("tilde")},
            {QStringLiteral("widetilde"), QStringLiteral("tilde")}, {QStringLiteral("underline"), QStringLiteral("under")},
            {QStringLiteral("overbrace"), QStringLiteral("brace")}, {QStringLiteral("underbrace"), QStringLiteral("ubrace")},
            {QStringLiteral("acute"), QStringLiteral("acute")}, {QStringLiteral("grave"), QStringLiteral("grave")},
            {QStringLiteral("breve"), QStringLiteral("breve")}};
        if (accents.contains(name)) {
            n.kind = Node::Accent;
            n.text = accents.value(name);
            n.kids = {argument()};
            return n;
        }
        if (name == QLatin1String("overset") || name == QLatin1String("stackrel")
            || name == QLatin1String("underset")) {
            const Node first = argument();
            const Node body = argument();
            n.kind = Node::Under;
            n.kids = {body, name == QLatin1String("underset") ? Node() : first,
                      name == QLatin1String("underset") ? first : Node()};
            n.cls = name == QLatin1String("stackrel") ? Cls::Rel : body.cls;
            if (body.kind == Node::Glyph)
                n.cls = body.cls;
            return n;
        }
        if (name == QLatin1String("not")) {
            Node next = atom();
            if (next.kind == Node::Glyph) {
                static const QHash<QString, QString> negated{
                    {QStringLiteral("="), QStringLiteral("≠")}, {QStringLiteral("∈"), QStringLiteral("∉")},
                    {QStringLiteral("⊂"), QStringLiteral("⊄")}, {QStringLiteral("⊆"), QStringLiteral("⊈")},
                    {QStringLiteral("≡"), QStringLiteral("≢")}, {QStringLiteral("∼"), QStringLiteral("≁")},
                    {QStringLiteral("<"), QStringLiteral("≮")}, {QStringLiteral(">"), QStringLiteral("≯")},
                    {QStringLiteral("≤"), QStringLiteral("≰")}, {QStringLiteral("≥"), QStringLiteral("≱")}};
                next.text = negated.value(next.text, next.text + QChar(0x0338));
            }
            return next;
        }
        if (name == QLatin1String("begin")) {
            QString env = rawGroup().trimmed();
            if (env.endsWith(QLatin1Char('*')))
                env.chop(1);
            if (env == QLatin1String("array"))
                rawGroup(); // the columns' alignment
            return matrix(env);
        }
        if (name == QLatin1String("end")) {
            rawGroup();
            return emptyNode();
        }
        if (name == QLatin1String("displaystyle") || name == QLatin1String("textstyle")
            || name == QLatin1String("scriptstyle") || name == QLatin1String("left.")
            || name == QLatin1String("nonumber") || name == QLatin1String("notag")) {
            return emptyNode();
        }
        if (name == QLatin1String("color")) {
            rawGroup();
            return emptyNode();
        }
        if (name == QLatin1String("textcolor") || name == QLatin1String("colorbox")) {
            rawGroup();
            return argument();
        }
        if (name == QLatin1String("label") || name == QLatin1String("tag")) {
            rawGroup();
            return emptyNode();
        }
        if (name == QLatin1String("\\")) {
            return emptyNode();
        }
        // Not known: as written
        n.kind = Node::Error;
        n.text = QLatin1Char('\\') + name;
        if (error.isEmpty())
            error = QStringLiteral("\\") + name;
        return n;
    }

    static Node emptyNode()
    {
        Node n;
        n.kind = Node::Group;
        n.cls = Cls::None;
        return n;
    }
};

// --- Laying it out ----------------------------------------------------------

// TeX's styles: display, text, script, scriptscript
struct Ctx {
    int level = 1;
    double em = 14; // the font's size here, in pixels
};

class Layout
{
public:
    Layout(const Style &style) : m_style(style)
    {
        m_base = style.font.pixelSize() > 0 ? style.font.pixelSize() : 14;
    }

    BoxPtr box(const Node &n, Ctx ctx)
    {
        switch (n.kind) {
        case Node::Glyph:
            return glyph(n.text, n.font, ctx, n.cls);
        case Node::Text:
            return text(n.text, n.font, ctx, m_style.color);
        case Node::Error:
            return text(n.text, Font::Upright, ctx, m_style.errorColor);
        case Node::Space: {
            auto b = std::make_shared<Box>();
            b->w = n.amount * ctx.em;
            return b;
        }
        case Node::Group:
            return group(n.kids, ctx);
        case Node::Frac:
            return frac(n, ctx);
        case Node::Sqrt:
            return sqrt(n, ctx);
        case Node::Scripts:
            return scripts(n, ctx);
        case Node::Accent:
            return accent(n, ctx);
        case Node::Fenced:
            return fenced(n, ctx);
        case Node::Matrix:
            return matrix(n, ctx);
        case Node::BigOp:
            return bigOp(n, ctx);
        case Node::Func:
            return text(n.text, Font::Upright, ctx, m_style.color);
        case Node::Under:
            return over(box(n.kids.at(0), ctx), n.kids.at(1), n.kids.at(2), ctx, false);
        }
        return std::make_shared<Box>();
    }

    static Ctx smaller(Ctx ctx, double base)
    {
        Ctx c = ctx;
        c.level = std::min(3, std::max(2, ctx.level + 1));
        c.em = base * (c.level == 2 ? 0.71 : 0.55);
        if (ctx.level >= 2)
            c.em = base * 0.55;
        return c;
    }
    // A fraction's parts: display -> text, text -> script, ...
    Ctx fracCtx(Ctx ctx, int fracStyle) const
    {
        Ctx c = ctx;
        if (fracStyle == 1) {
            c.level = 1;
            c.em = m_base;
        } else if (ctx.level == 0) {
            c.level = 1;
            c.em = m_base;
        } else if (ctx.level == 1 && fracStyle != 2) {
            c = smaller(ctx, m_base);
        } else if (ctx.level == 1) {
            c = smaller(ctx, m_base);
        } else {
            c.level = 3;
            c.em = m_base * 0.55;
        }
        return c;
    }

    double base() const { return m_base; }

private:
    Style m_style;
    double m_base = 14;

    QFont fontFor(Font font, double em) const
    {
        QFont f = m_style.font;
        f.setPixelSize(std::max(1, int(std::lround(em))));
        f.setHintingPreference(QFont::PreferNoHinting);
        f.setItalic(font == Font::Italic || font == Font::BoldItalic);
        f.setBold(font == Font::Bold || font == Font::BoldItalic);
        return f;
    }
    static double axis(double em) { return em * 0.27; }
    static double rule(double em) { return std::max(0.6, em * 0.055); }

    // Text drawn as outlines: sharp at any size, the same in a picture
    // and in SVG
    static void drawText(QPainter &p, const QFont &f, const QColor &color, double x, double y, const QString &s)
    {
        QPainterPath path;
        path.addText(x, y, f, s);
        p.fillPath(path, color);
    }

    BoxPtr glyph(const QString &s, Font font, Ctx ctx, Cls cls)
    {
        const QString shown = styled(s, font);
        const Font f = font == Font::Blackboard || font == Font::Script || font == Font::Fraktur ? Font::Upright : font;
        const QFont qf = fontFor(f, ctx.em);
        const QFontMetricsF fm(qf);
        auto b = std::make_shared<Box>();
        if (shown.isEmpty())
            return b;
        b->w = fm.horizontalAdvance(shown);
        const QRectF tight = fm.tightBoundingRect(shown);
        b->asc = std::max(-tight.top(), fm.xHeight() * 0.6);
        b->desc = std::max(tight.bottom(), 0.0);
        // Italic letters lean out to the right: a little room after them
        if (f == Font::Italic && shown.at(0).isLetter())
            b->w += ctx.em * 0.04;
        // Relations and operators sit on the axis whatever the font says
        if (cls == Cls::Rel || cls == Cls::Bin) {
            b->asc = std::max(b->asc, axis(ctx.em) + fm.xHeight() * 0.4);
            b->desc = std::max(b->desc, 0.0);
        }
        const QColor color = m_style.color;
        b->paint = [qf, color, shown](QPainter &p, double x, double y) { drawText(p, qf, color, x, y, shown); };
        return b;
    }

    BoxPtr text(const QString &s, Font font, Ctx ctx, const QColor &color)
    {
        const QFont qf = fontFor(font, ctx.em);
        const QFontMetricsF fm(qf);
        auto b = std::make_shared<Box>();
        b->w = fm.horizontalAdvance(s);
        const QRectF tight = fm.tightBoundingRect(s.isEmpty() ? QStringLiteral("x") : s);
        b->asc = std::max(-tight.top(), fm.xHeight());
        b->desc = std::max(tight.bottom(), 0.0);
        b->paint = [qf, color, s](QPainter &p, double x, double y) { drawText(p, qf, color, x, y, s); };
        return b;
    }

    static double spaceBetween(Cls left, Cls right, Ctx ctx)
    {
        if (ctx.level >= 2) // none in scripts, but around operators a little
            return (left == Cls::Op && right == Cls::Ord) || (left == Cls::Ord && right == Cls::Op) ? ctx.em * 3 / 18 : 0;
        const double thin = ctx.em * 3 / 18, med = ctx.em * 4 / 18, thick = ctx.em * 5 / 18;
        if (left == Cls::None || right == Cls::None)
            return 0;
        if (left == Cls::Bin || right == Cls::Bin)
            return med;
        if ((left == Cls::Rel && right != Cls::Rel && right != Cls::Punct)
            || (right == Cls::Rel && left != Cls::Rel && left != Cls::Open))
            return thick;
        if (left == Cls::Punct)
            return thin;
        if ((left == Cls::Op && (right == Cls::Ord || right == Cls::Op || right == Cls::Open))
            || (right == Cls::Op && (left == Cls::Ord || left == Cls::Close)))
            return thin;
        return 0;
    }

    static Cls classOfNode(const Node &n)
    {
        if (n.kind == Node::Space)
            return Cls::None;
        if (n.kind == Node::Scripts)
            return classOfNode(n.kids.at(0)) == Cls::Op ? Cls::Op : n.cls == Cls::None ? Cls::Ord : n.kids.at(0).cls;
        if (n.kind == Node::BigOp || n.kind == Node::Func)
            return Cls::Op;
        if (n.kind == Node::Group && n.cls == Cls::None)
            return Cls::None;
        return n.cls;
    }

    BoxPtr group(const QList<Node> &kids, Ctx ctx)
    {
        struct Placed {
            BoxPtr box;
            double x;
        };
        QList<Placed> placed;
        auto b = std::make_shared<Box>();
        Cls prev = Cls::None;
        double x = 0;
        for (int i = 0; i < kids.size(); ++i) {
            Cls cls = classOfNode(kids.at(i));
            // A binary operator with nothing to its left is a sign: -x
            if (cls == Cls::Bin && (prev == Cls::None || prev == Cls::Bin || prev == Cls::Op || prev == Cls::Rel
                                    || prev == Cls::Open || prev == Cls::Punct))
                cls = Cls::Ord;
            if (cls == Cls::Bin) {
                Cls next = Cls::None;
                for (int j = i + 1; j < kids.size() && next == Cls::None; ++j)
                    next = classOfNode(kids.at(j));
                if (next == Cls::Rel || next == Cls::Close || next == Cls::Punct || next == Cls::None)
                    cls = Cls::Ord;
            }
            const BoxPtr k = box(kids.at(i), ctx);
            if (cls != Cls::None) {
                x += spaceBetween(prev, cls, ctx);
                prev = cls;
            }
            placed.append({k, x});
            x += k->w;
            b->asc = std::max(b->asc, k->asc);
            b->desc = std::max(b->desc, k->desc);
        }
        b->w = x;
        b->paint = [placed](QPainter &p, double px, double py) {
            for (const Placed &pl : placed) {
                if (pl.box->paint)
                    pl.box->paint(p, px + pl.x, py);
            }
        };
        return b;
    }

    BoxPtr frac(const Node &n, Ctx ctx)
    {
        const Ctx inner = fracCtx(ctx, n.fracStyle);
        const BoxPtr num = box(n.kids.value(0), inner);
        const BoxPtr den = box(n.kids.value(1), inner);
        const double em = ctx.em;
        const double t = n.bar ? rule(em) : 0;
        const double a = axis(em);
        const double gap = (ctx.level == 0 || n.fracStyle == 1 ? 0.2 : 0.12) * em;
        const double pad = 0.12 * em;
        auto b = std::make_shared<Box>();
        b->w = std::max(num->w, den->w) + 2 * pad;
        const double numShift = a + t / 2 + gap + num->desc; // its baseline above ours
        const double denShift = -(a - t / 2 - gap - den->asc); // below
        b->asc = numShift + num->asc;
        b->desc = denShift + den->desc;
        const double w = b->w;
        const QColor color = m_style.color;
        const bool bar = n.bar;
        b->paint = [num, den, w, numShift, denShift, a, t, pad, color, bar](QPainter &p, double x, double y) {
            if (num->paint)
                num->paint(p, x + (w - num->w) / 2, y - numShift);
            if (den->paint)
                den->paint(p, x + (w - den->w) / 2, y + denShift);
            if (bar)
                p.fillRect(QRectF(x + pad * 0.4, y - a - t / 2, w - pad * 0.8, t), color);
        };
        return b;
    }

    BoxPtr sqrt(const Node &n, Ctx ctx)
    {
        const BoxPtr body = box(n.kids.value(0), ctx);
        const double em = ctx.em;
        const double t = rule(em);
        const double gap = 0.14 * em;
        const double hook = 0.6 * em; // the radical's width
        auto b = std::make_shared<Box>();
        b->asc = std::max(body->asc, em * 0.7) + gap + t;
        b->desc = std::max(body->desc, em * 0.15) + 0.05 * em;
        BoxPtr index;
        double indexW = 0;
        if (n.kids.size() > 1) {
            Ctx small = ctx;
            small.level = 3;
            small.em = m_base * 0.5;
            index = box(n.kids.at(1), small);
            indexW = std::max(0.0, index->w - hook * 0.45);
        }
        b->w = indexW + hook + body->w + 0.1 * em;
        const double asc = b->asc, desc = b->desc;
        const QColor color = m_style.color;
        b->paint = [body, index, indexW, hook, asc, desc, t, em, color](QPainter &p, double x, double y) {
            const double left = x + indexW;
            const double top = y - asc + t / 2;
            const double bottom = y + desc;
            QPainterPath path;
            path.moveTo(left, y - axis(em) * 0.9);
            path.lineTo(left + hook * 0.22, y - axis(em) * 1.25);
            path.lineTo(left + hook * 0.5, bottom);
            path.lineTo(left + hook * 0.95, top);
            path.lineTo(left + hook + body->w + 0.1 * em, top);
            QPen pen(color, t);
            pen.setJoinStyle(Qt::MiterJoin);
            pen.setCapStyle(Qt::FlatCap);
            p.save();
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
            p.restore();
            if (body->paint)
                body->paint(p, left + hook, y);
            if (index && index->paint)
                index->paint(p, x, y - axis(em) * 1.25 - index->desc - 0.08 * em);
        };
        return b;
    }

    // Something with things above and below it, centred
    BoxPtr over(const BoxPtr &base, const Node &above, const Node &below, Ctx ctx, bool op)
    {
        const Ctx small = smaller(ctx, m_base);
        const bool hasAbove = !(above.kind == Node::Group && above.kids.isEmpty());
        const bool hasBelow = !(below.kind == Node::Group && below.kids.isEmpty());
        const BoxPtr up = hasAbove ? box(above, small) : nullptr;
        const BoxPtr down = hasBelow ? box(below, small) : nullptr;
        const double gap = (op ? 0.12 : 0.06) * ctx.em;
        auto b = std::make_shared<Box>();
        b->w = std::max({base->w, up ? up->w : 0.0, down ? down->w : 0.0});
        const double upShift = up ? base->asc + gap + up->desc : 0;
        const double downShift = down ? base->desc + gap + down->asc : 0;
        b->asc = up ? upShift + up->asc : base->asc;
        b->desc = down ? downShift + down->desc : base->desc;
        const double w = b->w;
        b->paint = [base, up, down, w, upShift, downShift](QPainter &p, double x, double y) {
            if (base->paint)
                base->paint(p, x + (w - base->w) / 2, y);
            if (up && up->paint)
                up->paint(p, x + (w - up->w) / 2, y - upShift);
            if (down && down->paint)
                down->paint(p, x + (w - down->w) / 2, y + downShift);
        };
        return b;
    }

    BoxPtr scripts(const Node &n, Ctx ctx)
    {
        const Node &baseNode = n.kids.at(0);
        // Limits above and below: large operators shown large, \lim, \max
        const bool limits = (baseNode.kind == Node::BigOp || baseNode.kind == Node::Func) && baseNode.limits
                            && ctx.level == 0;
        const BoxPtr base = box(baseNode, ctx);
        if (limits)
            return over(base, n.hasSup ? n.kids.at(2) : Node(), n.hasSub ? n.kids.at(1) : Node(), ctx, true);

        const Ctx small = smaller(ctx, m_base);
        const BoxPtr sup = n.hasSup ? box(n.kids.at(2), small) : nullptr;
        const BoxPtr sub = n.hasSub ? box(n.kids.at(1), small) : nullptr;
        const double em = ctx.em;
        const bool single = baseNode.kind == Node::Glyph && baseNode.text.size() <= 2;
        double supShift = sup ? std::max(single ? em * 0.42 : base->asc - small.em * 0.38, em * 0.36) : 0;
        double subShift = sub ? std::max(single ? em * 0.18 : base->desc + small.em * 0.2, em * 0.16) : 0;
        if (sup && sub) {
            const double clearance = (supShift - sup->desc) - (sub->asc - subShift);
            if (clearance < em * 0.15)
                subShift += em * 0.15 - clearance;
        }
        // An integral's limits sit a little further in and out
        const double kern = baseNode.kind == Node::BigOp && !baseNode.limits ? -em * 0.12 : em * 0.02;
        auto b = std::make_shared<Box>();
        const double supX = base->w + (baseNode.kind == Node::BigOp ? em * 0.05 : em * 0.02);
        const double subX = base->w + kern;
        b->w = std::max(sup ? supX + sup->w : base->w, sub ? subX + sub->w : base->w) + em * 0.05;
        b->asc = std::max(base->asc, sup ? supShift + sup->asc : 0.0);
        b->desc = std::max(base->desc, sub ? subShift + sub->desc : 0.0);
        b->paint = [base, sup, sub, supShift, subShift, supX, subX](QPainter &p, double x, double y) {
            if (base->paint)
                base->paint(p, x, y);
            if (sup && sup->paint)
                sup->paint(p, x + supX, y - supShift);
            if (sub && sub->paint)
                sub->paint(p, x + subX, y + subShift);
        };
        return b;
    }

    BoxPtr bigOp(const Node &n, Ctx ctx)
    {
        const bool integral = !n.limits;
        const double scale = ctx.level == 0 ? (integral ? 2.0 : 1.55) : (integral ? 1.3 : 1.15);
        Ctx big = ctx;
        big.em = ctx.em * scale;
        const QFont qf = fontFor(Font::Upright, big.em);
        const QFontMetricsF fm(qf);
        const QRectF tight = fm.tightBoundingRect(n.text);
        // Centred on the axis
        const double a = axis(ctx.em);
        const double shift = a - (-tight.top() - tight.bottom()) / 2 + (tight.bottom() > 0 ? 0 : 0);
        auto b = std::make_shared<Box>();
        b->w = fm.horizontalAdvance(n.text) + (integral ? ctx.em * 0.1 : 0);
        b->asc = -tight.top() + shift;
        b->desc = std::max(0.0, tight.bottom() - shift);
        const QColor color = m_style.color;
        const QString s = n.text;
        // An integral leans: room for its upper limit
        const double lean = integral ? ctx.em * 0.08 : 0;
        b->paint = [qf, color, s, shift, lean](QPainter &p, double x, double y) {
            drawText(p, qf, color, x + lean, y - shift, s);
        };
        return b;
    }

    BoxPtr accent(const Node &n, Ctx ctx)
    {
        const BoxPtr body = box(n.kids.value(0), ctx);
        const double em = ctx.em;
        const QString which = n.text;
        const QColor color = m_style.color;
        const double t = rule(em);
        auto b = std::make_shared<Box>(*body);
        const double w = std::max(body->w, em * 0.4);
        b->w = std::max(body->w, w);
        double room = 0;
        if (which == QLatin1String("under")) {
            b->desc = body->desc + 0.15 * em + t;
        } else if (which == QLatin1String("ubrace")) {
            b->desc = body->desc + 0.45 * em;
        } else if (which == QLatin1String("brace")) {
            room = 0.45 * em;
        } else if (which == QLatin1String("bar") || which == QLatin1String("vec") || which == QLatin1String("lvec")) {
            room = 0.22 * em + t;
        } else {
            room = 0.3 * em;
        }
        const double top = std::max(body->asc, em * 0.5) + 0.08 * em; // where the accent starts, above the baseline
        b->asc = top + room;
        const double bodyAsc = body->asc;
        const double bodyDesc = body->desc;
        // A single italic letter: the accent a little to the right
        const double lean = n.kids.value(0).kind == Node::Glyph && n.kids.value(0).font == Font::Italic ? em * 0.08 : 0;
        b->paint = [body, which, color, t, em, w, top, room, bodyAsc, bodyDesc, lean](QPainter &p, double x, double y) {
            Q_UNUSED(bodyAsc)
            if (body->paint)
                body->paint(p, x + (w - body->w) / 2, y);
            p.save();
            QPen pen(color, t);
            pen.setCapStyle(Qt::RoundCap);
            pen.setJoinStyle(Qt::RoundJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            const double cx = x + w / 2 + lean;
            const double base = y - top; // the accent's lower edge
            if (which == QLatin1String("bar")) {
                p.drawLine(QPointF(x + em * 0.03, base - room / 2), QPointF(x + w - em * 0.03, base - room / 2));
            } else if (which == QLatin1String("under")) {
                const double ly = y + bodyDesc + 0.1 * em + t / 2;
                p.drawLine(QPointF(x, ly), QPointF(x + w, ly));
            } else if (which == QLatin1String("vec") || which == QLatin1String("lvec")) {
                const double ly = base - room / 2;
                const double head = em * 0.13;
                p.drawLine(QPointF(x + em * 0.03, ly), QPointF(x + w - em * 0.03, ly));
                const double tip = which == QLatin1String("vec") ? x + w - em * 0.03 : x + em * 0.03;
                const double dir = which == QLatin1String("vec") ? -1 : 1;
                p.drawLine(QPointF(tip, ly), QPointF(tip + dir * head, ly - head * 0.8));
                p.drawLine(QPointF(tip, ly), QPointF(tip + dir * head, ly + head * 0.8));
            } else if (which == QLatin1String("hat") || which == QLatin1String("check")) {
                const double hw = std::min(w / 2, em * 0.3) * (w > em ? 1.6 : 1);
                const double hy = which == QLatin1String("hat") ? base - room * 0.8 : base - room * 0.15;
                const double ly = which == QLatin1String("hat") ? base - room * 0.15 : base - room * 0.8;
                QPainterPath path;
                path.moveTo(cx - hw, ly);
                path.lineTo(cx, hy);
                path.lineTo(cx + hw, ly);
                p.drawPath(path);
            } else if (which == QLatin1String("tilde")) {
                const double hw = std::min(w / 2, em * 0.3) * (w > em ? 1.6 : 1);
                const double ty = base - room * 0.5;
                QPainterPath path;
                path.moveTo(cx - hw, ty + room * 0.15);
                path.cubicTo(cx - hw / 2, ty - room * 0.45, cx + hw / 2, ty + room * 0.45, cx + hw, ty - room * 0.15);
                p.drawPath(path);
            } else if (which == QLatin1String("dot") || which == QLatin1String("ddot")) {
                p.setPen(Qt::NoPen);
                p.setBrush(color);
                const double r = em * 0.06;
                const double dy = base - room * 0.45;
                if (which == QLatin1String("dot")) {
                    p.drawEllipse(QPointF(cx, dy), r, r);
                } else {
                    p.drawEllipse(QPointF(cx - em * 0.12, dy), r, r);
                    p.drawEllipse(QPointF(cx + em * 0.12, dy), r, r);
                }
            } else if (which == QLatin1String("acute") || which == QLatin1String("grave")) {
                const double d = which == QLatin1String("acute") ? 1 : -1;
                p.drawLine(QPointF(cx - d * em * 0.08, base - room * 0.15), QPointF(cx + d * em * 0.1, base - room * 0.8));
            } else if (which == QLatin1String("breve")) {
                QPainterPath path;
                const double hw = em * 0.18;
                path.moveTo(cx - hw, base - room * 0.8);
                path.quadTo(cx, base, cx + hw, base - room * 0.8);
                p.drawPath(path);
            } else if (which == QLatin1String("brace") || which == QLatin1String("ubrace")) {
                const bool up = which == QLatin1String("brace");
                const double by = up ? base - room * 0.15 : y + bodyDesc + 0.12 * em;
                const double h = (up ? -1 : 1) * room * 0.6;
                QPainterPath path;
                path.moveTo(x, by);
                path.quadTo(x, by + h / 2, x + w * 0.1, by + h / 2);
                path.lineTo(cx - w * 0.06, by + h / 2);
                path.quadTo(cx, by + h / 2, cx, by + h);
                path.quadTo(cx, by + h / 2, cx + w * 0.06, by + h / 2);
                path.lineTo(x + w * 0.9, by + h / 2);
                path.quadTo(x + w, by + h / 2, x + w, by);
                p.drawPath(path);
            }
            p.restore();
        };
        return b;
    }

    // A delimiter drawn to `height`, centred on the axis
    BoxPtr delimiterBox(const QString &d, double height, Ctx ctx)
    {
        auto b = std::make_shared<Box>();
        if (d.isEmpty()) {
            b->w = ctx.em * 0.12;
            return b;
        }
        const double em = ctx.em;
        const double a = axis(em);
        const double h = std::max(height, em * 1.1);
        b->asc = a + h / 2;
        b->desc = h / 2 - a;
        const bool wide = d == QLatin1String("{") || d == QLatin1String("}") || d == QLatin1String("⟨")
                          || d == QLatin1String("⟩");
        b->w = em * (wide ? 0.5 : d == QLatin1String("‖") ? 0.45 : 0.38) + std::min(h / em, 6.0) * em * 0.03;
        const double w = b->w;
        const QColor color = m_style.color;
        const double t = rule(em) * (1.2 + std::min(h / em, 4.0) * 0.12);
        b->paint = [d, w, h, a, t, color](QPainter &p, double x, double y) {
            const double top = y - a - h / 2 + t / 2;
            const double bottom = y - a + h / 2 - t / 2;
            const double mid = y - a;
            QPen pen(color, t);
            pen.setCapStyle(Qt::FlatCap);
            pen.setJoinStyle(Qt::MiterJoin);
            p.save();
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            QPainterPath path;
            const double l = x + w * 0.2, r = x + w * 0.8;
            if (d == QLatin1String("(")) {
                pen.setCapStyle(Qt::RoundCap);
                p.setPen(pen);
                path.moveTo(r, top);
                path.cubicTo(l - w * 0.1, top + (bottom - top) * 0.25, l - w * 0.1, bottom - (bottom - top) * 0.25, r, bottom);
            } else if (d == QLatin1String(")")) {
                pen.setCapStyle(Qt::RoundCap);
                p.setPen(pen);
                path.moveTo(l, top);
                path.cubicTo(r + w * 0.1, top + (bottom - top) * 0.25, r + w * 0.1, bottom - (bottom - top) * 0.25, l, bottom);
            } else if (d == QLatin1String("[") || d == QLatin1String("⌊") || d == QLatin1String("⌈")) {
                const bool upper = d != QLatin1String("⌊"), lower = d != QLatin1String("⌈");
                path.moveTo(upper ? r : l + w * 0.1, top);
                path.lineTo(l + w * 0.1, top);
                path.lineTo(l + w * 0.1, bottom);
                if (lower)
                    path.lineTo(r, bottom);
            } else if (d == QLatin1String("]") || d == QLatin1String("⌋") || d == QLatin1String("⌉")) {
                const bool upper = d != QLatin1String("⌋"), lower = d != QLatin1String("⌉");
                path.moveTo(upper ? l : r - w * 0.1, top);
                path.lineTo(r - w * 0.1, top);
                path.lineTo(r - w * 0.1, bottom);
                if (lower)
                    path.lineTo(l, bottom);
            } else if (d == QLatin1String("{") || d == QLatin1String("}")) {
                const double s = d == QLatin1String("{") ? 1 : -1;
                const double outer = d == QLatin1String("{") ? r : l;
                const double inner = x + w / 2;
                const double tip = d == QLatin1String("{") ? l - w * 0.1 : r + w * 0.1;
                const double c = std::min((bottom - top) * 0.12, w * 0.6);
                path.moveTo(outer, top);
                path.quadTo(inner, top, inner, top + c);
                path.lineTo(inner, mid - c);
                path.quadTo(inner, mid, tip, mid);
                path.quadTo(inner, mid, inner, mid + c);
                path.lineTo(inner, bottom - c);
                path.quadTo(inner, bottom, outer, bottom);
                Q_UNUSED(s)
            } else if (d == QLatin1String("⟨")) {
                path.moveTo(r, top);
                path.lineTo(l, mid);
                path.lineTo(r, bottom);
            } else if (d == QLatin1String("⟩")) {
                path.moveTo(l, top);
                path.lineTo(r, mid);
                path.lineTo(l, bottom);
            } else if (d == QLatin1String("‖")) {
                path.moveTo(x + w * 0.33, top);
                path.lineTo(x + w * 0.33, bottom);
                path.moveTo(x + w * 0.67, top);
                path.lineTo(x + w * 0.67, bottom);
            } else if (d == QLatin1String("/") || d == QLatin1String("\\")) {
                path.moveTo(d == QLatin1String("/") ? r : l, top);
                path.lineTo(d == QLatin1String("/") ? l : r, bottom);
            } else { // |, and whatever else: a bar
                path.moveTo(x + w / 2, top);
                path.lineTo(x + w / 2, bottom);
            }
            p.drawPath(path);
            p.restore();
        };
        return b;
    }

    BoxPtr fenced(const Node &n, Ctx ctx)
    {
        const BoxPtr body = box(n.kids.value(0), ctx);
        const double a = axis(ctx.em);
        double height = 2 * std::max(body->asc - a, body->desc + a) + ctx.em * 0.15;
        if (n.amount > 0) // \big and the like
            height = ctx.em * n.amount * 1.1;
        const BoxPtr left = delimiterBox(n.text, height, ctx);
        const BoxPtr right = n.amount > 0 ? std::make_shared<Box>() : delimiterBox(n.text2, height, ctx);
        auto b = std::make_shared<Box>();
        b->w = left->w + body->w + right->w;
        b->asc = std::max({left->asc, body->asc, right->asc});
        b->desc = std::max({left->desc, body->desc, right->desc});
        b->paint = [left, body, right](QPainter &p, double x, double y) {
            if (left->paint)
                left->paint(p, x, y);
            if (body->paint)
                body->paint(p, x + left->w, y);
            if (right->paint)
                right->paint(p, x + left->w + body->w, y);
        };
        return b;
    }

    BoxPtr matrix(const Node &n, Ctx ctx)
    {
        const QString env = n.text2;
        const bool aligned = env == QLatin1String("aligned") || env == QLatin1String("align")
                             || env == QLatin1String("alignat") || env == QLatin1String("eqnarray")
                             || env == QLatin1String("split");
        const bool cases = env == QLatin1String("cases") || env == QLatin1String("dcases");
        const bool gathered = env == QLatin1String("gathered") || env == QLatin1String("gather")
                              || env == QLatin1String("multline") || env == QLatin1String("equation");
        Ctx cellCtx = ctx;
        if (!aligned && !gathered && !cases && ctx.level == 0)
            cellCtx.level = 1;
        if (cases)
            cellCtx.level = std::max(1, ctx.level);
        const double em = ctx.em;
        QList<QList<BoxPtr>> cells;
        int columns = 0;
        for (const QList<Node> &row : n.rows) {
            QList<BoxPtr> boxes;
            for (int c = 0; c < row.size(); ++c) {
                // In aligned lines the second column starts with what it
                // joins on (= ...): a group of its own, with the space a
                // relation has
                const Node &cell = row.at(c);
                if (aligned && c % 2 == 1 && !cell.kids.isEmpty()) {
                    Node withLead = cell;
                    Node lead;
                    lead.kind = Node::Glyph;
                    lead.cls = Cls::Ord;
                    withLead.kids.prepend(lead);
                    boxes.append(box(withLead, cellCtx));
                } else {
                    boxes.append(box(cell, cellCtx));
                }
            }
            columns = std::max<int>(columns, int(boxes.size()));
            cells.append(boxes);
        }
        QList<double> colW(columns, 0.0);
        QList<double> rowAsc(cells.size(), 0.0), rowDesc(cells.size(), 0.0);
        for (int r = 0; r < cells.size(); ++r) {
            rowAsc[r] = em * 0.7;
            rowDesc[r] = em * 0.25;
            for (int c = 0; c < cells.at(r).size(); ++c) {
                colW[c] = std::max(colW.at(c), cells.at(r).at(c)->w);
                rowAsc[r] = std::max(rowAsc.at(r), cells.at(r).at(c)->asc);
                rowDesc[r] = std::max(rowDesc.at(r), cells.at(r).at(c)->desc);
            }
        }
        const double rowGap = (aligned || gathered ? 0.35 : cases ? 0.3 : 0.3) * em;
        QList<double> colX(columns, 0.0);
        double x = 0;
        for (int c = 0; c < columns; ++c) {
            if (c > 0)
                x += aligned ? (c % 2 == 1 ? 0 : em * 1.5) : cases ? em * 1.0 : em * 1.0;
            colX[c] = x;
            x += colW.at(c);
        }
        double height = 0;
        QList<double> rowY; // baselines, from the top
        for (int r = 0; r < cells.size(); ++r) {
            if (r > 0)
                height += rowGap;
            height += rowAsc.at(r);
            rowY.append(height);
            height += rowDesc.at(r);
        }
        auto inner = std::make_shared<Box>();
        inner->w = x;
        const double a = axis(em);
        inner->asc = height / 2 + a;
        inner->desc = height / 2 - a;
        const double top = inner->asc;
        inner->paint = [cells, colX, colW, rowY, top, aligned, cases, gathered](QPainter &p, double px, double py) {
            for (int r = 0; r < cells.size(); ++r) {
                for (int c = 0; c < cells.at(r).size(); ++c) {
                    const BoxPtr &cell = cells.at(r).at(c);
                    if (!cell->paint)
                        continue;
                    double cx = colX.at(c);
                    if (aligned)
                        cx += c % 2 == 0 ? colW.at(c) - cell->w : 0;
                    else if (!cases)
                        cx += (colW.at(c) - cell->w) / 2;
                    Q_UNUSED(gathered)
                    cell->paint(p, px + cx, py - top + rowY.at(r));
                }
            }
        };
        // The delimiters each kind has
        QString left, right;
        if (env == QLatin1String("pmatrix")) {
            left = QStringLiteral("(");
            right = QStringLiteral(")");
        } else if (env == QLatin1String("bmatrix")) {
            left = QStringLiteral("[");
            right = QStringLiteral("]");
        } else if (env == QLatin1String("Bmatrix")) {
            left = QStringLiteral("{");
            right = QStringLiteral("}");
        } else if (env == QLatin1String("vmatrix")) {
            left = right = QStringLiteral("|");
        } else if (env == QLatin1String("Vmatrix")) {
            left = right = QStringLiteral("‖");
        } else if (cases) {
            left = QStringLiteral("{");
        } else {
            return inner;
        }
        const double h = 2 * std::max(inner->asc - a, inner->desc + a) + em * 0.2;
        const BoxPtr l = delimiterBox(left, h, ctx);
        const BoxPtr rt = right.isEmpty() ? std::make_shared<Box>() : delimiterBox(right, h, ctx);
        auto b = std::make_shared<Box>();
        const double pad = em * 0.12;
        b->w = l->w + pad + inner->w + pad + rt->w;
        b->asc = std::max(l->asc, inner->asc);
        b->desc = std::max(l->desc, inner->desc);
        b->paint = [l, inner, rt, pad](QPainter &p, double px, double py) {
            if (l->paint)
                l->paint(p, px, py);
            inner->paint(p, px + l->w + pad, py);
            if (rt->paint)
                rt->paint(p, px + l->w + pad + inner->w + pad, py);
        };
        return b;
    }
};

} // namespace

Formula::Formula(const QString &tex, const Style &style, bool display)
{
    Parser parser(tex);
    const Node root = parser.parse();
    m_error = parser.error;
    Layout layout(style);
    Ctx ctx;
    ctx.level = display ? 0 : 1;
    ctx.em = layout.base();
    m_box = layout.box(root, ctx);
}

QSizeF Formula::size() const
{
    return QSizeF(m_box->w, m_box->asc + m_box->desc);
}

double Formula::ascent() const
{
    return m_box->asc;
}

double Formula::descent() const
{
    return m_box->desc;
}

void Formula::paint(QPainter *painter, double x, double y) const
{
    if (!m_box->paint)
        return;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    m_box->paint(*painter, x, y + m_box->asc);
    painter->restore();
}

} // namespace MathRender
