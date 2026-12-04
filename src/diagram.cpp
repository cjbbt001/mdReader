#include "diagram.h"
#include "app.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cwctype>
#include <unordered_map>

namespace {

std::wstring trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return {};
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) c = (wchar_t)towlower((wint_t)c);
    return s;
}

bool startsWithI(const std::wstring& s, const wchar_t* prefix) {
    size_t n = wcslen(prefix);
    return s.size() >= n && _wcsnicmp(s.c_str(), prefix, n) == 0;
}

std::wstring cleanLabel(std::wstring s) {
    s = trim(s);
    if (s.size() >= 2 && ((s.front() == L'"' && s.back() == L'"') ||
                          (s.front() == L'\'' && s.back() == L'\''))) {
        s = s.substr(1, s.size() - 2);
    }
    // Replace <br>, <br/>, <br /> with newline
    for (size_t pos = 0; (pos = s.find(L'<', pos)) != std::wstring::npos;) {
        size_t close = s.find(L'>', pos + 1);
        if (close == std::wstring::npos) break;
        std::wstring tag = lower(trim(s.substr(pos + 1, close - pos - 1)));
        if (tag == L"br" || tag == L"br/") {
            s.replace(pos, close - pos + 1, L"\n");
            ++pos;
        } else {
            pos = close + 1;
        }
    }
    return trim(s);
}

std::vector<std::wstring> preprocessLines(const std::wstring& code) {
    std::vector<std::wstring> out;
    size_t i = 0;
    while (i < code.size()) {
        size_t nl = code.find(L'\n', i);
        if (nl == std::wstring::npos) nl = code.size();
        std::wstring line = code.substr(i, nl - i);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        i = nl + 1;

        // Strip %% comments outside quotes
        bool inQ = false;
        wchar_t qChar = 0;
        for (size_t k = 0; k + 1 < line.size(); ++k) {
            wchar_t c = line[k];
            if (inQ) {
                if (c == qChar) inQ = false;
            } else if (c == L'"' || c == L'\'') {
                inQ = true; qChar = c;
            } else if (c == L'%' && line[k + 1] == L'%') {
                line.resize(k);
                break;
            }
        }
        line = trim(line);
        if (line.empty()) continue;

        // Split by ';' outside quotes
        std::wstring cur;
        inQ = false;
        for (size_t k = 0; k < line.size(); ++k) {
            wchar_t c = line[k];
            if (inQ) {
                cur.push_back(c);
                if (c == qChar) inQ = false;
            } else if (c == L'"' || c == L'\'') {
                inQ = true; qChar = c;
                cur.push_back(c);
            } else if (c == L';') {
                std::wstring t = trim(cur);
                if (!t.empty()) out.push_back(std::move(t));
                cur.clear();
            } else {
                cur.push_back(c);
            }
        }
        std::wstring t = trim(cur);
        if (!t.empty()) out.push_back(std::move(t));
    }
    return out;
}

ComPtr<IDWriteTextLayout> makeDiagramText(App& app, const std::wstring& text, float fontSize,
                                          bool bold, float maxW, DWRITE_TEXT_ALIGNMENT align,
                                          float* outW, float* outH) {
    ComPtr<IDWriteTextFormat> fmt;
    app.dwrite->CreateTextFormat(L"Segoe UI", nullptr,
                                 bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 fontSize, L"", fmt.put());
    IDWriteTextFormat* useFmt = fmt ? fmt.get() : app.fmtBody.get();
    ComPtr<IDWriteTextLayout> tl;
    if (text.empty() || !useFmt) {
        if (outW) *outW = 0.f;
        if (outH) *outH = 0.f;
        return tl;
    }
    if (fmt) {
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        fmt->SetTextAlignment(align);
        fmt->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, fontSize * 1.35f, fontSize * 1.05f);
    }
    if (SUCCEEDED(app.dwrite->CreateTextLayout(text.data(), (UINT32)text.size(), useFmt,
                                               maxW, 10000.f, tl.put()))) {
        DWRITE_TEXT_METRICS m = {};
        tl->GetMetrics(&m);
        if (outW) *outW = std::ceil(m.widthIncludingTrailingWhitespace);
        if (outH) *outH = std::ceil(m.height);
    } else {
        if (outW) *outW = 0.f;
        if (outH) *outH = 0.f;
    }
    return tl;
}

// ---- Generic Layered Graph Model (Flowchart / State / ER / Class) ----

struct GraphNode {
    std::wstring id;
    std::wstring label;
    std::wstring body;
    DiagramScene::NodeShape shape = DiagramScene::NodeShape::Round;
    int subgraph = -1;
    int accent = 0;
    float w = 0.f, h = 0.f, headerH = 0.f;
    float x = 0.f, y = 0.f;
    int layer = 0, order = 0;
    ComPtr<IDWriteTextLayout> tl, bodyTl;
};

struct GraphEdge {
    int from = -1, to = -1;
    std::wstring label;
    DiagramScene::EdgeStyle style = DiagramScene::EdgeStyle::Solid;
    DiagramScene::ArrowKind endArrow = DiagramScene::ArrowKind::Arrow;
    DiagramScene::ArrowKind startArrow = DiagramScene::ArrowKind::Open;
    bool reversed = false;
};

struct SubgraphDef {
    std::wstring id;
    std::wstring title;
    std::vector<int> nodeIndices;
};

struct GraphModel {
    enum Dir { LR, RL, TD, BT } dir = TD;
    std::vector<GraphNode> nodes;
    std::vector<GraphEdge> edges;
    std::vector<SubgraphDef> subgraphs;
    std::unordered_map<std::wstring, int> idMap;

    int ensureNode(const std::wstring& id, const std::wstring& label = {},
                   DiagramScene::NodeShape shape = DiagramScene::NodeShape::Round,
                   bool explicitDef = false, int activeSubgraph = -1) {
        auto it = idMap.find(id);
        if (it != idMap.end()) {
            GraphNode& n = nodes[(size_t)it->second];
            if (explicitDef) {
                if (!label.empty()) n.label = label;
                n.shape = shape;
            }
            if (activeSubgraph >= 0 && n.subgraph < 0) {
                n.subgraph = activeSubgraph;
                subgraphs[(size_t)activeSubgraph].nodeIndices.push_back(it->second);
            }
            return it->second;
        }
        int idx = (int)nodes.size();
        GraphNode n;
        n.id = id;
        n.label = label.empty() ? id : label;
        n.shape = shape;
        n.subgraph = activeSubgraph;
        nodes.push_back(std::move(n));
        idMap[id] = idx;
        if (activeSubgraph >= 0) subgraphs[(size_t)activeSubgraph].nodeIndices.push_back(idx);
        return idx;
    }
};

std::shared_ptr<DiagramScene> layoutGraphModel(App& app, GraphModel& g, float maxW) {
    auto scene = std::make_shared<DiagramScene>();
    if (g.nodes.empty()) return scene;

    const bool horiz = (g.dir == GraphModel::LR || g.dir == GraphModel::RL);
    const float nodeTextMaxW = horiz ? std::clamp(maxW * 0.42f, 160.f, 270.f)
                                     : std::clamp(maxW * 0.36f, 140.f, 240.f);

    // 1. Measure nodes
    for (size_t i = 0; i < g.nodes.size(); ++i) {
        GraphNode& n = g.nodes[i];
        if (n.shape == DiagramScene::NodeShape::StartDot ||
            n.shape == DiagramScene::NodeShape::EndDot) {
            n.w = 22.f;
            n.h = 22.f;
            continue;
        }
        float tw = 0.f, th = 0.f;
        n.tl = makeDiagramText(app, n.label, 13.f, !n.body.empty(), nodeTextMaxW,
                               DWRITE_TEXT_ALIGNMENT_CENTER, &tw, &th);
        float padX = 24.f, padY = 14.f;
        if (n.shape == DiagramScene::NodeShape::Diamond) { padX = 34.f; padY = 22.f; }
        else if (n.shape == DiagramScene::NodeShape::Circle) {
            float d = std::max(44.f, std::max(tw, th) + 22.f);
            n.w = d; n.h = d;
            continue;
        }
        if (!n.body.empty()) {
            float bw = 0.f, bh = 0.f;
            n.bodyTl = makeDiagramText(app, n.body, 11.5f, false, nodeTextMaxW,
                                       DWRITE_TEXT_ALIGNMENT_LEADING, &bw, &bh);
            n.headerH = std::max(26.f, th + 12.f);
            n.w = std::max(96.f, std::max(tw, bw) + 24.f);
            n.h = n.headerH + bh + 14.f;
        } else {
            n.w = std::max(56.f, tw + padX);
            n.h = std::max(34.f, th + padY);
        }
    }

    // 2. Break cycles via DFS & assign layers (longest path from roots)
    const int N = (int)g.nodes.size();
    std::vector<std::vector<int>> adj(N);
    for (size_t e = 0; e < g.edges.size(); ++e) {
        if (g.edges[e].from != g.edges[e].to && g.edges[e].from >= 0 && g.edges[e].to >= 0)
            adj[(size_t)g.edges[e].from].push_back((int)e);
    }

    std::vector<int> color(N, 0);
    auto dfs = [&](auto& self, int u) -> void {
        color[(size_t)u] = 1;
        for (int ei : adj[(size_t)u]) {
            int v = g.edges[(size_t)ei].to;
            if (color[(size_t)v] == 1) {
                g.edges[(size_t)ei].reversed = true;
            } else if (color[(size_t)v] == 0) {
                self(self, v);
            }
        }
        color[(size_t)u] = 2;
    };
    for (int i = 0; i < N; ++i) if (color[(size_t)i] == 0) dfs(dfs, i);

    std::vector<std::vector<int>> dagAdj(N);
    std::vector<int> indeg(N, 0);
    for (const auto& e : g.edges) {
        if (e.from == e.to || e.from < 0 || e.to < 0) continue;
        int u = e.reversed ? e.to : e.from;
        int v = e.reversed ? e.from : e.to;
        dagAdj[(size_t)u].push_back(v);
        indeg[(size_t)v]++;
    }

    std::vector<int> topo;
    topo.reserve(N);
    std::vector<int> q;
    for (int i = 0; i < N; ++i) if (indeg[(size_t)i] == 0) q.push_back(i);
    for (size_t head = 0; head < q.size(); ++head) {
        int u = q[head];
        topo.push_back(u);
        for (int v : dagAdj[(size_t)u]) {
            if (--indeg[(size_t)v] == 0) q.push_back(v);
        }
    }
    for (int i = 0; i < N; ++i) if (indeg[(size_t)i] > 0) topo.push_back(i);

    int maxLayer = 0;
    for (int u : topo) {
        for (int v : dagAdj[(size_t)u]) {
            g.nodes[(size_t)v].layer = std::max(g.nodes[(size_t)v].layer, g.nodes[(size_t)u].layer + 1);
            maxLayer = std::max(maxLayer, g.nodes[(size_t)v].layer);
        }
    }

    // 3. Group by layer and minimize crossings via barycenter sweeps
    std::vector<std::vector<int>> layers((size_t)maxLayer + 1);
    for (int i = 0; i < N; ++i) layers[(size_t)g.nodes[(size_t)i].layer].push_back(i);
    for (int L = 0; L <= maxLayer; ++L) {
        for (size_t k = 0; k < layers[(size_t)L].size(); ++k)
            g.nodes[(size_t)layers[(size_t)L][k]].order = (int)k;
    }

    std::vector<std::vector<int>> revAdj(N);
    for (int u = 0; u < N; ++u)
        for (int v : dagAdj[(size_t)u]) revAdj[(size_t)v].push_back(u);

    for (int pass = 0; pass < 4; ++pass) {
        for (int L = 1; L <= maxLayer; ++L) {
            std::vector<std::pair<float, int>> items;
            for (int u : layers[(size_t)L]) {
                float sum = 0.f; int cnt = 0;
                for (int p : revAdj[(size_t)u]) { sum += (float)g.nodes[(size_t)p].order; ++cnt; }
                items.push_back({cnt ? sum / cnt : (float)g.nodes[(size_t)u].order, u});
            }
            std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
                return a.first < b.first;
            });
            for (size_t k = 0; k < items.size(); ++k) {
                layers[(size_t)L][k] = items[k].second;
                g.nodes[(size_t)items[k].second].order = (int)k;
            }
        }
        for (int L = maxLayer - 1; L >= 0; --L) {
            std::vector<std::pair<float, int>> items;
            for (int u : layers[(size_t)L]) {
                float sum = 0.f; int cnt = 0;
                for (int nxt : dagAdj[(size_t)u]) { sum += (float)g.nodes[(size_t)nxt].order; ++cnt; }
                items.push_back({cnt ? sum / cnt : (float)g.nodes[(size_t)u].order, u});
            }
            std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
                return a.first < b.first;
            });
            for (size_t k = 0; k < items.size(); ++k) {
                layers[(size_t)L][k] = items[k].second;
                g.nodes[(size_t)items[k].second].order = (int)k;
            }
        }
    }

    // 4. Coordinate assignment
    const float padOuter = 18.f;
    const float layerGap = horiz ? 62.f : 48.f;
    const float nodeGap = horiz ? 18.f : 22.f;

    std::vector<float> layerDepth((size_t)maxLayer + 1, 0.f);
    std::vector<float> layerSpan((size_t)maxLayer + 1, 0.f);
    float maxCrossSpan = 0.f;

    for (int L = 0; L <= maxLayer; ++L) {
        const auto& vec = layers[(size_t)L];
        float span = 0.f;
        for (size_t k = 0; k < vec.size(); ++k) {
            const GraphNode& n = g.nodes[(size_t)vec[k]];
            layerDepth[(size_t)L] = std::max(layerDepth[(size_t)L], horiz ? n.w : n.h);
            if (k) span += nodeGap;
            span += horiz ? n.h : n.w;
        }
        layerSpan[(size_t)L] = span;
        maxCrossSpan = std::max(maxCrossSpan, span);
    }

    std::vector<float> layerPos((size_t)maxLayer + 1, 0.f);
    float cur = padOuter;
    for (int L = 0; L <= maxLayer; ++L) {
        int actualL = (g.dir == GraphModel::RL || g.dir == GraphModel::BT) ? (maxLayer - L) : L;
        layerPos[(size_t)actualL] = cur;
        cur += layerDepth[(size_t)actualL] + layerGap;
    }
    const float totalAxis = std::max(padOuter * 2.f, cur - layerGap + padOuter);
    const float totalCross = maxCrossSpan + padOuter * 2.f;

    for (int L = 0; L <= maxLayer; ++L) {
        const auto& vec = layers[(size_t)L];
        float cross = padOuter + (maxCrossSpan - layerSpan[(size_t)L]) * 0.5f;
        for (int u : vec) {
            GraphNode& n = g.nodes[(size_t)u];
            if (horiz) {
                n.x = layerPos[(size_t)L] + (layerDepth[(size_t)L] - n.w) * 0.5f;
                n.y = cross;
                cross += n.h + nodeGap;
            } else {
                n.x = cross;
                n.y = layerPos[(size_t)L] + (layerDepth[(size_t)L] - n.h) * 0.5f;
                cross += n.w + nodeGap;
            }
        }
    }

    // 5. Subgraphs
    float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
    for (const auto& n : g.nodes) {
        minX = std::min(minX, n.x); minY = std::min(minY, n.y);
        maxX = std::max(maxX, n.x + n.w); maxY = std::max(maxY, n.y + n.h);
    }
    for (const auto& sg : g.subgraphs) {
        if (sg.nodeIndices.empty()) continue;
        float sx1 = 1e9f, sy1 = 1e9f, sx2 = -1e9f, sy2 = -1e9f;
        for (int idx : sg.nodeIndices) {
            const auto& n = g.nodes[(size_t)idx];
            sx1 = std::min(sx1, n.x); sy1 = std::min(sy1, n.y);
            sx2 = std::max(sx2, n.x + n.w); sy2 = std::max(sy2, n.y + n.h);
        }
        DiagramScene::Node box;
        box.isSubgraph = true;
        box.shape = DiagramScene::NodeShape::Round;
        box.x = sx1 - 14.f;
        box.y = sy1 - 30.f;
        box.w = (sx2 - sx1) + 28.f;
        box.h = (sy2 - sy1) + 44.f;
        float tw = 0.f, th = 0.f;
        box.tl = makeDiagramText(app, sg.title, 12.f, true, std::max(60.f, box.w - 16.f),
                                 DWRITE_TEXT_ALIGNMENT_LEADING, &tw, &th);
        box.headerH = th + 8.f;
        minX = std::min(minX, box.x); minY = std::min(minY, box.y);
        maxX = std::max(maxX, box.x + box.w); maxY = std::max(maxY, box.y + box.h);
        scene->subgraphs.push_back(std::move(box));
    }

    const float shiftX = padOuter - minX;
    const float shiftY = padOuter - minY;
    for (auto& n : g.nodes) { n.x += shiftX; n.y += shiftY; }
    for (auto& sg : scene->subgraphs) { sg.x += shiftX; sg.y += shiftY; }

    scene->w = std::max(totalAxis, (maxX - minX) + padOuter * 2.f);
    scene->h = std::max(totalCross, (maxY - minY) + padOuter * 2.f);
    if (!horiz) std::swap(scene->w, scene->h);
    scene->w = (maxX - minX) + padOuter * 2.f;
    scene->h = (maxY - minY) + padOuter * 2.f;

    // 6. Build Scene Nodes
    for (size_t i = 0; i < g.nodes.size(); ++i) {
        GraphNode& gn = g.nodes[i];
        DiagramScene::Node sn;
        sn.x = gn.x; sn.y = gn.y; sn.w = gn.w; sn.h = gn.h;
        sn.shape = gn.shape;
        sn.accent = gn.accent;
        sn.tl = std::move(gn.tl);
        sn.bodyTl = std::move(gn.bodyTl);
        sn.headerH = gn.headerH;
        scene->nodes.push_back(std::move(sn));
    }

    // 7. Route Edges
    for (const auto& ge : g.edges) {
        if (ge.from < 0 || ge.to < 0) continue;
        const GraphNode& a = g.nodes[(size_t)ge.from];
        const GraphNode& b = g.nodes[(size_t)ge.to];
        DiagramScene::Edge se;
        se.style = ge.style;
        se.endArrow = ge.endArrow;
        se.startArrow = ge.startArrow;

        if (ge.from == ge.to) {
            D2D1_POINT_2F p0{a.x + a.w, a.y + a.h * 0.3f};
            D2D1_POINT_2F p1{a.x + a.w + 34.f, a.y + a.h * 0.1f};
            D2D1_POINT_2F p2{a.x + a.w + 34.f, a.y + a.h * 0.9f};
            D2D1_POINT_2F p3{a.x + a.w, a.y + a.h * 0.7f};
            se.pts = {p0, p1, p2, p3};
            se.isBezier = true;
            scene->w = std::max(scene->w, a.x + a.w + 46.f);
        } else if (horiz) {
            bool goRight = (b.x + b.w * 0.5f) >= (a.x + a.w * 0.5f);
            D2D1_POINT_2F p0{goRight ? (a.x + a.w) : a.x, a.y + a.h * 0.5f};
            D2D1_POINT_2F p3{goRight ? b.x : (b.x + b.w), b.y + b.h * 0.5f};
            float dx = std::max(24.f, std::fabs(p3.x - p0.x) * 0.48f);
            D2D1_POINT_2F p1{p0.x + (goRight ? dx : -dx), p0.y};
            D2D1_POINT_2F p2{p3.x + (goRight ? -dx : dx), p3.y};
            se.pts = {p0, p1, p2, p3};
            se.isBezier = true;
        } else {
            bool goDown = (b.y + b.h * 0.5f) >= (a.y + a.h * 0.5f);
            D2D1_POINT_2F p0{a.x + a.w * 0.5f, goDown ? (a.y + a.h) : a.y};
            D2D1_POINT_2F p3{b.x + b.w * 0.5f, goDown ? b.y : (b.y + b.h)};
            float dy = std::max(22.f, std::fabs(p3.y - p0.y) * 0.48f);
            D2D1_POINT_2F p1{p0.x, p0.y + (goDown ? dy : -dy)};
            D2D1_POINT_2F p2{p3.x, p3.y + (goDown ? -dy : dy)};
            se.pts = {p0, p1, p2, p3};
            se.isBezier = true;
        }

        if (!ge.label.empty()) {
            float lw = 0.f, lh = 0.f;
            se.labelTl = makeDiagramText(app, ge.label, 11.5f, false, 140.f,
                                         DWRITE_TEXT_ALIGNMENT_CENTER, &lw, &lh);
            se.labelW = lw + 12.f;
            se.labelH = lh + 6.f;
            const auto& p = se.pts;
            // Cubic Bezier midpoint at t=0.5: (p0 + 3p1 + 3p2 + p3) / 8
            se.labelPos = {
                (p[0].x + 3.f * p[1].x + 3.f * p[2].x + p[3].x) * 0.125f,
                (p[0].y + 3.f * p[1].y + 3.f * p[2].y + p[3].y) * 0.125f,
            };
        }
        scene->edges.push_back(std::move(se));
    }

    scene->valid = true;
    return scene;
}

// ---- Flowchart Parser ----

std::wstring parseNodeSpec(const std::wstring& tok, std::wstring& outLabel,
                           DiagramScene::NodeShape& outShape, bool& explicitDef) {
    explicitDef = false;
    outLabel.clear();
    outShape = DiagramScene::NodeShape::Round;
    std::wstring s = trim(tok);
    if (s.empty()) return {};

    size_t openPos = std::wstring::npos;
    for (size_t i = 0; i < s.size(); ++i) {
        wchar_t c = s[i];
        if (c == L'[' || c == L'(' || c == L'{' || c == L'>') {
            openPos = i;
            break;
        }
    }
    if (openPos == std::wstring::npos) return s;

    std::wstring id = trim(s.substr(0, openPos));
    std::wstring rest = trim(s.substr(openPos));
    explicitDef = true;

    auto extract = [&](const wchar_t* open, const wchar_t* close, DiagramScene::NodeShape sh) -> bool {
        size_t ol = wcslen(open), cl = wcslen(close);
        if (rest.size() >= ol + cl && rest.compare(0, ol, open) == 0 &&
            rest.compare(rest.size() - cl, cl, close) == 0) {
            outLabel = cleanLabel(rest.substr(ol, rest.size() - ol - cl));
            outShape = sh;
            return true;
        }
        return false;
    };

    if (extract(L"([", L"])", DiagramScene::NodeShape::Stadium)) return id;
    if (extract(L"((", L"))", DiagramScene::NodeShape::Circle)) return id;
    if (extract(L"[[", L"]]", DiagramScene::NodeShape::Subroutine)) return id;
    if (extract(L"[(", L")]", DiagramScene::NodeShape::Cylinder)) return id;
    if (extract(L"{{", L"}}", DiagramScene::NodeShape::Hexagon)) return id;
    if (extract(L"[", L"]", DiagramScene::NodeShape::Round)) return id;
    if (extract(L"(", L")", DiagramScene::NodeShape::Round)) return id;
    if (extract(L"{", L"}", DiagramScene::NodeShape::Diamond)) return id;
    if (extract(L">", L"]", DiagramScene::NodeShape::Rect)) return id;
    return id;
}

struct EdgeMatch {
    size_t start = 0;
    size_t end = 0;
    std::wstring label;
    DiagramScene::EdgeStyle style = DiagramScene::EdgeStyle::Solid;
    DiagramScene::ArrowKind endArrow = DiagramScene::ArrowKind::Arrow;
    DiagramScene::ArrowKind startArrow = DiagramScene::ArrowKind::Open;
};

bool findNextEdge(const std::wstring& line, size_t fromPos, EdgeMatch& m) {
    bool inQ = false;
    wchar_t qCh = 0;
    int bracketDepth = 0;
    for (size_t i = fromPos; i < line.size(); ++i) {
        wchar_t c = line[i];
        if (inQ) { if (c == qCh) inQ = false; continue; }
        if (c == L'"' || c == L'\'') { inQ = true; qCh = c; continue; }
        if (c == L'[' || c == L'(' || c == L'{') { ++bracketDepth; continue; }
        if ((c == L']' || c == L')' || c == L'}') && bracketDepth > 0) { --bracketDepth; continue; }
        if (bracketDepth > 0) continue;

        // Check edge tokens starting at i
        auto tryFixed = [&](const wchar_t* tok, DiagramScene::EdgeStyle st,
                            DiagramScene::ArrowKind sa, DiagramScene::ArrowKind ea) -> bool {
            size_t len = wcslen(tok);
            if (line.compare(i, len, tok) != 0) return false;
            m.start = i;
            m.end = i + len;
            m.style = st;
            m.startArrow = sa;
            m.endArrow = ea;
            m.label.clear();
            // Check |label| immediately after edge
            size_t p = m.end;
            while (p < line.size() && (line[p] == L' ' || line[p] == L'\t')) ++p;
            if (p < line.size() && line[p] == L'|') {
                size_t close = line.find(L'|', p + 1);
                if (close != std::wstring::npos) {
                    m.label = cleanLabel(line.substr(p + 1, close - p - 1));
                    m.end = close + 1;
                }
            }
            return true;
        };

        if (tryFixed(L"<-->", DiagramScene::EdgeStyle::Solid, DiagramScene::ArrowKind::Arrow, DiagramScene::ArrowKind::Arrow)) return true;
        if (tryFixed(L"-.->", DiagramScene::EdgeStyle::Dashed, DiagramScene::ArrowKind::Open, DiagramScene::ArrowKind::Arrow)) return true;
        if (tryFixed(L"--->", DiagramScene::EdgeStyle::Solid, DiagramScene::ArrowKind::Open, DiagramScene::ArrowKind::Arrow)) return true;
        if (tryFixed(L"-->", DiagramScene::EdgeStyle::Solid, DiagramScene::ArrowKind::Open, DiagramScene::ArrowKind::Arrow)) return true;
        if (tryFixed(L"---", DiagramScene::EdgeStyle::Solid, DiagramScene::ArrowKind::Open, DiagramScene::ArrowKind::Open)) return true;
        if (tryFixed(L"-.-", DiagramScene::EdgeStyle::Dashed, DiagramScene::ArrowKind::Open, DiagramScene::ArrowKind::Open)) return true;
        if (tryFixed(L"==>", DiagramScene::EdgeStyle::Thick, DiagramScene::ArrowKind::Open, DiagramScene::ArrowKind::Arrow)) return true;
        if (tryFixed(L"===", DiagramScene::EdgeStyle::Thick, DiagramScene::ArrowKind::Open, DiagramScene::ArrowKind::Open)) return true;
        if (tryFixed(L"--o", DiagramScene::EdgeStyle::Solid, DiagramScene::ArrowKind::Open, DiagramScene::ArrowKind::Dot)) return true;
        if (tryFixed(L"--x", DiagramScene::EdgeStyle::Solid, DiagramScene::ArrowKind::Open, DiagramScene::ArrowKind::Cross)) return true;

        // Inline labeled edges: -- text --> , -. text .-> , == text ==>
        if ((c == L'-' || c == L'=') && i + 2 < line.size() &&
            (line[i + 1] == L'-' || line[i + 1] == L'.' || line[i + 1] == L'=') &&
            (line[i + 2] == L' ' || line[i + 2] == L'\t')) {
            const wchar_t* endTok = (c == L'=') ? L"==>" : (line[i + 1] == L'.' ? L".->" : L"-->");
            size_t close = line.find(endTok, i + 2);
            if (close != std::wstring::npos) {
                m.start = i;
                m.end = close + wcslen(endTok);
                m.style = (c == L'=') ? DiagramScene::EdgeStyle::Thick
                        : (line[i + 1] == L'.' ? DiagramScene::EdgeStyle::Dashed : DiagramScene::EdgeStyle::Solid);
                m.startArrow = DiagramScene::ArrowKind::Open;
                m.endArrow = DiagramScene::ArrowKind::Arrow;
                m.label = cleanLabel(line.substr(i + 2, close - (i + 2)));
                return true;
            }
        }
    }
    return false;
}

std::vector<std::wstring> splitAmpersand(const std::wstring& chunk) {
    std::vector<std::wstring> out;
    bool inQ = false;
    wchar_t qCh = 0;
    int depth = 0;
    std::wstring cur;
    for (wchar_t c : chunk) {
        if (inQ) {
            cur.push_back(c);
            if (c == qCh) inQ = false;
        } else if (c == L'"' || c == L'\'') {
            inQ = true; qCh = c; cur.push_back(c);
        } else if (c == L'[' || c == L'(' || c == L'{') {
            ++depth; cur.push_back(c);
        } else if (c == L']' || c == L')' || c == L'}') {
            if (depth > 0) --depth;
            cur.push_back(c);
        } else if (c == L'&' && depth == 0) {
            std::wstring t = trim(cur);
            if (!t.empty()) out.push_back(std::move(t));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    std::wstring t = trim(cur);
    if (!t.empty()) out.push_back(std::move(t));
    return out;
}

std::shared_ptr<DiagramScene> parseFlowchart(App& app, const std::vector<std::wstring>& lines, float maxW) {
    GraphModel g;
    std::wstring hdr = lower(lines[0]);
    if (hdr.find(L" lr") != std::wstring::npos) g.dir = GraphModel::LR;
    else if (hdr.find(L" rl") != std::wstring::npos) g.dir = GraphModel::RL;
    else if (hdr.find(L" bt") != std::wstring::npos) g.dir = GraphModel::BT;
    else g.dir = GraphModel::TD;

    std::vector<int> sgStack;
    for (size_t li = 1; li < lines.size(); ++li) {
        const std::wstring& line = lines[li];
        std::wstring lw = lower(line);
        if (startsWithI(lw, L"classdef ") || startsWithI(lw, L"class ") ||
            startsWithI(lw, L"style ") || startsWithI(lw, L"linkstyle ") ||
            startsWithI(lw, L"click ")) continue;

        if (startsWithI(lw, L"direction ")) {
            std::wstring d = lower(trim(line.substr(10)));
            if (d == L"lr") g.dir = GraphModel::LR;
            else if (d == L"rl") g.dir = GraphModel::RL;
            else if (d == L"bt") g.dir = GraphModel::BT;
            else if (d == L"td" || d == L"tb") g.dir = GraphModel::TD;
            continue;
        }
        if (startsWithI(lw, L"subgraph ")) {
            std::wstring rest = trim(line.substr(9));
            std::wstring sgId = rest, sgTitle = rest;
            size_t br = rest.find(L'[');
            if (br != std::wstring::npos && rest.back() == L']') {
                sgId = trim(rest.substr(0, br));
                sgTitle = cleanLabel(rest.substr(br + 1, rest.size() - br - 2));
            } else {
                sgTitle = cleanLabel(rest);
            }
            int sgIdx = (int)g.subgraphs.size();
            g.subgraphs.push_back({sgId, sgTitle.empty() ? sgId : sgTitle, {}});
            sgStack.push_back(sgIdx);
            continue;
        }
        if (lw == L"end") {
            if (!sgStack.empty()) sgStack.pop_back();
            continue;
        }

        const int curSg = sgStack.empty() ? -1 : sgStack.back();
        std::vector<std::wstring> chunks;
        std::vector<EdgeMatch> edges;
        size_t cursor = 0;
        EdgeMatch em;
        while (findNextEdge(line, cursor, em)) {
            chunks.push_back(trim(line.substr(cursor, em.start - cursor)));
            edges.push_back(em);
            cursor = em.end;
        }
        chunks.push_back(trim(line.substr(cursor)));

        auto resolveChunk = [&](const std::wstring& c) -> std::vector<int> {
            std::vector<int> ids;
            for (const auto& part : splitAmpersand(c)) {
                std::wstring lbl;
                DiagramScene::NodeShape sh;
                bool exp = false;
                std::wstring id = parseNodeSpec(part, lbl, sh, exp);
                if (!id.empty()) ids.push_back(g.ensureNode(id, lbl, sh, exp, curSg));
            }
            return ids;
        };

        if (edges.empty()) {
            resolveChunk(chunks[0]);
        } else {
            std::vector<int> prevIds = resolveChunk(chunks[0]);
            for (size_t ei = 0; ei < edges.size(); ++ei) {
                std::vector<int> nextIds = resolveChunk(chunks[ei + 1]);
                for (int u : prevIds) {
                    for (int v : nextIds) {
                        GraphEdge ge;
                        ge.from = u; ge.to = v;
                        ge.label = edges[ei].label;
                        ge.style = edges[ei].style;
                        ge.startArrow = edges[ei].startArrow;
                        ge.endArrow = edges[ei].endArrow;
                        g.edges.push_back(std::move(ge));
                    }
                }
                prevIds = std::move(nextIds);
            }
        }
    }
    return layoutGraphModel(app, g, maxW);
}

// ---- Sequence Diagram ----

std::shared_ptr<DiagramScene> parseSequenceDiagram(App& app, const std::vector<std::wstring>& lines) {
    auto scene = std::make_shared<DiagramScene>();
    struct Part { std::wstring id, label; float cx = 0.f, w = 0.f, h = 0.f; ComPtr<IDWriteTextLayout> tl; };
    struct Msg {
        int from = 0, to = 0;
        std::wstring text;
        bool dashed = false;
        DiagramScene::ArrowKind arrow = DiagramScene::ArrowKind::Arrow;
    };
    struct Frame { int kind; std::wstring label; float topY = 0.f; }; // 0 note, 1 block
    struct NoteItem { int p1 = 0, p2 = 0, pos = 0; std::wstring text; float y = 0.f; }; // pos: -1 left, 0 over, 1 right

    std::vector<Part> parts;
    std::unordered_map<std::wstring, int> pMap;
    auto ensurePart = [&](const std::wstring& id, const std::wstring& lbl = {}) -> int {
        auto it = pMap.find(id);
        if (it != pMap.end()) {
            if (!lbl.empty()) parts[(size_t)it->second].label = lbl;
            return it->second;
        }
        int idx = (int)parts.size();
        parts.push_back({id, lbl.empty() ? id : lbl});
        pMap[id] = idx;
        return idx;
    };

    struct Event {
        enum { Message, Note, BlockStart, BlockElse, BlockEnd } type;
        Msg msg;
        NoteItem note;
        std::wstring blockTitle;
    };
    std::vector<Event> events;

    for (size_t i = 1; i < lines.size(); ++i) {
        const std::wstring& line = lines[i];
        std::wstring lw = lower(line);
        if (startsWithI(lw, L"participant ") || startsWithI(lw, L"actor ")) {
            std::wstring rest = trim(line.substr(startsWithI(lw, L"actor ") ? 6 : 12));
            size_t asPos = lower(rest).find(L" as ");
            if (asPos != std::wstring::npos) {
                ensurePart(trim(rest.substr(0, asPos)), cleanLabel(rest.substr(asPos + 4)));
            } else {
                ensurePart(rest);
            }
            continue;
        }
        if (startsWithI(lw, L"autonumber") || startsWithI(lw, L"activate ") ||
            startsWithI(lw, L"deactivate ")) continue;

        if (startsWithI(lw, L"loop ") || startsWithI(lw, L"alt ") || startsWithI(lw, L"opt ") ||
            startsWithI(lw, L"par ") || startsWithI(lw, L"rect ") || startsWithI(lw, L"critical ")) {
            events.push_back({Event::BlockStart, {}, {}, line});
            continue;
        }
        if (startsWithI(lw, L"else")) {
            events.push_back({Event::BlockElse, {}, {}, line});
            continue;
        }
        if (lw == L"end") {
            events.push_back({Event::BlockEnd, {}, {}, {}});
            continue;
        }
        if (startsWithI(lw, L"note ")) {
            size_t colon = line.find(L':');
            if (colon != std::wstring::npos) {
                std::wstring target = trim(line.substr(5, colon - 5));
                std::wstring tl = lower(target);
                NoteItem ni;
                ni.text = cleanLabel(line.substr(colon + 1));
                if (startsWithI(tl, L"left of ")) { ni.pos = -1; ni.p1 = ni.p2 = ensurePart(trim(target.substr(8))); }
                else if (startsWithI(tl, L"right of ")) { ni.pos = 1; ni.p1 = ni.p2 = ensurePart(trim(target.substr(9))); }
                else if (startsWithI(tl, L"over ")) {
                    ni.pos = 0;
                    std::wstring who = trim(target.substr(5));
                    size_t comma = who.find(L',');
                    if (comma != std::wstring::npos) {
                        ni.p1 = ensurePart(trim(who.substr(0, comma)));
                        ni.p2 = ensurePart(trim(who.substr(comma + 1)));
                    } else {
                        ni.p1 = ni.p2 = ensurePart(who);
                    }
                }
                events.push_back({Event::Note, {}, ni, {}});
            }
            continue;
        }

        // Message arrow
        static const struct { const wchar_t* tok; bool dashed; DiagramScene::ArrowKind ak; } kArrows[] = {
            {L"-->>", true, DiagramScene::ArrowKind::Arrow},
            {L"->>", false, DiagramScene::ArrowKind::Arrow},
            {L"-->", true, DiagramScene::ArrowKind::Arrow},
            {L"->", false, DiagramScene::ArrowKind::Arrow},
            {L"--x", true, DiagramScene::ArrowKind::Cross},
            {L"-x", false, DiagramScene::ArrowKind::Cross},
            {L"--)", true, DiagramScene::ArrowKind::Open},
            {L"-)", false, DiagramScene::ArrowKind::Open},
        };
        for (const auto& ka : kArrows) {
            size_t ap = line.find(ka.tok);
            if (ap != std::wstring::npos) {
                size_t colon = line.find(L':', ap + wcslen(ka.tok));
                std::wstring lhs = trim(line.substr(0, ap));
                std::wstring rhs = colon == std::wstring::npos
                                 ? trim(line.substr(ap + wcslen(ka.tok)))
                                 : trim(line.substr(ap + wcslen(ka.tok), colon - (ap + wcslen(ka.tok))));
                std::wstring msgText = colon == std::wstring::npos ? L"" : cleanLabel(line.substr(colon + 1));
                while (!rhs.empty() && (rhs.front() == L'+' || rhs.front() == L'-')) rhs.erase(rhs.begin());
                if (!lhs.empty() && !rhs.empty()) {
                    Msg m;
                    m.from = ensurePart(lhs);
                    m.to = ensurePart(rhs);
                    m.text = msgText;
                    m.dashed = ka.dashed;
                    m.arrow = ka.ak;
                    events.push_back({Event::Message, std::move(m), {}, {}});
                }
                break;
            }
        }
    }

    if (parts.empty()) return scene;

    const float pad = 18.f;
    const float colGap = 136.f;
    float cx = pad + 48.f;
    for (auto& p : parts) {
        float tw = 0.f, th = 0.f;
        p.tl = makeDiagramText(app, p.label, 13.f, true, 140.f, DWRITE_TEXT_ALIGNMENT_CENTER, &tw, &th);
        p.w = std::max(84.f, tw + 24.f);
        p.h = std::max(34.f, th + 14.f);
        p.cx = cx;
        cx += std::max(colGap, p.w + 36.f);
    }

    float maxBoxH = 34.f;
    for (const auto& p : parts) maxBoxH = std::max(maxBoxH, p.h);
    float y = pad + maxBoxH + 22.f;

    std::vector<float> blockTops;
    std::vector<std::wstring> blockTitles;

    for (const auto& ev : events) {
        if (ev.type == Event::Message) {
            const float x1 = parts[(size_t)ev.msg.from].cx;
            const float x2 = parts[(size_t)ev.msg.to].cx;
            float tw = 0.f, th = 0.f;
            ComPtr<IDWriteTextLayout> ltl;
            if (!ev.msg.text.empty()) {
                ltl = makeDiagramText(app, ev.msg.text, 12.f, false, 180.f,
                                      DWRITE_TEXT_ALIGNMENT_CENTER, &tw, &th);
            }
            DiagramScene::Edge e;
            e.style = ev.msg.dashed ? DiagramScene::EdgeStyle::Dashed : DiagramScene::EdgeStyle::Solid;
            e.endArrow = ev.msg.arrow;
            if (ev.msg.from == ev.msg.to) {
                e.isBezier = true;
                e.pts = {{x1, y}, {x1 + 42.f, y}, {x1 + 42.f, y + 26.f}, {x1, y + 26.f}};
                if (ltl) {
                    e.labelTl = std::move(ltl);
                    e.labelW = tw + 10.f; e.labelH = th + 4.f;
                    e.labelPos = {x1 + 46.f + tw * 0.5f, y + 13.f};
                }
                y += 44.f;
            } else {
                float ay = y + (ltl ? th + 6.f : 8.f);
                e.pts = {{x1, ay}, {x2, ay}};
                if (ltl) {
                    e.labelTl = std::move(ltl);
                    e.labelW = tw + 10.f; e.labelH = th + 4.f;
                    e.labelPos = {(x1 + x2) * 0.5f, ay - th * 0.5f - 6.f};
                }
                y = ay + 24.f;
            }
            scene->edges.push_back(std::move(e));
        } else if (ev.type == Event::Note) {
            float tw = 0.f, th = 0.f;
            auto ntl = makeDiagramText(app, ev.note.text, 11.5f, false, 130.f,
                                       DWRITE_TEXT_ALIGNMENT_CENTER, &tw, &th);
            float nw = std::max(72.f, tw + 18.f), nh = std::max(28.f, th + 12.f);
            float nx = parts[(size_t)ev.note.p1].cx - nw * 0.5f;
            if (ev.note.pos < 0) nx = parts[(size_t)ev.note.p1].cx - nw - 12.f;
            else if (ev.note.pos > 0) nx = parts[(size_t)ev.note.p1].cx + 12.f;
            else if (ev.note.p1 != ev.note.p2)
                nx = (parts[(size_t)ev.note.p1].cx + parts[(size_t)ev.note.p2].cx) * 0.5f - nw * 0.5f;
            DiagramScene::Node nn;
            nn.x = nx; nn.y = y; nn.w = nw; nn.h = nh;
            nn.shape = DiagramScene::NodeShape::Rect;
            nn.accent = 1;
            nn.tl = std::move(ntl);
            scene->nodes.push_back(std::move(nn));
            y += nh + 16.f;
        } else if (ev.type == Event::BlockStart) {
            blockTops.push_back(y - 6.f);
            blockTitles.push_back(ev.blockTitle);
            y += 26.f;
        } else if (ev.type == Event::BlockElse) {
            DiagramScene::Edge sep;
            sep.style = DiagramScene::EdgeStyle::Dashed;
            sep.endArrow = DiagramScene::ArrowKind::Open;
            sep.pts = {{parts.front().cx - 48.f, y}, {parts.back().cx + 48.f, y}};
            scene->edges.push_back(std::move(sep));
            y += 18.f;
        } else if (ev.type == Event::BlockEnd && !blockTops.empty()) {
            float topY = blockTops.back(); blockTops.pop_back();
            std::wstring bt = blockTitles.back(); blockTitles.pop_back();
            DiagramScene::Node frame;
            frame.isSubgraph = true;
            frame.shape = DiagramScene::NodeShape::Frame;
            frame.x = parts.front().cx - parts.front().w * 0.5f - 10.f;
            frame.y = topY;
            frame.w = (parts.back().cx + parts.back().w * 0.5f + 10.f) - frame.x;
            frame.h = (y + 4.f) - topY;
            float tw = 0.f, th = 0.f;
            frame.tl = makeDiagramText(app, bt, 11.5f, true, frame.w - 16.f,
                                       DWRITE_TEXT_ALIGNMENT_LEADING, &tw, &th);
            frame.headerH = th + 6.f;
            scene->subgraphs.push_back(std::move(frame));
            y += 18.f;
        }
    }

    const float lifelineBot = y + 10.f;
    float maxRight = 0.f;
    for (const auto& p : parts) {
        DiagramScene::Edge life;
        life.style = DiagramScene::EdgeStyle::Dashed;
        life.endArrow = DiagramScene::ArrowKind::Open;
        life.pts = {{p.cx, pad + maxBoxH}, {p.cx, lifelineBot}};
        scene->edges.insert(scene->edges.begin(), std::move(life));

        DiagramScene::Node topBox;
        topBox.x = p.cx - p.w * 0.5f; topBox.y = pad; topBox.w = p.w; topBox.h = p.h;
        topBox.shape = DiagramScene::NodeShape::Round;
        if (p.tl) { p.tl->AddRef(); topBox.tl = ComPtr<IDWriteTextLayout>(p.tl.get()); }

        DiagramScene::Node botBox;
        botBox.x = p.cx - p.w * 0.5f; botBox.y = lifelineBot; botBox.w = p.w; botBox.h = p.h;
        botBox.shape = DiagramScene::NodeShape::Round;
        if (p.tl) { p.tl->AddRef(); botBox.tl = ComPtr<IDWriteTextLayout>(p.tl.get()); }

        scene->nodes.push_back(std::move(topBox));
        scene->nodes.push_back(std::move(botBox));
        maxRight = std::max(maxRight, p.cx + p.w * 0.5f);
    }

    scene->w = maxRight + pad;
    scene->h = lifelineBot + maxBoxH + pad;
    scene->valid = true;
    return scene;
}

// ---- State Diagram ----

std::shared_ptr<DiagramScene> parseStateDiagram(App& app, const std::vector<std::wstring>& lines, float maxW) {
    GraphModel g;
    g.dir = GraphModel::TD;
    int starCount = 0;
    for (size_t i = 1; i < lines.size(); ++i) {
        const std::wstring& line = lines[i];
        std::wstring lw = lower(line);
        if (startsWithI(lw, L"direction ")) {
            std::wstring d = lower(trim(line.substr(10)));
            if (d == L"lr") g.dir = GraphModel::LR;
            else if (d == L"rl") g.dir = GraphModel::RL;
            else if (d == L"bt") g.dir = GraphModel::BT;
            continue;
        }
        if (startsWithI(lw, L"state ")) {
            size_t asPos = lower(line).find(L" as ");
            if (asPos != std::wstring::npos) {
                std::wstring lbl = cleanLabel(line.substr(6, asPos - 6));
                std::wstring id = trim(line.substr(asPos + 4));
                g.ensureNode(id, lbl, DiagramScene::NodeShape::Round, true);
            }
            continue;
        }
        size_t ap = line.find(L"-->");
        if (ap != std::wstring::npos) {
            std::wstring lhs = trim(line.substr(0, ap));
            std::wstring rhs = trim(line.substr(ap + 3));
            std::wstring lbl;
            size_t colon = rhs.find(L':');
            if (colon != std::wstring::npos) {
                lbl = cleanLabel(rhs.substr(colon + 1));
                rhs = trim(rhs.substr(0, colon));
            }
            int u = -1, v = -1;
            if (lhs == L"[*]") {
                u = g.ensureNode(L"__start_" + std::to_wstring(++starCount), L" ", DiagramScene::NodeShape::StartDot, true);
            } else {
                u = g.ensureNode(lhs, lhs, DiagramScene::NodeShape::Round);
            }
            if (rhs == L"[*]") {
                v = g.ensureNode(L"__end_" + std::to_wstring(++starCount), L" ", DiagramScene::NodeShape::EndDot, true);
            } else {
                v = g.ensureNode(rhs, rhs, DiagramScene::NodeShape::Round);
            }
            g.edges.push_back({u, v, lbl, DiagramScene::EdgeStyle::Solid, DiagramScene::ArrowKind::Arrow});
        }
    }
    return layoutGraphModel(app, g, maxW);
}

// ---- Pie Chart ----

std::shared_ptr<DiagramScene> parsePieChart(App& app, const std::vector<std::wstring>& lines) {
    auto scene = std::make_shared<DiagramScene>();
    bool showData = false;
    std::wstring title;
    struct SliceData { std::wstring label; double val; };
    std::vector<SliceData> items;

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::wstring& line = lines[i];
        std::wstring lw = lower(line);
        if (i == 0) {
            if (lw.find(L"showdata") != std::wstring::npos) showData = true;
            size_t tp = lw.find(L"title ");
            if (tp != std::wstring::npos) title = cleanLabel(line.substr(tp + 6));
            continue;
        }
        if (startsWithI(lw, L"title ")) { title = cleanLabel(line.substr(6)); continue; }
        size_t colon = line.find(L':');
        if (colon != std::wstring::npos) {
            std::wstring lbl = cleanLabel(line.substr(0, colon));
            wchar_t* ep = nullptr;
            double v = wcstod(trim(line.substr(colon + 1)).c_str(), &ep);
            if (!lbl.empty() && v > 0.0) items.push_back({lbl, v});
        }
    }
    if (items.empty()) return scene;

    double total = 0.0;
    for (const auto& s : items) total += s.val;
    if (total <= 0.0) return scene;

    const float pad = 20.f;
    float yTop = pad;
    float titleW = 0.f, titleH = 0.f;
    if (!title.empty()) {
        scene->titleTl = makeDiagramText(app, title, 15.f, true, 420.f,
                                         DWRITE_TEXT_ALIGNMENT_LEADING, &titleW, &titleH);
        scene->titleX = pad;
        scene->titleY = pad;
        yTop += titleH + 14.f;
    }

    const float radius = 84.f;
    scene->pieRadius = radius;
    scene->pieCenter = {pad + radius, yTop + radius};

    float legX = scene->pieCenter.x + radius + 32.f;
    float legY = yTop + 8.f;
    float maxLegW = 0.f;
    float ang = -90.f;

    for (size_t i = 0; i < items.size(); ++i) {
        float pct = (float)(items[i].val / total * 100.0);
        float sweep = (float)(items[i].val / total * 360.0);
        wchar_t buf[64];
        if (showData) swprintf(buf, 64, L" (%.1f%% · %.4g)", pct, items[i].val);
        else swprintf(buf, 64, L" (%.1f%%)", pct);
        std::wstring text = items[i].label + buf;
        float tw = 0.f, th = 0.f;
        auto ltl = makeDiagramText(app, text, 12.5f, false, 240.f,
                                   DWRITE_TEXT_ALIGNMENT_LEADING, &tw, &th);
        DiagramScene::PieSlice ps;
        ps.startAng = ang;
        ps.sweepAng = sweep;
        ps.colorIdx = (int)(i % 6);
        ps.swatchPos = {legX, legY + 3.f};
        ps.textPos = {legX + 18.f, legY};
        ps.legendTl = std::move(ltl);
        scene->pieSlices.push_back(std::move(ps));
        maxLegW = std::max(maxLegW, 18.f + tw);
        legY += std::max(22.f, th + 6.f);
        ang += sweep;
    }

    scene->w = std::max(scene->pieCenter.x + radius + pad, legX + maxLegW + pad);
    scene->w = std::max(scene->w, pad * 2.f + titleW);
    scene->h = std::max(scene->pieCenter.y + radius + pad, legY + pad);
    scene->valid = true;
    return scene;
}

// ---- ER & Class Diagrams ----

std::shared_ptr<DiagramScene> parseEntityOrClass(App& app, const std::vector<std::wstring>& lines,
                                                   bool isClass, float maxW) {
    GraphModel g;
    g.dir = isClass ? GraphModel::TD : GraphModel::LR;
    std::wstring curBlockId;
    std::wstring curBlockBody;

    for (size_t i = 1; i < lines.size(); ++i) {
        const std::wstring& line = lines[i];
        std::wstring lw = lower(line);
        if (!curBlockId.empty()) {
            if (line == L"}") {
                int idx = g.ensureNode(curBlockId, curBlockId, DiagramScene::NodeShape::Rect, true);
                g.nodes[(size_t)idx].body = curBlockBody;
                curBlockId.clear();
                curBlockBody.clear();
            } else {
                if (!curBlockBody.empty()) curBlockBody += L'\n';
                curBlockBody += line;
            }
            continue;
        }
        if (startsWithI(lw, L"direction ")) {
            std::wstring d = lower(trim(line.substr(10)));
            if (d == L"lr") g.dir = GraphModel::LR;
            else if (d == L"td" || d == L"tb") g.dir = GraphModel::TD;
            continue;
        }
        size_t ob = line.find(L'{');
        if (ob != std::wstring::npos && line.find(L'}') == std::wstring::npos) {
            std::wstring head = trim(line.substr(0, ob));
            if (startsWithI(lower(head), L"class ")) head = trim(head.substr(6));
            curBlockId = head;
            curBlockBody.clear();
            g.ensureNode(curBlockId, curBlockId, DiagramScene::NodeShape::Rect, true);
            continue;
        }
        if (startsWithI(lw, L"class ")) {
            std::wstring cname = trim(line.substr(6));
            g.ensureNode(cname, cname, DiagramScene::NodeShape::Rect, true);
            continue;
        }

        // Parse relationships
        size_t colon = line.find(L':');
        std::wstring relPart = colon == std::wstring::npos ? line : trim(line.substr(0, colon));
        std::wstring lbl = colon == std::wstring::npos ? L"" : cleanLabel(line.substr(colon + 1));

        static const wchar_t* kRelTokens[] = {
            L"<|--", L"--|>", L"*--", L"--*", L"o--", L"--o", L"<..", L"..>",
            L"-->", L"<--", L"--", L"..",
            L"||--o{", L"}o--||", L"||--|{", L"}|--||", L"||--||", L"}o--o{", L"}|--|{",
            L"||..o{", L"}o..||", L"||..|{", L"}|..||"
        };
        for (const wchar_t* tok : kRelTokens) {
            size_t tp = relPart.find(tok);
            if (tp != std::wstring::npos) {
                std::wstring a = trim(relPart.substr(0, tp));
                std::wstring b = trim(relPart.substr(tp + wcslen(tok)));
                // Strip quoted cardinalities from a/b if any
                auto stripCard = [](std::wstring s) {
                    if (!s.empty() && s.back() == L'"') {
                        size_t q = s.rfind(L'"', s.size() - 2);
                        if (q != std::wstring::npos) s = trim(s.substr(0, q));
                    }
                    if (!s.empty() && s.front() == L'"') {
                        size_t q = s.find(L'"', 1);
                        if (q != std::wstring::npos) s = trim(s.substr(q + 1));
                    }
                    return s;
                };
                a = stripCard(a);
                b = stripCard(b);
                if (!a.empty() && !b.empty()) {
                    int u = g.ensureNode(a, a, DiagramScene::NodeShape::Rect);
                    int v = g.ensureNode(b, b, DiagramScene::NodeShape::Rect);
                    GraphEdge ge;
                    ge.from = u; ge.to = v; ge.label = lbl;
                    ge.style = (wcsstr(tok, L"..") != nullptr) ? DiagramScene::EdgeStyle::Dashed : DiagramScene::EdgeStyle::Solid;
                    ge.endArrow = (wcschr(tok, L'>') || wcschr(tok, L'{')) ? DiagramScene::ArrowKind::Arrow : DiagramScene::ArrowKind::Open;
                    g.edges.push_back(std::move(ge));
                }
                break;
            }
        }
    }
    return layoutGraphModel(app, g, maxW);
}

// ---- Mindmap ----

std::shared_ptr<DiagramScene> parseMindmap(App& app, const std::wstring& code, float maxW) {
    GraphModel g;
    g.dir = GraphModel::LR;

    struct StackItem { int indent; int nodeIdx; };
    std::vector<StackItem> stack;
    bool seenHeader = false;
    int seq = 0;

    size_t i = 0;
    while (i < code.size()) {
        size_t nl = code.find(L'\n', i);
        if (nl == std::wstring::npos) nl = code.size();
        std::wstring raw = code.substr(i, nl - i);
        if (!raw.empty() && raw.back() == L'\r') raw.pop_back();
        i = nl + 1;

        int indent = 0;
        while (indent < (int)raw.size() && (raw[(size_t)indent] == L' ' || raw[(size_t)indent] == L'\t'))
            ++indent;
        std::wstring content = trim(raw.substr((size_t)indent));
        if (content.empty() || startsWithI(content, L"%%")) continue;
        if (!seenHeader && lower(content) == L"mindmap") { seenHeader = true; continue; }

        std::wstring lbl;
        DiagramScene::NodeShape sh = DiagramScene::NodeShape::Round;
        bool exp = false;
        std::wstring parsed = parseNodeSpec(L"n_" + content, lbl, sh, exp);
        if (!exp) lbl = cleanLabel(content);
        else (void)parsed;

        int idx = g.ensureNode(L"m" + std::to_wstring(++seq), lbl, sh, true);
        while (!stack.empty() && stack.back().indent >= indent) stack.pop_back();
        if (!stack.empty()) {
            g.edges.push_back({stack.back().nodeIdx, idx, {}, DiagramScene::EdgeStyle::Solid, DiagramScene::ArrowKind::Open});
        }
        stack.push_back({indent, idx});
    }
    return layoutGraphModel(app, g, maxW);
}

// ---- XYChart ----

std::shared_ptr<DiagramScene> parseXYChart(App& app, const std::vector<std::wstring>& lines, float maxW) {
    auto scene = std::make_shared<DiagramScene>();
    std::wstring title;
    std::vector<std::wstring> xLabels;
    struct Series { bool isBar; std::vector<double> vals; };
    std::vector<Series> series;

    auto parseList = [](const std::wstring& s) -> std::vector<std::wstring> {
        size_t lb = s.find(L'['), rb = s.rfind(L']');
        if (lb == std::wstring::npos || rb == std::wstring::npos || rb <= lb) return {};
        std::wstring inner = s.substr(lb + 1, rb - lb - 1);
        std::vector<std::wstring> res;
        size_t p = 0;
        while (p < inner.size()) {
            size_t cm = inner.find(L',', p);
            if (cm == std::wstring::npos) cm = inner.size();
            res.push_back(cleanLabel(inner.substr(p, cm - p)));
            p = cm + 1;
        }
        return res;
    };

    for (size_t i = 1; i < lines.size(); ++i) {
        const std::wstring& line = lines[i];
        std::wstring lw = lower(line);
        if (startsWithI(lw, L"title ")) { title = cleanLabel(line.substr(6)); }
        else if (startsWithI(lw, L"x-axis")) { xLabels = parseList(line); }
        else if (startsWithI(lw, L"bar ") || startsWithI(lw, L"line ")) {
            Series sr;
            sr.isBar = startsWithI(lw, L"bar ");
            for (const auto& tok : parseList(line)) {
                wchar_t* ep = nullptr;
                sr.vals.push_back(wcstod(tok.c_str(), &ep));
            }
            if (!sr.vals.empty()) series.push_back(std::move(sr));
        }
    }
    if (series.empty()) return scene;

    size_t count = xLabels.size();
    double maxVal = 1.0;
    for (const auto& sr : series) {
        count = std::max(count, sr.vals.size());
        for (double v : sr.vals) maxVal = std::max(maxVal, v);
    }
    if (count == 0) return scene;

    const float pad = 20.f;
    float yTop = pad;
    if (!title.empty()) {
        float tw = 0.f, th = 0.f;
        scene->titleTl = makeDiagramText(app, title, 14.5f, true, 420.f,
                                         DWRITE_TEXT_ALIGNMENT_LEADING, &tw, &th);
        scene->titleX = pad; scene->titleY = pad;
        yTop += th + 12.f;
    }

    const float chartW = std::clamp(maxW - 48.f, 260.f, std::max(280.f, (float)count * 64.f));
    const float chartH = 190.f;
    scene->plotRect = rect(pad + 36.f, yTop + 6.f, pad + 36.f + chartW, yTop + 6.f + chartH);

    // Y ticks (0, half, max)
    for (int t = 0; t <= 2; ++t) {
        double v = maxVal * (t * 0.5);
        wchar_t buf[32];
        swprintf(buf, 32, L"%.4g", v);
        float tw = 0.f, th = 0.f;
        auto tl = makeDiagramText(app, buf, 10.5f, false, 34.f, DWRITE_TEXT_ALIGNMENT_TRAILING, &tw, &th);
        float ly = scene->plotRect.bottom - (chartH * t * 0.5f) - th * 0.5f;
        scene->labels.push_back({pad, ly, std::move(tl)});
    }

    const float slotW = chartW / (float)count;
    for (size_t k = 0; k < count; ++k) {
        std::wstring xl = k < xLabels.size() ? xLabels[k] : std::to_wstring(k + 1);
        float tw = 0.f, th = 0.f;
        auto tl = makeDiagramText(app, xl, 11.f, false, slotW, DWRITE_TEXT_ALIGNMENT_CENTER, &tw, &th);
        scene->labels.push_back({scene->plotRect.left + k * slotW, scene->plotRect.bottom + 6.f, std::move(tl)});
    }

    int colorIdx = 0;
    for (const auto& sr : series) {
        if (sr.isBar) {
            float bw = std::clamp(slotW * 0.52f, 12.f, 44.f);
            for (size_t k = 0; k < sr.vals.size(); ++k) {
                float bh = (float)(sr.vals[k] / maxVal) * chartH;
                float bx = scene->plotRect.left + k * slotW + (slotW - bw) * 0.5f;
                scene->bars.push_back({rect(bx, scene->plotRect.bottom - bh, bx + bw, scene->plotRect.bottom), colorIdx});
            }
        } else {
            DiagramScene::ChartLine cl;
            cl.colorIdx = colorIdx;
            for (size_t k = 0; k < sr.vals.size(); ++k) {
                float px = scene->plotRect.left + (k + 0.5f) * slotW;
                float py = scene->plotRect.bottom - (float)(sr.vals[k] / maxVal) * chartH;
                cl.pts.push_back({px, py});
            }
            scene->lines.push_back(std::move(cl));
        }
        colorIdx = (colorIdx + 1) % 6;
    }

    scene->w = scene->plotRect.right + pad;
    scene->h = scene->plotRect.bottom + 32.f;
    scene->valid = true;
    return scene;
}

// ---- Drawing Helpers ----

D2D1_COLOR_F paletteColor(bool dark, int idx) {
    static const unsigned kLight[] = {0x4F7CAC, 0x5B9279, 0xC28B4E, 0x9C6B98, 0x5E8C9E, 0xB86B6B};
    static const unsigned kDark[]  = {0x6EA0D6, 0x6BB592, 0xD49F62, 0xBA87B6, 0x73A8BD, 0xCF7E7E};
    return rgb(dark ? kDark[idx % 6] : kLight[idx % 6]);
}

void drawArrowHead(App& app, D2D1_POINT_2F tip, D2D1_POINT_2F from, DiagramScene::ArrowKind kind,
                   ID2D1Brush* brush) {
    if (kind == DiagramScene::ArrowKind::Open) return;
    float dx = tip.x - from.x, dy = tip.y - from.y;
    float len = std::hypot(dx, dy);
    if (len < 0.01f) return;
    dx /= len; dy /= len;
    float nx = -dy, ny = dx;

    if (kind == DiagramScene::ArrowKind::Dot) {
        app.rt->FillEllipse({tip, 3.5f, 3.5f}, brush);
        return;
    }
    if (kind == DiagramScene::ArrowKind::Cross) {
        app.rt->DrawLine({tip.x - 4.f, tip.y - 4.f}, {tip.x + 4.f, tip.y + 4.f}, brush, 1.5f);
        app.rt->DrawLine({tip.x + 4.f, tip.y - 4.f}, {tip.x - 4.f, tip.y + 4.f}, brush, 1.5f);
        return;
    }

    const float sz = 8.f, halfW = 4.f;
    D2D1_POINT_2F p1{tip.x - dx * sz + nx * halfW, tip.y - dy * sz + ny * halfW};
    D2D1_POINT_2F p2{tip.x - dx * sz - nx * halfW, tip.y - dy * sz - ny * halfW};
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (SUCCEEDED(app.d2d->CreatePathGeometry(path.put())) && SUCCEEDED(path->Open(sink.put()))) {
        sink->BeginFigure(tip, D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(p1);
        sink->AddLine(p2);
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        app.rt->FillGeometry(path.get(), brush);
    }
}

void drawDiagramNode(App& app, const DiagramScene::Node& n) {
    D2D1_RECT_F r = rect(n.x, n.y, n.x + n.w, n.y + n.h);
    if (n.isSubgraph) {
        D2D1_ROUNDED_RECT rr = {r, 10.f, 10.f};
        ComPtr<ID2D1SolidColorBrush> fillBr;
        D2D1_COLOR_F sc = app.th.surface;
        sc.a = 0.55f;
        app.rt->CreateSolidColorBrush(sc, fillBr.put());
        app.rt->FillRoundedRectangle(rr, fillBr ? fillBr.get() : app.brSurface.get());
        app.rt->DrawRoundedRectangle(rr, app.brBorder.get(), 1.f);
        if (n.tl) {
            app.rt->DrawTextLayout({n.x + 10.f, n.y + 6.f}, n.tl.get(), app.brMuted.get());
        }
        return;
    }

    if (n.shape == DiagramScene::NodeShape::StartDot) {
        D2D1_POINT_2F c{n.x + n.w * 0.5f, n.y + n.h * 0.5f};
        app.rt->FillEllipse({c, 8.f, 8.f}, app.brText.get());
        return;
    }
    if (n.shape == DiagramScene::NodeShape::EndDot) {
        D2D1_POINT_2F c{n.x + n.w * 0.5f, n.y + n.h * 0.5f};
        app.rt->DrawEllipse({c, 9.5f, 9.5f}, app.brText.get(), 1.5f);
        app.rt->FillEllipse({c, 5.5f, 5.5f}, app.brText.get());
        return;
    }

    ID2D1Brush* fill = n.accent ? app.brSurface.get() : app.brBg.get();
    ID2D1Brush* stroke = app.brFaint.get();

    if (n.shape == DiagramScene::NodeShape::Diamond) {
        float cx = n.x + n.w * 0.5f, cy = n.y + n.h * 0.5f;
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(app.d2d->CreatePathGeometry(path.put())) && SUCCEEDED(path->Open(sink.put()))) {
            sink->BeginFigure({cx, n.y}, D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine({n.x + n.w, cy});
            sink->AddLine({cx, n.y + n.h});
            sink->AddLine({n.x, cy});
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            app.rt->FillGeometry(path.get(), fill);
            app.rt->DrawGeometry(path.get(), stroke, 1.25f);
        }
    } else if (n.shape == DiagramScene::NodeShape::Circle) {
        D2D1_ELLIPSE el{{n.x + n.w * 0.5f, n.y + n.h * 0.5f}, n.w * 0.5f, n.h * 0.5f};
        app.rt->FillEllipse(el, fill);
        app.rt->DrawEllipse(el, stroke, 1.25f);
    } else if (n.shape == DiagramScene::NodeShape::Hexagon) {
        float cut = std::min(14.f, n.w * 0.18f), cy = n.y + n.h * 0.5f;
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(app.d2d->CreatePathGeometry(path.put())) && SUCCEEDED(path->Open(sink.put()))) {
            sink->BeginFigure({n.x + cut, n.y}, D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine({n.x + n.w - cut, n.y});
            sink->AddLine({n.x + n.w, cy});
            sink->AddLine({n.x + n.w - cut, n.y + n.h});
            sink->AddLine({n.x + cut, n.y + n.h});
            sink->AddLine({n.x, cy});
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            app.rt->FillGeometry(path.get(), fill);
            app.rt->DrawGeometry(path.get(), stroke, 1.25f);
        }
    } else {
        float rad = (n.shape == DiagramScene::NodeShape::Stadium) ? (n.h * 0.5f)
                  : (n.shape == DiagramScene::NodeShape::Rect) ? 4.f : 8.f;
        D2D1_ROUNDED_RECT rr = {r, rad, rad};
        app.rt->FillRoundedRectangle(rr, fill);
        app.rt->DrawRoundedRectangle(rr, stroke, 1.25f);
        if (n.shape == DiagramScene::NodeShape::Subroutine) {
            app.rt->DrawLine({n.x + 8.f, n.y}, {n.x + 8.f, n.y + n.h}, stroke, 1.f);
            app.rt->DrawLine({n.x + n.w - 8.f, n.y}, {n.x + n.w - 8.f, n.y + n.h}, stroke, 1.f);
        } else if (n.shape == DiagramScene::NodeShape::Cylinder) {
            app.rt->DrawEllipse({{n.x + n.w * 0.5f, n.y + 5.f}, n.w * 0.5f, 5.f}, stroke, 1.f);
        }
    }

    if (n.bodyTl && n.headerH > 0.f) {
        app.rt->DrawLine({n.x, n.y + n.headerH}, {n.x + n.w, n.y + n.headerH}, app.brBorder.get(), 1.f);
        if (n.tl) {
            DWRITE_TEXT_METRICS m = {};
            n.tl->GetMetrics(&m);
            app.rt->DrawTextLayout({n.x + (n.w - m.layoutWidth) * 0.5f, n.y + 6.f}, n.tl.get(), app.brText.get());
        }
        app.rt->DrawTextLayout({n.x + 12.f, n.y + n.headerH + 6.f}, n.bodyTl.get(), app.brText.get());
    } else if (n.tl) {
        DWRITE_TEXT_METRICS m = {};
        n.tl->GetMetrics(&m);
        float ty = n.y + (n.h - m.height) * 0.5f;
        float tx = n.x + (n.w - m.layoutWidth) * 0.5f;
        app.rt->DrawTextLayout({tx, ty}, n.tl.get(), app.brText.get());
    }
}

}  // namespace

std::shared_ptr<DiagramScene> layoutDiagram(App& app, const std::wstring& code, float maxW) {
    auto lines = preprocessLines(code);
    auto empty = std::make_shared<DiagramScene>();
    if (lines.empty()) return empty;

    std::wstring h = lower(lines[0]);
    if (startsWithI(h, L"flowchart") || startsWithI(h, L"graph")) {
        return parseFlowchart(app, lines, maxW);
    }
    if (startsWithI(h, L"sequencediagram")) {
        return parseSequenceDiagram(app, lines);
    }
    if (startsWithI(h, L"statediagram")) {
        return parseStateDiagram(app, lines, maxW);
    }
    if (startsWithI(h, L"pie")) {
        return parsePieChart(app, lines);
    }
    if (startsWithI(h, L"erdiagram")) {
        return parseEntityOrClass(app, lines, false, maxW);
    }
    if (startsWithI(h, L"classdiagram")) {
        return parseEntityOrClass(app, lines, true, maxW);
    }
    if (startsWithI(h, L"mindmap")) {
        return parseMindmap(app, code, maxW);
    }
    if (startsWithI(h, L"xychart")) {
        return parseXYChart(app, lines, maxW);
    }
    return empty;
}

void drawDiagram(App& app, const DiagramScene& scene, float x, float y, float scale) {
    if (!app.rt || !scene.valid) return;

    D2D1_MATRIX_3X2_F prev;
    app.rt->GetTransform(&prev);
    D2D1_MATRIX_3X2_F tr = D2D1::Matrix3x2F::Scale(scale, scale, {0.f, 0.f}) *
                           D2D1::Matrix3x2F::Translation(x, y) * prev;
    app.rt->SetTransform(tr);

    ComPtr<ID2D1StrokeStyle> dashedStyle;
    D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
        D2D1_LINE_JOIN_ROUND, 10.f, D2D1_DASH_STYLE_CUSTOM, 0.f);
    const float dashes[2] = {4.f, 3.5f};
    app.d2d->CreateStrokeStyle(&sp, dashes, 2, dashedStyle.put());

    if (scene.titleTl) {
        app.rt->DrawTextLayout({scene.titleX, scene.titleY}, scene.titleTl.get(), app.brText.get());
    }

    for (const auto& sg : scene.subgraphs) drawDiagramNode(app, sg);

    // Edges
    for (const auto& e : scene.edges) {
        if (e.pts.size() < 2) continue;
        float sw = (e.style == DiagramScene::EdgeStyle::Thick) ? 2.2f : 1.35f;
        ID2D1StrokeStyle* ss = (e.style == DiagramScene::EdgeStyle::Dashed) ? dashedStyle.get() : nullptr;

        if (e.isBezier && e.pts.size() == 4) {
            ComPtr<ID2D1PathGeometry> path;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(app.d2d->CreatePathGeometry(path.put())) && SUCCEEDED(path->Open(sink.put()))) {
                sink->BeginFigure(e.pts[0], D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddBezier({e.pts[1], e.pts[2], e.pts[3]});
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->Close();
                app.rt->DrawGeometry(path.get(), app.brMuted.get(), sw, ss);
            }
            drawArrowHead(app, e.pts[3], e.pts[2], e.endArrow, app.brMuted.get());
            drawArrowHead(app, e.pts[0], e.pts[1], e.startArrow, app.brMuted.get());
        } else {
            for (size_t k = 0; k + 1 < e.pts.size(); ++k)
                app.rt->DrawLine(e.pts[k], e.pts[k + 1], app.brMuted.get(), sw, ss);
            drawArrowHead(app, e.pts.back(), e.pts[e.pts.size() - 2], e.endArrow, app.brMuted.get());
            drawArrowHead(app, e.pts.front(), e.pts[1], e.startArrow, app.brMuted.get());
        }

        if (e.labelTl) {
            D2D1_ROUNDED_RECT pill = {
                rect(e.labelPos.x - e.labelW * 0.5f, e.labelPos.y - e.labelH * 0.5f,
                     e.labelPos.x + e.labelW * 0.5f, e.labelPos.y + e.labelH * 0.5f),
                5.f, 5.f
            };
            app.rt->FillRoundedRectangle(pill, app.brBg.get());
            app.rt->DrawRoundedRectangle(pill, app.brBorder.get(), 0.8f);
            DWRITE_TEXT_METRICS m = {};
            e.labelTl->GetMetrics(&m);
            app.rt->DrawTextLayout({pill.rect.left + (e.labelW - m.layoutWidth) * 0.5f,
                                    pill.rect.top + (e.labelH - m.height) * 0.5f},
                                   e.labelTl.get(), app.brMuted.get());
        }
    }

    // Nodes
    for (const auto& n : scene.nodes) drawDiagramNode(app, n);

    // Pie slices
    if (!scene.pieSlices.empty() && scene.pieRadius > 0.f) {
        const float deg2rad = 3.14159265f / 180.f;
        for (const auto& ps : scene.pieSlices) {
            ComPtr<ID2D1SolidColorBrush> sbr;
            app.rt->CreateSolidColorBrush(paletteColor(app.themeDark, ps.colorIdx), sbr.put());
            if (ps.sweepAng >= 359.5f) {
                app.rt->FillEllipse({scene.pieCenter, scene.pieRadius, scene.pieRadius},
                                    sbr ? sbr.get() : app.brMuted.get());
            } else {
                float a0 = ps.startAng * deg2rad;
                float a1 = (ps.startAng + ps.sweepAng) * deg2rad;
                D2D1_POINT_2F p0{scene.pieCenter.x + scene.pieRadius * std::cos(a0),
                                 scene.pieCenter.y + scene.pieRadius * std::sin(a0)};
                D2D1_POINT_2F p1{scene.pieCenter.x + scene.pieRadius * std::cos(a1),
                                 scene.pieCenter.y + scene.pieRadius * std::sin(a1)};
                ComPtr<ID2D1PathGeometry> path;
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(app.d2d->CreatePathGeometry(path.put())) && SUCCEEDED(path->Open(sink.put()))) {
                    sink->BeginFigure(scene.pieCenter, D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLine(p0);
                    sink->AddArc({p1, {scene.pieRadius, scene.pieRadius}, 0.f,
                                  D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                  ps.sweepAng > 180.f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL});
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    app.rt->FillGeometry(path.get(), sbr ? sbr.get() : app.brMuted.get());
                    app.rt->DrawGeometry(path.get(), app.brBg.get(), 1.5f);
                }
            }
            app.rt->FillRoundedRectangle(
                {rect(ps.swatchPos.x, ps.swatchPos.y, ps.swatchPos.x + 11.f, ps.swatchPos.y + 11.f), 3.f, 3.f},
                sbr ? sbr.get() : app.brMuted.get());
            if (ps.legendTl) app.rt->DrawTextLayout(ps.textPos, ps.legendTl.get(), app.brText.get());
        }
    }

    // XYChart
    if (scene.plotRect.right > scene.plotRect.left) {
        app.rt->DrawLine({scene.plotRect.left, scene.plotRect.top},
                         {scene.plotRect.left, scene.plotRect.bottom}, app.brFaint.get(), 1.2f);
        app.rt->DrawLine({scene.plotRect.left, scene.plotRect.bottom},
                         {scene.plotRect.right, scene.plotRect.bottom}, app.brFaint.get(), 1.2f);
        for (const auto& b : scene.bars) {
            ComPtr<ID2D1SolidColorBrush> bbr;
            app.rt->CreateSolidColorBrush(paletteColor(app.themeDark, b.colorIdx), bbr.put());
            app.rt->FillRoundedRectangle({b.rc, 4.f, 4.f}, bbr ? bbr.get() : app.brMuted.get());
        }
        for (const auto& ln : scene.lines) {
            if (ln.pts.size() < 2) continue;
            ComPtr<ID2D1SolidColorBrush> lbr;
            app.rt->CreateSolidColorBrush(paletteColor(app.themeDark, ln.colorIdx), lbr.put());
            ID2D1Brush* br = lbr ? lbr.get() : app.brText.get();
            for (size_t k = 0; k + 1 < ln.pts.size(); ++k)
                app.rt->DrawLine(ln.pts[k], ln.pts[k + 1], br, 2.f);
            for (const auto& pt : ln.pts) app.rt->FillEllipse({pt, 3.5f, 3.5f}, br);
        }
        for (const auto& lb : scene.labels) {
            if (lb.tl) app.rt->DrawTextLayout({lb.x, lb.y}, lb.tl.get(), app.brMuted.get());
        }
    }

    app.rt->SetTransform(prev);
}
