#include "math.h"
#include "app.h"
#include <algorithm>
#include <cmath>
#include <cwctype>

namespace {

enum class FontStyleKind { MathItalic, Upright, Bold, BoldItalic, Mono, Text };

struct AstNode {
    enum Kind {
        Row,
        Symbol,
        TextRun,
        Space,
        Frac,
        Sqrt,
        Scripts,
        BigOp,
        Accent,
        OverUnder,
        Delimited,
        Matrix,
    } kind = Row;

    std::wstring text;
    std::wstring leftDelim;
    std::wstring rightDelim;
    std::wstring envName;
    FontStyleKind style = FontStyleKind::MathItalic;
    bool isOperator = false;
    bool hasBar = true;       // for Frac vs binom
    bool isUnder = false;     // for Accent / OverUnder
    bool stackLimits = false; // for BigOp
    bool nolimits = false;
    float spaceEm = 0.f;

    std::vector<AstNode> children;
    std::vector<std::vector<AstNode>> rows; // for Matrix
    std::unique_ptr<AstNode> num;
    std::unique_ptr<AstNode> den;
    std::unique_ptr<AstNode> base;
    std::unique_ptr<AstNode> sub;
    std::unique_ptr<AstNode> sup;
};

struct SymbolDef {
    const wchar_t* cmd;
    const wchar_t* ch;
    bool isOp;
    bool upright;
};

const SymbolDef kSymbols[] = {
    // Lowercase Greek
    {L"alpha", L"\u03B1", false, false}, {L"beta", L"\u03B2", false, false},
    {L"gamma", L"\u03B3", false, false}, {L"delta", L"\u03B4", false, false},
    {L"epsilon", L"\u03F5", false, false}, {L"varepsilon", L"\u03B5", false, false},
    {L"zeta", L"\u03B6", false, false}, {L"eta", L"\u03B7", false, false},
    {L"theta", L"\u03B8", false, false}, {L"vartheta", L"\u03D1", false, false},
    {L"iota", L"\u03B9", false, false}, {L"kappa", L"\u03BA", false, false},
    {L"lambda", L"\u03BB", false, false}, {L"mu", L"\u03BC", false, false},
    {L"nu", L"\u03BD", false, false}, {L"xi", L"\u03BE", false, false},
    {L"pi", L"\u03C0", false, false}, {L"varpi", L"\u03D6", false, false},
    {L"rho", L"\u03C1", false, false}, {L"varrho", L"\u03F1", false, false},
    {L"sigma", L"\u03C3", false, false}, {L"varsigma", L"\u03C2", false, false},
    {L"tau", L"\u03C4", false, false}, {L"upsilon", L"\u03C5", false, false},
    {L"phi", L"\u03D5", false, false}, {L"varphi", L"\u03C6", false, false},
    {L"chi", L"\u03C7", false, false}, {L"psi", L"\u03C8", false, false},
    {L"omega", L"\u03C9", false, false},
    // Uppercase Greek
    {L"Gamma", L"\u0393", false, true}, {L"Delta", L"\u0394", false, true},
    {L"Theta", L"\u0398", false, true}, {L"Lambda", L"\u039B", false, true},
    {L"Xi", L"\u039E", false, true}, {L"Pi", L"\u03A0", false, true},
    {L"Sigma", L"\u03A3", false, true}, {L"Upsilon", L"\u03A5", false, true},
    {L"Phi", L"\u03A6", false, true}, {L"Psi", L"\u03A8", false, true},
    {L"Omega", L"\u03A9", false, true},
    // Binary & arithmetic operators
    {L"pm", L"\u00B1", true, true}, {L"mp", L"\u2213", true, true},
    {L"times", L"\u00D7", true, true}, {L"div", L"\u00F7", true, true},
    {L"cdot", L"\u22C5", true, true}, {L"ast", L"\u2217", true, true},
    {L"star", L"\u22C6", true, true}, {L"circ", L"\u2218", true, true},
    {L"bullet", L"\u2022", true, true}, {L"oplus", L"\u2295", true, true},
    {L"ominus", L"\u2296", true, true}, {L"otimes", L"\u2297", true, true},
    {L"oslash", L"\u2298", true, true}, {L"odot", L"\u2299", true, true},
    {L"wedge", L"\u2227", true, true}, {L"vee", L"\u2228", true, true},
    {L"land", L"\u2227", true, true}, {L"lor", L"\u2228", true, true},
    {L"cap", L"\u2229", true, true}, {L"cup", L"\u222A", true, true},
    {L"setminus", L"\u2216", true, true}, {L"dagger", L"\u2020", false, true},
    {L"ddagger", L"\u2021", false, true},
    // Relations
    {L"le", L"\u2264", true, true}, {L"leq", L"\u2264", true, true},
    {L"ge", L"\u2265", true, true}, {L"geq", L"\u2265", true, true},
    {L"ne", L"\u2260", true, true}, {L"neq", L"\u2260", true, true},
    {L"ll", L"\u226A", true, true}, {L"gg", L"\u226B", true, true},
    {L"approx", L"\u2248", true, true}, {L"equiv", L"\u2261", true, true},
    {L"sim", L"\u223C", true, true}, {L"simeq", L"\u2243", true, true},
    {L"cong", L"\u2245", true, true}, {L"propto", L"\u221D", true, true},
    {L"asymp", L"\u224D", true, true}, {L"doteq", L"\u2250", true, true},
    {L"in", L"\u2208", true, true}, {L"notin", L"\u2209", true, true},
    {L"ni", L"\u220B", true, true}, {L"owns", L"\u220B", true, true},
    {L"subset", L"\u2282", true, true}, {L"subseteq", L"\u2286", true, true},
    {L"supset", L"\u2283", true, true}, {L"supseteq", L"\u2287", true, true},
    {L"nsubseteq", L"\u2288", true, true}, {L"subsetneq", L"\u228A", true, true},
    {L"mid", L"\u2223", true, true}, {L"nmid", L"\u2224", true, true},
    {L"parallel", L"\u2225", true, true}, {L"perp", L"\u22A5", true, true},
    {L"models", L"\u22A8", true, true}, {L"vdash", L"\u22A2", true, true},
    {L"dashv", L"\u22A3", true, true}, {L"prec", L"\u227A", true, true},
    {L"succ", L"\u227B", true, true}, {L"preceq", L"\u2AAF", true, true},
    {L"succeq", L"\u2AB0", true, true},
    // Arrows
    {L"to", L"\u2192", true, true}, {L"rightarrow", L"\u2192", true, true},
    {L"leftarrow", L"\u2190", true, true}, {L"gets", L"\u2190", true, true},
    {L"leftrightarrow", L"\u2194", true, true},
    {L"Rightarrow", L"\u21D2", true, true}, {L"implies", L"\u21D2", true, true},
    {L"Leftarrow", L"\u21D0", true, true},
    {L"Leftrightarrow", L"\u21D4", true, true}, {L"iff", L"\u21D4", true, true},
    {L"mapsto", L"\u21A6", true, true}, {L"longrightarrow", L"\u27F6", true, true},
    {L"longleftarrow", L"\u27F5", true, true}, {L"longleftrightarrow", L"\u27F7", true, true},
    {L"Longrightarrow", L"\u27F9", true, true}, {L"Longleftrightarrow", L"\u27FA", true, true},
    {L"uparrow", L"\u2191", false, true}, {L"downarrow", L"\u2193", false, true},
    {L"updownarrow", L"\u2195", false, true}, {L"Uparrow", L"\u21D1", false, true},
    {L"Downarrow", L"\u21D3", false, true}, {L"nearrow", L"\u2197", false, true},
    {L"searrow", L"\u2198", false, true}, {L"swarrow", L"\u2199", false, true},
    {L"nwarrow", L"\u2196", false, true}, {L"hookleftarrow", L"\u21A9", true, true},
    {L"hookrightarrow", L"\u21AA", true, true},
    // Dots & Misc
    {L"dots", L"\u2026", false, true}, {L"ldots", L"\u2026", false, true},
    {L"cdots", L"\u22EF", false, true}, {L"vdots", L"\u22EE", false, true},
    {L"ddots", L"\u22F1", false, true}, {L"infty", L"\u221E", false, true},
    {L"partial", L"\u2202", false, true}, {L"nabla", L"\u2207", false, true},
    {L"forall", L"\u2200", false, true}, {L"exists", L"\u2203", false, true},
    {L"nexists", L"\u2204", false, true}, {L"neg", L"\u00AC", false, true},
    {L"lnot", L"\u00AC", false, true}, {L"emptyset", L"\u2205", false, true},
    {L"varnothing", L"\u2205", false, true}, {L"aleph", L"\u2135", false, true},
    {L"hbar", L"\u210F", false, false}, {L"ell", L"\u2113", false, false},
    {L"Re", L"\u211C", false, true}, {L"Im", L"\u2111", false, true},
    {L"wp", L"\u2118", false, true}, {L"angle", L"\u2220", false, true},
    {L"triangle", L"\u25B3", false, true}, {L"square", L"\u25A1", false, true},
    {L"degree", L"\u00B0", false, true}, {L"circ", L"\u2218", true, true},
    {L"prime", L"\u2032", false, true}, {L"therefore", L"\u2234", true, true},
    {L"because", L"\u2235", true, true}, {L"top", L"\u22A4", false, true},
    {L"bot", L"\u22A5", false, true}, {L"checkmark", L"\u2713", false, true},
    {L"langle", L"\u27E8", false, true}, {L"rangle", L"\u27E9", false, true},
    {L"lfloor", L"\u230A", false, true}, {L"rfloor", L"\u230B", false, true},
    {L"lceil", L"\u2308", false, true}, {L"rceil", L"\u2309", false, true},
    {L"lbrace", L"{", false, true}, {L"rbrace", L"}", false, true},
    {L"Vert", L"\u2016", false, true}, {L"backslash", L"\\", false, true},
};

const SymbolDef* findSymbol(const std::wstring& cmd) {
    for (const auto& s : kSymbols) {
        if (cmd == s.cmd) return &s;
    }
    return nullptr;
}

const wchar_t* kMathFuncs[] = {
    L"sin", L"cos", L"tan", L"cot", L"sec", L"csc",
    L"arcsin", L"arccos", L"arctan", L"sinh", L"cosh", L"tanh", L"coth",
    L"log", L"ln", L"lg", L"exp", L"det", L"dim", L"gcd", L"lcm",
    L"ker", L"arg", L"deg", L"hom", L"Pr", L"sgn", L"tr", L"rank",
    L"mod", L"bmod", L"pmod",
};

const wchar_t* kLimitFuncs[] = {
    L"lim", L"limsup", L"liminf", L"sup", L"inf", L"max", L"min", L"argmax", L"argmin",
};

struct BigOpDef {
    const wchar_t* cmd;
    const wchar_t* glyph;
    bool stackDisplay;
};

const BigOpDef kBigOps[] = {
    {L"sum", L"\u2211", true}, {L"prod", L"\u220F", true}, {L"coprod", L"\u2210", true},
    {L"int", L"\u222B", false}, {L"iint", L"\u222C", false}, {L"iiint", L"\u222D", false},
    {L"oint", L"\u222E", false}, {L"bigcup", L"\u22C3", true}, {L"bigcap", L"\u22C2", true},
    {L"bigoplus", L"\u2A01", true}, {L"bigotimes", L"\u2A02", true},
    {L"bigvee", L"\u22C1", true}, {L"bigwedge", L"\u22C0", true},
    {L"bigsqcup", L"\u2A06", true},
};

bool isAsciiLetter(wchar_t c) {
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
}

bool isDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }

std::wstring toDoubleStruck(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) {
        switch (c) {
        case L'C': out += L"\u2102"; break;
        case L'H': out += L"\u210D"; break;
        case L'N': out += L"\u2115"; break;
        case L'P': out += L"\u2119"; break;
        case L'Q': out += L"\u211A"; break;
        case L'R': out += L"\u211D"; break;
        case L'Z': out += L"\u2124"; break;
        default:
            if (c >= L'A' && c <= L'Z') {
                uint32_t cp = 0x1D538 + (uint32_t)(c - L'A');
                cp -= 0x10000;
                out.push_back((wchar_t)(0xD800 | (cp >> 10)));
                out.push_back((wchar_t)(0xDC00 | (cp & 0x3FF)));
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    return out;
}

class Parser {
public:
    explicit Parser(const std::wstring& src) : s_(src) {}

    AstNode parseAll() {
        AstNode row;
        row.kind = AstNode::Row;
        parseSequence(row.children, StopKind::Eof);
        return row;
    }

private:
    enum class StopKind { Eof, Brace, Right, EndEnv, CellSep, RowSep };

    const std::wstring& s_;
    size_t pos_ = 0;
    int depth_ = 0;

    void skipSpaces() {
        while (pos_ < s_.size() && (s_[pos_] == L' ' || s_[pos_] == L'\t' || s_[pos_] == L'\r' || s_[pos_] == L'\n'))
            ++pos_;
    }

    bool startsWith(const wchar_t* lit) const {
        size_t len = wcslen(lit);
        return pos_ + len <= s_.size() && s_.compare(pos_, len, lit) == 0;
    }

    std::wstring readCmdName() {
        if (pos_ >= s_.size() || s_[pos_] != L'\\') return {};
        ++pos_;
        if (pos_ >= s_.size()) return {};
        if (!isAsciiLetter(s_[pos_])) {
            std::wstring single(1, s_[pos_++]);
            return single;
        }
        size_t start = pos_;
        while (pos_ < s_.size() && isAsciiLetter(s_[pos_])) ++pos_;
        return s_.substr(start, pos_ - start);
    }

    std::wstring readRawBraceGroup() {
        skipSpaces();
        if (pos_ >= s_.size() || s_[pos_] != L'{') return {};
        ++pos_;
        int nest = 1;
        size_t start = pos_;
        while (pos_ < s_.size() && nest > 0) {
            if (s_[pos_] == L'\\' && pos_ + 1 < s_.size()) { pos_ += 2; continue; }
            if (s_[pos_] == L'{') ++nest;
            else if (s_[pos_] == L'}') {
                --nest;
                if (nest == 0) {
                    std::wstring res = s_.substr(start, pos_ - start);
                    ++pos_;
                    return res;
                }
            }
            ++pos_;
        }
        return s_.substr(start);
    }

    std::wstring readDelimToken() {
        skipSpaces();
        if (pos_ >= s_.size()) return L".";
        if (s_[pos_] == L'\\') {
            std::wstring cmd = readCmdName();
            if (cmd == L"{" || cmd == L"lbrace") return L"{";
            if (cmd == L"}" || cmd == L"rbrace") return L"}";
            if (cmd == L"|" || cmd == L"Vert") return L"\u2016";
            if (cmd == L"langle") return L"\u27E8";
            if (cmd == L"rangle") return L"\u27E9";
            if (cmd == L"lfloor") return L"\u230A";
            if (cmd == L"rfloor") return L"\u230B";
            if (cmd == L"lceil") return L"\u2308";
            if (cmd == L"rceil") return L"\u2309";
            if (cmd == L"backslash") return L"\\";
            if (const SymbolDef* sd = findSymbol(cmd)) return sd->ch;
            return cmd;
        }
        return std::wstring(1, s_[pos_++]);
    }

    bool atStop(StopKind stop) {
        skipSpaces();
        if (pos_ >= s_.size()) return true;
        if (stop == StopKind::Brace && s_[pos_] == L'}') return true;
        if (stop == StopKind::Right && startsWith(L"\\right") &&
            (pos_ + 6 == s_.size() || !isAsciiLetter(s_[pos_ + 6])))
            return true;
        if (stop == StopKind::EndEnv && startsWith(L"\\end") &&
            (pos_ + 4 == s_.size() || !isAsciiLetter(s_[pos_ + 4])))
            return true;
        if (stop == StopKind::CellSep || stop == StopKind::RowSep) {
            if (s_[pos_] == L'&') return true;
            if (startsWith(L"\\\\")) return true;
            if (startsWith(L"\\end") && (pos_ + 4 == s_.size() || !isAsciiLetter(s_[pos_ + 4]))) return true;
        }
        return false;
    }

    void parseSequence(std::vector<AstNode>& out, StopKind stop) {
        if (++depth_ > 96) { --depth_; return; }
        while (!atStop(stop)) {
            AstNode item = parseWithScripts();
            if (item.kind == AstNode::Row && item.children.empty()) {
                if (pos_ < s_.size() && !atStop(stop)) ++pos_;
                else break;
            }
            out.push_back(std::move(item));
        }
        --depth_;
    }

    AstNode parseGroupOrAtom() {
        skipSpaces();
        if (pos_ >= s_.size()) return {};
        if (s_[pos_] == L'{') {
            ++pos_;
            AstNode row;
            row.kind = AstNode::Row;
            parseSequence(row.children, StopKind::Brace);
            if (pos_ < s_.size() && s_[pos_] == L'}') ++pos_;
            return row;
        }
        return parseAtom();
    }

    AstNode parseWithScripts() {
        AstNode atom = parseAtom();
        std::unique_ptr<AstNode> subNode, supNode;
        bool hasSub = false, hasSup = false;
        bool forceStack = false, forceNoStack = false;
        for (;;) {
            skipSpaces();
            if (pos_ < s_.size() && startsWith(L"\\limits") &&
                (pos_ + 7 == s_.size() || !isAsciiLetter(s_[pos_ + 7]))) {
                pos_ += 7;
                forceStack = true;
                continue;
            }
            if (pos_ < s_.size() && startsWith(L"\\nolimits") &&
                (pos_ + 9 == s_.size() || !isAsciiLetter(s_[pos_ + 9]))) {
                pos_ += 9;
                forceNoStack = true;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == L'_' && !hasSub) {
                ++pos_;
                subNode = std::make_unique<AstNode>(parseGroupOrAtom());
                hasSub = true;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == L'^' && !hasSup) {
                ++pos_;
                supNode = std::make_unique<AstNode>(parseGroupOrAtom());
                hasSup = true;
                continue;
            }
            break;
        }
        if (atom.kind == AstNode::BigOp) {
            if (forceStack) atom.stackLimits = true;
            if (forceNoStack) atom.nolimits = true;
            if (hasSub) atom.sub = std::move(subNode);
            if (hasSup) atom.sup = std::move(supNode);
            return atom;
        }
        if (!hasSub && !hasSup) return atom;
        AstNode sc;
        sc.kind = AstNode::Scripts;
        sc.base = std::make_unique<AstNode>(std::move(atom));
        if (hasSub) sc.sub = std::move(subNode);
        if (hasSup) sc.sup = std::move(supNode);
        return sc;
    }

    AstNode parseMatrixEnv(const std::wstring& env) {
        AstNode m;
        m.kind = AstNode::Matrix;
        m.envName = env;
        if (env == L"pmatrix") { m.leftDelim = L"("; m.rightDelim = L")"; }
        else if (env == L"bmatrix") { m.leftDelim = L"["; m.rightDelim = L"]"; }
        else if (env == L"Bmatrix") { m.leftDelim = L"{"; m.rightDelim = L"}"; }
        else if (env == L"vmatrix") { m.leftDelim = L"|"; m.rightDelim = L"|"; }
        else if (env == L"Vmatrix") { m.leftDelim = L"\u2016"; m.rightDelim = L"\u2016"; }
        else if (env == L"cases") { m.leftDelim = L"{"; m.rightDelim = L"."; }

        if (env == L"array") {
            readRawBraceGroup(); // consume column spec like {cc|c}
        }

        std::vector<AstNode> curRow;
        while (pos_ < s_.size()) {
            skipSpaces();
            if (startsWith(L"\\end") && (pos_ + 4 == s_.size() || !isAsciiLetter(s_[pos_ + 4]))) {
                pos_ += 4;
                readRawBraceGroup();
                break;
            }
            AstNode cell;
            cell.kind = AstNode::Row;
            parseSequence(cell.children, StopKind::CellSep);
            curRow.push_back(std::move(cell));
            skipSpaces();
            if (pos_ < s_.size() && s_[pos_] == L'&') {
                ++pos_;
                continue;
            }
            if (startsWith(L"\\\\")) {
                pos_ += 2;
                skipSpaces();
                if (pos_ < s_.size() && s_[pos_] == L'[') {
                    while (pos_ < s_.size() && s_[pos_] != L']') ++pos_;
                    if (pos_ < s_.size()) ++pos_;
                }
                m.rows.push_back(std::move(curRow));
                curRow.clear();
                continue;
            }
        }
        if (!curRow.empty()) m.rows.push_back(std::move(curRow));
        return m;
    }

    AstNode parseAtom() {
        skipSpaces();
        if (pos_ >= s_.size()) return {};
        wchar_t ch = s_[pos_];

        if (ch == L'{') {
            ++pos_;
            AstNode row;
            row.kind = AstNode::Row;
            parseSequence(row.children, StopKind::Brace);
            if (pos_ < s_.size() && s_[pos_] == L'}') ++pos_;
            return row;
        }

        if (ch == L'\\') {
            std::wstring cmd = readCmdName();
            if (cmd.empty()) return {};

            // Escaped punctuation / spaces
            if (cmd == L"," ) { AstNode n; n.kind = AstNode::Space; n.spaceEm = 0.17f; return n; }
            if (cmd == L":" || cmd == L">") { AstNode n; n.kind = AstNode::Space; n.spaceEm = 0.22f; return n; }
            if (cmd == L";") { AstNode n; n.kind = AstNode::Space; n.spaceEm = 0.28f; return n; }
            if (cmd == L"!") { AstNode n; n.kind = AstNode::Space; n.spaceEm = -0.10f; return n; }
            if (cmd == L" " || cmd == L"enspace") { AstNode n; n.kind = AstNode::Space; n.spaceEm = 0.35f; return n; }
            if (cmd == L"quad") { AstNode n; n.kind = AstNode::Space; n.spaceEm = 0.85f; return n; }
            if (cmd == L"qquad") { AstNode n; n.kind = AstNode::Space; n.spaceEm = 1.65f; return n; }
            if (cmd == L"{" || cmd == L"}" || cmd == L"%" || cmd == L"$" || cmd == L"&" || cmd == L"#" || cmd == L"_") {
                AstNode n; n.kind = AstNode::Symbol; n.text = cmd; n.style = FontStyleKind::Upright; return n;
            }
            if (cmd == L"|") {
                AstNode n; n.kind = AstNode::Symbol; n.text = L"\u2016"; n.style = FontStyleKind::Upright; return n;
            }
            if (cmd == L"\\") {
                AstNode n; n.kind = AstNode::Space; n.spaceEm = 0.3f; return n;
            }

            // Styling directives to ignore safely
            if (cmd == L"displaystyle" || cmd == L"textstyle" || cmd == L"scriptstyle" ||
                cmd == L"scriptscriptstyle" || cmd == L"big" || cmd == L"Big" || cmd == L"bigg" ||
                cmd == L"Bigg" || cmd == L"bigl" || cmd == L"bigr" || cmd == L"Bigl" || cmd == L"Bigr" ||
                cmd == L"biggl" || cmd == L"biggr" || cmd == L"Biggl" || cmd == L"Biggr" ||
                cmd == L"left." || cmd == L"right." || cmd == L"notag" || cmd == L"nonumber") {
                return AstNode{};
            }
            if (cmd == L"tag" || cmd == L"label" || cmd == L"phantom" || cmd == L"hspace" || cmd == L"vspace") {
                readRawBraceGroup();
                return AstNode{};
            }
            if (cmd == L"color" || cmd == L"textcolor") {
                readRawBraceGroup();
                return parseGroupOrAtom();
            }

            // Left/Right delimiters
            if (cmd == L"left") {
                AstNode d;
                d.kind = AstNode::Delimited;
                d.leftDelim = readDelimToken();
                AstNode inner;
                inner.kind = AstNode::Row;
                parseSequence(inner.children, StopKind::Right);
                skipSpaces();
                if (startsWith(L"\\right") && (pos_ + 6 == s_.size() || !isAsciiLetter(s_[pos_ + 6]))) {
                    pos_ += 6;
                    d.rightDelim = readDelimToken();
                } else {
                    d.rightDelim = L".";
                }
                d.base = std::make_unique<AstNode>(std::move(inner));
                return d;
            }

            // Begin environment
            if (cmd == L"begin") {
                std::wstring env = readRawBraceGroup();
                return parseMatrixEnv(env);
            }

            // Fractions & Binomials
            if (cmd == L"frac" || cmd == L"dfrac" || cmd == L"tfrac" || cmd == L"cfrac" ||
                cmd == L"binom" || cmd == L"dbinom" || cmd == L"tbinom") {
                AstNode f;
                f.kind = AstNode::Frac;
                f.hasBar = (cmd.find(L"binom") == std::wstring::npos);
                f.num = std::make_unique<AstNode>(parseGroupOrAtom());
                f.den = std::make_unique<AstNode>(parseGroupOrAtom());
                if (!f.hasBar) {
                    AstNode d;
                    d.kind = AstNode::Delimited;
                    d.leftDelim = L"(";
                    d.rightDelim = L")";
                    d.base = std::make_unique<AstNode>(std::move(f));
                    return d;
                }
                return f;
            }

            // Square / nth roots
            if (cmd == L"sqrt") {
                AstNode r;
                r.kind = AstNode::Sqrt;
                skipSpaces();
                if (pos_ < s_.size() && s_[pos_] == L'[') {
                    ++pos_;
                    size_t st = pos_;
                    int nest = 0;
                    while (pos_ < s_.size() && (s_[pos_] != L']' || nest > 0)) {
                        if (s_[pos_] == L'{') ++nest;
                        else if (s_[pos_] == L'}' && nest > 0) --nest;
                        ++pos_;
                    }
                    std::wstring idxSrc = s_.substr(st, pos_ - st);
                    if (pos_ < s_.size() && s_[pos_] == L']') ++pos_;
                    Parser subParser(idxSrc);
                    r.sup = std::make_unique<AstNode>(subParser.parseAll());
                }
                r.base = std::make_unique<AstNode>(parseGroupOrAtom());
                return r;
            }

            // Text / font commands
            if (cmd == L"text" || cmd == L"textrm" || cmd == L"mbox" || cmd == L"operatorname") {
                AstNode t;
                t.kind = AstNode::TextRun;
                t.text = readRawBraceGroup();
                t.style = (cmd == L"operatorname") ? FontStyleKind::Upright : FontStyleKind::Text;
                return t;
            }
            if (cmd == L"mathrm" || cmd == L"rm") {
                AstNode t; t.kind = AstNode::TextRun; t.text = readRawBraceGroup();
                if (t.text.empty()) return parseGroupOrAtom();
                t.style = FontStyleKind::Upright; return t;
            }
            if (cmd == L"mathbf" || cmd == L"boldsymbol" || cmd == L"bm" || cmd == L"bf") {
                AstNode t; t.kind = AstNode::TextRun; t.text = readRawBraceGroup();
                if (t.text.empty()) return parseGroupOrAtom();
                t.style = (cmd == L"mathbf") ? FontStyleKind::Bold : FontStyleKind::BoldItalic; return t;
            }
            if (cmd == L"mathit") {
                AstNode t; t.kind = AstNode::TextRun; t.text = readRawBraceGroup();
                t.style = FontStyleKind::MathItalic; return t;
            }
            if (cmd == L"mathsf") {
                AstNode t; t.kind = AstNode::TextRun; t.text = readRawBraceGroup();
                t.style = FontStyleKind::Text; return t;
            }
            if (cmd == L"texttt") {
                AstNode t; t.kind = AstNode::TextRun; t.text = readRawBraceGroup();
                t.style = FontStyleKind::Mono; return t;
            }
            if (cmd == L"mathbb") {
                AstNode t; t.kind = AstNode::TextRun; t.text = toDoubleStruck(readRawBraceGroup());
                t.style = FontStyleKind::Upright; return t;
            }
            if (cmd == L"mathcal") {
                AstNode t; t.kind = AstNode::TextRun; t.text = readRawBraceGroup();
                t.style = FontStyleKind::MathItalic; return t;
            }

            // Accents & over/under decorations
            if (cmd == L"hat" || cmd == L"widehat" || cmd == L"bar" || cmd == L"overline" ||
                cmd == L"underline" || cmd == L"vec" || cmd == L"tilde" || cmd == L"widetilde" ||
                cmd == L"dot" || cmd == L"ddot" || cmd == L"overbrace" || cmd == L"underbrace") {
                AstNode a;
                a.kind = AstNode::Accent;
                a.text = cmd;
                a.isUnder = (cmd == L"underline" || cmd == L"underbrace");
                a.base = std::make_unique<AstNode>(parseGroupOrAtom());
                return a;
            }
            if (cmd == L"overset" || cmd == L"underset" || cmd == L"stackrel") {
                AstNode o;
                o.kind = AstNode::OverUnder;
                o.isUnder = (cmd == L"underset");
                o.num = std::make_unique<AstNode>(parseGroupOrAtom());
                o.base = std::make_unique<AstNode>(parseGroupOrAtom());
                return o;
            }

            // Big operators
            for (const auto& bo : kBigOps) {
                if (cmd == bo.cmd) {
                    AstNode b;
                    b.kind = AstNode::BigOp;
                    b.text = bo.glyph;
                    b.stackLimits = bo.stackDisplay;
                    b.style = FontStyleKind::Upright;
                    return b;
                }
            }
            for (const wchar_t* lf : kLimitFuncs) {
                if (cmd == lf) {
                    AstNode b;
                    b.kind = AstNode::BigOp;
                    b.text = lf;
                    b.stackLimits = true;
                    b.style = FontStyleKind::Upright;
                    return b;
                }
            }
            for (const wchar_t* mf : kMathFuncs) {
                if (cmd == mf) {
                    AstNode n;
                    n.kind = AstNode::TextRun;
                    n.text = (cmd == L"bmod" || cmd == L"pmod") ? L"mod" : mf;
                    n.style = FontStyleKind::Upright;
                    return n;
                }
            }

            // Named symbol
            if (const SymbolDef* sd = findSymbol(cmd)) {
                AstNode n;
                n.kind = AstNode::Symbol;
                n.text = sd->ch;
                n.isOperator = sd->isOp;
                n.style = sd->upright ? FontStyleKind::Upright : FontStyleKind::MathItalic;
                return n;
            }

            // Fallback: render unknown command text upright so nothing silently vanishes
            AstNode n;
            n.kind = AstNode::TextRun;
            n.text = cmd;
            n.style = FontStyleKind::Upright;
            return n;
        }

        // Ordinary characters
        if (isDigit(ch)) {
            size_t st = pos_;
            while (pos_ < s_.size() && (isDigit(s_[pos_]) || (s_[pos_] == L'.' && pos_ + 1 < s_.size() && isDigit(s_[pos_ + 1]))))
                ++pos_;
            AstNode n;
            n.kind = AstNode::TextRun;
            n.text = s_.substr(st, pos_ - st);
            n.style = FontStyleKind::Upright;
            return n;
        }
        if (isAsciiLetter(ch)) {
            ++pos_;
            AstNode n;
            n.kind = AstNode::Symbol;
            n.text = std::wstring(1, ch);
            n.style = FontStyleKind::MathItalic;
            return n;
        }

        ++pos_;
        AstNode n;
        n.kind = AstNode::Symbol;
        if (ch == L'-') n.text = L"\u2212"; // proper minus sign
        else n.text = std::wstring(1, ch);
        n.style = FontStyleKind::Upright;
        n.isOperator = (ch == L'+' || ch == L'-' || ch == L'=' || ch == L'<' || ch == L'>');
        return n;
    }
};

// ---- DirectWrite / Direct2D Math Typesetter ----

ComPtr<IDWriteTextLayout> makeMathText(App& app, const std::wstring& text, float fontSize,
                                       FontStyleKind style, float* outW, float* outAscent, float* outDescent) {
    ComPtr<IDWriteTextFormat> fmt;
    const wchar_t* family = (style == FontStyleKind::Text) ? L"Segoe UI"
                          : (style == FontStyleKind::Mono) ? L"Consolas" : L"Cambria Math";
    DWRITE_FONT_WEIGHT weight = (style == FontStyleKind::Bold || style == FontStyleKind::BoldItalic)
                              ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    DWRITE_FONT_STYLE fstyle = (style == FontStyleKind::MathItalic || style == FontStyleKind::BoldItalic)
                             ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
    app.dwrite->CreateTextFormat(family, nullptr, weight, fstyle, DWRITE_FONT_STRETCH_NORMAL,
                                 fontSize, L"", fmt.put());
    IDWriteTextFormat* useFmt = fmt ? fmt.get() : app.fmtBody.get();
    ComPtr<IDWriteTextLayout> tl;
    if (text.empty() || !useFmt) {
        *outW = 0.f; *outAscent = fontSize * 0.78f; *outDescent = fontSize * 0.24f;
        return tl;
    }
    if (SUCCEEDED(app.dwrite->CreateTextLayout(text.data(), (UINT32)text.size(), useFmt,
                                               10000.f, 1000.f, tl.put()))) {
        tl->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TEXT_METRICS m = {};
        DWRITE_LINE_METRICS lm = {};
        UINT32 lc = 0;
        tl->GetMetrics(&m);
        tl->GetLineMetrics(&lm, 1, &lc);
        *outW = m.widthIncludingTrailingWhitespace;
        *outAscent = lc > 0 && lm.baseline > 0.f ? lm.baseline : fontSize * 0.78f;
        *outDescent = std::max(fontSize * 0.22f, m.height - *outAscent);
    } else {
        *outW = 0.f; *outAscent = fontSize * 0.78f; *outDescent = fontSize * 0.24f;
    }
    return tl;
}

std::shared_ptr<MathBox> typeset(App& app, const AstNode& node, float fontSize, bool display);

float mathAxis(float fontSize) { return fontSize * 0.30f; }

void addDelimPoly(MathBox& box, const std::wstring& delim, float x, float topY, float h, float w, float strokeW) {
    if (delim.empty() || delim == L".") return;
    const float botY = topY + h;
    const float midY = (topY + botY) * 0.5f;
    if (delim == L"(") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        const int segs = 12;
        for (int i = 0; i <= segs; ++i) {
            float t = (float)i / (float)segs;
            float u = (t - 0.5f) * 2.f; // -1..1
            float px = x + w * 0.18f + (w * 0.68f) * (u * u);
            float py = topY + t * h;
            p.pts.push_back({px, py});
        }
        box.polys.push_back(std::move(p));
    } else if (delim == L")") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        const int segs = 12;
        for (int i = 0; i <= segs; ++i) {
            float t = (float)i / (float)segs;
            float u = (t - 0.5f) * 2.f;
            float px = x + w * 0.82f - (w * 0.68f) * (u * u);
            float py = topY + t * h;
            p.pts.push_back({px, py});
        }
        box.polys.push_back(std::move(p));
    } else if (delim == L"[") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        p.pts = {{x + w * 0.85f, topY}, {x + w * 0.25f, topY}, {x + w * 0.25f, botY}, {x + w * 0.85f, botY}};
        box.polys.push_back(std::move(p));
    } else if (delim == L"]") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        p.pts = {{x + w * 0.15f, topY}, {x + w * 0.75f, topY}, {x + w * 0.75f, botY}, {x + w * 0.15f, botY}};
        box.polys.push_back(std::move(p));
    } else if (delim == L"{") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        float xr = x + w * 0.85f, xm = x + w * 0.48f, xl = x + w * 0.12f;
        p.pts = {{xr, topY}, {xm, topY + 3.f}, {xm, midY - 3.f}, {xl, midY},
                 {xm, midY + 3.f}, {xm, botY - 3.f}, {xr, botY}};
        box.polys.push_back(std::move(p));
    } else if (delim == L"}") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        float xl = x + w * 0.15f, xm = x + w * 0.52f, xr = x + w * 0.88f;
        p.pts = {{xl, topY}, {xm, topY + 3.f}, {xm, midY - 3.f}, {xr, midY},
                 {xm, midY + 3.f}, {xm, botY - 3.f}, {xl, botY}};
        box.polys.push_back(std::move(p));
    } else if (delim == L"|") {
        box.lines.push_back({x + w * 0.5f, topY, x + w * 0.5f, botY, strokeW});
    } else if (delim == L"\u2016") {
        box.lines.push_back({x + w * 0.32f, topY, x + w * 0.32f, botY, strokeW});
        box.lines.push_back({x + w * 0.68f, topY, x + w * 0.68f, botY, strokeW});
    } else if (delim == L"\u27E8") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        p.pts = {{x + w * 0.85f, topY}, {x + w * 0.18f, midY}, {x + w * 0.85f, botY}};
        box.polys.push_back(std::move(p));
    } else if (delim == L"\u27E9") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        p.pts = {{x + w * 0.15f, topY}, {x + w * 0.82f, midY}, {x + w * 0.15f, botY}};
        box.polys.push_back(std::move(p));
    } else if (delim == L"\u230A") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        p.pts = {{x + w * 0.25f, topY}, {x + w * 0.25f, botY}, {x + w * 0.85f, botY}};
        box.polys.push_back(std::move(p));
    } else if (delim == L"\u230B") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        p.pts = {{x + w * 0.75f, topY}, {x + w * 0.75f, botY}, {x + w * 0.15f, botY}};
        box.polys.push_back(std::move(p));
    } else if (delim == L"\u2308") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        p.pts = {{x + w * 0.85f, topY}, {x + w * 0.25f, topY}, {x + w * 0.25f, botY}};
        box.polys.push_back(std::move(p));
    } else if (delim == L"\u2309") {
        MathBox::PolyItem p;
        p.thickness = strokeW;
        p.pts = {{x + w * 0.15f, topY}, {x + w * 0.75f, topY}, {x + w * 0.75f, botY}};
        box.polys.push_back(std::move(p));
    } else {
        box.lines.push_back({x + w * 0.5f, topY, x + w * 0.5f, botY, strokeW});
    }
}

float delimWidth(const std::wstring& d, float h, float fontSize) {
    if (d.empty() || d == L".") return 0.f;
    if (d == L"|") return std::max(5.f, fontSize * 0.30f);
    if (d == L"\u2016") return std::max(8.f, fontSize * 0.45f);
    return std::clamp(h * 0.16f, fontSize * 0.36f, fontSize * 0.78f);
}

std::shared_ptr<MathBox> typesetRow(App& app, const std::vector<AstNode>& nodes, float fontSize, bool display) {
    auto box = std::make_shared<MathBox>();
    float x = 0.f;
    float maxAsc = fontSize * 0.70f;
    float maxDesc = fontSize * 0.22f;
    bool prevWasOpOrOpen = true;

    struct Placed { std::shared_ptr<MathBox> b; float x; };
    std::vector<Placed> placed;
    placed.reserve(nodes.size());

    for (size_t i = 0; i < nodes.size(); ++i) {
        const AstNode& n = nodes[i];
        if (n.kind == AstNode::Space) {
            x = std::max(0.f, x + n.spaceEm * fontSize);
            prevWasOpOrOpen = true;
            continue;
        }
        bool isOp = n.isOperator;
        bool isOpen = (n.kind == AstNode::Symbol &&
                       (n.text == L"(" || n.text == L"[" || n.text == L"{" ||
                        n.text == L"," || n.text == L";" || n.text == L":"));
        bool isComma = (n.kind == AstNode::Symbol && (n.text == L"," || n.text == L";"));
        bool unary = isOp && prevWasOpOrOpen && (n.text == L"+" || n.text == L"\u2212");

        float padL = (isOp && !unary) ? fontSize * 0.20f : 0.f;
        float padR = (isOp && !unary) ? fontSize * 0.20f : (isComma ? fontSize * 0.18f : 0.f);

        auto child = typeset(app, n, fontSize, display);
        if (!child) continue;
        if (child->w == 0.f && child->texts.empty() && child->lines.empty() &&
            child->polys.empty() && child->children.empty())
            continue;

        x += padL;
        placed.push_back({child, x});
        x += child->w + padR;
        maxAsc = std::max(maxAsc, child->ascent);
        maxDesc = std::max(maxDesc, child->descent);
        prevWasOpOrOpen = isOp || isOpen;
    }

    box->w = x;
    box->ascent = maxAsc;
    box->descent = maxDesc;
    for (auto& p : placed) {
        box->children.push_back({p.x, maxAsc - p.b->ascent, std::move(p.b)});
    }
    return box;
}

std::shared_ptr<MathBox> typeset(App& app, const AstNode& node, float fontSize, bool display) {
    auto box = std::make_shared<MathBox>();

    switch (node.kind) {
    case AstNode::Row:
        return typesetRow(app, node.children, fontSize, display);

    case AstNode::Space:
        box->w = std::max(0.f, node.spaceEm * fontSize);
        box->ascent = fontSize * 0.70f;
        box->descent = fontSize * 0.22f;
        return box;

    case AstNode::Symbol:
    case AstNode::TextRun: {
        float w = 0.f, asc = 0.f, desc = 0.f;
        auto tl = makeMathText(app, node.text, fontSize, node.style, &w, &asc, &desc);
        box->w = w;
        box->ascent = asc;
        box->descent = desc;
        if (tl) box->texts.push_back({0.f, 0.f, std::move(tl)});
        return box;
    }

    case AstNode::Frac: {
        const float subSize = std::max(9.f, fontSize * (display ? 0.84f : 0.72f));
        auto nb = node.num ? typeset(app, *node.num, subSize, false) : std::make_shared<MathBox>();
        auto db = node.den ? typeset(app, *node.den, subSize, false) : std::make_shared<MathBox>();
        const float padX = fontSize * 0.14f;
        const float gapY = fontSize * (display ? 0.14f : 0.09f);
        const float barW = std::max(nb->w, db->w) + padX * 2.f;
        const float axis = mathAxis(fontSize);
        const float numH = nb->ascent + nb->descent;
        const float denH = db->ascent + db->descent;
        const float topAsc = numH + gapY + axis;
        const float botDesc = std::max(0.f, denH + gapY - axis);

        box->w = barW;
        box->ascent = topAsc;
        box->descent = botDesc;
        box->children.push_back({(barW - nb->w) * 0.5f, 0.f, nb});
        if (node.hasBar) {
            float barY = numH + gapY * 0.5f;
            box->lines.push_back({0.f, barY, barW, barY, std::max(0.9f, fontSize * 0.055f)});
        }
        box->children.push_back({(barW - db->w) * 0.5f, numH + gapY, db});
        return box;
    }

    case AstNode::Sqrt: {
        auto baseB = node.base ? typeset(app, *node.base, fontSize, display) : std::make_shared<MathBox>();
        std::shared_ptr<MathBox> idxB;
        if (node.sup) idxB = typeset(app, *node.sup, std::max(8.5f, fontSize * 0.55f), false);

        const float padTop = fontSize * 0.16f;
        const float padRight = fontSize * 0.10f;
        const float radW = std::max(8.f, fontSize * 0.52f);
        const float stroke = std::max(1.0f, fontSize * 0.06f);
        const float contentH = baseB->ascent + baseB->descent;
        const float totalH = contentH + padTop + fontSize * 0.06f;

        float idxShift = 0.f;
        if (idxB && idxB->w > radW * 0.55f) idxShift = idxB->w - radW * 0.55f;

        box->w = idxShift + radW + baseB->w + padRight;
        box->ascent = baseB->ascent + padTop;
        box->descent = baseB->descent + fontSize * 0.06f;

        const float rx = idxShift;
        const float barY = stroke * 0.8f;
        const float botY = totalH - stroke * 0.5f;
        const float midY = totalH * 0.58f;
        MathBox::PolyItem rad;
        rad.thickness = stroke;
        rad.pts = {
            {rx + radW * 0.08f, midY},
            {rx + radW * 0.25f, midY - fontSize * 0.06f},
            {rx + radW * 0.52f, botY},
            {rx + radW * 0.92f, barY},
            {box->w, barY},
        };
        box->polys.push_back(std::move(rad));

        if (idxB) {
            float ix = std::max(0.f, rx + radW * 0.35f - idxB->w);
            float iy = std::max(0.f, midY - (idxB->ascent + idxB->descent) - fontSize * 0.08f);
            box->children.push_back({ix, iy, idxB});
        }
        box->children.push_back({rx + radW, padTop, baseB});
        return box;
    }

    case AstNode::Scripts: {
        auto baseB = node.base ? typeset(app, *node.base, fontSize, display) : std::make_shared<MathBox>();
        const float scSize = std::max(8.5f, fontSize * 0.68f);
        std::shared_ptr<MathBox> subB = node.sub ? typeset(app, *node.sub, scSize, false) : nullptr;
        std::shared_ptr<MathBox> supB = node.sup ? typeset(app, *node.sup, scSize, false) : nullptr;

        float subRaise = fontSize * 0.28f;
        float supRaise = std::max(baseB->ascent * 0.58f, fontSize * 0.42f);
        float scW = 0.f;
        if (subB) scW = std::max(scW, subB->w);
        if (supB) scW = std::max(scW, supB->w);

        float topAsc = baseB->ascent;
        float botDesc = baseB->descent;
        if (supB) topAsc = std::max(topAsc, supRaise + supB->ascent);
        if (subB) botDesc = std::max(botDesc, subRaise + subB->descent);

        box->w = baseB->w + (scW > 0.f ? scW + fontSize * 0.05f : 0.f);
        box->ascent = topAsc;
        box->descent = botDesc;
        box->children.push_back({0.f, topAsc - baseB->ascent, baseB});
        if (supB) box->children.push_back({baseB->w + fontSize * 0.03f, topAsc - supRaise - supB->ascent, supB});
        if (subB) box->children.push_back({baseB->w + fontSize * 0.03f, topAsc + subRaise - subB->ascent, subB});
        return box;
    }

    case AstNode::BigOp: {
        const bool isWord = node.text.size() > 1 && isAsciiLetter(node.text[0]);
        const float opSize = isWord ? fontSize : fontSize * (display ? 1.42f : 1.12f);
        float ow = 0.f, oAsc = 0.f, oDesc = 0.f;
        auto otl = makeMathText(app, node.text, opSize, FontStyleKind::Upright, &ow, &oAsc, &oDesc);
        auto opB = std::make_shared<MathBox>();
        opB->w = ow; opB->ascent = oAsc; opB->descent = oDesc;
        if (otl) opB->texts.push_back({0.f, 0.f, std::move(otl)});

        const float scSize = std::max(8.5f, fontSize * 0.66f);
        std::shared_ptr<MathBox> subB = node.sub ? typeset(app, *node.sub, scSize, false) : nullptr;
        std::shared_ptr<MathBox> supB = node.sup ? typeset(app, *node.sup, scSize, false) : nullptr;
        const bool stack = !node.nolimits && node.stackLimits && (display || isWord);

        if (stack && (subB || supB)) {
            float maxW = opB->w;
            if (subB) maxW = std::max(maxW, subB->w);
            if (supB) maxW = std::max(maxW, supB->w);
            const float gap = fontSize * 0.08f;
            float supH = supB ? (supB->ascent + supB->descent + gap) : 0.f;
            float subH = subB ? (subB->ascent + subB->descent + gap) : 0.f;

            box->w = maxW + fontSize * 0.12f;
            box->ascent = opB->ascent + supH;
            box->descent = opB->descent + subH;
            if (supB) box->children.push_back({(box->w - supB->w) * 0.5f, 0.f, supB});
            box->children.push_back({(box->w - opB->w) * 0.5f, supH, opB});
            if (subB) box->children.push_back({(box->w - subB->w) * 0.5f, supH + opB->ascent + opB->descent + gap, subB});
        } else if (subB || supB) {
            float subRaise = opB->descent * 0.55f + fontSize * 0.14f;
            float supRaise = opB->ascent * 0.65f;
            float scW = 0.f;
            if (subB) scW = std::max(scW, subB->w);
            if (supB) scW = std::max(scW, supB->w);
            float topAsc = opB->ascent;
            float botDesc = opB->descent;
            if (supB) topAsc = std::max(topAsc, supRaise + supB->ascent);
            if (subB) botDesc = std::max(botDesc, subRaise + subB->descent);

            box->w = opB->w + scW + fontSize * 0.08f;
            box->ascent = topAsc;
            box->descent = botDesc;
            box->children.push_back({0.f, topAsc - opB->ascent, opB});
            if (supB) box->children.push_back({opB->w + fontSize * 0.04f, topAsc - supRaise - supB->ascent, supB});
            if (subB) box->children.push_back({opB->w + fontSize * 0.04f, topAsc + subRaise - subB->ascent, subB});
        } else {
            box = opB;
        }
        return box;
    }

    case AstNode::Accent: {
        auto baseB = node.base ? typeset(app, *node.base, fontSize, display) : std::make_shared<MathBox>();
        const float w = std::max(baseB->w, fontSize * 0.35f);
        const float stroke = std::max(1.f, fontSize * 0.055f);
        const float gap = fontSize * 0.10f;
        const float markH = fontSize * 0.24f;
        const float bx = (w - baseB->w) * 0.5f;

        if (node.isUnder) {
            box->w = w;
            box->ascent = baseB->ascent;
            box->descent = baseB->descent + gap + markH;
            box->children.push_back({bx, 0.f, baseB});
            float ly = baseB->ascent + baseB->descent + gap * 0.7f;
            box->lines.push_back({0.f, ly, w, ly, stroke});
        } else {
            box->w = w;
            box->ascent = baseB->ascent + gap + markH;
            box->descent = baseB->descent;
            box->children.push_back({bx, gap + markH, baseB});
            float my = markH * 0.55f;
            if (node.text == L"bar" || node.text == L"overline" || node.text == L"overbrace") {
                box->lines.push_back({0.f, my, w, my, stroke});
            } else if (node.text == L"hat" || node.text == L"widehat") {
                MathBox::PolyItem p;
                p.thickness = stroke;
                p.pts = {{w * 0.10f, my + markH * 0.35f}, {w * 0.50f, my - markH * 0.35f}, {w * 0.90f, my + markH * 0.35f}};
                box->polys.push_back(std::move(p));
            } else if (node.text == L"vec") {
                box->lines.push_back({w * 0.08f, my, w * 0.92f, my, stroke});
                MathBox::PolyItem p;
                p.thickness = stroke;
                p.pts = {{w * 0.68f, my - markH * 0.34f}, {w * 0.92f, my}, {w * 0.68f, my + markH * 0.34f}};
                box->polys.push_back(std::move(p));
            } else if (node.text == L"tilde" || node.text == L"widetilde") {
                MathBox::PolyItem p;
                p.thickness = stroke;
                p.pts = {{w * 0.08f, my + markH * 0.18f}, {w * 0.34f, my - markH * 0.20f},
                         {w * 0.66f, my + markH * 0.20f}, {w * 0.92f, my - markH * 0.18f}};
                box->polys.push_back(std::move(p));
            } else if (node.text == L"dot" || node.text == L"ddot") {
                float r = std::max(1.2f, fontSize * 0.06f);
                auto dotAt = [&](float cx) {
                    MathBox::PolyItem d;
                    d.fill = true; d.closed = true;
                    d.pts = {{cx - r, my}, {cx, my - r}, {cx + r, my}, {cx, my + r}};
                    box->polys.push_back(std::move(d));
                };
                if (node.text == L"dot") dotAt(w * 0.5f);
                else { dotAt(w * 0.34f); dotAt(w * 0.66f); }
            }
        }
        return box;
    }

    case AstNode::OverUnder: {
        auto baseB = node.base ? typeset(app, *node.base, fontSize, display) : std::make_shared<MathBox>();
        auto topB = node.num ? typeset(app, *node.num, std::max(8.5f, fontSize * 0.65f), false) : std::make_shared<MathBox>();
        const float w = std::max(baseB->w, topB->w);
        const float gap = fontSize * 0.08f;
        const float topH = topB->ascent + topB->descent;
        const float baseH = baseB->ascent + baseB->descent;
        box->w = w;
        if (node.isUnder) {
            box->ascent = baseB->ascent;
            box->descent = baseB->descent + gap + topH;
            box->children.push_back({(w - baseB->w) * 0.5f, 0.f, baseB});
            box->children.push_back({(w - topB->w) * 0.5f, baseH + gap, topB});
        } else {
            box->ascent = baseB->ascent + gap + topH;
            box->descent = baseB->descent;
            box->children.push_back({(w - topB->w) * 0.5f, 0.f, topB});
            box->children.push_back({(w - baseB->w) * 0.5f, topH + gap, baseB});
        }
        return box;
    }

    case AstNode::Delimited: {
        auto baseB = node.base ? typeset(app, *node.base, fontSize, display) : std::make_shared<MathBox>();
        const float h = std::max(fontSize * 1.05f, baseB->ascent + baseB->descent);
        const float lw = delimWidth(node.leftDelim, h, fontSize);
        const float rw = delimWidth(node.rightDelim, h, fontSize);
        const float pad = fontSize * 0.08f;
        const float stroke = std::max(1.0f, fontSize * 0.058f);
        box->w = lw + pad + baseB->w + pad + rw;
        box->ascent = baseB->ascent;
        box->descent = baseB->descent;
        const float topY = baseB->ascent - h * 0.5f - (baseB->ascent - baseB->descent) * 0.5f;
        (void)topY;
        addDelimPoly(*box, node.leftDelim, 0.f, 0.f, h, lw, stroke);
        box->children.push_back({lw + pad, 0.f, baseB});
        addDelimPoly(*box, node.rightDelim, lw + pad + baseB->w + pad, 0.f, h, rw, stroke);
        return box;
    }

    case AstNode::Matrix: {
        const size_t nrows = node.rows.size();
        size_t ncols = 0;
        for (const auto& r : node.rows) ncols = std::max(ncols, r.size());
        if (!nrows || !ncols) {
            box->ascent = fontSize * 0.7f;
            box->descent = fontSize * 0.25f;
            return box;
        }
        const float cellSize = (node.envName == L"smallmatrix") ? std::max(9.f, fontSize * 0.72f) : fontSize * 0.92f;
        std::vector<std::vector<std::shared_ptr<MathBox>>> grid(nrows);
        std::vector<float> colW(ncols, 0.f), rowAsc(nrows, cellSize * 0.7f), rowDesc(nrows, cellSize * 0.25f);
        for (size_t r = 0; r < nrows; ++r) {
            grid[r].resize(ncols);
            for (size_t c = 0; c < node.rows[r].size(); ++c) {
                auto cb = typeset(app, node.rows[r][c], cellSize, false);
                colW[c] = std::max(colW[c], cb->w);
                rowAsc[r] = std::max(rowAsc[r], cb->ascent);
                rowDesc[r] = std::max(rowDesc[r], cb->descent);
                grid[r][c] = std::move(cb);
            }
        }
        const float colGap = fontSize * 0.65f;
        const float rowGap = fontSize * 0.30f;
        float innerW = 0.f;
        for (size_t c = 0; c < ncols; ++c) {
            if (c) innerW += colGap;
            innerW += colW[c];
        }
        float innerH = 0.f;
        for (size_t r = 0; r < nrows; ++r) {
            if (r) innerH += rowGap;
            innerH += rowAsc[r] + rowDesc[r];
        }

        const float lw = delimWidth(node.leftDelim, innerH + fontSize * 0.2f, fontSize);
        const float rw = delimWidth(node.rightDelim, innerH + fontSize * 0.2f, fontSize);
        const float padL = lw > 0.f ? fontSize * 0.16f : 0.f;
        const float padR = rw > 0.f ? fontSize * 0.16f : 0.f;
        const float stroke = std::max(1.0f, fontSize * 0.06f);
        const float totalH = innerH + fontSize * 0.16f;
        const float axis = mathAxis(fontSize);

        box->w = lw + padL + innerW + padR + rw;
        box->ascent = totalH * 0.5f + axis;
        box->descent = std::max(0.f, totalH * 0.5f - axis);
        addDelimPoly(*box, node.leftDelim, 0.f, 0.f, totalH, lw, stroke);
        addDelimPoly(*box, node.rightDelim, lw + padL + innerW + padR, 0.f, totalH, rw, stroke);

        float ry = fontSize * 0.08f;
        const bool alignLeft = (node.envName == L"cases" || node.envName == L"aligned" ||
                                node.envName == L"align" || node.envName == L"align*");
        for (size_t r = 0; r < nrows; ++r) {
            float cx = lw + padL;
            for (size_t c = 0; c < ncols; ++c) {
                if (grid[r][c]) {
                    float offX = alignLeft ? 0.f : (colW[c] - grid[r][c]->w) * 0.5f;
                    box->children.push_back({cx + offX, ry + rowAsc[r] - grid[r][c]->ascent, grid[r][c]});
                }
                cx += colW[c] + colGap;
            }
            ry += rowAsc[r] + rowDesc[r] + rowGap;
        }
        return box;
    }
    }
    return box;
}

void drawMathBoxInternal(App& app, const MathBox& box, float x, float y, float scale) {
    auto brushFor = [&](MathBox::Color c) -> ID2D1Brush* {
        return c == MathBox::Color::Muted ? app.brMuted.get() : app.brText.get();
    };
    D2D1_MATRIX_3X2_F prev;
    app.rt->GetTransform(&prev);
    if (scale != 1.f) {
        D2D1_MATRIX_3X2_F scaled = D2D1::Matrix3x2F::Scale(scale, scale, {0.f, 0.f}) *
                                   D2D1::Matrix3x2F::Translation(x, y) * prev;
        app.rt->SetTransform(scaled);
        x = 0.f;
        y = 0.f;
    }

    for (const auto& t : box.texts) {
        if (t.tl) app.rt->DrawTextLayout({x + t.x, y + t.y}, t.tl.get(), brushFor(t.color));
    }
    for (const auto& l : box.lines) {
        app.rt->DrawLine({x + l.x1, y + l.y1}, {x + l.x2, y + l.y2}, brushFor(l.color), l.thickness);
    }
    for (const auto& p : box.polys) {
        if (p.pts.size() < 2) continue;
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(app.d2d->CreatePathGeometry(path.put())) &&
            SUCCEEDED(path->Open(sink.put()))) {
            sink->BeginFigure({x + p.pts[0].x, y + p.pts[0].y},
                              p.fill ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
            for (size_t i = 1; i < p.pts.size(); ++i)
                sink->AddLine({x + p.pts[i].x, y + p.pts[i].y});
            sink->EndFigure(p.closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
            sink->Close();
            if (p.fill) app.rt->FillGeometry(path.get(), brushFor(p.color));
            else app.rt->DrawGeometry(path.get(), brushFor(p.color), p.thickness);
        }
    }
    for (const auto& c : box.children) {
        if (c.box) drawMathBoxInternal(app, *c.box, x + c.x, y + c.y, 1.f);
    }
    if (scale != 1.f) app.rt->SetTransform(prev);
}

class MathInlineObject final : public IDWriteInlineObject {
public:
    MathInlineObject(App* app, std::shared_ptr<MathBox> box) : app_(app), box_(std::move(box)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteInlineObject)) {
            *ppvObject = static_cast<IDWriteInlineObject*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Draw(void*, IDWriteTextRenderer*, FLOAT originX, FLOAT originY,
                                   BOOL, BOOL, IUnknown*) override {
        if (app_ && app_->rt && box_) drawMathBox(*app_, *box_, originX, originY, 1.f);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetMetrics(DWRITE_INLINE_OBJECT_METRICS* metrics) override {
        if (!metrics) return E_POINTER;
        metrics->width = box_ ? box_->w : 0.f;
        metrics->height = box_ ? (box_->ascent + box_->descent) : 0.f;
        metrics->baseline = box_ ? box_->ascent : 0.f;
        metrics->supportsSideways = FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetOverhangMetrics(DWRITE_OVERHANG_METRICS* overhangs) override {
        if (!overhangs) return E_POINTER;
        *overhangs = {0.f, 0.f, 0.f, 0.f};
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetBreakConditions(DWRITE_BREAK_CONDITION* before,
                                                 DWRITE_BREAK_CONDITION* after) override {
        if (before) *before = DWRITE_BREAK_CONDITION_CAN_BREAK;
        if (after) *after = DWRITE_BREAK_CONDITION_CAN_BREAK;
        return S_OK;
    }

private:
    LONG ref_ = 1;
    App* app_ = nullptr;
    std::shared_ptr<MathBox> box_;
};

}  // namespace

std::shared_ptr<MathBox> layoutMath(App& app, const std::wstring& tex, float fontSize, bool display) {
    Parser parser(tex);
    AstNode root = parser.parseAll();
    return typeset(app, root, fontSize, display);
}

void drawMathBox(App& app, const MathBox& box, float x, float y, float scale) {
    if (!app.rt || !app.brText) return;
    drawMathBoxInternal(app, box, x, y, scale);
}

ComPtr<IDWriteInlineObject> makeInlineMathObject(App& app, const std::wstring& tex, float fontSize,
                                                 float* outHeight) {
    auto box = layoutMath(app, tex, fontSize, false);
    if (outHeight) *outHeight = box ? (box->ascent + box->descent) : 0.f;
    return ComPtr<IDWriteInlineObject>(new MathInlineObject(&app, std::move(box)));
}
