#ifndef PIKA_NETWORK_MENU_VIEW_HPP
#define PIKA_NETWORK_MENU_VIEW_HPP

#include <memory>
#include <string>
#include <utility>

#include "SDL3/SDL_assert.h"
#include "SDL3_ttf/SDL_ttf.h"
#include "pikaball/common.hpp"
#include "game_state.hpp"
#include "options_view.hpp"
#include "sprites.hpp"
#include "text_texture.hpp"
#include "view.hpp"

namespace pika::view {

/**
 * The network menu, drawn over the main menu: create a game (host) or join one, and their options.
 * The host chooses its side; the guest types the host's address.
 */
class NetworkMenuView final : public View {

// The same box as the options menu
constexpr static SDL_FRect background_dst {
  .x = screen_h_width - 150,
  .y = screen_h_height - 145,
  .w = 300,
  .h = 290,
};
// Vertical positions of the rows, in order (the host's side and the guest's address share the second one)
constexpr static int row_1_y {static_cast<int>(background_dst.y) + 75};
constexpr static int row_2_y {static_cast<int>(background_dst.y) + 140};
constexpr static int row_3_y {static_cast<int>(background_dst.y) + 205};

public:
  ~NetworkMenuView() override = default;
  NetworkMenuView(NetworkMenuView const&) = delete;
  NetworkMenuView(NetworkMenuView &&) = delete;
  NetworkMenuView &operator=(NetworkMenuView const&) = delete;
  NetworkMenuView &operator=(NetworkMenuView &&) = delete;

  explicit NetworkMenuView(SDL_Renderer* renderer, SDL_Texture* sprite_sheet, TTF_Font* text_font) :
    View(renderer, sprite_sheet),
    text_font_(text_font)
  {
    if (renderer_ == nullptr) {
      return;
    }
    title_texture_ = load_text_texture(renderer_, text_font_, txt::str_net_menu);

    role_option_ = std::make_unique<OptionItemList>(
      renderer_, text_font_, txt::str_net_role, row_1_y,
      std::initializer_list<std::string> {txt::str_net_host, txt::str_net_join});
    address_option_ = std::make_unique<OptionItemText>(renderer_, text_font_, txt::str_net_address, row_2_y);
    side_option_ = std::make_unique<OptionItemList>(
      renderer_, text_font_, txt::str_net_side, row_2_y,
      std::initializer_list<std::string> {txt::str_net_left, txt::str_net_right});
    start_option_ = std::make_unique<OptionItemAction>(renderer_, text_font_, txt::str_net_start, row_3_y);
    set_role(NetworkRoleSelection::Host);
  }

  void start() override {
    black_fade_alpha_ = 0.0;
  }

  /** Show the rows of the host or of the guest */
  void set_role(const NetworkRoleSelection role) {
    role_ = role;
    role_option_->select_opt_value(std::to_underlying(role));
  }

  void select_row(const NetworkMenuSelection selection) {
    selection_ = selection;
  }

  void select_side(const SideSelection side) {
    side_option_->select_opt_value(std::to_underlying(side));
  }

  /**
   * @param address The address typed by the guest
   * @param editing True if the player is typing it (a cursor is shown)
   */
  void set_address(const std::string& address, const bool editing) {
    address_option_->set_text(address, editing);
  }

  void render() const {
    if (renderer_ == nullptr || sprite_sheet_ == nullptr) {
      return;
    }
    render_black_rect(0.92f, &background_dst);

    // Title, like the options menu's
    if (title_texture_) {
      constexpr float title_h = 25;
      const float title_w = static_cast<float>(title_texture_->w) * title_h / 40;
      const SDL_FRect title_dst {
        .x = screen_h_width - title_w / 2,
        .y = background_dst.y + 20,
        .w = title_w,
        .h = title_h,
      };
      SDL_RenderTexture(renderer_, title_texture_.get(), nullptr, &title_dst);
    }

    role_option_->render();
    if (role_ == NetworkRoleSelection::Host) {
      side_option_->render();
    } else {
      address_option_->render();
    }
    start_option_->render();

    // Pokeball at the selected row
    const SDL_FRect& selected_dst = option(selection_).get_position();
    constexpr float ball_w = 20;
    constexpr float ball_h = 20;
    const SDL_FRect ball_dst {
      .x = selected_dst.x - ball_w - 10,
      .y = selected_dst.y,
      .w = ball_w,
      .h = ball_h,
    };
    SDL_RenderTexture(renderer_, sprite_sheet_, &sprite::ball_0, &ball_dst);
  }

private:
  TTF_Font* text_font_ {nullptr};
  SDL_Texture_ptr title_texture_ {nullptr, SDL_DestroyTexture};
  std::unique_ptr<OptionItem> role_option_;
  std::unique_ptr<OptionItemText> address_option_;
  std::unique_ptr<OptionItem> side_option_;
  std::unique_ptr<OptionItem> start_option_;
  NetworkRoleSelection role_ {NetworkRoleSelection::Host};
  NetworkMenuSelection selection_ {NetworkMenuSelection::Role};

  [[nodiscard]] OptionItem& option(const NetworkMenuSelection selection) const {
    switch (selection) {
      case NetworkMenuSelection::Role:    return *role_option_;
      case NetworkMenuSelection::Address: return *address_option_;
      case NetworkMenuSelection::Side:    return *side_option_;
      case NetworkMenuSelection::Start:   return *start_option_;
    }
    // Only reachable with an invalid enum value: degrade instead of undefined behaviour
    SDL_assert(false && "Unknown NetworkMenuSelection in NetworkMenuView");
    return *role_option_;
  }
};

} // namespace pika::view

#endif // PIKA_NETWORK_MENU_VIEW_HPP
