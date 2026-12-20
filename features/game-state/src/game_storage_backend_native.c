#include "game_storage_backend.h"

#include "log/nt_log.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define GAME_STORAGE_PATH_MAX 512
/* Retention, not a hard cap: a full set rotates out the oldest copy. A cap that
   refused would leave the slot unwritable for the rest of the install, which
   is a worse outcome than losing the oldest forensic copy. */
#define GAME_STORAGE_QUARANTINE_MAX_FILES 5

#ifndef GAME_STORAGE_APP_ID
#error "GAME_STORAGE_APP_ID must be defined via CMake"
#endif

typedef struct game_storage_native_paths_t {
    char directory[GAME_STORAGE_PATH_MAX];
    char primary[GAME_STORAGE_PATH_MAX];
    char primary_tmp[GAME_STORAGE_PATH_MAX];
    char backup[GAME_STORAGE_PATH_MAX];
    char backup_tmp[GAME_STORAGE_PATH_MAX];
    char quarantine_base[GAME_STORAGE_PATH_MAX];
} game_storage_native_paths_t;

static void set_error(char *error, int error_cap, const char *message) {
    if (error != NULL && error_cap > 0) {
        (void)snprintf(error, (size_t)error_cap, "%s", message);
    }
}

static bool is_safe_segment(const char *value) {
    if (value == NULL || value[0] == '\0') {
        return false;
    }
    for (const char *p = value; *p != '\0'; ++p) {
        const char c = *p;
        const bool safe =
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '_' || c == '-';
        if (!safe) {
            return false;
        }
    }
    return true;
}

static bool is_absolute_path(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }
#ifdef _WIN32
    if (path[0] == '\\' && path[1] == '\\') {
        return true;
    }
    const bool has_drive =
        (path[0] >= 'A' && path[0] <= 'Z') ||
        (path[0] >= 'a' && path[0] <= 'z');
    return has_drive && path[1] == ':' &&
           (path[2] == '/' || path[2] == '\\');
#else
    return path[0] == '/';
#endif
}

/* Set by --save-root. Highest precedence: an explicit launch argument beats a
   compile-time define and an environment variable, because it is the one a
   human typed on purpose. */
static char s_root_override[GAME_STORAGE_PATH_MAX];

bool game_storage_set_root(const char *absolute_path) {
    if (absolute_path == NULL || absolute_path[0] == '\0') {
        s_root_override[0] = '\0';
        return true;
    }
    /* A relative path would be resolved against whatever the working
       directory happens to be, and a wrong root silently means the player's
       real save. Refuse rather than guess. */
    if (!is_absolute_path(absolute_path)) {
        return false;
    }
    return snprintf(s_root_override, sizeof s_root_override, "%s", absolute_path) <
           (int)sizeof s_root_override;
}

static bool resolve_storage_root(
    char *out, size_t out_cap, char *error, int error_cap) {
    const char *override_root = s_root_override[0] ? s_root_override : NULL;
#ifdef GAME_STORAGE_NATIVE_ROOT
    if (override_root == NULL) {
        override_root = GAME_STORAGE_NATIVE_ROOT;
    }
#else
    if (override_root == NULL) {
        override_root = getenv("GAME_STORAGE_ROOT");
    }
#endif
    if (override_root != NULL && is_absolute_path(override_root)) {
        if (snprintf(out, out_cap, "%s", override_root) >= (int)out_cap) {
            set_error(error, error_cap, "native storage root is too long");
            return false;
        }
        return true;
    }

    const char *root = NULL;
#ifdef _WIN32
    root = getenv("LOCALAPPDATA");
    if (root == NULL || !is_absolute_path(root)) {
        static char temp_path[GAME_STORAGE_PATH_MAX];
        const DWORD length = GetTempPathA((DWORD)sizeof temp_path, temp_path);
        if (length == 0 || length >= sizeof temp_path) {
            set_error(error, error_cap, "failed to resolve native storage root");
            return false;
        }
        root = temp_path;
    }
#else
    root = getenv("XDG_STATE_HOME");
    char home_state[GAME_STORAGE_PATH_MAX];
    if (root == NULL || !is_absolute_path(root)) {
        const char *home = getenv("HOME");
        if (home != NULL && is_absolute_path(home)) {
            if (snprintf(home_state, sizeof home_state, "%s/.local/state", home) >=
                (int)sizeof home_state) {
                set_error(error, error_cap, "native storage root is too long");
                return false;
            }
            root = home_state;
        } else {
            root = "/tmp";
        }
    }
#endif
    if (snprintf(out, out_cap, "%s/neotolis/%s/saves", root,
                 GAME_STORAGE_APP_ID) >= (int)out_cap) {
        set_error(error, error_cap, "native storage root is too long");
        return false;
    }
    return true;
}

static bool make_dir_if_needed(const char *path) {
#ifdef _WIN32
    if (_mkdir(path) == 0) {
        return true;
    }
#else
    if (mkdir(path, 0755) == 0) {
        return true;
    }
#endif
    return errno == EEXIST;
}

static bool ensure_parent_dirs(
    const char *path, char *error, int error_cap) {
    char temp[GAME_STORAGE_PATH_MAX];
    if (path == NULL ||
        snprintf(temp, sizeof temp, "%s", path) >= (int)sizeof temp) {
        set_error(error, error_cap, "storage path is too long");
        return false;
    }
    for (char *p = temp; *p != '\0'; ++p) {
        if (*p != '/' && *p != '\\') {
            continue;
        }
        if (p == temp || *(p - 1) == ':') {
            continue;
        }
        const char saved = *p;
        *p = '\0';
        if (!make_dir_if_needed(temp)) {
            if (error != NULL && error_cap > 0) {
                (void)snprintf(
                    error, (size_t)error_cap,
                    "failed to create storage directory: %s", temp);
            }
            return false;
        }
        *p = saved;
    }
    return true;
}

/* `<message> (<channel> N)`. A flag without a reason is not a report, and the
   CHANNEL is part of the reason: on Windows `5` is ERROR_ACCESS_DENIED in one
   namespace and EIO in the other, `32` is ERROR_SHARING_VIOLATION or EPIPE. A
   bare "os error 5" hides which table to look it up in. */
#ifdef _WIN32
#define STORAGE_OS_CHANNEL "win32 error"
#else
#define STORAGE_OS_CHANNEL "errno"
#endif

static void set_error_coded(
    char *error, int error_cap, const char *message, const char *channel, long code) {
    if (error == NULL || error_cap <= 0) {
        return;
    }
    (void)snprintf(error, (size_t)error_cap, "%s (%s %ld)", message, channel, code);
}

static void set_error_os(char *error, int error_cap, const char *message, long code) {
    set_error_coded(error, error_cap, message, STORAGE_OS_CHANNEL, code);
}

static void set_error_crt(char *error, int error_cap, const char *message, long code) {
    set_error_coded(error, error_cap, message, "errno", code);
}

/* Two error channels, because they carry different truths: the Win32 API calls
   (MoveFileEx) report through GetLastError, the C stream calls (fopen, fwrite,
   fclose) through errno. Reading the wrong one prints a stale or unrelated
   code. On POSIX both are errno. */
static long last_os_error(void) {
#ifdef _WIN32
    return (long)GetLastError();
#else
    return (long)errno;
#endif
}

static long last_crt_error(void) {
    return (long)errno;
}

/* On Windows a rename REFUSES rather than waits when another process holds
   either path without FILE_SHARE_DELETE -- an on-access virus scanner opening
   the temp file we just closed is the textbook producer, and it clears itself
   within milliseconds. Measured here: a held DESTINATION yields code 5, a held
   SOURCE 32.

   Whether to wait it out belongs to the CALLER, which is why `may_wait`
   travels from the public entry point down to the rename: game_save_tick runs
   inside the frame and must not wait (its refusal is not a loss -- the state
   stays dirty and the tick retries), while load, new game, recovery,
   quarantine and flush have no frame to lose and would rather wait than let a
   session continue on a primary that was never rewritten. */

#ifdef _WIN32
/* Milliseconds to wait BEFORE each retry, for callers that may wait. The first
   two are 0 on purpose: the window is often sub-millisecond and a yield costs
   nothing. The rest are multiples of the ~15.6ms default timer tick, because
   Sleep(1) does not sleep 1ms -- it sleeps a whole tick, so a 1/2/4/8 ramp is
   four indistinguishable waits pretending to be precision. (The engine raises
   the timer resolution via timeBeginPeriod, but storage is linked into tools
   and tests that never initialise it, so this must not depend on that.)
   ~465ms worst case, all of it at startup where nothing is watching. */
static const DWORD kStorageRetryBackoffMs[] = {0, 0, 15, 30, 60, 120, 240};
#define STORAGE_RETRY_STEPS \
    ((int)(sizeof kStorageRetryBackoffMs / sizeof kStorageRetryBackoffMs[0]))

/* A whitelist with no negative test, deliberately. Every producer of a rename
   failure OUTSIDE {5, 32} is unreachable through the public surface by
   construction: slot names are validated, the temp source is proven to exist by
   the fclose above it, and a quarantine destination is either free or a plain
   file of our own that replace may overwrite. Widening this to `return true`
   therefore changes no observable
   behaviour that a test could catch -- it would only make some novel refusal
   code cost a synchronous caller ~465ms before failing anyway. Do not add a
   synthetic producer to "cover" it; add a test the day a real code shows up. */
static bool refusal_can_clear(DWORD code) {
    return code == ERROR_ACCESS_DENIED || code == ERROR_SHARING_VIOLATION;
}

/* Conditions that produce the SAME codes and never clear, in one probe: a
   directory in the way, or a read-only destination (a save restored by a backup
   tool, or pinned by a cloud-sync client). Waiting those out is a lie dressed
   as robustness. */
static bool destination_refuses_permanently(const char *path) {
    const DWORD attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return false; /* absent: nothing permanent about it */
    }
    return (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY)) != 0;
}
#endif

/* EVERY rename in this file goes through here. Guarding only the replace
   leaves the quarantine rename open to the same refusal, and one door is not a
   fix. */
static bool move_file(
    const char *from, const char *to, bool replace_existing, bool may_wait) {
#ifdef _WIN32
    const DWORD flags =
        MOVEFILE_WRITE_THROUGH | (replace_existing ? MOVEFILE_REPLACE_EXISTING : 0u);
    for (int attempt = 0;; ++attempt) {
        if (MoveFileExA(from, to, flags) != 0) {
            return true;
        }
        const DWORD code = GetLastError();
        if (!may_wait || attempt >= STORAGE_RETRY_STEPS ||
            !refusal_can_clear(code) || destination_refuses_permanently(to)) {
            SetLastError(code); /* the guards clobber it; the caller reports it */
            return false;
        }
        Sleep(kStorageRetryBackoffMs[attempt]);
    }
#else
    /* POSIX rename() is atomic and has no equivalent refusal. It replaces
       unconditionally, which every caller here accepts. */
    (void)replace_existing;
    (void)may_wait;
    return rename(from, to) == 0;
#endif
}

static bool replace_file(const char *temporary, const char *primary, bool may_wait) {
    return move_file(temporary, primary, true, may_wait);
}

static bool sync_parent_directory(const char *path) {
#ifdef _WIN32
    (void)path;
    /* MoveFileEx(...WRITE_THROUGH) is the durable replacement primitive. */
    return true;
#else
    /* The caller reports errno on failure, so the two failures that are not
       syscalls have to set one themselves -- otherwise the message carries a
       stale number from whatever ran last, which is the same disease this
       change exists to cure. */
    char directory[GAME_STORAGE_PATH_MAX];
    if (snprintf(directory, sizeof directory, "%s", path) >=
        (int)sizeof directory) {
        errno = ENAMETOOLONG;
        return false;
    }
    char *separator = strrchr(directory, '/');
    if (separator == NULL || separator == directory) {
        errno = EINVAL;
        return false;
    }
    *separator = '\0';
    const int descriptor = open(directory, O_RDONLY);
    if (descriptor < 0) {
        return false;
    }
    const int result = fsync(descriptor);
    const int fsync_errno = errno;
    (void)close(descriptor); /* must not overwrite fsync's errno */
    if (result != 0) {
        errno = fsync_errno;
        return false;
    }
    return true;
#endif
}

static bool flush_file_to_disk(FILE *file) {
    if (fflush(file) != 0) {
        return false;
    }
#ifdef _WIN32
    return _commit(_fileno(file)) == 0;
#else
    return fsync(fileno(file)) == 0;
#endif
}

static bool path_exists(const char *path) {
#ifdef _WIN32
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat info;
    return stat(path, &info) == 0;
#endif
}

/* Size and modification time of a regular file; false when it is absent or
   not a plain file. mtime is an opaque monotone value, only ever compared. */
static bool regular_file_info(const char *path, uint64_t *size, uint64_t *mtime) {
    uint64_t found_size;
    uint64_t found_mtime;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &data) ||
        (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return false;
    }
    found_size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
    found_mtime = ((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) |
                  data.ftLastWriteTime.dwLowDateTime;
#else
    struct stat info;
    if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
        return false;
    }
    found_size = (uint64_t)info.st_size;
    found_mtime = (uint64_t)info.st_mtime;
#endif
    if (size != NULL) {
        *size = found_size;
    }
    if (mtime != NULL) {
        *mtime = found_mtime;
    }
    return true;
}

/* Whether a rename onto this existing path can succeed at all. Only Windows
   refuses to replace a read-only or directory destination. */
static bool can_be_replaced(const char *path) {
#ifdef _WIN32
    return !destination_refuses_permanently(path);
#else
    (void)path;
    return true;
#endif
}

static bool readable_regular_file_exists(const char *path) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return false;
    }
#else
    struct stat info;
    if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
        return false;
    }
#endif
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return false;
    }
    (void)fclose(file);
    return true;
}

static bool write_file_atomic(
    const char *temporary, const char *primary, const char *text,
    char *error, int error_cap, bool may_wait) {
    if (!ensure_parent_dirs(primary, error, error_cap)) {
        return false;
    }
    /* NOTE: this fopen can in principle be refused by the same held handle that
       refuses the move. It has never been observed -- the three captures were
       all on a rename -- so it is deliberately NOT retried; guessing at
       failures nobody has seen is how the retry above would turn into
       decoration. If it ever fires, the message below names it and carries the
       errno. */
    FILE *file = fopen(temporary, "wb");
    if (file == NULL) {
        set_error_crt(error, error_cap, "failed to open storage temp file for write", last_crt_error());
        return false;
    }
    const size_t length = strlen(text);
    bool ok = fwrite(text, 1, length, file) == length;
    if (ok) {
        ok = flush_file_to_disk(file);
    }
    ok = fclose(file) == 0 && ok;
    if (!ok) {
        /* Capture BEFORE the cleanup: remove() issues its own syscall and
           overwrites both errno and the thread's last-error value, so reading
           the code afterwards can report the cleanup's outcome as the cause. */
        const long code = last_crt_error();
        (void)remove(temporary);
        set_error_crt(error, error_cap, "failed to write storage temp file", code);
        return false;
    }
    if (!replace_file(temporary, primary, may_wait)) {
        const long code = last_os_error(); /* see above: before remove() */
        (void)remove(temporary);
        set_error_os(error, error_cap, "failed to replace storage file", code);
        return false;
    }
    if (!sync_parent_directory(primary)) {
        set_error_os(error, error_cap, "failed to sync storage directory", last_os_error());
        return false;
    }
    return true;
}

static bool read_file_bytes(
    const char *path, char **out, game_storage_read_status_t *status,
    char *error, int error_cap) {
    if (status != NULL) {
        *status = GAME_STORAGE_READ_ERROR;
    }
    errno = 0;
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        if (errno == ENOENT) {
            if (status != NULL) {
                *status = GAME_STORAGE_READ_ABSENT;
            }
            set_error(error, error_cap, "no storage file for slot");
        } else {
            set_error(error, error_cap, "failed to open storage file for read");
        }
        return false;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        (void)fclose(file);
        set_error(error, error_cap, "failed to seek storage file");
        return false;
    }
    const long size = ftell(file);
    if (size < 0 || (unsigned long)size > (unsigned long)GAME_STORAGE_MAX_BYTES) {
        (void)fclose(file);
        set_error(error, error_cap, "storage file is too large");
        return false;
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        (void)fclose(file);
        set_error(error, error_cap, "failed to rewind storage file");
        return false;
    }
    char *data = malloc((size_t)size + 1U);
    if (data == NULL) {
        (void)fclose(file);
        set_error(error, error_cap, "failed to allocate storage buffer");
        return false;
    }
    const size_t bytes_read = fread(data, 1, (size_t)size, file);
    (void)fclose(file);
    if (bytes_read != (size_t)size) {
        free(data);
        set_error(error, error_cap, "failed to read storage file");
        return false;
    }
    if (memchr(data, '\0', bytes_read) != NULL) {
        free(data);
        set_error(error, error_cap, "stored document contains an embedded NUL");
        return false;
    }
    data[size] = '\0';
    *out = data;
    if (status != NULL) {
        *status = GAME_STORAGE_READ_OK;
    }
    return true;
}

static bool resolve_native_paths(
    const char *slot, game_storage_native_paths_t *paths,
    char *error, int error_cap) {
    if (!is_safe_segment(slot)) {
        set_error(error, error_cap, "storage slot must be a simple name");
        return false;
    }
    if (!is_safe_segment(GAME_STORAGE_APP_ID)) {
        set_error(error, error_cap, "GAME_STORAGE_APP_ID must be a simple name");
        return false;
    }
    char root[GAME_STORAGE_PATH_MAX];
    if (!resolve_storage_root(root, sizeof root, error, error_cap) ||
        snprintf(paths->directory, sizeof paths->directory, "%s", root) >=
            (int)sizeof paths->directory ||
        snprintf(paths->primary, sizeof paths->primary,
                 "%s/%s.json", paths->directory, slot) >=
            (int)sizeof paths->primary ||
        snprintf(paths->primary_tmp, sizeof paths->primary_tmp,
                 "%s.tmp", paths->primary) >= (int)sizeof paths->primary_tmp ||
        snprintf(paths->backup, sizeof paths->backup,
                 "%s/%s.bak", paths->directory, slot) >=
            (int)sizeof paths->backup ||
        snprintf(paths->backup_tmp, sizeof paths->backup_tmp,
                 "%s.tmp", paths->backup) >= (int)sizeof paths->backup_tmp ||
        snprintf(paths->quarantine_base, sizeof paths->quarantine_base,
                 "%s/%s.corrupt", paths->directory, slot) >=
            (int)sizeof paths->quarantine_base) {
        set_error(error, error_cap, "resolved storage path is too long");
        return false;
    }
    return true;
}

/* Picks a free quarantine name, or the oldest occupied one when the set is
   full. The caller must be prepared to overwrite: the path may exist. */
static bool resolve_quarantine_path(
    const game_storage_native_paths_t *paths, char *out, size_t out_cap,
    char *error, int error_cap) {
    char candidate[GAME_STORAGE_PATH_MAX];
    uint64_t oldest_mtime = 0;
    bool have_oldest = false;
    for (int attempt = 0; attempt < GAME_STORAGE_QUARANTINE_MAX_FILES; ++attempt) {
        const int written =
            attempt == 0
                ? snprintf(
                      candidate, sizeof candidate, "%s", paths->quarantine_base)
                : snprintf(
                      candidate, sizeof candidate, "%s-%d", paths->quarantine_base, attempt);
        if (written < 0 || written >= (int)sizeof candidate ||
            written >= (int)out_cap) {
            set_error(error, error_cap, "resolved quarantine path is too long");
            return false;
        }
        uint64_t size = 0;
        uint64_t mtime = 0;
        if (!path_exists(candidate)) {
            (void)snprintf(out, out_cap, "%s", candidate);
            return true;
        }
        /* A directory, an unreadable entry or a read-only file under a
           quarantine name is skipped, never evicted: rotation only ever
           overwrites our own copies, and only where the rename can land. */
        if (regular_file_info(candidate, &size, &mtime) && can_be_replaced(candidate) &&
            (!have_oldest || mtime < oldest_mtime)) {
            oldest_mtime = mtime;
            have_oldest = true;
            (void)snprintf(out, out_cap, "%s", candidate);
        }
    }
    if (have_oldest) {
        return true;
    }
    set_error(
        error, error_cap, "no quarantine name for this slot can be reused");
    return false;
}

static bool quarantine_unreadable_copy(const char *slot) {
    game_storage_native_paths_t paths;
    if (!resolve_native_paths(slot, &paths, NULL, 0)) {
        return false;
    }
    FILE *source = fopen(paths.primary, "rb");
    if (source == NULL) {
        return false;
    }
    char quarantine_path[GAME_STORAGE_PATH_MAX];
    if (!resolve_quarantine_path(
            &paths, quarantine_path, sizeof quarantine_path, NULL, 0)) {
        (void)fclose(source);
        return false;
    }
    FILE *destination = fopen(quarantine_path, "wb");
    if (destination == NULL) {
        (void)fclose(source);
        return false;
    }
    char buffer[8192];
    bool failed = false;
    size_t count;
    while ((count = fread(buffer, 1, sizeof buffer, source)) > 0) {
        if (fwrite(buffer, 1, count, destination) != count) {
            failed = true;
            break;
        }
    }
    const bool source_ok = ferror(source) == 0;
    (void)fclose(source);
    const bool destination_stream_ok =
        ferror(destination) == 0 && flush_file_to_disk(destination);
    const bool destination_closed = fclose(destination) == 0;
    const bool destination_ok =
        destination_stream_ok && destination_closed;
    if (failed || !source_ok || !destination_ok) {
        (void)remove(quarantine_path);
        return false;
    }
    if (!sync_parent_directory(quarantine_path)) {
        (void)remove(quarantine_path);
        return false;
    }
    return true;
}

bool game_storage_backend_write(
    const char *slot, const char *text, char *error, int error_cap, bool may_wait) {
    if (text == NULL || strlen(text) > (size_t)GAME_STORAGE_MAX_BYTES) {
        set_error(error, error_cap, "storage text is too large");
        return false;
    }
    game_storage_native_paths_t paths;
    return resolve_native_paths(slot, &paths, error, error_cap) &&
           write_file_atomic(
               paths.primary_tmp, paths.primary, text, error, error_cap, may_wait);
}

bool game_storage_backend_read(
    const char *slot, char **out, game_storage_read_status_t *status,
    char *error, int error_cap) {
    game_storage_native_paths_t paths;
    if (!resolve_native_paths(slot, &paths, error, error_cap)) {
        return false;
    }
    game_storage_read_status_t read_status = GAME_STORAGE_READ_ERROR;
    const bool ok = read_file_bytes(
        paths.primary, out, &read_status, error, error_cap);
    if (!ok && read_status == GAME_STORAGE_READ_ERROR) {
        const bool copied = quarantine_unreadable_copy(slot);
        read_status = copied
            ? GAME_STORAGE_READ_ERROR
            : GAME_STORAGE_READ_ERROR_PRESERVED;
        nt_log_warn(
            copied
                ? "game_storage: read slot '%s' failed (%s); quarantine copy verified"
                : "game_storage: read slot '%s' failed (%s); primary preserved, quarantine unavailable",
            slot, error != NULL ? error : "");
    }
    if (status != NULL) {
        *status = read_status;
    }
    return ok;
}

bool game_storage_backend_exists(const char *slot) {
    game_storage_native_paths_t paths;
    return resolve_native_paths(slot, &paths, NULL, 0) &&
           readable_regular_file_exists(paths.primary);
}

bool game_storage_backend_read_head(const char *slot, char *out, int cap) {
    game_storage_native_paths_t paths;
    if (!resolve_native_paths(slot, &paths, NULL, 0)) {
        return false;
    }
    FILE *file = fopen(paths.primary, "rb");
    if (file == NULL) {
        return false;
    }
    const size_t n = fread(out, 1, (size_t)cap - 1U, file);
    const bool ok = ferror(file) == 0;
    (void)fclose(file);
    out[n] = '\0';
    return ok;
}

bool game_storage_backend_write_backup(
    const char *slot, char *error, int error_cap) {
    game_storage_native_paths_t paths;
    if (!resolve_native_paths(slot, &paths, error, error_cap)) {
        return false;
    }
    if (!readable_regular_file_exists(paths.primary)) {
        return true;
    }
    char *data = NULL;
    if (!read_file_bytes(paths.primary, &data, NULL, error, error_cap)) {
        return false;
    }
    /* .bak is written once per session, right after a successful load -- a
       synchronous moment with no frame to lose, so it may wait. */
    const bool ok = write_file_atomic(
        paths.backup_tmp, paths.backup, data, error, error_cap, true);
    free(data);
    return ok;
}

bool game_storage_backend_read_backup(
    const char *slot, char **out, char *error, int error_cap) {
    game_storage_native_paths_t paths;
    return resolve_native_paths(slot, &paths, error, error_cap) &&
           read_file_bytes(paths.backup, out, NULL, error, error_cap);
}

static bool resolve_premigration_paths(
    const char *slot, game_storage_premigration_t kind,
    char *path, char *tmp, size_t cap, char *error, int error_cap) {
    game_storage_native_paths_t paths;
    if (!resolve_native_paths(slot, &paths, error, error_cap)) {
        return false;
    }
    const char *suffix = game_storage_premigration_suffix(kind);
    if (snprintf(path, cap, "%s/%s%s", paths.directory, slot, suffix) >= (int)cap ||
        snprintf(tmp, cap, "%s.tmp", path) >= (int)cap) {
        set_error(error, error_cap, "resolved storage path is too long");
        return false;
    }
    return true;
}

/* Written from the load path only, which has no frame to lose, so it may wait. */
bool game_storage_backend_write_premigration(
    const char *slot, game_storage_premigration_t kind, const char *text, char *error, int error_cap) {
    char path[GAME_STORAGE_PATH_MAX];
    char tmp[GAME_STORAGE_PATH_MAX];
    return resolve_premigration_paths(slot, kind, path, tmp, sizeof path, error, error_cap) &&
           write_file_atomic(tmp, path, text, error, error_cap, true);
}

bool game_storage_backend_read_premigration(
    const char *slot, game_storage_premigration_t kind, char **out, char *error, int error_cap) {
    char path[GAME_STORAGE_PATH_MAX];
    char tmp[GAME_STORAGE_PATH_MAX];
    return resolve_premigration_paths(slot, kind, path, tmp, sizeof path, error, error_cap) &&
           read_file_bytes(path, out, NULL, error, error_cap);
}

bool game_storage_backend_premigration_exists(const char *slot, game_storage_premigration_t kind) {
    char path[GAME_STORAGE_PATH_MAX];
    char tmp[GAME_STORAGE_PATH_MAX];
    return resolve_premigration_paths(slot, kind, path, tmp, sizeof path, NULL, 0) &&
           path_exists(path);
}

bool game_storage_backend_remove_premigration(
    const char *slot, game_storage_premigration_t kind, char *error, int error_cap) {
    char path[GAME_STORAGE_PATH_MAX];
    char tmp[GAME_STORAGE_PATH_MAX];
    if (!resolve_premigration_paths(slot, kind, path, tmp, sizeof path, error, error_cap)) {
        return false;
    }
    if (!path_exists(path) || remove(path) == 0) {
        return true;
    }
    set_error_crt(error, error_cap, "failed to remove pre-migration copy", last_crt_error());
    return false;
}

bool game_storage_backend_quarantine(
    const char *slot, char *error, int error_cap) {
    game_storage_native_paths_t paths;
    if (!resolve_native_paths(slot, &paths, error, error_cap)) {
        return false;
    }
    if (!readable_regular_file_exists(paths.primary)) {
        set_error(error, error_cap, "no primary to quarantine");
        return false;
    }
    uint64_t primary_size = 0;
    if (regular_file_info(paths.primary, &primary_size, NULL) && primary_size == 0 &&
        remove(paths.primary) == 0) {
        /* Our own write never leaves zero bytes (temp + rename), so an empty
           primary came from outside. It holds nothing to inspect and does
           not earn a retention slot. A refused remove (read-only attribute)
           falls through to the rename, which does not need write access. */
        if (!sync_parent_directory(paths.primary)) {
            set_error_os(error, error_cap, "failed to sync storage directory", last_os_error());
            return false;
        }
        return true;
    }
    char quarantine_path[GAME_STORAGE_PATH_MAX];
    if (!resolve_quarantine_path(
            &paths, quarantine_path, sizeof quarantine_path,
            error, error_cap)) {
        return false;
    }
    /* Quarantine happens during load, never in a frame: it may wait. The
       destination may be the oldest retained copy, hence replace. */
    if (!move_file(paths.primary, quarantine_path, true, true)) {
        set_error_os(error, error_cap, "failed to quarantine storage file", last_os_error());
        return false;
    }
    if (!sync_parent_directory(paths.primary)) {
        set_error_os(error, error_cap, "failed to sync storage directory", last_os_error());
        return false;
    }
    return true;
}

bool game_storage_backend_probe(char *error, int error_cap) {
    (void)error;
    (void)error_cap;
    return true;
}

/* A directory entry names a slot only as "<slot>.json"; anything else in the
   folder (side copies, temp files) is not one. */
static void visit_entry(
    const char *file_name, const char *prefix,
    bool (*visit)(const char *slot, void *user), void *user, bool *keep_going) {
    const size_t length = strlen(file_name);
    const size_t prefix_length = strlen(prefix);
    char slot[GAME_STORAGE_PATH_MAX];
    if (length <= 5U || length - 5U >= sizeof slot ||
        strcmp(file_name + length - 5U, ".json") != 0 ||
        strncmp(file_name, prefix, prefix_length) != 0) {
        return;
    }
    memcpy(slot, file_name, length - 5U);
    slot[length - 5U] = '\0';
    if (is_safe_segment(slot)) {
        *keep_going = visit(slot, user);
    }
}

bool game_storage_backend_list(
    const char *prefix, bool (*visit)(const char *slot, void *user), void *user) {
    char root[GAME_STORAGE_PATH_MAX];
    if (!resolve_storage_root(root, sizeof root, NULL, 0)) {
        return false;
    }
    bool keep_going = true;
#ifdef _WIN32
    char pattern[GAME_STORAGE_PATH_MAX];
    if (snprintf(pattern, sizeof pattern, "%s/*", root) >= (int)sizeof pattern) {
        return false;
    }
    WIN32_FIND_DATAA entry;
    HANDLE find = FindFirstFileA(pattern, &entry);
    if (find == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
    }
    do {
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            visit_entry(entry.cFileName, prefix, visit, user, &keep_going);
        }
    } while (keep_going && FindNextFileA(find, &entry));
    FindClose(find);
#else
    DIR *dir = opendir(root);
    if (dir == NULL) {
        return errno == ENOENT;
    }
    for (struct dirent *entry = readdir(dir); keep_going && entry != NULL; entry = readdir(dir)) {
        visit_entry(entry->d_name, prefix, visit, user, &keep_going);
    }
    closedir(dir);
#endif
    return true;
}

bool game_storage_backend_remove(const char *slot, char *error, int error_cap) {
    game_storage_native_paths_t paths;
    if (!resolve_native_paths(slot, &paths, error, error_cap)) {
        return false;
    }
    if (!path_exists(paths.primary) || remove(paths.primary) == 0) {
        return true;
    }
    set_error_crt(error, error_cap, "failed to remove storage slot", last_crt_error());
    return false;
}
