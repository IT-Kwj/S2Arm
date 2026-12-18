#include "docs_android.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

int s2a_android_docs_bind(const char *state_dir) {
    if (!state_dir || state_dir[0] != '/') return EINVAL;
    if (setenv("S2A_DOCS", state_dir, 1)) return errno;
    return 0;
}

int s2a_android_save_import_bind(const char *state_dir) {
    if (!state_dir || state_dir[0] != '/') return EINVAL;
    size_t end = strlen(state_dir);
    while (end > 1 && state_dir[end - 1] == '/') end--;
    size_t slash = end;
    while (slash > 0 && state_dir[slash - 1] != '/') slash--;
    if (slash <= 1) return EINVAL;   // no parent directory (or directly under /): nothing to sit beside
    size_t parent = slash - 1;
    if (parent > 4000) return ENAMETOOLONG;
    char folder[4096];
    int n = snprintf(folder, sizeof folder, "%.*s/SaveData", (int)parent, state_dir);
    if (n < 0 || (size_t)n >= sizeof folder) return ENAMETOOLONG;
    if (setenv("S2A_SAVE_IMPORT_FOLDER", folder, 1)) return errno;
    return 0;
}

int s2a_android_stall_off_apply(const char *docs) {
    if (!docs || !docs[0]) return 0;
    char path[1200]; struct stat st;
    if (snprintf(path, sizeof path, "%s/cpatch_stall_off", docs) >= (int)sizeof path || stat(path, &st) || !S_ISREG(st.st_mode)) return 0;
    if (getenv("S2A_FPS60")) return 2;
    return setenv("S2A_FPS60", "0", 1) ? -errno : 1;
}
