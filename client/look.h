// The game's own paper look, shared by the server browser and the toasts. The start screen draws
// its site register on cream clipboard paper and its job ticket on yellow paper, in dark-brown
// ink, with Roboto for headings and buttons and Courier Prime for typed fields, and marks the
// chosen site with a red pencil circle. The colours are sampled from the game's start screen.
#pragma once
#include <windows.h>

namespace dt::client::look {

// Clipboard paper (the site register, settings).
constexpr COLORREF kPaperTop = RGB(240, 231, 209);
constexpr COLORREF kPaperBottom = RGB(231, 220, 193);
constexpr COLORREF kPaperRule = RGB(233, 223, 199);  // the faint ruling
constexpr COLORREF kPaperField = RGB(247, 241, 226); // a box to type in
constexpr COLORREF kShade = RGB(221, 208, 178);      // the grey label band, hover

// Ticket paper (the job ticket, the game's message notes).
constexpr COLORREF kTicketTop = RGB(241, 227, 166);
constexpr COLORREF kTicketBottom = RGB(225, 207, 136);
constexpr COLORREF kTicketRule = RGB(233, 218, 154);

// Ink and pencil.
constexpr COLORREF kInk = RGB(42, 35, 24);
constexpr COLORREF kInkHover = RGB(84, 72, 54);
constexpr COLORREF kMuted = RGB(110, 99, 80);
constexpr COLORREF kFaint = RGB(176, 164, 140);  // disabled, light rules
constexpr COLORREF kRed = RGB(190, 46, 36);
constexpr COLORREF kGreen = RGB(46, 120, 58);
constexpr COLORREF kOchre = RGB(162, 104, 14);

// The clipboard's clip and board.
constexpr COLORREF kClip = RGB(132, 131, 126);
constexpr COLORREF kClipSlot = RGB(74, 73, 70);
constexpr COLORREF kClipEdge = RGB(54, 53, 50);
constexpr COLORREF kBoard = RGB(46, 41, 35);

enum class Face { Head, Body, Type };  // Roboto Bold, Roboto Regular, Courier Prime

// Registers the fonts version.dll carries for this process (once). Without them, Face::Head and
// Face::Body fall back to Segoe UI and Face::Type to Consolas.
void LoadFonts();
// A font `px` pixels high (cell height), to be deleted by the caller.
HFONT MakeFont(Face face, int px);

void Fill(HDC dc, const RECT& r, COLORREF c);
// Paper: a top-to-bottom shade with a faint grid every `step` pixels (0 = none).
void Paper(HDC dc, const RECT& r, COLORREF top, COLORREF bottom, COLORREF rule, int step);

}  // namespace dt::client::look
