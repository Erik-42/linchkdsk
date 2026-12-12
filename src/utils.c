/*
 * Utilities: logging, progress, error handling
 */

#include "linchkdsk.h"
#include "compat.h"
#include <stdarg.h>
#include <time.h>
#include <pthread.h>

/* Thread-safe logging */
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;

static const char *stage_names[] = {
    "Initializing",
    "Verifying files (MFT)",
    "Verifying indexes",
    "Verifying security descriptors",
    "Verifying file data",
    "Verifying free space",
    "Replaying $LogFile",
    "Recovering orphans"
};

static void log_prefix(linchkdsk_ctx_t *ctx, const char *level)
{
    pthread_mutex_lock(&log_mutex);
    
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char timebuf[32];
    strftime(timebuf, sizeof(timebuf), "%H:%M:%S", tm);
    
    fprintf(ctx->log_file, "[%s] %s: ", timebuf, level);
    
    if (ctx->current_stage < STAGE_ORPHANS + 1) {
        fprintf(ctx->log_file, "[Stage %d: %s] ", 
                ctx->current_stage, stage_names[ctx->current_stage]);
    }
    
    pthread_mutex_unlock(&log_mutex);
}

static void log_suffix(linchkdsk_ctx_t *ctx)
{
    pthread_mutex_lock(&log_mutex);
    fprintf(ctx->log_file, "\n");
    fflush(ctx->log_file);
    pthread_mutex_unlock(&log_mutex);
}

/* ============================================================
 * Logging functions
 * ============================================================ */
void linchkdsk_info(linchkdsk_ctx_t *ctx, const char *fmt, ...)
{
    if (!ctx || (!ctx->verbose && ctx->log_file == stdout)) return;
    
    log_prefix(ctx, "INFO");
    va_list ap;
    va_start(ap, fmt);
    vfprintf(ctx->log_file, fmt, ap);
    va_end(ap);
    log_suffix(ctx);
}

void linchkdsk_warning(linchkdsk_ctx_t *ctx, const char *fmt, ...)
{
    if (!ctx) return;
    ctx->warning_count++;
    
    log_prefix(ctx, "WARN");
    va_list ap;
    va_start(ap, fmt);
    vfprintf(ctx->log_file, fmt, ap);
    va_end(ap);
    log_suffix(ctx);
}

void linchkdsk_error(linchkdsk_ctx_t *ctx, const char *fmt, ...)
{
    if (!ctx) return;
    ctx->error_count++;
    
    log_prefix(ctx, "ERROR");
    va_list ap;
    va_start(ap, fmt);
    vfprintf(ctx->log_file, fmt, ap);
    va_end(ap);
    log_suffix(ctx);
}

void linchkdsk_progress(linchkdsk_ctx_t *ctx, const char *fmt, ...)
{
    if (!ctx) return;
    
    pthread_mutex_lock(&log_mutex);
    
    /* Update progress */
    if (ctx->stage_total > 0) {
        int pct = (int)((ctx->stage_current * 100) / ctx->stage_total);
        fprintf(ctx->log_file, "\r[%d%%] ", pct);
    }
    
    va_list ap;
    va_start(ap, fmt);
    vfprintf(ctx->log_file, fmt, ap);
    va_end(ap);
    
    fflush(ctx->log_file);
    pthread_mutex_unlock(&log_mutex);
}

/* ============================================================
 * Progress tracking helpers
 * ============================================================ */
void linchkdsk_stage_start(linchkdsk_ctx_t *ctx, chkdsk_stage_t stage, uint64_t total)
{
    ctx->current_stage = stage;
    ctx->stage_current = 0;
    ctx->stage_total = total;
    linchkdsk_info(ctx, "Starting: %s (%lu items)", stage_names[stage], total);
}

void linchkdsk_stage_update(linchkdsk_ctx_t *ctx, uint64_t current, const char *fmt, ...)
{
    ctx->stage_current = current;
    
    if (current % 1000 == 0) {
        pthread_mutex_lock(&log_mutex);
        if (ctx->stage_total > 0) {
            int pct = (int)((current * 100) / ctx->stage_total);
            fprintf(ctx->log_file, "\r[%d%%] ", pct);
        }
        if (fmt) {
            va_list ap;
            va_start(ap, fmt);
            vfprintf(ctx->log_file, fmt, ap);
            va_end(ap);
        }
        fflush(ctx->log_file);
        pthread_mutex_unlock(&log_mutex);
    }
}

void linchkdsk_stage_done(linchkdsk_ctx_t *ctx)
{
    pthread_mutex_lock(&log_mutex);
    fprintf(ctx->log_file, "\r[100%%] Done                          \n");
    fflush(ctx->log_file);
    pthread_mutex_unlock(&log_mutex);
    
    linchkdsk_info(ctx, "Completed: %s", stage_names[ctx->current_stage]);
}

/* ============================================================
 * Referenced-MFT-record set (open addressing, linear probing).
 * Keys are stored as num+1 so 0 means "empty".
 * ============================================================ */
static uint64_t refset_hash(uint64_t x)
{
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

int refset_init(linchkdsk_ctx_t *ctx, uint64_t max_items)
{
    size_t size = 1024;
    while (size < max_items * 2 && size < (SIZE_MAX / 2))
        size <<= 1;
    free(ctx->ref_set);
    ctx->ref_set = calloc(size, sizeof(uint64_t));
    if (!ctx->ref_set)
        return -1;
    ctx->ref_set_mask = size - 1;
    ctx->ref_set_count = 0;
    ctx->ref_set_ready = false;
    return 0;
}

void refset_add(linchkdsk_ctx_t *ctx, uint64_t num)
{
    if (!ctx->ref_set)
        return;
    uint64_t key = num + 1;
    size_t i = refset_hash(key) & ctx->ref_set_mask;
    while (ctx->ref_set[i] && ctx->ref_set[i] != key)
        i = (i + 1) & ctx->ref_set_mask;
    if (!ctx->ref_set[i]) {
        ctx->ref_set[i] = key;
        ctx->ref_set_count++;
    }
}

bool refset_contains(linchkdsk_ctx_t *ctx, uint64_t num)
{
    if (!ctx->ref_set)
        return false;
    uint64_t key = num + 1;
    size_t i = refset_hash(key) & ctx->ref_set_mask;
    while (ctx->ref_set[i]) {
        if (ctx->ref_set[i] == key)
            return true;
        i = (i + 1) & ctx->ref_set_mask;
    }
    return false;
}

/* ============================================================
 * MFT reference formatting
 * ============================================================ */
void mft_ref_str(char *buf, size_t size, MFT_REF ref)
{
    snprintf(buf, size, "0x%lx-%x", mft_ref_number(ref), mft_ref_sequence(ref));
}

/* ============================================================
 * Hex dump for debugging
 * ============================================================ */
void hex_dump(linchkdsk_ctx_t *ctx, const void *data, size_t len, uint64_t offset)
{
    if (!ctx->verbose) return;
    
    const uint8_t *p = data;
    char line[80];
    
    for (size_t i = 0; i < len; i += 16) {
        int n = snprintf(line, sizeof(line), "%08lx: ", (unsigned long)(offset + i));
        for (int j = 0; j < 16; j++) {
            if (i + j < len) {
                n += snprintf(line + n, sizeof(line) - n, "%02x ", p[i + j]);
            } else {
                n += snprintf(line + n, sizeof(line) - n, "   ");
            }
        }
        n += snprintf(line + n, sizeof(line) - n, " ");
        for (int j = 0; j < 16; j++) {
            if (i + j < len) {
                char c = p[i + j];
                line[n++] = (c >= 32 && c < 127) ? c : '.';
            }
        }
        line[n] = '\0';
        linchkdsk_info(ctx, "%s", line);
    }
}

/* ============================================================
 * Safe string copy for NTFS unicode names
 * ============================================================ */
char *ntfs_name_to_utf8(const uint16_t *unicode, uint32_t len)
{
    /* Simple conversion - in production use iconv or similar */
    char *utf8 = xmalloc(len * 4 + 1);
    char *p = utf8;
    for (uint32_t i = 0; i < len; i++) {
        uint16_t c = le16_to_cpu(unicode[i]);
        if (c < 0x80) {
            *p++ = (char)c;
        } else if (c < 0x800) {
            *p++ = 0xC0 | (c >> 6);
            *p++ = 0x80 | (c & 0x3F);
        } else {
            *p++ = 0xE0 | (c >> 12);
            *p++ = 0x80 | ((c >> 6) & 0x3F);
            *p++ = 0x80 | (c & 0x3F);
        }
    }
    *p = '\0';
    return utf8;
}