#ifndef PIKA_STATS_VIEW_HPP
#define PIKA_STATS_VIEW_HPP

#include <algorithm>
#include <chrono>
#include <format>
#include <optional>
#include <string>

#include "SDL3_ttf/SDL_ttf.h"
#include "pikaball/common.hpp"
#include "text_texture.hpp"
#include "view.hpp"

namespace pika::view {

/**
 * The stats line at the top of the screen (F3): the FPS, and in a network game the ping, side by side.
 */
class StatsView final : public View {

// Height of the texts, and the top of the line
constexpr static float text_h {20};
constexpr static float top {2};
// Space around the texts, and between the FPS and the ping
constexpr static float padding {2};
constexpr static float gap {10};
// FPS value (digits): fixed width, so the line doesn't move when the value changes
constexpr static float fps_w {32};
// Width of the "FPS" letters. The font is drawn narrower than its natural proportions: the other texts are
// squeezed by the same amount, so they all look the same size.
constexpr static float fps_txt_w {22};
// Ping value (milliseconds): the widest value shown ("999"), right aligned
constexpr static float ping_value_w {24};
// Space between a value and its unit
constexpr static float unit_gap {3};

public:
  ~StatsView() override = default;
  StatsView(StatsView const&) = delete;
  StatsView(StatsView &&) = delete;
  StatsView &operator=(StatsView const&) = delete;
  StatsView &operator=(StatsView &&) = delete;

  explicit StatsView(SDL_Renderer* renderer, SDL_Texture* sprite_sheet, TTF_Font* text_font) :
    View(renderer, sprite_sheet),
    text_font_(text_font)
  {
    preload_textures();
  }

  /**
   * Render the stats line, centered at the top.
   * Called every frame, so it must not throw: if a value cannot be rendered,
   * it's skipped and a warning is logged once.
   * @param fps The frame rate
   * @param ping The round trip time to the other machine (network games), or nothing to show only the FPS
   */
  void render(const float fps, const std::optional<std::chrono::nanoseconds> ping) {
    if (renderer_ == nullptr || sprite_sheet_ == nullptr) {
      return;
    }
    update_texture(std::format("{:.1f}", fps), fps_str_, fps_texture_);
    if (ping) {
      const auto ms = std::chrono::round<std::chrono::milliseconds>(*ping).count();
      update_texture(std::to_string(std::min<long long>(ms, 999)), ping_str_, ping_texture_);
    }

    // Width of the line: "25.0 FPS", and "Ping 12 ms"
    const float fps_txt_w = width(fps_txt_texture_.get());
    float line_w = fps_w + unit_gap + fps_txt_w;
    if (ping) {
      line_w += gap + width(ping_txt_texture_.get()) + unit_gap + ping_value_w + unit_gap + width(ms_txt_texture_.get());
    }
    const SDL_FRect background_dst {
      .x = screen_h_width - line_w / 2 - padding,
      .y = top,
      .w = line_w + 2 * padding,
      .h = text_h,
    };
    // Background with 50% opacity
    render_black_rect(0.50f, &background_dst);

    float x = background_dst.x + padding;
    if (fps_texture_) {
      const SDL_FRect dst {.x = x, .y = top, .w = fps_w, .h = text_h};
      SDL_RenderTexture(renderer_, fps_texture_.get(), nullptr, &dst);
    }
    x += fps_w + unit_gap;
    x = render_at(fps_txt_texture_.get(), x);

    if (ping) {
      x = render_at(ping_txt_texture_.get(), x + gap) + unit_gap;
      if (ping_texture_) {
        // Right aligned in its space
        const float w = width(ping_texture_.get());
        render_at(ping_texture_.get(), x + ping_value_w - w);
      }
      x += ping_value_w + unit_gap;
      render_at(ms_txt_texture_.get(), x);
    }
  }

private:
  SDL_Texture_ptr fps_txt_texture_ {nullptr, SDL_DestroyTexture};
  SDL_Texture_ptr ping_txt_texture_ {nullptr, SDL_DestroyTexture};
  SDL_Texture_ptr ms_txt_texture_ {nullptr, SDL_DestroyTexture};
  // Cached textures of the values, and the texts they were rendered from
  SDL_Texture_ptr fps_texture_ {nullptr, SDL_DestroyTexture};
  std::string fps_str_;
  SDL_Texture_ptr ping_texture_ {nullptr, SDL_DestroyTexture};
  std::string ping_str_;
  // Pointer to text font
  TTF_Font* text_font_ {nullptr};
  // Set after the first failure to render a value, to avoid logging it every frame
  bool text_error_logged_ {false};

  /** @return The width of a text texture, squeezed like the "FPS" letters (fps_txt_w) */
  [[nodiscard]] float width(SDL_Texture* texture) const {
    if (texture == nullptr || !fps_txt_texture_ || fps_txt_texture_->w == 0) {
      return 0;
    }
    return static_cast<float>(texture->w) * fps_txt_w / static_cast<float>(fps_txt_texture_->w);
  }

  /**
   * Draw a text texture text_h high, squeezed like the "FPS" letters.
   * @return The x right after it
   */
  float render_at(SDL_Texture* texture, const float x) {
    const float w = width(texture);
    if (texture != nullptr) {
      const SDL_FRect dst {.x = x, .y = top, .w = w, .h = text_h};
      SDL_RenderTexture(renderer_, texture, nullptr, &dst);
    }
    return x + w;
  }

  /** Re-render a value texture if its text changed */
  void update_texture(const std::string& text, std::string& cached_text, SDL_Texture_ptr& texture) {
    if (text == cached_text) {
      return;
    }
    cached_text = text;
    texture = render_text_texture(renderer_, text_font_, text);
    if (!texture && !text_error_logged_) {
      SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Failed to render a stats value: %s", SDL_GetError());
      text_error_logged_ = true;
    }
  }

  void preload_textures() {
    if (renderer_ == nullptr) {
      return;
    }
    fps_txt_texture_ = load_text_texture(renderer_, text_font_, "FPS");
    ping_txt_texture_ = load_text_texture(renderer_, text_font_, "Ping");
    ms_txt_texture_ = load_text_texture(renderer_, text_font_, "ms");
  }
};

} // namespace pika::view

#endif // PIKA_STATS_VIEW_HPP
