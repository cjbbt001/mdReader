#pragma once
#include "common.h"
#include <memory>
#include <string>
#include <vector>

struct App;

struct MathBox {
    enum class Color { Text, Muted };

    struct TextItem {
        float x = 0.f, y = 0.f;
        ComPtr<IDWriteTextLayout> tl;
        Color color = Color::Text;
    };

    struct LineItem {
        float x1 = 0.f, y1 = 0.f, x2 = 0.f, y2 = 0.f, thickness = 1.f;
        Color color = Color::Text;
    };

    struct PolyItem {
        std::vector<D2D1_POINT_2F> pts;
        float thickness = 1.f;
        bool closed = false;
        bool fill = false;
        Color color = Color::Text;
    };

    struct ChildItem {
        float x = 0.f, y = 0.f;
        std::shared_ptr<MathBox> box;
    };

    float w = 0.f;
    float ascent = 0.f;
    float descent = 0.f;

    std::vector<TextItem> texts;
    std::vector<LineItem> lines;
    std::vector<PolyItem> polys;
    std::vector<ChildItem> children;
};

std::shared_ptr<MathBox> layoutMath(App& app, const std::wstring& tex, float fontSize, bool display);
void drawMathBox(App& app, const MathBox& box, float x, float y, float scale = 1.f);
ComPtr<IDWriteInlineObject> makeInlineMathObject(App& app, const std::wstring& tex, float fontSize,
                                                 float* outHeight = nullptr);
