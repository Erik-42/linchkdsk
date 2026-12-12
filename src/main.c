/*
 * linchkdsk - NTFS filesystem repair tool (Windows chkdsk compatible)
 * 
 * Port of Windows chkdsk algorithms from untfs.dll reverse engineering
 * Hybrid approach: ntfs3 kernel ioctls (read) + libntfs-3g (read/write repair)
 */

#include "linchkdsk.h"
#include "compat.h"
#include <getopt.h>
#include <locale.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>

/* Global context for signal handling */
static linchkdsk_ctx_t *g_ctx = NULL;

/* Signal handler for clean shutdown */
static void sig_handler(int sig)
{
    if (g_ctx) {
        linchkdsk_error(g_ctx, "Interrupted by signal %d", sig);
        linchkdsk_close_volume(g_ctx);
    }
    exit(128 + sig);
}

/* ============================================================
 * --raw-info: exercise the libntfs-independent reader.
 * ============================================================ */
static int orphan_test_cmd(const char *device, const char *path)
{
    linchkdsk_ctx_t *ctx = linchkdsk_ctx_create(device, CHKDSK_LEVEL_FIX);
    if (!ctx) return 4;
    ctx->device_fd = open(device, O_RDWR);
    if (ctx->device_fd < 0) { perror("open"); linchkdsk_ctx_destroy(ctx); return 4; }
    if (linchkdsk_read_bpb(ctx) != 0 || linchkdsk_open_volume(ctx) != 0) {
        linchkdsk_error(ctx, "cannot open volume");
        linchkdsk_ctx_destroy(ctx);
        return 4;
    }
    int rc = orphan_test_unlink(ctx, path);
    linchkdsk_close_volume(ctx);
    linchkdsk_ctx_destroy(ctx);
    return rc == 0 ? 0 : 4;
}

static int remove_sii_cmd(const char *device, uint32_t sid)
{
    linchkdsk_ctx_t *ctx = linchkdsk_ctx_create(device, CHKDSK_LEVEL_FIX);
    if (!ctx) return 4;
    if (linchkdsk_open_volume(ctx) != 0 || linchkdsk_read_bpb(ctx) != 0) {
        linchkdsk_ctx_destroy(ctx); return 4;
    }
    int rc = 4;
    ntfschar namebuf[8];
    ntfs_inode *sni = ntfs_inode_open(ctx->vol, MFT_RECORD_SECURE);
    if (sni) {
        ntfs_index_context *icx = ntfs_index_ctx_get(
            sni, NTFS_NAME_CONV("$SII", namebuf), 4);
        uint8_t key[4];
        *(uint32_t *)key = cpu_to_le32(sid);
        if (icx) ntfs_index_ctx_put(icx);
        icx = NULL;
        errno = 0;
        int rr = ntfs_index_remove(sni, sni, key, 4);
        fprintf(stderr, "remove-sii id=%u rc=%d errno=%d\n", sid, rr, errno);
        if (rr == 0)
            rc = 0;
        ntfs_inode_close(sni);
    }
    linchkdsk_close_volume(ctx);
    linchkdsk_ctx_destroy(ctx);
    return rc;
}

static int rebuild_index_cmd(const char *device, uint64_t dir_frs)
{
    linchkdsk_ctx_t *ctx = linchkdsk_ctx_create(device, CHKDSK_LEVEL_FIX);
    if (!ctx) return 4;
    if (linchkdsk_open_volume(ctx) != 0 || linchkdsk_read_bpb(ctx) != 0) {
        linchkdsk_ctx_destroy(ctx); return 4;
    }
    int rc = 4;
    if (raw_init(ctx) == 0 && mft_walk(ctx, NULL, NULL) == 0 &&
        index_rebuild_full(ctx, mft_ref_pack(dir_frs, 0)) == 0)
        rc = 0;
    linchkdsk_close_volume(ctx);
    linchkdsk_ctx_destroy(ctx);
    return rc;
}

static int reindex_cmd(const char *device, uint64_t dir_frs)
{
    linchkdsk_ctx_t *ctx = linchkdsk_ctx_create(device, CHKDSK_LEVEL_FIX);
    if (!ctx) return 4;
    if (linchkdsk_open_volume(ctx) != 0 || linchkdsk_read_bpb(ctx) != 0) {
        linchkdsk_ctx_destroy(ctx);
        return 4;
    }
    int rc = 4;
    if (raw_init(ctx) == 0 && mft_walk(ctx, NULL, NULL) == 0 &&
        refset_init(ctx, ctx->mft_ctx->size) == 0) {
        if (index_rebuild(ctx, mft_ref_pack(dir_frs, 0)) == 0)
            rc = 0;
    }
    linchkdsk_close_volume(ctx);
    linchkdsk_ctx_destroy(ctx);
    return rc;
}

static int relocate_cmd(const char *device, uint64_t lcn)
{
    linchkdsk_ctx_t *ctx = linchkdsk_ctx_create(device, CHKDSK_LEVEL_FIX);
    if (!ctx) return 4;
    if (linchkdsk_open_volume(ctx) != 0 || linchkdsk_read_bpb(ctx) != 0) {
        linchkdsk_error(ctx, "cannot open volume");
        linchkdsk_ctx_destroy(ctx);
        return 4;
    }
    int rc = 4;
    if (raw_init(ctx) == 0 && bitmap_load_volume(ctx) == 0) {
        if (badclus_relocate(ctx, lcn) == 0) {
            bitmap_write_volume(ctx);
            rc = 0;
        }
    }
    linchkdsk_close_volume(ctx);
    linchkdsk_ctx_destroy(ctx);
    return rc;
}

static int raw_info_cmd(const char *device)
{
    linchkdsk_ctx_t *ctx = linchkdsk_ctx_create(device, CHKDSK_LEVEL_READONLY);
    if (!ctx) return 4;
    ctx->verbose = true;

    ctx->device_fd = open(device, O_RDONLY);
    if (ctx->device_fd < 0) {
        perror("open");
        linchkdsk_ctx_destroy(ctx);
        return 4;
    }

    if (linchkdsk_read_bpb(ctx) != 0) {
        linchkdsk_error(ctx, "cannot read NTFS boot sector");
        linchkdsk_ctx_destroy(ctx);
        return 4;
    }

    printf("BPB: sector=%u cluster=%u frs=%u mft_lcn=%lu total_clusters=%lu\n",
           ctx->bytes_per_sector, ctx->bytes_per_cluster, ctx->bytes_per_frs,
           (unsigned long)ctx->mft_lcn, (unsigned long)ctx->total_clusters);

    if (raw_init(ctx) != 0) {
        linchkdsk_error(ctx, "raw driver initialisation failed");
        linchkdsk_ctx_destroy(ctx);
        return 4;
    }

    uint8_t *page = xmalloc(4096);
    if (raw_read_logfile(ctx, 0, page, 4096) == 0) {
        printf("$LogFile page0 magic: %02x %02x %02x %02x\n",
               page[0], page[1], page[2], page[3]);
    } else {
        printf("$LogFile page0: unreadable\n");
    }
    free(page);

    /* Cross-check one MFT record through the raw path. */
    uint8_t *rec = xmalloc(ctx->bytes_per_frs);
    if (raw_read_mft_record(ctx, 5, rec) == 0)
        printf("MFT record 5 magic: %.4s\n", (char *)rec);
    free(rec);

    linchkdsk_ctx_destroy(ctx);
    return 0;
}

/* ============================================================
 * Affichage aide (style chkdsk.exe)
 * ============================================================ */
static void print_usage(const char *prog)
{
    printf(
        "linchkdsk %s - NTFS filesystem check and repair\n"
        "\n"
        "Usage: %s <device> [options]\n"
        "\n"
        "Options:\n"
        "  /f              Fix errors on the disk (standard repair)\n"
        "  /r              Locate bad sectors and recover readable data\n"
        "                  (implies /f)\n"
        "  /x              Force volume dismount first\n"
        "  /scan           Run online scan only (no repairs)\n"
        "  /spotfix        Spot fix - quick targeted repair (NTFS only)\n"
        "  /offlinescan    Run full offline scan (read-only)\n"
        "  /l[:size]       Change log file size (KB), 0 = default\n"
        "  /v              Verbose output\n"
        "  /c              Skip cycle checking on folders\n"
        "  /i              Skip index check (less vigorous)\n"
        "  /b              Re-evaluate bad clusters (implies /r)\n"
        "  --replay        Apply a fully validated \$LogFile redo plan (expert)\n"
        "  /?              Show this help\n"
        "\n"
        "Examples:\n"
        "  %s /dev/sdb1 /f          # Standard repair\n"
        "  %s /dev/sdb1 /r          # Full repair + bad sector scan\n"
        "  %s /dev/sdb1 /scan       # Online scan only\n"
        "  %s /dev/sdb1 /spotfix    # Quick spot fix\n"
        "\n"
        "Exit codes:\n"
        "  0    No errors found\n"
        "  1    Errors found and fixed\n"
        "  2    Errors found but not fixed (read-only)\n"
        "  3    Errors found, could not be fixed\n"
        "  4    Internal error\n"
        "  128+ Interrupted by signal\n",
        "1.0.0", prog, prog, prog, prog, prog
    );
}

/* ============================================================
 * Parsing arguments (style Windows chkdsk.exe)
 * ============================================================ */
static int parse_args(int argc, char *argv[], linchkdsk_ctx_t *ctx)
{
    static struct option long_opts[] = {
        {"fix",       no_argument,       0, 'f'},
        {"repair",    no_argument,       0, 'r'},
        {"dismount",  no_argument,       0, 'x'},
        {"scan",      no_argument,       0, 'S'},
        {"spotfix",   no_argument,       0, 'p'},
        {"offlinescan",no_argument,      0, 'o'},
        {"logsize",   required_argument, 0, 'l'},
        {"verbose",   no_argument,       0, 'v'},
        {"skip-cycles",no_argument,      0, 'c'},
        {"skip-index", no_argument,      0, 'i'},
        {"bad-clusters", no_argument,    0, 'b'},
        {"replay",    no_argument,       0, 'R'},
        {"secure-rebuild", no_argument,  0, 'Q'},
        {"undo",      required_argument, 0, 'U'},
        {"help",      no_argument,       0, 'h'},
        {0, 0, 0, 0}
    };

    int opt;
    int opt_index = 0;
    bool device_set = false;

    while ((opt = getopt_long(argc, argv, "frxSlo:vcibhRQU:", long_opts, &opt_index)) != -1) {
        switch (opt) {
            case 'f':
                if (ctx->fix_level < CHKDSK_LEVEL_FIX)
                    ctx->fix_level = CHKDSK_LEVEL_FIX;
                break;
            case 'r':
                ctx->fix_level = CHKDSK_LEVEL_R_FIX;
                break;
            case 'x':
                ctx->force_dismount = true;
                break;
            case 'S':
                ctx->fix_level = CHKDSK_LEVEL_SCAN;
                break;
            case 'p':
                ctx->fix_level = CHKDSK_LEVEL_VERIFY;  // spotfix = quick verify
                break;
            case 'o':
                ctx->fix_level = CHKDSK_LEVEL_READONLY;
                break;
            case 'l':
                if (optarg) {
                    ctx->logfile_size = strtoull(optarg, NULL, 10) * 1024;  // KB to bytes
                } else {
                    ctx->logfile_size = 0;  // default
                }
                break;
            case 'v':
                ctx->verbose = true;
                break;
            case 'c':
                ctx->skip_cycles_check = true;
                break;
            case 'i':
                ctx->skip_index_check = true;
                break;
            case 'b':
                ctx->bad_clusters_only = true;
                ctx->fix_level = CHKDSK_LEVEL_R_FIX;
                break;
            case 'R':
                ctx->allow_log_replay = true;
                break;
            case 'Q':
                ctx->allow_secure_rebuild = true;
                break;
            case 'U':
                ctx->undo_transactions = (uint32_t)strtoul(optarg, NULL, 0);
                ctx->allow_log_replay = true;
                break;
            case 'h':
            case '?':
                print_usage(argv[0]);
                return -1;
            default:
                return -1;
        }
    }

    /* Device path (first non-option argument) */
    if (optind < argc) {
        free((void *)ctx->device_path);
        ctx->device_path = strdup(argv[optind]);
        device_set = true;
    }

    if (!device_set) {
        fprintf(stderr, "Error: Device path required\n\n");
        print_usage(argv[0]);
        return -1;
    }

    /* Validate fix level combinations */
    if (ctx->fix_level == CHKDSK_LEVEL_R_FIX && ctx->logfile_size > 0) {
        linchkdsk_warning(ctx, "/l:size ignored with /r");
    }

    return 0;
}

/* ============================================================
 * Affichage banner style Windows
 * ============================================================ */
static void print_banner(linchkdsk_ctx_t *ctx)
{
    const char *level_str[] = {
        "READONLY", "FIX", "VERIFY", "SCAN", "R_FIX", "R_VERIFY"
    };

    printf("\n");
    printf("linchkdsk 1.0.0 - NTFS Filesystem Check and Repair\n");
    printf("Based on Windows chkdsk algorithms (untfs.dll reverse engineering)\n");
    printf("\n");
    printf("Device:          %s\n", ctx->device_path);
    printf("Fix level:       %s\n", level_str[ctx->fix_level]);
    if (ctx->force_dismount) printf("Force dismount:  Yes\n");
    if (ctx->verbose)        printf("Verbose:         Yes\n");
    if (ctx->skip_index_check) printf("Skip index:      Yes\n");
    if (ctx->skip_cycles_check) printf("Skip cycles:     Yes\n");
    if (ctx->bad_clusters_only) printf("Bad clusters:    Re-evaluate\n");
    printf("\n");
}

/* ============================================================
 * Normalize Windows-style switches (/f, /r, /x ...) to getopt form,
 * leaving device paths such as /dev/sdb1 untouched.
 * ============================================================ */
static void normalize_args(int argc, char *argv[])
{
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (a[0] != '/' || a[1] == '\0' || strchr(a + 1, '/') != NULL)
            continue; /* device path or non-switch */

        /* /l:size  ->  -l, size */
        if (a[1] == 'l') {
            char *colon = strchr(a, ':');
            if (colon) {
                *colon = '\0';
                a[1] = 'l';
                a[0] = '-';
                a[2] = '\0';
                /* stash size in the same arg? getopt needs separate arg */
                /* convert to: -l<size> as a short option with attached value */
                static char buf[64];
                snprintf(buf, sizeof(buf), "-l%s", colon + 1);
                argv[i] = strdup(buf);
                continue;
            }
        }
        /* /? -> --help */
        if (a[1] == '?' && a[2] == '\0') {
            argv[i] = "--help";
            continue;
        }
        /* /scan -> --scan, /spotfix -> --spotfix, etc. */
        static const char *mapped[][2] = {
            {"/fix", "--fix"},
            {"/repair", "--repair"},
            {"/dismount", "--dismount"},
            {"/scan", "--scan"},
            {"/spotfix", "--spotfix"},
            {"/offlinescan", "--offlinescan"},
            {"/verbose", "--verbose"},
            {"/skip-cycles", "--skip-cycles"},
            {"/skip-index", "--skip-index"},
            {"/bad-clusters", "--bad-clusters"},
            {"/help", "--help"},
        };
        bool done = false;
        for (size_t k = 0; k < sizeof(mapped)/sizeof(mapped[0]); k++) {
            if (strcmp(a, mapped[k][0]) == 0) {
                argv[i] = (char *)mapped[k][1];
                done = true;
                break;
            }
        }
        if (done) continue;

        /* Single-letter switch: /f -> -f */
        if (a[2] == '\0' && strchr("frxSplo:vcib", a[1])) {
            a[0] = '-';
        }
    }
}

/* ============================================================
 * Main
 * ============================================================ */
int main(int argc, char *argv[])
{
    setlocale(LC_ALL, "");
    signal(SIGINT, sig_handler);
    signal(SIGTERM, sig_handler);

    if (argc >= 3 && strcmp(argv[1], "--raw-info") == 0)
        return raw_info_cmd(argv[2]);
    if (argc >= 4 && strcmp(argv[1], "--orphan-test") == 0)
        return orphan_test_cmd(argv[2], argv[3]);
    if (argc >= 4 && strcmp(argv[1], "--remove-sii") == 0)
        return remove_sii_cmd(argv[2], (uint32_t)strtoul(argv[3], NULL, 0));
    if (argc >= 4 && strcmp(argv[1], "--rebuild-index") == 0)
        return rebuild_index_cmd(argv[2], strtoull(argv[3], NULL, 0));
    if (argc >= 4 && strcmp(argv[1], "--reindex") == 0)
        return reindex_cmd(argv[2], strtoull(argv[3], NULL, 0));
    if (argc >= 4 && strcmp(argv[1], "--relocate") == 0)
        return relocate_cmd(argv[2], strtoull(argv[3], NULL, 0));

    normalize_args(argc, argv);

    /* Create context */
    linchkdsk_ctx_t *ctx = linchkdsk_ctx_create(NULL, CHKDSK_LEVEL_READONLY);
    if (!ctx) {
        fprintf(stderr, "Failed to create context\n");
        return 4;
    }
    g_ctx = ctx;

    /* Parse arguments */
    if (parse_args(argc, argv, ctx) != 0) {
        linchkdsk_ctx_destroy(ctx);
        return 4;
    }

    print_banner(ctx);
    time_t started = time(NULL);

    /* Open volume */
    if (linchkdsk_open_volume(ctx) != 0) {
        linchkdsk_error(ctx, "Failed to open volume");
        linchkdsk_ctx_destroy(ctx);
        return 4;
    }

    /* Read BPB */
    if (linchkdsk_read_bpb(ctx) != 0) {
        linchkdsk_error(ctx, "Failed to read BPB - not an NTFS volume?");
        linchkdsk_close_volume(ctx);
        linchkdsk_ctx_destroy(ctx);
        return 4;
    }

    /* Run chkdsk stages */
    int ret = linchkdsk_run(ctx);

    /* Close volume */
    linchkdsk_close_volume(ctx);

    /* Print summary */
    printf("\n");
    printf("=== Summary ===\n");
    printf("Files processed:     %lu\n", ctx->files_processed);
    printf("Files repaired:      %lu\n", ctx->files_repaired);
    printf("Indexes repaired:    %lu\n", ctx->indexes_repaired);
    printf("Bad clusters found:  %lu\n", ctx->bad_clusters_found);
    printf("Bad clusters fixed:  %lu\n", ctx->bad_clusters_recovered);
    printf("Orphans recovered:   %lu\n", ctx->orphans_recovered);
    printf("Clusters freed:      %lu\n", ctx->clusters_freed);
    printf("Errors:              %d\n", ctx->error_count);
    printf("Warnings:            %d\n", ctx->warning_count);
    printf("Elapsed:             %ld s\n", (long)(time(NULL) - started));

    linchkdsk_ctx_destroy(ctx);

    /* Exit codes matching Windows chkdsk */
    if (ret < 0) return 4;      // Internal error
    if (ctx->error_count > 0 && !chkdsk_can_write(ctx)) return 2;
    if (ctx->error_count > 0 && chkdsk_can_write(ctx)) return 1;
    if (ctx->journal_replayed) return 1;   // errors were found and fixed
    return 0;
}