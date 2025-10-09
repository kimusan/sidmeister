#ifndef SIDMEISTER_TUI_H
#define SIDMEISTER_TUI_H

#include <stddef.h>

struct sid_tui;
struct sid_playlist;
struct sid_player;

struct sid_tui_config {
    struct sid_playlist *playlist;
    struct sid_player *player;
};

int sid_tui_create(const struct sid_tui_config *config, struct sid_tui **out_tui);
void sid_tui_destroy(struct sid_tui *tui);
int sid_tui_run(struct sid_tui *tui);

#endif /* SIDMEISTER_TUI_H */
