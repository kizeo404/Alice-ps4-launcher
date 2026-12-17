/* native245_seed.h -- first-launch seed importer for a self-sufficient
 * native Wine Blur PKG (task 245).
 *
 * The package carries a read-only, hash-pinned seed under
 *     <app0>/seed245/blur-native/seed.idx
 *     <app0>/seed245/blur-native/objects/<sha256>
 * and reuses the package's own Wine PE runtime (<app0>/win/wine/lib/wine/...)
 * for every prefix module that task243 rebased onto the 01.38 package files,
 * so no second copy of those modules is staged.
 *
 * After the /data grant and before pw_wine_library_load(), the launcher calls
 * n245_seed_import(). On first launch it builds the writable prefix under
 * <data_root>/prefixes/.blur-native.n245-staging, verifies every file by
 * SHA-256 read-back, stamps it complete, renames the directory to
 * <data_root>/prefixes/blur-native, appends the profile name to an existing
 * pure-name profiles.lst, and publishes profiles/blur-native.profile LAST
 * (temp + fsync + rename). Later launches take a cheap fast path (one
 * <8 KiB profile read and one marker read). Existing profiles, catalogs and
 * prefixes are never overwritten; a foreign Blur profile or prefix is a
 * logged refusal that leaves /data untouched and lets the launcher continue.
 *
 * Written in the common subset of C11 and C++17 so the same file compiles
 * into the Orbis title (gnu11) and into the host/Orbis C++ fixtures.
 */
#ifndef NATIVE245_SEED_H
#define NATIVE245_SEED_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define N245_SLUG "alice-native"
#define N245_SEED_DIR "seed245/" N245_SLUG
#define N245_INDEX_HEADER "N245-SEED 1"
#define N245_STAGING_NAME "." N245_SLUG ".n245-staging"
#define N245_OWNER_FILE ".n245-owner"
#define N245_MARKER_FILE ".n245-complete"
#define N245_PART_SUFFIX ".n245part"
#define N245_INDEX_LIMIT (4u << 20)
#define N245_PROFILE_LIMIT 8192u
#define N245_MAX_ENTRIES 8192u
#define N245_PATH_MAX 1024u

typedef enum N245Status {
    N245_IMPORTED = 0,            /* fresh prefix + profile published this launch */
    N245_PRESENT = 1,             /* our marker + identical profile already there */
    N245_PRESENT_EXTERNAL = 2,    /* identical profile, prefix not ours (e.g. task244 push): untouched */
    N245_RESUMED_PUBLISH = 3,     /* prefix completed earlier, profile published now */
    N245_DISABLED = 10,           /* built without N245_SEED_END: importer compiled out */
    N245_NO_SEED = 11,            /* package carries no seed: nothing to do */
    N245_REFUSED_FOREIGN_PROFILE = 20,
    N245_REFUSED_FOREIGN_PREFIX = 21,
    N245_REFUSED_CONFLICT = 22,   /* another profile declares id/prefix blur-native */
    N245_REFUSED_CATALOG = 23,    /* profiles.lst present but not a pure name list */
    N245_REFUSED_STAGING = 24,    /* staging dir owned by another seed or not ours */
    N245_REFUSED_PREFIX_MODIFIED = 25, /* completed prefix no longer matches the seed */
    N245_ERR_SEED = 30,           /* index/object missing, unpinned or hash mismatch */
    N245_ERR_IO = 31,             /* /data write or read-back failure (resumable) */
    N245_ERR_ARGS = 32
} N245Status;

typedef struct N245Result {
    N245Status status;
    unsigned files_total;
    unsigned dirs_total;
    unsigned copied;              /* files written this run */
    unsigned kept;                /* files already correct in staging (resume) */
    unsigned long long bytes_copied;
    char seed_root[N245_PATH_MAX];
    char detail[320];
} N245Result;

/* The pinned seed index END hash compiled into this title, or NULL. */
const char *n245_seed_pinned_end(void);

/* app_roots: candidate package roots, in the launcher's runtime_roots order.
 * data_root: the launcher's library_root after the grant (/data/prospero-win).
 * pinned_end: 64 lowercase hex END hash of seed.idx; NULL means disabled. */
N245Status n245_seed_import(const char *const *app_roots, size_t root_count,
                            const char *data_root, const char *pinned_end,
                            N245Result *result);

const char *n245_status_name(N245Status status);

/* SHA-256 helpers, exported for the fixtures. */
typedef struct N245Sha256 {
    uint32_t h[8];
    uint64_t length;
    unsigned char block[64];
    size_t used;
} N245Sha256;
void n245_sha256_init(N245Sha256 *s);
void n245_sha256_update(N245Sha256 *s, const void *data, size_t size);
void n245_sha256_hex(N245Sha256 *s, char out[65]);

#ifdef N245_TEST_HOOKS
/* Fixture-only fault injection: called before every mutating /data operation
 * (mkdir, file create, write, rename, unlink). Returning nonzero makes that
 * operation fail as if power was lost just before it. */
extern int (*n245_test_fault)(const char *op, const char *path);
/* Nonzero skips fsync so a many-run crash sweep fits the worker's time limit;
 * the fixture keeps real fsync for its fresh-install and resume tests. */
extern int n245_test_skip_fsync;
#endif

#ifdef __cplusplus
}
#endif

#endif
