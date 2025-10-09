#ifndef SIDMEISTER_PSID_LOADER_H
#define SIDMEISTER_PSID_LOADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum sid_tune_type {
    SID_TUNE_TYPE_PSID = 0,
    SID_TUNE_TYPE_RSID,
};

struct sid_tune_metadata {
    enum sid_tune_type type;
    uint16_t version;
    uint16_t flags;
    uint16_t load_address;
    uint16_t init_address;
    uint16_t play_address;
    uint16_t songs;
    uint16_t start_song;
    uint32_t speed_flags;
    uint16_t data_offset;
    uint32_t data_length;
    uint8_t relocation_start_page;
    uint8_t relocation_page_count;
    bool relocatable;
    char title[128];
    char author[128];
    char released[128];
};

int psid_load_metadata(const char *path, struct sid_tune_metadata *out_metadata);
int psid_load_data(const char *path, uint8_t *buffer, size_t buffer_size, size_t *out_size);

#endif /* SIDMEISTER_PSID_LOADER_H */
