#ifndef PIKA_MESSAGE_VIEW_HPP
#define PIKA_MESSAGE_VIEW_HPP

#include <algorithm>
#include <string>
#include <vector>

#include "SDL3/SDL_log.h"
#include "SDL3_ttf/SDL_ttf.h"
#include "pikaball/common.hpp"
#include "text_texture.hpp"
#include "view.hpp"

namespace pika::view {

/**
 * A few lines of text in a dark box, in the middle of the screen (network game messages).
 * The text textures are only created again when the lines change, so it can be rendered every frame.
 */
class MessageView final : public View {
public:
  ~MessageView() override = default;
  MessageView(MessageView const&) = delete;
  MessageView(MessageView &&) = delete;
  MessageView &operator=(MessageView const&) = delete;
  MessageView &operator=(MessageView &&) = delete;

  explicit MessageView(SDL_Renderer* renderer, SDL_Texture* sprite_sheet, TTF_Font* text_font) :
    View(renderer, sprite_sheet),
    text_font_(text_font)
  {}

  /**
   * Render the lines (nothing if there are none). Called every frame, so it must not throw:
   * a line that can't be rendered is skipped, and a warning is logged once.
   * @param lines The text to show, one line each
   */
  void render(const std::vector<std::string>& lines) {
    if (renderer_ == nullptr || lines.empty()) {
      return;
    }
    update_textures(lines);

    // The texts are rendered at 40 pixels high, and drawn at line_h (smaller if a line doesn't fit the screen)
    constexpr float padding = 20;
    constexpr float max_width = screen_width - 2 * padding;
    float widest = 0;
    for (const auto& texture : textures_) {
      if (texture) {
        widest = std::max(widest, static_cast<float>(texture->w));
      }
    }
    const float scale = std::min(0.5f, max_width / std::max(widest, 1.0f));
    const float line_h = 40 * scale;
    const float line_space = 12;
    const float width = widest * scale;
    const auto count = static_cast<float>(textures_.size());
    const float height = count * line_h + (count - 1) * line_space;
    const SDL_FRect box {
      .x = screen_h_width - width / 2 - padding,
      .y = screen_h_height - height / 2 - padding,
      .w = width + 2 * padding,
      .h = height + 2 * padding,
    };
    render_black_rect(0.85f, &box);

    float y = box.y + padding;
    for (const auto& texture : textures_) {
      if (texture) {
        const float w = static_cast<float>(texture->w) * scale;
        const SDL_FRect dst {.x = screen_h_width - w / 2, .y = y, .w = w, .h = line_h};
        SDL_RenderTexture(renderer_, texture.get(), nullptr, &dst);
      }
      y += line_h + line_space;
    }
  }

private:
  TTF_Font* text_font_ {nullptr};
  // The lines shown last, and their textures
  std::vector<std::string> lines_;
  std::vector<SDL_Texture_ptr> textures_;
  // Set after the first failure to render a line, to avoid logging it every frame
  bool text_error_logged_ {false};

  /** Create the textures again if the lines changed */
  void update_textures(const std::vector<std::string>& lines) {
    if (lines == lines_) {
      return;
    }
    lines_ = lines;
    textures_.clear();
    for (const auto& line : lines_) {
      textures_.push_back(render_text_texture(renderer_, text_font_, line));
      if (!textures_.back() && !text_error_logged_) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Failed to render a message: %s", SDL_GetError());
        text_error_logged_ = true;
      }
    }
  }
};

} // namespace pika::view

#endif // PIKA_MESSAGE_VIEW_HPP
