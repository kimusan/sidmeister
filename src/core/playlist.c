#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "sidmeister/playlist.h"
#include "sidmeister/psid_loader.h"

struct sid_playlist {
    struct sid_playlist_entry *entries;
    size_t count;
    size_t capacity;
    char *root_path;
};

static int ensure_capacity(struct sid_playlist *playlist, size_t additional)
{
    if (!playlist) {
        return -1;
    }

    size_t required = playlist->count + additional;
    if (required <= playlist->capacity) {
        return 0;
    }

    size_t new_capacity = playlist->capacity ? playlist->capacity * 2 : 16;
    while (new_capacity < required) {
        new_capacity *= 2;
    }

    struct sid_playlist_entry *new_entries =
        realloc(playlist->entries, new_capacity * sizeof(*new_entries));
    if (!new_entries) {
        return -1;
    }

    playlist->entries = new_entries;
    playlist->capacity = new_capacity;
    return 0;
}

static int has_sid_extension(const char *name)
{
    if (!name) {
        return 0;
    }

    const char *ext = strrchr(name, '.');
    if (!ext || ext == name) {
        return 0;
    }
    ext++; /* Skip '.' */
    return strcasecmp(ext, "sid") == 0;
}

static int append_entry(struct sid_playlist *playlist,
                        const char *path,
                        const struct sid_tune_metadata *metadata,
                        bool has_metadata,
                        const char *filename)
{
    if (!playlist || !path || !filename) {
        return -1;
    }

    if (ensure_capacity(playlist, 1) != 0) {
        return -1;
    }

    struct sid_playlist_entry *entry = &playlist->entries[playlist->count];
    memset(entry, 0, sizeof(*entry));

    size_t path_len = strlen(path) + 1;
    entry->path = calloc(path_len, sizeof(char));
    if (!entry->path) {
        return -1;
    }
    memcpy((char *)entry->path, path, path_len);

    const char *display_source = NULL;
    if (has_metadata && metadata && metadata->title[0] != '\0') {
        display_source = metadata->title;
    } else {
        display_source = filename;
    }

    size_t display_len = strlen(display_source) + 1;
    entry->display_name = calloc(display_len, sizeof(char));
    if (!entry->display_name) {
        free((char *)entry->path);
        entry->path = NULL;
        return -1;
    }
    memcpy((char *)entry->display_name, display_source, display_len);

    if (has_metadata && metadata) {
        entry->metadata = *metadata;
        entry->has_metadata = true;
    } else {
        memset(&entry->metadata, 0, sizeof(entry->metadata));
        entry->has_metadata = false;
    }

    entry->subtune_count = has_metadata && metadata ? metadata->songs : 1;
    if (entry->subtune_count <= 0) {
        entry->subtune_count = 1;
    }

    playlist->count += 1;
    return 0;
}

static int compare_entries(const void *lhs, const void *rhs)
{
    const struct sid_playlist_entry *a = lhs;
    const struct sid_playlist_entry *b = rhs;
    return strcasecmp(a->display_name, b->display_name);
}

static int scan_directory(struct sid_playlist *playlist, const char *root_path)
{
    DIR *dir = opendir(root_path);
    if (!dir) {
        return -1;
    }

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        if (!has_sid_extension(entry->d_name)) {
            continue;
        }

        size_t full_len = strlen(root_path) + 1 + strlen(entry->d_name) + 1;
        char *full_path = calloc(full_len, sizeof(char));
        if (!full_path) {
            closedir(dir);
            return -1;
        }
        snprintf(full_path, full_len, "%s/%s", root_path, entry->d_name);

        struct stat st;
        if (stat(full_path, &st) != 0 || !S_ISREG(st.st_mode)) {
            free(full_path);
            continue;
        }

        struct sid_tune_metadata metadata;
        memset(&metadata, 0, sizeof(metadata));
        bool has_metadata = psid_load_metadata(full_path, &metadata) == 0;

        int result = append_entry(playlist, full_path, &metadata, has_metadata, entry->d_name);
        free(full_path);
        if (result != 0) {
            closedir(dir);
            return -1;
        }
    }

    closedir(dir);

    if (playlist->count > 1) {
        qsort(playlist->entries, playlist->count, sizeof(*playlist->entries), compare_entries);
    }

    return 0;
}

int sid_playlist_create(const char *root_path, struct sid_playlist **out_playlist)
{
    if (!root_path || !out_playlist) {
        return -1;
    }

    struct sid_playlist *playlist = calloc(1, sizeof(*playlist));
    if (!playlist) {
        return -1;
    }

    playlist->root_path = calloc(strlen(root_path) + 1, sizeof(char));
    if (!playlist->root_path) {
        free(playlist);
        return -1;
    }
    memcpy(playlist->root_path, root_path, strlen(root_path) + 1);

    if (scan_directory(playlist, root_path) != 0) {
        sid_playlist_destroy(playlist);
        return -1;
    }

    *out_playlist = playlist;
    return 0;
}

void sid_playlist_destroy(struct sid_playlist *playlist)
{
    if (!playlist) {
        return;
    }

    for (size_t i = 0; i < playlist->count; ++i) {
        free((char *)playlist->entries[i].path);
        free((char *)playlist->entries[i].display_name);
    }
    free(playlist->entries);
    free(playlist->root_path);
    free(playlist);
}

size_t sid_playlist_count(const struct sid_playlist *playlist)
{
    if (!playlist) {
        return 0;
    }
    return playlist->count;
}

const struct sid_playlist_entry *sid_playlist_get(const struct sid_playlist *playlist, size_t index)
{
    if (!playlist || index >= playlist->count) {
        return NULL;
    }
    return &playlist->entries[index];
}
