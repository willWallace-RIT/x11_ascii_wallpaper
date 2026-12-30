# wallpaper

 machine learning starter code to begin with


A lightweight C++17 / X11 (`Xlib` + `Xft`) wallpaper host for **i3** (and other X11 WMs) that renders:
- **`py` mode**: Live stdout frames from a Python script (`python3 -u <script.py>`) delimited by `---FRAME---`.
- **`img` mode**: Static image rendering (PPM P3/P6 and BMP) mapped to ASCII ramps or Unicode upper half-blocks (`▀`).
- **`vid` mode**: Live video stream decoded via `ffmpeg` (`-f rawvideo -pix_fmt rgb24`) into ASCII or half-block grids.

## Build Dependencies (Arch / Debian / Ubuntu)

- **Arch Linux:** `sudo pacman -S base-devel libx11 libxft fontconfig pkgconf ffmpeg python`
- **Debian/Ubuntu:** `sudo apt install build-essential libx11-dev libxft-dev libfontconfig1-dev pkg-config ffmpeg python3`

## Build

```bash
make
```

## Usage with i3

Run a Python ASCII animation:

```bash
./ascii-wallpaper --mode py --input examples/plasma_anim.py --fps 15 --font "Monospace:size=10"
```

Run a static image with Unicode half-blocks:

```bash
./ascii-wallpaper --mode img --input examples/gradient.ppm --halfblocks
```

Run a video file via `ffmpeg`:

```bash
./ascii-wallpaper --mode vid --input /path/to/video.mp4 --fps 15 --halfblocks
```

Add to `~/.config/i3/config`:

```ini
exec_always --no-startup-id pkill -f ascii-wallpaper || true
exec_always --no-startup-id /path/to/x11-ascii-wallpaper/ascii-wallpaper --mode py --input /path/to/x11-ascii-wallpaper/examples/plasma_anim.py --fps 15
```
