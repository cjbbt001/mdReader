#pragma once

enum class ZoomPart { None, Decrease, Increase, Reset };

struct ZoomPopupState {
    bool open = false;
    ZoomPart hover = ZoomPart::None;
};
