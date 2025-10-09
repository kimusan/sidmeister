#ifndef SIDMEISTER_PLAYLIST_H
#define SIDMEISTER_PLAYLIST_H

#include <stddef.h>
#include <stdbool.h>

#include "sidmeister/psid_loader.h"

struct sid_playlist;

struct sid_playlist_entry {
    const char *path;
    const char *display_name;
    struct sid_tune_metadata metadata;
    bool has_metadata;
    int subtune_count;
};

int sid_playlist_create(const char *root_path, struct sid_playlist **out_playlist);
void sid_playlist_destroy(struct sid_playlist *playlist);

size_t sid_playlist_count(const struct sid_playlist *playlist);
const struct sid_playlist_entry *sid_playlist_get(const struct sid_playlist *playlist, size_t index);

#endif /* SIDMEISTER_PLAYLIST_H */
