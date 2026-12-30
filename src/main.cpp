#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/Xft/Xft.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

struct Cell {
    uint32_t codepoint = ' ';
    uint8_t fg_r = 220, fg_g = 220, fg_b = 220;
    uint8_t bg_r = 12,  bg_g = 14,  bg_b = 18;
    bool has_bg = false;
};

struct Config {
    std::string mode = "py"; // "py", "img", "vid"
    std::string input;
    std::string font_name = "Monospace:size=10";
    std::string ramp = " .:-=+*#%@";
    std::string frame_delim = "---FRAME---";
    int fps = 15;
    int monitor_idx = -1; // -1 = full root/virtual screen
    bool truecolor = true;
    bool halfblocks = false;
    bool desktop_hint = true;
    bool debug = false;
};

struct Rect {
    int x = 0;
    int y = 0;
    int w = 1280;
    int h = 720;
};

static std::atomic<bool> g_running{true};

static void signal_handler(int) {
    g_running.store(false);
}

static void print_usage(const char* prog) {
    std::cerr << "Usage: " << prog << " --mode <py|img|vid> --input <path_or_script> [options]\n"
              << "Options:\n"
              << "  --mode <py|img|vid>     Input mode (default: py)\n"
              << "  --input <path>         Python script, PPM/BMP image, or video file\n"
              << "  --fps <n>              Target frame rate (default: 15)\n"
              << "  --font <fontconfig>    Monospace Xft font (default: Monospace:size=10)\n"
              << "  --ramp <chars>         ASCII luminance ramp (default: \" .:-=+*#%@\")\n"
              << "  --delim <string>       Frame delimiter for py stdout mode (default: ---FRAME---)\n"
              << "  --halfblocks           Use Unicode upper half-block (▀) for 2x vertical pixel density\n"
              << "  --no-color             Disable 24-bit cell tinting (monochrome ramp)\n"
              << "  --no-desktop-hint      Skip _NET_WM_WINDOW_TYPE_DESKTOP (use override-redirect + lower)\n"
              << "  --geom <X,Y,W,H>       Explicit screen/monitor region override\n"
              << "  --debug                Print diagnostic info to stderr\n"
              << "  --help                 Show this help\n";
}

static bool parse_geom(const std::string& s, Rect& out) {
    int x = 0, y = 0, w = 0, h = 0;
    if (std::sscanf(s.c_str(), "%d,%d,%d,%d", &x, &y, &w, &h) == 4 && w > 0 && h > 0) {
        out = {x, y, w, h};
        return true;
    }
    return false;
}

// Simple zero-dependency image loader supporting Binary PPM (P6), ASCII PPM (P3),
// and uncompressed 24-bit/32-bit BMP.
struct ImageRGB {
    int w = 0;
    int h = 0;
    std::vector<uint8_t> rgb; // size w * h * 3
};

static void skip_ppm_comments(std::istream& in) {
    while (in.good()) {
        in >> std::ws;
        if (in.peek() == '#') {
            std::string dummy;
            std::getline(in, dummy);
        } else {
            break;
        }
    }
}

static bool load_ppm(const std::string& path, ImageRGB& img) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;

    std::string magic;
    in >> magic;
    if (magic != "P6" && magic != "P3") return false;

    skip_ppm_comments(in);
    int w = 0, h = 0, maxval = 255;
    in >> w;
    skip_ppm_comments(in);
    in >> h;
    skip_ppm_comments(in);
    in >> maxval;
    if (w <= 0 || h <= 0 || maxval <= 0) return false;

    // Consume single whitespace byte after maxval before binary payload
    in.get();

    img.w = w;
    img.h = h;
    img.rgb.resize(static_cast<size_t>(w) * h * 3);

    if (magic == "P6") {
        in.read(reinterpret_cast<char*>(img.rgb.data()), static_cast<std::streamsize>(img.rgb.size()));
        if (in.gcount() != static_cast<std::streamsize>(img.rgb.size())) return false;
        if (maxval != 255) {
            for (size_t i = 0; i < img.rgb.size(); ++i) {
                img.rgb[i] = static_cast<uint8_t>((static_cast<int>(img.rgb[i]) * 255) / maxval);
            }
        }
        return true;
    } else {
        for (size_t i = 0; i < img.rgb.size(); ++i) {
            int v = 0;
            if (!(in >> v)) return false;
            v = std::clamp((v * 255) / maxval, 0, 255);
            img.rgb[i] = static_cast<uint8_t>(v);
        }
        return true;
    }
}

static uint16_t read_u16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

static uint32_t read_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

static bool load_bmp(const std::string& path, ImageRGB& img) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;

    uint8_t hdr[54];
    in.read(reinterpret_cast<char*>(hdr), 54);
    if (in.gcount() != 54) return false;
    if (hdr[0] != 'B' || hdr[1] != 'M') return false;

    uint32_t data_offset = read_u32_le(hdr + 10);
    int32_t w = static_cast<int32_t>(read_u32_le(hdr + 18));
    int32_t h = static_cast<int32_t>(read_u32_le(hdr + 22));
    uint16_t bpp = read_u16_le(hdr + 28);
    uint32_t comp = read_u32_le(hdr + 30);

    if (w <= 0 || h == 0 || comp != 0) return false;
    if (bpp != 24 && bpp != 32) return false;

    bool bottom_up = (h > 0);
    int abs_h = std::abs(h);
    int bytes_per_pixel = bpp / 8;
    size_t row_stride = ((static_cast<size_t>(w) * bytes_per_pixel + 3) / 4) * 4;

    in.seekg(data_offset, std::ios::beg);
    std::vector<uint8_t> raw(row_stride * static_cast<size_t>(abs_h));
    in.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
    if (in.gcount() != static_cast<std::streamsize>(raw.size())) return false;

    img.w = w;
    img.h = abs_h;
    img.rgb.resize(static_cast<size_t>(w) * abs_h * 3);

    for (int y = 0; y < abs_h; ++y) {
        int src_y = bottom_up ? (abs_h - 1 - y) : y;
        const uint8_t* src_row = raw.data() + static_cast<size_t>(src_y) * row_stride;
        for (int x = 0; x < w; ++x) {
            const uint8_t* px = src_row + static_cast<size_t>(x) * bytes_per_pixel;
            size_t dst_idx = (static_cast<size_t>(y) * w + x) * 3;
            img.rgb[dst_idx + 0] = px[2];
            img.rgb[dst_idx + 1] = px[1];
            img.rgb[dst_idx + 2] = px[0];
        }
    }
    return true;
}

static bool load_image_any(const std::string& path, ImageRGB& img) {
    if (load_ppm(path, img)) return true;
    if (load_bmp(path, img)) return true;
    return false;
}

static void rgb_to_cells(
    const uint8_t* rgb,
    int src_w,
    int src_h,
    int cols,
    int rows,
    const Config& cfg,
    std::vector<Cell>& cells
) {
    cells.assign(static_cast<size_t>(cols) * rows, Cell{});
    if (cols <= 0 || rows <= 0 || src_w <= 0 || src_h <= 0) return;

    const int sample_h = cfg.halfblocks ? (rows * 2) : rows;
    const std::string& ramp = cfg.ramp.empty() ? std::string(" .:-=+*#%@") : cfg.ramp;

    auto sample_px = [&](int gx, int gy, uint8_t& r, uint8_t& g, uint8_t& b) {
        int sx = std::clamp((gx * src_w) / std::max(1, cols), 0, src_w - 1);
        int sy = std::clamp((gy * src_h) / std::max(1, sample_h), 0, src_h - 1);
        size_t idx = (static_cast<size_t>(sy) * src_w + sx) * 3;
        r = rgb[idx + 0];
        g = rgb[idx + 1];
        b = rgb[idx + 2];
    };

    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            Cell& c = cells[static_cast<size_t>(row) * cols + col];
            if (cfg.halfblocks) {
                uint8_t r0, g0, b0, r1, g1, b1;
                sample_px(col, row * 2, r0, g0, b0);
                sample_px(col, row * 2 + 1, r1, g1, b1);
                c.codepoint = 0x2580; // '▀' Upper Half Block
                c.fg_r = r0; c.fg_g = g0; c.fg_b = b0;
                c.bg_r = r1; c.bg_g = g1; c.bg_b = b1;
                c.has_bg = true;
            } else {
                uint8_t r, g, b;
                sample_px(col, row, r, g, b);
                double luma = (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255.0;
                size_t idx = static_cast<size_t>(std::clamp(luma, 0.0, 0.999999) * ramp.size());
                c.codepoint = static_cast<uint8_t>(ramp[idx]);
                if (cfg.truecolor) {
                    c.fg_r = r; c.fg_g = g; c.fg_b = b;
                } else {
                    c.fg_r = 215; c.fg_g = 220; c.fg_b = 225;
                }
                c.bg_r = 10; c.bg_g = 12; c.bg_b = 16;
                c.has_bg = false;
            }
        }
    }
}

static void text_lines_to_cells(
    const std::vector<std::string>& lines,
    int cols,
    int rows,
    const Config& cfg,
    std::vector<Cell>& cells
) {
    cells.assign(static_cast<size_t>(cols) * rows, Cell{});
    for (int r = 0; r < rows && r < static_cast<int>(lines.size()); ++r) {
        const std::string& line = lines[r];
        int c = 0;
        size_t i = 0;
        while (i < line.size() && c < cols) {
            uint8_t b0 = static_cast<uint8_t>(line[i]);
            uint32_t cp = ' ';
            size_t adv = 1;
            if (b0 < 0x80) {
                cp = b0;
                adv = 1;
            } else if ((b0 & 0xE0) == 0xC0 && i + 1 < line.size()) {
                cp = ((b0 & 0x1F) << 6) | (static_cast<uint8_t>(line[i + 1]) & 0x3F);
                adv = 2;
            } else if ((b0 & 0xF0) == 0xE0 && i + 2 < line.size()) {
                cp = ((b0 & 0x0F) << 12) |
                     ((static_cast<uint8_t>(line[i + 1]) & 0x3F) << 6) |
                     (static_cast<uint8_t>(line[i + 2]) & 0x3F);
                adv = 3;
            } else if ((b0 & 0xF8) == 0xF0 && i + 3 < line.size()) {
                cp = ((b0 & 0x07) << 18) |
                     ((static_cast<uint8_t>(line[i + 1]) & 0x3F) << 12) |
                     ((static_cast<uint8_t>(line[i + 2]) & 0x3F) << 6) |
                     (static_cast<uint8_t>(line[i + 3]) & 0x3F);
                adv = 4;
            }
            if (cp == '\r') {
                i += adv;
                continue;
            }
            if (cp == '\t') {
                int next_tab = std::min(cols, ((c / 4) + 1) * 4);
                while (c < next_tab) {
                    cells[static_cast<size_t>(r) * cols + c].codepoint = ' ';
                    cells[static_cast<size_t>(r) * cols + c].fg_r = 225;
                    cells[static_cast<size_t>(r) * cols + c].fg_g = 230;
                    cells[static_cast<size_t>(r) * cols + c].fg_b = 235;
                    ++c;
                }
                i += adv;
                continue;
            }
            Cell& cell = cells[static_cast<size_t>(r) * cols + c];
            cell.codepoint = cp;
            cell.fg_r = 225;
            cell.fg_g = 230;
            cell.fg_b = 235;
            cell.bg_r = 10;
            cell.bg_g = 12;
            cell.bg_b = 16;
            cell.has_bg = cfg.halfblocks;
            ++c;
            i += adv;
        }
    }
}

class ChildPipe {
public:
    pid_t pid = -1;
    int read_fd = -1;

    bool start_python(const std::string& script, int cols, int rows, int fps) {
        stop();
        int pipefd[2];
        if (pipe(pipefd) != 0) return false;

        pid_t p = fork();
        if (p < 0) {
            close(pipefd[0]);
            close(pipefd[1]);
            return false;
        }
        if (p == 0) {
            close(pipefd[0]);
            dup2(pipefd[1], STDOUT_FILENO);
            close(pipefd[1]);

            std::string cols_s = std::to_string(cols);
            std::string rows_s = std::to_string(rows);
            std::string fps_s  = std::to_string(fps);
            setenv("COLUMNS", cols_s.c_str(), 1);
            setenv("LINES", rows_s.c_str(), 1);
            setenv("ASCII_WP_COLS", cols_s.c_str(), 1);
            setenv("ASCII_WP_ROWS", rows_s.c_str(), 1);
            setenv("ASCII_WP_FPS", fps_s.c_str(), 1);

            execlp("python3", "python3", "-u", script.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }

        close(pipefd[1]);
        pid = p;
        read_fd = pipefd[0];
        return true;
    }

    bool start_ffmpeg(const std::string& video_path, int px_w, int px_h, int fps) {
        stop();
        int pipefd[2];
        if (pipe(pipefd) != 0) return false;

        pid_t p = fork();
        if (p < 0) {
            close(pipefd[0]);
            close(pipefd[1]);
            return false;
        }
        if (p == 0) {
            close(pipefd[0]);
            dup2(pipefd[1], STDOUT_FILENO);
            close(pipefd[1]);

            std::string vf = "fps=" + std::to_string(fps) +
                             ",scale=" + std::to_string(px_w) + ":" + std::to_string(px_h) +
                             ":flags=area";
            execlp(
                "ffmpeg", "ffmpeg",
                "-loglevel", "quiet",
                "-stream_loop", "-1",
                "-i", video_path.c_str(),
                "-vf", vf.c_str(),
                "-f", "rawvideo",
                "-pix_fmt", "rgb24",
                "-",
                static_cast<char*>(nullptr)
            );
            _exit(127);
        }

        close(pipefd[1]);
        pid = p;
        read_fd = pipefd[0];
        return true;
    }

    bool read_exact(uint8_t* dst, size_t n) {
        size_t got = 0;
        while (got < n && g_running.load()) {
            ssize_t r = read(read_fd, dst + got, n - got);
            if (r > 0) {
                got += static_cast<size_t>(r);
            } else if (r == 0) {
                return false;
            } else {
                if (errno == EINTR) continue;
                return false;
            }
        }
        return got == n;
    }

    void stop() {
        if (read_fd >= 0) {
            close(read_fd);
            read_fd = -1;
        }
        if (pid > 0) {
            kill(pid, SIGTERM);
            int status = 0;
            waitpid(pid, &status, 0);
            pid = -1;
        }
    }

    ~ChildPipe() { stop(); }
};

static void set_x11_wallpaper_hints(Display* dpy, Window win, bool desktop_hint) {
    if (desktop_hint) {
        Atom win_type = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
        Atom desktop_atom = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DESKTOP", False);
        if (win_type != None && desktop_atom != None) {
            XChangeProperty(
                dpy, win, win_type, XA_ATOM, 32,
                PropModeReplace, reinterpret_cast<unsigned char*>(&desktop_atom), 1
            );
        }
    }

    // Never take input focus
    XWMHints* hints = XAllocWMHints();
    if (hints) {
        hints->flags |= InputHint;
        hints->input = False;
        XSetWMHints(dpy, win, hints);
        XFree(hints);
    }

    XLowerWindow(dpy, win);
}

static void render_cells_to_drawable(
    Display* dpy,
    Drawable target,
    Visual* visual,
    Colormap cmap,
    XftFont* font,
    int char_w,
    int char_h,
    int cols,
    int rows,
    const std::vector<Cell>& cells
) {
    XftDraw* draw = XftDrawCreate(dpy, target, visual, cmap);
    if (!draw) return;

    // Clear background cleanly
    XftColor bg_default;
    XRenderColor rc_bg{0x0A0A, 0x0C0C, 0x1010, 0xFFFF};
    XftColorAllocValue(dpy, visual, cmap, &rc_bg, &bg_default);
    XftDrawRect(draw, &bg_default, 0, 0, cols * char_w, rows * char_h);

    for (int r = 0; r < rows; ++r) {
        int y = r * char_h;
        for (int c = 0; c < cols; ++c) {
            const Cell& cell = cells[static_cast<size_t>(r) * cols + c];
            int x = c * char_w;

            if (cell.has_bg) {
                XftColor cell_bg;
                XRenderColor rc{
                    static_cast<unsigned short>(cell.bg_r * 257),
                    static_cast<unsigned short>(cell.bg_g * 257),
                    static_cast<unsigned short>(cell.bg_b * 257),
                    0xFFFF
                };
                XftColorAllocValue(dpy, visual, cmap, &rc, &cell_bg);
                XftDrawRect(draw, &cell_bg, x, y, char_w, char_h);
                XftColorFree(dpy, visual, cmap, &cell_bg);
            }

            if (cell.codepoint != ' ') {
                XftColor cell_fg;
                XRenderColor rc{
                    static_cast<unsigned short>(cell.fg_r * 257),
                    static_cast<unsigned short>(cell.fg_g * 257),
                    static_cast<unsigned short>(cell.fg_b * 257),
                    0xFFFF
                };
                XftColorAllocValue(dpy, visual, cmap, &rc, &cell_fg);
                FcChar32 cp = cell.codepoint;
                XftDrawString32(draw, &cell_fg, font, x, y + font->ascent, &cp, 1);
                XftColorFree(dpy, visual, cmap, &cell_fg);
            }
        }
    }

    XftColorFree(dpy, visual, cmap, &bg_default);
    XftDrawDestroy(draw);
}

int main(int argc, char** argv) {
    Config cfg;
    Rect custom_geom;
    bool has_custom_geom = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto need_val = [&](const std::string& flag) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for " << flag << "\n";
                std::exit(1);
            }
            return argv[++i];
        };

        if (arg == "--help" || arg == "-h") {
            print_usage(argv[0]);
            return 0;
        } else if (arg == "--mode") {
            cfg.mode = need_val(arg);
        } else if (arg == "--input") {
            cfg.input = need_val(arg);
        } else if (arg == "--fps") {
            cfg.fps = std::max(1, std::atoi(need_val(arg).c_str()));
        } else if (arg == "--font") {
            cfg.font_name = need_val(arg);
        } else if (arg == "--ramp") {
            cfg.ramp = need_val(arg);
        } else if (arg == "--delim") {
            cfg.frame_delim = need_val(arg);
        } else if (arg == "--halfblocks") {
            cfg.halfblocks = true;
        } else if (arg == "--no-color") {
            cfg.truecolor = false;
        } else if (arg == "--no-desktop-hint") {
            cfg.desktop_hint = false;
        } else if (arg == "--geom") {
            has_custom_geom = parse_geom(need_val(arg), custom_geom);
        } else if (arg == "--debug") {
            cfg.debug = true;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            print_usage(argv[0]);
            return 1;
        }
    }

    if (cfg.input.empty()) {
        std::cerr << "Error: --input is required.\n";
        print_usage(argv[0]);
        return 1;
    }
    if (cfg.mode != "py" && cfg.mode != "img" && cfg.mode != "vid") {
        std::cerr << "Error: --mode must be py, img, or vid.\n";
        return 1;
    }

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        std::cerr << "Error: cannot open X11 display.\n";
        return 1;
    }

    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);
    Visual* visual = DefaultVisual(dpy, screen);
    Colormap cmap = DefaultColormap(dpy, screen);

    Rect area;
    if (has_custom_geom) {
        area = custom_geom;
    } else {
        area = {0, 0, DisplayWidth(dpy, screen), DisplayHeight(dpy, screen)};
    }

    XftFont* font = XftFontOpenName(dpy, screen, cfg.font_name.c_str());
    if (!font) {
        font = XftFontOpenName(dpy, screen, "monospace:size=10");
    }
    if (!font) {
        std::cerr << "Error: failed to open Xft font.\n";
        XCloseDisplay(dpy);
        return 1;
    }

    XGlyphInfo extents;
    XftTextExtentsUtf8(dpy, font, reinterpret_cast<const FcChar8*>("M"), 1, &extents);
    int char_w = std::max(4, static_cast<int>(extents.xOff));
    int char_h = std::max(6, font->ascent + font->descent);

    int cols = std::max(10, area.w / char_w);
    int rows = std::max(4, area.h / char_h);

    XSetWindowAttributes attrs;
    std::memset(&attrs, 0, sizeof(attrs));
    attrs.override_redirect = cfg.desktop_hint ? False : True;
    attrs.background_pixel = BlackPixel(dpy, screen);
    attrs.event_mask = ExposureMask | StructureNotifyMask;

    unsigned long valuemask = CWBackPixel | CWEventMask | (cfg.desktop_hint ? 0 : CWOverrideRedirect);
    Window win = XCreateWindow(
        dpy, root,
        area.x, area.y,
        static_cast<unsigned int>(area.w), static_cast<unsigned int>(area.h),
        0, DefaultDepth(dpy, screen), InputOutput, visual,
        valuemask, &attrs
    );

    set_x11_wallpaper_hints(dpy, win, cfg.desktop_hint);
    XMapWindow(dpy, win);
    XLowerWindow(dpy, win);
    XFlush(dpy);

    Pixmap backbuf = XCreatePixmap(
        dpy, win,
        static_cast<unsigned int>(area.w), static_cast<unsigned int>(area.h),
        static_cast<unsigned int>(DefaultDepth(dpy, screen))
    );

    std::vector<Cell> cells(static_cast<size_t>(cols) * rows);

    // Mode setup
    ImageRGB static_img;
    ChildPipe child;
    std::vector<uint8_t> vid_buf;
    std::vector<std::string> py_lines;
    std::string py_partial;
    bool py_stream_active = false;
    bool vid_stream_active = false;

    auto restart_source = [&]() {
        child.stop();
        py_lines.clear();
        py_partial.clear();
        py_stream_active = false;
        vid_stream_active = false;

        if (cfg.mode == "img") {
            if (!load_image_any(cfg.input, static_img)) {
                std::cerr << "Warning: failed to load image '" << cfg.input << "' (supports PPM P3/P6 and BMP).\n";
            }
            rgb_to_cells(static_img.rgb.data(), static_img.w, static_img.h, cols, rows, cfg, cells);
        } else if (cfg.mode == "py") {
            py_stream_active = child.start_python(cfg.input, cols, rows, cfg.fps);
            if (!py_stream_active) {
                std::cerr << "Warning: failed to launch python script '" << cfg.input << "'.\n";
            }
        } else if (cfg.mode == "vid") {
            int px_w = cols;
            int px_h = cfg.halfblocks ? (rows * 2) : rows;
            vid_buf.resize(static_cast<size_t>(px_w) * px_h * 3);
            vid_stream_active = child.start_ffmpeg(cfg.input, px_w, px_h, cfg.fps);
            if (!vid_stream_active) {
                std::cerr << "Warning: failed to launch ffmpeg for '" << cfg.input << "'.\n";
            }
        }
    };

    restart_source();

    auto redraw_now = [&]() {
        render_cells_to_drawable(dpy, backbuf, visual, cmap, font, char_w, char_h, cols, rows, cells);
        XCopyArea(
            dpy, backbuf, win, DefaultGC(dpy, screen),
            0, 0, static_cast<unsigned int>(area.w), static_cast<unsigned int>(area.h),
            0, 0
        );
        XLowerWindow(dpy, win);
        XFlush(dpy);
    };

    redraw_now();

    const auto frame_duration = std::chrono::milliseconds(1000 / std::max(1, cfg.fps));

    while (g_running.load()) {
        auto t0 = std::chrono::steady_clock::now();

        bool size_changed = false;
        while (XPending(dpy) > 0) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == Expose) {
                XCopyArea(
                    dpy, backbuf, win, DefaultGC(dpy, screen),
                    0, 0, static_cast<unsigned int>(area.w), static_cast<unsigned int>(area.h),
                    0, 0
                );
                XFlush(dpy);
            } else if (ev.type == ConfigureNotify && !has_custom_geom) {
                int nw = ev.xconfigure.width;
                int nh = ev.xconfigure.height;
                if (nw > 0 && nh > 0 && (nw != area.w || nh != area.h)) {
                    area.w = nw;
                    area.h = nh;
                    cols = std::max(10, area.w / char_w);
                    rows = std::max(4, area.h / char_h);
                    XFreePixmap(dpy, backbuf);
                    backbuf = XCreatePixmap(
                        dpy, win,
                        static_cast<unsigned int>(area.w), static_cast<unsigned int>(area.h),
                        static_cast<unsigned int>(DefaultDepth(dpy, screen))
                    );
                    size_changed = true;
                }
            }
        }

        if (size_changed) {
            restart_source();
        }

        bool frame_updated = size_changed;

        if (cfg.mode == "py" && py_stream_active) {
            char buf[4096];
            ssize_t n = read(child.read_fd, buf, sizeof(buf));
            if (n > 0) {
                py_partial.append(buf, static_cast<size_t>(n));
                size_t pos = 0;
                while (true) {
                    size_t nl = py_partial.find('\n', pos);
                    if (nl == std::string::npos) break;
                    std::string line = py_partial.substr(pos, nl - pos);
                    pos = nl + 1;
                    if (line == cfg.frame_delim) {
                        text_lines_to_cells(py_lines, cols, rows, cfg, cells);
                        py_lines.clear();
                        frame_updated = true;
                    } else {
                        py_lines.push_back(std::move(line));
                    }
                }
                py_partial.erase(0, pos);
            } else if (n == 0) {
                // Restart script if it exits cleanly
                restart_source();
            }
        } else if (cfg.mode == "vid" && vid_stream_active) {
            if (!vid_buf.empty() && child.read_exact(vid_buf.data(), vid_buf.size())) {
                int px_w = cols;
                int px_h = cfg.halfblocks ? (rows * 2) : rows;
                rgb_to_cells(vid_buf.data(), px_w, px_h, cols, rows, cfg, cells);
                frame_updated = true;
            } else {
                restart_source();
            }
        }

        if (frame_updated) {
            redraw_now();
        }

        auto elapsed = std::chrono::steady_clock::now() - t0;
        if (elapsed < frame_duration) {
            std::this_thread::sleep_for(frame_duration - elapsed);
        }
    }

    child.stop();
    XFreePixmap(dpy, backbuf);
    XDestroyWindow(dpy, win);
    XftFontClose(dpy, font);
    XCloseDisplay(dpy);
    return 0;
}
