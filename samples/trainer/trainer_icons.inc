// Chiev VI's menu icons (drawn for Chiev VI, GPL-3.0-or-later like the rest). 24x24 SVGs, white strokes: the menu tints
// them like the text. The trainer writes them to shvi\images\icons\ (TrainerIcons::Write) and the core draws them.
struct MenuIcon { const char* name; const char* svg; };
#define CHIEV_SVG(body) "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"#ffffff\" stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\">" body "</svg>"
inline constexpr MenuIcon kMenuIcons[] = {
    {"player", CHIEV_SVG("<circle cx=\"12\" cy=\"8\" r=\"4\"/><path d=\"M4 21c0-4.4 3.6-7 8-7s8 2.6 8 7\"/>")},
    {"police", CHIEV_SVG("<path d=\"M12 2l8 3v6c0 5-3.4 9.3-8 11-4.6-1.7-8-6-8-11V5z\"/><path d=\"M12 8l1.2 2.5 2.8.4-2 2 .5 2.8-2.5-1.3-2.5 1.3.5-2.8-2-2 2.8-.4z\"/>")},
    {"appearance", CHIEV_SVG("<path d=\"M8 3l-5 3 2 4 2-1v12h10V9l2 1 2-4-5-3c0 1.7-1.3 3-3 3s-3-1.3-3-3z\"/>")},
    {"animations", CHIEV_SVG("<circle cx=\"12\" cy=\"4\" r=\"2\"/><path d=\"M12 6v7l-4 7M12 13l4 7M6 9l6 1 6-3\"/>")},
    {"gym", CHIEV_SVG("<path d=\"M6 7v10M18 7v10M3 10v4M21 10v4M6 12h12\"/>")},
    {"weapons", CHIEV_SVG("<circle cx=\"12\" cy=\"12\" r=\"7\"/><circle cx=\"12\" cy=\"12\" r=\"2\"/><path d=\"M12 2v4M12 18v4M2 12h4M18 12h4\"/>")},
    {"vehicle", CHIEV_SVG("<path d=\"M3 16v-4l2-5h14l2 5v4z\"/><path d=\"M3 12h18\"/><circle cx=\"7\" cy=\"17\" r=\"2\"/><circle cx=\"17\" cy=\"17\" r=\"2\"/>")},
    {"tuning", CHIEV_SVG("<path d=\"M14.5 5.5a4 4 0 0 0 5 5L21 12l-9 9-3-3 9-9-1.5-1.5a4 4 0 0 0-5-5L14 4z\"/><path d=\"M3 21l4-4\"/>")},
    {"spawn", CHIEV_SVG("<circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M12 8v8M8 12h8\"/>")},
    {"teleport", CHIEV_SVG("<path d=\"M12 22s7-6.2 7-12a7 7 0 0 0-14 0c0 5.8 7 12 7 12z\"/><circle cx=\"12\" cy=\"10\" r=\"2.5\"/>")},
    {"time", CHIEV_SVG("<circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M12 7v5l3 2\"/>")},
    {"weather", CHIEV_SVG("<path d=\"M7 18h10a4 4 0 0 0 0-8 6 6 0 0 0-11.6 1.6A3.3 3.3 0 0 0 7 18z\"/><path d=\"M9 21l1-2M13 21l1-2\"/>")},
    {"world", CHIEV_SVG("<circle cx=\"12\" cy=\"12\" r=\"9\"/><path d=\"M3 12h18M12 3c2.5 2.7 3.8 5.7 3.8 9s-1.3 6.3-3.8 9c-2.5-2.7-3.8-5.7-3.8-9S9.5 5.7 12 3z\"/>")},
    {"money", CHIEV_SVG("<rect x=\"2\" y=\"6\" width=\"20\" height=\"12\" rx=\"2\"/><circle cx=\"12\" cy=\"12\" r=\"2.5\"/>")},
    {"npcs", CHIEV_SVG("<circle cx=\"9\" cy=\"8\" r=\"3\"/><path d=\"M3 20c0-3.3 2.7-6 6-6s6 2.7 6 6\"/><circle cx=\"17\" cy=\"9\" r=\"2.5\"/><path d=\"M16 14.2c2.9.4 5 2.9 5 5.8\"/>")},
    {"mission", CHIEV_SVG("<path d=\"M5 21V4\"/><path d=\"M5 4h12l-2.5 4 2.5 4H5\"/>")},
    {"misc", CHIEV_SVG("<path d=\"M4 6h10M18 6h2M4 12h4M12 12h8M4 18h12M20 18h0\"/><circle cx=\"16\" cy=\"6\" r=\"2\"/><circle cx=\"10\" cy=\"12\" r=\"2\"/><circle cx=\"18\" cy=\"18\" r=\"2\"/>")},
    {"beta", CHIEV_SVG("<path d=\"M9 3h6M10 3v6l-5 9a2 2 0 0 0 1.8 3h10.4a2 2 0 0 0 1.8-3l-5-9V3\"/><path d=\"M7.5 15h9\"/>")},
    {"spawnvehicle", CHIEV_SVG("<path d=\"M3 17v-4l2-5h9l2 5v4z\"/><circle cx=\"7\" cy=\"18\" r=\"1.6\"/><circle cx=\"13\" cy=\"18\" r=\"1.6\"/><path d=\"M19 3v6M16 6h6\"/>")},
    {"settings", CHIEV_SVG("<circle cx=\"12\" cy=\"12\" r=\"3\"/><path d=\"M12 2v3M12 19v3M2 12h3M19 12h3M4.9 4.9l2.1 2.1M17 17l2.1 2.1M4.9 19.1L7 17M17 7l2.1-2.1\"/>")},
};
#undef CHIEV_SVG
