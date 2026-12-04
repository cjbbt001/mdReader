#pragma once
#include "common.h"
#include "doc.h"
#include <memory>

struct MathBox;
struct DiagramScene;

struct Item {
    int blockIndex = 0;
    BKind kind = BKind::Para;
    float y = 0, h = 0, x = 0, w = 0;
    ComPtr<IDWriteTextLayout> tl;

    int quoteDepth = 0;
    float baseline = 20.f;
    float codePadY = 12.f;
    std::wstring marker;
    std::wstring imgPath;

    // Table / horizontal scroll container
    std::vector<ComPtr<IDWriteTextLayout>> cells;
    std::vector<float> colX, colW, rowY, rowH;
    int rows = 0, cols = 0, headerRows = 0;
    float tableW = 0.f;
    float scrollBarH = 0.f;

    // Math & Diagram
    std::shared_ptr<MathBox> math;
    std::shared_ptr<DiagramScene> diagram;
    float renderScale = 1.f;
};

struct PreviewEdit {
    ComPtr<IDWriteTextLayout> text, prefix;
    int block = -1;
    bool replacesBlock = false;
    UINT32 prefixLength = 0;
    UINT32 compStart = 0, compLen = 0;
    float x = 0.f, y = 0.f, w = 0.f, h = 0.f, lineHeight = 0.f, prefixX = 0.f, extra = 0.f;
};

struct Layout {
    std::vector<Item> items;
    std::vector<float> blockY;
    size_t next = 0;
    PreviewEdit edit;
    float contentH = 0.f, heightFloor = 0.f;
    bool done = false;
};

struct App;

void layoutReset(App& app);
void layoutStep(App& app, float untilY, int budgetMs);
void updateDocumentLayout(App& app, Doc doc);
void clearPreviewLayout(App& app);
void layoutPreviewEditor(App& app);
void reflowAnchor(App& app);
int blockAtScroll(const App& app);
