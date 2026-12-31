#include "ChatWindow.h"

#include "BitmapFont.h"

#include <raylib.h>
// raygui is a single-header STB-style library — the implementation must
// be defined in exactly one translation unit; this is that one.
#define RAYGUI_IMPLEMENTATION
#include <raygui.h>

#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <thread>
#include <vector>

namespace wikitray {

namespace {
constexpr int kPadding = 10;
constexpr int kInputHeight = 34;
constexpr int kButtonWidth = 70;
constexpr int kPresetButtonHeight = 30;
constexpr int kPresetGap = 6;
// Terminus (TTF) Bold at 18 pt on a 96 dpi screen, as a terminal shows it
// without antialiasing: the font's own 24 px bitmap strike, a 12x24 cell.
constexpr const char* kFontFile = "TerminusTTF-Bold.ttf";
constexpr int kFontSize = 24;
constexpr int kLineHeight = kFontSize;
constexpr int kLabelHeight = kFontSize + 4;
constexpr float kTextSpacing = 0.0f;
constexpr int kMessagePrefixWidth = 2;

// Terminal green-on-black palette.
constexpr Color kBg{8, 8, 8, 255};
constexpr Color kGreen{51, 255, 68, 255};
constexpr Color kGreenDim{0, 160, 32, 255};
constexpr Color kAmberError{255, 176, 0, 255};
constexpr Color kGreenBright{170, 255, 170, 255};
constexpr Color kCodeBg{0, 48, 12, 255};

constexpr int kBoxHorizontal = 0x2500;
constexpr int kBoxVertical = 0x2502;
constexpr int kBoxCross = 0x253C;

bool isDrawnBoxGlyph(int codepoint) {
  return codepoint == kBoxHorizontal || codepoint == kBoxVertical || codepoint == kBoxCross;
}

// Finds a bundled resource (next to the running binary, for an installed/
// AppImage layout; falling back to the source tree's own resources/ dir
// for a dev build run straight out of tray-app/build/).
std::string findResourcePath(const std::string& name) {
  char exePath[4096];
  const ssize_t len = readlink("/proc/self/exe", exePath, sizeof(exePath) - 1);
  if (len > 0) {
    exePath[len] = '\0';
    const std::filesystem::path candidate =
        std::filesystem::path(exePath).parent_path() / "resources" / name;
    if (std::filesystem::exists(candidate)) {
      return candidate.string();
    }
  }
#ifdef WIKI_TRAY_SOURCE_RESOURCES_DIR
  const std::filesystem::path devCandidate =
      std::filesystem::path(WIKI_TRAY_SOURCE_RESOURCES_DIR) / name;
  if (std::filesystem::exists(devCandidate)) {
    return devCandidate.string();
  }
#endif
  return name;
}

Font loadEmbeddedFont(const char* fileName) {
  // ASCII + Latin-1 Supplement + Cyrillic — covers the agent's own
  // replies, which may be in Ukrainian (see .notes/tray-app-design.md:
  // raylib's own default font only has 224 glyphs and no Cyrillic at
  // all, which would render every Ukrainian reply as boxes).
  std::vector<int> codepoints;
  for (int cp = 0x20; cp <= 0xFF; ++cp) codepoints.push_back(cp);
  for (int cp = 0x400; cp <= 0x4FF; ++cp) codepoints.push_back(cp);
  // General Punctuation block: em/en dash, smart quotes, ellipsis — all
  // of which show up in plain English/Ukrainian prose (including this
  // app's own error messages).
  for (int cp = 0x2010; cp <= 0x2027; ++cp) codepoints.push_back(cp);
  // Arrows. Box drawing is left out: the table and rule glyphs are drawn
  // as lines (drawBoxGlyph).
  for (int cp = 0x2190; cp <= 0x21FF; ++cp) codepoints.push_back(cp);

  const std::string path = findResourcePath(fileName);
  Font font = loadBitmapStrikeFont(path, kFontSize, codepoints);
  if (font.texture.id == 0) {
    // Embedded font genuinely missing — fall back rather than crash, but
    // this means Cyrillic text will render as boxes again.
    return GetFontDefault();
  }
  SetTextureFilter(font.texture, TEXTURE_FILTER_POINT);
  return font;
}

void applyTerminalStyle() {
  const int bg = ColorToInt(kBg);
  const int green = ColorToInt(kGreen);
  const int greenDim = ColorToInt(kGreenDim);

  for (int control : {DEFAULT, BUTTON, TEXTBOX, LABEL}) {
    GuiSetStyle(control, BASE_COLOR_NORMAL, bg);
    GuiSetStyle(control, BASE_COLOR_FOCUSED, bg);
    // raygui draws a TEXTBOX in STATE_PRESSED for its whole editMode
    // (not just while the mouse button is physically down), so this
    // must default to the normal black-on-green look too, or an
    // actively-focused input box renders as a solid green block.
    GuiSetStyle(control, BASE_COLOR_PRESSED, bg);
    GuiSetStyle(control, BORDER_COLOR_NORMAL, greenDim);
    GuiSetStyle(control, BORDER_COLOR_FOCUSED, green);
    GuiSetStyle(control, BORDER_COLOR_PRESSED, green);
    GuiSetStyle(control, TEXT_COLOR_NORMAL, green);
    GuiSetStyle(control, TEXT_COLOR_FOCUSED, green);
    GuiSetStyle(control, TEXT_COLOR_PRESSED, green);
  }
  // Only a genuinely clicked BUTTON gets the inverted "cursor block"
  // look (solid green fill, dark text) — TEXTBOX's pressed state means
  // "being edited," not "clicked," so it must stay the normal style.
  GuiSetStyle(BUTTON, BASE_COLOR_PRESSED, green);
  GuiSetStyle(BUTTON, TEXT_COLOR_PRESSED, bg);
}

const char* errorLabel(AgentError error) {
  switch (error) {
    case AgentError::Unauthorized:
      return "Auth failed — token revoked, or agent access is off for it.";
    case AgentError::ServiceUnavailable:
      return "Server has no LLM configured right now.";
    case AgentError::RateLimited:
      return "Rate limited — wait a moment and try again.";
    case AgentError::NetworkError:
      return "Couldn't reach the server — check the network.";
    case AgentError::Other:
      return "Server returned an unexpected error.";
    case AgentError::None:
      return "";
  }
  return "";
}

// Shows the actual HTTP status/body alongside the friendly label — a
// prior "Other" failure was effectively undiagnosable with just the
// generic label and no trace anywhere. Also logged to stderr so it
// survives even if the user doesn't screenshot the window in time.
std::string errorMessage(const AgentResult& result) {
  std::string message = errorLabel(result.error);
  if (result.httpStatus != 0) {
    message += " [HTTP " + std::to_string(result.httpStatus) + "]";
  }
  if (!result.errorBody.empty()) {
    message += " " + result.errorBody.substr(0, 200);
  }
  std::fprintf(stderr, "wiki-tray: agent call failed: %s\n", message.c_str());
  std::fflush(stderr);
  return message;
}
// Window icon for the taskbar and title bar (_NET_WM_ICON) — separate from
// the tray icon, which is delivered over D-Bus. Several sizes so the window
// manager picks a crisp one for each place it shows the icon. Capped at 64 px:
// with 256 and 128 px entries the property request is silently dropped and
// _NET_WM_ICON stays empty.
void setWindowIconFromResources() {
  const std::string iconPath = findResourcePath("icons/hicolor/256x256/apps/wiki-tray.png");
  Image full = LoadImage(iconPath.c_str());
  if (full.data == nullptr) {
    return;
  }
  ImageFormat(&full, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
  std::vector<Image> images;
  for (const int size : {64, 48, 32, 16}) {
    Image image = ImageCopy(full);
    ImageResize(&image, size, size);
    images.push_back(image);
  }
  SetWindowIcons(images.data(), static_cast<int>(images.size()));
  for (const Image& image : images) UnloadImage(image);
  UnloadImage(full);
}
}  // namespace

ChatWindow::ChatWindow(std::string serverUrl, std::string token,
                       std::vector<PresetPrompt> prompts)
    : serverUrl_(std::move(serverUrl)),
      token_(std::move(token)),
      prompts_(std::move(prompts)) {
  setWindowIconFromResources();
  font_ = loadEmbeddedFont(kFontFile);
  cellWidth_ = std::max(
      1, static_cast<int>(std::lround(MeasureTextEx(font_, "M", kFontSize, kTextSpacing).x)));
  GuiSetFont(font_);
  GuiSetStyle(DEFAULT, TEXT_SIZE, kFontSize);
  GuiSetStyle(DEFAULT, TEXT_SPACING, static_cast<int>(kTextSpacing));
  applyTerminalStyle();
}

ChatWindow::~ChatWindow() {
  if (font_.texture.id != GetFontDefault().texture.id) {
    UnloadFont(font_);
  }
}

void ChatWindow::onShow() {
  client_ = std::make_shared<AgentClient>(serverUrl_, token_);
  pendingSend_.reset();
  history_.clear();
  inputBuffer_[0] = '\0';
  scrollOffset_ = 0.0f;
  historyLines_.clear();
  layoutColumns_ = -1;
  selecting_ = false;
  selectionAnchor_ = selectionFocus_ = {};
  lastError_.clear();
  clipboardIncluded_ = false;
  clipboardOfferText_.clear();
  clipboardOfferShown_ = false;
  clipboardPollCounter_ = 0;
  pollClipboard();
}

void ChatWindow::pollClipboard() {
  const char* clip = GetClipboardText();
  const std::string current = clip ? clip : "";
  if (current == clipboardOfferText_) {
    return;  // unchanged — leaves a user's own Dismiss alone
  }
  clipboardOfferText_ = current;
  clipboardOfferShown_ = !current.empty();
  // A clipboard change invalidates any earlier Include commitment —
  // sending the OLD clipboard text because the user copied something
  // new since clicking Include would be a silent correctness bug.
  clipboardIncluded_ = false;
}

void ChatWindow::startSend(const std::string& text) {
  std::string fullText = text;
  if (clipboardIncluded_ && !clipboardOfferText_.empty()) {
    fullText += "\n\n---\n" + clipboardOfferText_;
    clipboardIncluded_ = false;
  }

  history_.push_back({true, text});
  lastError_.clear();

  auto client = client_;
  auto state = std::make_shared<SendState>();
  pendingSend_ = state;

  std::thread([client, state, fullText] {
    AgentResult result = client->sendTurn(fullText);
    std::lock_guard<std::mutex> lock(state->mutex);
    state->ready = true;
    state->result = std::move(result);
  }).detach();
}

// A preset stands in for the whole Include -> type -> Send sequence, so a
// clipboard offer still on screen is included rather than silently dropped.
void ChatWindow::sendPreset(const PresetPrompt& prompt) {
  if (clipboardOfferShown_) {
    clipboardIncluded_ = true;
    clipboardOfferShown_ = false;
  }
  startSend(prompt.text);
}

// Buttons sized to their labels, wrapped onto as many rows as the width
// needs; rectangles are relative to the top-left of the button area.
std::vector<Rectangle> ChatWindow::layoutPresetButtons(int width) const {
  std::vector<Rectangle> rects;
  float x = 0;
  float y = 0;
  for (const auto& prompt : prompts_) {
    const float labelWidth = MeasureTextEx(font_, prompt.label.c_str(), kFontSize, kTextSpacing).x;
    const float buttonWidth = std::min(labelWidth + 2.0f * kPadding, static_cast<float>(width));
    if (x > 0 && x + buttonWidth > width) {
      x = 0;
      y += kPresetButtonHeight + kPresetGap;
    }
    rects.push_back({x, y, buttonWidth, static_cast<float>(kPresetButtonHeight)});
    x += buttonWidth + kPresetGap;
  }
  return rects;
}

void ChatWindow::layoutHistory(int columns) {
  if (columns == layoutColumns_ && history_.size() == layoutMessageCount_) return;
  layoutColumns_ = columns;
  layoutMessageCount_ = history_.size();
  selecting_ = false;
  selectionAnchor_ = selectionFocus_ = {};
  historyLines_.clear();

  const int bodyColumns = std::max(1, columns - kMessagePrefixWidth);
  // GetGlyphIndex() falls back to '?' for a codepoint the font lacks.
  const int fallbackIndex = GetGlyphIndex(font_, '?');
  const GlyphFilter fontHasGlyph = [this, fallbackIndex](const std::string& glyph) {
    int bytes = 0;
    const int codepoint = GetCodepointNext(glyph.c_str(), &bytes);
    return codepoint == '?' || isDrawnBoxGlyph(codepoint) ||
           GetGlyphIndex(font_, codepoint) != fallbackIndex;
  };
  for (size_t i = 0; i < history_.size(); ++i) {
    const ChatMessage& msg = history_[i];
    std::vector<TextLine> lines = msg.fromUser
                                      ? layoutPlain(msg.text, bodyColumns, fontHasGlyph)
                                      : layoutMarkdown(msg.text, bodyColumns, fontHasGlyph);
    const std::string prompt = msg.fromUser ? "$ " : "# ";
    for (size_t k = 0; k < lines.size(); ++k) {
      std::vector<Cell> prefix;
      for (int c = 0; c < kMessagePrefixWidth; ++c) {
        const std::string glyph = k == 0 ? prompt.substr(c, 1) : " ";
        prefix.push_back({glyph, Cell::kNoSource, CellStyle::Decoration});
      }
      lines[k].cells.insert(lines[k].cells.begin(), prefix.begin(), prefix.end());
      historyLines_.push_back({static_cast<int>(i), std::move(lines[k])});
    }
    historyLines_.push_back({-1, {}});
  }
}

ChatWindow::GridPos ChatWindow::gridPosAt(Vector2 point, int x, int y) const {
  if (historyLines_.empty()) return {};
  const int line = static_cast<int>(
      std::floor((point.y - static_cast<float>(y) + scrollOffset_) / kLineHeight));
  if (line < 0) return {0, 0};
  const int lastLine = static_cast<int>(historyLines_.size()) - 1;
  if (line > lastLine) {
    return {lastLine, static_cast<int>(historyLines_[lastLine].line.cells.size())};
  }
  const int column =
      static_cast<int>(std::lround((point.x - static_cast<float>(x + kPadding)) / cellWidth_));
  const int lineLength = static_cast<int>(historyLines_[line].line.cells.size());
  return {line, std::clamp(column, 0, lineLength)};
}

bool ChatWindow::isSelected(int line, int column) const {
  const GridPos first = std::min(selectionAnchor_, selectionFocus_);
  const GridPos last = std::max(selectionAnchor_, selectionFocus_);
  const GridPos pos{line, column};
  return first <= pos && pos < last;
}

// The source text behind the selection, per message: from the first
// selected source character to the end of the last, so markdown syntax
// between them is copied as written.
std::string ChatWindow::selectedSource() const {
  const GridPos first = std::min(selectionAnchor_, selectionFocus_);
  const GridPos last = std::max(selectionAnchor_, selectionFocus_);
  std::string out;
  int message = -1;
  int spanBegin = INT_MAX;
  int spanEnd = -1;
  auto flush = [&] {
    if (message >= 0 && spanEnd > spanBegin) {
      if (!out.empty()) out += "\n\n";
      out += history_[message].text.substr(spanBegin, spanEnd - spanBegin);
    }
    spanBegin = INT_MAX;
    spanEnd = -1;
  };
  for (int line = first.line; line <= last.line; ++line) {
    const HistoryLine& historyLine = historyLines_[line];
    if (historyLine.messageIndex != message) {
      flush();
      message = historyLine.messageIndex;
    }
    const auto& cells = historyLine.line.cells;
    const int from = line == first.line ? first.column : 0;
    const int to = line == last.line ? last.column : static_cast<int>(cells.size());
    for (int c = from; c < to; ++c) {
      if (cells[c].source == Cell::kNoSource) continue;
      spanBegin = std::min(spanBegin, cells[c].source);
      spanEnd = std::max(spanEnd, cells[c].source + static_cast<int>(cells[c].glyph.size()));
    }
  }
  flush();
  return out;
}

void ChatWindow::copySelection() {
  const std::string text = selectedSource();
  if (text.empty()) return;
  SetClipboardText(text.c_str());
  // Our own copy is not an outside clipboard change to offer back.
  clipboardOfferText_ = text;
}

// Draws the box-drawing glyphs the layout uses as lines spanning the whole
// cell, so table borders join up between rows. Returns false for any other
// codepoint.
bool ChatWindow::drawBoxGlyph(int codepoint, int x, int y, Color color) const {
  const bool horizontal = codepoint == kBoxHorizontal || codepoint == kBoxCross;
  const bool vertical = codepoint == kBoxVertical || codepoint == kBoxCross;
  if (!horizontal && !vertical) return false;
  if (horizontal) DrawRectangle(x, y + kLineHeight / 2, cellWidth_, 1, color);
  if (vertical) DrawRectangle(x + cellWidth_ / 2, y, 1, kLineHeight, color);
  return true;
}

void ChatWindow::drawHistoryLine(const HistoryLine& historyLine, int lineIndex, int x, int y) {
  const TextLine& line = historyLine.line;
  const bool fromUser =
      historyLine.messageIndex >= 0 && history_[historyLine.messageIndex].fromUser;
  if (line.codeBlock) {
    DrawRectangle(x, y, layoutColumns_ * cellWidth_, kLineHeight, kCodeBg);
  }
  for (size_t c = 0; c < line.cells.size(); ++c) {
    const Cell& cell = line.cells[c];
    const int cellX = x + static_cast<int>(c) * cellWidth_;
    const bool selected = isSelected(lineIndex, static_cast<int>(c));

    // One face for everything, as in a terminal: emphasis and the user's
    // own messages stand out by brightness.
    Color color = fromUser ? kGreenBright : kGreen;
    switch (cell.style) {
      case CellStyle::Bold:
      case CellStyle::Link:
        color = kGreenBright;
        break;
      case CellStyle::Decoration:
        color = kGreenDim;
        break;
      case CellStyle::Code:
      case CellStyle::Plain:
        break;
    }
    if (selected) {
      DrawRectangle(cellX, y, cellWidth_, kLineHeight, kGreen);
      color = kBg;
    } else if (cell.style == CellStyle::Code && !line.codeBlock) {
      DrawRectangle(cellX, y, cellWidth_, kLineHeight, kCodeBg);
    }

    int glyphBytes = 0;
    const int codepoint = GetCodepointNext(cell.glyph.c_str(), &glyphBytes);
    if (codepoint != ' ' && !drawBoxGlyph(codepoint, cellX, y, color)) {
      DrawTextCodepoint(font_, codepoint, {static_cast<float>(cellX), static_cast<float>(y)},
                        kFontSize, color);
    }
    if (cell.style == CellStyle::Link) {
      DrawLine(cellX, y + kLineHeight - 1, cellX + cellWidth_, y + kLineHeight - 1, color);
    }
  }
}

void ChatWindow::drawHistory(int x, int y, int width, int height) {
  layoutHistory(std::max(1, (width - 2 * kPadding) / cellWidth_));

  const Rectangle area{static_cast<float>(x), static_cast<float>(y), static_cast<float>(width),
                       static_cast<float>(height)};
  const Vector2 mouse = GetMousePosition();
  const bool hovered = CheckCollisionPointRec(mouse, area);
  SetMouseCursor(hovered || selecting_ ? MOUSE_CURSOR_IBEAM : MOUSE_CURSOR_DEFAULT);

  const int contentHeight = static_cast<int>(historyLines_.size()) * kLineHeight;
  const float maxScroll = static_cast<float>(contentHeight > height ? contentHeight - height : 0);
  scrollOffset_ -= GetMouseWheelMove() * 3 * kLineHeight;
  if (selecting_ && mouse.y < area.y) scrollOffset_ -= kLineHeight / 2.0f;
  if (selecting_ && mouse.y > area.y + area.height) scrollOffset_ += kLineHeight / 2.0f;
  scrollOffset_ = std::clamp(scrollOffset_, 0.0f, maxScroll);

  if (hovered && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
    selecting_ = true;
    selectionAnchor_ = selectionFocus_ = gridPosAt(mouse, x, y);
  }
  if (selecting_) {
    selectionFocus_ = gridPosAt(mouse, x, y);
    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) selecting_ = false;
  }
  const bool controlDown = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
  if (controlDown && IsKeyPressed(KEY_C) && selectionAnchor_ != selectionFocus_) {
    copySelection();
  }

  BeginScissorMode(x, y, width, height);
  DrawRectangle(x, y, width, height, kBg);
  const int firstVisible = static_cast<int>(scrollOffset_) / kLineHeight;
  for (int i = std::max(0, firstVisible); i < static_cast<int>(historyLines_.size()); ++i) {
    const int drawY = y + i * kLineHeight - static_cast<int>(scrollOffset_);
    if (drawY > y + height) break;
    drawHistoryLine(historyLines_[i], i, x + kPadding, drawY);
  }
  EndScissorMode();
  DrawRectangleLines(x, y, width, height, kGreenDim);
}

// One-line, width-limited preview of the clipboard text: newlines/tabs
// flattened to spaces (a multi-line clip otherwise wraps over the
// buttons below it), cut on a UTF-8 codepoint boundary so a Cyrillic character is
// never split, with "..." when it doesn't fit.
std::string ChatWindow::clipboardLabel(int maxWidth) const {
  std::string flat = clipboardOfferText_;
  for (char& c : flat) {
    if (c == '\n' || c == '\r' || c == '\t') c = ' ';
  }
  const std::string prefix = "clipboard: \"";
  const std::string suffix = "\"";
  auto fits = [&](const std::string& text) {
    return MeasureTextEx(font_, text.c_str(), kFontSize, kTextSpacing).x <= maxWidth;
  };
  if (fits(prefix + flat + suffix)) {
    return prefix + flat + suffix;
  }
  std::string out;
  for (size_t i = 0; i < flat.size();) {
    int size = 0;
    GetCodepointNext(flat.c_str() + i, &size);
    if (size <= 0) break;
    std::string next = out + flat.substr(i, static_cast<size_t>(size));
    if (!fits(prefix + next + "..." + suffix)) break;
    out = std::move(next);
    i += static_cast<size_t>(size);
  }
  return prefix + out + "..." + suffix;
}

void ChatWindow::update() {
  ClearBackground(kBg);

  const int screenW = GetScreenWidth();
  const int screenH = GetScreenHeight();

  // Live clipboard refresh while the window stays open — throttled to a
  // few times a second rather than every frame, since each check is an
  // X11 selection round-trip.
  if (++clipboardPollCounter_ >= 15) {
    clipboardPollCounter_ = 0;
    pollClipboard();
  }

  int topY = kPadding;

  if (clipboardOfferShown_) {
    const std::string label = clipboardLabel(screenW - 2 * kPadding);
    GuiLabel({kPadding, static_cast<float>(topY), screenW - 2.0f * kPadding, kLabelHeight},
             label.c_str());
    topY += kLabelHeight + 4;
    if (GuiButton({kPadding, static_cast<float>(topY), 100, kPresetButtonHeight}, "Include")) {
      clipboardIncluded_ = true;
      clipboardOfferShown_ = false;
    }
    if (GuiButton({kPadding + 110, static_cast<float>(topY), 100, kPresetButtonHeight},
                  "Dismiss")) {
      clipboardOfferShown_ = false;
    }
    topY += kPresetButtonHeight + kPadding;
  }

  const std::vector<Rectangle> presetRects = layoutPresetButtons(screenW - 2 * kPadding);
  const int presetAreaHeight =
      presetRects.empty() ? 0 : static_cast<int>(presetRects.back().y) + kPresetButtonHeight + kPadding;

  const int historyBottom = screenH - kInputHeight - 2 * kPadding -
                              (lastError_.empty() ? 0 : kLabelHeight) - presetAreaHeight;
  drawHistory(kPadding, topY, screenW - 2 * kPadding, historyBottom - topY);

  int inputY = historyBottom + kPadding;
  if (!lastError_.empty()) {
    DrawTextEx(font_, lastError_.c_str(), {static_cast<float>(kPadding), static_cast<float>(inputY)},
               kFontSize, kTextSpacing, kAmberError);
    inputY += kLabelHeight;
  }

  const bool sending = pendingSend_ != nullptr;

  for (size_t i = 0; i < presetRects.size(); ++i) {
    Rectangle rect = presetRects[i];
    rect.x += kPadding;
    rect.y += inputY;
    if (GuiButton(rect, prompts_[i].label.c_str()) && !sending) {
      if (IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT)) {
        std::snprintf(inputBuffer_, sizeof(inputBuffer_), "%s", prompts_[i].text.c_str());
      } else {
        sendPreset(prompts_[i]);
      }
    }
  }
  inputY += presetAreaHeight;
  GuiTextBox({kPadding, static_cast<float>(inputY),
              screenW - 2.0f * kPadding - kButtonWidth - kPadding,
              static_cast<float>(kInputHeight)},
             inputBuffer_, sizeof(inputBuffer_), !sending);

  const bool sendClicked = GuiButton({static_cast<float>(screenW - kButtonWidth - kPadding),
                                        static_cast<float>(inputY),
                                        static_cast<float>(kButtonWidth),
                                        static_cast<float>(kInputHeight)},
                                       sending ? "..." : "Send") != 0;
  const bool enterPressed = !sending && IsKeyPressed(KEY_ENTER);

  if (!sending && (sendClicked || enterPressed) && inputBuffer_[0] != '\0') {
    startSend(inputBuffer_);
    inputBuffer_[0] = '\0';
  }

  if (pendingSend_) {
    std::lock_guard<std::mutex> lock(pendingSend_->mutex);
    if (pendingSend_->ready) {
      const AgentResult& result = pendingSend_->result;
      if (result.error != AgentError::None) {
        lastError_ = errorMessage(result);
      } else {
        std::string reply = result.reply;
        for (const auto& doc : result.documentsCreated) {
          reply += "\n[created: " + doc + "]";
        }
        history_.push_back({false, reply});
      }
      pendingSend_.reset();
    }
  }
}

}  // namespace wikitray
