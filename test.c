// Build: gcc -O2 -std=c17 -Wall -Wextra mkfs_minivsfs.c -o mkfs_builder
#define _FILE_OFFSET_BITS 64
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <inttypes.h>
#include <errno.h>
#include <time.h>
#include <assert.h>
#include <getopt.h>
#include <math.h>

#define BS 4096u // block size
#define INODE_SIZE 128u
#define ROOT_INO 1u

uint64_t g_random_seed = 0; // This should be replaced by seed value from the CLI.

// below contains some basic structures you need for your project
void handle_command_line_arguments(int argc, char *argv[]);
// you are free to create more structures as you require

#pragma pack(push, 1)
typedef struct
{
    // CREATE YOUR SUPERBLOCK HERE
    // ADD ALL FIELDS AS PROVIDED BY THE SPECIFICATION
    uint32_t magic;
    uint32_t version;
    uint32_t block_size;
    uint64_t total_blocks;
    uint64_t inode_count;
    uint64_t inode_bitmap_start;
    uint64_t inode_bitmap_blocks;
    uint64_t data_bitmap_start;
    uint64_t data_bitmap_blocks;
    uint64_t inode_table_start;
    uint64_t inode_table_blocks;
    uint64_t data_region_start;
    uint64_t data_region_blocks;
    uint64_t root_inode;
    uint64_t mtime_epoch;
    uint32_t flags;
    // THIS FIELD SHOULD STAY AT THE END
    // ALL OTHER FIELDS SHOULD BE ABOVE THIS
    uint32_t checksum; // crc32(superblock[0..4091])
} superblock_t;
#pragma pack(pop)
_Static_assert(sizeof(superblock_t) == 116, "superblock must fit in one block");

#pragma pack(push, 1)
typedef struct
{
    // CREATE YOUR INODE HERE
    // IF CREATED CORRECTLY, THE STATIC_ASSERT ERROR SHOULD BE GONE
    uint16_t mode;
    uint16_t links;
    uint32_t uid;
    uint32_t gid;
    uint64_t size_bytes;
    uint64_t atime;
    uint64_t mtime;
    uint64_t ctime;
    uint32_t direct[12];
    uint32_t reserved_0;
    uint32_t reserved_1;
    uint32_t reserved_2;
    uint32_t proj_id;
    uint32_t uid16_gid16;
    uint64_t xattr_ptr;
    // THIS FIELD SHOULD STAY AT THE END
    // ALL OTHER FIELDS SHOULD BE ABOVE THIS
    uint64_t inode_crc; // low 4 bytes store crc32 of bytes [0..119]; high 4 bytes 0

} inode_t;
#pragma pack(pop)
_Static_assert(sizeof(inode_t) == INODE_SIZE, "inode size mismatch");

#pragma pack(push, 1)
typedef struct
{
    // CREATE YOUR DIRECTORY ENTRY STRUCTURE HERE
    // IF CREATED CORRECTLY, THE STATIC_ASSERT ERROR SHOULD BE GONE
    uint32_t inode_no;
    uint8_t type;
    uint8_t name[58];
    uint8_t checksum; // XOR of bytes 0..62
} dirent64_t;
#pragma pack(pop)
_Static_assert(sizeof(dirent64_t) == 64, "dirent size mismatch");

// ==========================DO NOT CHANGE THIS PORTION=========================
// These functions are there for your help. You should refer to the specifications to see how you can use them.
// ====================================CRC32====================================
uint32_t CRC32_TAB[256];
void crc32_init(void)
{
    for (uint32_t i = 0; i < 256; i++)
    {
        uint32_t c = i;
        for (int j = 0; j < 8; j++)
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        CRC32_TAB[i] = c;
    }
}
uint32_t crc32(const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++)
        c = CRC32_TAB[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}
// ====================================CRC32====================================

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
static uint32_t superblock_crc_finalize(superblock_t *sb)
{
    sb->checksum = 0;
    uint32_t s = crc32((void *)sb, BS - 4);
    sb->checksum = s;
    return s;
}

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
void inode_crc_finalize(inode_t *ino)
{
    uint8_t tmp[INODE_SIZE];
    memcpy(tmp, ino, INODE_SIZE);
    // zero crc area before computing
    memset(&tmp[120], 0, 8);
    uint32_t c = crc32(tmp, 120);
    ino->inode_crc = (uint64_t)c; // low 4 bytes carry the crc
}

// WARNING: CALL THIS ONLY AFTER ALL OTHER SUPERBLOCK ELEMENTS HAVE BEEN FINALIZED
void dirent_checksum_finalize(dirent64_t *de)
{
    const uint8_t *p = (const uint8_t *)de;
    uint8_t x = 0;
    for (int i = 0; i < 63; i++)
        x ^= p[i]; // covers ino(4) + type(1) + name(58)
    de->checksum = x;
}

char *img_file = NULL;
int size_kib = 0;
int inode_count = 0;
void print_superblock(const superblock_t *sb);

int main(int argc, char *argv[])
{
    superblock_t sb;
    time_t now = time(NULL);
    crc32_init();

    handle_command_line_arguments(argc, argv);

    if ((img_file == NULL) || (size_kib == 0) || (inode_count == 0))
    {
        fprintf(stderr, "Error: Informations aren't passed correctly\n");
        exit(EXIT_FAILURE);
    }

    sb.magic = 0x04D565346;
    sb.version = 1;
    sb.block_size = BS;
    sb.total_blocks = (size_kib * 1024) / BS;
    sb.inode_count = inode_count;
    sb.mtime_epoch = now;

    // Inode bitmap
    sb.inode_bitmap_start = 1; // block 0 = superblock
    sb.inode_bitmap_blocks = (inode_count + (BS * 8) - 1) / (BS * 8);

    // Inode table
    int inodes_per_block = BS / sizeof(inode_t);
    sb.inode_table_blocks = (inode_count + inodes_per_block - 1) / inodes_per_block;
    sb.inode_table_start = sb.inode_bitmap_start + sb.inode_bitmap_blocks;

    // Data bitmap
    sb.data_bitmap_start = sb.inode_table_start + sb.inode_table_blocks;
    sb.data_bitmap_blocks = (sb.total_blocks + (BS * 8) - 1) / (BS * 8);

    // Data region
    sb.data_region_start = sb.data_bitmap_start + sb.data_bitmap_blocks;
    sb.data_region_blocks = sb.total_blocks - sb.data_region_start;

    // Root + flags
    sb.root_inode = ROOT_INO;
    sb.flags = 0;

    // Calculate CRC before writing
    uint8_t sb_block[BS] = {0};
    memcpy(sb_block, &sb, sizeof(sb));
    printf("Before Calculate SB crc\n");
    superblock_crc_finalize((superblock_t *)sb_block);
    printf("After Calculate SB Crc\n");

    // Prepare full 4096-byte block

    FILE *file = fopen(img_file, "wb");
    if (!file)
    {
        fprintf(stderr, "Cannot open file %s\n", img_file);
        exit(EXIT_FAILURE);
    }

    // Write the full block
    size_t written = fwrite(sb_block, 1, BS, file);
    if (written != BS)
    {
        fprintf(stderr, "Failed to write full superblock\n");
        fclose(file);
        exit(EXIT_FAILURE);
    }

    fclose(file);

    print_superblock(&sb);

    return 0;
}

uint64_t get_inode_bitmap_blocks(int inode_count)
{
    return (inode_count + (BS * 8) - 1 / (BS * 8));
}

void handle_command_line_arguments(int argc, char *argv[])
{
    int opt;
    int option_index;
    for (int i = 1; i < argc; i += 2)
    {
        if (strcmp(argv[i], "--image") == 0)
        {
            img_file = argv[i + 1];
        }
        else if (strcmp(argv[i], "--size-kib") == 0)
        {
            size_kib = atoi(argv[i + 1]);
        }
        else if (strcmp(argv[i], "--inodes") == 0)
        {
            inode_count = atoi(argv[i + 1]);
        }
        else
        {
            fprintf(stderr, "Invalid Command Line Options: %s\n", argv[i]);
            exit(EXIT_FAILURE);
        }
    }
    // printf("IMG File: %s\n", img_file);
    // printf("Size-KiB: %d\n", size_kib);
    // printf("Inode Count: %d\n", inode_count);
}

void print_superblock(const superblock_t *sb)
{
    printf("======= SUPERBLOCK DEBUG =======\n");
    printf("Magic:             0x%X\n", sb->magic);
    printf("Version:           %u\n", sb->version);
    printf("Block size:        %u\n", sb->block_size);
    printf("Total blocks:      %lu\n", (unsigned long)sb->total_blocks);
    printf("Inode count:       %lu\n", (unsigned long)sb->inode_count);
    printf("Inode bitmap start:%lu\n", (unsigned long)sb->inode_bitmap_start);
    printf("Inode bitmap blks: %lu\n", (unsigned long)sb->inode_bitmap_blocks);
    printf("Inode table start: %lu\n", (unsigned long)sb->inode_table_start);
    printf("Inode table blks:  %lu\n", (unsigned long)sb->inode_table_blocks);
    printf("Data bitmap start: %lu\n", (unsigned long)sb->data_bitmap_start);
    printf("Data bitmap blks:  %lu\n", (unsigned long)sb->data_bitmap_blocks);
    printf("Data region start: %lu\n", (unsigned long)sb->data_region_start);
    printf("Data region blks:  %lu\n", (unsigned long)sb->data_region_blocks);
    printf("Root inode:        %lu\n", (unsigned long)sb->root_inode);
    printf("Last mtime (epoch):%lu\n", (unsigned long)sb->mtime_epoch);
    printf("Flags:             %u\n", sb->flags);
    printf("Checksum:          0x%X\n", sb->checksum);
    printf("================================\n");
}
