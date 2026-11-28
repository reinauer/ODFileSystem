/*
 * hfsplus.c — HFS+ backend (read-only)
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Reads HFS+ volumes. Data fork only. Handles volumes with or
 * without GPT/APM partition wrappers by scanning for the 'H+'
 * signature. B-Tree nodes are typically 4096 bytes. The catalog
 * B-tree walk is shared with HFS in backends/hfs/hfs_common.c.
 *
 * References: Apple TN1150, Linux fs/hfsplus/
 */

#include "hfsplus.h"
#include "hfs/hfs.h"
#include "odfs/alloc.h"
#include "odfs/cache.h"
#include "odfs/charset.h"
#include "odfs/log.h"
#include "odfs/error.h"
#include "odfs/timestamp.h"

#include <string.h>
#include <inttypes.h>

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

/* decode HFS+ Unicode name (big-endian UTF-16) to UTF-8 */
static void hfsp_decode_name(const uint8_t *uname, uint16_t ulen,
                              char *dst, size_t dst_size)
{
    /* uname is big-endian UTF-16 chars, ulen is number of chars */
    size_t byte_len = (size_t)ulen * 2;
    size_t out_len;
    odfs_ucs2be_to_utf8(uname, byte_len, dst, dst_size, &out_len);
    odfs_hfs_fix_name(dst, out_len);
}

/* ------------------------------------------------------------------ */
/* probe — scan for H+ signature                                       */
/* ------------------------------------------------------------------ */

/*
 * A Volume Header carries 'H+' or 'HX', version 4 or 5 (HFSX), and a
 * power-of-two block size of at least 512 bytes.
 */
static int hfsp_valid_vh(const uint8_t *vh)
{
    uint16_t sig = odfs_be16(&vh[0]);
    uint16_t version = odfs_be16(&vh[2]);
    uint32_t block_size = odfs_be32(&vh[40]);

    if ((sig != HFSPLUS_SIG && sig != HFSX_SIG) ||
        (version != 4 && version != 5))
        return 0;
    return block_size >= 512 && block_size <= 65536 &&
           (block_size & (block_size - 1)) == 0;
}

static int hfsp_check_part(odfs_cache_t *cache, uint64_t part_byte, void *ctx)
{
    const uint8_t *vh = odfs_hfs_read_block(cache, part_byte + HFSPLUS_VH_OFFSET);

    if (!vh)
        return 0;

    /*
     * An HFS wrapper: an HFS volume whose MDB points at an HFS+ volume
     * embedded in its allocation blocks (drEmbedExtent).
     */
    if (odfs_be16(vh) == HFS_MDB_SIG &&
        odfs_be16(&vh[HFS_MDB_EMBEDSIG]) == HFSPLUS_SIG) {
        part_byte += (uint64_t)odfs_be16(&vh[HFS_MDB_ALBLST]) * 512 +
                     (uint64_t)odfs_be16(&vh[HFS_MDB_EMBEDEXT]) *
                     odfs_be32(&vh[HFS_MDB_ALBLKSIZ]);
        vh = odfs_hfs_read_block(cache, part_byte + HFSPLUS_VH_OFFSET);
        if (!vh)
            return 0;
    }

    if (!hfsp_valid_vh(vh))
        return 0;
    *(uint64_t *)ctx = part_byte + HFSPLUS_VH_OFFSET;
    return 1;
}

static odfs_err_t hfsp_find_vh(odfs_cache_t *cache,
                                 uint32_t session_start,
                                 uint64_t *vh_offset_out)
{
    /*
     * Try common locations for the Volume Header:
     * 1. Byte 1024 from image start (bare or HFS-wrapped HFS+ volume)
     * 2. An Apple_HFS or Apple_HFSX partition in an Apple Partition Map
     * 3. Scan 512-byte boundaries in first 256K for 'H+' or 'HX'
     *    (handles GPT and other partitioned images)
     */
    const uint8_t *sector;

    if (hfsp_check_part(cache, (uint64_t)session_start * 2048, vh_offset_out) ||
        odfs_hfs_scan_apm(cache, session_start, hfsp_check_part, vh_offset_out))
        return ODFS_OK;

    /* scan first 256K for the signature */
    for (uint32_t lba = session_start; lba < session_start + 128; lba++) {
        if (odfs_cache_read(cache, lba, &sector) != ODFS_OK)
            continue;
        for (uint32_t off = 0; off < 2048U; off += 512U) {
            /* VH is at this offset; volume start is 1024 before it */
            uint64_t vh_byte = (uint64_t)lba * 2048U + off;

            if (vh_byte >= HFSPLUS_VH_OFFSET && hfsp_valid_vh(&sector[off])) {
                *vh_offset_out = vh_byte;
                return ODFS_OK;
            }
        }
    }

    return ODFS_ERR_BAD_FORMAT;
}

static odfs_err_t hfsp_probe(odfs_cache_t *cache,
                               odfs_log_state_t *log,
                               uint32_t session_start)
{
    uint64_t vh_offset;
    odfs_err_t err = hfsp_find_vh(cache, session_start, &vh_offset);
    if (err == ODFS_OK)
        ODFS_INFO(log, ODFS_SUB_HFSPLUS,
                   "HFS+ Volume Header at byte offset %" PRIu64, vh_offset);
    return err;
}

/* ------------------------------------------------------------------ */
/* catalog records                                                     */
/* ------------------------------------------------------------------ */

/*
 * Files the system keeps in the root folder: the journal and the
 * directory hard link store. They are normally flagged invisible as
 * well. The file hard link store, "\0\0\0\0HFS+ Private Data", has
 * no printable name and is skipped as an empty name.
 */
static const char *const hfsp_root_private[] = {
    ".journal",
    ".journal_info_block",
    ".HFS+ Private Directory Data\r",
};

static int hfsp_name_is(const uint8_t *uname, uint16_t ulen, const char *s)
{
    for (uint16_t i = 0; i < ulen; i++, s++) {
        if (*s == '\0' || uname[i * 2] != 0 || uname[i * 2 + 1] != (uint8_t)*s)
            return 0;
    }
    return *s == '\0';
}

static int hfsp_parse_entry(const hfs_volume_t *vol, const odfs_node_t *dir,
                            const uint8_t *key, size_t key_len,
                            const uint8_t *data, size_t data_len,
                            odfs_node_t *fnode)
{
    uint16_t key_namelen;
    uint16_t rec_type;

    if (key_len < 8 || data_len < 2)
        return 0;

    rec_type = odfs_be16(data);
    if (rec_type == HFS_CAT_DIR) {
        if (data_len < 24)
            return 0;
    } else if (rec_type == HFS_CAT_FILE) {
        if (data_len < 88)
            return 0;
    } else {
        return 0;
    }

    key_namelen = odfs_be16(&key[6]);
    if (key_namelen == 0 || key_namelen > (key_len - 8) / 2)
        return 0;

    /*
     * Show what the Finder shows, but keep dotfiles: AmigaOS keeps its
     * icons in .info files and window layouts in .backdrop. Hide
     * Finder-invisible entries (finderFlags in userInfo) and the
     * system files of the root folder.
     */
    if (data_len >= 58 && (odfs_be16(&data[56]) & HFS_FINDER_INVISIBLE))
        return 0;
    if (dir->extent.lba == HFS_CNID_ROOT_DIR) {
        for (size_t i = 0; i < sizeof(hfsp_root_private) /
                                sizeof(hfsp_root_private[0]); i++) {
            if (hfsp_name_is(&key[8], key_namelen, hfsp_root_private[i]))
                return 0;
        }
    }

    memset(fnode, 0, sizeof(*fnode));
    fnode->parent_id = dir->id;
    fnode->backend = ODFS_BACKEND_HFSPLUS;

    hfsp_decode_name(&key[8], key_namelen, fnode->name, sizeof(fnode->name));

    if (fnode->name[0] == '\0')
        return 0;

    /* folderID or fileID */
    fnode->id = odfs_be32(&data[8]);
    if (rec_type == HFS_CAT_DIR) {
        fnode->kind = ODFS_NODE_DIR;
        fnode->extent.lba = fnode->id;
    } else {
        fnode->kind = ODFS_NODE_FILE;
        if (data_len >= 168) {
            /* data fork: logicalSize(8) clumpSize(4) totalBlocks(4)
               extents[8] at record offset 88 */
            fnode->size = odfs_be64(&data[88]);
            fnode->extent.lba = odfs_be32(&data[104]);
            fnode->extent.length =
                odfs_hfs_extent_bytes(vol, odfs_be32(&data[108]));
        }
    }
    odfs_timestamp_from_mac_time(odfs_be32(&data[16]), &fnode->mtime);
    fnode->ctime = fnode->mtime;
    return 1;
}

/* ------------------------------------------------------------------ */
/* mount                                                               */
/* ------------------------------------------------------------------ */

/* volume name from the root folder's thread record */
static odfs_err_t hfsp_root_thread_cb(const uint8_t *key, size_t key_len,
                                      const uint8_t *data, size_t data_len,
                                      void *cb_ctx)
{
    hfs_volume_t *vol = cb_ctx;
    uint16_t tnlen;

    (void)key;
    (void)key_len;

    /* thread record: type(2) reserved(2) parentID(4) namelen(2) name(...) */
    if (data_len < 10 || odfs_be16(data) != HFS_CAT_DTHREAD)
        return ODFS_OK;

    tnlen = odfs_be16(&data[8]);
    if (tnlen > 0 && tnlen <= (data_len - 10) / 2)
        hfsp_decode_name(&data[10], tnlen,
                         vol->volume_name, HFSPLUS_VOLNAME_SIZE);
    return ODFS_ERR_EOF;
}

static odfs_err_t hfsp_mount(odfs_cache_t *cache,
                               odfs_log_state_t *log,
                               uint32_t session_start,
                               odfs_node_t *root_out,
                               void **backend_ctx)
{
    hfs_volume_t *vol;
    uint64_t vh_offset;
    odfs_err_t err;

    vol = odfs_calloc(1, sizeof(*vol) + HFSPLUS_VOLNAME_SIZE);
    if (!vol) return ODFS_ERR_NOMEM;
    vol->hfsplus = 1;
    vol->parse_entry = hfsp_parse_entry;

    err = hfsp_find_vh(cache, session_start, &vh_offset);
    if (err != ODFS_OK) { odfs_free(vol); return err; }

    /* volume start is 1024 bytes before VH */
    vol->alloc_base = vh_offset - HFSPLUS_VH_OFFSET;

    /* read Volume Header (512 bytes) */
    uint8_t vh[512];
    {
        uint32_t lba = (uint32_t)(vh_offset / 2048);
        uint32_t off = (uint32_t)(vh_offset % 2048);
        const uint8_t *sector;
        err = odfs_cache_read(cache, lba, &sector);
        if (err != ODFS_OK) { odfs_free(vol); return err; }
        /* VH might span two sectors if misaligned */
        size_t avail = 2048 - off;
        if (avail >= 512) {
            memcpy(vh, sector + off, 512);
        } else {
            memcpy(vh, sector + off, avail);
            err = odfs_cache_read(cache, lba + 1, &sector);
            if (err != ODFS_OK) { odfs_free(vol); return err; }
            memcpy(vh + avail, sector, 512 - avail);
        }
    }

    if (!hfsp_valid_vh(vh)) {
        odfs_free(vol); return ODFS_ERR_BAD_FORMAT;
    }

    vol->block_size   = odfs_be32(&vh[40]);
    vol->total_blocks = odfs_be32(&vh[44]);

    ODFS_INFO(log, ODFS_SUB_HFSPLUS,
               "HFS+ block size: %" PRIu32 ", total: %" PRIu32,
               vol->block_size, vol->total_blocks);

    /* extents overflow and catalog forks at VH offsets 192 and 272
       (80 bytes each): logicalSize(8) clumpSize(4) totalBlocks(4)
       extents[8] */
    for (int i = 0; i < 8; i++) {
        vol->ext.extents[i].start_block = odfs_be32(&vh[192 + 16 + i * 8]);
        vol->ext.extents[i].block_count = odfs_be32(&vh[192 + 20 + i * 8]);
        vol->cat.extents[i].start_block = odfs_be32(&vh[272 + 16 + i * 8]);
        vol->cat.extents[i].block_count = odfs_be32(&vh[272 + 20 + i * 8]);
    }

    /* read catalog B-Tree header node */
    err = odfs_hfs_init_btree(vol, &vol->cat, cache);
    if (err != ODFS_OK) {
        if (err == ODFS_ERR_BAD_FORMAT)
            ODFS_ERROR(log, ODFS_SUB_HFSPLUS, "bad catalog B-tree header");
        odfs_free(vol);
        return err;
    }
    /* only fragmented files need the extents overflow B-tree */
    if (odfs_hfs_init_btree(vol, &vol->ext, cache) != ODFS_OK)
        vol->ext.node_size = 0;

    err = odfs_hfs_alloc_node_buf(vol);
    if (err != ODFS_OK) {
        odfs_free(vol);
        return err;
    }

    ODFS_INFO(log, ODFS_SUB_HFSPLUS,
               "catalog: root %" PRIu32 ", node size %" PRIu32,
               vol->cat.root_node, vol->cat.node_size);

    /* try to get volume name from the catalog (root folder thread) */
    (void)odfs_hfs_walk_catalog(vol, cache, HFS_CNID_ROOT_DIR,
                                hfsp_root_thread_cb, vol);
    if (vol->volume_name[0] == '\0')
        memcpy(vol->volume_name, "HFS+", 5);

    ODFS_INFO(log, ODFS_SUB_HFSPLUS,
               "volume: \"%s\"", vol->volume_name);

    /* build root node */
    memset(root_out, 0, sizeof(*root_out));
    root_out->id = 0;
    root_out->parent_id = 0;
    root_out->backend = ODFS_BACKEND_HFSPLUS;
    root_out->kind = ODFS_NODE_DIR;
    root_out->name[0] = '/';
    root_out->name[1] = '\0';
    root_out->extent.lba = HFS_CNID_ROOT_DIR;
    root_out->extent.length = 0;

    odfs_timestamp_from_mac_time(odfs_be32(&vh[20]),
                                 &root_out->mtime);
    root_out->ctime = root_out->mtime;
    vol->root = *root_out;

    *backend_ctx = vol;
    return ODFS_OK;
}

/* ------------------------------------------------------------------ */
/* backend ops                                                         */
/* ------------------------------------------------------------------ */

const odfs_backend_ops_t hfsplus_backend_ops = {
    .name            = "hfsplus",
    .backend_type    = ODFS_BACKEND_HFSPLUS,
    .probe           = hfsp_probe,
    .mount           = hfsp_mount,
    .unmount         = odfs_hfs_unmount,
    .readdir         = odfs_hfs_readdir,
    .read            = odfs_hfs_read,
    .lookup          = odfs_hfs_lookup,
    .resolve_parent  = odfs_hfs_resolve_parent,
    .get_volume_name = odfs_hfs_get_volume_name,
    .get_volume_size = odfs_hfs_get_volume_size,
};
