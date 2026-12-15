#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static Atom CLIPBOARD, TARGETS, TIMESTAMP, MULTIPLE, UTF8, TEXT, ATOM_PAIR, INCR;
static Time owner_time;

/* Everything that was read, served as the clipboard contents. */
static unsigned char *data;
static size_t data_len, data_cap;

/* Payloads larger than this go out in pieces via the ICCCM INCR protocol. */
static size_t chunk_size;

/* In-flight INCR transfers, one per (requestor window, property). */
#define MAX_XFERS 16
static struct xfer {
    Window win;
    Atom   prop;
    Atom   type;
    size_t off;
    int    active;
} xfers[MAX_XFERS];

/* ------------------------------------------------------------------------- */
/* Reading                                                                   */

static int append(const unsigned char *p, size_t n) {
    if (data_len + n > data_cap) {
        size_t cap = data_cap ? data_cap : 64 * 1024;
        while (cap < data_len + n) {
            if (cap > SIZE_MAX / 2) return -1;
            cap *= 2;
        }
        unsigned char *nb = realloc(data, cap);
        if (!nb) return -1;
        data = nb;
        data_cap = cap;
    }
    memcpy(data + data_len, p, n);
    data_len += n;
    return 0;
}

/* Copy one fd to stdout while appending it to the buffer. Returns 0 on success. */
static int cat_fd(int fd, const char *name) {
    unsigned char tmp[64 * 1024];
    for (;;) {
        ssize_t n = read(fd, tmp, sizeof tmp);
        if (n == 0) return 0;
        if (n < 0) {
            if (errno == EINTR) continue;
            fprintf(stderr, "catg: %s: %s\n", name, strerror(errno));
            return 1;
        }
        /* A closed/broken stdout must not stop us from filling the clipboard. */
        fwrite(tmp, 1, (size_t)n, stdout);
        if (append(tmp, (size_t)n) != 0) {
            fprintf(stderr, "catg: out of memory\n");
            exit(1);
        }
    }
}

static int cat_path(const char *path) {
    if (strcmp(path, "-") == 0) return cat_fd(STDIN_FILENO, "-");

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "catg: %s: %s\n", path, strerror(errno));
        return 1;
    }
    int rc = cat_fd(fd, path);
    close(fd);
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Clipboard                                                                 */

static int x_error_handler(Display *dpy, XErrorEvent *e) {
    /* Non-fatal: a requestor window may have vanished, etc.
       Default handler calls exit(); we just continue. */
    (void)dpy; (void)e;
    return 0;
}

static int active_xfers(void) {
    int n = 0;
    for (int i = 0; i < MAX_XFERS; i++) n += xfers[i].active;
    return n;
}

static int send_data(Display *dpy, Window requestor, Atom property, Atom type) {
    if (data_len <= chunk_size) {
        XChangeProperty(dpy, requestor, property, type, 8, PropModeReplace,
                        data, (int)data_len);
        return 1;
    }

    /* Too large for one request: start an INCR transfer. */
    struct xfer *x = NULL;
    for (int i = 0; i < MAX_XFERS; i++) {
        if (!xfers[i].active) { x = &xfers[i]; break; }
    }
    if (!x) return 0;  /* too many concurrent transfers: refuse */

    *x = (struct xfer){ requestor, property, type, 0, 1 };

    /* We need to hear when the requestor deletes the property (ready for the
       next chunk) and when its window goes away (abandon the transfer). */
    XSelectInput(dpy, requestor, PropertyChangeMask | StructureNotifyMask);
    long size = data_len > (size_t)0x7fffffff ? 0x7fffffff : (long)data_len;
    XChangeProperty(dpy, requestor, property, INCR, 32, PropModeReplace,
                    (unsigned char *)&size, 1);
    return 1;
}

static void incr_continue(Display *dpy, XPropertyEvent *pe) {
    if (pe->state != PropertyDelete) return;

    for (int i = 0; i < MAX_XFERS; i++) {
        struct xfer *x = &xfers[i];
        if (!x->active || x->win != pe->window || x->prop != pe->atom) continue;

        size_t n = data_len - x->off;
        if (n > chunk_size) n = chunk_size;

        /* A zero-length write marks the end of the transfer. */
        XChangeProperty(dpy, x->win, x->prop, x->type, 8, PropModeReplace,
                        data + x->off, (int)n);
        x->off += n;

        if (n == 0) {
            XSelectInput(dpy, x->win, NoEventMask);
            x->active = 0;
        }
        XFlush(dpy);
        return;
    }
}

static void incr_abandon(Window w) {
    for (int i = 0; i < MAX_XFERS; i++) {
        if (xfers[i].active && xfers[i].win == w) xfers[i].active = 0;
    }
}

static int write_target(Display *dpy, Window requestor, Atom target, Atom property) {
    if (property == None) property = target;  /* ICCCM legacy clients */

    if (target == TARGETS) {
        Atom list[] = { TARGETS, TIMESTAMP, MULTIPLE, UTF8, XA_STRING, TEXT };
        XChangeProperty(dpy, requestor, property, XA_ATOM, 32, PropModeReplace,
                        (unsigned char *)list, sizeof list / sizeof list[0]);
        return 1;
    }
    if (target == TIMESTAMP) {
        long t = (long)owner_time;
        XChangeProperty(dpy, requestor, property, XA_INTEGER, 32, PropModeReplace,
                        (unsigned char *)&t, 1);
        return 1;
    }
    if (target == UTF8 || target == XA_STRING || target == TEXT) {
        Atom return_type = (target == TEXT) ? UTF8 : target;
        return send_data(dpy, requestor, property, return_type);
    }
    return 0;
}

static Atom handle_request(Display *dpy, XSelectionRequestEvent *req) {
    if (req->target == MULTIPLE) {
        if (req->property == None) return None;

        Atom actual_type;
        int actual_format;
        unsigned long n_items, bytes_after;
        unsigned char *prop = NULL;
        if (XGetWindowProperty(dpy, req->requestor, req->property,
                               0, ~0L, False, ATOM_PAIR,
                               &actual_type, &actual_format,
                               &n_items, &bytes_after, &prop) != Success || !prop) {
            return None;
        }

        Atom *pairs = (Atom *)prop;
        for (unsigned long i = 0; i + 1 < n_items; i += 2) {
            if (!write_target(dpy, req->requestor, pairs[i], pairs[i + 1])) {
                pairs[i + 1] = None;  /* signal refusal for this pair */
            }
        }
        XChangeProperty(dpy, req->requestor, req->property, ATOM_PAIR, 32,
                        PropModeReplace, prop, (int)n_items);
        XFree(prop);
        return req->property;
    }

    if (!write_target(dpy, req->requestor, req->target, req->property)) {
        return None;
    }
    return req->property == None ? req->target : req->property;
}

static int serve_clipboard(void) {
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) {
        dprintf(STDERR_FILENO, "catg: no X display; clipboard skipped\n");
        return 0;
    }

    /* Detach from the terminal now that X is up. Reopen 0/1/2 onto /dev/null
       so any later library call to {read,write,fprintf} can't land on a
       reused low fd. */
    int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > 2) close(devnull);
    }

    XSetErrorHandler(x_error_handler);

    /* Largest property write that fits in one request, with headroom for
       the request header. Capped so INCR receivers get reasonable pieces. */
    long max_req = XExtendedMaxRequestSize(dpy);
    if (max_req == 0) max_req = XMaxRequestSize(dpy);
    chunk_size = (size_t)max_req * 4 - 1024;
    if (chunk_size > 256 * 1024) chunk_size = 256 * 1024;

    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);
    Window win = XCreateSimpleWindow(dpy, root, 0, 0, 1, 1, 0, 0, 0);
    XSelectInput(dpy, win, PropertyChangeMask);

    CLIPBOARD = XInternAtom(dpy, "CLIPBOARD",    False);
    TARGETS   = XInternAtom(dpy, "TARGETS",      False);
    TIMESTAMP = XInternAtom(dpy, "TIMESTAMP",    False);
    MULTIPLE  = XInternAtom(dpy, "MULTIPLE",     False);
    UTF8      = XInternAtom(dpy, "UTF8_STRING",  False);
    TEXT      = XInternAtom(dpy, "TEXT",         False);
    ATOM_PAIR = XInternAtom(dpy, "ATOM_PAIR",    False);
    INCR      = XInternAtom(dpy, "INCR",         False);

    /* Get a real server timestamp via a zero-length property change.
       ICCCM requires a server-issued timestamp on XSetSelectionOwner. */
    XChangeProperty(dpy, win, XA_WM_NAME, XA_STRING, 8, PropModeAppend,
                    (unsigned char *)"", 0);
    XEvent ev;
    do { XNextEvent(dpy, &ev); }
    while (ev.type != PropertyNotify || ev.xproperty.window != win);
    owner_time = ev.xproperty.time;

    XSetSelectionOwner(dpy, CLIPBOARD, win, owner_time);
    if (XGetSelectionOwner(dpy, CLIPBOARD) != win) {
        XCloseDisplay(dpy);
        return 1;
    }

    /* After losing ownership, stay just long enough to finish any INCR
       transfers already in progress. */
    int owner = 1;
    while (owner || active_xfers()) {
        XNextEvent(dpy, &ev);

        switch (ev.type) {
        case SelectionClear:
            owner = 0;
            continue;
        case PropertyNotify:
            incr_continue(dpy, &ev.xproperty);
            continue;
        case DestroyNotify:
            incr_abandon(ev.xdestroywindow.window);
            continue;
        case SelectionRequest:
            break;
        default:
            continue;
        }

        XSelectionRequestEvent *req = &ev.xselectionrequest;

        /* Ignore forged SelectionRequests: real ones come from the server. */
        if (req->send_event) continue;

        XSelectionEvent reply = {0};
        reply.type      = SelectionNotify;
        reply.display   = req->display;
        reply.requestor = req->requestor;
        reply.selection = req->selection;
        reply.target    = req->target;
        reply.time      = req->time;

        /* ICCCM: refuse stale requests that predate our ownership, and
           anything that arrives after we lost it. */
        if (!owner || (req->time != CurrentTime && req->time < owner_time)) {
            reply.property = None;
        } else {
            reply.property = handle_request(dpy, req);
        }

        XSendEvent(dpy, req->requestor, False, NoEventMask, (XEvent *)&reply);
        XFlush(dpy);
    }

    XCloseDisplay(dpy);
    return 0;
}

/* ------------------------------------------------------------------------- */

static void usage(FILE *f) {
    fputs("Usage: catg [FILE]...\n"
          "Concatenate FILE(s) to standard output and copy the result to the\n"
          "X11 clipboard. With no FILE, or when FILE is -, read standard input.\n",
          f);
}

int main(int argc, char **argv) {
    /* SIGPIPE on a broken stdout shouldn't kill us before clipboard is set. */
    signal(SIGPIPE, SIG_IGN);

    int first = 1;
    if (argc > 1) {
        if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
            usage(stdout);
            return 0;
        }
        if (strcmp(argv[1], "--") == 0) first = 2;
        else if (argv[1][0] == '-' && argv[1][1] != '\0') {
            fprintf(stderr, "catg: unknown option '%s'\n", argv[1]);
            usage(stderr);
            return 2;
        }
    }

    int status = 0;
    if (first >= argc) {
        status |= cat_fd(STDIN_FILENO, "-");
    } else {
        for (int i = first; i < argc; i++) status |= cat_path(argv[i]);
    }
    fflush(stdout);

    /* Fork BEFORE opening the X display: Xlib's connection state
       (mutexes, buffers, fd) is not safe to share across fork(). */
    pid_t pid = fork();
    if (pid < 0) { perror("catg: fork"); return 1; }
    if (pid > 0) return status;

    /* --- child --- */
    setsid();
    _exit(serve_clipboard());
}
