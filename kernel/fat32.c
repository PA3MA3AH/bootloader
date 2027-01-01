#include "fat32.h"
#include "kheap.h"
#include "keyboard.h"
#include "storage.h"
#include "atomic32.h"

#include <stddef.h>
#include <stdint.h>

#define FAT32_SECTOR_SIZE              512U
#define FAT32_DIRENT_SIZE              32U
#define FAT32_MAX_PATH_COMPONENTS      64U
#define FAT32_MAX_COMPONENT_LEN        256U
#define FAT32_LFN_MAX_UNITS            255U
#define FAT32_LFN_MAX_ENTRIES          20U
#define FAT32_MAX_FILE_BYTES_TO_PRINT  (8U * 1024U)
#define FAT32_TEXT_PREVIEW_BYTES       (256U)
#define FAT32_VIEW_PAGE_LINES          (20U)
#define FAT32_VIEW_LINE_NUMBER_WIDTH   4
#define FAT32_DUMP_DEFAULT_BYTES       (256U)

typedef struct __attribute__((packed)) {
    uint8_t  jmp_boot[3];
    uint8_t  oem_name[8];
    uint16_t bytes_per_sector;
    uint8_t  sectors_per_cluster;
    uint16_t reserved_sector_count;
    uint8_t  num_fats;
    uint16_t root_entry_count;
    uint16_t total_sectors_16;
    uint8_t  media;
    uint16_t fat_size_16;
    uint16_t sectors_per_track;
    uint16_t num_heads;
    uint32_t hidden_sectors;
    uint32_t total_sectors_32;
    uint32_t fat_size_32;
    uint16_t ext_flags;
    uint16_t fs_version;
    uint32_t root_cluster;
    uint16_t fs_info;
    uint16_t backup_boot_sector;
    uint8_t  reserved[12];
    uint8_t  drive_number;
    uint8_t  reserved1;
    uint8_t  boot_signature;
    uint32_t volume_id;
    uint8_t  volume_label[11];
    uint8_t  fs_type[8];
} FAT32_BPB;

typedef struct __attribute__((packed)) {
    uint8_t name[11];
    uint8_t attr;
    uint8_t nt_reserved;
    uint8_t creation_time_tenths;
    uint16_t creation_time;
    uint16_t creation_date;
    uint16_t last_access_date;
    uint16_t first_cluster_hi;
    uint16_t write_time;
    uint16_t write_date;
    uint16_t first_cluster_lo;
    uint32_t file_size;
} FAT32_RAW_DIRENT;

static void fat_mem_zero(void *dst, uint64_t size) {
    uint8_t *p = (uint8_t*)dst;
    while (size--) {
        *p++ = 0;
    }
}

static void fat_mem_copy(void *dst, const void *src, uint64_t size) {
    uint8_t *d = (uint8_t*)dst;
    const uint8_t *s = (const uint8_t*)src;
    while (size--) {
        *d++ = *s++;
    }
}

static int fat_mem_eq(const void *a, const void *b, uint32_t size) {
    const uint8_t *pa = (const uint8_t*)a;
    const uint8_t *pb = (const uint8_t*)b;
    uint32_t i;
    for (i = 0; i < size; i++) {
        if (pa[i] != pb[i]) {
            return 0;
        }
    }
    return 1;
}

static void fat_copy_trim_ascii(char *dst, uint32_t dst_size, const uint8_t *src, uint32_t src_len) {
    uint32_t end = src_len;
    uint32_t i;
    uint32_t pos = 0;

    if (!dst || dst_size == 0) {
        return;
    }

    while (end > 0 && src[end - 1] == ' ') {
        end--;
    }

    for (i = 0; i < end && pos + 1 < dst_size; i++) {
        uint8_t c = src[i];
        dst[pos++] = (c >= 32 && c <= 126) ? (char)c : '.';
    }
    dst[pos] = '\0';
}

static uint32_t fat_read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int fat_is_eoc(uint32_t cluster) {
    return (cluster & FAT32_CLUSTER_MASK) >= FAT32_CLUSTER_EOC;
}

static int fat_is_valid_data_cluster(const FAT32_FS *fs, uint32_t cluster) {
    if (!fs) {
        return 0;
    }
    return cluster >= 2U && cluster < (fs->cluster_count + 2U);
}

static uint32_t fat_cluster_to_lba(const FAT32_FS *fs, uint32_t cluster) {
    return fs->first_data_sector + ((cluster - 2U) * (uint32_t)fs->sectors_per_cluster);
}

static int fat_read_partition_sector(const FAT32_FS *fs, uint64_t lba, uint8_t *buf) {
    if (!fs || !buf) {
        return 0;
    }
    return partition_read(fs->partition, lba, 1, buf);
}

static int fat_read_fat_entry(const FAT32_FS *fs, uint32_t cluster, uint32_t *out_next) {
    uint32_t fat_offset;
    uint32_t fat_sector;
    uint32_t sector_offset;
    uint8_t sector[FAT32_SECTOR_SIZE];

    if (!fs || !out_next) {
        return 0;
    }

    fat_offset = cluster * 4U;
    fat_sector = fs->first_fat_sector + (fat_offset / (uint32_t)fs->bytes_per_sector);
    sector_offset = fat_offset % (uint32_t)fs->bytes_per_sector;

    if (!fat_read_partition_sector(fs, fat_sector, sector)) {
        return 0;
    }

    if (sector_offset + 4U > (uint32_t)fs->bytes_per_sector) {
        return 0;
    }

    *out_next = fat_read_u32_le(&sector[sector_offset]) & FAT32_CLUSTER_MASK;
    return 1;
}

static void fat_short_name_to_string(const uint8_t raw[11], char *out, uint32_t out_size) {
    char base[9];
    char ext[4];
    uint32_t pos = 0;
    uint32_t i;

    if (!out || out_size == 0) {
        return;
    }

    fat_copy_trim_ascii(base, sizeof(base), raw, 8);
    fat_copy_trim_ascii(ext, sizeof(ext), raw + 8, 3);

    out[0] = '\0';

    for (i = 0; base[i] && pos + 1 < out_size; i++) {
        out[pos++] = base[i];
    }

    if (ext[0] && pos + 1 < out_size) {
        out[pos++] = '.';
        for (i = 0; ext[i] && pos + 1 < out_size; i++) {
            out[pos++] = ext[i];
        }
    }

    out[pos] = '\0';
}

static int fat_component_to_short_name(const char *component, uint8_t out[11]) {
    uint32_t i = 0;
    uint32_t base_len = 0;
    uint32_t ext_len = 0;
    int seen_dot = 0;

    if (!component || !component[0]) {
        return 0;
    }

    for (i = 0; i < 11; i++) {
        out[i] = ' ';
    }

    for (i = 0; component[i]; i++) {
        char c = component[i];

        if (c == '/') {
            return 0;
        }

        if (c == '.') {
            if (seen_dot) {
                return 0;
            }
            seen_dot = 1;
            continue;
        }

        if (c >= 'a' && c <= 'z') {
            c = (char)(c - ('a' - 'A'));
        }

        if (!((c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') ||
              c == '_' || c == '$' || c == '~' || c == '-' )) {
            return 0;
        }

        if (!seen_dot) {
            if (base_len >= 8U) {
                return 0;
            }
            out[base_len++] = (uint8_t)c;
        } else {
            if (ext_len >= 3U) {
                return 0;
            }
            out[8U + ext_len++] = (uint8_t)c;
        }
    }

    return base_len > 0U && (!seen_dot || ext_len > 0U);
}

/* Decode one strict UTF-8 code point. Reject overlong forms, surrogates
 * and values above U+10FFFF so invalid paths cannot alias real names. */
static int fat_utf8_decode_one(const char *s, uint32_t *out_cp, uint32_t *out_bytes) {
    const unsigned char *p = (const unsigned char *)s;
    uint32_t cp, need, i;

    if (p[0] < 0x80) {
        cp = p[0];
        need = 1;
    } else if ((p[0] & 0xE0) == 0xC0) {
        cp = p[0] & 0x1F;
        need = 2;
        if (cp < 2) return 0;
    } else if ((p[0] & 0xF0) == 0xE0) {
        cp = p[0] & 0x0F;
        need = 3;
    } else if ((p[0] & 0xF8) == 0xF0) {
        cp = p[0] & 0x07;
        need = 4;
        if (cp > 4) return 0;
    } else {
        return 0;
    }

    for (i = 1; i < need; ++i) {
        if ((p[i] & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    if ((need == 3 && cp < 0x800) || (need == 4 && cp < 0x10000)) return 0;
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    if (out_cp) *out_cp = cp;
    if (out_bytes) *out_bytes = need;
    return 1;
}

static int fat_lfn_cp_allowed(uint32_t cp) {
    if (cp == 0 || cp < 0x20 || cp == 0x7F || cp == 0xFFFF) return 0;
    if (cp >= 0xD800 && cp <= 0xDFFF) return 0;
    switch (cp) {
        case '"': case '*': case '/': case ':': case '<':
        case '>': case '?': case '\\': case '|':
            return 0;
        default:
            return 1;
    }
}

/* Convert a path component to UTF-16. Returns 1 for a valid FAT long name. */
static int fat_component_to_lfn_units(const char *component,
                                      uint16_t *out, uint32_t cap,
                                      uint32_t *out_len) {
    uint32_t len = 0;
    const char *p = component;

    if (!component || !out || !out_len || cap == 0) return 0;
    while (*p) {
        uint32_t cp, bytes;
        if (!fat_utf8_decode_one(p, &cp, &bytes) || !fat_lfn_cp_allowed(cp))
            return 0;
        if (cp <= 0xFFFF) {
            if (len >= cap) return 0;
            out[len++] = (uint16_t)cp;
        } else {
            uint32_t v = cp - 0x10000;
            if (len + 2 > cap) return 0;
            out[len++] = (uint16_t)(0xD800 + (v >> 10));
            out[len++] = (uint16_t)(0xDC00 + (v & 0x3FF));
        }
        p += bytes;
    }
    if (len == 0 || len > FAT32_LFN_MAX_UNITS) return 0;
    if ((len == 1 && out[0] == '.') ||
        (len == 2 && out[0] == '.' && out[1] == '.')) return 0;
    if (out[len - 1] == ' ' || out[len - 1] == '.') return 0;
    *out_len = len;
    return 1;
}

/* Convert UTF-16 code units to bounded UTF-8. */
static int fat_utf16_to_utf8(const uint16_t *units, uint32_t count,
                             char *out, uint32_t cap) {
    uint32_t i = 0, pos = 0;
    if (!units || !out || cap == 0) return 0;

    while (i < count) {
        uint32_t cp = units[i++];
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (i >= count) return 0;
            uint32_t lo = units[i++];
            if (lo < 0xDC00 || lo > 0xDFFF) return 0;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            return 0;
        }
        if (!fat_lfn_cp_allowed(cp)) return 0;
        unsigned char tmp[4];
        uint32_t n;
        if (cp < 0x80) {
            tmp[0] = (unsigned char)cp; n = 1;
        } else if (cp < 0x800) {
            tmp[0] = (unsigned char)(0xC0 | (cp >> 6));
            tmp[1] = (unsigned char)(0x80 | (cp & 0x3F)); n = 2;
        } else if (cp < 0x10000) {
            tmp[0] = (unsigned char)(0xE0 | (cp >> 12));
            tmp[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
            tmp[2] = (unsigned char)(0x80 | (cp & 0x3F)); n = 3;
        } else {
            tmp[0] = (unsigned char)(0xF0 | (cp >> 18));
            tmp[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
            tmp[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
            tmp[3] = (unsigned char)(0x80 | (cp & 0x3F)); n = 4;
        }
        if (pos + n + 1 > cap) return 0;
        for (uint32_t k = 0; k < n; ++k) out[pos++] = (char)tmp[k];
    }
    if (!pos) return 0;
    out[pos] = '\0';
    return 1;
}

static uint16_t fat_fold_unit(uint16_t c) {
    if (c >= 'a' && c <= 'z') return (uint16_t)(c - ('a' - 'A'));
    if (c >= 0x0430 && c <= 0x044F) return (uint16_t)(c - 0x20);
    if (c == 0x0451) return 0x0401;
    return c;
}

static int fat_utf16_equal_ci(const uint16_t *a, uint32_t alen,
                              const uint16_t *b, uint32_t blen) {
    if (alen != blen) return 0;
    for (uint32_t i = 0; i < alen; ++i)
        if (fat_fold_unit(a[i]) != fat_fold_unit(b[i])) return 0;
    return 1;
}

static uint8_t fat_short_checksum(const uint8_t name[11]) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 11; ++i)
        sum = (uint8_t)(((sum & 1) ? 0x80 : 0) + (sum >> 1) + name[i]);
    return sum;
}

/* Iterate path components without placing a whole path on the 16 KiB stack.
 * Accepts the same spellings as the old parser: optional leading spaces and
 * slash, repeated slashes, and trailing slash. Rejects over-long paths. */
typedef struct {
    const char *cursor;
    uint32_t count;
} FAT_PATH_CURSOR;

static int fat_path_init(FAT_PATH_CURSOR *pc, const char *path) {
    if (!pc || !path) return 0;
    const char *p = path;
    while (*p == ' ') ++p;
    if (*p == '/') ++p;
    pc->cursor = p;
    pc->count = 0;
    return 1;
}

static int fat_path_next(FAT_PATH_CURSOR *pc, char *out, uint32_t cap) {
    const char *p = pc->cursor;
    if (!out || cap == 0) return -1;
    while (*p == '/') ++p;
    if (!*p) { pc->cursor = p; return 0; }
    if (pc->count >= FAT32_MAX_PATH_COMPONENTS) return -1;
    uint32_t n = 0;
    while (*p && *p != '/') {
        if (n + 1 >= cap) return -1;
        out[n++] = *p++;
    }
    out[n] = '\0';
    pc->cursor = p;
    pc->count++;
    return 1;
}

static int fat_path_has_more(const FAT_PATH_CURSOR *pc) {
    const char *p = pc->cursor;
    while (*p == '/') ++p;
    return *p != '\0';
}

static int fat_is_dot_name(const uint8_t name[11]) {
    if (name[0] != '.' || (name[1] != ' ' && name[1] != '.')) return 0;
    for (uint32_t i = 2; i < 11; ++i)
        if (name[i] != ' ') return 0;
    return 1;
}

static int fat_fill_entry_info(const FAT32_RAW_DIRENT *raw, FAT32_DIR_ENTRY *out_entry) {
    uint32_t cluster;

    if (!raw || !out_entry) {
        return 0;
    }

    fat_mem_zero(out_entry, sizeof(*out_entry));
    fat_short_name_to_string(raw->name, out_entry->name, sizeof(out_entry->name));
    out_entry->attr = raw->attr;
    cluster = ((uint32_t)raw->first_cluster_hi << 16) | (uint32_t)raw->first_cluster_lo;
    out_entry->first_cluster = cluster;
    out_entry->size = raw->file_size;
    out_entry->is_dir = (raw->attr & FAT32_ATTR_DIRECTORY) ? 1 : 0;
    return 1;
}

typedef struct {
    int has_lfn;
    int lfn_valid;
    uint32_t lfn_count;
    uint64_t lfn_lba[FAT32_LFN_MAX_ENTRIES];
    uint32_t lfn_off[FAT32_LFN_MAX_ENTRIES];
} FAT_LFN_INFO;

typedef struct {
    FAT32_RAW_DIRENT raw;
    uint64_t lba;
    uint32_t offset;
    int has_lfn;
    int lfn_valid;
    uint32_t lfn_count;
    uint64_t lfn_lba[FAT32_LFN_MAX_ENTRIES];
    uint32_t lfn_off[FAT32_LFN_MAX_ENTRIES];
    char long_name[FAT32_NAME_MAX];
} FAT_SCAN_ENTRY;

/* Sequential directory iterator. It keeps the sector in memory, tracks an
 * in-progress LFN chain across sector/cluster boundaries, and yields only
 * real file/directory entries. Short-name scans touch the same sectors as
 * the original 8.3 code. */
typedef struct {
    const FAT32_FS *fs;
    uint32_t cluster;
    uint32_t remaining;
    uint32_t base_lba;
    uint32_t sector_index;
    int sector_loaded;
    uint64_t lba;
    uint32_t entry_index;
    uint8_t sector[FAT32_SECTOR_SIZE];
    int finished;
    int error;
    uint64_t free_lba; /* first deleted slot or terminator; data starts after LBA 0 */
    uint32_t free_offset;
    int free_is_terminator;

    int lfn_active;
    int lfn_valid;
    uint32_t lfn_max_ordinal;
    uint32_t lfn_expected;
    uint32_t lfn_count;
    uint32_t lfn_slots;
    uint8_t lfn_checksum;
    uint16_t lfn_units[FAT32_LFN_MAX_ENTRIES * 13];
    uint64_t lfn_lba[FAT32_LFN_MAX_ENTRIES];
    uint32_t lfn_off[FAT32_LFN_MAX_ENTRIES];
} FAT_DIR_ITER;

static void fat_iter_init(FAT_DIR_ITER *it, const FAT32_FS *fs, uint32_t cluster) {
    fat_mem_zero(it, sizeof(*it));
    it->fs = fs;
    it->cluster = cluster;
    it->remaining = fs->cluster_count;
    if (!fat_is_valid_data_cluster(fs, cluster)) {
        it->finished = 1;
        it->error = 1;
        return;
    }
    it->base_lba = fat_cluster_to_lba(fs, cluster);
    it->sector_index = 0;
}

static void fat_iter_lfn_store(FAT_DIR_ITER *it, const uint8_t *b, uint32_t ordinal) {
    if (ordinal < 1 || ordinal > FAT32_LFN_MAX_ENTRIES) {
        it->lfn_valid = 0;
        return;
    }
    uint32_t base = (ordinal - 1U) * 13U;
    for (uint32_t i = 0; i < 5; ++i)
        it->lfn_units[base + i] =
            (uint16_t)((uint16_t)b[1 + i * 2] | ((uint16_t)b[2 + i * 2] << 8));
    for (uint32_t i = 0; i < 6; ++i)
        it->lfn_units[base + 5 + i] =
            (uint16_t)((uint16_t)b[14 + i * 2] | ((uint16_t)b[15 + i * 2] << 8));
    for (uint32_t i = 0; i < 2; ++i)
        it->lfn_units[base + 11 + i] =
            (uint16_t)((uint16_t)b[28 + i * 2] | ((uint16_t)b[29 + i * 2] << 8));
}

static void fat_iter_add_lfn(FAT_DIR_ITER *it, const uint8_t *b,
                             uint64_t lba, uint32_t off) {
    uint8_t raw_ord = b[0];
    uint32_t ordinal = raw_ord & 0x3FU;
    int is_last = (raw_ord & 0x40U) != 0;
    uint8_t checksum = b[13];

    if (!it->lfn_active) {
        it->lfn_active = 1;
        it->lfn_valid = 1;
        it->lfn_count = 0;
        it->lfn_slots = 0;
        it->lfn_max_ordinal = 0;
        it->lfn_expected = 0;
        it->lfn_checksum = checksum;
        if (!is_last || (raw_ord & 0x80) || ordinal < 1 || ordinal > FAT32_LFN_MAX_ENTRIES) {
            it->lfn_valid = 0;
        } else {
            it->lfn_max_ordinal = ordinal;
            it->lfn_expected = ordinal - 1U;
        }
        it->lfn_count = 1;
        if (it->lfn_slots < FAT32_LFN_MAX_ENTRIES) {
            it->lfn_lba[it->lfn_slots] = lba;
            it->lfn_off[it->lfn_slots] = off;
            it->lfn_slots++;
        } else {
            it->lfn_valid = 0;
        }
        if (b[12] != 0 || b[26] != 0 || b[27] != 0) it->lfn_valid = 0;
        if (it->lfn_max_ordinal) fat_iter_lfn_store(it, b, ordinal);
        else it->lfn_valid = 0;
        return;
    }

    if ((raw_ord & 0xC0) || ordinal != it->lfn_expected || ordinal == 0) it->lfn_valid = 0;
    if (checksum != it->lfn_checksum || b[12] != 0 || b[26] != 0 || b[27] != 0)
        it->lfn_valid = 0;
    it->lfn_count++;
    if (it->lfn_slots < FAT32_LFN_MAX_ENTRIES) {
        it->lfn_lba[it->lfn_slots] = lba;
        it->lfn_off[it->lfn_slots] = off;
        it->lfn_slots++;
    } else {
        it->lfn_valid = 0;
    }
    if (ordinal >= 1 && ordinal <= FAT32_LFN_MAX_ENTRIES)
        fat_iter_lfn_store(it, b, ordinal);
    else
        it->lfn_valid = 0;
    if (it->lfn_expected) it->lfn_expected--;
}

static void fat_iter_finish_lfn(FAT_DIR_ITER *it, const FAT32_RAW_DIRENT *raw,
                                FAT_SCAN_ENTRY *out) {
    int ok = it->lfn_valid && it->lfn_max_ordinal >= 1 &&
             it->lfn_count == it->lfn_max_ordinal &&
             it->lfn_slots == it->lfn_max_ordinal &&
             it->lfn_expected == 0 &&
             it->lfn_checksum == fat_short_checksum(raw->name);
    uint32_t units = it->lfn_max_ordinal * 13U;
    uint32_t len = 0;

    out->has_lfn = 1;
    out->lfn_valid = 0;
    out->lfn_count = it->lfn_slots;
    if (ok) {
        while (len < units && it->lfn_units[len] != 0 &&
               it->lfn_units[len] != 0xFFFF) len++;
        if (!len || len > FAT32_LFN_MAX_UNITS || (len + 12U) / 13U != it->lfn_max_ordinal ||
            it->lfn_units[len - 1] == '.' || it->lfn_units[len - 1] == ' ' ||
            (len < units && it->lfn_units[len] != 0)) {
            ok = 0;
        } else {
            for (uint32_t i = len + 1; i < units; ++i)
                if (it->lfn_units[i] != 0xFFFF) {
                    ok = 0;
                    break;
                }
        }
    }
    if (ok && !fat_utf16_to_utf8(it->lfn_units, len, out->long_name,
                                 sizeof(out->long_name))) ok = 0;
    if (ok) {
        out->lfn_valid = 1;
        for (uint32_t i = 0; i < it->lfn_slots; ++i) {
            out->lfn_lba[i] = it->lfn_lba[i];
            out->lfn_off[i] = it->lfn_off[i];
        }
    }
    it->lfn_active = 0;
}

static int fat_iter_next(FAT_DIR_ITER *it, FAT_SCAN_ENTRY *out) {
    for (;;) {
        if (it->finished) return it->error ? -1 : 0;
        if (!it->sector_loaded) {
            if (it->sector_index >= it->fs->sectors_per_cluster) {
                if (!it->remaining) {
                    it->finished = 1;
                    it->error = 1;
                    return -1;
                }
                uint32_t next;
                if (!fat_read_fat_entry(it->fs, it->cluster, &next)) {
                    it->finished = 1;
                    it->error = 1;
                    return -1;
                }
                if (fat_is_eoc(next)) {
                    it->finished = 1;
                    return 0;
                }
                if (next == it->cluster || !fat_is_valid_data_cluster(it->fs, next)) {
                    it->finished = 1;
                    it->error = 1;
                    return -1;
                }
                it->remaining--;
                it->cluster = next;
                it->base_lba = fat_cluster_to_lba(it->fs, next);
                it->sector_index = 0;
            }
            it->lba = (uint64_t)it->base_lba + it->sector_index;
            if (!fat_read_partition_sector(it->fs, it->lba, it->sector)) {
                it->finished = 1;
                it->error = 1;
                return -1;
            }
            it->sector_index++;
            it->entry_index = 0;
            it->sector_loaded = 1;
        }
        if (it->entry_index >= FAT32_SECTOR_SIZE / FAT32_DIRENT_SIZE) {
            it->sector_loaded = 0;
            continue;
        }
        uint32_t e = it->entry_index++;
        uint32_t off = e * FAT32_DIRENT_SIZE;
        FAT32_RAW_DIRENT *raw = (FAT32_RAW_DIRENT *)&it->sector[off];

        if (!it->free_lba && (raw->name[0] == 0x00 || raw->name[0] == 0xE5)) {
            it->free_lba = it->lba;
            it->free_offset = off;
            it->free_is_terminator = !raw->name[0];
        }
        if (raw->name[0] == 0x00) {
            it->finished = 1;
            it->lfn_active = 0;
            return 0;
        }
        if (raw->name[0] == 0xE5) {
            it->lfn_active = 0;
            continue;
        }
        if (raw->attr == FAT32_ATTR_LFN) {
            fat_iter_add_lfn(it, it->sector + off, it->lba, off);
            continue;
        }
        if (raw->attr & FAT32_ATTR_VOLUME_ID) {
            it->lfn_active = 0;
            continue;
        }

        fat_mem_zero(out, sizeof(*out));
        fat_mem_copy(&out->raw, raw, FAT32_DIRENT_SIZE);
        out->lba = it->lba;
        out->offset = off;
        if (it->lfn_active) fat_iter_finish_lfn(it, raw, out);
        return 1;
    }
}

static int fat_find_entry_in_directory(const FAT32_FS *fs,
                                       uint32_t dir_cluster,
                                       const char *component,
                                       FAT32_DIR_ENTRY *out_entry, int *missing) {
    uint8_t target_name[11];
    int short_ok;
    uint16_t target_units[FAT32_LFN_MAX_UNITS + 1];
    uint32_t target_len = 0;
    int long_ok;

    if (!fs || !component || !out_entry) return 0;
    short_ok = fat_component_to_short_name(component, target_name);
    long_ok = fat_component_to_lfn_units(component, target_units,
                                         FAT32_LFN_MAX_UNITS + 1, &target_len);
    if (!short_ok && !long_ok) return 0;

    FAT_DIR_ITER it;
    fat_iter_init(&it, fs, dir_cluster);
    FAT_SCAN_ENTRY scan;
    for (;;) {
        int status = fat_iter_next(&it, &scan);
        if (status < 0) return 0;
        if (status == 0) {
            if (missing) *missing = 1;
            return 0;
        }
        if (short_ok && fat_mem_eq(scan.raw.name, target_name, 11)) {
            if (!fat_fill_entry_info(&scan.raw, out_entry)) return 0;
            if (scan.lfn_valid)
                fat_mem_copy(out_entry->name, scan.long_name,
                             sizeof(out_entry->name) < sizeof(scan.long_name)
                                 ? sizeof(out_entry->name) : sizeof(scan.long_name));
            return 1;
        }
        if (long_ok && scan.lfn_valid) {
            uint16_t entry_units[FAT32_LFN_MAX_UNITS + 1];
            uint32_t entry_len = 0;
            if (fat_component_to_lfn_units(scan.long_name, entry_units,
                                           FAT32_LFN_MAX_UNITS + 1, &entry_len) &&
                fat_utf16_equal_ci(target_units, target_len, entry_units, entry_len)) {
                if (!fat_fill_entry_info(&scan.raw, out_entry)) return 0;
                fat_mem_copy(out_entry->name, scan.long_name,
                             sizeof(out_entry->name) < sizeof(scan.long_name)
                                 ? sizeof(out_entry->name) : sizeof(scan.long_name));
                return 1;
            }
        }
    }
}

/* ============================================================
 * Stage 1: write primitives. Чистые добавки, read-paths не трогаем.
 * ============================================================ */

static int fat_write_partition_sector(const FAT32_FS *fs,
                                      uint64_t lba,
                                      const uint8_t *buf)
{
    if (!fs || !buf) {
        return 0;
    }
    return partition_write(fs->partition, lba, 1, buf);
}

/* The FAT is authoritative. Update the optional free-count cache only
 * after committing a change; cache errors must never trigger a retry. */
static int fat_adjust_fsinfo(const FAT32_FS *fs, uint32_t lba, int32_t delta) {
    uint8_t sector[FAT32_SECTOR_SIZE];
    if (lba >= fs->reserved_sector_count ||
        !fat_read_partition_sector(fs, lba, sector) ||
        fat_read_u32_le(sector) != 0x41615252U ||
        fat_read_u32_le(sector + 484) != 0x61417272U ||
        fat_read_u32_le(sector + 508) != 0xAA550000U) return 0;

    uint32_t count = fat_read_u32_le(sector + 488);
    if (count == UINT32_MAX) return 0; /* unknown */
    int64_t updated = (int64_t)count + delta;
    count = count > fs->cluster_count || updated < 0 || updated > fs->cluster_count
          ? UINT32_MAX : (uint32_t)updated;
    for (unsigned i = 0; i < 4; ++i) sector[488 + i] = (uint8_t)(count >> (8 * i));
    return fat_write_partition_sector(fs, lba, sector);
}

static void fat_adjust_free_count(const FAT32_FS *fs, int32_t delta) {
    if (!delta || !fs->fs_info || fs->fs_info == fs->backup_boot_sector) return;
    if (!fat_adjust_fsinfo(fs, fs->fs_info, delta)) return;
    if (fs->backup_boot_sector)
        fat_adjust_fsinfo(fs, (uint32_t)fs->backup_boot_sector + fs->fs_info, delta);
    block_flush(fs->partition->parent);
}

/* Mount requires 512-byte sectors. Preserve the reserved upper nibble. */
static void fat_set_entry(uint8_t *sector, uint32_t cluster, uint32_t value) {
    uint8_t *p = sector + (cluster * 4U) % FAT32_SECTOR_SIZE;
    value = (fat_read_u32_le(p) & ~FAT32_CLUSTER_MASK) | (value & FAT32_CLUSTER_MASK);
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(value >> (8 * i));
}

static int fat_write_mirrors(const FAT32_FS *fs, uint32_t first_lba, const uint8_t *sector) {
    for (uint32_t i = 0; i < fs->num_fats; ++i) {
        uint32_t lba = first_lba + i * fs->fat_size_sectors;
        if (!fat_write_partition_sector(fs, lba, sector)) return 0;
    }
    return 1;
}

static int fat_write_fat_entry(const FAT32_FS *fs, uint32_t cluster, uint32_t value) {
    uint8_t sector[FAT32_SECTOR_SIZE];
    if (!fat_is_valid_data_cluster(fs, cluster)) return 0;
    uint32_t lba = fs->first_fat_sector + (cluster * 4U) / FAT32_SECTOR_SIZE;
    if (!fat_read_partition_sector(fs, lba, sector)) return 0;
    fat_set_entry(sector, cluster, value);
    return fat_write_mirrors(fs, lba, sector);
}

/* Plan the complete allocation before writing anything. Like other FAT
 * mutations, this requires a single writer for the duration of the operation. */
static int fat_find_free_clusters(const FAT32_FS *fs, uint32_t *clusters, uint32_t count) {
    uint32_t entries_per_sector;
    uint32_t s, e;
    uint8_t  sector[FAT32_SECTOR_SIZE];
    uint32_t cluster_no;
    uint32_t value;

    uint32_t found = 0;
    if (!fs || !clusters || !count || count > fs->cluster_count) {
        return 0;
    }

    entries_per_sector = (uint32_t)fs->bytes_per_sector / 4U;

    for (s = 0; s < fs->fat_size_sectors; s++) {
        if (!fat_read_partition_sector(fs, fs->first_fat_sector + s, sector)) {
            return 0;
        }
        for (e = 0; e < entries_per_sector; e++) {
            cluster_no = s * entries_per_sector + e;
            if (cluster_no < 2U) continue;
            if (cluster_no >= fs->cluster_count + 2U) {
                return 0; /* exhausted data clusters */
            }
            value = fat_read_u32_le(&sector[e * 4U]) & FAT32_CLUSTER_MASK;
            if (value == FAT32_CLUSTER_FREE) {
                clusters[found++] = cluster_no;
                if (found == count) return 1;
            }
        }
    }
    return 0;
}

/* Release a previously validated chain and count successful releases. */
static int fat_free_cluster_chain(const FAT32_FS *fs, uint32_t start, uint32_t *freed) {
    uint32_t cluster = start;
    uint32_t next;
    *freed = 0;

    if (!fs) return 0;
    if (!fat_is_valid_data_cluster(fs, cluster)) {
        return 1;
    }

    while (fat_is_valid_data_cluster(fs, cluster)) {
        if (!fat_read_fat_entry(fs, cluster, &next)) {
            return 0;
        }
        if (!fat_write_fat_entry(fs, cluster, FAT32_CLUSTER_FREE)) {
            return 0;
        }
        ++*freed;
        if (fat_is_eoc(next)) return 1;
        if (next == cluster || *freed >= fs->cluster_count) return 0;
        cluster = next;
    }
    return 0;
}

/* Write a full cluster (sectors_per_cluster sectors). buf must be
 * cluster-sized: sectors_per_cluster * bytes_per_sector bytes. */
static int fat_write_cluster(const FAT32_FS *fs,
                             uint32_t cluster,
                             const uint8_t *buf)
{
    uint32_t base_lba;
    uint32_t s;

    if (!fs || !buf) return 0;
    if (!fat_is_valid_data_cluster(fs, cluster)) return 0;

    base_lba = fat_cluster_to_lba(fs, cluster);
    for (s = 0; s < fs->sectors_per_cluster; s++) {
        if (!fat_write_partition_sector(fs, base_lba + s, buf + s * FAT32_SECTOR_SIZE)) {
            return 0;
        }
    }
    return 1;
}

typedef enum {
    FAT_LOCATE_ERROR   = -1,
    FAT_LOCATE_MISSING =  0,
    FAT_LOCATE_FOUND   =  1
} FAT_LOCATE_RESULT;

/* Companion to fat_find_entry_in_directory but returns the on-disk
 * location of the dirent (sector LBA + offset within the sector)
 * instead of only the parsed entry. A missing entry is reported only
 * after a readable directory terminator or end of chain; I/O and
 * structural errors stay distinct so callers never treat them as free. */
static FAT_LOCATE_RESULT fat_locate_dirent_in_directory(
    const FAT32_FS *fs,
    uint32_t dir_cluster,
    const char *component,
    uint64_t *out_lba,
    uint32_t *out_offset,
    FAT32_RAW_DIRENT *out_raw,
    FAT_LFN_INFO *out_lfn)
{
    uint8_t target_name[11];
    uint16_t target_units[FAT32_LFN_MAX_UNITS + 1];
    uint32_t target_len = 0;
    int short_ok, long_ok;

    if (out_lfn) fat_mem_zero(out_lfn, sizeof(*out_lfn));
    if (!fs || !component || !out_lba || !out_offset) return FAT_LOCATE_ERROR;
    short_ok = fat_component_to_short_name(component, target_name);
    long_ok = fat_component_to_lfn_units(component, target_units,
                                         FAT32_LFN_MAX_UNITS + 1, &target_len);
    if (!short_ok && !long_ok) return FAT_LOCATE_ERROR;

    FAT_DIR_ITER it;
    fat_iter_init(&it, fs, dir_cluster);
    FAT_SCAN_ENTRY scan;
    for (;;) {
        int status = fat_iter_next(&it, &scan);
        if (status < 0) return FAT_LOCATE_ERROR;
        if (status == 0) return FAT_LOCATE_MISSING;
        int match = short_ok && fat_mem_eq(scan.raw.name, target_name, 11);
        if (!match && long_ok && scan.lfn_valid) {
            uint16_t entry_units[FAT32_LFN_MAX_UNITS + 1];
            uint32_t entry_len = 0;
            if (fat_component_to_lfn_units(scan.long_name, entry_units,
                                           FAT32_LFN_MAX_UNITS + 1, &entry_len) &&
                fat_utf16_equal_ci(target_units, target_len, entry_units, entry_len))
                match = 1;
        }
        if (!match) continue;
        *out_lba = scan.lba;
        *out_offset = scan.offset;
        if (out_raw) fat_mem_copy(out_raw, &scan.raw, FAT32_DIRENT_SIZE);
        if (out_lfn) {
            out_lfn->has_lfn = scan.has_lfn;
            out_lfn->lfn_valid = scan.lfn_valid;
            out_lfn->lfn_count = scan.lfn_count;
            if (scan.lfn_valid) {
                for (uint32_t i = 0; i < scan.lfn_count; ++i) {
                    out_lfn->lfn_lba[i] = scan.lfn_lba[i];
                    out_lfn->lfn_off[i] = scan.lfn_off[i];
                }
            }
        }
        return FAT_LOCATE_FOUND;
    }
}

typedef enum {
    FAT_SLOT_ERROR,
    FAT_SLOT_FILE,
    FAT_SLOT_DIRECTORY,
    FAT_SLOT_FREE,
    FAT_SLOT_FULL,
    FAT_SLOT_FOUND
} FAT_SLOT_RESULT;

static int fat_read_mirrors(const FAT32_FS *fs, uint32_t first_lba, uint8_t *sector);

typedef struct {
    uint16_t units[FAT32_LFN_MAX_UNITS + 1];
    uint32_t len;
    uint32_t entries;
} FAT_LFN_NAME;

typedef struct {
    uint64_t lba;
    uint32_t offset;
} FAT_DIR_POS;

typedef struct {
    FAT_DIR_POS pos;
    int first_byte_only;
    FAT32_RAW_DIRENT entry;
} FAT_DIR_MOD;

static int fat_lfn_name_from_component(const char *component, FAT_LFN_NAME *out) {
    if (!component || !out) return 0;
    fat_mem_zero(out, sizeof(*out));
    if (!fat_component_to_lfn_units(component, out->units,
                                    FAT32_LFN_MAX_UNITS + 1, &out->len))
        return 0;
    out->entries = (out->len + 12U) / 13U;
    return out->entries >= 1 && out->entries <= FAT32_LFN_MAX_ENTRIES;
}

/* Build the on-disk high-to-low LFN chain (N|0x40 .. 1). */
static uint32_t fat_lfn_build_chain(const FAT_LFN_NAME *name,
                                    const uint8_t short_name[11],
                                    FAT32_RAW_DIRENT *out_chain) {
    uint8_t checksum = fat_short_checksum(short_name);
    uint32_t entries = name->entries;
    for (uint32_t i = 0; i < entries; ++i) {
        FAT32_RAW_DIRENT *slot = &out_chain[i];
        uint8_t *b = (uint8_t *)slot;
        fat_mem_zero(b, FAT32_DIRENT_SIZE);
        uint32_t ordinal = entries - i;
        b[0] = (uint8_t)(ordinal | (i == 0 ? 0x40U : 0U));
        b[11] = FAT32_ATTR_LFN;
        b[12] = 0;
        b[13] = checksum;
        uint32_t base = (ordinal - 1U) * 13U;
        for (uint32_t k = 0; k < 13; ++k) {
            uint32_t idx = base + k;
            uint16_t v;
            if (idx < name->len) v = name->units[idx];
            else if (idx == name->len) v = 0x0000;
            else v = 0xFFFF;
            uint32_t off = k < 5 ? 1U + k * 2U
                         : k < 11 ? 14U + (k - 5U) * 2U
                         : 28U + (k - 11U) * 2U;
            b[off] = (uint8_t)(v & 0xFF);
            b[off + 1] = (uint8_t)(v >> 8);
        }
    }
    return entries;
}

/* A 21-slot name needs at most two additional 512-byte clusters. */
typedef struct {
    uint32_t last, count, fresh[2];
} FAT_DIR_GROWTH;

typedef struct {
    uint64_t lba;
    int mirrored;
    uint8_t original[FAT32_SECTOR_SIZE];
    uint8_t data[FAT32_SECTOR_SIZE];
} FAT_SECTOR_EDIT;

static FAT_SECTOR_EDIT *fat_edit_sector(const FAT32_FS *fs, FAT_SECTOR_EDIT *edits,
                                         uint32_t *used, uint64_t lba, int mirrored) {
    for (uint32_t j = 0; j < *used; ++j)
        if (edits[j].lba == lba) return &edits[j];
    FAT_SECTOR_EDIT *e = &edits[(*used)++];
    e->lba = lba;
    e->mirrored = mirrored;
    if (mirrored ? !fat_read_mirrors(fs, (uint32_t)lba, e->original)
                 : !fat_read_partition_sector(fs, lba, e->original)) return NULL;
    fat_mem_copy(e->data, e->original, FAT32_SECTOR_SIZE);
    return e;
}

static int fat_store_edit(const FAT32_FS *fs, const FAT_SECTOR_EDIT *e, int restore) {
    const uint8_t *sector = restore ? e->original : e->data;
    return e->mirrored ? fat_write_mirrors(fs, (uint32_t)e->lba, sector)
                       : fat_write_partition_sector(fs, e->lba, sector);
}

/* Snapshot the FAT links and directory sectors together, including the old
 * name on rename. Return -1 if a failed commit could not be rolled back. */
static int fat_commit_dir(CONSOLE *con, const FAT32_FS *fs, BLOCK_DEVICE *dev,
                          const FAT_DIR_MOD *mods, uint32_t count,
                          const FAT_DIR_GROWTH *growth) {
    if (!fs || !dev || !mods || !count) return 0;
    if (count > 128U) return 0;
    uint32_t capacity = growth ? growth->count + 1U : 0;
    for (uint32_t i = 0; i < count; ++i)
        if (!i || mods[i].pos.lba != mods[i-1].pos.lba) ++capacity;
    FAT_SECTOR_EDIT *edits = kmalloc((size_t)capacity * sizeof(*edits));
    if (!edits) return 0;
    uint32_t edit_count = 0;

    if (growth) {
        for (uint32_t i = 0; i <= growth->count; ++i) {
            uint32_t cluster = i ? growth->fresh[i-1] : growth->last;
            uint32_t lba = fs->first_fat_sector + cluster * 4U / FAT32_SECTOR_SIZE;
            FAT_SECTOR_EDIT *e = fat_edit_sector(fs, edits, &edit_count, lba, 1);
            if (!e) goto fail;
            uint32_t old = fat_read_u32_le(e->data + cluster * 4U % FAT32_SECTOR_SIZE);
            if (i ? (old & FAT32_CLUSTER_MASK) != FAT32_CLUSTER_FREE : !fat_is_eoc(old))
                goto fail;
            fat_set_entry(e->data, cluster,
                          i < growth->count ? growth->fresh[i] : FAT32_CLUSTER_EOC);
        }
        /* Never expose stale free-cluster contents to directory scans. */
        uint8_t zero[FAT32_SECTOR_SIZE] = {0};
        for (uint32_t i = 0; i < growth->count; ++i) {
            uint32_t base = fat_cluster_to_lba(fs, growth->fresh[i]);
            for (uint32_t s = 0; s < fs->sectors_per_cluster; ++s)
                if (!fat_write_partition_sector(fs, base + s, zero)) goto fail;
        }
        if (!block_flush(dev)) goto fail;
    }

    for (uint32_t i = 0; i < count; ++i) {
        if (mods[i].pos.offset > FAT32_SECTOR_SIZE - FAT32_DIRENT_SIZE) goto fail;
        FAT_SECTOR_EDIT *e = fat_edit_sector(fs, edits, &edit_count, mods[i].pos.lba, 0);
        if (!e) goto fail;
        if (mods[i].first_byte_only) {
            e->data[mods[i].pos.offset] = mods[i].entry.name[0];
        } else {
            fat_mem_copy(e->data + mods[i].pos.offset, &mods[i].entry,
                         FAT32_DIRENT_SIZE);
        }
    }

    uint32_t written = 0;
    int ok = 1;
    for (uint32_t i = 0; i < edit_count; ++i) {
        written = i + 1;
        if (!fat_store_edit(fs, &edits[i], 0)) {
            ok = 0;
            break;
        }
    }
    if (ok && !block_flush(dev)) ok = 0;
    if (!ok) {
        int restored = 1;
        while (written)
            if (!fat_store_edit(fs, &edits[--written], 1)) restored = 0;
        if (!block_flush(dev)) restored = 0;
        if (!restored && con)
            console_printf(con, "fat32: directory state uncertain; check filesystem\n");
        kfree(edits);
        return restored ? 0 : -1;
    }
    kfree(edits);
    if (growth) fat_adjust_free_count(fs, -(int32_t)growth->count);
    return 1;
fail:
    kfree(edits);
    return 0;
}

static int fat_apply_dir_mods(CONSOLE *con, const FAT32_FS *fs, BLOCK_DEVICE *dev,
                              const FAT_DIR_MOD *mods, uint32_t count) {
    return fat_commit_dir(con, fs, dev, mods, count, NULL) == 1;
}

/* Normalize one UTF-16 name section into legal 8.3 characters. */
static uint32_t fat_alias_section(const uint16_t *units, uint32_t start,
                                  uint32_t end, char *out, uint32_t cap,
                                  int is_base) {
    uint32_t n = 0;
    if (is_base) {
        while (start < end && (units[start] == ' ' || units[start] == '.'))
            ++start;
    }
    for (uint32_t i = start; i < end && n < cap; ++i) {
        uint16_t c = units[i];
        char mapped = '_';
        if (c >= 'a' && c <= 'z') mapped = (char)(c - ('a' - 'A'));
        else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                 c == '_' || c == '$' || c == '-')
            mapped = (char)c;
        out[n++] = mapped;
    }
    return n;
}

static void fat_make_short_alias(const FAT_LFN_NAME *name, uint32_t seq,
                                 uint8_t out[11]) {
    char base[16], ext[8];
    uint32_t len = name->len;
    uint32_t last_dot = len;
    for (uint32_t i = 1; i < len; ++i)
        if (name->units[i] == '.') last_dot = i;

    uint32_t base_end = last_dot < len ? last_dot : len;
    uint32_t base_len = fat_alias_section(name->units, 0, base_end,
                                          base, sizeof(base), 1);
    uint32_t ext_len = 0;
    if (last_dot < len)
        ext_len = fat_alias_section(name->units, last_dot + 1U, len,
                                    ext, sizeof(ext), 0);
    if (base_len == 0) {
        base[0] = 'F'; base[1] = 'I'; base[2] = 'L'; base[3] = 'E';
        base_len = 4;
    }

    char digits[12];
    uint32_t dn = 0;
    uint32_t v = seq ? seq : 1;
    while (v) { digits[dn++] = (char)('0' + v % 10U); v /= 10U; }
    uint32_t prefix = 8U - 1U - dn;
    if (prefix > base_len) prefix = base_len;

    for (uint32_t i = 0; i < 11; ++i) out[i] = ' ';
    for (uint32_t i = 0; i < prefix; ++i) out[i] = (uint8_t)base[i];
    out[prefix] = '~';
    for (uint32_t i = 0; i < dn; ++i)
        out[prefix + 1U + i] = (uint8_t)digits[dn - 1U - i];
    for (uint32_t i = 0; i < ext_len && i < 3U; ++i)
        out[8U + i] = (uint8_t)ext[i];
}

static int fat_scan_alias_collision(const FAT32_FS *fs, uint32_t dir_cluster,
                                    const uint8_t alias[11],
                                    uint64_t skip_lba, uint32_t skip_off,
                                    int have_skip, int *collision) {
    *collision = 0;
    FAT_DIR_ITER it;
    FAT_SCAN_ENTRY scan;
    fat_iter_init(&it, fs, dir_cluster);
    for (;;) {
        int st = fat_iter_next(&it, &scan);
        if (st < 0) return 0;
        if (st == 0) return 1;
        if (have_skip && scan.lba == skip_lba && scan.offset == skip_off)
            continue;
        if (fat_is_dot_name(scan.raw.name) ||
            (scan.raw.attr & FAT32_ATTR_VOLUME_ID)) continue;
        uint8_t display[11];
        if (fat_mem_eq(scan.raw.name, alias, 11) ||
            (scan.lfn_valid && fat_component_to_short_name(scan.long_name, display) &&
             fat_mem_eq(display, alias, 11))) {
            *collision = 1;
            return 1;
        }
    }
}

static int fat_generate_unique_alias(const FAT32_FS *fs, uint32_t dir_cluster,
                                     const FAT_LFN_NAME *name,
                                     uint64_t skip_lba, uint32_t skip_off,
                                     int have_skip, uint8_t out[11]) {
    for (uint32_t seq = 1; seq < 1000000U; ++seq) {
        fat_make_short_alias(name, seq, out);
        int collision = 0;
        if (!fat_scan_alias_collision(fs, dir_cluster, out,
                                      skip_lba, skip_off, have_skip, &collision))
            return 0;
        if (!collision) return 1;
    }
    return 0;
}

/* Find whether a long-name component already exists (case-insensitive) and
 * report whether the matching entry is a directory. */
static int fat_long_name_exists(const FAT32_FS *fs, uint32_t dir_cluster,
                                const FAT_LFN_NAME *target, int *exists, int *is_dir) {
    *exists = 0;
    *is_dir = 0;
    FAT_DIR_ITER it;
    FAT_SCAN_ENTRY scan;
    fat_iter_init(&it, fs, dir_cluster);
    for (;;) {
        int st = fat_iter_next(&it, &scan);
        if (st < 0) return 0;
        if (st == 0) return 1;
        if (fat_is_dot_name(scan.raw.name) ||
            (scan.raw.attr & FAT32_ATTR_VOLUME_ID)) continue;
        char short_text[16];
        fat_short_name_to_string(scan.raw.name, short_text, sizeof(short_text));
        const char *display = scan.lfn_valid ? scan.long_name : short_text;
        FAT_LFN_NAME other;
        if (fat_lfn_name_from_component(display, &other) &&
            fat_utf16_equal_ci(target->units, target->len,
                               other.units, other.len)) {
            *exists = 1;
            *is_dir = (scan.raw.attr & FAT32_ATTR_DIRECTORY) ? 1 : 0;
            return 1;
        }
    }
}

typedef struct {
    FAT_DIR_POS pos[FAT32_LFN_MAX_ENTRIES + 1];
    uint32_t count;
    int from_terminator;
    uint32_t last_cluster;
} FAT_SLOT_RUN;

static int fat_find_chain_slots(const FAT32_FS *fs, uint32_t dir_cluster,
                                uint32_t need, FAT_SLOT_RUN *out) {
    uint8_t sector[FAT32_SECTOR_SIZE];
    uint32_t cluster = dir_cluster;
    if (!fs || !out || need == 0 || need > FAT32_LFN_MAX_ENTRIES + 1)
        return FAT_SLOT_ERROR;
    uint32_t remaining = fs->cluster_count;
    fat_mem_zero(out, sizeof(*out));

    while (remaining-- && fat_is_valid_data_cluster(fs, cluster)) {
        uint32_t base_lba = fat_cluster_to_lba(fs, cluster);
        for (uint32_t s = 0; s < fs->sectors_per_cluster; ++s) {
            uint64_t lba = (uint64_t)base_lba + s;
            if (!fat_read_partition_sector(fs, lba, sector)) return FAT_SLOT_ERROR;
            for (uint32_t e = 0; e < FAT32_SECTOR_SIZE / FAT32_DIRENT_SIZE; ++e) {
                FAT32_RAW_DIRENT *raw =
                    (FAT32_RAW_DIRENT *)&sector[e * FAT32_DIRENT_SIZE];
                FAT_DIR_POS pos = { lba, e * FAT32_DIRENT_SIZE };
                if (!raw->name[0]) out->from_terminator = 1;
                if (out->from_terminator || raw->name[0] == 0xE5) {
                    out->pos[out->count++] = pos;
                    if (out->count == need) return FAT_SLOT_FOUND;
                } else {
                    out->count = 0;
                }
            }
        }
        out->last_cluster = cluster;
        uint32_t next;
        if (!fat_read_fat_entry(fs, cluster, &next)) return FAT_SLOT_ERROR;
        if (fat_is_eoc(next)) return FAT_SLOT_FULL;
        if (next == cluster || !fat_is_valid_data_cluster(fs, next))
            return FAT_SLOT_ERROR;
        cluster = next;
    }
    return FAT_SLOT_ERROR;
}

/* 1: next slot, 0: end of chain, -1: failed read or invalid link. */
static int fat_dir_next_pos(const FAT32_FS *fs, FAT_DIR_POS p,
                            FAT_DIR_POS *out) {
    uint32_t off = p.offset + FAT32_DIRENT_SIZE;
    if (off < FAT32_SECTOR_SIZE) {
        out->lba = p.lba;
        out->offset = off;
        return 1;
    }
    uint32_t rel = (uint32_t)(p.lba - fs->first_data_sector);
    uint32_t cluster = 2U + rel / fs->sectors_per_cluster;
    uint32_t sector_in = rel % fs->sectors_per_cluster;
    if (sector_in + 1U < fs->sectors_per_cluster) {
        out->lba = p.lba + 1U;
        out->offset = 0;
        return 1;
    }
    if (!fat_is_valid_data_cluster(fs, cluster)) return -1;
    uint32_t next;
    if (!fat_read_fat_entry(fs, cluster, &next)) return -1;
    if (fat_is_eoc(next)) return 0;
    if (next == cluster || !fat_is_valid_data_cluster(fs, next)) return -1;
    out->lba = fat_cluster_to_lba(fs, next);
    out->offset = 0;
    return 1;
}

/* Reuse the tail slots in chain order, even if the directory is fragmented.
 * The caller reserves count + 1 mods after any old name being removed. */
static int fat_write_new_chain(CONSOLE *con, const FAT32_FS *fs, uint32_t dir_cluster,
                               const FAT32_RAW_DIRENT *entries, uint32_t count,
                               FAT_DIR_MOD *mods, uint32_t mod_count) {
    if (!fs || !entries || count == 0 || count > FAT32_LFN_MAX_ENTRIES + 1)
        return 0;
    FAT_SLOT_RUN run;
    FAT_DIR_GROWTH growth = {0};
    FAT_SLOT_RESULT st = fat_find_chain_slots(fs, dir_cluster, count, &run);
    if (st == FAT_SLOT_ERROR) return 0;
    if (st == FAT_SLOT_FULL) {
        uint32_t per_sector = FAT32_SECTOR_SIZE / FAT32_DIRENT_SIZE;
        uint32_t per_cluster = fs->sectors_per_cluster * per_sector;
        uint32_t extra = count - run.count;
        growth.last = run.last_cluster;
        growth.count = (extra + per_cluster - 1U) / per_cluster;
        if (growth.count > 2 || !fat_find_free_clusters(fs, growth.fresh, growth.count)) return 0;
        for (uint32_t i = 0; i < extra; ++i) {
            uint32_t base = fat_cluster_to_lba(fs, growth.fresh[i / per_cluster]);
            run.pos[run.count++] = (FAT_DIR_POS){
                base + (i % per_cluster) / per_sector, (i % per_sector) * FAT32_DIRENT_SIZE
            };
        }
    }

    for (uint32_t i = 0; i < count; ++i) {
        mods[mod_count].pos = run.pos[i];
        mods[mod_count].first_byte_only = 0;
        mods[mod_count].entry = entries[i];
        mod_count++;
    }
    if (!growth.count && run.from_terminator) {
        FAT_DIR_POS next;
        int status = fat_dir_next_pos(fs, run.pos[count - 1], &next);
        if (status < 0) return 0;
        if (status) {
            mods[mod_count].pos = next;
            mods[mod_count].first_byte_only = 1;
            fat_mem_zero(&mods[mod_count].entry, sizeof(FAT32_RAW_DIRENT));
            mods[mod_count].entry.name[0] = 0x00;
            mod_count++;
        }
    }
    return fat_commit_dir(con, fs, fs->partition->parent, mods, mod_count,
                          growth.count ? &growth : NULL);
}

/* Insert a long-name chain followed by its 8.3 entry. */
static int fat_insert_lfn_dirent(CONSOLE *con, const FAT32_FS *fs,
                                 uint32_t dir_cluster,
                                 const FAT_LFN_NAME *name,
                                 const uint8_t short_name[11],
                                 const FAT32_RAW_DIRENT *short_entry) {
    FAT32_RAW_DIRENT chain[FAT32_LFN_MAX_ENTRIES + 1];
    uint32_t lfn_count = fat_lfn_build_chain(name, short_name, chain);
    if (lfn_count >= FAT32_LFN_MAX_ENTRIES + 1) return 0;
    fat_mem_copy(&chain[lfn_count], short_entry, FAT32_DIRENT_SIZE);
    FAT_DIR_MOD mods[FAT32_LFN_MAX_ENTRIES + 2];
    return fat_write_new_chain(con, fs, dir_cluster, chain, lfn_count + 1U, mods, 0);
}

/* Read sector at `lba`, replace one dirent at `offset`, write sector back. */
static int fat_write_dirent_at(const FAT32_FS *fs,
                               uint64_t lba,
                               uint32_t offset,
                               const FAT32_RAW_DIRENT *src)
{
    uint8_t sector[FAT32_SECTOR_SIZE];

    if (!fs || !src) return 0;
    if (offset + FAT32_DIRENT_SIZE > FAT32_SECTOR_SIZE) return 0;

    if (!fat_read_partition_sector(fs, lba, sector)) return 0;
    fat_mem_copy(sector + offset, src, FAT32_DIRENT_SIZE);
    return fat_write_partition_sector(fs, lba, sector);
}

int fat32_lookup(const FAT32_FS *fs, const char *path, FAT32_DIR_ENTRY *out_entry) {
    return fat32_lookup_ex(fs, path, out_entry, NULL);
}

int fat32_lookup_ex(const FAT32_FS *fs, const char *path, FAT32_DIR_ENTRY *out_entry,
                    int *missing) {
    char component[FAT32_MAX_COMPONENT_LEN];
    FAT32_DIR_ENTRY current;
    uint32_t cluster;
    int status;
    int seen = 0;

    if (missing) *missing = 0;
    STORAGE_GUARD(0);
    if (!fs || !path || !out_entry) return 0;

    FAT_PATH_CURSOR pc;
    if (!fat_path_init(&pc, path)) return 0;
    cluster = fs->root_cluster;
    for (;;) {
        status = fat_path_next(&pc, component, sizeof(component));
        if (status < 0) return 0;
        if (status == 0) break;
        seen = 1;
        int last = !fat_path_has_more(&pc);
        if (!fat_find_entry_in_directory(fs, cluster, component, &current,
                                         last ? missing : NULL))
            return 0;
        if (current.is_dir && !fat_is_valid_data_cluster(fs, current.first_cluster))
            return 0;
        if (!last && !current.is_dir) return 0;
        cluster = current.first_cluster;
        if (last) {
            *out_entry = current;
            return 1;
        }
    }
    if (seen) return 0;
    if (missing) *missing = 0;
    fat_mem_zero(&current, sizeof(current));
    current.name[0] = '/';
    current.name[1] = '\0';
    current.attr = FAT32_ATTR_DIRECTORY;
    current.first_cluster = fs->root_cluster;
    current.is_dir = 1;
    *out_entry = current;
    return 1;
}

static int fat_is_printable_text_byte(uint8_t c) {
    return (c >= 32 && c <= 126) || c == '\n' || c == '\r' || c == '\t';
}

static int fat_buffer_looks_text(const uint8_t *buf, uint32_t size) {
    uint32_t sample;
    uint32_t bad = 0;
    uint32_t i;

    if (!buf || size == 0) {
        return 1;
    }

    sample = size;
    if (sample > FAT32_TEXT_PREVIEW_BYTES) {
        sample = FAT32_TEXT_PREVIEW_BYTES;
    }

    for (i = 0; i < sample; i++) {
        if (!fat_is_printable_text_byte(buf[i])) {
            bad++;
        }
    }

    return bad <= (sample / 8U + 1U);
}

static void fat_print_attr_flags(CONSOLE *con, uint8_t attr) {
    if (attr & FAT32_ATTR_DIRECTORY) console_write(con, "DIR ");
    if (attr & FAT32_ATTR_READ_ONLY) console_write(con, "RO ");
    if (attr & FAT32_ATTR_HIDDEN)    console_write(con, "HID ");
    if (attr & FAT32_ATTR_SYSTEM)    console_write(con, "SYS ");
    if (attr & FAT32_ATTR_ARCHIVE)   console_write(con, "ARC ");
}

int64_t fat32_read_at(const FAT32_FS *fs, const FAT32_DIR_ENTRY *file,
                      void *buf, uint64_t offset, uint64_t size) {
    STORAGE_GUARD(-1);
    uint8_t sector[FAT32_SECTOR_SIZE];
    if (!fs || !file || file->is_dir || (!buf && size)) return -1;
    if (!size || offset >= file->size) return 0;
    if (size > file->size - offset) size = file->size - offset;

    uint32_t cluster = file->first_cluster;
    uint32_t cluster_bytes = fs->sectors_per_cluster * FAT32_SECTOR_SIZE;
    uint32_t remaining = fs->cluster_count;
    uint32_t written = 0;
    while (remaining-- && fat_is_valid_data_cluster(fs, cluster)) {
        if (offset >= cluster_bytes) {
            offset -= cluster_bytes;
        } else {
            uint32_t base = fat_cluster_to_lba(fs, cluster);
            while (offset < cluster_bytes) {
                uint32_t pos = offset % FAT32_SECTOR_SIZE;
                uint32_t n = FAT32_SECTOR_SIZE - pos;
                if (n > size - written) n = (uint32_t)(size - written);
                if (!fat_read_partition_sector(fs, base + offset / FAT32_SECTOR_SIZE, sector))
                    return -1;
                fat_mem_copy((uint8_t *)buf + written, sector + pos, n);
                written += n;
                if (written == size) return written;
                offset += n;
            }
            offset = 0;
        }
        uint32_t next;
        if (!fat_read_fat_entry(fs, cluster, &next) || next == cluster) return -1;
        cluster = next;
    }
    return -1; /* Premature end of chain. */
}

static int fat_read_file_into_buffer(const FAT32_FS *fs,
                                     const FAT32_DIR_ENTRY *file,
                                     uint8_t **out_buf,
                                     uint32_t *out_size) {
    if (!fs || !file || !out_buf || !out_size || file->is_dir) return 0;
    *out_buf = NULL;
    *out_size = 0;
    uint8_t *buf = kmalloc((size_t)file->size + 1);
    if (!buf) return 0;
    if (fat32_read_at(fs, file, buf, 0, file->size) != file->size) {
        kfree(buf);
        return 0;
    }

    buf[file->size] = 0;
    *out_buf = buf;
    *out_size = file->size;
    return 1;
}

static void fat_print_hex_dump(CONSOLE *con, const uint8_t *buf, uint32_t bytes) {
    uint32_t i;
    uint32_t j;

    for (i = 0; i < bytes; i += 16U) {
        console_printf(con, "%08x  ", (unsigned int)i);

        for (j = 0; j < 16U; j++) {
            if (i + j < bytes) {
                uint8_t b = buf[i + j];
                console_printf(con, "%c%c ",
                               "0123456789ABCDEF"[b >> 4],
                               "0123456789ABCDEF"[b & 0x0F]);
            } else {
                console_write(con, "   ");
            }
        }

        console_write(con, " |");
        for (j = 0; j < 16U && (i + j) < bytes; j++) {
            uint8_t c = buf[i + j];
            console_putchar(con, fat_is_printable_text_byte(c) && c != '\n' && c != '\r' ? (char)c : '.');
        }
        console_write(con, "|\n");
    }
}

static void fat_wait_viewer_key(CONSOLE *con) {
    console_write(con, "\n[Space/Enter: next page, Q/Esc: quit]");
}

static uint32_t fat_view_print_page(CONSOLE *con,
                                    const uint8_t *buf,
                                    uint32_t size,
                                    uint32_t *offset_io,
                                    uint32_t *line_no_io,
                                    uint32_t max_lines) {
    uint32_t lines_left = max_lines;
    uint32_t text_width;
    uint32_t offset = *offset_io;
    uint32_t line_no = *line_no_io;

    if (con->cols > (FAT32_VIEW_LINE_NUMBER_WIDTH + 3U)) {
        text_width = con->cols - FAT32_VIEW_LINE_NUMBER_WIDTH - 3U;
    } else {
        text_width = 40U;
    }

    while (offset < size && lines_left > 0) {
        uint32_t written = 0;

        line_no++;
        
        {
            uint32_t tmp = line_no;
            uint32_t digits = 1;
        
            while (tmp >= 10) {
                tmp /= 10;
                digits++;
            }
        
            while (digits < FAT32_VIEW_LINE_NUMBER_WIDTH) {
                console_putchar(con, ' ');
                digits++;
            }
        }
        
        console_printf(con, "%u | ", (unsigned int)line_no);

        while (offset < size && written < text_width) {
            uint8_t c = buf[offset++];

            if (c == '\r') {
                continue;
            }

            if (c == '\n') {
                break;
            }

            console_putchar(con, fat_is_printable_text_byte(c) ? (char)c : '.');
            written++;
        }

        console_putchar(con, '\n');

        if (offset < size && written >= text_width) {
            while (offset < size && buf[offset] != '\n') {
                offset++;
            }
        }

        if (offset < size && buf[offset] == '\n') {
            offset++;
        }

        lines_left--;
    }

    *offset_io = offset;
    *line_no_io = line_no;
    return offset < size;
}

int fat32_mount(PARTITION_INFO *part, FAT32_FS *out_fs) {
    STORAGE_GUARD(0);
    uint8_t sector[FAT32_SECTOR_SIZE];
    FAT32_BPB *bpb;
    FAT32_FS fs;
    uint32_t total_sectors;
    uint32_t fat_size;

    if (!part || !out_fs || !part->present) {
        return 0;
    }

    if (!part->parent || part->parent->sector_size != FAT32_SECTOR_SIZE) {
        return 0;
    }

    if (!partition_read(part, 0, 1, sector)) {
        return 0;
    }

    if (sector[510] != 0x55 || sector[511] != 0xAA) {
        return 0;
    }

    bpb = (FAT32_BPB*)sector;

    if (bpb->bytes_per_sector != FAT32_SECTOR_SIZE) {
        return 0;
    }
    if (!bpb->sectors_per_cluster || bpb->sectors_per_cluster > 128 ||
        (bpb->sectors_per_cluster & (bpb->sectors_per_cluster - 1)) ||
        !bpb->reserved_sector_count || !bpb->num_fats ||
        bpb->fat_size_16 || bpb->root_entry_count || bpb->fs_version ||
        (bpb->ext_flags & 0x80U)) { /* This driver always mirrors FAT writes. */
        return 0;
    }
    if (bpb->fat_size_32 == 0 || bpb->root_cluster < 2U) {
        return 0;
    }

    fat_mem_zero(&fs, sizeof(fs));
    fs.partition = part;
    fs.bytes_per_sector = bpb->bytes_per_sector;
    fs.sectors_per_cluster = bpb->sectors_per_cluster;
    fs.reserved_sector_count = bpb->reserved_sector_count;
    fs.fs_info = bpb->fs_info;
    fs.backup_boot_sector = bpb->backup_boot_sector;
    fs.num_fats = bpb->num_fats;
    fs.fat_size_sectors = bpb->fat_size_32;
    fs.root_cluster = bpb->root_cluster;

    total_sectors = bpb->total_sectors_16 ? bpb->total_sectors_16 : bpb->total_sectors_32;
    fat_size = bpb->fat_size_32;
    if (total_sectors > part->sector_count ||
        bpb->reserved_sector_count + (uint64_t)bpb->num_fats * fat_size >= total_sectors)
        return 0;

    fs.total_sectors = total_sectors;
    fs.first_fat_sector = bpb->reserved_sector_count;
    fs.first_data_sector = bpb->reserved_sector_count + ((uint32_t)bpb->num_fats * fat_size);
    fs.data_sectors = total_sectors - fs.first_data_sector;
    fs.cluster_count = fs.data_sectors / bpb->sectors_per_cluster;

    fat_copy_trim_ascii(fs.oem_name, sizeof(fs.oem_name), bpb->oem_name, 8);
    fat_copy_trim_ascii(fs.volume_label, sizeof(fs.volume_label), bpb->volume_label, 11);
    fat_copy_trim_ascii(fs.fs_type, sizeof(fs.fs_type), bpb->fs_type, 8);

    if (fs.cluster_count < 65525U || fs.cluster_count > 0x0FFFFFEEU ||
        fs.cluster_count + 2U > (uint64_t)fat_size * (FAT32_SECTOR_SIZE / 4U) ||
        !fat_is_valid_data_cluster(&fs, fs.root_cluster)) {
        return 0;
    }

    *out_fs = fs;
    return 1;
}

void fat32_print_info(CONSOLE *con, const FAT32_FS *fs) {
    if (!con || !fs || !fs->partition) {
        return;
    }

    console_printf(con, "FAT32 info (%s):\n", fs->partition->name);
    console_printf(con, "  parent:              %s\n", fs->partition->parent_name);
    console_printf(con, "  OEM:                 %s\n", fs->oem_name[0] ? fs->oem_name : "<none>");
    console_printf(con, "  volume label:        %s\n", fs->volume_label[0] ? fs->volume_label : "<none>");
    console_printf(con, "  fs type field:       %s\n", fs->fs_type[0] ? fs->fs_type : "<none>");
    console_printf(con, "  bytes/sector:        %u\n", (unsigned int)fs->bytes_per_sector);
    console_printf(con, "  sectors/cluster:     %u\n", (unsigned int)fs->sectors_per_cluster);
    console_printf(con, "  reserved sectors:    %u\n", (unsigned int)fs->reserved_sector_count);
    console_printf(con, "  FAT count:           %u\n", (unsigned int)fs->num_fats);
    console_printf(con, "  FAT size sectors:    %u\n", (unsigned int)fs->fat_size_sectors);
    console_printf(con, "  total sectors:       %u\n", (unsigned int)fs->total_sectors);
    console_printf(con, "  first FAT sector:    %u\n", (unsigned int)fs->first_fat_sector);
    console_printf(con, "  first data sector:   %u\n", (unsigned int)fs->first_data_sector);
    console_printf(con, "  root cluster:        %u\n", (unsigned int)fs->root_cluster);
    console_printf(con, "  cluster count:       %u\n", (unsigned int)fs->cluster_count);
}

/* One scan for console listings, or stop at a requested visible entry. */
static int fat_scan_directory(const FAT32_FS *fs, uint32_t cluster, CONSOLE *con,
                              uint32_t index, FAT32_DIR_ENTRY *out) {
    FAT_DIR_ITER it;
    FAT_SCAN_ENTRY scan;
    uint32_t shown = 0;

    fat_iter_init(&it, fs, cluster);
    for (;;) {
        int status = fat_iter_next(&it, &scan);
        if (status < 0) return -1;
        if (status == 0) break;
        if (fat_is_dot_name(scan.raw.name) ||
            (scan.raw.attr & FAT32_ATTR_VOLUME_ID)) continue;

        FAT32_DIR_ENTRY entry;
        if (!fat_fill_entry_info(&scan.raw, &entry)) continue;
        if (scan.lfn_valid)
            fat_mem_copy(entry.name, scan.long_name,
                         sizeof(entry.name) < sizeof(scan.long_name)
                             ? sizeof(entry.name) : sizeof(scan.long_name));

        if (out) {
            if (shown++ != index) continue;
            *out = entry;
            return 1;
        }
        console_printf(con, "  %s  %s  cluster=%u  size=%u\n",
                       entry.name,
                       entry.is_dir ? "<DIR>" : "<FILE>",
                       (unsigned int)entry.first_cluster,
                       (unsigned int)entry.size);
        shown++;
    }
    if (out) return 0;
    console_printf(con, "entries: %u\n", (unsigned int)shown);
    return 1;
}

int fat32_readdir(const FAT32_FS *fs, uint32_t cluster, uint32_t index, FAT32_DIR_ENTRY *out) {
    STORAGE_GUARD(-1);
    if (!fs || !out) return -1;
    return fat_scan_directory(fs, cluster, NULL, index, out);
}

int fat32_list_directory(CONSOLE *con, PARTITION_INFO *part, const char *path) {
    STORAGE_GUARD(0);
    FAT32_FS fs;
    FAT32_DIR_ENTRY dir;
    if (!con || !fat32_mount(part, &fs) || !fat32_lookup(&fs, path, &dir) || !dir.is_dir)
        return 0;
    console_printf(con, "Directory listing for %s:%s\n", part->name, path);
    return fat_scan_directory(&fs, dir.first_cluster, con, 0, NULL) == 1;
}

/* Public wrapper: read file into kmalloc'd buffer. Caller must kfree. */
int fat32_read_file(PARTITION_INFO *part, const char *path, uint8_t **out_buf, uint32_t *out_size) {
    STORAGE_GUARD(0);
    FAT32_FS fs;
    FAT32_DIR_ENTRY file;

    if (!part || !path || !out_buf || !out_size) return 0;

    if (!fat32_mount(part, &fs)) return 0;
    if (!fat32_lookup(&fs, path, &file) || file.is_dir) return 0;
    return fat_read_file_into_buffer(&fs, &file, out_buf, out_size);
}

int fat32_cat_file(CONSOLE *con, PARTITION_INFO *part, const char *path) {
    uint8_t *buf;
    uint32_t size;
    uint32_t i;
    uint32_t print_bytes;

    if (!con || !part || !path) {
        return 0;
    }

    if (!fat32_read_file(part, path, &buf, &size)) {
        return 0;
    }

    console_printf(con, "File %s:%s (%u bytes)\n",
                   part->name,
                   path,
                   (unsigned int)size);

    if (size == 0) {
        kfree(buf);
        return 1;
    }

    if (!fat_buffer_looks_text(buf, size)) {
        console_printf(con,
                       "[fatcat] binary-looking file; use fatdump %s %s\n",
                       part->name,
                       path);
        kfree(buf);
        return 1;
    }

    print_bytes = size;
    if (print_bytes > FAT32_MAX_FILE_BYTES_TO_PRINT) {
        print_bytes = FAT32_MAX_FILE_BYTES_TO_PRINT;
    }

    for (i = 0; i < print_bytes; i++) {
        uint8_t c = buf[i];
        console_putchar(con, fat_is_printable_text_byte(c) ? (char)c : '.');
    }

    if (print_bytes < size) {
        console_printf(con,
                       "\n[fatcat] truncated at %u bytes; use fatview %s %s\n",
                       (unsigned int)print_bytes,
                       part->name,
                       path);
    } else if (print_bytes > 0 && buf[print_bytes - 1] != '\n') {
        console_putchar(con, '\n');
    }

    kfree(buf);
    return 1;
}

int fat32_stat_path(CONSOLE *con, PARTITION_INFO *part, const char *path) {
    STORAGE_GUARD(0);
    FAT32_FS fs;
    FAT32_DIR_ENTRY entry;

    if (!con || !part || !path) {
        return 0;
    }

    if (!fat32_mount(part, &fs)) {
        return 0;
    }

    if (!fat32_lookup(&fs, path, &entry)) {
        return 0;
    }

    console_printf(con, "Path:         %s:%s\n", part->name, path);
    console_printf(con, "Type:         %s\n", entry.is_dir ? "directory" : "file");
    console_printf(con, "Name:         %s\n", entry.name);
    console_printf(con, "First cluster:%u\n", (unsigned int)entry.first_cluster);
    console_printf(con, "Size:         %u bytes\n", (unsigned int)entry.size);
    console_printf(con, "Attrs:        0x%x ", (unsigned int)entry.attr);
    fat_print_attr_flags(con, entry.attr);
    console_putchar(con, '\n');
    return 1;
}

int fat32_view_file(CONSOLE *con, PARTITION_INFO *part, const char *path, uint32_t page_lines) {
    uint8_t *buf;
    uint32_t size;
    uint32_t offset = 0;
    uint32_t line_no = 0;

    if (!con || !part || !path) {
        return 0;
    }

    if (!fat32_read_file(part, path, &buf, &size)) {
        return 0;
    }

    console_printf(con,
                   "View %s:%s (%u bytes)%s\n",
                   part->name,
                   path,
                   (unsigned int)size,
                   fat_buffer_looks_text(buf, size) ? "" : " [binary shown as .]");

    if (page_lines == 0) {
        while (offset < size) {
            fat_view_print_page(con, buf, size, &offset, &line_no, 1024U);
        }
        kfree(buf);
        return 1;
    }

    while (offset < size) {
        fat_view_print_page(con, buf, size, &offset, &line_no, page_lines);
    
        if (offset >= size) {
            break;
        }
    
        fat_wait_viewer_key(con);
        for (;;) {
            char ch = keyboard_getchar();
    
            if (ch == 'q' || ch == 'Q' || (unsigned char)ch == 27) {
                console_putchar(con, '\n');
                kfree(buf);
                return 1;
            }
    
            if (ch == ' ' || ch == '\n' || ch == '\r') {
                console_putchar(con, '\n');
                break;
            }
        }
    }
    
    kfree(buf);
    return 1;
}

int fat32_dump_file(CONSOLE *con, PARTITION_INFO *part, const char *path, uint32_t max_bytes) {
    uint8_t *buf;
    uint32_t size;

    if (!con || !part || !path) {
        return 0;
    }

    if (!fat32_read_file(part, path, &buf, &size)) {
        return 0;
    }

    if (max_bytes == 0 || max_bytes > FAT32_DUMP_DEFAULT_BYTES) {
        max_bytes = FAT32_DUMP_DEFAULT_BYTES;
    }

    if (size < max_bytes) {
        max_bytes = size;
    }

    console_printf(con, "Dump %s:%s (%u/%u bytes)\n",
                   part->name,
                   path,
                   (unsigned int)max_bytes,
                   (unsigned int)size);
    fat_print_hex_dump(con, buf, max_bytes);

    if (max_bytes < size) {
        console_printf(con, "[fatdump] truncated at %u bytes\n", (unsigned int)max_bytes);
    }

    kfree(buf);
    return 1;
}

/* ============================================================
 * Stage 2: overwrite an existing file. Stage 4 will add create.
 * ============================================================ */

/* Resolve the parent directory cluster of `path` and copy out the
 * leaf component. "/HELLO.TXT" -> parent=root, leaf="HELLO.TXT".
 * "/dir/sub/f.bin" -> parent=cluster of sub, leaf="f.bin". */
static int fat_resolve_parent_dir(const FAT32_FS *fs,
                                  const char *path,
                                  uint32_t *out_parent_cluster,
                                  char *out_leaf,
                                  uint32_t leaf_size)
{
    char component[FAT32_MAX_COMPONENT_LEN];
    uint32_t cluster;
    FAT32_DIR_ENTRY entry;
    FAT_PATH_CURSOR pc;
    int status;

    if (!fs || !path || !out_parent_cluster || !out_leaf || leaf_size == 0)
        return 0;
    if (!fat_path_init(&pc, path)) return 0;
    status = fat_path_next(&pc, component, sizeof(component));
    if (status <= 0) return 0; /* error or root itself */

    cluster = fs->root_cluster;
    while (fat_path_has_more(&pc)) {
        if (!fat_find_entry_in_directory(fs, cluster, component, &entry, NULL))
            return 0;
        if (!entry.is_dir || !fat_is_valid_data_cluster(fs, entry.first_cluster))
            return 0;
        cluster = entry.first_cluster;
        status = fat_path_next(&pc, component, sizeof(component));
        if (status <= 0) return 0;
    }

    uint32_t pos = 0;
    while (component[pos] && pos + 1 < leaf_size) {
        out_leaf[pos] = component[pos];
        pos++;
    }
    if (component[pos]) return 0; /* caller buffer too small */
    out_leaf[pos] = '\0';
    *out_parent_cluster = cluster;
    return 1;
}

/* A broken chain ending in a free cluster could overlap the replacement.
 * Reject it before allocating or releasing anything. */
static int fat_check_old_chain(const FAT32_FS *fs, uint32_t cluster, uint32_t size) {
    uint32_t bytes = (uint32_t)fs->sectors_per_cluster * fs->bytes_per_sector;
    if (!cluster) return size == 0;
    for (uint32_t i = 0; i < fs->cluster_count; ++i) {
        uint32_t next;
        if (!fat_is_valid_data_cluster(fs, cluster) ||
            !fat_read_fat_entry(fs, cluster, &next) || next == cluster) return 0;
        size = size > bytes ? size - bytes : 0;
        if (fat_is_eoc(next)) return size == 0;
        cluster = next;
    }
    return 0;
}

int fat32_write_file(CONSOLE *con, PARTITION_INFO *part,
                     const char *path, const void *buf, uint32_t size)
{
    STORAGE_GUARD(0);
    FAT32_FS fs;
    uint32_t parent_cluster;
    char     leaf[FAT32_MAX_COMPONENT_LEN];
    uint64_t dirent_lba;
    uint32_t dirent_offset;
    uint8_t  sector[FAT32_SECTOR_SIZE];
    FAT32_RAW_DIRENT *raw;
    uint32_t old_first_cluster;
    uint32_t cluster_bytes;
    uint32_t clusters_needed;
    uint32_t *clusters = NULL;
    uint32_t linked = 0;
    uint32_t first_cluster = 0;
    uint8_t original[FAT32_SECTOR_SIZE];
    uint32_t i;
    uint32_t remaining;
    uint8_t *cluster_buf = NULL;

    if (!part || !path || (!buf && size > 0)) {
        if (con) console_printf(con, "fat32_write_file: bad args\n");
        return 0;
    }
    if (!fat32_mount(part, &fs)) {
        if (con) console_printf(con, "fat32_write_file: mount failed\n");
        return 0;
    }
    if (!part->parent || (part->parent->flags & BLOCK_FLAG_READ_ONLY)) {
        if (con) console_printf(con, "fat32_write_file: volume is read-only\n");
        return 0;
    }

    cluster_bytes = (uint32_t)fs.bytes_per_sector * (uint32_t)fs.sectors_per_cluster;

    /* 1. find parent dir + dirent on disk */
    if (!fat_resolve_parent_dir(&fs, path, &parent_cluster, leaf, sizeof(leaf))) {
        if (con) console_printf(con, "fat32_write_file: parent of '%s' not found\n", path);
        return 0;
    }
    FAT_LOCATE_RESULT located = fat_locate_dirent_in_directory(
        &fs, parent_cluster, leaf, &dirent_lba, &dirent_offset, NULL, NULL);
    if (located != FAT_LOCATE_FOUND) {
        if (con) console_printf(con,
            located == FAT_LOCATE_ERROR
                ? "fat32_write_file: directory read error for '%s'\n"
                : "fat32_write_file: '%s' not found (Stage 2: overwrite only)\n",
            path);
        return 0;
    }

    /* 2. read dirent, snapshot existing chain head */
    if (!fat_read_partition_sector(&fs, dirent_lba, sector)) return 0;
    raw = (FAT32_RAW_DIRENT*)&sector[dirent_offset];

    if (raw->attr & FAT32_ATTR_DIRECTORY) {
        if (con) console_printf(con, "fat32_write_file: '%s' is a directory\n", path);
        return 0;
    }
    if (raw->attr & FAT32_ATTR_READ_ONLY) {
        if (con) console_printf(con, "fat32_write_file: '%s' is read-only\n", path);
        return 0;
    }

    old_first_cluster = ((uint32_t)raw->first_cluster_hi << 16) |
                        (uint32_t)raw->first_cluster_lo;
    if (!fat_check_old_chain(&fs, old_first_cluster, raw->file_size)) {
        if (con) console_printf(con, "fat32_write_file: invalid or unreadable original chain\n");
        return 0;
    }

    /* 3. Keep the old chain live. Empty files need no data clusters. */
    clusters_needed = size ? 1U + (size - 1U) / cluster_bytes : 0;
    if (clusters_needed) {
        if (clusters_needed > fs.cluster_count) return 0;
        clusters = kmalloc((size_t)clusters_needed * sizeof(*clusters));
        if (!clusters) {
            if (con) console_printf(con, "fat32_write_file: out of memory\n");
            return 0;
        }
        if (!fat_find_free_clusters(&fs, clusters, clusters_needed)) {
            if (con) console_printf(con, "fat32_write_file: insufficient space or FAT read error\n");
            goto fail;
        }
        first_cluster = clusters[0];
    }

    remaining = size;
    if (clusters_needed) {
        cluster_buf = kmalloc(cluster_bytes);
        if (!cluster_buf) {
            if (con) console_printf(con, "fat32_write_file: out of memory\n");
            goto fail;
        }
    }
    for (i = 0; i < clusters_needed; i++) {
        uint32_t n = remaining > cluster_bytes ? cluster_bytes : remaining;
        fat_mem_copy(cluster_buf, (const uint8_t*)buf + (size - remaining), n);
        fat_mem_zero(cluster_buf + n, cluster_bytes - n);
        if (!fat_write_cluster(&fs, clusters[i], cluster_buf)) {
            if (con) console_printf(con, "fat32_write_file: cluster write failed\n");
            goto fail;
        }
        remaining -= n;
    }
    kfree(cluster_buf);
    cluster_buf = NULL;

    /* 4. Include the attempted entry in rollback: one FAT mirror may
     * already have been written when another mirror fails. */
    for (i = 0; i < clusters_needed; i++) {
        uint32_t next = i + 1U < clusters_needed ? clusters[i + 1U] : FAT32_CLUSTER_EOC;
        linked = i + 1U;
        if (!fat_write_fat_entry(&fs, clusters[i], next)) {
            if (con) console_printf(con, "fat32_write_file: link FAT failed\n");
            goto rollback;
        }
    }
    if (linked && !block_flush(part->parent)) {
        if (con) console_printf(con, "fat32_write_file: replacement flush failed\n");
        goto rollback;
    }

    /* 5. Commit by switching the directory entry only after the new
     * contents and FAT are durable. Keep the original sector for recovery. */
    fat_mem_copy(original, sector, sizeof(original));
    raw->first_cluster_hi = (uint16_t)((first_cluster >> 16) & 0xFFFF);
    raw->first_cluster_lo = (uint16_t)( first_cluster        & 0xFFFF);
    raw->file_size        = size;
    if (!fat_write_partition_sector(&fs, dirent_lba, sector) || !block_flush(part->parent)) {
        /* A failed write may have reached disk. Never free either chain
         * until the original directory entry is confirmed back on disk. */
        if (!fat_write_partition_sector(&fs, dirent_lba, original) || !block_flush(part->parent)) {
            if (con) console_printf(con, "fat32_write_file: directory state uncertain; check filesystem\n");
            goto fail;
        }
        if (con) console_printf(con, "fat32_write_file: directory update failed; original restored\n");
        goto rollback;
    }
    kfree(clusters);

    /* The replacement is committed. A cleanup error must not trigger a retry
     * of the overwrite or release the new chain. */
    uint32_t freed = 0;
    int released = fat_free_cluster_chain(&fs, old_first_cluster, &freed);
    if (old_first_cluster && (!block_flush(part->parent) || !released)) {
        if (con) console_printf(con, "fat32_write_file: saved; old chain cleanup incomplete, check filesystem\n");
    } else {
        fat_adjust_free_count(&fs, (int32_t)freed - (int32_t)clusters_needed);
    }
    if (con) console_printf(con,
        "wrote %u bytes to %s (first_cluster=%u, clusters=%u)\n",
        size, path, first_cluster, clusters_needed);
    return 1;

rollback:
    if (linked) {
        int released = 1;
        while (linked) {
            if (!fat_write_fat_entry(&fs, clusters[--linked], FAT32_CLUSTER_FREE)) released = 0;
        }
        if ((!block_flush(part->parent) || !released) && con) {
            console_printf(con, "fat32_write_file: rollback incomplete, check filesystem\n");
        }
    }
fail:
    kfree(cluster_buf);
    kfree(clusters);
    return 0;
}

/* Partial overwrite in place (copy-on-write chain): streams old cluster
 * contents through a single cluster buffer instead of allocating an image
 * of the whole file in the kernel heap. */
int fat32_write_patch(CONSOLE *con, PARTITION_INFO *part,
                      const char *path, const void *patch,
                      uint32_t offset, uint32_t size)
{
    STORAGE_GUARD(0);
    FAT32_FS fs;
    uint32_t parent_cluster;
    char leaf[FAT32_MAX_COMPONENT_LEN];
    uint64_t dirent_lba;
    uint32_t dirent_offset;
    uint8_t sector[FAT32_SECTOR_SIZE];
    uint8_t io[FAT32_SECTOR_SIZE];
    FAT32_RAW_DIRENT *raw;
    uint32_t old_first_cluster, old_size;
    uint32_t end, total;
    uint32_t cluster_bytes;
    uint32_t clusters_needed;
    uint32_t *clusters = NULL;
    uint8_t *cluster_buf = NULL;
    uint32_t linked = 0;
    uint32_t first_cluster = 0;
    uint8_t original[FAT32_SECTOR_SIZE];
    uint32_t i;

    if (!part || !path || (!patch && size > 0) ||
        size > UINT32_MAX - offset) {
        if (con) console_printf(con, "fat32_write_patch: bad args\n");
        return 0;
    }
    if (!part->parent || (part->parent->flags & BLOCK_FLAG_READ_ONLY)) {
        if (con) console_printf(con, "fat32_write_patch: volume is read-only\n");
        return 0;
    }
    if (!fat32_mount(part, &fs)) {
        if (con) console_printf(con, "fat32_write_patch: mount failed\n");
        return 0;
    }
    cluster_bytes = (uint32_t)fs.bytes_per_sector * (uint32_t)fs.sectors_per_cluster;
    if (!fat_resolve_parent_dir(&fs, path, &parent_cluster, leaf, sizeof(leaf))) {
        if (con) console_printf(con, "fat32_write_patch: parent of '%s' not found\n", path);
        return 0;
    }
    FAT_LOCATE_RESULT located = fat_locate_dirent_in_directory(
        &fs, parent_cluster, leaf, &dirent_lba, &dirent_offset, NULL, NULL);
    if (located != FAT_LOCATE_FOUND) {
        if (con) console_printf(con, "fat32_write_patch: '%s' not found\n", path);
        return 0;
    }
    if (!fat_read_partition_sector(&fs, dirent_lba, sector)) return 0;
    raw = (FAT32_RAW_DIRENT *)&sector[dirent_offset];
    if (raw->attr & FAT32_ATTR_DIRECTORY) {
        if (con) console_printf(con, "fat32_write_patch: '%s' is a directory\n", path);
        return 0;
    }
    if (raw->attr & FAT32_ATTR_READ_ONLY) {
        if (con) console_printf(con, "fat32_write_patch: '%s' is read-only\n", path);
        return 0;
    }
    old_first_cluster = ((uint32_t)raw->first_cluster_hi << 16) |
                        (uint32_t)raw->first_cluster_lo;
    old_size = raw->file_size;
    if (!fat_check_old_chain(&fs, old_first_cluster, old_size)) {
        if (con) console_printf(con, "fat32_write_patch: invalid or unreadable original chain\n");
        return 0;
    }
    end = offset + size;
    total = end > old_size ? end : old_size;
    clusters_needed = total ? 1U + (total - 1U) / cluster_bytes : 0;
    if (clusters_needed) {
        if (clusters_needed > fs.cluster_count) return 0;
        clusters = kmalloc((size_t)clusters_needed * sizeof(*clusters));
        if (!clusters) {
            if (con) console_printf(con, "fat32_write_patch: out of memory\n");
            return 0;
        }
        if (!fat_find_free_clusters(&fs, clusters, clusters_needed)) {
            if (con) console_printf(con, "fat32_write_patch: insufficient space or FAT read error\n");
            goto fail;
        }
        first_cluster = clusters[0];
    }
    if (clusters_needed) {
        cluster_buf = kmalloc(cluster_bytes);
        if (!cluster_buf) {
            if (con) console_printf(con, "fat32_write_patch: out of memory\n");
            goto fail;
        }
    }
    uint32_t old_cluster = old_first_cluster;
    for (i = 0; i < clusters_needed; i++) {
        uint32_t base = i * cluster_bytes;
        uint32_t n = total - base > cluster_bytes ? cluster_bytes : total - base;
        fat_mem_zero(cluster_buf, cluster_bytes);
        if (base < old_size) {
            if (!old_cluster) goto fail;
            uint32_t copy = old_size - base;
            if (copy > n) copy = n;
            uint32_t base_lba = fat_cluster_to_lba(&fs, old_cluster);
            uint32_t done = 0;
            while (done < copy) {
                uint32_t sec = done / FAT32_SECTOR_SIZE;
                uint32_t off = done % FAT32_SECTOR_SIZE;
                uint32_t take = FAT32_SECTOR_SIZE - off;
                if (take > copy - done) take = copy - done;
                if (!fat_read_partition_sector(&fs, base_lba + sec, io)) goto fail;
                fat_mem_copy(cluster_buf + done, io + off, take);
                done += take;
            }
            uint32_t next;
            if (!fat_read_fat_entry(&fs, old_cluster, &next) || next == old_cluster)
                goto fail;
            old_cluster = fat_is_eoc(next) ? 0 : next;
        }
        if (size) {
            uint32_t p_end = offset + size;
            uint32_t from = offset > base ? offset : base;
            uint32_t to = p_end < base + n ? p_end : base + n;
            if (from < to)
                fat_mem_copy(cluster_buf + (from - base),
                             (const uint8_t *)patch + (from - offset), to - from);
        }
        if (!fat_write_cluster(&fs, clusters[i], cluster_buf)) {
            if (con) console_printf(con, "fat32_write_patch: cluster write failed\n");
            goto fail;
        }
    }
    kfree(cluster_buf);
    cluster_buf = NULL;
    for (i = 0; i < clusters_needed; i++) {
        uint32_t next = i + 1U < clusters_needed ? clusters[i + 1U] : FAT32_CLUSTER_EOC;
        linked = i + 1U;
        if (!fat_write_fat_entry(&fs, clusters[i], next)) {
            if (con) console_printf(con, "fat32_write_patch: link FAT failed\n");
            goto rollback;
        }
    }
    if (linked && !block_flush(part->parent)) {
        if (con) console_printf(con, "fat32_write_patch: replacement flush failed\n");
        goto rollback;
    }
    fat_mem_copy(original, sector, sizeof(original));
    raw->first_cluster_hi = (uint16_t)((first_cluster >> 16) & 0xFFFF);
    raw->first_cluster_lo = (uint16_t)( first_cluster        & 0xFFFF);
    raw->file_size = total;
    if (!fat_write_partition_sector(&fs, dirent_lba, sector) || !block_flush(part->parent)) {
        if (!fat_write_partition_sector(&fs, dirent_lba, original) || !block_flush(part->parent)) {
            if (con) console_printf(con, "fat32_write_patch: directory state uncertain; check filesystem\n");
            goto fail;
        }
        if (con) console_printf(con, "fat32_write_patch: directory update failed; original restored\n");
        goto rollback;
    }
    kfree(clusters);
    clusters = NULL;
    uint32_t freed = 0;
    int released = fat_free_cluster_chain(&fs, old_first_cluster, &freed);
    if (old_first_cluster && (!block_flush(part->parent) || !released)) {
        if (con) console_printf(con, "fat32_write_patch: saved; old chain cleanup incomplete, check filesystem\n");
    } else {
        fat_adjust_free_count(&fs, (int32_t)freed - (int32_t)clusters_needed);
    }
    if (con) console_printf(con,
        "patched %u bytes at %u in %s (first_cluster=%u, clusters=%u)\n",
        size, offset, path, first_cluster, clusters_needed);
    return 1;

rollback:
    if (linked) {
        int released = 1;
        while (linked) {
            if (!fat_write_fat_entry(&fs, clusters[--linked], FAT32_CLUSTER_FREE)) released = 0;
        }
        if ((!block_flush(part->parent) || !released) && con) {
            console_printf(con, "fat32_write_patch: rollback incomplete, check filesystem\n");
        }
    }
fail:
    kfree(cluster_buf);
    kfree(clusters);
    return 0;
}

/* ============================================================
 * Stage 3: rename within the same directory.
 * Cross-directory move is deferred until Stage 4 (delete+create).
 * ============================================================ */
/* An open VFS file is looked up by path on every operation. Removing or
 * renaming it would let the same handle access a different, recreated file. */
static int fat_names_busy(CONSOLE *con, PARTITION_INFO *part) {
    if (!part || !__atomic_load_n(&part->live_file_nodes, __ATOMIC_ACQUIRE)) return 0;
    if (con) console_printf(con, "FAT32: close VFS files on this partition first\n");
    return 1;
}

static uint32_t fat_delete_mods(FAT_DIR_MOD *mods, const FAT_LFN_INFO *lfn,
                                uint64_t lba, uint32_t offset) {
    uint32_t n = lfn->lfn_valid ? lfn->lfn_count : 0;
    for (uint32_t i = 0; i <= n; ++i) {
        mods[i].pos = i == n ? (FAT_DIR_POS){lba, offset}
                             : (FAT_DIR_POS){lfn->lfn_lba[i], lfn->lfn_off[i]};
        mods[i].first_byte_only = 1;
        mods[i].entry.name[0] = 0xE5;
    }
    return n + 1U;
}

static int fat_rename_general(CONSOLE *con, PARTITION_INFO *part, const FAT32_FS *fs,
                              uint32_t parent_cluster,
                              const char *old_path, const char *new_path,
                              const char *leaf_old, const char *leaf_new,
                              int new_short_ok, const uint8_t new_short_in[11]) {
    FAT_LFN_NAME new_lfn;
    if (!new_short_ok && !fat_lfn_name_from_component(leaf_new, &new_lfn)) {
        if (con) console_printf(con, "fat32_rename: '%s' is not a valid name\n", leaf_new);
        return 0;
    }

    uint64_t src_lba = 0;
    uint32_t src_off = 0;
    FAT32_RAW_DIRENT src_raw;
    FAT_LFN_INFO src_lfn;
    FAT_LOCATE_RESULT located = fat_locate_dirent_in_directory(
        fs, parent_cluster, leaf_old, &src_lba, &src_off, &src_raw, &src_lfn);
    if (located != FAT_LOCATE_FOUND) {
        if (con) console_printf(con, "fat32_rename: '%s' %s\n", old_path,
            located == FAT_LOCATE_ERROR ? "directory read error" : "not found");
        return 0;
    }
    if (src_lfn.has_lfn && !src_lfn.lfn_valid) {
        if (con) console_printf(con,
            "fat32_rename: '%s' has malformed long filename entries\n", old_path);
        return 0;
    }
    if (src_raw.attr & FAT32_ATTR_DIRECTORY) {
        if (con) console_printf(con, "fat32_rename: '%s' is a directory\n", old_path);
        return 0;
    }
    if (src_raw.attr & FAT32_ATTR_READ_ONLY) {
        if (con) console_printf(con, "fat32_rename: '%s' is read-only\n", old_path);
        return 0;
    }

    uint64_t dst_lba = 0;
    uint32_t dst_off = 0;
    located = fat_locate_dirent_in_directory(fs, parent_cluster, leaf_new,
                                             &dst_lba, &dst_off, NULL, NULL);
    if (located == FAT_LOCATE_ERROR) {
        if (con) console_printf(con, "fat32_rename: destination lookup failed for '%s'\n", new_path);
        return 0;
    }
    if (located == FAT_LOCATE_FOUND &&
        !(new_short_ok && src_lfn.has_lfn && dst_lba == src_lba && dst_off == src_off)) {
        if (dst_lba == src_lba && dst_off == src_off) {
            if (con) console_printf(con, "renamed '%s' -> '%s'\n", old_path, new_path);
            return 1;
        }
        if (con) console_printf(con,
            "fat32_rename: destination '%s' already exists\n", new_path);
        return 0;
    }

    uint8_t new_short[11];
    if (new_short_ok) {
        fat_mem_copy(new_short, new_short_in, 11);
    } else if (src_lfn.has_lfn) {
        fat_mem_copy(new_short, src_raw.name, 11);
    } else if (!fat_generate_unique_alias(fs, parent_cluster, &new_lfn,
                                          src_lba, src_off, 1, new_short)) {
        return 0;
    }

    FAT32_RAW_DIRENT chain[FAT32_LFN_MAX_ENTRIES + 1];
    uint32_t lfn_count = new_short_ok ? 0 : fat_lfn_build_chain(&new_lfn, new_short, chain);
    chain[lfn_count] = src_raw;
    fat_mem_copy(chain[lfn_count].name, new_short, 11);
    uint32_t need = lfn_count + 1U;
    FAT_DIR_MOD mods[FAT32_LFN_MAX_ENTRIES * 2 + 3];
    uint32_t old = fat_delete_mods(mods, &src_lfn, src_lba, src_off);
    if (need <= old) {
        /* Align the replacement with the existing short entry. */
        for (uint32_t i = 0; i < need; ++i) {
            mods[old - need + i].first_byte_only = 0;
            mods[old - need + i].entry = chain[i];
        }
        if (!fat_apply_dir_mods(con, fs, part->parent, mods, old)) return 0;
    } else if (fat_write_new_chain(con, fs, parent_cluster, chain, need, mods, old) != 1) {
        return 0;
    }
    if (con) console_printf(con, "renamed '%s' -> '%s'\n", old_path, new_path);
    return 1;
}

int fat32_rename(CONSOLE *con, PARTITION_INFO *part,
                 const char *old_path, const char *new_path)
{
    STORAGE_GUARD(0);
    if (fat_names_busy(con, part)) return 0;
    FAT32_FS fs;
    uint32_t parent_old, parent_new;
    char     leaf_old[FAT32_MAX_COMPONENT_LEN];
    char     leaf_new[FAT32_MAX_COMPONENT_LEN];
    uint8_t  old_short[11];
    uint8_t  new_short[11];
    FAT_LOCATE_RESULT located;
    uint64_t dirent_lba;
    uint32_t dirent_offset;
    uint64_t dummy_lba;
    uint32_t dummy_offset;
    FAT_LFN_INFO lfn_info;
    uint8_t  sector[FAT32_SECTOR_SIZE];
    uint8_t  original[FAT32_SECTOR_SIZE];
    FAT32_RAW_DIRENT *raw;

    if (!part || !old_path || !new_path) {
        if (con) console_printf(con, "fat32_rename: bad args\n");
        return 0;
    }
    if (!fat32_mount(part, &fs)) {
        if (con) console_printf(con, "fat32_rename: mount failed\n");
        return 0;
    }
    if (!part->parent || (part->parent->flags & BLOCK_FLAG_READ_ONLY)) {
        if (con) console_printf(con, "fat32_rename: volume is read-only\n");
        return 0;
    }

    if (!fat_resolve_parent_dir(&fs, old_path, &parent_old, leaf_old, sizeof(leaf_old))) {
        if (con) console_printf(con, "fat32_rename: parent of '%s' not found\n", old_path);
        return 0;
    }
    if (!fat_resolve_parent_dir(&fs, new_path, &parent_new, leaf_new, sizeof(leaf_new))) {
        if (con) console_printf(con, "fat32_rename: parent of '%s' not found\n", new_path);
        return 0;
    }

    if (parent_old != parent_new) {
        if (con) console_printf(con,
            "fat32_rename: cross-directory rename not supported (Stage 3 limit)\n");
        return 0;
    }

    int old_is_short = fat_component_to_short_name(leaf_old, old_short);
    int new_is_short = fat_component_to_short_name(leaf_new, new_short);
    if (!old_is_short || !new_is_short)
        return fat_rename_general(con, part, &fs, parent_old,
                                  old_path, new_path, leaf_old, leaf_new,
                                  new_is_short, new_short);

    /* Locate source dirent. Never guess that a failed read means absent. */
    located = fat_locate_dirent_in_directory(&fs, parent_old, leaf_old,
                                             &dirent_lba, &dirent_offset,
                                             NULL, &lfn_info);
    if (located == FAT_LOCATE_ERROR) {
        if (con) console_printf(con, "fat32_rename: directory read error for '%s'\n", old_path);
        return 0;
    }
    if (located == FAT_LOCATE_MISSING) {
        if (con) console_printf(con, "fat32_rename: '%s' not found\n", old_path);
        return 0;
    }
    if (lfn_info.has_lfn) {
        if (!lfn_info.lfn_valid) {
            if (con) console_printf(con,
                "fat32_rename: '%s' has malformed long filename entries\n", old_path);
            return 0;
        }
        return fat_rename_general(con, part, &fs, parent_old,
                                  old_path, new_path, leaf_old, leaf_new,
                                  1, new_short);
    }

    /* Same normalized name is a no-op (also avoids colliding with itself). */
    if (fat_mem_eq(old_short, new_short, 11)) {
        if (con) console_printf(con, "renamed '%s' -> '%s'\n", old_path, new_path);
        return 1;
    }

    /* Refuse if destination already exists; report lookup errors separately. */
    located = fat_locate_dirent_in_directory(&fs, parent_new, leaf_new,
                                             &dummy_lba, &dummy_offset,
                                             NULL, NULL);
    if (located == FAT_LOCATE_ERROR) {
        if (con) console_printf(con, "fat32_rename: destination lookup failed for '%s'\n", new_path);
        return 0;
    }
    if (located == FAT_LOCATE_FOUND) {
        if (con) console_printf(con,
            "fat32_rename: destination '%s' already exists\n", new_path);
        return 0;
    }

    /* Re-read and validate the source entry before modifying anything. */
    if (!fat_read_partition_sector(&fs, dirent_lba, sector)) {
        if (con) console_printf(con, "fat32_rename: failed to read directory entry\n");
        return 0;
    }
    raw = (FAT32_RAW_DIRENT*)&sector[dirent_offset];
    if (!fat_mem_eq(raw->name, old_short, 11)) {
        if (con) console_printf(con, "fat32_rename: source entry changed during rename\n");
        return 0;
    }
    if (raw->attr & FAT32_ATTR_DIRECTORY) {
        if (con) console_printf(con, "fat32_rename: '%s' is a directory\n", old_path);
        return 0;
    }
    if (raw->attr & FAT32_ATTR_READ_ONLY) {
        if (con) console_printf(con, "fat32_rename: '%s' is read-only\n", old_path);
        return 0;
    }
    /* Commit only the 11-byte name field. Keep data clusters, size and
     * attributes untouched. A failed write or flush restores the original
     * sector before reporting failure; if restoration also fails, say so. */
    fat_mem_copy(original, sector, sizeof(original));
    fat_mem_copy(raw->name, new_short, 11);
    if (!fat_write_partition_sector(&fs, dirent_lba, sector) ||
        !block_flush(part->parent)) {
        if (!fat_write_partition_sector(&fs, dirent_lba, original) ||
            !block_flush(part->parent)) {
            if (con) console_printf(con,
                "fat32_rename: directory state uncertain; check filesystem\n");
        } else if (con) {
            console_printf(con,
                "fat32_rename: directory update failed; original restored\n");
        }
        return 0;
    }

    if (con) console_printf(con, "renamed '%s' -> '%s'\n", old_path, new_path);
    return 1;
}

/* Remember deleted slots, but keep looking for a matching name before reuse.
 * Only a confirmed end of the cluster chain permits directory growth. */
static FAT_SLOT_RESULT fat_find_create_slot(const FAT32_FS *fs,
                                            uint32_t dir_cluster,
                                            const uint8_t short_name[11],
                                            uint64_t *out_lba,
                                            uint32_t *out_offset,
                                            int *out_was_terminator,
                                            uint32_t *out_last_cluster)
{
    FAT_DIR_ITER it;
    FAT_SCAN_ENTRY scan;
    fat_iter_init(&it, fs, dir_cluster);
    int status;
    while ((status = fat_iter_next(&it, &scan)) > 0) {
        /* Other FAT writers may store a mixed-case 8.3 name as an LFN
         * with a different alias. Both spellings reserve the name. */
        uint8_t display[11];
        if (fat_mem_eq(scan.raw.name, short_name, 11) ||
            (scan.lfn_valid && fat_component_to_short_name(scan.long_name, display) &&
             fat_mem_eq(display, short_name, 11)))
            return (scan.raw.attr & FAT32_ATTR_DIRECTORY) ? FAT_SLOT_DIRECTORY : FAT_SLOT_FILE;
    }
    if (status < 0) return FAT_SLOT_ERROR;
    *out_last_cluster = it.cluster;
    if (!it.free_lba) return FAT_SLOT_FULL;
    *out_lba = it.free_lba;
    *out_offset = it.free_offset;
    *out_was_terminator = it.free_is_terminator;
    return FAT_SLOT_FREE;
}

/* Keep the affected FAT sectors in memory through rollback. Never copy a
 * primary sector over a conflicting mirror, even for an unrelated entry. */
static int fat_read_mirrors(const FAT32_FS *fs, uint32_t first_lba, uint8_t *sector) {
    uint8_t other[FAT32_SECTOR_SIZE];
    if (!fat_read_partition_sector(fs, first_lba, sector)) return 0;
    for (uint32_t i = 1; i < fs->num_fats; ++i) {
        if (!fat_read_partition_sector(fs, first_lba + i * fs->fat_size_sectors, other) ||
            !fat_mem_eq(sector, other, sizeof(other))) return 0;
    }
    return 1;
}

/* Single writer, as for file replacement. Publish the entire new directory
 * cluster, including its first entry, by changing just the old tail link. */
static int fat_grow_directory(CONSOLE *con, const FAT32_FS *fs, uint32_t last,
                              const FAT32_RAW_DIRENT *entry) {
    uint32_t fresh;
    uint8_t data[FAT32_SECTOR_SIZE], allocation[FAT32_SECTOR_SIZE], link[FAT32_SECTOR_SIZE];
    BLOCK_DEVICE *dev = fs->partition->parent;
    if (!fat_find_free_clusters(fs, &fresh, 1)) {
        if (con) console_printf(con, "fat32_create_file: no space or FAT read failed\n");
        return 0;
    }

    uint32_t alloc_lba = fs->first_fat_sector + (fresh * 4U) / FAT32_SECTOR_SIZE;
    uint32_t link_lba = fs->first_fat_sector + (last * 4U) / FAT32_SECTOR_SIZE;
    /* If both entries share a sector, every write must include both changes. */
    uint8_t *tail = link_lba == alloc_lba ? allocation : link;
    if (!fat_read_mirrors(fs, alloc_lba, allocation) ||
        (tail != allocation && !fat_read_mirrors(fs, link_lba, tail))) {
        if (con) console_printf(con, "fat32_create_file: unreadable or inconsistent FAT copies\n");
        return 0;
    }
    uint32_t old_end = fat_read_u32_le(tail + (last * 4U) % FAT32_SECTOR_SIZE);
    uint32_t candidate = fat_read_u32_le(allocation + (fresh * 4U) % FAT32_SECTOR_SIZE);
    if (!fat_is_eoc(old_end) || (candidate & FAT32_CLUSTER_MASK) != FAT32_CLUSTER_FREE)
        return 0;

    /* Until the allocation is written, a failed data write needs no cleanup. */
    uint32_t base = fat_cluster_to_lba(fs, fresh);
    fat_mem_zero(data, sizeof(data));
    fat_mem_copy(data, entry, FAT32_DIRENT_SIZE);
    for (uint32_t s = 0; s < fs->sectors_per_cluster; ++s) {
        if (!fat_write_partition_sector(fs, base + s, data)) return 0;
        if (!s) fat_mem_zero(data, FAT32_DIRENT_SIZE);
    }
    fat_set_entry(allocation, fresh, FAT32_CLUSTER_EOC);
    if (!fat_write_mirrors(fs, alloc_lba, allocation) || !block_flush(dev))
        goto release;

    fat_set_entry(tail, last, fresh);
    if (fat_write_mirrors(fs, link_lba, tail) && block_flush(dev)) {
        fat_adjust_free_count(fs, -1);
        return 1;
    }

    /* Even a failed write can have reached a mirror. Restore the exact old
     * EOC and flush ALL copies before allowing the allocator to reuse fresh. */
    fat_set_entry(tail, last, old_end);
    if (!fat_write_mirrors(fs, link_lba, tail) || !block_flush(dev))
        goto uncertain;
release:
    fat_set_entry(allocation, fresh, FAT32_CLUSTER_FREE);
    if (!fat_write_mirrors(fs, alloc_lba, allocation) || !block_flush(dev))
        goto uncertain;
    if (con) console_printf(con, "fat32_create_file: directory growth rolled back\n");
    return 0;

uncertain:
    if (con) console_printf(con, "fat32_create_file: directory rollback incomplete; check filesystem\n");
    return 0;
}

static int fat_create_file_lfn(CONSOLE *con, PARTITION_INFO *part,
                               const FAT32_FS *fs, uint32_t parent_cluster,
                               const char *path, const char *leaf,
                               int allow_existing) {
    (void)part;
    FAT_LFN_NAME name;
    if (!fat_lfn_name_from_component(leaf, &name)) {
        if (con) console_printf(con, "fat32_create_file: '%s' is not a valid name\n", leaf);
        return 0;
    }
    int exists = 0, is_dir = 0;
    if (!fat_long_name_exists(fs, parent_cluster, &name, &exists, &is_dir)) return 0;
    if (exists) {
        if (allow_existing && !is_dir) return 1;
        if (con) console_printf(con, "fat32_create_file: '%s' already exists\n", path);
        return 0;
    }
    uint8_t short_name[11];
    if (!fat_generate_unique_alias(fs, parent_cluster, &name, 0, 0, 0, short_name))
        return 0;
    FAT32_RAW_DIRENT entry;
    fat_mem_zero(&entry, sizeof(entry));
    fat_mem_copy(entry.name, short_name, 11);
    entry.attr = FAT32_ATTR_ARCHIVE;
    if (fat_insert_lfn_dirent(con, fs, parent_cluster, &name, short_name, &entry) != 1)
        return 0;
    if (con) console_printf(con, "created '%s'\n", path);
    return 1;
}

static int fat_create_file(CONSOLE *con, PARTITION_INFO *part, const char *path,
                           int allow_existing) {
    STORAGE_GUARD(0);
    FAT32_FS fs;
    uint32_t parent_cluster;
    char     leaf[FAT32_MAX_COMPONENT_LEN];
    uint8_t  short_name[11];
    uint64_t slot_lba;
    uint32_t slot_offset;
    int      was_terminator = 0;
    uint32_t last_dir_cluster = 0;
    uint8_t  sector[FAT32_SECTOR_SIZE];
    FAT32_RAW_DIRENT new_dirent;

    if (!part || !path) return 0;
    if (!fat32_mount(part, &fs)) {
        if (con) console_printf(con, "fat32_create_file: mount failed\n");
        return 0;
    }

    if (!fat_resolve_parent_dir(&fs, path, &parent_cluster, leaf, sizeof(leaf))) {
        if (con) console_printf(con, "fat32_create_file: bad parent dir\n");
        return 0;
    }
    if (!fat_component_to_short_name(leaf, short_name)) {
        return fat_create_file_lfn(con, part, &fs, parent_cluster, path, leaf,
                                   allow_existing);
    }
    FAT_SLOT_RESULT slot = fat_find_create_slot(&fs, parent_cluster, short_name,
                                                &slot_lba, &slot_offset,
                                                &was_terminator, &last_dir_cluster);
    if (slot == FAT_SLOT_ERROR) return 0;
    if (slot == FAT_SLOT_FILE || slot == FAT_SLOT_DIRECTORY) {
        if (allow_existing && slot == FAT_SLOT_FILE) return 1;
        if (con) console_printf(con,
            "fat32_create_file: '%s' already exists\n", path);
        return 0;
    }

    /* Build new dirent (empty file, no clusters yet). */
    fat_mem_zero(&new_dirent, sizeof(new_dirent));
    fat_mem_copy(new_dirent.name, short_name, 11);
    new_dirent.attr = FAT32_ATTR_ARCHIVE;
    /* first_cluster_hi/lo and file_size already zero */

    if (slot == FAT_SLOT_FULL) {
        if (!fat_grow_directory(con, &fs, last_dir_cluster, &new_dirent)) return 0;
        if (con) console_printf(con, "created '%s'\n", path);
        return 1;
    }
    if (!fat_write_dirent_at(&fs, slot_lba, slot_offset, &new_dirent)) return 0;

    /* If we used the 0x00 terminator, ensure the next dirent in same
     * sector still terminates the listing. Otherwise old garbage could
     * be interpreted as further entries. */
    if (was_terminator) {
        if (slot_offset + FAT32_DIRENT_SIZE < FAT32_SECTOR_SIZE) {
            if (!fat_read_partition_sector(&fs, slot_lba, sector)) return 0;
            sector[slot_offset + FAT32_DIRENT_SIZE] = 0x00;
            if (!fat_write_partition_sector(&fs, slot_lba, sector)) return 0;
        }
    }

    if (part->parent && !block_flush(part->parent)) {
        if (con) console_printf(con, "fat32_create_file: flush failed\n");
        return 0;
    }

    if (con) console_printf(con, "created '%s'\n", path);
    return 1;
}

int fat32_create_file(CONSOLE *con, PARTITION_INFO *part, const char *path) {
    return fat_create_file(con, part, path, 0);
}

int fat32_touch_file(PARTITION_INFO *part, const char *path) {
    return fat_create_file(NULL, part, path, 1);
}

static int fat_release_failed_cluster(CONSOLE *con, const FAT32_FS *fs, uint32_t cluster) {
    if (!fat_write_fat_entry(fs, cluster, FAT32_CLUSTER_FREE) ||
        !block_flush(fs->partition->parent)) {
        if (con) console_printf(con, "fat32_mkdir: rollback incomplete, check filesystem\n");
        return 0;
    }
    return 1;
}

static int fat_prepare_dir_cluster(CONSOLE *con, const FAT32_FS *fs,
                                   uint32_t parent_cluster, BLOCK_DEVICE *dev,
                                   uint32_t *out_cluster) {
    uint32_t new_cluster = 0;
    if (!fat_find_free_clusters(fs, &new_cluster, 1)) {
        if (con) console_printf(con, "fat32_mkdir: insufficient space or FAT read error\n");
        return 0;
    }
    uint32_t cluster_bytes = (uint32_t)fs->sectors_per_cluster * FAT32_SECTOR_SIZE;
    uint8_t *cluster_buf = kmalloc(cluster_bytes);
    if (!cluster_buf) {
        if (con) console_printf(con, "fat32_mkdir: out of memory\n");
        return 0;
    }
    fat_mem_zero(cluster_buf, cluster_bytes);
    FAT32_RAW_DIRENT *dot = (FAT32_RAW_DIRENT *)cluster_buf;
    FAT32_RAW_DIRENT *dotdot = dot + 1;
    for (unsigned i = 0; i < 11; ++i) {
        dot->name[i] = ' ';
        dotdot->name[i] = ' ';
    }
    dot->name[0] = '.';
    dotdot->name[0] = dotdot->name[1] = '.';
    dot->attr = dotdot->attr = FAT32_ATTR_DIRECTORY;
    dot->first_cluster_lo = (uint16_t)(new_cluster & 0xFFFF);
    dot->first_cluster_hi = (uint16_t)(new_cluster >> 16);
    uint32_t parent_for_dotdot = parent_cluster == fs->root_cluster ? 0 : parent_cluster;
    dotdot->first_cluster_lo = (uint16_t)(parent_for_dotdot & 0xFFFF);
    dotdot->first_cluster_hi = (uint16_t)(parent_for_dotdot >> 16);
    int wrote_data = fat_write_cluster(fs, new_cluster, cluster_buf);
    kfree(cluster_buf);
    if (!wrote_data ||
        !fat_write_fat_entry(fs, new_cluster, FAT32_CLUSTER_EOC) ||
        !block_flush(dev)) {
        if (wrote_data) fat_release_failed_cluster(con, fs, new_cluster);
        if (con) console_printf(con, "fat32_mkdir: directory cluster allocation failed\n");
        return 0;
    }
    *out_cluster = new_cluster;
    return 1;
}

static int fat_mkdir_lfn(CONSOLE *con, PARTITION_INFO *part, const FAT32_FS *fs,
                         uint32_t parent_cluster, const char *path,
                         const char *leaf) {
    FAT_LFN_NAME name;
    if (!fat_lfn_name_from_component(leaf, &name)) {
        if (con) console_printf(con, "fat32_mkdir: '%s' is not a valid path\n", path);
        return 0;
    }
    int exists = 0, is_dir = 0;
    if (!fat_long_name_exists(fs, parent_cluster, &name, &exists, &is_dir)) return 0;
    if (exists) {
        if (con) console_printf(con, "fat32_mkdir: '%s' already exists\n", path);
        return 0;
    }
    uint8_t short_name[11];
    if (!fat_generate_unique_alias(fs, parent_cluster, &name, 0, 0, 0, short_name))
        return 0;

    uint32_t new_cluster = 0;
    if (!fat_prepare_dir_cluster(con, fs, parent_cluster, part->parent, &new_cluster))
        return 0;

    FAT32_RAW_DIRENT entry;
    fat_mem_zero(&entry, sizeof(entry));
    fat_mem_copy(entry.name, short_name, 11);
    entry.attr = FAT32_ATTR_DIRECTORY;
    entry.first_cluster_lo = (uint16_t)(new_cluster & 0xFFFF);
    entry.first_cluster_hi = (uint16_t)(new_cluster >> 16);
    int status = fat_insert_lfn_dirent(con, fs, parent_cluster, &name, short_name, &entry);
    if (status != 1) {
        /* Uncertain rollback: a surviving directory entry may still refer to it. */
        if (!status) fat_release_failed_cluster(con, fs, new_cluster);
        return 0;
    }
    fat_adjust_free_count(fs, -1);
    if (con) console_printf(con, "created directory '%s'\n", path);
    return 1;
}

int fat32_mkdir(CONSOLE *con, PARTITION_INFO *part, const char *path) {
    STORAGE_GUARD(0);
    FAT32_FS fs;
    uint32_t parent_cluster, new_cluster = 0, last_dir_cluster = 0;
    char leaf[FAT32_MAX_COMPONENT_LEN];
    uint8_t short_name[11];
    uint64_t slot_lba = 0;
    uint32_t slot_offset = 0;
    int was_terminator = 0;
    uint8_t sector[FAT32_SECTOR_SIZE], original[FAT32_SECTOR_SIZE];
    FAT32_RAW_DIRENT entry;
    BLOCK_DEVICE *dev;

    if (!part || !path) return 0;
    if (!fat32_mount(part, &fs)) {
        if (con) console_printf(con, "fat32_mkdir: mount failed\n");
        return 0;
    }
    dev = part->parent;
    if (!dev || (dev->flags & BLOCK_FLAG_READ_ONLY)) {
        if (con) console_printf(con, "fat32_mkdir: volume is read-only\n");
        return 0;
    }
    if (!fat_resolve_parent_dir(&fs, path, &parent_cluster, leaf, sizeof(leaf))) {
        if (con) console_printf(con, "fat32_mkdir: '%s' is not a valid path\n", path);
        return 0;
    }
    if (!fat_component_to_short_name(leaf, short_name))
        return fat_mkdir_lfn(con, part, &fs, parent_cluster, path, leaf);

    FAT_SLOT_RESULT slot = fat_find_create_slot(&fs, parent_cluster, short_name,
                                                &slot_lba, &slot_offset,
                                                &was_terminator, &last_dir_cluster);
    if (slot == FAT_SLOT_ERROR) return 0;
    if (slot == FAT_SLOT_FILE || slot == FAT_SLOT_DIRECTORY) {
        if (con) console_printf(con, "fat32_mkdir: '%s' already exists\n", path);
        return 0;
    }
    if (!fat_prepare_dir_cluster(con, &fs, parent_cluster, dev, &new_cluster)) return 0;

    fat_mem_zero(&entry, sizeof(entry));
    fat_mem_copy(entry.name, short_name, 11);
    entry.attr = FAT32_ATTR_DIRECTORY;
    entry.first_cluster_lo = (uint16_t)(new_cluster & 0xFFFF);
    entry.first_cluster_hi = (uint16_t)(new_cluster >> 16);

    if (slot == FAT_SLOT_FULL) {
        if (!fat_grow_directory(con, &fs, last_dir_cluster, &entry)) {
            fat_release_failed_cluster(con, &fs, new_cluster);
            return 0;
        }
    } else {
        if (!fat_read_partition_sector(&fs, slot_lba, sector)) {
            fat_release_failed_cluster(con, &fs, new_cluster);
            return 0;
        }
        fat_mem_copy(original, sector, sizeof(original));
        fat_mem_copy(sector + slot_offset, &entry, FAT32_DIRENT_SIZE);
        if (was_terminator && slot_offset + FAT32_DIRENT_SIZE < FAT32_SECTOR_SIZE)
            sector[slot_offset + FAT32_DIRENT_SIZE] = 0;
        if (!fat_write_partition_sector(&fs, slot_lba, sector) || !block_flush(dev)) {
            if (!fat_write_partition_sector(&fs, slot_lba, original) || !block_flush(dev)) {
                if (con) console_printf(con,
                    "fat32_mkdir: directory state uncertain; check filesystem\n");
                return 0;
            }
            fat_release_failed_cluster(con, &fs, new_cluster);
            return 0;
        }
    }

    fat_adjust_free_count(&fs, -1);
    if (con) console_printf(con, "created directory '%s'\n", path);
    return 1;
}

/* First validate the entire chain and affected mirrors without writing. After
 * the tombstone is durable, repeat the walk to reclaim space. Retry a transient
 * error using the same sector image: one mirror may already have changed. */
static int fat_delete_chain(const FAT32_FS *fs, uint32_t cluster, uint32_t size,
                            uint32_t parent, uint32_t containing, uint32_t *freed) {
    uint8_t sector[FAT32_SECTOR_SIZE];
    uint32_t bytes = fs->sectors_per_cluster * FAT32_SECTOR_SIZE;
    if (!cluster) return size == 0;
    for (uint32_t i = 0; i < fs->cluster_count; ++i) {
        if (!fat_is_valid_data_cluster(fs, cluster) || cluster == fs->root_cluster ||
            cluster == parent || cluster == containing) return 0;
        uint32_t lba = fs->first_fat_sector + (cluster * 4U) / FAT32_SECTOR_SIZE;
        if (!fat_read_mirrors(fs, lba, sector) &&
            (!freed || !fat_read_mirrors(fs, lba, sector))) return 0;
        uint32_t next = fat_read_u32_le(sector + (cluster * 4U) % FAT32_SECTOR_SIZE)
                        & FAT32_CLUSTER_MASK;
        if (next == cluster || (!fat_is_eoc(next) && !fat_is_valid_data_cluster(fs, next)))
            return 0;
        if (freed) {
            fat_set_entry(sector, cluster, FAT32_CLUSTER_FREE);
            if (!fat_write_mirrors(fs, lba, sector) && !fat_write_mirrors(fs, lba, sector))
                return 0;
            ++*freed;
        }
        size = size > bytes ? size - bytes : 0;
        if (fat_is_eoc(next)) return size == 0;
        cluster = next;
    }
    return 0;
}

/* 1 = empty, 0 = contains an entry, -1 = read or chain error. */
static int fat_directory_empty(const FAT32_FS *fs, uint32_t dir_cluster) {
    uint8_t sector[FAT32_SECTOR_SIZE];
    uint32_t cluster = dir_cluster;
    for (uint32_t remaining = fs->cluster_count; remaining; --remaining) {
        if (!fat_is_valid_data_cluster(fs, cluster)) return -1;
        uint32_t base = fat_cluster_to_lba(fs, cluster);
        for (uint32_t s = 0; s < fs->sectors_per_cluster; ++s) {
            if (!fat_read_partition_sector(fs, base + s, sector)) return -1;
            for (uint32_t e = 0; e < FAT32_SECTOR_SIZE / FAT32_DIRENT_SIZE; ++e) {
                FAT32_RAW_DIRENT *raw = (FAT32_RAW_DIRENT *)&sector[e * FAT32_DIRENT_SIZE];
                if (raw->name[0] == 0) return 1;
                if (raw->name[0] == 0xE5 || raw->attr == FAT32_ATTR_LFN ||
                    (raw->attr & FAT32_ATTR_VOLUME_ID) || fat_is_dot_name(raw->name))
                    continue;
                return 0;
            }
        }
        uint32_t next;
        if (!fat_read_fat_entry(fs, cluster, &next) || next == cluster) return -1;
        if (fat_is_eoc(next)) return 1;
        cluster = next;
    }
    return -1;
}

int fat32_rmdir(CONSOLE *con, PARTITION_INFO *part, const char *path) {
    STORAGE_GUARD(0);
    if (fat_names_busy(con, part)) return 0;
    /* Direct FAT callers bypass vfs_volume_busy(). A directory cursor
     * retains its cluster number, so it must not outlive that allocation. */
    if (part && __atomic_load_n(&part->live_dir_nodes, __ATOMIC_ACQUIRE)) {
        if (con) console_printf(con, "FAT32: close VFS directories on this partition first\n");
        return 0;
    }
    FAT32_FS fs;
    uint32_t parent_cluster;
    char leaf[FAT32_MAX_COMPONENT_LEN];
    uint64_t dirent_lba;
    uint32_t dirent_offset;
    FAT_LFN_INFO lfn_info;
    FAT32_RAW_DIRENT found;
    uint8_t sector[FAT32_SECTOR_SIZE];
    BLOCK_DEVICE *dev;

    if (!part || !path) return 0;
    if (!fat32_mount(part, &fs)) {
        if (con) console_printf(con, "fat32_rmdir: mount failed\n");
        return 0;
    }
    dev = part->parent;
    if (!fat_resolve_parent_dir(&fs, path, &parent_cluster, leaf, sizeof(leaf))) {
        if (con) console_printf(con, "fat32_rmdir: parent of '%s' not found\n", path);
        return 0;
    }
    FAT_LOCATE_RESULT located = fat_locate_dirent_in_directory(
        &fs, parent_cluster, leaf, &dirent_lba, &dirent_offset, &found, &lfn_info);
    if (located != FAT_LOCATE_FOUND) {
        if (con) console_printf(con, "fat32_rmdir: '%s' not found\n", path);
        return 0;
    }
    if (!fat_read_partition_sector(&fs, dirent_lba, sector)) return 0;
    FAT32_RAW_DIRENT *raw = (FAT32_RAW_DIRENT *)&sector[dirent_offset];
    if ((lfn_info.has_lfn && !lfn_info.lfn_valid) ||
        !fat_mem_eq(raw, &found, sizeof(found)) ||
        !(raw->attr & FAT32_ATTR_DIRECTORY) || (raw->attr & FAT32_ATTR_READ_ONLY)) {
        if (con) console_printf(con, "fat32_rmdir: cannot remove '%s'\n", path);
        return 0;
    }
    uint32_t first_cluster = ((uint32_t)raw->first_cluster_hi << 16) |
                             (uint32_t)raw->first_cluster_lo;
    if (!fat_is_valid_data_cluster(&fs, first_cluster) || first_cluster == fs.root_cluster) {
        if (con) console_printf(con, "fat32_rmdir: '%s' has an invalid cluster\n", path);
        return 0;
    }
    int empty = fat_directory_empty(&fs, first_cluster);
    if (empty != 1) {
        if (con) console_printf(con, empty == 0 ? "fat32_rmdir: '%s' is not empty\n"
                                                : "fat32_rmdir: cannot scan '%s'\n", path);
        return 0;
    }
    uint32_t containing = 2U + (uint32_t)(dirent_lba - fs.first_data_sector) /
                               fs.sectors_per_cluster;
    if (!fat_delete_chain(&fs, first_cluster, 0, parent_cluster, containing, NULL)) {
        if (con) console_printf(con, "fat32_rmdir: invalid chain or inconsistent FAT\n");
        return 0;
    }

    if (lfn_info.has_lfn) {
        FAT_DIR_MOD mods[FAT32_LFN_MAX_ENTRIES + 1];
        uint32_t mod_count = fat_delete_mods(mods, &lfn_info, dirent_lba, dirent_offset);
        if (!fat_apply_dir_mods(con, &fs, dev, mods, mod_count)) return 0;
    } else {
        sector[dirent_offset] = 0xE5;
        if (!fat_write_partition_sector(&fs, dirent_lba, sector) || !block_flush(dev)) {
            sector[dirent_offset] = found.name[0];
            if (!fat_write_partition_sector(&fs, dirent_lba, sector) || !block_flush(dev)) {
                if (con) console_printf(con,
                    "fat32_rmdir: directory state uncertain; check filesystem\n");
            }
            return 0;
        }
    }

    uint32_t freed = 0;
    int released = fat_delete_chain(&fs, first_cluster, 0, parent_cluster,
                                    containing, &freed);
    if ((block_flush(dev) || block_flush(dev)) && released)
        fat_adjust_free_count(&fs, (int32_t)freed);
    else if (con)
        console_printf(con, "fat32_rmdir: removed; check filesystem for lost clusters\n");
    if (con) console_printf(con, "removed directory '%s'\n", path);
    return 1;
}

int fat32_delete_file(CONSOLE *con, PARTITION_INFO *part, const char *path) {
    STORAGE_GUARD(0);
    if (fat_names_busy(con, part)) return 0;
    FAT32_FS fs;
    uint32_t parent_cluster;
    char     leaf[FAT32_MAX_COMPONENT_LEN];
    uint64_t dirent_lba;
    uint32_t dirent_offset;
    uint8_t  sector[FAT32_SECTOR_SIZE];
    FAT32_RAW_DIRENT *raw;
    uint32_t first_cluster;

    if (!part || !path) return 0;
    if (!fat32_mount(part, &fs)) {
        if (con) console_printf(con, "fat32_delete_file: mount failed\n");
        return 0;
    }

    if (!fat_resolve_parent_dir(&fs, path, &parent_cluster, leaf, sizeof(leaf))) {
        if (con) console_printf(con, "fat32_delete_file: bad parent dir\n");
        return 0;
    }
    FAT_LFN_INFO lfn_info;
    FAT32_RAW_DIRENT found;
    FAT_LOCATE_RESULT located = fat_locate_dirent_in_directory(
        &fs, parent_cluster, leaf, &dirent_lba, &dirent_offset, &found, &lfn_info);
    if (located != FAT_LOCATE_FOUND) {
        if (con) console_printf(con,
            located == FAT_LOCATE_ERROR
                ? "fat32_delete_file: directory read error for '%s'\n"
                : "fat32_delete_file: '%s' not found\n",
            path);
        return 0;
    }

    if (!fat_read_partition_sector(&fs, dirent_lba, sector)) return 0;
    raw = (FAT32_RAW_DIRENT*)&sector[dirent_offset];

    if ((lfn_info.has_lfn && !lfn_info.lfn_valid) ||
        !fat_mem_eq(raw, &found, sizeof(found)) ||
        (raw->attr & (FAT32_ATTR_DIRECTORY | FAT32_ATTR_READ_ONLY))) {
        if (con) console_printf(con, "fat32_delete_file: cannot remove '%s'\n", path);
        return 0;
    }

    first_cluster = ((uint32_t)raw->first_cluster_hi << 16) |
                    (uint32_t)raw->first_cluster_lo;
    uint32_t containing = 2U + (uint32_t)(dirent_lba - fs.first_data_sector) / fs.sectors_per_cluster;
    if (!fat_delete_chain(&fs, first_cluster, raw->file_size, parent_cluster, containing, NULL)) {
        if (con) console_printf(con, "fat32_delete_file: invalid chain or inconsistent FAT\n");
        return 0;
    }

    if (lfn_info.has_lfn) {
        FAT_DIR_MOD mods[FAT32_LFN_MAX_ENTRIES + 1];
        uint32_t mod_count = fat_delete_mods(mods, &lfn_info, dirent_lba, dirent_offset);
        if (!fat_apply_dir_mods(con, &fs, part->parent, mods, mod_count)) return 0;
    } else {
        sector[dirent_offset] = 0xE5;
        if (!fat_write_partition_sector(&fs, dirent_lba, sector) || !block_flush(part->parent)) {
            sector[dirent_offset] = found.name[0];
            if (!fat_write_partition_sector(&fs, dirent_lba, sector) || !block_flush(part->parent)) {
                if (con) console_printf(con, "fat32_delete_file: directory state uncertain; check filesystem\n");
            }
            return 0;
        }
    }

    /* The name is gone. Never restore it or ask callers to retry a deletion
     * once any of its data clusters may have been freed. */
    if (first_cluster >= 2U) {
        uint32_t freed = 0;
        int released = fat_delete_chain(&fs, first_cluster, raw->file_size, parent_cluster, containing, &freed);
        if ((block_flush(part->parent) || block_flush(part->parent)) && released)
            fat_adjust_free_count(&fs, (int32_t)freed);
        else if (con)
            console_printf(con, "fat32_delete_file: deleted; check filesystem for lost clusters\n");
    }

    if (con) console_printf(con, "deleted '%s'\n", path);
    return 1;
}
