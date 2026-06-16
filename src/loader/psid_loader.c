#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sidmeister/psid_loader.h"

static uint16_t read_be16(const uint8_t *bytes)
{
    return (uint16_t)((uint16_t)bytes[0] << 8 | (uint16_t)bytes[1]);
}

static uint32_t read_be32(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 24) |
           ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) |
           ((uint32_t)bytes[3]);
}

static void copy_string_field(char *dest, size_t dest_size, const uint8_t *src, size_t src_size)
{
    if (!dest || dest_size == 0) {
        return;
    }
    size_t copy_len = src_size;
    while (copy_len > 0 && src[copy_len - 1] == '\0') {
        copy_len--;
    }
    if (copy_len >= dest_size) {
        copy_len = dest_size - 1;
    }
    memcpy(dest, src, copy_len);
    dest[copy_len] = '\0';
}

int psid_load_metadata(const char *path, struct sid_tune_metadata *out_metadata)
{
    if (!path || !out_metadata) {
        return -1;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return -1;
    }

    uint8_t header[124];
    if (fread(header, 1, sizeof(header), fp) != sizeof(header)) {
        fclose(fp);
        return -1;
    }

    const uint8_t *cursor = header;
    bool is_psid = memcmp(cursor, "PSID", 4) == 0;
    bool is_rsid = memcmp(cursor, "RSID", 4) == 0;
    if (!is_psid && !is_rsid) {
        fclose(fp);
        return -1;
    }

    memset(out_metadata, 0, sizeof(*out_metadata));

    out_metadata->type = is_rsid ? SID_TUNE_TYPE_RSID : SID_TUNE_TYPE_PSID;

    cursor += 4;
    out_metadata->version = read_be16(cursor);
    cursor += 2;
    out_metadata->data_offset = read_be16(cursor);
    cursor += 2;
    out_metadata->load_address = read_be16(cursor);
    cursor += 2;
    out_metadata->init_address = read_be16(cursor);
    cursor += 2;
    out_metadata->play_address = read_be16(cursor);
    cursor += 2;
    out_metadata->songs = read_be16(cursor);
    cursor += 2;
    out_metadata->start_song = read_be16(cursor);
    cursor += 2;
    out_metadata->speed_flags = read_be32(cursor);
    cursor += 4;

    copy_string_field(out_metadata->title, sizeof(out_metadata->title), cursor, 32);
    cursor += 32;
    copy_string_field(out_metadata->author, sizeof(out_metadata->author), cursor, 32);
    cursor += 32;
    copy_string_field(out_metadata->released, sizeof(out_metadata->released), cursor, 32);
    cursor += 32; /* cursor now at offset +118 */

    if (out_metadata->version >= 2) {
        out_metadata->flags = read_be16(cursor);
        cursor += 2;
        out_metadata->relocation_start_page = *cursor++;
        out_metadata->relocation_page_count = *cursor++;
        out_metadata->relocatable = out_metadata->relocation_page_count != 0;
    }

    if (out_metadata->songs == 0) {
        out_metadata->songs = 1;
    }
    if (out_metadata->start_song == 0) {
        out_metadata->start_song = 1;
    }

    if (out_metadata->type == SID_TUNE_TYPE_RSID && out_metadata->version < 2) {
        fclose(fp);
        return -1;
    }

    long current_pos = ftell(fp);
    if (current_pos >= 0 && fseek(fp, 0, SEEK_END) == 0) {
        long end_pos = ftell(fp);
        if (end_pos >= 0 && end_pos >= (long)out_metadata->data_offset) {
            out_metadata->data_length = (uint32_t)(end_pos - (long)out_metadata->data_offset);
        }
    }

    fclose(fp);

    return 0;
}

int psid_load_data(const char *path, uint8_t *buffer, size_t buffer_size, size_t *out_size)
{
    if (!path || !buffer || buffer_size == 0) {
        return -1;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return -1;
    }

    uint8_t header[124];
    if (fread(header, 1, sizeof(header), fp) != sizeof(header)) {
        fclose(fp);
        return -1;
    }

    uint16_t data_offset = read_be16(header + 6); /* after magic and version */
    if (fseek(fp, data_offset, SEEK_SET) != 0) {
        fclose(fp);
        return -1;
    }

    size_t total_read = fread(buffer, 1, buffer_size, fp);
    int read_error = ferror(fp);
    fclose(fp);

    if (read_error) {
        return -1;
    }

    if (out_size) {
        *out_size = total_read;
    }

    return 0;
}
