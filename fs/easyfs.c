#include "easyfs.h"
#include "mm.h"
#include "kprintf.h"
#include "string.h"
#include "atapio.h"

uint8_t fs_disk[TOTAL_BLOCKS * BLOCK_SIZE];

Superblock *fs_sb      = NULL;
uint8_t    *fs_bitmap  = NULL;
RootDir    *fs_rootdir = NULL;

void fs_sync(void) {
    uint32_t sectors = (TOTAL_BLOCKS * BLOCK_SIZE) / 512u;
    for (uint32_t i = 0; i < sectors; i++) {
        uint8_t *slice = fs_disk + (size_t)i * 512u;
        ata_write_sector(i, (uint16_t *)slice);
    }
}

static void fs_sync_block(uint32_t block) {
    for (uint32_t s = 0; s < 8; s++) {
        uint32_t lba = block * 8 + s;
        ata_write_sector(lba, (uint16_t *)(fs_disk + lba * 512u));
    }
}

static void fs_sync_meta(void) {
    fs_sync_block(SUPERBLOCK_BLOCK);
    fs_sync_block(BITMAP_BLOCK);
    fs_sync_block(ROOT_DIR_BLOCK);
}

void fs_init(void) {
    uint32_t sectors = (TOTAL_BLOCKS * BLOCK_SIZE) / 512u;

    for (uint32_t i = 0; i < sectors; i++)
        ata_read_sector(i, (uint16_t *)(fs_disk + i * 512u));

    fs_sb      = (Superblock *)(fs_disk + SUPERBLOCK_BLOCK * BLOCK_SIZE);
    fs_bitmap  = (uint8_t    *)(fs_disk + BITMAP_BLOCK     * BLOCK_SIZE);
    fs_rootdir = (RootDir    *)(fs_disk + ROOT_DIR_BLOCK   * BLOCK_SIZE);

    if (fs_sb->magic == SUPERBLOCK_MAGIC) {
        return;
    }

    for (int i = 0; i < TOTAL_BLOCKS * BLOCK_SIZE; i++)
        fs_disk[i] = 0;

    /* fill in superblock */
    fs_sb->magic           = SUPERBLOCK_MAGIC;
    fs_sb->total_blocks    = TOTAL_BLOCKS;
    fs_sb->block_size      = BLOCK_SIZE;
    fs_sb->num_data_blocks = NUM_DATA_BLOCKS;
    fs_sb->free_block_count= NUM_DATA_BLOCKS;
    fs_sb->bitmap_block    = BITMAP_BLOCK;
    fs_sb->root_dir_block  = ROOT_DIR_BLOCK;
    fs_sb->first_data_block= FIRST_DATA_BLOCK;
    fs_sb->timestamp       = 0;

    fs_sync();
}



void fs_write_block(uint32_t block, const void *buf) {
    if (block >= TOTAL_BLOCKS || !buf) {
        kprintf("easyfs: failed to write block. Invalid block or buffer\n");
        return;
    }

    uint8_t *dst = fs_disk + block * BLOCK_SIZE;
    const uint8_t *src = buf;
    for (int i = 0; i < BLOCK_SIZE; i++)
        dst[i] = src[i];
}

void fs_read_block(uint32_t block, void *buf) {
    uint8_t *src = fs_disk + block * BLOCK_SIZE;
    uint8_t *dst = buf;
    for (int i = 0; i < BLOCK_SIZE; i++)
        dst[i] = src[i];
}


static uint32_t blocks_for(uint32_t size) {
    uint32_t blocks = size / BLOCK_SIZE + (size % BLOCK_SIZE != 0);
    return blocks == 0 ? 1 : blocks;
}


int fs_alloc_run(uint32_t n) {
    uint32_t run = 0;

    for (uint32_t i = 0; i < fs_sb->num_data_blocks; i++) {
        if (fs_block_is_free(i)) {
            run++;
        } else {
           run = 0;
        }

        if (run == n) {
            uint32_t start = (i + 1 - n);
            for (uint32_t j = 0; j < n; j++) fs_mark_block_used(start + j);
            return (int)(fs_sb->first_data_block + start);
        }
    }
    return -1;
}


bool fs_block_is_free(uint32_t block) {
    if (block >= fs_sb->num_data_blocks) return false;
    return (fs_bitmap[block / 8] & (1 << (block % 8))) == 0;
}

bool fs_mark_block_used(uint32_t block) {
    if (block >= fs_sb->num_data_blocks) return false;
    fs_bitmap[block / 8] |= (1 << (block % 8));
    fs_sb->free_block_count--;
    return true;
}

bool fs_mark_block_free(uint32_t block) {
    if (block >= fs_sb->num_data_blocks) return false;
    fs_bitmap[block / 8] &= ~(1 << (block % 8));
    fs_sb->free_block_count++;
    return true;
}

int fs_alloc_block(void) {
    for (uint32_t i = 0; i < fs_sb->num_data_blocks; i++) {
        if (fs_block_is_free(i)) {
            fs_mark_block_used(i);
            return (int)(fs_sb->first_data_block + i);
        }
    }
    return -1;  /* no free blocks */
}



DirEntry *fs_find_file(const char *name) {
    for (int i = 0; i < MAX_DIR_ENTRIES; i++) {
        if (fs_rootdir->entries[i].is_used &&
            strcmp(fs_rootdir->entries[i].name, name) == 0)
            return &fs_rootdir->entries[i];
    }
    return NULL;
}

int fs_create_file(const char *name) {
    if (fs_find_file(name)) {
        kprintf("easyfs: file '%s' already exists\n", name);
        return -1;
    }

    /* find a free directory slot */
    for (int i = 0; i < MAX_DIR_ENTRIES; i++) {
        if (!fs_rootdir->entries[i].is_used) {
            int block = fs_alloc_block();
            if (block < 0) {
                kprintf("easyfs: no free blocks\n");
                return -1;
            }
            /* copy name safely */
            int j;
            for (j = 0; j < MAX_FILENAME_LEN - 1 && name[j]; j++)
                fs_rootdir->entries[i].name[j] = name[j];
            fs_rootdir->entries[i].name[j] = '\0';

            fs_rootdir->entries[i].file_size       = 0;
            fs_rootdir->entries[i].first_data_block = (uint32_t)block;
            fs_rootdir->entries[i].is_used         = 1;
            fs_sync_meta();
            return 0;
        }
    }

    kprintf("easyfs: root directory full\n");
    return -1;
}

int fs_delete_file(const char *name) {
    for (int i = 0; i < MAX_DIR_ENTRIES; i++) {
        if (fs_rootdir->entries[i].is_used &&
            strcmp(fs_rootdir->entries[i].name, name) == 0) {
            uint32_t start = fs_rootdir->entries[i].first_data_block - fs_sb->first_data_block;
            uint32_t blocks = blocks_for(fs_rootdir->entries[i].file_size);
            for (uint32_t j = 0; j < blocks; j++) fs_mark_block_free(start + j);
            fs_rootdir->entries[i].is_used = 0;
            fs_sync_meta();
            return 0;
        }
    }
    kprintf("easyfs: file '%s' not found\n", name);
    return -1;
}

void fs_list_files(void) {
    int found = 0;
    for (int i = 0; i < MAX_DIR_ENTRIES; i++) {
        if (fs_rootdir->entries[i].is_used) {
            kprintf("  %s (%d bytes)\n",
                    fs_rootdir->entries[i].name,
                    fs_rootdir->entries[i].file_size);
            found++;
        }
    }
    if (!found) kprintf("  (empty)\n");
}


int fs_read_file(const char *name, void *buf, uint32_t size) {
    DirEntry *entry = fs_find_file(name);
    if (!entry) return -1;

    uint32_t n = entry->file_size < size ? entry->file_size : size;

    const uint8_t *src = fs_disk + entry->first_data_block * BLOCK_SIZE;
    for (uint32_t i = 0; i < n; i++)
        ((uint8_t*)buf)[i] = src[i];

    return (int)n;
}

int fs_write_file(const char *name, const void *buf, uint32_t size) {
    DirEntry *entry = fs_find_file(name);
    if (!entry) return -1;

    uint32_t have = blocks_for(entry->file_size);
    uint32_t need = blocks_for(size);

    if (need > have) {
        int fresh = fs_alloc_run(need);
        if (fresh < 0) return -1;

        uint32_t start = entry->first_data_block - fs_sb->first_data_block;
        for (uint32_t j = 0; j < have; j++) fs_mark_block_free(start + j);

        entry->first_data_block = (uint32_t)fresh;
    }

    uint32_t blocks_needed = need;
    for (uint32_t i = 0; i < blocks_needed; i++)
        fs_write_block(entry->first_data_block + i,
                       (uint8_t *)buf + i * BLOCK_SIZE);

    entry->file_size = size;
    for (uint32_t i = 0; i < blocks_needed; i++)
        fs_sync_block(entry->first_data_block + i);
    fs_sync_meta();
    return size;
}


int fs_list_to_buf(char *out, int max) {
    int len = 0;
    out[0] = '\0';
    for (int i = 0; i < MAX_DIR_ENTRIES && len < max - 48; i++) {
        DirEntry *e = &fs_rootdir->entries[i];
        if (e->is_used)
            len += ksprintf(out + len, "  %s (%d bytes)\n", e->name, e->file_size);
    }
    return len;
}