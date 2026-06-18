#include <ctype.h>
#include <locale.h>
#include <math.h>
#include <ncurses.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sidmeister/player.h"
#include "sidmeister/playlist.h"
#include "sidmeister/tui.h"

#define SID_TUI_SEARCH_MAX 128
#define SID_TUI_STATUS_MAX 256

/* ncurses color pair indices */
#define SID_TUI_CP_NORMAL   1  /* green:   default list text         */
#define SID_TUI_CP_SELECTED 2  /* black on cyan: cursor row          */
#define SID_TUI_CP_PLAYING  3  /* yellow:  now-playing indicator     */
#define SID_TUI_CP_LABEL    4  /* cyan:    info labels, header, bars */
#define SID_TUI_CP_VALUE    5  /* white:   info values               */
#define SID_TUI_CP_V3_BAR   6  /* magenta: voice 3 VU bar            */

struct sid_tui_layout {
  int header_height;
  int header_style;
  int search_row;
  int list_start;
  int list_height;
  int info_start;
  int info_height;
  int anim_start;
  int anim_height;
  int footer_row;
};

struct sid_tui {
  struct sid_tui_config config;
  size_t *filtered_indices;
  size_t filtered_count;
  size_t filtered_capacity;
  size_t focus;
  size_t scroll;
  unsigned long frame_tick;
  char search[SID_TUI_SEARCH_MAX];
  char status[SID_TUI_STATUS_MAX];
  bool running;
  bool colors_enabled;
};

static size_t sid_entry_default_subtune(const struct sid_playlist_entry *entry);

static int sid_tui_allocate_filtered(struct sid_tui *tui) {
  if (!tui || !tui->config.playlist) {
    return -1;
  }

  size_t count = sid_playlist_count(tui->config.playlist);
  if (count == 0) {
    count = 1;
  }

  tui->filtered_indices = calloc(count, sizeof(size_t));
  if (!tui->filtered_indices) {
    return -1;
  }
  tui->filtered_capacity = count;
  return 0;
}

static void sid_tui_set_status(struct sid_tui *tui, const char *fmt, ...) {
  if (!tui || !fmt) {
    return;
  }

  va_list args;
  va_start(args, fmt);
  vsnprintf(tui->status, sizeof(tui->status), fmt, args);
  va_end(args);
}

static int sid_tui_contains_case_insensitive(const char *haystack,
                                             const char *needle) {
  if (!haystack || !needle) {
    return 0;
  }
  if (*needle == '\0') {
    return 1;
  }

  size_t needle_len = strlen(needle);
  for (const char *h = haystack; *h != '\0'; ++h) {
    size_t remaining = strlen(h);
    if (remaining < needle_len) {
      return 0;
    }
    size_t i = 0;
    while (i < needle_len) {
      unsigned char hc = (unsigned char)h[i];
      unsigned char nc = (unsigned char)needle[i];
      if (tolower(hc) != tolower(nc)) {
        break;
      }
      i++;
    }
    if (i == needle_len) {
      return 1;
    }
  }
  return 0;
}

static void sid_tui_rebuild_filter(struct sid_tui *tui) {
  if (!tui || !tui->config.playlist || !tui->filtered_indices) {
    return;
  }

  const size_t total = sid_playlist_count(tui->config.playlist);
  const char *needle = tui->search;
  const int match_all = (needle[0] == '\0');

  tui->filtered_count = 0;

  for (size_t i = 0; i < total; ++i) {
    const struct sid_playlist_entry *entry =
        sid_playlist_get(tui->config.playlist, i);
    if (!entry) {
      continue;
    }

    if (match_all ||
        sid_tui_contains_case_insensitive(entry->display_name, needle) ||
        sid_tui_contains_case_insensitive(entry->path, needle)) {
      if (tui->filtered_count < tui->filtered_capacity) {
        tui->filtered_indices[tui->filtered_count++] = i;
      }
    }
  }

  tui->focus = 0;
  tui->scroll = 0;
}

static void sid_tui_compute_layout(int rows, int cols,
                                   struct sid_tui_layout *layout) {
  const int search_height = 1;
  const int footer_height = 1;
  if (layout == NULL) {
    return;
  }

  layout->header_height = 0;
  layout->header_style = 0;
  if (cols >= 97 && rows >= 26) {
    layout->header_style = 2;
    layout->header_height = 9;
  } else if (cols >= 69 && rows >= 18) {
    layout->header_style = 1;
    layout->header_height = 6;
  } else if (cols >= 24 && rows >= 16) {
    layout->header_style = 3;
    layout->header_height = 4;
  }

  int info_height = (rows >= 30) ? 12 : (rows >= 24 ? 10 : 6);
  int anim_height = (rows >= 24) ? 6 : 3;

  int available = rows - (layout->header_height + search_height + info_height +
                          anim_height + footer_height);
  int list_height = available;
  if (list_height < 3) {
    int deficit = 3 - list_height;
    if (anim_height > 1) {
      int reduce = anim_height - 1;
      if (reduce > deficit) {
        reduce = deficit;
      }
      anim_height -= reduce;
      deficit -= reduce;
    }
    if (deficit > 0 && info_height > 3) {
      int reduce = info_height - 3;
      if (reduce > deficit) {
        reduce = deficit;
      }
      info_height -= reduce;
      deficit -= reduce;
    }
    list_height = rows - (layout->header_height + search_height + info_height +
                          anim_height + footer_height);
  }

  if (list_height < 1) {
    list_height = 1;
  }
  if (anim_height < 0) {
    anim_height = 0;
  }

  layout->search_row = layout->header_height;
  layout->list_start = layout->search_row + search_height;
  layout->list_height = list_height;
  layout->info_start = layout->list_start + list_height;
  layout->info_height = info_height;
  layout->anim_start = layout->info_start + info_height;
  layout->anim_height = anim_height;
  layout->footer_row = rows - 1;

  if (layout->anim_start + layout->anim_height > layout->footer_row) {
    layout->anim_height = layout->footer_row - layout->anim_start;
    if (layout->anim_height < 0) {
      layout->anim_height = 0;
    }
  }
}

static void sid_tui_print_line(int row, int cols, const char *fmt, ...) {
  if (row < 0 || cols <= 0) {
    return;
  }

  move(row, 0);
  clrtoeol();

  va_list args;
  va_start(args, fmt);

  char buffer[1024];
  vsnprintf(buffer, sizeof(buffer), fmt, args);
  va_end(args);

  mvaddstr(row, 0, buffer);
}

static const struct sid_playlist_entry *
sid_tui_current_entry(const struct sid_tui *tui) {
  if (!tui || !tui->config.playlist || tui->filtered_count == 0) {
    return NULL;
  }

  size_t filtered_index = tui->filtered_indices[tui->focus];
  return sid_playlist_get(tui->config.playlist, filtered_index);
}

/* Returns the UTF-8 string for a horizontal sub-block of (eighths/8) width. */
static const char *sid_tui_bar_subblock(int eighths) {
  static const char *const tbl[] = {
      " ", "\xe2\x96\x8f", "\xe2\x96\x8e", "\xe2\x96\x8d",
      "\xe2\x96\x8c", "\xe2\x96\x8b", "\xe2\x96\x8a", "\xe2\x96\x89",
      "\xe2\x96\x88"
  };
  if (eighths < 0) eighths = 0;
  if (eighths > 8) eighths = 8;
  return tbl[eighths];
}

/*
 * Print one info-panel line with colored label/value split.
 * The first ": " found acts as the divider: label is cyan, value is white.
 */
static void sid_tui_print_info_line(int row, int cols, bool colors,
                                    const char *line) {
  move(row, 0);
  clrtoeol();
  if (cols <= 0 || !line) {
    return;
  }
  const char *sep = strstr(line, ": ");
  if (!sep || !colors) {
    mvaddnstr(row, 0, line, cols);
    return;
  }
  int label_len = (int)(sep - line);
  int remaining = cols;

  attron(COLOR_PAIR(SID_TUI_CP_LABEL) | A_BOLD);
  if (label_len > 0) {
    int n = label_len < remaining ? label_len : remaining;
    mvaddnstr(row, 0, line, n);
    remaining -= n;
  }
  attroff(COLOR_PAIR(SID_TUI_CP_LABEL) | A_BOLD);

  if (remaining >= 2) {
    attron(A_DIM);
    addnstr(": ", 2);
    attroff(A_DIM);
    remaining -= 2;
  }
  if (remaining > 0) {
    attron(COLOR_PAIR(SID_TUI_CP_VALUE));
    addnstr(sep + 2, remaining);
    attroff(COLOR_PAIR(SID_TUI_CP_VALUE));
  }
}

static void sid_tui_render_list(struct sid_tui *tui,
                                const struct sid_tui_layout *layout, int cols) {
  if (!tui || !layout) {
    return;
  }

  const size_t total = tui->filtered_count;

  for (int row_offset = 0; row_offset < layout->list_height; ++row_offset) {
    int row = layout->list_start + row_offset;
    move(row, 0);
    clrtoeol();

    size_t idx = tui->scroll + (size_t)row_offset;
    if (idx >= total) {
      continue;
    }

    const struct sid_playlist_entry *entry =
        sid_playlist_get(tui->config.playlist, tui->filtered_indices[idx]);
    if (!entry) {
      continue;
    }

    bool selected = (idx == tui->focus);
    const char *playing_path = tui->config.player
        ? sid_player_current_path(tui->config.player) : NULL;
    bool is_playing = playing_path && entry
        && strcmp(playing_path, entry->path) == 0;

    if (selected) {
      if (tui->colors_enabled) {
        attron(COLOR_PAIR(SID_TUI_CP_SELECTED));
      } else {
        attron(A_REVERSE);
      }
    } else if (is_playing && tui->colors_enabled) {
      attron(COLOR_PAIR(SID_TUI_CP_PLAYING) | A_BOLD);
    } else if (tui->colors_enabled) {
      attron(COLOR_PAIR(SID_TUI_CP_NORMAL));
    }

    int name_width = cols - 6;
    if (name_width < 0) {
      name_width = 0;
    }

    char line[1024];
    snprintf(line, sizeof(line), "%c%-4zu %.*s",
             is_playing ? '>' : ' ',
             idx + 1, name_width, entry->display_name);
    int max_chars = cols;
    if (max_chars > (int)sizeof(line) - 1) {
      max_chars = (int)sizeof(line) - 1;
    }
    mvaddnstr(row, 0, line, max_chars);

    if (selected) {
      if (tui->colors_enabled) {
        attroff(COLOR_PAIR(SID_TUI_CP_SELECTED));
      } else {
        attroff(A_REVERSE);
      }
    } else if (is_playing && tui->colors_enabled) {
      attroff(COLOR_PAIR(SID_TUI_CP_PLAYING) | A_BOLD);
    }
  }
}

static void sid_tui_render_info(struct sid_tui *tui,
                                const struct sid_tui_layout *layout, int cols) {
  if (!tui || !layout) {
    return;
  }

  int row = layout->info_start;
  const struct sid_playlist_entry *current = sid_tui_current_entry(tui);

  if (tui->colors_enabled) { attron(COLOR_PAIR(SID_TUI_CP_LABEL) | A_DIM); }
  mvhline(row - 1, 0, ACS_HLINE, cols);
  if (tui->colors_enabled) { attroff(COLOR_PAIR(SID_TUI_CP_LABEL) | A_DIM); }

  int printed = 0;
  const int available = layout->info_height;

  if (!current) {
    if (printed < available) {
      sid_tui_print_line(
          row + printed, cols,
          "No SID files found. Add .sid files to your music directory.");
      printed++;
    }
    if (printed < available) {
      sid_tui_print_line(row + printed, cols, "Search : %s", tui->search);
      printed++;
    }
    if (printed < available) {
      sid_tui_print_line(row + printed, cols, "Status : %s", tui->status);
      printed++;
    }
    while (printed < available) {
      sid_tui_print_line(row + printed, cols, "");
      printed++;
    }
    return;
  }

  const char *title =
      current->has_metadata && current->metadata.title[0] != '\0'
          ? current->metadata.title
          : current->display_name;
  const char *author =
      current->has_metadata && current->metadata.author[0] != '\0'
          ? current->metadata.author
          : "Unknown";
  const char *released =
      current->has_metadata && current->metadata.released[0] != '\0'
          ? current->metadata.released
          : "Unknown";
  struct sid_player *player = tui->config.player;
  const struct sid_tune_metadata *meta =
      current->has_metadata ? &current->metadata : NULL;
  const char *loaded_path = player ? sid_player_current_path(player) : NULL;
  bool has_loaded_tune = loaded_path != NULL;
  bool showing_active_tune =
      has_loaded_tune && strcmp(loaded_path, current->path) == 0;

  char line_title[256];
  char line_format[128];
  char line_author[256];
  char line_released[256];
  char line_file[256];
  char line_relocation[128];
  char line_cpu[128];
  char line_frame[128];
  char line_subtunes[256];
  char line_playback[128];
  char line_speed[128];
  char line_trace[256];
  char line_elapsed[64];
  char line_clock[64];
  char line_timing[64];
  char line_search[SID_TUI_SEARCH_MAX + 16];
  char line_status[SID_TUI_STATUS_MAX + 16];

  snprintf(line_title, sizeof(line_title), "Title   : %s", title);
  if (meta) {
    const char *format_label =
        (meta->type == SID_TUNE_TYPE_RSID) ? "RSID" : "PSID";
    snprintf(line_format, sizeof(line_format), "Format  : %s v%u", format_label,
             meta->version);
  } else {
    snprintf(line_format, sizeof(line_format), "Format  : unknown");
  }
  snprintf(line_author, sizeof(line_author), "Author  : %s", author);
  snprintf(line_released, sizeof(line_released), "Released: %s", released);
  snprintf(line_file, sizeof(line_file), "File    : %s", current->path);
  if (meta && meta->relocatable) {
    snprintf(line_relocation, sizeof(line_relocation),
             "Reloc   : $%02X (%u pages)", meta->relocation_start_page,
             (unsigned int)meta->relocation_page_count);
  } else {
    snprintf(line_relocation, sizeof(line_relocation), "Reloc   : none");
  }

  size_t total_subtunes =
      (current->subtune_count > 0) ? (size_t)current->subtune_count : 1u;
  size_t active_subtune = 1u;
  if (player && showing_active_tune) {
    active_subtune = sid_player_current_subtune(player) + 1u;
  } else {
    active_subtune = sid_entry_default_subtune(current) + 1u;
  }
  if (active_subtune == 0) {
    active_subtune = 1u;
  }
  if (active_subtune > total_subtunes) {
    active_subtune = total_subtunes;
  }
  snprintf(line_subtunes, sizeof(line_subtunes),
           "Subtunes: %zu/%zu | Load: $%04X Init: $%04X Play: $%04X",
           active_subtune, total_subtunes, current->metadata.load_address,
           current->metadata.init_address, current->metadata.play_address);

  const char *state_word = "Stopped";
  if (player) {
    enum sid_player_state state = sid_player_state(player);
    switch (state) {
    case SID_PLAYER_STATE_PLAYING:
      state_word = "Playing";
      break;
    case SID_PLAYER_STATE_PAUSED:
      state_word = "Paused";
      break;
    case SID_PLAYER_STATE_STOPPED:
    default:
      state_word = "Stopped";
      break;
    }
  }
  if (!player) {
    snprintf(line_playback, sizeof(line_playback), "Playback: Unavailable");
  } else if (!has_loaded_tune) {
    snprintf(line_playback, sizeof(line_playback),
             "Playback: %s (no tune loaded)", state_word);
  } else if (showing_active_tune) {
    snprintf(line_playback, sizeof(line_playback), "Playback: %s (this tune)",
             state_word);
  } else {
    snprintf(line_playback, sizeof(line_playback), "Playback: %s (other tune)",
             state_word);
  }

  double speed_factor = sid_player_speed(player);
  bool fast = sid_player_fast_forwarding(player);
  snprintf(line_speed, sizeof(line_speed), "Speed  : %.1fx%s", speed_factor,
           fast ? " (fast)" : "");

  bool trace_supported = player && sid_player_trace_supported(player);
  if (!trace_supported) {
    snprintf(line_trace, sizeof(line_trace),
             "Trace   : unavailable (launch with --trace-log <path>)");
  } else {
    bool trace_on = sid_player_trace_enabled(player);
    const char *trace_dest = sid_player_trace_destination(player);
    if (trace_dest && trace_dest[0] != '\0') {
      snprintf(line_trace, sizeof(line_trace), "Trace   : %s -> %s",
               trace_on ? "On" : "Off", trace_dest);
    } else {
      snprintf(line_trace, sizeof(line_trace), "Trace   : %s",
               trace_on ? "On" : "Off");
    }
  }

  if (player && showing_active_tune) {
    double elapsed = sid_player_elapsed_seconds(player);
    int minutes = (int)(elapsed / 60.0);
    int seconds = (int)elapsed % 60;
    snprintf(line_elapsed, sizeof(line_elapsed), "Elapsed : %02d:%02d", minutes,
             seconds);
  } else {
    snprintf(line_elapsed, sizeof(line_elapsed), "Elapsed : --:--");
  }

  const char *clock_label =
      sid_player_is_ntsc(tui->config.player) ? "NTSC" : "PAL";
  double clock = sid_player_clock_hz(tui->config.player);
  bool clock_forced =
      tui->config.player && sid_player_clock_forced(tui->config.player);
  if (clock <= 0.0) {
    snprintf(line_clock, sizeof(line_clock), "CPU clk : %s", clock_label);
  } else if (clock_forced) {
    snprintf(line_clock, sizeof(line_clock), "CPU clk : %s (%.0f Hz, forced)",
             clock_label, clock);
  } else {
    snprintf(line_clock, sizeof(line_clock), "CPU clk : %s (%.0f Hz)",
             clock_label, clock);
  }
  enum sid_player_timing_mode timing_mode = SID_PLAYER_TIMING_VBLANK;
  double timing_hz = 0.0;
  if (tui->config.player) {
    timing_mode = sid_player_timing_mode(tui->config.player);
    timing_hz = sid_player_timing_rate_hz(tui->config.player);
  }
  const char *timing_label =
      (timing_mode == SID_PLAYER_TIMING_CIA) ? "CIA Timer" : "VBlank";
  if (timing_hz <= 0.0) {
    timing_hz = (timing_mode == SID_PLAYER_TIMING_CIA)
                    ? 60.0
                    : (sid_player_is_ntsc(tui->config.player) ? 60.0 : 50.0);
  }
  snprintf(line_timing, sizeof(line_timing), "Timing  : %s (%.1f Hz)",
           timing_label, timing_hz);
  double cycles_per_sec = sid_player_cycles_per_second(tui->config.player);
  double util = (clock > 0.0) ? (cycles_per_sec / clock) * 100.0 : 0.0;
  if (cycles_per_sec <= 0.0) {
    snprintf(line_cpu, sizeof(line_cpu), "CPU cyc: --");
  } else {
    snprintf(line_cpu, sizeof(line_cpu), "CPU cyc: %.2fM/s (%.0f%%)",
             cycles_per_sec / 1e6, util);
  }

  double frame_cycles = sid_player_cycles_per_frame(player);
  double frame_ms = (clock > 0.0 && frame_cycles > 0.0)
                        ? (frame_cycles / clock) * 1000.0
                        : 0.0;
  if (frame_cycles > 0.0) {
    snprintf(line_frame, sizeof(line_frame), "Frame  : %.0f cyc (%.2f ms)",
             frame_cycles, frame_ms);
  } else {
    snprintf(line_frame, sizeof(line_frame), "Frame  : --");
  }
  snprintf(line_search, sizeof(line_search), "Search  : %s", tui->search);
  snprintf(line_status, sizeof(line_status), "Status  : %s", tui->status);

  const char *lines[] = {
      line_title,      line_author,   line_released,
      line_playback,   line_elapsed,  line_subtunes,
      line_timing,     line_clock,
      line_status,
      line_format,     line_cpu,      line_frame,
      line_relocation, line_search,
      line_trace,      line_speed,    line_file,
  };

  size_t line_count = sizeof(lines) / sizeof(lines[0]);
  for (size_t i = 0; i < line_count && printed < available; ++i) {
    sid_tui_print_info_line(row + printed, cols, tui->colors_enabled, lines[i]);
    printed++;
  }
  while (printed < available) {
    sid_tui_print_line(row + printed, cols, "");
    printed++;
  }
}

static size_t
sid_entry_default_subtune(const struct sid_playlist_entry *entry) {
  if (!entry) {
    return 0;
  }
  if (entry->metadata.start_song > 0) {
    size_t start = entry->metadata.start_song - 1u;
    if (start < (size_t)entry->subtune_count) {
      return start;
    }
  }
  return 0;
}

static size_t sid_tui_current_subtune_index(const struct sid_tui *tui) {
  const struct sid_playlist_entry *entry = sid_tui_current_entry(tui);
  if (!entry) {
    return 0;
  }
  if (tui && tui->config.player) {
    const char *path = sid_player_current_path(tui->config.player);
    if (path && strcmp(path, entry->path) == 0) {
      return sid_player_current_subtune(tui->config.player);
    }
  }
  return sid_entry_default_subtune(entry);
}

static void sid_tui_toggle_play(struct sid_tui *tui) {
  if (!tui) {
    return;
  }

  const struct sid_playlist_entry *entry = sid_tui_current_entry(tui);
  if (!entry) {
    sid_tui_set_status(tui, "Nothing selected to play.");
    return;
  }

  if (!tui->config.player) {
    sid_tui_set_status(tui, "Playback engine not initialised.");
    return;
  }

  struct sid_player *player = tui->config.player;
  const char *current_path = sid_player_current_path(player);
  size_t current_subtune = sid_player_current_subtune(player);
  size_t requested_subtune = sid_tui_current_subtune_index(tui);
  bool same_tune = current_path && strcmp(current_path, entry->path) == 0 &&
                   current_subtune == requested_subtune;

  enum sid_player_state state = sid_player_state(player);

  if (!same_tune) {
    if (sid_player_load(player, entry->path, requested_subtune) != 0) {
      sid_tui_set_status(tui, "Failed to load \"%s\".", entry->display_name);
      return;
    }
    if (sid_player_play(player) != 0) {
      sid_tui_set_status(tui, "Failed to start \"%s\".", entry->display_name);
      return;
    }
    sid_tui_set_status(tui, "Playing \"%s\" (subtune %zu).",
                       entry->display_name, requested_subtune + 1);
    return;
  }

  if (state == SID_PLAYER_STATE_PLAYING) {
    if (sid_player_pause(player, true) == 0) {
      sid_tui_set_status(tui, "Paused \"%s\".", entry->display_name);
    } else {
      sid_tui_set_status(tui, "Failed to pause \"%s\".", entry->display_name);
    }
  } else if (state == SID_PLAYER_STATE_PAUSED) {
    if (sid_player_pause(player, false) == 0) {
      sid_tui_set_status(tui, "Resumed \"%s\".", entry->display_name);
    } else {
      sid_tui_set_status(tui, "Failed to resume \"%s\".", entry->display_name);
    }
  } else {
    if (sid_player_play(player) == 0) {
      sid_tui_set_status(tui, "Playing \"%s\".", entry->display_name);
    } else {
      sid_tui_set_status(tui, "Failed to start \"%s\".", entry->display_name);
    }
  }
}

static void sid_tui_change_subtune(struct sid_tui *tui, int delta) {
  if (!tui || !tui->config.player) {
    return;
  }

  const struct sid_playlist_entry *entry = sid_tui_current_entry(tui);
  if (!entry) {
    sid_tui_set_status(tui, "No entry selected.");
    return;
  }

  size_t total = entry->subtune_count > 0 ? entry->subtune_count : 1;
  if (total <= 1) {
    sid_tui_set_status(tui, "Only one subtune available.");
    return;
  }

  struct sid_player *player = tui->config.player;
  const char *current_path = sid_player_current_path(player);
  enum sid_player_state prev_state = sid_player_state(player);

  if (!current_path || strcmp(current_path, entry->path) != 0) {
    size_t base = sid_entry_default_subtune(entry);
    if (sid_player_load(player, entry->path, base) != 0) {
      sid_tui_set_status(tui, "Failed to load \"%s\".", entry->display_name);
      return;
    }
    if (prev_state == SID_PLAYER_STATE_PLAYING) {
      sid_player_play(player);
    }
  }

  size_t current = sid_player_current_subtune(player);
  size_t next = (current + total + (delta % (int)total)) % total;

  if (sid_player_change_subtune(player, next) == 0) {
    sid_tui_set_status(tui, "Switched to subtune %zu/%zu.", next + 1, total);
  } else {
    sid_tui_set_status(tui, "Failed to switch subtune.");
  }
}

static void sid_tui_render_animation(struct sid_tui *tui,
                                     const struct sid_tui_layout *layout,
                                     int cols) {
  if (!tui || !layout || layout->anim_height <= 0) {
    return;
  }

  bool colors = tui->colors_enabled;
  int start = layout->anim_start;

  if (colors) { attron(COLOR_PAIR(SID_TUI_CP_LABEL) | A_DIM); }
  mvhline(start - 1, 0, ACS_HLINE, cols);
  if (colors) { attroff(COLOR_PAIR(SID_TUI_CP_LABEL) | A_DIM); }

  struct sid_player *player = tui->config.player;
  size_t voice_count = 0;
  const double *levels = sid_player_voice_levels(player, &voice_count);
  double mix_level = sid_player_mix_level(player);
  bool fast = player && sid_player_fast_forwarding(player);

  move(start, 0);
  clrtoeol();
  if (colors) { attron(COLOR_PAIR(SID_TUI_CP_LABEL) | A_BOLD); }
  addstr(fast ? "VOICES  [FAST]" : "VOICES");
  if (colors) { attroff(COLOR_PAIR(SID_TUI_CP_LABEL) | A_BOLD); }

  int rows_available = layout->anim_height - 1;
  if (rows_available <= 0) {
    return;
  }

  int required_rows = (int)voice_count + 1;
  if (required_rows > rows_available) {
    required_rows = rows_available;
  }

  /* Voice bar colors: V1=cyan, V2=yellow, V3=magenta, mix=green */
  static const int bar_pairs[] = {
      SID_TUI_CP_LABEL, SID_TUI_CP_PLAYING, SID_TUI_CP_V3_BAR
  };

  for (int i = 0; i < rows_available; ++i) {
    int row = start + 1 + i;
    move(row, 0);
    clrtoeol();

    if (!player || !levels || i >= required_rows) {
      continue;
    }

    bool is_mix = (i >= (int)voice_count);
    double value = is_mix ? mix_level : levels[i];
    double magnitude = fabs(value);
    if (isnan(magnitude)) {
      magnitude = 0.0;
    } else if (magnitude > 1.0) {
      magnitude = 1.0;
    }

    char label[24];
    if (is_mix) {
      snprintf(label, sizeof(label), "MX %+6.2f ", value);
    } else {
      snprintf(label, sizeof(label), "V%d %+6.2f ", i + 1, value);
    }
    int label_len = (int)strlen(label);
    int bar_width = cols - label_len;
    if (bar_width < 0) {
      bar_width = 0;
    }

    if (colors) { attron(A_DIM); }
    mvaddnstr(row, 0, label, label_len);
    if (colors) { attroff(A_DIM); }

    if (bar_width == 0) {
      continue;
    }

    int bar_pair = SID_TUI_CP_NORMAL;
    if (colors) {
      bar_pair = is_mix ? SID_TUI_CP_NORMAL
                        : (i < 3 ? bar_pairs[i] : SID_TUI_CP_NORMAL);
      attron(COLOR_PAIR(bar_pair));
    }

    double filled_exact = magnitude * (double)bar_width;
    int filled_full = (int)filled_exact;
    int partial = (int)((filled_exact - (double)filled_full) * 8.0);
    if (partial >= 8) {
      filled_full++;
      partial = 0;
    }
    if (filled_full > bar_width) {
      filled_full = bar_width;
    }

    move(row, label_len);
    for (int j = 0; j < bar_width; ++j) {
      if (j < filled_full) {
        addstr("\xe2\x96\x88"); /* full block U+2588 */
      } else if (j == filled_full && partial > 0) {
        addstr(sid_tui_bar_subblock(partial));
      } else {
        addch(' ');
      }
    }

    if (colors) {
      attroff(COLOR_PAIR(bar_pair));
    }
  }
}

static void sid_tui_render_footer(struct sid_tui *tui,
                                  const struct sid_tui_layout *layout,
                                  int cols) {
  if (!layout) {
    return;
  }
  bool colors = tui && tui->colors_enabled;

  if (colors) { attron(COLOR_PAIR(SID_TUI_CP_LABEL) | A_DIM); }
  mvhline(layout->footer_row - 1, 0, ACS_HLINE, cols);
  if (colors) { attroff(COLOR_PAIR(SID_TUI_CP_LABEL) | A_DIM); }

  /* Render footer with [key] highlighted in yellow, descriptions dimmed. */
  static const char *text =
      "[Arrows] Navigate  [Enter/Space] Play/Pause  [</> ] Subtune"
      "  [F] Fast  [R] Restart  [T] Trace  [Bksp] Clear  [q] Quit";

  move(layout->footer_row, 0);
  clrtoeol();

  const char *p = text;
  while (*p) {
    if (getcurx(stdscr) >= cols - 1) {
      break;
    }
    if (*p == '[') {
      const char *end = strchr(p + 1, ']');
      if (end) {
        if (colors) { attron(COLOR_PAIR(SID_TUI_CP_PLAYING) | A_BOLD); }
        for (const char *q = p; q <= end; q++) {
          addch((unsigned char)*q);
        }
        if (colors) { attroff(COLOR_PAIR(SID_TUI_CP_PLAYING) | A_BOLD); }
        p = end + 1;
        continue;
      }
    }
    /* Non-bracket text: find next '[' and print as a dim block */
    const char *seg_start = p;
    while (*p && *p != '[') {
      p++;
    }
    if (colors) { attron(A_DIM); }
    addnstr(seg_start, (int)(p - seg_start));
    if (colors) { attroff(A_DIM); }
  }
}

static void sid_tui_render_header(struct sid_tui *tui,
                                  const struct sid_tui_layout *layout,
                                  int cols) {
  if (!layout || layout->header_height <= 0) {
    return;
  }
  bool colors = tui && tui->colors_enabled;

  static const char *banner_large[] = {

[0]="  █████████   ███      █████ ██████   ██████           ███           █████                      ",
[1]=" ███▒▒▒▒▒███ ▒▒▒      ▒▒███ ▒▒██████ ██████           ▒▒▒           ▒▒███                       ",
[2]="▒███    ▒▒▒  ████   ███████  ▒███▒█████▒███   ██████  ████   █████  ███████    ██████  ████████ ",
[3]="▒▒█████████ ▒▒███  ███▒▒███  ▒███▒▒███ ▒███  ███▒▒███▒▒███  ███▒▒  ▒▒▒███▒    ███▒▒███▒▒███▒▒███",
[4]=" ▒▒▒▒▒▒▒▒███ ▒███ ▒███ ▒███  ▒███ ▒▒▒  ▒███ ▒███████  ▒███ ▒▒█████   ▒███    ▒███████  ▒███ ▒▒▒ ",
[5]=" ███    ▒███ ▒███ ▒███ ▒███  ▒███      ▒███ ▒███▒▒▒   ▒███  ▒▒▒▒███  ▒███ ███▒███▒▒▒   ▒███     ",
[6]="▒▒█████████  █████▒▒████████ █████     █████▒▒██████  █████ ██████   ▒▒█████ ▒▒██████  █████    ",
[7]=" ▒▒▒▒▒▒▒▒▒  ▒▒▒▒▒  ▒▒▒▒▒▒▒▒ ▒▒▒▒▒     ▒▒▒▒▒  ▒▒▒▒▒▒  ▒▒▒▒▒ ▒▒▒▒▒▒     ▒▒▒▒▒   ▒▒▒▒▒▒  ▒▒▒▒▒     ",
[8]="____________________________________________________________________________________KIM_________"};

  static const char *banner_small[] = {
      "  _________.__    .___ _____         .__          __                ",
      " /   _____/|__| __| _//     \\   ____ |__| _______/  |_  ___________ ",
      " \\_____  \\ |  |/ __ |/  \\ /  \\_/ __ \\|  |/  ___/\\   __\\/ __ \\_  __ \\",
      " /        \\|  / /_/ /    Y    \\  ___/|  |\\___ \\  |  | \\  ___/|  | \\/",
      "/_______  /|__\\____ \\____|__  /\\___  >__/____  > |__|  \\___  >__|   ",
      "        \\/         \\/       \\/     \\/        \\/            \\/       "};

  static const char *banner_micro[] = {
      " +---------------------+",
      " |  >> SIDMEISTER <<   |",
      " |    C64 .sid music   |",
      " +---------------------+"};

  const char **banner = NULL;
  size_t lines = 0;
  if (layout->header_style == 2) {
    banner = banner_large;
    lines = sizeof(banner_large) / sizeof(banner_large[0]);
  } else if (layout->header_style == 1) {
    banner = banner_small;
    lines = sizeof(banner_small) / sizeof(banner_small[0]);
  } else if (layout->header_style == 3) {
    banner = banner_micro;
    lines = sizeof(banner_micro) / sizeof(banner_micro[0]);
  }

  if (!banner) {
    return;
  }

  for (size_t i = 0; i < lines && (int)i < layout->header_height; ++i) {
    bool is_last = (i == lines - 1) && layout->header_style == 2;
    if (colors) {
      if (is_last) {
        attrset(COLOR_PAIR(SID_TUI_CP_NORMAL) | A_DIM);
      } else {
        attrset(COLOR_PAIR(SID_TUI_CP_LABEL) | A_BOLD);
      }
    }
    sid_tui_print_line((int)i, cols, "%s", banner[i]);
  }
  if (colors) {
    attrset(COLOR_PAIR(SID_TUI_CP_NORMAL));
  }
}

static void sid_tui_render(struct sid_tui *tui,
                           const struct sid_tui_layout *layout, int cols) {
  if (!tui || !layout) {
    return;
  }

  erase();

  if (tui->colors_enabled) {
    attrset(COLOR_PAIR(SID_TUI_CP_NORMAL));
  } else {
    attrset(A_NORMAL);
  }

  sid_tui_render_header(tui, layout, cols);
  if (tui->colors_enabled) {
    attrset(COLOR_PAIR(SID_TUI_CP_NORMAL));
  } else {
    attrset(A_NORMAL);
  }

  /* Search row */
  {
    move(layout->search_row, 0);
    clrtoeol();
    if (tui->colors_enabled) { attron(COLOR_PAIR(SID_TUI_CP_LABEL) | A_BOLD); }
    addstr("Search");
    if (tui->colors_enabled) {
      attroff(COLOR_PAIR(SID_TUI_CP_LABEL) | A_BOLD);
      attron(A_DIM);
    }
    addstr(": ");
    if (tui->colors_enabled) {
      attroff(A_DIM);
      attron(COLOR_PAIR(SID_TUI_CP_VALUE));
    }
    if (tui->search[0] != '\0') {
      addnstr(tui->search, cols - 10);
      if (tui->colors_enabled) {
        attroff(COLOR_PAIR(SID_TUI_CP_VALUE));
        attron(COLOR_PAIR(SID_TUI_CP_PLAYING) | A_BOLD);
      }
      addch('|');
    } else {
      if (tui->colors_enabled) { attroff(COLOR_PAIR(SID_TUI_CP_VALUE)); attron(A_DIM); }
      addch('_');
    }
    if (tui->colors_enabled) { attrset(COLOR_PAIR(SID_TUI_CP_NORMAL)); }
  }

  sid_tui_render_list(tui, layout, cols);

  if (tui->colors_enabled) {
    attrset(COLOR_PAIR(SID_TUI_CP_NORMAL));
  } else {
    attrset(A_NORMAL);
  }

  sid_tui_render_info(tui, layout, cols);
  if (tui->colors_enabled) {
    attrset(COLOR_PAIR(SID_TUI_CP_NORMAL));
  } else {
    attrset(A_NORMAL);
  }
  sid_tui_render_animation(tui, layout, cols);
  if (tui->colors_enabled) {
    attrset(COLOR_PAIR(SID_TUI_CP_NORMAL));
  } else {
    attrset(A_NORMAL);
  }
  sid_tui_render_footer(tui, layout, cols);

  refresh();
}

static void sid_tui_adjust_focus(struct sid_tui *tui, size_t new_focus,
                                 int list_height) {
  if (!tui || list_height <= 0) {
    return;
  }

  if (tui->filtered_count == 0) {
    tui->focus = 0;
    tui->scroll = 0;
    return;
  }

  if (new_focus >= tui->filtered_count) {
    new_focus = tui->filtered_count - 1;
  }

  tui->focus = new_focus;

  size_t visible = (size_t)list_height;
  if (visible == 0 || visible >= tui->filtered_count) {
    tui->scroll = 0;
    return;
  }

  if (tui->focus < tui->scroll) {
    tui->scroll = tui->focus;
  } else if (tui->focus >= tui->scroll + visible) {
    tui->scroll = tui->focus - visible + 1;
  }
}

static void sid_tui_update_search(struct sid_tui *tui, int list_height) {
  if (!tui) {
    return;
  }

  sid_tui_rebuild_filter(tui);

  size_t total = sid_playlist_count(tui->config.playlist);

  if (tui->filtered_count == 0) {
    if (tui->search[0] == '\0') {
      sid_tui_set_status(tui, "No SID files found.");
    } else {
      sid_tui_set_status(tui, "No matches for \"%s\".", tui->search);
    }
  } else {
    sid_tui_set_status(tui, "Showing %zu of %zu tracks.", tui->filtered_count,
                       total);
  }

  sid_tui_adjust_focus(tui, 0, list_height);
}

static void sid_tui_handle_character(struct sid_tui *tui, int ch,
                                     int list_height) {
  if (!tui) {
    return;
  }

  switch (ch) {
  case ' ':
  case '\n':
  case KEY_ENTER:
    sid_tui_toggle_play(tui);
    return;
  case KEY_UP:
    if (tui->focus > 0) {
      sid_tui_adjust_focus(tui, tui->focus - 1, list_height);
    }
    break;
  case KEY_DOWN:
    sid_tui_adjust_focus(tui, tui->focus + 1, list_height);
    break;
  case KEY_PPAGE:
    if (list_height > 0) {
      size_t target = (tui->focus > (size_t)list_height)
                          ? tui->focus - (size_t)list_height
                          : 0;
      sid_tui_adjust_focus(tui, target, list_height);
    }
    break;
  case KEY_NPAGE:
    if (list_height > 0) {
      size_t target = tui->focus + (size_t)list_height;
      sid_tui_adjust_focus(tui, target, list_height);
    }
    break;
  case KEY_HOME:
    sid_tui_adjust_focus(tui, 0, list_height);
    break;
  case KEY_END:
    if (tui->filtered_count > 0) {
      sid_tui_adjust_focus(tui, tui->filtered_count - 1, list_height);
    }
    break;
  case KEY_BACKSPACE:
  case 127:
  case '\b':
    if (tui->search[0] != '\0') {
      size_t len = strlen(tui->search);
      tui->search[len - 1] = '\0';
      sid_tui_update_search(tui, list_height);
    }
    break;
  case 27: /* ESC */
  case 'q':
  case 'Q':
    tui->running = false;
    break;
  case '>':
    sid_tui_change_subtune(tui, 1);
    break;
  case '<':
    sid_tui_change_subtune(tui, -1);
    break;
  case KEY_RIGHT:
    sid_tui_change_subtune(tui, 1);
    break;
  case KEY_LEFT:
    sid_tui_change_subtune(tui, -1);
    break;
  case 'F':
    if (tui->config.player) {
      bool enable = !sid_player_fast_forwarding(tui->config.player);
      if (sid_player_set_fast_forward(tui->config.player, enable) == 0) {
        sid_tui_set_status(tui, enable ? "Fast-forward enabled."
                                       : "Fast-forward disabled.");
      } else {
        sid_tui_set_status(tui, "Failed to toggle fast-forward.");
      }
    }
    break;
  case 'r':
  case 'R':
    if (tui->config.player) {
      if (sid_player_restart(tui->config.player) == 0) {
        sid_tui_set_status(tui, "Restarted current subtune.");
      } else {
        sid_tui_set_status(tui, "Failed to restart subtune.");
      }
    }
    break;
  case 't':
  case 'T':
    if (tui->config.player) {
      bool enable = !sid_player_trace_enabled(tui->config.player);
      if (sid_player_set_trace_enabled(tui->config.player, enable) == 0) {
        const char *dest = sid_player_trace_destination(tui->config.player);
        if (enable) {
          if (dest && dest[0] != '\0') {
            sid_tui_set_status(tui, "Trace enabled -> %s", dest);
          } else {
            sid_tui_set_status(tui, "Trace enabled.");
          }
        } else {
          sid_tui_set_status(tui, "Trace disabled.");
        }
      } else {
        sid_tui_set_status(
            tui, "Trace unavailable. Launch with --trace-log <path>.");
      }
    }
    break;
  case '\t':
    sid_tui_set_status(tui,
                       "Use text input to filter titles. Backspace clears.");
    break;
  case KEY_RESIZE:
    clearok(stdscr, TRUE);
    break;
  default:
    break;
  }

  if (isprint(ch) && ch != ' ' && ch != '>' && ch != '<' && ch != 'F' &&
      ch != 'R' && ch != 't' && ch != 'T') {
    size_t len = strlen(tui->search);
    if (len + 1 < sizeof(tui->search)) {
      tui->search[len] = (char)ch;
      tui->search[len + 1] = '\0';
      sid_tui_update_search(tui, list_height);
    }
  }
}

int sid_tui_create(const struct sid_tui_config *config,
                   struct sid_tui **out_tui) {
  if (!config || !config->playlist || !out_tui) {
    return -1;
  }

  struct sid_tui *tui = calloc(1, sizeof(*tui));
  if (!tui) {
    return -1;
  }

  tui->config = *config;
  tui->search[0] = '\0';
  tui->status[0] = '\0';
  tui->running = false;
  tui->colors_enabled = false;

  if (sid_tui_allocate_filtered(tui) != 0) {
    free(tui);
    return -1;
  }

  sid_tui_rebuild_filter(tui);

  size_t total = sid_playlist_count(tui->config.playlist);
  if (total == 0) {
    sid_tui_set_status(tui, "No SID files were found.");
  } else {
    sid_tui_set_status(tui, "Loaded %zu SID files.", total);
  }

  *out_tui = tui;
  return 0;
}

void sid_tui_destroy(struct sid_tui *tui) {
  if (!tui) {
    return;
  }
  free(tui->filtered_indices);
  free(tui);
}

int sid_tui_run(struct sid_tui *tui) {
  if (!tui) {
    return -1;
  }

  if (!tui->config.playlist) {
    return -1;
  }

  setlocale(LC_ALL, "");

  if (initscr() == NULL) {
    return -1;
  }

  keypad(stdscr, TRUE);
  timeout(100);
  noecho();
  cbreak();
  curs_set(0);

  if (has_colors()) {
    tui->colors_enabled = true;
    start_color();
#ifdef NCURSES_VERSION
    use_default_colors();
#endif
    init_pair(SID_TUI_CP_NORMAL,   COLOR_GREEN,   -1);
    init_pair(SID_TUI_CP_SELECTED, COLOR_BLACK,   COLOR_CYAN);
    init_pair(SID_TUI_CP_PLAYING,  COLOR_YELLOW,  -1);
    init_pair(SID_TUI_CP_LABEL,    COLOR_CYAN,    -1);
    init_pair(SID_TUI_CP_VALUE,    COLOR_WHITE,   -1);
    init_pair(SID_TUI_CP_V3_BAR,   COLOR_MAGENTA, -1);
  } else {
    tui->colors_enabled = false;
  }

  tui->running = true;

  while (tui->running) {
    int rows, cols;
    getmaxyx(stdscr, rows, cols);

    struct sid_tui_layout layout;
    sid_tui_compute_layout(rows, cols, &layout);

    if (tui->config.player) {
      sid_player_poll(tui->config.player);
    }

    sid_tui_render(tui, &layout, cols);

    int ch = getch();
    if (ch != ERR) {
      sid_tui_handle_character(tui, ch, layout.list_height);
    }

    tui->frame_tick++;
  }

  endwin();
  return 0;
}
