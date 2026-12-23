# X11MD

![](./x11md.jpeg)
A lightweight fast C++20 Markdown reader rendered directly through X11 and Xft \
It has its own parser and layout/rendering pipeline \
No browser engine, Qt, GTK, CMake, or external Markdown parser.

## Build dependencies

Required:

- C++20 compiler, GNU Make, pkg-config
- X11, Xft, FreeType, Fontconfig
- FFmpeg
- libcurl (HTTP/HTTPS image fetching)

### Fedora

```sh
sudo dnf install gcc-c++ make pkgconf-pkg-config \
    libX11-devel libXft-devel freetype-devel fontconfig-devel \
    ffmpeg-free-devel libcurl-devel
```

### Arch Linux

```sh
sudo pacman -S --needed base-devel pkgconf libx11 libxft \
    fontconfig freetype2 ffmpeg curl
```

### Build and run

```sh
make -j$(nproc)
./x11md README.md
```

`make info` displays the FFmpeg library versions used for image decoding. `make clean` removes build outputs. `make install` installs to `/usr/local/bin` by default; set `PREFIX` to change the destination.

## Controls

| Key / action | Result |
|---|---|
| `/` or `Ctrl+F` | Open incremental search |
| Type / Backspace | Update search and jump to the first result |
| `Enter` / `Shift+Enter` | Next / previous result |
| `F3` / `Shift+F3` | Next / previous result |
| `F5` | Reload the current Markdown file from disk |
| Click `Aa` | Toggle case-insensitive search (enabled by default) |
| `Escape` | Close search or clear selection |
| Mouse drag | Select text; release publishes PRIMARY selection |
| `Ctrl+C` | Copy selection to CLIPBOARD and PRIMARY |
| `Ctrl++` / `Ctrl+-` | Zoom in / out |
| `Ctrl+mouse wheel` | Zoom in / out |
| `Ctrl+0` | Reset zoom to 100% |
| Mouse wheel / arrows | Scroll |
| `PageUp` / `PageDown` | Scroll by approximately one viewport |
| Drag scrollbar | Jump through the document; percentage is shown below the track |
| Click link | Open through `xdg-open` |

| Feature | Current status |
|---|---|
| ATX and Setext headings | Supported |
| Paragraphs and thematic breaks | Supported |
| Fenced and indented code blocks | Supported |
| Inline code spans | Supported |
| Emphasis, strong, combined emphasis | Basic support |
| GFM strikethrough | Supported |
| Blockquotes | Basic, single-level handling |
| Ordered and unordered lists | Basic; nested continuation/loose-list rules are incomplete |
| GFM task-list markers | Supported as display text |
| GFM pipe tables and left/center/right alignment | Supported; compact fixed-column layout |
| Inline links and reference links | Basic support |
| URI autolinks (`<https://...>`) | Supported |
| Bare URL/email linkification | Not implemented |
| Inline and standalone images | Decoded; inline images currently occupy their own visual row rather than flowing between surrounding words |
| HTML formatting tags and `<br>` | Common subset supported |
| HTML `<img>` block elements | Supported |
| General raw HTML blocks / browser-equivalent HTML | Not implemented; this is not an HTML browser |
| Common and numeric HTML entities | Common subset supported; not the complete HTML5 entity table |
| Hard line breaks | Supported |
| Footnotes, abbreviations, definition lists, math, custom markdown-it plugins | Not implemented |
| Full CommonMark/GFM conformance suite | Not yet passed |

This is a fast native reader with a growing Markdown implementation, not a claim of complete CommonMark/GFM conformance. Correct handling of delimiter flanking, nested list continuation, all link destination/title edge cases, full HTML block rules, the complete HTML5 entity table, reference-image edge cases, Unicode case folding, and large ICC/color-profile image workflows still need implementation and tests.

## Notes

- Search case folding is currently ASCII-oriented; UTF-8 text selection avoids splitting common multibyte code points, but full grapheme-cluster editing is not implemented.
- Clipboard transfers use X11 selection ownership and UTF8_STRING/TEXT/STRING targets. The INCR protocol for extremely large selections is not implemented yet.
- Local image paths are resolved relative to the Markdown file. HTTP/HTTPS image URLs are fetched with libcurl, including redirects and TLS. Downloads are limited to 64 MiB and use connection/total timeouts; decoded images are cached for the document session.

![](./screenshot.png)
![](./screenshot2.png)