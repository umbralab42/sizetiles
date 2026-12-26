#pragma once
#include "core.h"

struct Box {
    float x, y, w, h;
    bool has(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

struct Item {
    Box r;
    u32 node;
    u8 depth;       // 1 for direct children of the view
    bool leaf;      // drawn as a solid block (file, or a folder too small to open)
    bool header;    // folder with a caption strip
};

struct MapStyle { float pad, header, minSide; };

// Squarified treemap of everything under `view`. Parents precede their children,
// so the last item containing a point is the deepest one.
void layoutMap(const Tree& t, u32 view, Box area, const MapStyle& s, std::vector<Item>& out);
