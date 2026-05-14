/*
mycaf - keep the GNOME/Wayland session awake.

Same CLI, same outputs, same state files.

  mycaf                     toggle (default)
  mycaf on                  prevent idle/blank/suspend; disable auto-lock
  mycaf off                 release inhibit; restore previous lock setting
  mycaf toggle              flip between on and off
  mycaf status              print 'on' or 'off'
  mycaf [toggle] --flash|-F toggle and briefly flash a colored square on the
                            screen: green for on, red for off
  mycaf -h | --help         show this help

author: andreasl
*/

#define _GNU_SOURCE

#include <cairo/cairo.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include <xdg-shell-client-protocol.h>

#define APP_ID         "mycaf"
#define INHIBIT_REASON "stay awake"
#define SQUARE_SIZE    75
#define FLASH_MS       200

/* Colors as 0xRRGGBB. */
#define COLOR_ON  0x2ecc71
#define COLOR_OFF 0xe74c3c

#define SCHEMA "org.gnome.desktop.screensaver"
#define KEY    "lock-enabled"

static char pidfile[512];
static char lockfile[512];

/* Print "mycaf: <fmt>" to stderr and exit 1. */
static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("mycaf: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

/* Print the help block. */
static void usage(FILE *out)
{
    fputs(
        "mycaf - keep the GNOME/Wayland session awake.\n"
        "\n"
        "A small replacement for Caffeine / Caffeine Indicator, which does not work on\n"
        "recent GNOME/Mutter/Wayland (e.g. Ubuntu 26).\n"
        "\n"
        "mycaf is non-blocking. Each invocation changes state and exits immediately.\n"
        "While \"on\", a single detached `gnome-session-inhibit` process holds an\n"
        "idle/suspend inhibit via the standard GNOME SessionManager D-Bus API.\n"
        "Additionally, the screensaver lock is disabled while \"on\" and restored to its\n"
        "previous value on \"off\".\n"
        "\n"
        "Usage:\n"
        "\n"
        "  mycaf                     # toggle (default)\n"
        "  mycaf on                  # prevent idle/blank/suspend; disable auto-lock\n"
        "  mycaf off                 # release inhibit; restore previous lock setting\n"
        "  mycaf toggle              # flip between on and off\n"
        "  mycaf status              # print 'on' or 'off'\n"
        "  mycaf [toggle] --flash|-F # toggle and briefly flash a colored square on the\n"
        "                            # screen: green for on, red for off\n"
        "  mycaf -h|--help           # show this help\n"
        "\n"
        "author: andreasl\n",
        out);
}

/* Build pidfile and lockfile paths from XDG_RUNTIME_DIR. */
static void init_paths(void)
{
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !*dir) {
        dir = "/tmp";
    }
    snprintf(pidfile, sizeof pidfile, "%s/mycaf.pid", dir);
    snprintf(lockfile, sizeof lockfile, "%s/mycaf.lock-enabled", dir);
}

/* Read a positive pid from pidfile. Returns 1 on success. */
static int read_pid_file(pid_t *out)
{
    FILE *f = fopen(pidfile, "r");
    if (!f) {
        return 0;
    }
    long v;
    int n = fscanf(f, "%ld", &v);
    (void) n;
    fclose(f);
    *out = (pid_t) v;
    return 1;
}

/* True iff a live inhibitor process is currently held. */
static int is_on(void)
{
    pid_t pid;
    if (!read_pid_file(&pid)) {
        return 0;
    }
    return kill(pid, 0) == 0;
}

/* Run a shell command, returning its stdout (caller frees). */
static char *capture_command(const char *cmd)
{
    FILE *p = popen(cmd, "r");
    if (!p) {
        die("failed to run: %s", cmd);
    }
    char *buf = NULL;
    size_t cap = 0;
    size_t len = 0;
    char chunk[256];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, p)) > 0) {
        if (len + n + 1 > cap) {
            cap = (len + n + 1) * 2;
            buf = realloc(buf, cap);
            if (!buf) {
                die("out of memory");
            }
        }
        memcpy(buf + len, chunk, n);
        len += n;
    }
    pclose(p);
    buf[len] = '\0';
    return buf;
}

/* Save current 'lock-enabled' value as 'true\n' or 'false\n' in lockfile.
   Format matches `gsettings get` output. */
static void save_lock_setting(void)
{
    char *val = capture_command("gsettings get " SCHEMA " " KEY);
    FILE *f = fopen(lockfile, "w");
    if (!f) {
        free(val);
        die("failed to write %s", lockfile);
    }
    fputs(val, f);
    fclose(f);
    free(val);
}

/* Set the screensaver lock-enabled key to the literal 'true' or 'false'. */
static void set_lock_enabled_literal(const char *literal)
{
    char cmd[128];
    snprintf(cmd, sizeof cmd, "gsettings set " SCHEMA " " KEY " %s", literal);
    int rc = system(cmd);
    (void) rc;
}

/* Restore the previous lock-enabled value recorded by save_lock_setting. */
static void restore_lock_setting(void)
{
    FILE *f = fopen(lockfile, "r");
    if (!f) {
        return;
    }
    char buf[16] = { 0 };
    char *r = fgets(buf, sizeof buf, f);
    (void) r;
    fclose(f);
    const char *literal = (strncmp(buf, "true", 4) == 0) ? "true" : "false";
    set_lock_enabled_literal(literal);
    unlink(lockfile);
}

/* fork+exec a detached `gnome-session-inhibit ... sleep infinity` holder. */
static void spawn_inhibitor(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int devnull = open("/dev/null", O_RDWR);
        dup2(devnull, 0);
        dup2(devnull, 1);
        dup2(devnull, 2);
        close(devnull);
        execlp("gnome-session-inhibit",
               "gnome-session-inhibit",
               "--app-id", APP_ID,
               "--reason", INHIBIT_REASON,
               "--inhibit", "idle:suspend",
               "--inhibit-only",
               "sleep", "infinity",
               (char *) NULL);
        _exit(127);
    }
    FILE *f = fopen(pidfile, "w");
    fprintf(f, "%ld\n", (long) pid);
    fclose(f);
}

static const char *cmd_on(void)
{
    if (is_on()) {
        return "on";
    }
    save_lock_setting();
    set_lock_enabled_literal("false");
    spawn_inhibitor();
    return "on";
}

static const char *cmd_off(void)
{
    pid_t pid;
    if (read_pid_file(&pid)) {
        kill(pid, SIGTERM);
    }
    unlink(pidfile);
    restore_lock_setting();
    return "off";
}

static const char *cmd_toggle(void)
{
    return is_on() ? cmd_off() : cmd_on();
}

static const char *cmd_status(void)
{
    return is_on() ? "on" : "off";
}

/* ---------------------------------------------------------------- flash --- */

/* Runtime state for the flash window. */
struct flash {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *wm_base;

    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;

    struct wl_buffer *wl_buffer;
    uint8_t *pixels;
    int size;

    uint32_t color;
    bool configured;
    bool running;
};

/* Create an anonymous shm-backed fd of the given size. */
static int create_shm_file(size_t size)
{
    int fd = memfd_create("mycaf-shm", MFD_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    if (ftruncate(fd, (off_t) size) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Build a square ARGB8888 wl_buffer filled with the chosen color. */
static void create_buffer(struct flash *f)
{
    int stride = SQUARE_SIZE * 4;
    int size = stride * SQUARE_SIZE;
    int fd = create_shm_file(size);
    if (fd < 0) {
        die("failed to create shm file");
    }

    f->pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (f->pixels == MAP_FAILED) {
        close(fd);
        die("failed to mmap shm");
    }
    f->size = size;

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        f->pixels, CAIRO_FORMAT_ARGB32, SQUARE_SIZE, SQUARE_SIZE, stride);
    cairo_t *cr = cairo_create(cs);
    double r = ((f->color >> 16) & 0xff) / 255.0;
    double g = ((f->color >> 8) & 0xff) / 255.0;
    double b = (f->color & 0xff) / 255.0;
    cairo_set_source_rgb(cr, r, g, b);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);

    struct wl_shm_pool *pool = wl_shm_create_pool(f->shm, fd, size);
    f->wl_buffer = wl_shm_pool_create_buffer(
        pool, 0, SQUARE_SIZE, SQUARE_SIZE, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
}

/* Reply to compositor ping. */
static void wm_base_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial)
{
    (void) data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {
    .ping = wm_base_ping,
};

/* Ack configure and attach the prebuilt buffer on first configure. */
static void xdg_surface_configure(void *data, struct xdg_surface *xs, uint32_t serial)
{
    struct flash *f = data;
    xdg_surface_ack_configure(xs, serial);
    if (!f->configured) {
        f->configured = true;
        wl_surface_attach(f->surface, f->wl_buffer, 0, 0);
        wl_surface_damage_buffer(f->surface, 0, 0, SQUARE_SIZE, SQUARE_SIZE);
        wl_surface_commit(f->surface);
    }
}

static const struct xdg_surface_listener xdg_surface_listener = {
    .configure = xdg_surface_configure,
};

/* Required callback; size hints are not used. */
static void toplevel_configure(void *data,
                               struct xdg_toplevel *t,
                               int32_t w,
                               int32_t h,
                               struct wl_array *states)
{
    (void) data;
    (void) t;
    (void) w;
    (void) h;
    (void) states;
}

/* Stop on close request. */
static void toplevel_close(void *data, struct xdg_toplevel *t)
{
    (void) t;
    ((struct flash *) data)->running = false;
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
};

/* Bind Wayland globals needed by the flash. */
static void registry_global(void *data,
                            struct wl_registry *registry,
                            uint32_t name,
                            const char *interface,
                            uint32_t version)
{
    (void) version;
    struct flash *f = data;
    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        f->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
        f->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
        f->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(f->wm_base, &wm_base_listener, f);
    }
}

/* Required callback; not used. */
static void registry_global_remove(void *data,
                                   struct wl_registry *registry,
                                   uint32_t name)
{
    (void) data;
    (void) registry;
    (void) name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

/* Monotonic time in ms. */
static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t) ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Show the colored square for FLASH_MS milliseconds. */
static void flash(const char *state)
{
    struct flash f = { 0 };
    f.color = (strcmp(state, "on") == 0) ? COLOR_ON : COLOR_OFF;
    f.running = true;

    f.display = wl_display_connect(NULL);
    if (!f.display) {
        die("cannot connect to Wayland display");
    }
    f.registry = wl_display_get_registry(f.display);
    wl_registry_add_listener(f.registry, &registry_listener, &f);
    wl_display_roundtrip(f.display);

    if (!f.compositor || !f.shm || !f.wm_base) {
        die("required Wayland globals missing");
    }

    create_buffer(&f);

    f.surface = wl_compositor_create_surface(f.compositor);
    f.xdg_surface = xdg_wm_base_get_xdg_surface(f.wm_base, f.surface);
    xdg_surface_add_listener(f.xdg_surface, &xdg_surface_listener, &f);
    f.xdg_toplevel = xdg_surface_get_toplevel(f.xdg_surface);
    xdg_toplevel_add_listener(f.xdg_toplevel, &toplevel_listener, &f);
    xdg_toplevel_set_app_id(f.xdg_toplevel, APP_ID);
    xdg_toplevel_set_title(f.xdg_toplevel, APP_ID);
    wl_surface_commit(f.surface);

    int64_t deadline = now_ms() + FLASH_MS;
    struct pollfd pfd;
    pfd.fd = wl_display_get_fd(f.display);
    pfd.events = POLLIN;

    while (f.running) {
        int64_t remaining = deadline - now_ms();
        if (remaining <= 0) {
            break;
        }
        while (wl_display_prepare_read(f.display) != 0) {
            wl_display_dispatch_pending(f.display);
        }
        wl_display_flush(f.display);

        int pr = poll(&pfd, 1, (int) remaining);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            wl_display_read_events(f.display);
            wl_display_dispatch_pending(f.display);
        } else {
            wl_display_cancel_read(f.display);
            if (pr == 0) {
                break;
            }
        }
    }

    xdg_toplevel_destroy(f.xdg_toplevel);
    xdg_surface_destroy(f.xdg_surface);
    wl_surface_destroy(f.surface);
    wl_buffer_destroy(f.wl_buffer);
    munmap(f.pixels, f.size);
    xdg_wm_base_destroy(f.wm_base);
    wl_shm_destroy(f.shm);
    wl_compositor_destroy(f.compositor);
    wl_registry_destroy(f.registry);
    wl_display_disconnect(f.display);
}

/* -------------------------------------------------------------- main --- */

int main(int argc, char **argv)
{
    init_paths();

    const char *cmd = NULL;
    int do_flash = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--flash") == 0 || strcmp(a, "-F") == 0) {
            do_flash = 1;
        } else if (strcmp(a, "on") == 0 || strcmp(a, "off") == 0 ||
                   strcmp(a, "toggle") == 0 || strcmp(a, "status") == 0) {
            if (cmd) {
                die("unexpected argument: %s", a);
            }
            cmd = a;
        } else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage(stdout);
            return 0;
        } else {
            fprintf(stderr, "mycaf: unknown argument: %s\n\n", a);
            usage(stderr);
            return 1;
        }
    }
    if (!cmd) {
        cmd = "toggle";
    }

    const char *result;
    if (strcmp(cmd, "on") == 0) {
        result = cmd_on();
    } else if (strcmp(cmd, "off") == 0) {
        result = cmd_off();
    } else if (strcmp(cmd, "toggle") == 0) {
        result = cmd_toggle();
    } else {
        result = cmd_status();
    }
    puts(result);

    if (do_flash) {
        flash(result);
    }
    return 0;
}
