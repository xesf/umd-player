/* UDF (ECMA-167, OSTA UDF 1.02), only as far as a DVD-Video image needs: the partition, the
   root directory, directories, and files stored as one extent. Used by iso9660.c when an image
   has no ISO 9660 file system. Offsets are those of ECMA-167 part 3 and 4. */
#include "iso9660.h"

#include <string.h>

enum { TAG_AVDP = 2, TAG_PD = 5, TAG_LVD = 6, TAG_TD = 8, TAG_FSD = 256, TAG_FID = 257, TAG_FE = 261, TAG_EFE = 266 };

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int read_tag(iso_volume *v, uint32_t lba, uint8_t *s, int want)
{
    if (lba >= v->sector_count || v->src->read_sectors(v->src->user, lba, 1, s) < 0)
        return -1;
    return le16(s) == want ? 0 : -1;
}

/* A d-string or file identifier: a compression ID (8: one byte a character, 16: UCS-2
   big-endian), then the characters. Non-ASCII becomes '?'. */
static void dstring(const uint8_t *p, int len, char *out, int max)
{
    int n = 0;
    if (len > 0 && (p[0] == 8 || p[0] == 16)) {
        int step = p[0] == 16 ? 2 : 1;
        for (int i = 1; i + step - 1 < len && n < max - 1; i += step) {
            unsigned c = step == 2 ? (unsigned)(p[i] << 8 | p[i + 1]) : p[i];
            out[n++] = c >= 32 && c < 127 ? (char)c : '?';
        }
    }
    out[n] = 0;
}

int udf_mount(iso_volume *v)
{
    uint8_t *s = v->sector;
    uint32_t vds, vds_len, part_start = 0, fsd = 0;
    int have_pd = 0, have_lvd = 0;

    if (read_tag(v, 256, s, TAG_AVDP) < 0)
        return -1;
    vds_len = le32(s + 16) / UMD_SECTOR_SIZE;
    vds = le32(s + 20);
    for (uint32_t i = 0; i < vds_len && i < 64; i++) {
        if (vds + i >= v->sector_count || v->src->read_sectors(v->src->user, vds + i, 1, s) < 0)
            return -1;
        int tag = le16(s);
        if (tag == TAG_PD && !have_pd) {
            part_start = le32(s + 188);
            have_pd = 1;
        } else if (tag == TAG_LVD && !have_lvd) {
            if (le32(s + 212) != UMD_SECTOR_SIZE)
                return -1;
            dstring(s + 84, s[84 + 127] < 127 ? s[84 + 127] : 127, v->volume_id, sizeof v->volume_id);
            fsd = le32(s + 252);      /* the File Set Descriptor's long_ad, block number */
            have_lvd = 1;
        } else if (tag == TAG_TD) {
            break;
        }
    }
    if (!have_pd || !have_lvd || read_tag(v, part_start + fsd, s, TAG_FSD) < 0)
        return -1;
    v->udf = 1;
    v->udf_part = part_start;
    v->root.lba = part_start + le32(s + 404);   /* root directory ICB */
    v->root.size = 0;
    v->root.is_dir = 1;
    v->root.name[0] = 0;
    return 0;
}

/* A file entry's data: the first extent, and the total length; -1 if the data is not one
   contiguous run of sectors (or is embedded, which DVD-Video files are not). */
static int file_data(iso_volume *v, uint32_t icb, uint32_t *lba, uint64_t *size)
{
    uint8_t *s = v->sector;
    if (icb >= v->sector_count || v->src->read_sectors(v->src->user, icb, 1, s) < 0)
        return -1;
    int tag = le16(s);
    if (tag != TAG_FE && tag != TAG_EFE)
        return -1;
    int ad_type = le16(s + 16 + 18) & 7;
    uint64_t len = (uint64_t)le32(s + 56) | (uint64_t)le32(s + 60) << 32;
    uint32_t l_ea = le32(s + (tag == TAG_FE ? 168 : 208)), l_ad = le32(s + (tag == TAG_FE ? 172 : 212));
    uint32_t ad = (tag == TAG_FE ? 176 : 216) + l_ea;
    int ad_size = ad_type == 0 ? 8 : ad_type == 1 ? 16 : 0;
    if (!ad_size || ad + l_ad > UMD_SECTOR_SIZE)
        return -1;
    uint32_t first = 0, next = 0;
    for (uint32_t k = 0; k + (uint32_t)ad_size <= l_ad; k += (uint32_t)ad_size) {
        uint32_t ext = le32(s + ad + k) & 0x3FFFFFFF, pos = le32(s + ad + k + 4);
        if (ext == 0)
            break;
        uint32_t at = v->udf_part + pos;
        if (k == 0)
            first = at;
        else if (at != next)
            return -1;
        next = at + (ext + UMD_SECTOR_SIZE - 1) / UMD_SECTOR_SIZE;
    }
    *lba = first;
    *size = len;
    return 0;
}

int udf_find_in_dir(iso_volume *v, const iso_entry *dir, const char *name, size_t len, iso_entry *out)
{
    uint32_t lba;
    uint64_t size;
    uint8_t buf[UMD_SECTOR_SIZE * 2];

    if (file_data(v, dir->lba, &lba, &size) < 0 || size > 1024 * 1024)
        return -1;
    /* File identifier descriptors, each padded to 4 bytes, may cross sector boundaries. */
    uint64_t off = 0;
    while (off + 38 <= size) {
        uint32_t sec = lba + (uint32_t)(off / UMD_SECTOR_SIZE), in = (uint32_t)(off % UMD_SECTOR_SIZE);
        if (sec + 1 >= v->sector_count ||
            v->src->read_sectors(v->src->user, sec, in + 512 > UMD_SECTOR_SIZE ? 2 : 1, buf) < 0)
            return -1;
        const uint8_t *f = buf + in;
        if (le16(f) != TAG_FID)
            return -1;
        int chars = f[18], l_fi = f[19], l_iu = le16(f + 36);
        uint32_t icb = le32(f + 24);
        char fname[ISO_MAX_NAME];
        dstring(f + 38 + l_iu, l_fi, fname, sizeof fname);
        if (!(chars & 8) && strlen(fname) == len) {          /* not the parent entry */
            size_t i;
            for (i = 0; i < len; i++) {
                char a = fname[i], b = name[i];
                if (a >= 'a' && a <= 'z') a -= 32;
                if (b >= 'a' && b <= 'z') b -= 32;
                if (a != b)
                    break;
            }
            if (i == len) {
                memset(out, 0, sizeof *out);
                memcpy(out->name, fname, strlen(fname) + 1);
                out->is_dir = (chars & 2) != 0;
                if (out->is_dir) {
                    out->lba = v->udf_part + icb;            /* a directory: its ICB */
                    return 0;
                }
                uint64_t fsize;
                if (file_data(v, v->udf_part + icb, &out->lba, &fsize) < 0 || fsize > UINT32_MAX)
                    return -1;
                out->size = (uint32_t)fsize;
                return 0;
            }
        }
        off += (38 + (uint32_t)l_iu + (uint32_t)l_fi + 3) & ~3u;
    }
    return -1;
}
