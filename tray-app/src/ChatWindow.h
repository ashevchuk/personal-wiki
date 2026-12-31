#pragma once

#include "AgentClient.h"
#include "Config.h"
#include "MarkdownLayout.h"

#include <raylib.h>

#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace wikitray {

struct ChatMessage {
  bool fromUser;
  std::string text;
};

// Owns one conversation's worth of UI state. A fresh AgentClient is
// created each time onShow() runs (window goes hidden -> visible after a
// full close) — conversations are deliberately ephemeral, per the design
// doc. Network calls run on a detached background thread so a slow
// agent reply never freezes the window; results are handed back through
// a shared, mutex-guarded SendState so a stale send from an abandoned
// conversation can never write into the current one's state.
class ChatWindow {
 public:
  static constexpr int kWidth = 640;
  static constexpr int kHeight = 720;
  static constexpr int kMinWidth = 320;
  static constexpr int kMinHeight = 300;

  ChatWindow(std::string serverUrl, std::string token,
             std::vector<PresetPrompt> prompts);
  ~ChatWindow();

  void onShow();

  // Draws and processes input for one frame — call between
  // BeginDrawing()/EndDrawing().
  void update();

 private:
  struct SendState {
    std::mutex mutex;
    bool ready = false;
    AgentResult result;
  };

  // A history line laid out on the character grid; messageIndex is -1 for
  // the blank separator between messages.
  struct HistoryLine {
    int messageIndex;
    TextLine line;
  };

  // A caret position between grid cells: before cell `column` of `line`.
  struct GridPos {
    int line = 0;
    int column = 0;
    auto operator<=>(const GridPos&) const = default;
  };

  void startSend(const std::string& text);
  void sendPreset(const PresetPrompt& prompt);
  std::vector<Rectangle> layoutPresetButtons(int width) const;
  void drawHistory(int x, int y, int width, int height);
  void layoutHistory(int columns);
  bool drawBoxGlyph(int codepoint, int x, int y, Color color) const;
  void drawHistoryLine(const HistoryLine& historyLine, int lineIndex, int x, int y);
  GridPos gridPosAt(Vector2 point, int x, int y) const;
  bool isSelected(int line, int column) const;
  std::string selectedSource() const;
  void copySelection();
  void pollClipboard();
  std::string clipboardLabel(int maxWidth) const;

  Font font_;
  int cellWidth_ = 1;

  std::string serverUrl_;
  std::string token_;
  std::vector<PresetPrompt> prompts_;
  std::shared_ptr<AgentClient> client_;
  std::shared_ptr<SendState> pendingSend_;

  std::vector<ChatMessage> history_;
  char inputBuffer_[1024] = {0};
  float scrollOffset_ = 0.0f;

  std::vector<HistoryLine> historyLines_;
  int layoutColumns_ = -1;
  size_t layoutMessageCount_ = 0;

  bool selecting_ = false;
  GridPos selectionAnchor_;
  GridPos selectionFocus_;

  bool clipboardOfferShown_ = false;
  std::string clipboardOfferText_;
  bool clipboardIncluded_ = false;
  int clipboardPollCounter_ = 0;

  std::string lastError_;
};

}  // namespace wikitray
