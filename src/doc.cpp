#include "doc.h"
#include <md4c.h>
extern "C" {
#include <entity.h>
}
#include <algorithm>
#include <string_view>

namespace {

void appendCodepoint(std::wstring& out, unsigned cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp <= 0xFFFF) {
        out.push_back((wchar_t)cp);
    } else {
        cp -= 0x10000;
        out.push_back((wchar_t)(0xD800 | (cp >> 10)));
        out.push_back((wchar_t)(0xDC00 | (cp & 0x3FF)));
    }
}

void appendEntity(std::wstring& out, const char* s, size_t n) {
    if (n >= 4 && s[0] == '&' && s[1] == '#' && s[n - 1] == ';') {
        unsigned cp = 0;
        bool hex = (s[2] == 'x' || s[2] == 'X');
        size_t i = hex ? 3 : 2;
        if (i < n - 1) {
            bool valid = true;
            for (; i < n - 1; ++i) {
                unsigned d = 0;
                char ch = s[i];
                if (ch >= '0' && ch <= '9') d = (unsigned)(ch - '0');
                else if (hex && ch >= 'a' && ch <= 'f') d = 10u + (unsigned)(ch - 'a');
                else if (hex && ch >= 'A' && ch <= 'F') d = 10u + (unsigned)(ch - 'A');
                else { valid = false; break; }
                cp = cp * (hex ? 16u : 10u) + d;
                if (cp > 0x10FFFF) cp = 0x110000;
            }
            if (valid) {
                appendCodepoint(out, cp);
                return;
            }
        }
    } else if (n >= 3 && s[0] == '&' && s[n - 1] == ';') {
        if (const ENTITY* ent = entity_lookup(s, n)) {
            appendCodepoint(out, ent->codepoints[0]);
            if (ent->codepoints[1]) appendCodepoint(out, ent->codepoints[1]);
            return;
        }
    }
    out += widen(s, n);
}

std::wstring decodeAttribute(const MD_ATTRIBUTE& attr) {
    if (!attr.text || !attr.size) return {};
    if (!attr.substr_types || !attr.substr_offsets) return widen(attr.text, attr.size);
    std::wstring out;
    for (int i = 0; attr.substr_offsets[i] < attr.size; ++i) {
        MD_OFFSET beg = attr.substr_offsets[i];
        MD_OFFSET end = attr.substr_offsets[i + 1];
        if (end <= beg || end > attr.size) continue;
        const char* p = attr.text + beg;
        size_t len = (size_t)(end - beg);
        switch (attr.substr_types[i]) {
        case MD_TEXT_NULLCHAR:
            out.push_back(0xFFFD);
            break;
        case MD_TEXT_ENTITY:
            appendEntity(out, p, len);
            break;
        default:
            out += widen(p, len);
            break;
        }
    }
    return out;
}

bool emptyParagraphTag(std::string_view line) {
    const size_t first = line.find_first_not_of(" \t");
    if (first == std::string_view::npos) return false;
    const size_t last = line.find_last_not_of(" \t\r\n");
    if (last == std::string_view::npos || last < first) return false;
    line = line.substr(first, last - first + 1);
    if (line.size() < 4 || line.front() != '<' || line.back() != '>' ||
        (line[1] != 'b' && line[1] != 'B') || (line[2] != 'r' && line[2] != 'R')) return false;
    line = line.substr(3, line.size() - 4);
    if (!line.empty() && line.back() == '/') line.remove_suffix(1);
    return line.find_first_not_of(" \t") == std::string_view::npos;
}

struct Ctx {
    Doc* doc = nullptr;
    size_t cur = (size_t)-1;      // block index that receives text
    int quote = 0;
    int list = 0;
    std::vector<bool> orderedStack;
    std::vector<int> nextNumberStack;
    bool bold = false, italic = false, code = false, strike = false;
    int inMath = 0; // 1 inline $, 2 display $$
    std::wstring mathBuf;
    int inImage = 0;
    bool imageStarted = false;
    int link = -1;
    std::wstring imgSrc, imgAlt;
    std::vector<MD_SIZE> lineStarts{0};
    int firstLine = -1, lastLine = -1;
    const char* utf8 = nullptr;
    size_t utf8Size = 0;
    std::vector<UINT32> sourceOffsets;
    std::vector<SourceStyle>* styles = nullptr;

    // table
    bool inCell = false;
    bool rowHeader = false;
    std::vector<Run> cell;
    std::vector<std::vector<Run>> row;
    std::vector<std::vector<std::vector<Run>>> rows;
    int headerRows = 0;
};

Block& pushBlock(Ctx& c, BKind k) {
    // A list item can start with a heading, code block, or nested list.
    // In that case its placeholder has no text or layout of its own.
    if (c.cur < c.doc->blocks.size()) {
        const Block& current = c.doc->blocks[c.cur];
        if ((current.kind == BKind::Bullet || current.kind == BKind::Ordered) &&
            current.firstLine < 0)
            c.doc->blocks.pop_back();
    }
    Block b;
    b.kind = k;
    b.firstLine = c.firstLine;
    b.lastLine = c.lastLine;
    b.listDepth = c.list > 0 ? c.list - 1 : 0;
    b.quoteDepth = c.quote;
    c.doc->blocks.push_back(std::move(b));
    c.cur = c.doc->blocks.size() - 1;
    return c.doc->blocks.back();
}

void addText(Ctx& c, const wchar_t* s, size_t n) {
    if (!n) return;
    if (c.inImage) { c.imgAlt.append(s, n); return; }
    if (c.cur >= c.doc->blocks.size()) return;
    Block& b = c.doc->blocks[c.cur];
    if (b.kind == BKind::Code) { b.code.append(s, n); return; }
    auto& runs = c.inCell ? c.cell : b.runs;
    if (!runs.empty()) {
        Run& last = runs.back();
        if (last.bold == c.bold && last.italic == c.italic && last.code == c.code &&
            last.strike == c.strike && last.link == c.link) {
            last.text.append(s, n);
            return;
        }
    }
    Run r;
    r.text.assign(s, n);
    r.bold = c.bold; r.italic = c.italic; r.code = c.code;
    r.strike = c.strike; r.link = c.link;
    runs.push_back(std::move(r));
}

Block* curBlock(Ctx& c) {
    return c.cur < c.doc->blocks.size() ? &c.doc->blocks[c.cur] : nullptr;
}

void finishBlock(Ctx& c) {
    if (Block* b = curBlock(c); b && b->firstLine < 0) c.doc->blocks.pop_back();
    c.cur = (size_t)-1;
}

int lineAt(const Ctx& c, MD_SIZE offset) {
    return (int)(std::upper_bound(c.lineStarts.begin(), c.lineStarts.end(), offset) -
                 c.lineStarts.begin()) - 1;
}

void onLeafRange(MD_SIZE begin, MD_SIZE end, void* userdata) {
    auto& c = *static_cast<Ctx*>(userdata);
    c.firstLine = lineAt(c, begin);
    c.lastLine = lineAt(c, end);
}

void setListRange(Block& block, const Ctx& c) {
    if (block.firstLine < 0) {
        block.firstLine = c.firstLine;
        block.lastLine = c.lastLine;
    }
}

void advanceInlineLine(Ctx& c, MD_SIZE offset) {
    Block* block = curBlock(c);
    if (!block || c.inCell) return;
    const bool list = block->kind == BKind::Bullet || block->kind == BKind::Ordered;
    if (list) setListRange(*block, c);
    if (!list && block->kind != BKind::Para && block->kind != BKind::Image) return;
    if (block->lastLine <= block->firstLine || offset < c.lineStarts[(size_t)block->firstLine + 1]) return;

    Block next;
    next.kind = list ? block->kind : BKind::Para;
    next.firstLine = std::min(lineAt(c, offset), block->lastLine);
    next.lastLine = block->lastLine;
    next.listDepth = block->listDepth;
    next.quoteDepth = block->quoteDepth;
    next.number = block->number;
    next.task = block->task;
    next.continuation = list;
    block->lastLine = block->firstLine;
    c.cur = c.doc->blocks.size();
    c.doc->blocks.push_back(std::move(next));
}

int onEnterBlock(MD_BLOCKTYPE t, void* d, void* ud) {
    Ctx& c = *(Ctx*)ud;
    switch (t) {
    case MD_BLOCK_DOC:
        break;
    case MD_BLOCK_QUOTE:
        c.quote++;
        break;
    case MD_BLOCK_UL:
        c.list++;
        c.orderedStack.push_back(false);
        c.nextNumberStack.push_back(0);
        break;
    case MD_BLOCK_OL: {
        auto* ol = (MD_BLOCK_OL_DETAIL*)d;
        c.list++;
        c.orderedStack.push_back(true);
        c.nextNumberStack.push_back(ol ? (int)ol->start : 1);
        break;
    }
    case MD_BLOCK_LI: {
        c.firstLine = c.lastLine = -1;
        bool ord = !c.orderedStack.empty() && c.orderedStack.back();
        Block& b = pushBlock(c, ord ? BKind::Ordered : BKind::Bullet);
        if (ord && !c.nextNumberStack.empty()) b.number = c.nextNumberStack.back()++;
        auto* li = (MD_BLOCK_LI_DETAIL*)d;
        if (li && li->is_task) {
            b.task = true;
            b.checked = (li->task_mark == 'x' || li->task_mark == 'X');
        }
        break;
    }
    case MD_BLOCK_H: {
        auto* h = (MD_BLOCK_H_DETAIL*)d;
        Block& b = pushBlock(c, BKind::Heading);
        b.level = h ? (int)h->level : 1;
        break;
    }
    case MD_BLOCK_P:
        if (c.cur != (size_t)-1) {
            Block& b = c.doc->blocks[c.cur];
            if ((b.kind == BKind::Bullet || b.kind == BKind::Ordered) && b.firstLine < 0) {
                setListRange(b, c);
                break;
            }
        }
        pushBlock(c, BKind::Para);
        break;
    case MD_BLOCK_CODE: {
        auto* cd = (MD_BLOCK_CODE_DETAIL*)d;
        Block& b = pushBlock(c, BKind::Code);
        b.fenced = cd && cd->fence_char;
        if (cd && cd->lang.text) b.lang = widen(cd->lang.text, cd->lang.size);
        break;
    }
    case MD_BLOCK_HR:
        pushBlock(c, BKind::Rule);
        break;
    case MD_BLOCK_TABLE:
        c.rows.clear();
        c.headerRows = 0;
        pushBlock(c, BKind::Table);
        break;
    case MD_BLOCK_TR:
        c.row.clear();
        c.rowHeader = false;
        break;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD:
        c.inCell = true;
        c.cell.clear();
        if (t == MD_BLOCK_TH) c.rowHeader = true;
        break;
    default:
        break;
    }
    return 0;
}

int onLeaveBlock(MD_BLOCKTYPE t, void* d, void* ud) {
    (void)d;
    Ctx& c = *(Ctx*)ud;
    switch (t) {
    case MD_BLOCK_QUOTE:
        if (c.quote) c.quote--;
        break;
    case MD_BLOCK_UL:
    case MD_BLOCK_OL:
        if (c.list) c.list--;
        if (!c.orderedStack.empty()) c.orderedStack.pop_back();
        if (!c.nextNumberStack.empty()) c.nextNumberStack.pop_back();
        break;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD:
        c.row.push_back(std::move(c.cell));
        c.cell.clear();
        c.inCell = false;
        break;
    case MD_BLOCK_TR:
        c.rows.push_back(std::move(c.row));
        c.row.clear();
        if (c.rowHeader) c.headerRows = (int)c.rows.size();
        break;
    case MD_BLOCK_TABLE:
        if (Block* b = curBlock(c)) {
            b->cells = std::move(c.rows);
            b->headerRows = c.headerRows;
        }
        c.rows.clear();
        c.headerRows = 0;
        c.cur = (size_t)-1;
        break;
    case MD_BLOCK_P:
    case MD_BLOCK_H:
    case MD_BLOCK_CODE:
    case MD_BLOCK_LI:
    case MD_BLOCK_HR:
        finishBlock(c);
        break;
    default:
        break;
    }
    return 0;
}

int onEnterSpan(MD_SPANTYPE t, void* d, void* ud) {
    Ctx& c = *(Ctx*)ud;
    switch (t) {
    case MD_SPAN_EM: c.italic = true; break;
    case MD_SPAN_STRONG: c.bold = true; break;
    case MD_SPAN_CODE: c.code = true; break;
    case MD_SPAN_DEL: c.strike = true; break;
    case MD_SPAN_LATEXMATH:
        c.inMath = 1;
        c.mathBuf.clear();
        break;
    case MD_SPAN_LATEXMATH_DISPLAY:
        c.inMath = 2;
        c.mathBuf.clear();
        break;
    case MD_SPAN_A: {
        auto* a = (MD_SPAN_A_DETAIL*)d;
        if (a && a->href.size) {
            c.link = (int)c.doc->links.size();
            c.doc->links.push_back(decodeAttribute(a->href));
        }
        break;
    }
    case MD_SPAN_IMG: {
        auto* im = (MD_SPAN_IMG_DETAIL*)d;
        c.inImage++;
        c.imageStarted = false;
        c.imgSrc.clear();
        c.imgAlt.clear();
        if (im && im->src.text) c.imgSrc = decodeAttribute(im->src);
        break;
    }
    default: break;
    }
    return 0;
}

int onLeaveSpan(MD_SPANTYPE t, void* d, void* ud) {
    (void)d;
    Ctx& c = *(Ctx*)ud;
    switch (t) {
    case MD_SPAN_EM: c.italic = false; break;
    case MD_SPAN_STRONG: c.bold = false; break;
    case MD_SPAN_CODE: c.code = false; break;
    case MD_SPAN_DEL: c.strike = false; break;
    case MD_SPAN_LATEXMATH: {
        c.inMath = 0;
        Block* b = curBlock(c);
        if (!b || c.mathBuf.empty()) break;
        Run r;
        r.text = std::move(c.mathBuf);
        r.math = true;
        r.bold = c.bold;
        r.italic = c.italic;
        r.link = c.link;
        (c.inCell ? c.cell : b->runs).push_back(std::move(r));
        break;
    }
    case MD_SPAN_LATEXMATH_DISPLAY: {
        c.inMath = 0;
        Block* b = curBlock(c);
        if (!b) break;
        std::wstring trimmed = c.mathBuf;
        size_t a = trimmed.find_first_not_of(L" \t\r\n");
        if (a == std::wstring::npos) trimmed.clear();
        else {
            size_t z = trimmed.find_last_not_of(L" \t\r\n");
            trimmed = trimmed.substr(a, z - a + 1);
        }
        if (!c.inCell && b->kind == BKind::Para && b->runs.empty() && b->code.empty()) {
            b->kind = BKind::Math;
            b->code = std::move(trimmed);
        } else if (!trimmed.empty()) {
            Run r;
            r.text = std::move(trimmed);
            r.math = true;
            r.bold = c.bold;
            r.italic = c.italic;
            r.link = c.link;
            (c.inCell ? c.cell : b->runs).push_back(std::move(r));
        }
        break;
    }
    case MD_SPAN_A: c.link = -1; break;
    case MD_SPAN_IMG: {
        if (c.inImage) c.inImage--;
        Block* b = curBlock(c);
        if (!b) break;
        bool alone = c.link < 0 && !c.inCell && b->kind == BKind::Para && b->runs.empty() && b->code.empty();
        if (alone) {
            b->kind = BKind::Image;
            b->imgSrc = c.imgSrc;
            b->imgAlt = c.imgAlt;
        } else {
            Run r;
            r.text = c.imgAlt.empty() ? L"[图片]" : c.imgAlt;
            r.italic = true;
            r.link = c.link;
            (c.inCell ? c.cell : b->runs).push_back(std::move(r));
        }
        break;
    }
    default: break;
    }
    return 0;
}

int onText(MD_TEXTTYPE t, const MD_CHAR* s, MD_SIZE n, void* ud) {
    Ctx& c = *(Ctx*)ud;
    if (!s || !n) return 0;
    const auto begin = reinterpret_cast<uintptr_t>(s);
    const auto base = reinterpret_cast<uintptr_t>(c.utf8);
    const bool fromSource = begin >= base && begin - base < c.utf8Size;

    if (c.inMath > 0 || t == MD_TEXT_LATEXMATH) {
        if (c.styles && fromSource && n <= c.utf8Size - (begin - base)) {
            const size_t offset = begin - base;
            const UINT32 start = c.sourceOffsets[offset];
            c.styles->push_back({start, c.sourceOffsets[offset + n] - start,
                                 c.bold, c.italic, true, c.strike, c.link >= 0});
        }
        if (!fromSource) {
            c.mathBuf.push_back(c.inMath == 2 ? L'\n' : L' ');
        } else {
            c.mathBuf += widen(s, (size_t)n);
        }
        return 0;
    }

    if (Block* cb = curBlock(c); cb && cb->kind == BKind::Math && t != MD_TEXT_SOFTBR && t != MD_TEXT_BR) {
        std::wstring chk = widen(s, (size_t)n);
        if (chk.find_first_not_of(L" \t\r\n") != std::wstring::npos) {
            cb->kind = BKind::Para;
            if (!cb->code.empty()) {
                Run mr;
                mr.text = std::move(cb->code);
                mr.math = true;
                cb->runs.push_back(std::move(mr));
                cb->code.clear();
            }
        }
    }

    if (fromSource && (!c.inImage || !c.imageStarted)) {
        advanceInlineLine(c, (MD_SIZE)(begin - base));
        c.imageStarted = c.inImage > 0;
    }
    if (c.styles && (t == MD_TEXT_NORMAL || t == MD_TEXT_ENTITY || t == MD_TEXT_CODE)) {
        if (fromSource && n <= c.utf8Size - (begin - base)) {
            const size_t offset = begin - base;
            const UINT32 start = c.sourceOffsets[offset];
            c.styles->push_back({start, c.sourceOffsets[offset + n] - start,
                                 c.bold, c.italic, c.code, c.strike, c.link >= 0});
        }
    }
    switch (t) {
    case MD_TEXT_NULLCHAR: {
        const wchar_t rep = 0xFFFD;
        addText(c, &rep, 1);
        break;
    }
    case MD_TEXT_BR:
    case MD_TEXT_SOFTBR: {
        if (const Block* b = curBlock(c); b && b->kind == BKind::Heading) {
            const wchar_t newline = L'\n';
            addText(c, &newline, 1);
        } else if (c.inImage) {
            const wchar_t space = L' ';
            addText(c, &space, 1);
        }
        break;
    }
    case MD_TEXT_HTML:
        break;
    default: {
        // Inline code emits a synthetic space at a line boundary. Source
        // offsets already move the next text to its actual line.
        if (!fromSource && c.code && !c.inCell && !c.inImage &&
            curBlock(c) && curBlock(c)->kind != BKind::Heading) break;
        std::wstring w = widen(s, (size_t)n);
        addText(c, w.c_str(), w.size());
        break;
    }
    }
    return 0;
}

void autolinkRuns(std::vector<Run>& runs, std::vector<std::wstring>& links) {
    auto isUrlChar = [](wchar_t c) {
        if (c <= 0x20 || c >= 0x80) return false;
        switch (c) {
        case L'<': case L'>': case L'"': case L'\'': case L'`':
        case L'[': case L']': case L'{': case L'}': case L'\\': case L'|':
            return false;
        default:
            return true;
        }
    };
    auto matchScheme = [](const std::wstring& s, size_t i) -> size_t {
        if (s.size() - i >= 8 && _wcsnicmp(s.c_str() + i, L"https://", 8) == 0) return 8;
        if (s.size() - i >= 7 && _wcsnicmp(s.c_str() + i, L"http://", 7) == 0) return 7;
        if (s.size() - i >= 7 && _wcsnicmp(s.c_str() + i, L"mailto:", 7) == 0) return 7;
        if (s.size() - i >= 4 && _wcsnicmp(s.c_str() + i, L"www.", 4) == 0) {
            if (i == 0 || s[i - 1] >= 0x80 || (!iswalnum(s[i - 1]) && s[i - 1] != L'.' && s[i - 1] != L'/'))
                return 4;
        }
        return 0;
    };

    std::vector<Run> out;
    out.reserve(runs.size());
    for (auto& r : runs) {
        if (r.link >= 0 || r.code || r.math || r.text.size() < 7) {
            out.push_back(std::move(r));
            continue;
        }
        const std::wstring& s = r.text;
        size_t pos = 0, i = 0;
        bool split = false;
        while (i < s.size()) {
            size_t pref = matchScheme(s, i);
            if (!pref || i + pref >= s.size() || !isUrlChar(s[i + pref])) {
                ++i;
                continue;
            }
            size_t j = i + pref;
            int parens = 0;
            while (j < s.size() && isUrlChar(s[j])) {
                if (s[j] == L'(') { ++parens; }
                else if (s[j] == L')') {
                    if (parens == 0) break;
                    --parens;
                }
                ++j;
            }
            while (j > i + pref) {
                wchar_t tail = s[j - 1];
                if (tail == L'.' || tail == L',' || tail == L';' || tail == L':' ||
                    tail == L'!' || tail == L'?')
                    --j;
                else
                    break;
            }
            if (j <= i + pref) { i += pref; continue; }
            if (i > pos) {
                Run before = r;
                before.text = s.substr(pos, i - pos);
                out.push_back(std::move(before));
            }
            Run linkRun = r;
            linkRun.text = s.substr(i, j - i);
            linkRun.link = (int)links.size();
            links.push_back(linkRun.text);
            out.push_back(std::move(linkRun));
            pos = i = j;
            split = true;
        }
        if (!split) {
            out.push_back(std::move(r));
        } else if (pos < s.size()) {
            Run after = r;
            after.text = s.substr(pos);
            out.push_back(std::move(after));
        }
    }
    runs = std::move(out);
}

}  // namespace

bool parseText(const std::wstring& text, Doc& doc, std::vector<SourceStyle>* styles) {
    int need = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr,
                                   nullptr);
    std::string utf8((size_t)need, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &utf8[0], need, nullptr, nullptr);

    Ctx c;
    c.doc = &doc;
    c.styles = styles;
    c.utf8 = utf8.data();
    c.utf8Size = utf8.size();
    if (styles) {
        styles->clear();
        c.sourceOffsets.resize(utf8.size() + 1);
        UINT32 units = 0;
        for (size_t i = 0; i < utf8.size(); ++i) {
            const auto byte = (unsigned char)utf8[i];
            c.sourceOffsets[i] = units;
            if (byte < 0x80 || byte >= 0xC0) units += byte >= 0xF0 ? 2 : 1;
        }
        c.sourceOffsets.back() = units;
    }
    doc.blocks.clear();
    doc.links.clear();
    for (size_t i = 0; i < utf8.size(); ++i) {
        if (utf8[i] == '\n' || (utf8[i] == '\r' && (i + 1 == utf8.size() || utf8[i + 1] != '\n')))
            c.lineStarts.push_back((MD_SIZE)i + 1);
    }

    MD_PARSER parser = {};
    parser.abi_version = 0;
    parser.flags = MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH | MD_FLAG_TASKLISTS |
                   MD_FLAG_LATEXMATHSPANS |
                   MD_FLAG_PERMISSIVEURLAUTOLINKS | MD_FLAG_PERMISSIVEWWWAUTOLINKS |
                   MD_FLAG_PERMISSIVEEMAILAUTOLINKS | MD_FLAG_NOHTML;
    parser.enter_block = onEnterBlock;
    parser.leave_block = onLeaveBlock;
    parser.enter_span = onEnterSpan;
    parser.leave_span = onLeaveSpan;
    parser.text = onText;
    parser.leaf_range = onLeafRange;
    if (md_parse(utf8.c_str(), (MD_SIZE)utf8.size(), &parser, &c) != 0) return false;

    // Markdown omits blank lines and some syntax-only lines. The editor needs
    // a place for the caret on each of those source lines as well.
    std::vector<Block> parsed = std::move(doc.blocks);
    doc.blocks.reserve(std::max(c.lineStarts.size(), parsed.size()));
    int line = 0;
    const int lineCount = (int)c.lineStarts.size();
    auto fillUntil = [&](int end) {
        for (; line < end; ++line) {
            const size_t start = c.lineStarts[(size_t)line];
            size_t stop = line + 1 < lineCount ? c.lineStarts[(size_t)line + 1] : utf8.size();
            while (stop > start && (utf8[stop - 1] == '\n' || utf8[stop - 1] == '\r')) --stop;
            Block block;
            block.firstLine = block.lastLine = line;
            if (stop > start) {
                Run run;
                run.text = widen(utf8.data() + start, stop - start);
                block.runs.push_back(std::move(run));
            }
            doc.blocks.push_back(std::move(block));
        }
    };
    for (auto& block : parsed) {
        if (block.firstLine < line) continue;
        fillUntil(block.firstLine);
        if (block.kind == BKind::Para || block.kind == BKind::Bullet ||
            block.kind == BKind::Ordered || block.kind == BKind::Image)
            block.lastLine = block.firstLine;
        if (block.kind == BKind::Para && !block.runs.empty()) {
            const size_t start = c.lineStarts[(size_t)block.firstLine];
            const size_t end = block.firstLine + 1 < lineCount ?
                c.lineStarts[(size_t)block.firstLine + 1] : utf8.size();
            if (emptyParagraphTag(std::string_view(utf8).substr(start, end - start))) block.runs.clear();
        }
        line = block.lastLine + 1;
        doc.blocks.push_back(std::move(block));
    }
    fillUntil(lineCount);

    auto trimW = [](std::wstring s) -> std::wstring {
        size_t a = s.find_first_not_of(L" \t\r\n");
        if (a == std::wstring::npos) return {};
        size_t z = s.find_last_not_of(L" \t\r\n");
        return s.substr(a, z - a + 1);
    };
    auto rawLineW = [&](int ln) -> std::wstring {
        if (ln < 0 || ln >= lineCount) return {};
        const size_t st = c.lineStarts[(size_t)ln];
        size_t en = ln + 1 < lineCount ? c.lineStarts[(size_t)ln + 1] : utf8.size();
        while (en > st && (utf8[en - 1] == '\n' || utf8[en - 1] == '\r')) --en;
        return widen(utf8.data() + st, en - st);
    };

    // Promote fenced math/latex/tex and mermaid/mmd code blocks, and merge standalone $$ / \[ ... \] blocks
    std::vector<Block> finalBlocks;
    finalBlocks.reserve(doc.blocks.size());
    for (size_t i = 0; i < doc.blocks.size(); ++i) {
        Block& b = doc.blocks[i];
        if (b.kind == BKind::Code && b.fenced) {
            std::wstring lang = trimW(b.lang);
            for (wchar_t& ch : lang) ch = (wchar_t)towlower((wint_t)ch);
            if (lang == L"math" || lang == L"latex" || lang == L"tex") {
                b.kind = BKind::Math;
                b.code = trimW(b.code);
                finalBlocks.push_back(std::move(b));
                continue;
            }
            if (lang == L"mermaid" || lang == L"mmd") {
                b.kind = BKind::Diagram;
                finalBlocks.push_back(std::move(b));
                continue;
            }
        }
        if (b.kind == BKind::Para && b.firstLine == b.lastLine) {
            std::wstring raw = trimW(rawLineW(b.firstLine));
            if ((raw.size() >= 4 && raw.rfind(L"$$", 0) == 0 && raw.compare(raw.size() - 2, 2, L"$$") == 0) ||
                (raw.size() >= 4 && raw.rfind(L"\\[", 0) == 0 && raw.compare(raw.size() - 2, 2, L"\\]") == 0)) {
                b.kind = BKind::Math;
                b.runs.clear();
                b.code = trimW(raw.substr(2, raw.size() - 4));
                finalBlocks.push_back(std::move(b));
                continue;
            }
            if (raw == L"$$" || raw == L"\\[") {
                const wchar_t* closer = (raw == L"$$") ? L"$$" : L"\\]";
                size_t closeIdx = (size_t)-1;
                for (size_t j = i + 1; j < doc.blocks.size(); ++j) {
                    if (doc.blocks[j].kind == BKind::Para &&
                        doc.blocks[j].firstLine == doc.blocks[j].lastLine &&
                        trimW(rawLineW(doc.blocks[j].firstLine)) == closer) {
                        closeIdx = j;
                        break;
                    }
                }
                if (closeIdx != (size_t)-1) {
                    std::wstring tex;
                    for (int ln = b.firstLine + 1; ln < doc.blocks[closeIdx].firstLine; ++ln) {
                        if (!tex.empty()) tex += L'\n';
                        tex += rawLineW(ln);
                    }
                    Block mathBlk;
                    mathBlk.kind = BKind::Math;
                    mathBlk.firstLine = b.firstLine;
                    mathBlk.lastLine = doc.blocks[closeIdx].lastLine;
                    mathBlk.quoteDepth = b.quoteDepth;
                    mathBlk.listDepth = b.listDepth;
                    mathBlk.code = trimW(std::move(tex));
                    finalBlocks.push_back(std::move(mathBlk));
                    i = closeIdx;
                    continue;
                }
            }
        }
        finalBlocks.push_back(std::move(b));
    }
    doc.blocks = std::move(finalBlocks);

    for (auto& block : doc.blocks) {
        if (!block.runs.empty()) autolinkRuns(block.runs, doc.links);
        for (auto& row : block.cells)
            for (auto& cell : row)
                if (!cell.empty()) autolinkRuns(cell, doc.links);
    }
    return true;
}

void buildToc(const Doc& doc, std::vector<TocEntry>& out) {
    out.clear();
    for (size_t i = 0; i < doc.blocks.size(); ++i) {
        const Block& b = doc.blocks[i];
        if (b.kind != BKind::Heading) continue;
        std::wstring text;
        for (const auto& r : b.runs) text += r.text;
        size_t a = text.find_first_not_of(L" \t\r\n");
        size_t z = text.find_last_not_of(L" \t\r\n");
        if (a == std::wstring::npos) continue;
        TocEntry e;
        e.level = b.level < 1 ? 1 : (b.level > 6 ? 6 : b.level);
        e.text = text.substr(a, z - a + 1);
        e.blockIndex = (int)i;
        out.push_back(std::move(e));
    }
}
