/* kwm config.h — правь и пересобирай (make) */

#define MOD            Mod4Mask      /* Alt; Mod4Mask = Super */

/* окна */
#define BORDER_SIZE    2
#define BORDER_COLOR   "#3c351f"     /* один цвет для активного и неактивного */
#define GAP_SIZE       4             /* отступы между окнами и от краёв (0 = без) */

/* раскладка окон */
#define MFACT          0.55f         /* доля ширины под master-колонку */
#define NMASTER        1             /* сколько окон в master-колонке */

/* бар */
#define SHOW_BAR       1
#define BAR_BOTTOM     0             /* 0 = сверху, 1 = снизу; после изменения пересобрать */
#define SHOW_TITLE     1             /* заголовок активного окна */
#define BAR_FONT       "Go Mono:size=10"
#define BAR_BG         "#6f7485"
#define BAR_FG         "#3c351f"
#define BAR_SEL_BG     "#3c351f"
#define BAR_SEL_FG     "#6f7485"
#define BAR_PAD        6             /* горизонтальные отступы вокруг текста */
#define TRAY_SPACING   4             /* промежуток между иконками трея */
#define CLOCK_FMT      "%H:%M"       /* только время, без даты */

/* команды виджетов: PipeWire/WirePlumber (для ALSA можно заменить на amixer) */
#define VOL_GET        "wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>/dev/null"
#define VOL_UP         "wpctl set-volume -l 1.5 @DEFAULT_AUDIO_SINK@ 5%+"
#define VOL_DOWN       "wpctl set-volume @DEFAULT_AUDIO_SINK@ 5%-"
#define VOL_MUTE       "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle"
#define VOL_MIXER      "pavucontrol"
#define MIC_GET        "wpctl get-volume @DEFAULT_AUDIO_SOURCE@ 2>/dev/null"
#define MIC_UP         "wpctl set-volume @DEFAULT_AUDIO_SOURCE@ 5%+"
#define MIC_DOWN       "wpctl set-volume @DEFAULT_AUDIO_SOURCE@ 5%-"
#define MIC_MUTE       "wpctl set-mute @DEFAULT_AUDIO_SOURCE@ toggle"
#define MIC_MIXER      "pavucontrol"
#define BRI_UP         "brightnessctl -q set 5%+"
#define BRI_DOWN       "brightnessctl -q set 5%-"

static const char *termcmd[] = { "st", NULL };

/* Виджеты — включение, положение и порядок задаются здесь; после изменения пересобрать.
 *   enabled  — 1 включён, 0 выключен
 *   pos      — LEFT / CENTER / RIGHT (порядок внутри зоны = порядок в этом массиве)
 *   interval — период обновления, сек (0 = на каждой итерации)
 * Виджет без данных (нет батареи, подсветки и т.п.) просто не рисуется. */
static Widget widgets[] = {
    /* name        enabled pos     interval update        click */
    { "clock",      1,     CENTER, 1,  w_clock,      NULL         },
    { "status",     1,     RIGHT,  1,  w_status,     NULL         },
    { "volume",     1,     RIGHT,  2,  w_volume,     c_volume     },
    { "mic",        1,     RIGHT,  2,  w_mic,        c_mic        },
    { "kbd",        1,     RIGHT,  1,  w_kbd,        c_kbd        },
    { "cpu",        1,     RIGHT,  2,  w_cpu,        NULL         },
    { "mem",        1,     RIGHT,  3,  w_mem,        NULL         },
    { "brightness", 0,     RIGHT,  3,  w_brightness, c_brightness },
    { "battery",    0,     RIGHT, 10,  w_battery,    NULL         },
};

#define TAGKEYS(KEY, N) \
    { MOD,             KEY, view,      { .i = N } }, \
    { MOD|ShiftMask,   KEY, movetotag, { .i = N } },

static const Key keys[] = {
    { MOD,           XK_Return, spawn,       { .com = termcmd } },
    { MOD,           XK_r,      runprompt,    { 0 } },
    { MOD,           XK_w,      killclient,  { 0 } },
    { MOD,           XK_f,      togglefs,    { 0 } },
    { MOD|ShiftMask, XK_space,  togglefloat, { 0 } },
    { MOD|ShiftMask, XK_Return, zoom,        { 0 } },
    { MOD,           XK_h,      changemfact, { .i = -5 } },
    { MOD,           XK_l,      changemfact, { .i = +5 } },
    { MOD,           XK_i,      incmaster,   { .i = +1 } },
    { MOD,           XK_d,      incmaster,   { .i = -1 } },
    { MOD,           XK_j,      focusnext,   { .i = +1 } },
    { MOD,           XK_k,      focusnext,   { .i = -1 } },
    { MOD,           XK_Tab,    focusnext,   { .i = +1 } },
    { MOD|ShiftMask, XK_Tab,    focusnext,   { .i = -1 } },
    { MOD,           XK_b,      togglebar,   { 0 } },
    { MOD|ShiftMask, XK_b,      togglebarpos,{ 0 } },
    { MOD,           XK_comma,  focusmon,    { 0 } },
    { MOD|ShiftMask, XK_comma,  movemon,     { 0 } },
    { MOD|ShiftMask, XK_r,      rescan,      { 0 } },
    { MOD|ShiftMask, XK_q,      quit,        { 0 } },
    TAGKEYS(XK_1, 0) TAGKEYS(XK_2, 1) TAGKEYS(XK_3, 2)
    TAGKEYS(XK_4, 3) TAGKEYS(XK_5, 4) TAGKEYS(XK_6, 5)
    TAGKEYS(XK_7, 6) TAGKEYS(XK_8, 7) TAGKEYS(XK_9, 8)
};
