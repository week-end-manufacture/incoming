#include "common.h"
#include "banner.h"
#include "version.h"

/* Start-up banner: the incoming icon (a folder holding two linked nodes)
 * next to the name. Colour terminals get the icon as half-block pixels,
 * two pixels per character; others get the outline drawing.
 * Pixels: T tile, B folder back, F folder front, N big node, H its shine,
 * L link, S small node, . transparent. */
static const char *const banner_pixels[] = {
    "..TTTTTTTTTTTTTTTTTTTTTTTTTT..",
    ".TTTTTTTTTTTTTTTTTTTTTTTTTTTT.",
    "TTTTTTTTTTTTTTTTTTTTTTTTTTTTTT",
    "TTTTTTTTTTTTTTTTTTTTTTTTTTTTTT",
    "TTTTBBBBBBBBBTTTTTTTTTTTTTTTTT",
    "TTTBBBBBBBBBBBTTTTTTTTTTTTTTTT",
    "TTTBBBBNNNNNBBTTTTTTTTTTTTTTTT",
    "TTTBBBNHHNNNNFFFFFFFFFFFFFTTTT",
    "TTTBBNNHHNNNNNFFFFFFFFFFFFFTTT",
    "TTTBBNNNNNNNNNFFFFFFFFFFFFFTTT",
    "TTTBBNNNNNNNNNFFFFFFFFFFFFFTTT",
    "TTTBBNNNNNNNNNFFFFFFFFFFFFFTTT",
    "TTTBBBNNNNNNNLLFFFFFFFFFFFFTTT",
    "TTTBBBFNNNNNLLLLLFFFFFFFFFFTTT",
    "TTTBBBFFFFFFFFLLLLFFFFFFFFFTTT",
    "TTTBBBFFFFFFFFFLLLLSSSFFFFFTTT",
    "TTTBBBFFFFFFFFFFFLSSSSSFFFFTTT",
    "TTTBBBFFFFFFFFFFFFSSSSSFFFFTTT",
    "TTTBBBFFFFFFFFFFFFSSSSSFFFFTTT",
    "TTTBBBFFFFFFFFFFFFFSSSFFFFFTTT",
    "TTTBBBFFFFFFFFFFFFFFFFFFFFFTTT",
    "TTTBBBFFFFFFFFFFFFFFFFFFFFFTTT",
    "TTTBBBFFFFFFFFFFFFFFFFFFFFFTTT",
    "TTTTTTTTTTTTTTTTTTTTTTTTTTTTTT",
    ".TTTTTTTTTTTTTTTTTTTTTTTTTTTT.",
    "..TTTTTTTTTTTTTTTTTTTTTTTTTT..",
};
static const char *const banner_outline[] = {
    "╭────────────────────────────╮",
    "│                            │",
    "│                            │",
    "│   ┌─▄█████▄──┐             │",
    "│   │█████████ └─────────┐   │",
    "│   │█████████           │   │",
    "│   │ ▀████████▄▄        │   │",
    "│   │         ▀███▄▄▄▄   │   │",
    "│   │            ▀█████  │   │",
    "│   │             ▀███▀  │   │",
    "│   └────────────────────┘   │",
    "│                            │",
    "╰────────────────────────────╯",
};
static const char *const banner_word[] = {
    "▀                        ▀",
    "█ █▀▀▄ ▄▀▀▀ ▄▀▀▄ █▀▀▄▀▀▄ █ █▀▀▄ ▄▀▀█",
    "█ █  █ █    █  █ █  █  █ █ █  █ █  █",
    "█ █  █ ▀▄▄▄ ▀▄▄▀ █  █  █ █ █  █ ▀▄▄█",
    "                                ▄▄▄▀",
};
#define BANNER_ROWS (sizeof(banner_outline) / sizeof(banner_outline[0]))
#define BANNER_ICON_COLS 30
#define BANNER_WORD_ROWS (sizeof(banner_word) / sizeof(banner_word[0]))
#define BANNER_WORD_COLS 36
#define BANNER_WORD_TOP 2
#define BANNER_WIDTH 80

typedef enum { COLOR_NONE, COLOR_256, COLOR_24BIT } ColorMode;

typedef struct {
    int r, g, b;
} Rgb;

static Rgb rgb_mix(Rgb a, Rgb b, double t)
{
    Rgb c;
    c.r = (int)(a.r + (b.r - a.r) * t + 0.5);
    c.g = (int)(a.g + (b.g - a.g) * t + 0.5);
    c.b = (int)(a.b + (b.b - a.b) * t + 0.5);
    return c;
}

static int cube_level(int v)
{
    static const int levels[] = {0, 95, 135, 175, 215, 255};
    int best = 0;
    int i;
    for (i = 1; i < 6; i++) {
        if (abs(levels[i] - v) < abs(levels[best] - v)) best = i;
    }
    return best;
}

/* layer is 38 for the foreground and 48 for the background. */
static void set_color(ColorMode mode, int layer, Rgb c)
{
    if (mode == COLOR_24BIT) {
        printf("\033[%d;2;%d;%d;%dm", layer, c.r, c.g, c.b);
    } else {
        printf("\033[%d;5;%dm", layer,
               16 + 36 * cube_level(c.r) + 6 * cube_level(c.g) + cube_level(c.b));
    }
}

/* The tile runs green, blue and red like the icon: each corner has its own
 * colour and the tile fades to deep blue away from the corners. With only
 * 256 colours a smooth fade turns blotchy, so it is cut into three bands. */
static Rgb tile_color(int x, int y, ColorMode mode)
{
    const Rgb corners[4] = {{30, 175, 130}, {190, 70, 70}, {165, 60, 100}, {30, 175, 135}};
    const Rgb blue = {45, 60, 175};
    double u = (double)x / (BANNER_ICON_COLS - 1);
    double v = (double)y / (2 * BANNER_ROWS - 1);
    double w[4];
    double r = 0, g = 0, b = 0, strongest = 0;
    Rgb c;
    int i, nearest = 0;
    w[0] = (1 - u) * (1 - v);
    w[1] = u * (1 - v);
    w[2] = (1 - u) * v;
    w[3] = u * v;
    for (i = 0; i < 4; i++) {
        r += w[i] * corners[i].r;
        g += w[i] * corners[i].g;
        b += w[i] * corners[i].b;
        if (w[i] > strongest) {
            strongest = w[i];
            nearest = i;
        }
    }
    c.r = (int)r;
    c.g = (int)g;
    c.b = (int)b;
    if (mode == COLOR_256) {
        c = corners[nearest];
        return strongest > 0.75 ? c : strongest > 0.6 ? rgb_mix(c, blue, 0.5) : blue;
    }
    return rgb_mix(c, blue, strongest > 0.5 ? 2.0 * (1.0 - strongest) : 1.0);
}

/* Returns 0 for a transparent pixel. */
static int pixel_color(int x, int y, ColorMode mode, Rgb *out)
{
    static const Rgb back = {150, 195, 250};
    static const Rgb front = {100, 120, 205};
    static const Rgb node = {255, 55, 15};
    static const Rgb highlight = {255, 160, 120};
    static const Rgb small_node = {255, 130, 85};
    static const Rgb link = {255, 105, 75};
    switch (banner_pixels[y][x]) {
    case 'T': *out = tile_color(x, y, mode); return 1;
    case 'B': *out = back; return 1;
    case 'F': *out = front; return 1;
    case 'N': *out = node; return 1;
    case 'H': *out = highlight; return 1;
    case 'S': *out = small_node; return 1;
    case 'L': *out = link; return 1;
    default: return 0;
    }
}

static void print_icon_row(int row, ColorMode mode)
{
    int x;
    if (mode == COLOR_NONE) {
        fputs(banner_outline[row], stdout);
        return;
    }
    for (x = 0; x < BANNER_ICON_COLS; x++) {
        Rgb top, bottom;
        int has_top = pixel_color(x, 2 * row, mode, &top);
        int has_bottom = pixel_color(x, 2 * row + 1, mode, &bottom);
        if (has_top && has_bottom) {
            set_color(mode, 38, top);
            set_color(mode, 48, bottom);
            fputs("▀", stdout);
        } else if (has_top || has_bottom) {
            fputs("\033[49m", stdout);
            set_color(mode, 38, has_top ? top : bottom);
            fputs(has_top ? "▀" : "▄", stdout);
        } else {
            fputs("\033[0m ", stdout);
        }
    }
    fputs("\033[0m", stdout);
}

static Rgb word_color(int col)
{
    const Rgb from = {120, 185, 255};
    const Rgb middle = {175, 135, 240};
    const Rgb to = {255, 125, 85};
    double t = (double)col / (BANNER_WORD_COLS - 1);
    return t < 0.5 ? rgb_mix(from, middle, t * 2) : rgb_mix(middle, to, t * 2 - 1);
}

/* The name, coloured from blue to orange across its width. */
static void print_word_row(const char *art, ColorMode mode)
{
    const unsigned char *p = (const unsigned char *)art;
    int col = 0;
    while (*p != '\0') {
        int len = *p < 0x80 ? 1 : *p < 0xE0 ? 2 : *p < 0xF0 ? 3 : 4;
        if (mode != COLOR_NONE && *p != ' ') set_color(mode, 38, word_color(col));
        fwrite(p, 1, (size_t)len, stdout);
        p += len;
        col++;
    }
    if (mode != COLOR_NONE) fputs("\033[0m", stdout);
}

static int terminal_columns(void)
{
    struct winsize size;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0) return size.ws_col;
    return 0;
}

/* Shown when a run starts. Pipes, logs and windows narrower than the banner
 * get the plain version line; NO_COLOR or TERM=dumb get the outline icon. */
void print_banner(void)
{
    const char *term = getenv("TERM");
    const char *colorterm = getenv("COLORTERM");
    const char *no_color = getenv("NO_COLOR");
    ColorMode mode = COLOR_256;
    size_t row;

    if (!isatty(STDOUT_FILENO) || terminal_columns() < BANNER_WIDTH) {
        printf("\nincoming version %s, built with C\n", INCOMING_VERSION);
        return;
    }
    if ((no_color != NULL && no_color[0] != '\0') || term == NULL || strcmp(term, "dumb") == 0) {
        mode = COLOR_NONE;
    } else if (colorterm != NULL &&
               (strstr(colorterm, "truecolor") != NULL || strstr(colorterm, "24bit") != NULL)) {
        mode = COLOR_24BIT;
    }
    putchar('\n');
    for (row = 0; row < BANNER_ROWS; row++) {
        fputs("  ", stdout);
        print_icon_row((int)row, mode);
        if (row >= BANNER_WORD_TOP && row < BANNER_WORD_TOP + BANNER_WORD_ROWS) {
            fputs("    ", stdout);
            print_word_row(banner_word[row - BANNER_WORD_TOP], mode);
        } else if (row == 8) {
            printf(mode != COLOR_NONE ? "    \033[1mincoming version %s, built with C\033[0m" : "    incoming version %s, built with C",
                   INCOMING_VERSION);
        } else if (row == 9) {
            printf(mode != COLOR_NONE ? "    \033[2m%s\033[0m" : "    %s",
                   "convert images and videos, extract archives");
        } else if (row == 11) {
            printf(mode != COLOR_NONE ? "    \033[2mMade by %s\033[0m" : "    Made by %s",
                   INCOMING_VENDOR);
        } else if (row == 12) {
            printf(mode != COLOR_NONE ? "    \033[2m%s\033[0m" : "    %s",
                   &INCOMING_HOMEPAGE[sizeof("https://") - 1]);
        }
        putchar('\n');
    }
    putchar('\n');
}
