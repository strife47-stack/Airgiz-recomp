/* airgiz-setup: builds game.dll from the player's own disc.
 *
 * RecompLauncher runs this as the "prepare" step (no window, progress on
 * stdout). It can also be run by hand:
 *   airgiz-setup "Ehrgeiz - God Bless the Ring (USA).bin" --data-dir=<folder>
 *
 * Steps: read the game's programs from the disc image, recompile them to C
 * (psxrecomp.c), compile that C with the bundled TinyCC into game.dll. The
 * generated C is deleted afterwards; only game.dll stays in the data folder. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dirent.h>
#include <sys/stat.h>
#include "psxrecomp.h"
#include "libtcc.h"
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define DLLNAME "game.dll"
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0755)
#define DLLNAME "game.dll"
#endif

#define SETUP_VERSION "airgiz-setup 1"   /* bump to force a rebuild after recompiler changes */

int disc_open(const char *path);
uint32_t disc_load_file(const char *path, uint8_t *dst, uint32_t max);

static const struct { const char *mod, *file; } PROGRAMS[] = {
    {"BOOT", "SLUS_008.09"}, {"TOP00", "TOP00.EXE"}, {"EZ00", "EZ00.EXE"},
    {"BATFLG00", "BATFLG00.EXE"}, {"BATPNL00", "BATPNL00.EXE"}, {"RPG00", "RPG00.EXE"},
};
#define NPROG 6
#include "hooks_table.h"   /* generated from tools/hooks.txt */

static int interactive;
static void finish_pause(void) {
    if (!interactive) return;
    printf("\nPress Enter to close this window.\n"); fflush(stdout); (void)getchar();
}
static void progress(double f, const char *text) { printf("progress %.2f %s\n", f, text); fflush(stdout); }
static int fail(const char *msg) { fprintf(stderr, "setup failed: %s\n", msg); printf("error %s\n", msg); fflush(stdout); finish_pause(); return 1; }

static void exe_dir(char *out, size_t n) {
#ifdef _WIN32
    GetModuleFileNameA(NULL, out, (DWORD)n);
#else
    ssize_t l = readlink("/proc/self/exe", out, n - 1); out[l > 0 ? l : 0] = 0;
#endif
    char *s1 = strrchr(out, '/'), *s2 = strrchr(out, '\\'), *s = s1 > s2 ? s1 : s2;
    if (s) s[1] = 0; else strcpy(out, "./");
}

/* Under RecompLauncher: a disc it should ask for again. Easy Setup reopens the
 * disc row with this reason instead of showing a failed setup. */
static int launched;
static int wrong_disc(const char *msg) {
    if (launched) printf("wrong-input game %s\n", msg);
    return fail(msg);
}

static uint64_t fnv(uint64_t h, const uint8_t *p, size_t n) { while (n--) { h ^= *p++; h *= 1099511628211ull; } return h; }

static void remove_dir(const char *dir) {
    DIR *d = opendir(dir); if (!d) return;
    struct dirent *e; char p[1400];
    while ((e = readdir(d))) { if (e->d_name[0] == '.') continue; snprintf(p, sizeof p, "%s/%s", dir, e->d_name); remove(p); }
    closedir(d); rmdir(dir);
}

static void tcc_error(void *opaque, const char *msg) { (void)opaque; fprintf(stderr, "%s\n", msg); }

/* A run that was stopped (the launcher ends the whole process tree on Cancel)
 * leaves its generated C and half-written game.dll behind. Clear them first,
 * so stale files are never compiled into the next build. */
static void clear_leftover_run(const char *datadir) {
    char gen[1100], dir[1200], tmpdll[1200];
    snprintf(gen, sizeof gen, "%sbuild-tmp", datadir);
    for (int k = 0; k < NPROG; k++) { snprintf(dir, sizeof dir, "%s/%s", gen, PROGRAMS[k].mod); remove_dir(dir); }
    rmdir(gen);
    snprintf(tmpdll, sizeof tmpdll, "%s%s.tmp", datadir, DLLNAME);
    remove(tmpdll);
}

/* game.stamp is "<disc fingerprint>\n<SETUP_VERSION>\n". The second line says
 * which setup built game.dll, so a new release with the same setup can tell
 * the build is current without reading the disc again. */
static int build_is_current(const char *datadir) {
    char dll[1200], stampf[1200], line[64] = "", ver[64] = "";
    snprintf(dll, sizeof dll, "%s%s", datadir, DLLNAME);
    snprintf(stampf, sizeof stampf, "%sgame.stamp", datadir);
    FILE *g = fopen(dll, "rb");
    if (!g) return 0;
    fclose(g);
    FILE *f = fopen(stampf, "r");
    if (!f) return 0;
    if (!fgets(line, sizeof line, f) || !fgets(ver, sizeof ver, f)) ver[0] = 0;
    fclose(f);
    ver[strcspn(ver, "\r\n")] = 0;
    return !strcmp(ver, SETUP_VERSION);
}

static void write_stamp(const char *stampf, const char *stamp) {
    FILE *f = fopen(stampf, "w");
    if (!f) return;
    fprintf(f, "%s\n%s\n", stamp, SETUP_VERSION);
    fclose(f);
}

static int already_built(void) { progress(1.0, "Already built"); puts("Already built"); finish_pause(); return 0; }

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *disc_arg = NULL, *data = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "--data-dir=", 11)) data = argv[i] + 11;
        else disc_arg = argv[i];
    }
    char here[1024]; exe_dir(here, sizeof here);
    /* double-clicked (not run by the launcher): keep the window open at the end */
    interactive = !getenv("RECOMPLAUNCHER") && argc <= 2;
    launched = getenv("RECOMPLAUNCHER") != NULL;
    static char found[1400];
    if (!disc_arg) {   /* no disc given: look for a .cue, then a .bin, next to this program */
        for (int pass = 0; pass < 2 && !disc_arg; pass++) {
            DIR *d = opendir(here); struct dirent *e;
            while (d && (e = readdir(d))) {
                size_t l = strlen(e->d_name);
                const char *ext = l > 4 ? e->d_name + l - 4 : "";
                if (pass == 0 ? (!strcmp(ext, ".cue") || !strcmp(ext, ".CUE")) : (!strcmp(ext, ".bin") || !strcmp(ext, ".BIN"))) {
                    snprintf(found, sizeof found, "%s%s", here, e->d_name); disc_arg = found; break;
                }
            }
            if (d) closedir(d);
        }
        if (!disc_arg) return fail("no disc image found. Put your .bin/.cue next to airgiz-setup.exe, or drag it onto airgiz-setup.exe");
        printf("Using %s\n", disc_arg);
    }
    char datadir[1024];
    if (data && *data) { snprintf(datadir, sizeof datadir, "%s", data); MKDIR(datadir); }
    else snprintf(datadir, sizeof datadir, "%s", here);
    size_t dl = strlen(datadir);
    if (dl && datadir[dl - 1] != '/' && datadir[dl - 1] != '\\') strcat(datadir, "/");
    clear_leftover_run(datadir);

    progress(0.02, "Reading your disc");
    if (!disc_open(disc_arg)) {
        /* The launcher runs setup again after every new release. When this
         * setup already built game.dll, the disc isn't needed again. */
        if (launched && build_is_current(datadir)) return already_built();
        return wrong_disc("can't open the disc image. Pick your .bin or .cue again.");
    }
    static uint8_t cnf[2048];
    uint32_t cn = disc_load_file("SYSTEM.CNF", cnf, sizeof cnf - 1);
    if (!cn || !strstr((char *)cnf, "SLUS_008.09"))
        return wrong_disc("this isn't Ehrgeiz - God Bless the Ring (USA), serial SLUS-00809");

    /* load the programs and fingerprint them */
    static uint8_t *prog[NPROG]; static uint32_t plen[NPROG];
    uint64_t h = fnv(1469598103934665603ull, (const uint8_t *)SETUP_VERSION, strlen(SETUP_VERSION));
    for (int k = 0; k < NPROG; k++) {
        prog[k] = malloc(4u << 20);
        plen[k] = disc_load_file(PROGRAMS[k].file, prog[k], 4u << 20);
        if (!plen[k]) return wrong_disc("a game program is missing from the disc image");
        h = fnv(h, prog[k], plen[k]);
    }
    char stamp[32]; snprintf(stamp, sizeof stamp, "%016llx", (unsigned long long)h);
    char dll[1200], stampf[1200], tmpdll[1200];
    snprintf(dll, sizeof dll, "%s%s", datadir, DLLNAME);
    snprintf(tmpdll, sizeof tmpdll, "%s%s.tmp", datadir, DLLNAME);
    snprintf(stampf, sizeof stampf, "%sgame.stamp", datadir);
    {   FILE *f = fopen(stampf, "r"); char old[64] = "";
        if (f) { if (!fgets(old, sizeof old, f)) old[0] = 0; fclose(f); }
        FILE *g = fopen(dll, "rb");
        if (g) { fclose(g); if (!strncmp(old, stamp, 16)) { write_stamp(stampf, stamp); return already_built(); } }
    }

    /* recompile each program to C */
    char gen[1100]; snprintf(gen, sizeof gen, "%sbuild-tmp", datadir); MKDIR(gen);
    for (int k = 0; k < NPROG; k++) {
        char msg[96], dir[1200], sum[256];
        snprintf(msg, sizeof msg, "Recompiling %s", PROGRAMS[k].file);
        progress(0.05 + 0.45 * k / NPROG, msg);
        snprintf(dir, sizeof dir, "%s/%s", gen, PROGRAMS[k].mod); MKDIR(dir);
        if (!psxrecomp_module(prog[k], plen[k], PROGRAMS[k].mod, dir, HOOKS, NHOOKS, sum, sizeof sum)) return fail("recompiling failed");
        fprintf(stderr, "%s\n", sum);
    }

    /* compile with the bundled TinyCC */
    progress(0.5, "Compiling the game");
    TCCState *s = tcc_new();
    if (!s) return fail("can't start the compiler");
    char path[1200];
    snprintf(path, sizeof path, "%stcc", here); tcc_set_lib_path(s, path);
    tcc_set_error_func(s, NULL, tcc_error);
    tcc_set_options(s, "-w");
    tcc_define_symbol(s, "PSX_GAME_DLL", "1");
    snprintf(path, sizeof path, "%ssdk", here); tcc_add_include_path(s, path);
    for (int k = 0; k < NPROG; k++) { snprintf(path, sizeof path, "%s/%s", gen, PROGRAMS[k].mod); tcc_add_include_path(s, path); }
    tcc_set_output_type(s, TCC_OUTPUT_DLL);
    int nfiles = 0, done = 0;
    for (int k = 0; k < NPROG; k++) {
        snprintf(path, sizeof path, "%s/%s", gen, PROGRAMS[k].mod);
        DIR *d = opendir(path); struct dirent *e;
        while (d && (e = readdir(d))) if (strstr(e->d_name, ".c")) nfiles++;
        if (d) closedir(d);
    }
    for (int k = 0; k < NPROG; k++) {
        snprintf(path, sizeof path, "%s/%s", gen, PROGRAMS[k].mod);
        DIR *d = opendir(path); struct dirent *e;
        while (d && (e = readdir(d))) {
            size_t l = strlen(e->d_name);
            if (l < 3 || strcmp(e->d_name + l - 2, ".c")) continue;
            char f[1400]; snprintf(f, sizeof f, "%s/%s", path, e->d_name);
            if (tcc_add_file(s, f) < 0) { closedir(d); return fail("compiling failed"); }
            done++;
            char msg[96]; snprintf(msg, sizeof msg, "Compiling the game (%d of %d)", done, nfiles);
            progress(0.5 + 0.45 * done / (nfiles ? nfiles : 1), msg);
        }
        if (d) closedir(d);
    }
    snprintf(path, sizeof path, "%ssdk/game_glue.c", here);
    if (tcc_add_file(s, path) < 0) return fail("compiling failed (glue)");
    progress(0.96, "Linking");
    remove(tmpdll);
    if (tcc_output_file(s, tmpdll) < 0) return fail("linking failed");
    tcc_delete(s);
    remove(stampf);   /* a run cut short between here and the stamp never looks finished */
    remove(dll);
    if (rename(tmpdll, dll)) return fail("can't write game.dll");
    { char def[1200]; snprintf(def, sizeof def, "%sgame.def", datadir); remove(def); }
    write_stamp(stampf, stamp);

    /* the generated C is the game's code: don't leave it lying around */
    for (int k = 0; k < NPROG; k++) { char dir[1200]; snprintf(dir, sizeof dir, "%s/%s", gen, PROGRAMS[k].mod); remove_dir(dir); }
    rmdir(gen);
    progress(1.0, "Done");
    if (interactive) printf("\nThe game is ready: start airgiz.exe.\n");
    finish_pause();
    return 0;
}
