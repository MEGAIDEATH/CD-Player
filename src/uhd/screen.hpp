// UHD Player - The app's pages: disc, player, settings, subtitles.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/input.hpp"
#include "core/tween.hpp"
#include "gfx/renderer.hpp"
#include "media/engine.hpp"
#include "media/regions.hpp"
#include "subs/providers.hpp"
#include "subs/subtitles.hpp"
#include "ui/components/button_group.hpp"
#include "ui/components/form.hpp"
#include "ui/components/keyboard.hpp"
#include "ui/components/list.hpp"
#include "ui/feedback.hpp"
#include "ui/fonts.hpp"
#include "ui/glyphs.hpp"
#include "ui/theme.hpp"
#include "uhd/disc_manager.hpp"
#include "uhd/settings.hpp"
#include "video/video_out.hpp"
#include <array>
#include <atomic>
#include <mutex>
#include <thread>

namespace uhd
{
class Screen
{
  public:
    Screen(Paths &, Settings &, DiscManager &, media::DiscStore &, media::Engine &);
    ~Screen();
    bool init();
    void handle(const hui::InputFrame &, hui::ui::Feedback &);
    void update(float dt);
    void draw(int width, int height, const std::string &clock);
    bool quit() const { return quit_; }
    unsigned audio_channels = 8;
    GLuint framebuffer = 0; // host previews draw off-screen

    // Host previews.
    enum class Page : uint8_t
    {
        home,
        player,
        search,
        files,
        style,
    };
    void preview_page(Page p) { page_ = p; }
    void preview_settings(bool open) { open_settings(open); }
    void preview_panel(bool open) { open_panel(open); }
    void preview_osd() { osd_ = 1; idle_ = 0; }
    void preview_search(std::vector<subs::Result> results, std::string status);
    void preview_keyboard(int target);
    bool load_subtitle(const std::string &path, std::string &error);

  private:
    // ---- pages ----
    void draw_home(const std::string &clock);
    void draw_player(int width, int height, const std::string &clock);
    void draw_search(const std::string &clock);
    void draw_files(const std::string &clock);
    void draw_style(int width, int height, const std::string &clock);
    void draw_drawer(hui::gfx::DrawList &list, const char *title, hui::ui::Form &form);
    void draw_keyboard(hui::gfx::DrawList &list);
    void draw_disc(hui::gfx::DrawList &list, float cx, float cy, float radius);
    void draw_header(hui::gfx::DrawList &list, const std::string &title, const std::string &clock);
    void draw_video(hui::gfx::DrawList &list, int width, int height, hui::gfx::Rect &video_rect);

    void handle_home(const hui::InputFrame &, hui::ui::Feedback &);
    void handle_player(const hui::InputFrame &, hui::ui::Feedback &);
    void handle_search(const hui::InputFrame &, hui::ui::Feedback &);
    void handle_files(const hui::InputFrame &, hui::ui::Feedback &);
    void handle_style(const hui::InputFrame &, hui::ui::Feedback &);
    void handle_settings(const hui::InputFrame &, hui::ui::Feedback &);
    void handle_panel(const hui::InputFrame &, hui::ui::Feedback &);

    // ---- playback ----
    struct Request
    {
        bool menu = false;
        int title = 0;
        int64_t at = 0;
    };
    void play(Request);
    void stop_playback();
    void start_pending();
    void refresh_disc();
    void refresh_titles();
    void apply_subtitle_choice(int index);
    void apply_stored_tracks();
    void nudge_subtitle_delay(int ms, hui::ui::Feedback &);

    // ---- screenshots, thumbnails, recent discs ----
    std::string capture_dir(const char *kind) const;
    void save_screenshot();
    void capture_thumbnail(bool force);
    void save_poster();
    void load_recents();
    void draw_recents(hui::gfx::DrawList &list);

    // ---- forms ----
    void open_settings(bool open);
    void open_panel(bool open);
    void build_settings();
    void build_panel();
    void build_style();
    void apply_setting(int id, hui::ui::Event event);
    void apply_style(int id);
    void save_settings();
    void import_keydb();
    void import_accounts();

    // ---- text entry ----
    void edit_text(int target, const std::string &value, bool secret);
    void finish_text();

    // ---- subtitles online / files ----
    void start_search();
    void start_download(int index);
    void open_folder(const std::string &path);
    void open_file_page();

    hui::ui::GlyphStyle dot_style() const;
    void apply_accent(unsigned index);
    bool load_font(const std::string &path, hui::gfx::Font &font, hui::ui::FontRef &ref);
    GLuint upload_argb(GLuint texture, int &tw, int &th, const std::vector<uint32_t> &argb, int w, int h);

    Paths &paths_;
    Settings &settings_;
    DiscManager &discs_;
    media::DiscStore &store_;
    media::Engine &engine_;

    hui::gfx::Renderer renderer_;
    hui::gfx::Font regular_, doto_;
    hui::ui::Fonts fonts_;
    hui::ui::Theme theme_;
    hui::gfx::Color accent_ = hui::gfx::Color::rgb(0x548bff);
    hui::gfx::DrawList page_list_, overlay_list_, top_list_;
    video::VideoOut video_;
    subs::Renderer subtitles_, preview_subtitles_;

    Page page_ = Page::home;
    bool settings_open_ = false, panel_open_ = false, drawer_panel_ = false, quit_ = false;
    hui::tween::Spring drawer_;
    float time_ = 0, idle_ = 0, osd_ = 1, volume_feedback_ = 0, last_dt_ = 0;
    std::string toast_;
    float toast_time_ = 0;

    // home
    DiscInfo disc_;
    uint64_t disc_revision_ = UINT64_MAX;
    hui::ui::ButtonGroup actions_;
    hui::ui::ListView titles_;
    bool list_focus_ = false;
    float spin_ = 0, spin_speed_ = 0;

    // playback
    bool playing_ = false, opening_ = false;
    Request pending_;
    bool pending_valid_ = false;
    media::Snapshot snap_;
    GLuint graphics_tex_ = 0, subs_tex_ = 0;
    int graphics_w_ = 0, graphics_h_ = 0, subs_w_ = 0, subs_h_ = 0;
    media::Picture graphics_;
    subs::Image subs_image_;
    bool external_on_ = false;
    int64_t subtitle_delay_ms_ = 0;
    std::vector<int> subtitle_ids_; // panel choice index -> disc stream id (-1 off, -2 external)
    std::vector<int> audio_ids_;

    // Track memory: what to re-select once the title's streams are known.
    int want_audio_ = -1;        // disc stream id, -1 = leave on disc default
    int want_subtitle_ = -3;     // -3 = leave alone, -1 = off, >=0 disc stream id
    bool tracks_applied_ = true;

    // Scrub/chapter preview thumbnails for the current playback, keyed by
    // position bucket; and a per-disc poster saved for the recent list.
    struct Thumb { GLuint tex = 0; int w = 0, h = 0; int64_t at = 0; bool used = false; };
    std::array<Thumb, 40> thumbs_{};
    float thumb_timer_ = 0;
    int thumb_title_ = -1;
    int last_chapter_ = 0;
    bool poster_saved_ = false;

    // Recently played discs shown on the home page when the drive is idle.
    struct Recent { std::string id, name; int kind = 0; int64_t resume = 0, duration = 0;
                    GLuint tex = 0; int w = 0, h = 0; };
    std::vector<Recent> recents_;
    bool recents_loaded_ = false;

    // forms
    hui::ui::Form settings_form_, panel_, style_;
    int panel_signature_ = -1;

    // keyboard
    hui::ui::Keyboard keyboard_;
    bool keyboard_open_ = false, keyboard_secret_ = false;
    int text_target_ = 0;
    std::string text_;

    // search
    struct SearchState
    {
        std::mutex mutex;
        std::vector<subs::Result> results;
        std::string status;
        bool busy = false;
        std::string downloaded; // a file ready to load
        std::string token, base; // OpenSubtitles login, kept for later requests
        uint64_t revision = 0;
    };
    std::shared_ptr<SearchState> search_ = std::make_shared<SearchState>();
    uint64_t search_revision_ = 0;
    std::string query_;
    int provider_ = 0;
    hui::ui::ListView results_;
    std::thread worker_;

    // files
    std::string folder_;
    std::vector<subs::FileEntry> entries_;
    hui::ui::ListView files_;

    Page return_page_ = Page::player;
};
} // namespace uhd
