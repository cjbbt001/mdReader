#pragma once
#include "common.h"
#include <memory>
#include <string>
#include <vector>

struct App;

struct DiagramScene {
    enum class NodeShape {
        Rect, Round, Stadium, Circle, Diamond, Cylinder, Hexagon, Subroutine,
        StartDot, EndDot, Frame
    };
    enum class EdgeStyle { Solid, Dashed, Thick };
    enum class ArrowKind { Arrow, Open, Dot, Cross };

    struct Node {
        float x = 0.f, y = 0.f, w = 0.f, h = 0.f;
        NodeShape shape = NodeShape::Round;
        int accent = 0; // 0 neutral, 1..5 subtle accent
        ComPtr<IDWriteTextLayout> tl;
        ComPtr<IDWriteTextLayout> bodyTl;
        float headerH = 0.f;
        bool isSubgraph = false;
    };

    struct Edge {
        std::vector<D2D1_POINT_2F> pts; // 4 pts = cubic bezier, 2 pts = line, else polyline
        bool isBezier = false;
        EdgeStyle style = EdgeStyle::Solid;
        ArrowKind endArrow = ArrowKind::Arrow;
        ArrowKind startArrow = ArrowKind::Open;
        D2D1_POINT_2F labelPos = {};
        float labelW = 0.f, labelH = 0.f;
        ComPtr<IDWriteTextLayout> labelTl;
    };

    struct PieSlice {
        float startAng = 0.f, sweepAng = 0.f;
        int colorIdx = 0;
        ComPtr<IDWriteTextLayout> legendTl;
        D2D1_POINT_2F swatchPos = {};
        D2D1_POINT_2F textPos = {};
    };

    struct ChartBar { D2D1_RECT_F rc; int colorIdx = 0; };
    struct ChartLine { std::vector<D2D1_POINT_2F> pts; int colorIdx = 0; };
    struct AxisLabel { float x = 0.f, y = 0.f; ComPtr<IDWriteTextLayout> tl; };

    float w = 0.f, h = 0.f;
    bool valid = false;
    ComPtr<IDWriteTextLayout> titleTl;
    float titleX = 0.f, titleY = 0.f;

    std::vector<Node> subgraphs;
    std::vector<Node> nodes;
    std::vector<Edge> edges;
    std::vector<PieSlice> pieSlices;
    D2D1_POINT_2F pieCenter = {};
    float pieRadius = 0.f;
    std::vector<ChartBar> bars;
    std::vector<ChartLine> lines;
    std::vector<AxisLabel> labels;
    D2D1_RECT_F plotRect = {};
};

std::shared_ptr<DiagramScene> layoutDiagram(App& app, const std::wstring& code, float maxW);
void drawDiagram(App& app, const DiagramScene& scene, float x, float y, float scale = 1.f);
