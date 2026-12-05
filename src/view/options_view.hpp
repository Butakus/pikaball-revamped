#ifndef PIKA_OPTIONS_VIEW_HPP
#define PIKA_OPTIONS_VIEW_HPP

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "SDL3/SDL_assert.h"
#include "SDL3_ttf/SDL_ttf.h"
#include "pikaball/common.hpp"
#include "game_state.hpp"
#include "sprites.hpp"
#include "text_texture.hpp"
#include "view.hpp"

namespace pika::view {

/**
 * An abstract class to represent an option item with multiple values.
 *
 * This class is responsible for rendering a label (option name) along with
 * dynamically changing option values.
 * It provides the interface for selecting options and rendering the option menu UI.
 */
class OptionItem {
public:
  virtual ~OptionItem() = default;
  OptionItem(OptionItem const&) = delete;
  OptionItem(OptionItem &&) = delete;
  OptionItem &operator=(OptionItem const&) = delete;
  OptionItem &operator=(OptionItem &&) = delete;

  /**
   * Create a new OptionItem
   * @param renderer A non-owning pointer to the SDL renderer
   * @param text_font The TTF font used to generate the text textures
   * @param name The name for this option
   * @param y_position The vertical position to render this option (topmost)
   */
  explicit OptionItem(
    SDL_Renderer* renderer,
    TTF_Font* text_font,
    const std::string &name,
    const int y_position
  )
  : renderer_(renderer),
    text_font_(text_font),
    y_position_(y_position)
  {
    name_texture_ = load_text_texture(renderer, text_font, name);
    // Initialize name render position
    constexpr int name_h = 20;
    const int name_w = name_texture_->w * name_h / 40;
    const int name_x = screen_h_width - name_w / 2;
    name_dst_.x = static_cast<float>(name_x);
    name_dst_.y = static_cast<float>(y_position_);
    name_dst_.w = static_cast<float>(name_w);
    name_dst_.h = name_h;
  }

  /** * Select the next / previous option values. */
  virtual void select_opt_value(int option) = 0;

  /**
   * Render the OptionItem values.
   * The selected value must be bigger and with a different color
   */
  virtual void render_values() = 0;

  /**
   * Render the Option name (title) and the option values
   */
  void render() {
    SDL_SetTextureAlphaMod(name_texture_.get(), alpha());
    SDL_RenderTexture(renderer_, name_texture_.get(), nullptr, &name_dst_);

    // Render option values
    render_values();
  }

  /** A locked option is shown dimmed (it can't be changed, e.g. the host's settings on the guest) */
  void set_locked(const bool locked) {
    locked_ = locked;
  }

  /**
   * Get the current position where the title is rendered
   * @return An SDL_FRect with the position and size of the rendered name
   */
  [[nodiscard]] SDL_FRect get_position() const {
    return name_dst_;
  }

  /**
   * Get the current position where the title is rendered
   * @return An SDL_FRect with the position and size of the rendered name
   */
  [[nodiscard]] int get_selection() const {
    return selected_;
  }

protected:
  // Convenient type alias to hold owning textures
  using SDL_Texture_ptr = std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)>;
  SDL_Renderer* renderer_;
  TTF_Font* text_font_;
  SDL_Texture_ptr name_texture_ {nullptr, SDL_DestroyTexture};
  const int y_position_ = 0;
  SDL_FRect name_dst_ {};
  int selected_ = 0;
  bool locked_ = false;

  /** @return The alpha to draw the texts with */
  [[nodiscard]] std::uint8_t alpha() const {
    return locked_ ? 110 : 255;
  }
};

/** An option without values: an action selected with Enter */
class OptionItemAction final : public OptionItem {
public:
  using OptionItem::OptionItem;

  void select_opt_value(int) override {}
  void render_values() override {}
};

/** An option whose value is a text typed by the player (e.g. an address) */
class OptionItemText final : public OptionItem {
public:
  using OptionItem::OptionItem;

  void select_opt_value(int) override {}

  /**
   * Set the text shown as the value
   * @param text The text
   * @param editing True if the player is typing it: a cursor is shown after it
   */
  void set_text(const std::string& text, const bool editing) {
    text_ = editing ? text + "_" : text;
  }

  /** Render the text. Called every frame, so it must not throw: if the text can't be rendered, it's skipped. */
  void render_values() override {
    if (text_ != rendered_text_) {
      rendered_text_ = text_;
      value_texture_.reset();
      if (!text_.empty()) {
        value_texture_ = render_text_texture(renderer_, text_font_, text_);
      }
    }
    if (!value_texture_) {
      return;
    }
    // Like the values of a list: scaled to value_h (from 40 pixels of initial height)
    constexpr int value_h = 15;
    const int value_w = value_texture_->w * value_h / 40;
    const SDL_FRect value_dst {
      .x = static_cast<float>(screen_h_width - value_w / 2),
      .y = static_cast<float>(y_position_ + 30),
      .w = static_cast<float>(value_w),
      .h = value_h,
    };
    SDL_SetTextureAlphaMod(value_texture_.get(), alpha());
    SDL_RenderTexture(renderer_, value_texture_.get(), nullptr, &value_dst);
  }

private:
  std::string text_;
  // The text of the value texture
  std::string rendered_text_;
  SDL_Texture_ptr value_texture_ {nullptr, SDL_DestroyTexture};
};

class OptionItemList final : public OptionItem {
public:
  ~OptionItemList() override = default;
  OptionItemList(OptionItemList const&) = delete;
  OptionItemList(OptionItemList &&) = delete;
  OptionItemList &operator=(OptionItemList const&) = delete;
  OptionItemList &operator=(OptionItemList &&) = delete;

  explicit OptionItemList(
    SDL_Renderer* renderer,
    TTF_Font* text_font,
    const std::string &name,
    const int y_position
  )
  :  OptionItem(renderer, text_font, name, y_position)
  {}

  explicit OptionItemList(
    SDL_Renderer* renderer,
    TTF_Font* text_font,
    const std::string &name,
    const int y_position,
    const std::initializer_list<std::string> option_values
  )
  : OptionItem(renderer, text_font, name, y_position),
    opt_values_(option_values)
  {
    for (const auto& opt_value : opt_values_) {
      opt_textures_.emplace_back(load_text_texture(renderer_, text_font_, opt_value));
      opt_select_textures_.emplace_back(
        load_text_texture(renderer_, text_font_, opt_value, text_color_selected)
      );
    }
  }

  /**
   * Add a new option value to the list
   * @param option_value the option value to be added
   */
  void add_option(const std::string & option_value) {
    opt_values_.emplace_back(option_value);
    opt_textures_.emplace_back(load_text_texture(renderer_, text_font_, option_value));
    opt_select_textures_.emplace_back(
      load_text_texture(renderer_, text_font_, option_value, text_color_selected))
    ;
  }

  void select_opt_value(const int opt_value) override {
    selected_ = std::clamp(opt_value, 0, static_cast<int>(opt_values_.size() - 1));
  }

  void render_values() override {
    constexpr int extra_space = 15;
    constexpr int opt_h = 15;
    constexpr float scale_factor = opt_h / 40.f;
    // Text textures are scaled to opt_h (from 40 pixels of initial height)
    int total_width = extra_space * static_cast<int>(opt_values_.size() - 1);
    for (unsigned int i = 0; i < opt_values_.size(); i++) {
      const auto opt_w = static_cast<float>(opt_textures_[i]->w);
      total_width += static_cast<int>(opt_w * scale_factor);
    }

    // Start rendering here and advance this cursor after rendering options
    int cur_render_x = screen_h_width - total_width / 2;

    for (unsigned int i = 0; i < opt_values_.size(); i++) {
      SDL_Texture* text_texture = nullptr;
      if (static_cast<int>(i) == selected_) {
        // Render the red text for this option
        text_texture = opt_select_textures_[i].get();
      } else {
        text_texture = opt_textures_[i].get();
      }

      SDL_SetTextureAlphaMod(text_texture, alpha());
      const int opt_w = opt_textures_[i]->w * opt_h / 40;
      const SDL_FRect opt_dst {
        .x = static_cast<float>(cur_render_x),
        .y = static_cast<float>(y_position_ + 30),
        .w = static_cast<float>(opt_w),
        .h = opt_h,
      };
      SDL_RenderTexture(renderer_, text_texture, nullptr, &opt_dst);

      // Advance the render cursor and add some extra space
      cur_render_x += opt_w + extra_space;
    }
  }

private:
  std::vector<std::string> opt_values_;
  std::vector<SDL_Texture_ptr> opt_textures_;
  std::vector<SDL_Texture_ptr> opt_select_textures_;
};

class OptionsView final : public View {

constexpr static SDL_FRect background_dst {
  .x = screen_h_width - 150,
  .y = screen_h_height - 145,
  .w = 300,
  .h = 290,
};

public:
  ~OptionsView() override = default;
  OptionsView(OptionsView const&) = delete;
  OptionsView(OptionsView &&) = delete;
  OptionsView &operator=(OptionsView const&) = delete;
  OptionsView &operator=(OptionsView &&) = delete;

  explicit OptionsView(SDL_Renderer* renderer, SDL_Texture* sprite_sheet, TTF_Font* text_font) :
    View(renderer, sprite_sheet),
    text_font_(text_font)
  {
    preload_textures();

    // Create option items
    auto speed_options = std::make_unique<OptionItemList>(
      renderer_, text_font_, txt::str_opt_speed, background_dst.y + 75
    );
    speed_options->add_option(txt::str_slow);
    speed_options->add_option(txt::str_medium);
    speed_options->add_option(txt::str_fast);
    speed_option_ = std::move(speed_options);

    auto points_options = std::make_unique<OptionItemList>(
      renderer_, text_font_, txt::str_opt_points, background_dst.y + 140
    );
    points_options->add_option(txt::str_5_pts);
    points_options->add_option(txt::str_10_pts);
    points_options->add_option(txt::str_15_pts);
    points_option_ = std::move(points_options);

    auto music_options = std::make_unique<OptionItemList>(
      renderer_, text_font_, txt::str_opt_music, background_dst.y + 205
    );
    music_options->add_option(txt::str_on);
    music_options->add_option(txt::str_off);
    music_option_ = std::move(music_options);

    leave_option_ = std::make_unique<OptionItemAction>(
      renderer_, text_font_, txt::str_opt_leave, background_dst.y + 262
    );

    start();
  }

  /**
   * Start the view
   * Set the frame counter to zero and the player selection to 1P.
   */
  void start() override {
    black_fade_alpha_ = 0.0;
    selection_ = OptionMenuSelection::Speed;
  }

  void select_option(const OptionMenuSelection selection) {
    selection_ = selection;
  }

  void select_speed(const SpeedOptionSelection selection) {
    speed_option_->select_opt_value(static_cast<int>(selection));
  }

  void select_points(const PointsOptionSelection selection) {
    points_option_->select_opt_value(static_cast<int>(selection));
  }

  void select_music(const OnOffSelection selection) {
    music_option_->select_opt_value(static_cast<int>(selection));
  }

  /**
   * Lock the speed and points rows
   * @param settings_locked True if the speed and points can't be changed (they're the host's in a network game)
   */
  void set_settings_locked(const bool settings_locked) {
    speed_option_->set_locked(settings_locked);
    points_option_->set_locked(settings_locked);
  }

  /**
   * Show the row to leave the current game
   * @param shown True in a match (local or network), false in the main menu
   */
  void show_leave(const bool shown) {
    leave_shown_ = shown;
  }

  /** Render the options text */
  void render() const {
    if (renderer_ == nullptr || sprite_sheet_ == nullptr) {
      return;
    }

    // Render background
    render_black_rect(0.92f, &background_dst);

    // Render title
    constexpr float title_h = 25;
    constexpr float title_w = 262 * title_h / 40;
    constexpr SDL_FRect title_dst {
      .x = screen_h_width - title_w / 2,
      .y = background_dst.y + 20,
      .w = title_w,
      .h = title_h,
    };
    SDL_RenderTexture(renderer_, title_texture_.get(), nullptr, &title_dst);

    speed_option_->render();
    points_option_->render();
    music_option_->render();
    if (leave_shown_) {
      leave_option_->render();
    }

    // Render pokeball at the selected option item
    const SDL_FRect& selected_option_dst = option(selection_).get_position();
    constexpr float opt_ball_w = 20;
    constexpr float opt_ball_h = 20;
    const SDL_FRect opt_ball_dst {
      .x = selected_option_dst.x - opt_ball_w - 10,
      .y = selected_option_dst.y,
      .w = opt_ball_w,
      .h = opt_ball_h,
    };
    SDL_RenderTexture(renderer_, sprite_sheet_, &sprite::ball_0, &opt_ball_dst);
  }

private:
  // Pointer to text font
  TTF_Font* text_font_ {nullptr};
  // Title text textures
  SDL_Texture_ptr title_texture_ {nullptr, SDL_DestroyTexture};
  // Option items
  std::unique_ptr<OptionItem> speed_option_;
  std::unique_ptr<OptionItem> points_option_;
  std::unique_ptr<OptionItem> music_option_;
  std::unique_ptr<OptionItem> leave_option_;
  OptionMenuSelection selection_ = OptionMenuSelection::Speed;
  bool leave_shown_ = false;

  /** Get the option item for a menu selection */
  [[nodiscard]] OptionItem& option(const OptionMenuSelection selection) const {
    switch (selection) {
      case OptionMenuSelection::Speed:  return *speed_option_;
      case OptionMenuSelection::Points: return *points_option_;
      case OptionMenuSelection::Music:  return *music_option_;
      case OptionMenuSelection::Leave:  return *leave_option_;
    }
    // Only reachable with an invalid enum value: degrade instead of undefined behaviour
    SDL_assert(false && "Unknown OptionMenuSelection in OptionsView");
    return *speed_option_;
  }

  void preload_textures() {
    if (renderer_ == nullptr) {
      return;
    }

    // Load text textures
    title_texture_ = load_text_texture(renderer_, text_font_, txt::str_options);
  }

};

} // namespace pika::view

#endif // PIKA_OPTIONS_VIEW_HPP
