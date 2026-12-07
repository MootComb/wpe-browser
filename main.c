#include <wpe/webkit.h>
#include <jsc/jsc.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Debug logging
// Set DEBUG to 1 at compile time (-DDEBUG=1) or edit this line.
// All DBG_* macros collapse to nothing when DEBUG == 0.
#ifndef DEBUG
#define DEBUG 0
#endif

#if DEBUG
#define DBG(...)  g_print("[DBG] " __VA_ARGS__)
#define DBG_CTX(...) g_print("[DBG/ctx] " __VA_ARGS__)
#define DBG_KEY(...) g_print("[DBG/key] " __VA_ARGS__)
#else
#define DBG(...)     do { } while (0)
#define DBG_CTX(...) do { } while (0)
#define DBG_KEY(...) do { } while (0)
#endif

// Portability shim: older WPEPlatform exposes the Meta modifier as
// WPE_MODIFIER_KEYBOARD_SUPER, newer versions use WPE_MODIFIER_KEYBOARD_META.
// Normalize to WPE_MODIFIER_KEYBOARD_META so the rest of the code only uses one name.
#ifndef WPE_MODIFIER_KEYBOARD_META
#ifdef WPE_MODIFIER_KEYBOARD_SUPER
#define WPE_MODIFIER_KEYBOARD_META WPE_MODIFIER_KEYBOARD_SUPER
#define WPE_HAS_META_MODIFIER 1
#endif
#else
#define WPE_HAS_META_MODIFIER 1
#endif

#ifndef WPE_HAS_META_MODIFIER
// Neither META nor SUPER is available - Super/Meta combos will be ignored.
#define WPE_HAS_META_MODIFIER 0
#endif

// Context menu action ids. Shared between C and JS (see buildItems in
// ctxMenuScript). These are our own ids, not WebKit's enum, so they never
// clash with WEBKIT_CONTEXT_MENU_ACTION_*.
typedef enum {
    CTX_ACTION_NONE        = 0,
    CTX_ACTION_OPEN_LINK   = 1,
    CTX_ACTION_COPY_LINK   = 2,
    CTX_ACTION_OPEN_IMAGE  = 3,
    CTX_ACTION_COPY_IMAGE  = 4,
    CTX_ACTION_GO_BACK     = 5,
    CTX_ACTION_GO_FORWARD  = 6,
    CTX_ACTION_RELOAD      = 7,
    CTX_ACTION_STOP        = 8,
    CTX_ACTION_INSPECT     = 12,
    CTX_ACTION_SELECT_ALL  = 13,
} CtxAction;

// Global application state
static const char *defaultTitle = "WPEPlatform";
static char **uriArguments = NULL;
static gboolean fullscreenMode = FALSE;
static guint windowWidth = 0;
static guint windowHeight = 0;

// WebKitSettings values exposed via CLI
static gboolean developerExtras = TRUE;    // --enable-devtools / --no-devtools
static gboolean webglEnabled = TRUE;       // --enable-webgl / --no-webgl
static gboolean jsEnabled = TRUE;          // --enable-javascript / --no-javascript
static gboolean webAudioEnabled = TRUE;    // --enable-webaudio / --no-webaudio
static gboolean mediaStreamEnabled = TRUE; // --enable-mediastream / --no-mediastream

// HTML context menu toggle (enabled by default)
static gboolean contextMenuEnabled = TRUE; // --no-contextmenu

// Text selection toggle (enabled by default)
static gboolean textSelectionEnabled = TRUE; // --no-text-selection

// Configurable hotkeys as strings (parsed in onViewEvent)
static gchar *hkQuit = NULL;         // --hotkey-quit
static gchar *hkReload = NULL;       // --hotkey-reload
static gchar *hkInspector = NULL;    // --hotkey-inspector
static gchar *hkBack = NULL;         // --hotkey-back
static gchar *hkForward = NULL;      // --hotkey-forward
static gchar *hkFullscreen = NULL;   // --hotkey-fullscreen
static gchar *hkEscape = NULL;       // --hotkey-escape

// Hotkey disabled mask - each built-in hotkey owns one bit.
// Defined as unsigned constants so that ~HK_* is always a guint expression
// and never triggers -Wsign-conversion warnings.
typedef enum {
    HK_QUIT       = 1u << 0,
    HK_RELOAD     = 1u << 1,
    HK_INSPECTOR  = 1u << 2,
    HK_BACK       = 1u << 3,
    HK_FORWARD    = 1u << 4,
    HK_FULLSCREEN = 1u << 5,
    HK_ESCAPE     = 1u << 6,
    HK_ALL        = 0x7fu,
} HotkeyFlags;

static guint disabledHotkeys = 0;

// --block-modifiers splits entries into two kinds:
//   - bare modifiers ("ctrl", "shift", "alt", "super") -> blockedModifiers mask;
//   - full combos ("Alt+F4", "Ctrl+Shift+G", "F1")    -> blockedHotkeys list.
// Both are applied inside onViewEvent before WebKit sees the event.
static guint blockedModifiers = 0;
static GPtrArray *blockedHotkeys = NULL;

// Saved WebView for action dispatch from JS.
static WebKitWebView *savedWebView = NULL;

// Parsed hotkey combination
typedef struct {
    gboolean valid;      // whether the string was parsed successfully
    guint modifiers;     // bitmask of WPE_MODIFIER_KEYBOARD_*
    guint keyval;        // WPE_KEY_*
} HotkeyCombo;

// Parse a string like "Ctrl+Shift+Q" into a HotkeyCombo.
static HotkeyCombo parseHotkey(const gchar *str) {
    HotkeyCombo hk = { FALSE, 0, 0 };
    if (!str || !*str)
        return hk;

    gchar **parts = g_strsplit(str, "+", -1);
    if (!parts)
        return hk;

    guint mods = 0;
    guint keyval = 0;
    guint n = g_strv_length(parts);

    for (guint i = 0; i < n; i++) {
        gchar *tok = g_strstrip(parts[i]);
        if (!*tok)
            continue;

        if (g_ascii_strcasecmp(tok, "Ctrl") == 0 ||
            g_ascii_strcasecmp(tok, "Control") == 0) {
            mods |= WPE_MODIFIER_KEYBOARD_CONTROL;
        } else if (g_ascii_strcasecmp(tok, "Shift") == 0) {
            mods |= WPE_MODIFIER_KEYBOARD_SHIFT;
        } else if (g_ascii_strcasecmp(tok, "Alt") == 0) {
            mods |= WPE_MODIFIER_KEYBOARD_ALT;
        } else if (g_ascii_strcasecmp(tok, "Super") == 0 ||
                   g_ascii_strcasecmp(tok, "Meta") == 0) {
#if WPE_HAS_META_MODIFIER
            mods |= WPE_MODIFIER_KEYBOARD_META;
#endif
        } else {
            if (i != n - 1) {
                g_strfreev(parts);
                return hk;
            }
            if (g_ascii_strcasecmp(tok, "Escape") == 0 ||
                g_ascii_strcasecmp(tok, "Esc") == 0) {
                keyval = WPE_KEY_Escape;
            } else if (g_ascii_strcasecmp(tok, "Space") == 0) {
                keyval = WPE_KEY_space;
            } else if (g_ascii_strcasecmp(tok, "Left") == 0) {
                keyval = WPE_KEY_Left;
            } else if (g_ascii_strcasecmp(tok, "Right") == 0) {
                keyval = WPE_KEY_Right;
            } else if (g_ascii_strcasecmp(tok, "Up") == 0) {
                keyval = WPE_KEY_Up;
            } else if (g_ascii_strcasecmp(tok, "Down") == 0) {
                keyval = WPE_KEY_Down;
            } else if (g_ascii_strcasecmp(tok, "Tab") == 0) {
                keyval = WPE_KEY_Tab;
            } else if (g_ascii_strcasecmp(tok, "Enter") == 0 ||
                       g_ascii_strcasecmp(tok, "Return") == 0) {
                keyval = WPE_KEY_Return;
            } else if (g_ascii_strcasecmp(tok, "BackSpace") == 0) {
                keyval = WPE_KEY_BackSpace;
            } else if (g_ascii_strcasecmp(tok, "Delete") == 0) {
                keyval = WPE_KEY_Delete;
            } else if (g_ascii_strcasecmp(tok, "Home") == 0) {
                keyval = WPE_KEY_Home;
            } else if (g_ascii_strcasecmp(tok, "End") == 0) {
                keyval = WPE_KEY_End;
            } else if (g_ascii_strcasecmp(tok, "PageUp") == 0) {
                keyval = WPE_KEY_Page_Up;
            } else if (g_ascii_strcasecmp(tok, "PageDown") == 0) {
                keyval = WPE_KEY_Page_Down;
            } else if ((tok[0] == 'F' || tok[0] == 'f') && tok[1] != '\0' &&
                       strlen(tok) <= 3) {
                guint64 num = 0;
                if (!g_ascii_string_to_unsigned(tok + 1, 10, 1, 12, &num, NULL)) {
                    g_strfreev(parts);
                    return hk;
                }
                keyval = 0xffbe + (guint)(num - 1);
            } else if (strlen(tok) == 1) {
                gchar c = g_ascii_tolower(tok[0]);
                keyval = (guint)c;
            } else {
                g_strfreev(parts);
                return hk;
            }
        }
    }

    g_strfreev(parts);

    if (keyval == 0)
        return hk;

    hk.valid = TRUE;
    hk.modifiers = mods;
    hk.keyval = keyval;
    return hk;
}

// Check whether an event matches the hotkey combination.
static gboolean hotkeyMatches(const HotkeyCombo *hk, guint modifiers, guint keyval) {
    if (!hk || !hk->valid)
        return FALSE;

    guint allowed = WPE_MODIFIER_KEYBOARD_CONTROL |
                    WPE_MODIFIER_KEYBOARD_SHIFT   |
                    WPE_MODIFIER_KEYBOARD_ALT;
#if WPE_HAS_META_MODIFIER
    allowed |= WPE_MODIFIER_KEYBOARD_META;
#endif

    if ((modifiers & allowed) != hk->modifiers)
        return FALSE;

    return keyval == hk->keyval;
}

// CLI callbacks
static gboolean parseWindowSize(const char *option_name, const char *value,
                               gpointer data, GError **error) {
    (void)option_name; (void)data;
    if (!value)
        return FALSE;

    gchar **sizes = g_strsplit(value, "x", 2);
    if (!sizes || !sizes[0] || !sizes[1]) {
        g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_FAILED,
                    "Invalid size format \"%s\" - use \"WIDTHxHEIGHT\"", value);
        g_strfreev(sizes);
        return FALSE;
    }

    guint64 w = 0, h = 0;
    gboolean ok = g_ascii_string_to_unsigned(sizes[0], 10, 1, G_MAXUINT, &w, NULL)
               && g_ascii_string_to_unsigned(sizes[1], 10, 1, G_MAXUINT, &h, NULL);
    g_strfreev(sizes);

    if (!ok) {
        g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_FAILED,
                    "Invalid size values in \"%s\"", value);
        return FALSE;
    }
    windowWidth = (guint)w;
    windowHeight = (guint)h;
    DBG("window size set to %ux%u\n", windowWidth, windowHeight);
    return TRUE;
}

static gboolean validateHotkeyOption(const char *option_name, const char *value,
                                     GError **error) {
    HotkeyCombo hk = parseHotkey(value);
    if (!hk.valid) {
        g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_FAILED,
                    "Invalid hotkey \"%s\" for %s", value, option_name);
        return FALSE;
    }
    return TRUE;
}

static gboolean parseHotkeyQuit(const char *option_name, const char *value,
                                gpointer data, GError **error) {
    (void)data;
    if (!validateHotkeyOption(option_name, value, error)) return FALSE;
    g_free(hkQuit); hkQuit = g_strdup(value);
    DBG("hotkey-quit = %s\n", value);
    return TRUE;
}
static gboolean parseHotkeyReload(const char *option_name, const char *value,
                                  gpointer data, GError **error) {
    (void)data;
    if (!validateHotkeyOption(option_name, value, error)) return FALSE;
    g_free(hkReload); hkReload = g_strdup(value);
    DBG("hotkey-reload = %s\n", value);
    return TRUE;
}
static gboolean parseHotkeyInspector(const char *option_name, const char *value,
                                     gpointer data, GError **error) {
    (void)data;
    if (!validateHotkeyOption(option_name, value, error)) return FALSE;
    g_free(hkInspector); hkInspector = g_strdup(value);
    DBG("hotkey-inspector = %s\n", value);
    return TRUE;
}
static gboolean parseHotkeyBack(const char *option_name, const char *value,
                                gpointer data, GError **error) {
    (void)data;
    if (!validateHotkeyOption(option_name, value, error)) return FALSE;
    g_free(hkBack); hkBack = g_strdup(value);
    DBG("hotkey-back = %s\n", value);
    return TRUE;
}
static gboolean parseHotkeyForward(const char *option_name, const char *value,
                                   gpointer data, GError **error) {
    (void)data;
    if (!validateHotkeyOption(option_name, value, error)) return FALSE;
    g_free(hkForward); hkForward = g_strdup(value);
    DBG("hotkey-forward = %s\n", value);
    return TRUE;
}
static gboolean parseHotkeyFullscreen(const char *option_name, const char *value,
                                      gpointer data, GError **error) {
    (void)data;
    if (!validateHotkeyOption(option_name, value, error)) return FALSE;
    g_free(hkFullscreen); hkFullscreen = g_strdup(value);
    DBG("hotkey-fullscreen = %s\n", value);
    return TRUE;
}
static gboolean parseHotkeyEscape(const char *option_name, const char *value,
                                  gpointer data, GError **error) {
    (void)data;
    if (!validateHotkeyOption(option_name, value, error)) return FALSE;
    g_free(hkEscape); hkEscape = g_strdup(value);
    DBG("hotkey-escape = %s\n", value);
    return TRUE;
}

static gboolean parseNoHotkeys(const char *option_name, const char *value,
                               gpointer data, GError **error) {
    (void)option_name; (void)value; (void)data; (void)error;
    disabledHotkeys |= HK_ALL;
    DBG("all built-in hotkeys disabled\n");
    return TRUE;
}

static gboolean parseNoHotkey(const char *option_name, const char *value,
                              gpointer data, GError **error) {
    (void)option_name; (void)data;
    if (!value || !*value) {
        g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_FAILED,
                    "--no-hotkey requires a comma-separated list of names "
                    "(quit, reload, inspector, back, forward, fullscreen, escape)");
        return FALSE;
    }
    gchar **names = g_strsplit(value, ",", -1);
    gboolean ok = TRUE;
    for (guint i = 0; names[i]; i++) {
        gchar *n = g_strstrip(names[i]);
        if (!*n) continue;
        if      (g_ascii_strcasecmp(n, "quit")       == 0) disabledHotkeys |= (guint)HK_QUIT;
        else if (g_ascii_strcasecmp(n, "reload")     == 0) disabledHotkeys |= (guint)HK_RELOAD;
        else if (g_ascii_strcasecmp(n, "inspector")  == 0) disabledHotkeys |= (guint)HK_INSPECTOR;
        else if (g_ascii_strcasecmp(n, "back")       == 0) disabledHotkeys |= (guint)HK_BACK;
        else if (g_ascii_strcasecmp(n, "forward")    == 0) disabledHotkeys |= (guint)HK_FORWARD;
        else if (g_ascii_strcasecmp(n, "fullscreen") == 0) disabledHotkeys |= (guint)HK_FULLSCREEN;
        else if (g_ascii_strcasecmp(n, "escape")     == 0) disabledHotkeys |= (guint)HK_ESCAPE;
        else {
            g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_FAILED,
                        "Unknown hotkey name \"%s\" in --no-hotkey "
                        "(valid: quit, reload, inspector, back, forward, fullscreen, escape)", n);
            ok = FALSE;
            break;
        }
    }
    g_strfreev(names);
    DBG("disabledHotkeys = 0x%x\n", disabledHotkeys);
    return ok;
}

static gboolean parseOnlyHotkeys(const char *option_name, const char *value,
                                 gpointer data, GError **error) {
    (void)option_name; (void)data;
    if (!value || !*value) {
        g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_FAILED,
                    "--only-hotkeys requires a comma-separated list of names "
                    "(quit, reload, inspector, back, forward, fullscreen, escape)");
        return FALSE;
    }
    disabledHotkeys = HK_ALL;
    gchar **names = g_strsplit(value, ",", -1);
    gboolean ok = TRUE;
    for (guint i = 0; names[i]; i++) {
        gchar *n = g_strstrip(names[i]);
        if (!*n) continue;
        if      (g_ascii_strcasecmp(n, "quit")       == 0) disabledHotkeys &= ~(guint)HK_QUIT;
        else if (g_ascii_strcasecmp(n, "reload")     == 0) disabledHotkeys &= ~(guint)HK_RELOAD;
        else if (g_ascii_strcasecmp(n, "inspector")  == 0) disabledHotkeys &= ~(guint)HK_INSPECTOR;
        else if (g_ascii_strcasecmp(n, "back")       == 0) disabledHotkeys &= ~(guint)HK_BACK;
        else if (g_ascii_strcasecmp(n, "forward")    == 0) disabledHotkeys &= ~(guint)HK_FORWARD;
        else if (g_ascii_strcasecmp(n, "fullscreen") == 0) disabledHotkeys &= ~(guint)HK_FULLSCREEN;
        else if (g_ascii_strcasecmp(n, "escape")     == 0) disabledHotkeys &= ~(guint)HK_ESCAPE;
        else {
            g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_FAILED,
                        "Unknown hotkey name \"%s\" in --only-hotkeys "
                        "(valid: quit, reload, inspector, back, forward, fullscreen, escape)", n);
            ok = FALSE;
            break;
        }
    }
    g_strfreev(names);
    DBG("disabledHotkeys = 0x%x (after --only-hotkeys)\n", disabledHotkeys);
    return ok;
}

static gboolean parseBlockModifiers(const char *option_name, const char *value,
                                    gpointer data, GError **error) {
    (void)option_name; (void)data;
    if (!value || !*value) {
        g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_FAILED,
                    "--block-modifiers requires a comma-separated list of "
                    "modifiers (ctrl, shift, alt, super) and/or combos "
                    "(Alt+F4, Ctrl+Shift+G, F1, ...)");
        return FALSE;
    }
    if (!blockedHotkeys)
        blockedHotkeys = g_ptr_array_new_with_free_func(g_free);

    gchar **items = g_strsplit(value, ",", -1);
    gboolean ok = TRUE;
    for (guint i = 0; items[i]; i++) {
        gchar *item = g_strstrip(items[i]);
        if (!*item) continue;

        if (strchr(item, '+') == NULL) {
            if      (g_ascii_strcasecmp(item, "ctrl")    == 0 ||
                     g_ascii_strcasecmp(item, "control") == 0) {
                blockedModifiers |= WPE_MODIFIER_KEYBOARD_CONTROL; continue;
            } else if (g_ascii_strcasecmp(item, "shift") == 0) {
                blockedModifiers |= WPE_MODIFIER_KEYBOARD_SHIFT;   continue;
            } else if (g_ascii_strcasecmp(item, "alt")   == 0) {
                blockedModifiers |= WPE_MODIFIER_KEYBOARD_ALT;     continue;
            } else if (g_ascii_strcasecmp(item, "super") == 0 ||
                       g_ascii_strcasecmp(item, "meta")  == 0) {
#if WPE_HAS_META_MODIFIER
                blockedModifiers |= WPE_MODIFIER_KEYBOARD_META;
#endif
                continue;
            }
        }

        HotkeyCombo hk = parseHotkey(item);
        if (!hk.valid) {
            g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_FAILED,
                        "Invalid entry \"%s\" in --block-modifiers "
                        "(expected a modifier name or a combo like Alt+F4)", item);
            ok = FALSE;
            break;
        }
        g_ptr_array_add(blockedHotkeys, g_strdup(item));
        DBG("blocked combo: %s\n", item);
    }
    g_strfreev(items);
    DBG("blockedModifiers = 0x%x, blockedHotkeys count = %u\n",
        blockedModifiers, blockedHotkeys ? blockedHotkeys->len : 0);
    return ok;
}

static gboolean parseNoContextMenu(const char *option_name, const char *value,
                                   gpointer data, GError **error) {
    (void)option_name; (void)value; (void)data; (void)error;
    contextMenuEnabled = FALSE;
    DBG("HTML context menu disabled\n");
    return TRUE;
}

static gboolean parseNoTextSelection(const char *option_name, const char *value,
                                     gpointer data, GError **error) {
    (void)option_name; (void)value; (void)data; (void)error;
    textSelectionEnabled = FALSE;
    DBG("text selection disabled\n");
    return TRUE;
}

// CLI options.
// GOptionEntry stores callbacks in a gpointer field, which ISO C does not
// guarantee for function pointers. GLib itself relies on this conversion, so
// suppress -Wpedantic locally around the table.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
static const GOptionEntry commandLineOptions[] = {
    { "fullscreen", 'f', 0, G_OPTION_ARG_NONE, &fullscreenMode,
      "Start in fullscreen mode", NULL },
    { "size", 's', 0, G_OPTION_ARG_CALLBACK, (gpointer)parseWindowSize,
      "Window size, e.g. --size=1280x720", "WxH" },

    { "enable-devtools", 0, 0, G_OPTION_ARG_NONE, &developerExtras,
      "Enable developer extras (web inspector) [default: enabled]", NULL },
    { "no-devtools", 0, G_OPTION_FLAG_REVERSE, G_OPTION_ARG_NONE, &developerExtras,
      "Disable developer extras", NULL },
    { "enable-webgl", 0, 0, G_OPTION_ARG_NONE, &webglEnabled,
      "Enable WebGL [default: enabled]", NULL },
    { "no-webgl", 0, G_OPTION_FLAG_REVERSE, G_OPTION_ARG_NONE, &webglEnabled,
      "Disable WebGL", NULL },
    { "enable-javascript", 0, 0, G_OPTION_ARG_NONE, &jsEnabled,
      "Enable JavaScript [default: enabled]", NULL },
    { "no-javascript", 0, G_OPTION_FLAG_REVERSE, G_OPTION_ARG_NONE, &jsEnabled,
      "Disable JavaScript", NULL },
    { "enable-webaudio", 0, 0, G_OPTION_ARG_NONE, &webAudioEnabled,
      "Enable WebAudio [default: enabled]", NULL },
    { "no-webaudio", 0, G_OPTION_FLAG_REVERSE, G_OPTION_ARG_NONE, &webAudioEnabled,
      "Disable WebAudio", NULL },
    { "enable-mediastream", 0, 0, G_OPTION_ARG_NONE, &mediaStreamEnabled,
      "Enable MediaStream [default: enabled]", NULL },
    { "no-mediastream", 0, G_OPTION_FLAG_REVERSE, G_OPTION_ARG_NONE, &mediaStreamEnabled,
      "Disable MediaStream", NULL },

    { "no-contextmenu", 0, G_OPTION_FLAG_NO_ARG, G_OPTION_ARG_CALLBACK, (gpointer)parseNoContextMenu,
      "Disable the built-in HTML context menu (right click goes to the page)",
      NULL },
    { "no-text-selection", 0, G_OPTION_FLAG_NO_ARG, G_OPTION_ARG_CALLBACK, (gpointer)parseNoTextSelection,
      "Disable mouse text selection on all pages", NULL },

    { "hotkey-quit", 0, 0, G_OPTION_ARG_CALLBACK, (gpointer)parseHotkeyQuit,
      "Quit hotkey [default: Ctrl+Q]", "COMBO" },
    { "hotkey-reload", 0, 0, G_OPTION_ARG_CALLBACK, (gpointer)parseHotkeyReload,
      "Reload hotkey [default: Ctrl+R]", "COMBO" },
    { "hotkey-inspector", 0, 0, G_OPTION_ARG_CALLBACK, (gpointer)parseHotkeyInspector,
      "Toggle inspector hotkey [default: Ctrl+Shift+I]", "COMBO" },
    { "hotkey-back", 0, 0, G_OPTION_ARG_CALLBACK, (gpointer)parseHotkeyBack,
      "Navigate back hotkey [default: Alt+Left]", "COMBO" },
    { "hotkey-forward", 0, 0, G_OPTION_ARG_CALLBACK, (gpointer)parseHotkeyForward,
      "Navigate forward hotkey [default: Alt+Right]", "COMBO" },
    { "hotkey-fullscreen", 0, 0, G_OPTION_ARG_CALLBACK, (gpointer)parseHotkeyFullscreen,
      "Toggle fullscreen hotkey [default: F11]", "COMBO" },
    { "hotkey-escape", 0, 0, G_OPTION_ARG_CALLBACK, (gpointer)parseHotkeyEscape,
      "Leave immersive mode hotkey [default: Escape]", "COMBO" },

    { "no-hotkeys", 0, G_OPTION_FLAG_NO_ARG, G_OPTION_ARG_CALLBACK, (gpointer)parseNoHotkeys,
      "Disable all built-in hotkeys at once", NULL },
    { "no-hotkey", 0, 0, G_OPTION_ARG_CALLBACK, (gpointer)parseNoHotkey,
      "Disable specific hotkeys, comma-separated "
      "(quit, reload, inspector, back, forward, fullscreen, escape)",
      "NAME[,NAME...]" },
    { "only-hotkeys", 0, 0, G_OPTION_ARG_CALLBACK, (gpointer)parseOnlyHotkeys,
      "Disable all hotkeys except the listed ones (comma-separated)",
      "NAME[,NAME...]" },

    { "block-modifiers", 0, 0, G_OPTION_ARG_CALLBACK, (gpointer)parseBlockModifiers,
      "Swallow key events. Items can be bare modifiers (ctrl, shift, alt, super) "
      "to block any event with that modifier, and/or full combos (Alt+F4, "
      "Ctrl+Shift+G, F1) to block exact matches. Comma-separated.",
      "ITEM[,ITEM...]" },

    { G_OPTION_REMAINING, 0, 0, G_OPTION_ARG_FILENAME_ARRAY, &uriArguments,
      NULL, "[URL]" },
    { NULL, 0, 0, G_OPTION_ARG_NONE, NULL, NULL, NULL }
};
#pragma GCC diagnostic pop

// WPEView event handler (keyboard only)
static gboolean onViewEvent(WPEView *view, WPEEvent *event, WebKitWebView *webView) {
    g_return_val_if_fail(WPE_IS_VIEW(view), FALSE);
    g_return_val_if_fail(event != NULL, FALSE);
    g_return_val_if_fail(WEBKIT_IS_WEB_VIEW(webView), FALSE);

    if (wpe_event_get_event_type(event) != WPE_EVENT_KEYBOARD_KEY_DOWN)
        return FALSE;

    guint modifiers = wpe_event_get_modifiers(event);
    guint keyval = wpe_event_keyboard_get_keyval(event);

    DBG_KEY("key down mods=0x%x keyval=0x%x ('%c')\n",
            modifiers, keyval, (keyval >= 0x20 && keyval < 0x7f) ? (char)keyval : '?');

    guint relevantMods = modifiers & (WPE_MODIFIER_KEYBOARD_CONTROL |
                                      WPE_MODIFIER_KEYBOARD_SHIFT   |
                                      WPE_MODIFIER_KEYBOARD_ALT
#if WPE_HAS_META_MODIFIER
                                      | WPE_MODIFIER_KEYBOARD_META
#endif
                                      );

    // 1. Bare-modifier blocking.
    if (blockedModifiers && (relevantMods & blockedModifiers)) {
        DBG_KEY("  -> swallowed by blockedModifiers (0x%x & 0x%x)\n",
                relevantMods, blockedModifiers);
        return TRUE;
    }

    // 2. Exact combo blocking.
    if (blockedHotkeys) {
        for (guint i = 0; i < blockedHotkeys->len; i++) {
            HotkeyCombo bh = parseHotkey(g_ptr_array_index(blockedHotkeys, i));
            if (hotkeyMatches(&bh, modifiers, keyval)) {
                DBG_KEY("  -> swallowed by blocked combo \"%s\"\n",
                        (const char *)g_ptr_array_index(blockedHotkeys, i));
                return TRUE;
            }
        }
    }

    // 3. Built-in hotkeys.
    if (!(disabledHotkeys & HK_QUIT)) {
        HotkeyCombo h = parseHotkey(hkQuit ? hkQuit : "Ctrl+Q");
        if (hotkeyMatches(&h, modifiers, keyval)) {
            DBG_KEY("  -> HK_QUIT\n");
            g_application_quit(g_application_get_default());
            return TRUE;
        }
    }
    if (!(disabledHotkeys & HK_RELOAD)) {
        HotkeyCombo h = parseHotkey(hkReload ? hkReload : "Ctrl+R");
        if (hotkeyMatches(&h, modifiers, keyval)) {
            DBG_KEY("  -> HK_RELOAD\n");
            webkit_web_view_reload(webView);
            return TRUE;
        }
    }
    if (!(disabledHotkeys & HK_INSPECTOR)) {
        HotkeyCombo h = parseHotkey(hkInspector ? hkInspector : "Ctrl+Shift+I");
        if (hotkeyMatches(&h, modifiers, keyval)) {
            DBG_KEY("  -> HK_INSPECTOR (developerExtras=%d)\n", developerExtras);
            if (developerExtras)
                webkit_web_view_toggle_inspector(webView);
            return TRUE;
        }
    }
    if (!(disabledHotkeys & HK_BACK)) {
        HotkeyCombo h = parseHotkey(hkBack ? hkBack : "Alt+Left");
        if (hotkeyMatches(&h, modifiers, keyval)) {
            DBG_KEY("  -> HK_BACK (can_go_back=%d)\n",
                    webkit_web_view_can_go_back(webView));
            if (webkit_web_view_can_go_back(webView)) {
                webkit_web_view_go_back(webView);
                return TRUE;
            }
        }
    }
    if (!(disabledHotkeys & HK_FORWARD)) {
        HotkeyCombo h = parseHotkey(hkForward ? hkForward : "Alt+Right");
        if (hotkeyMatches(&h, modifiers, keyval)) {
            DBG_KEY("  -> HK_FORWARD (can_go_forward=%d)\n",
                    webkit_web_view_can_go_forward(webView));
            if (webkit_web_view_can_go_forward(webView)) {
                webkit_web_view_go_forward(webView);
                return TRUE;
            }
        }
    }
    if (!(disabledHotkeys & HK_FULLSCREEN)) {
        HotkeyCombo h = parseHotkey(hkFullscreen ? hkFullscreen : "F11");
        if (hotkeyMatches(&h, modifiers, keyval)) {
            WPEToplevel *toplevel = wpe_view_get_toplevel(view);
            if (toplevel) {
                if (wpe_toplevel_get_state(toplevel) & WPE_TOPLEVEL_STATE_FULLSCREEN) {
                    DBG_KEY("  -> HK_FULLSCREEN (unfullscreen)\n");
                    wpe_toplevel_unfullscreen(toplevel);
                } else {
                    DBG_KEY("  -> HK_FULLSCREEN (fullscreen)\n");
                    wpe_toplevel_fullscreen(toplevel);
                }
                return TRUE;
            }
        }
    }
    if (!(disabledHotkeys & HK_ESCAPE)) {
        HotkeyCombo h = parseHotkey(hkEscape ? hkEscape : "Escape");
        if (hotkeyMatches(&h, modifiers, keyval)) {
            if (webkit_web_view_is_immersive_mode_enabled(webView)) {
                DBG_KEY("  -> HK_ESCAPE (leave immersive)\n");
                webkit_web_view_leave_immersive_mode(webView);
                return TRUE;
            }
        }
    }

    return FALSE;
}

// Misc signal handlers
static void onTitleChanged(WebKitWebView *webView, GParamSpec *pspec, WPEView *view) {
    (void)pspec;
    if (!view) return;
    const char *title = webkit_web_view_get_title(webView);
    DBG("title changed: %s\n", title ? title : "(null)");
    WPEToplevel *toplevel = wpe_view_get_toplevel(view);
    if (toplevel)
        wpe_toplevel_set_title(toplevel, title ? title : defaultTitle);
}

static void onLoadChanged(WebKitWebView *webView, WebKitLoadEvent event, gpointer data) {
    (void)data;
    const char *uri = webkit_web_view_get_uri(webView);
    const char *stage = "?";
    switch (event) {
    case WEBKIT_LOAD_STARTED:    stage = "STARTED";    break;
    case WEBKIT_LOAD_REDIRECTED: stage = "REDIRECTED"; break;
    case WEBKIT_LOAD_COMMITTED:  stage = "COMMITTED";  break;
    case WEBKIT_LOAD_FINISHED:   stage = "FINISHED";   break;
    default:                     stage = "UNKNOWN";    break;
    }
    g_print("[Load %-10s] %s\n", stage, uri ? uri : "(null)");
}

static gboolean onDecidePolicy(WebKitWebView *webView, WebKitPolicyDecision *decision,
                               WebKitPolicyDecisionType type, gpointer data) {
    (void)webView; (void)data;
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) {
        WebKitNavigationPolicyDecision *navDecision =
            WEBKIT_NAVIGATION_POLICY_DECISION(decision);
        WebKitNavigationAction *action =
            webkit_navigation_policy_decision_get_navigation_action(navDecision);
        WebKitURIRequest *request = webkit_navigation_action_get_request(action);
        const char *uri = webkit_uri_request_get_uri(request);
        g_print("[Navigate] %s\n", uri ? uri : "(null)");
    }
    webkit_policy_decision_use(decision);
    return TRUE;
}

static void onDisplayDisconnected(WPEDisplay *display, GError *error, gpointer data) {
    (void)display; (void)data;
    g_warning("Display disconnected: %s", error ? error->message : "unknown");
    _exit(1);
}

// JS that drives the entire context menu.
// Action ids match the CtxAction enum in C.
// Placeholder: %s = contextMenuCSS.
//
// The concatenated string exceeds the ISO C99 minimum limit of 4095
// characters, which is a formal restriction only (GCC and Clang support much
// longer strings). Suppress the warning locally.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverlength-strings"
static const char *ctxMenuScript =
"(function() {\n"
"  if (window.__wpeCtxInstalled) return;\n"
"  window.__wpeCtxInstalled = true;\n"
"  console.log('[ctx] script installed');\n"
"\n"
"  var CSS = `%s`;\n"
"\n"
"  function dismiss() {\n"
"    console.log('[ctx] dismiss');\n"
"    var o = document.getElementById('__wpe_ctx_overlay');\n"
"    if (o) o.remove();\n"
"    var s = document.getElementById('__wpe_ctx_style');\n"
"    if (s) s.remove();\n"
"  }\n"
"\n"
"  function post(action) {\n"
"    console.log('[ctx] post action', action,\n"
"                'handler=', typeof window.webkit.messageHandlers.contextMenuAction);\n"
"    try { window.webkit.messageHandlers.contextMenuAction.postMessage(action);\n"
"          console.log('[ctx] post ok', action); }\n"
"    catch (err) { console.log('[ctx] post failed', err); }\n"
"  }\n"
"\n"
"  function addItem(menu, title, action) {\n"
"    var el = document.createElement('div');\n"
"    el.className = '__wpe_ctx_item';\n"
"    el.textContent = title;\n"
"    el.addEventListener('mousedown', function(e) {\n"
"      console.log('[ctx] item mousedown', action);\n"
"      e.preventDefault();\n"
"    });\n"
"    el.addEventListener('click', function(e) {\n"
"      console.log('[ctx] item clicked action=', action);\n"
"      e.preventDefault();\n"
"      e.stopPropagation();\n"
"      var act = action;\n"
"      setTimeout(function() { post(act); dismiss(); }, 0);\n"
"    });\n"
"    menu.appendChild(el);\n"
"  }\n"
"\n"
"  function addSep(menu) {\n"
"    var s = document.createElement('div');\n"
"    s.className = '__wpe_ctx_sep';\n"
"    menu.appendChild(s);\n"
"  }\n"
"\n"
"  function show(items, x, y) {\n"
"    console.log('[ctx] show items=', items.length, 'at', x, y);\n"
"    dismiss();\n"
"    var style = document.createElement('style');\n"
"    style.id = '__wpe_ctx_style';\n"
"    style.textContent = CSS;\n"
"    document.head.appendChild(style);\n"
"\n"
"    var overlay = document.createElement('div');\n"
"    overlay.id = '__wpe_ctx_overlay';\n"
"    overlay.addEventListener('mousedown', function(e) {\n"
"      console.log('[ctx] overlay mousedown target=', e.target.id || e.target.className);\n"
"      if (e.target === overlay) e.preventDefault();\n"
"    });\n"
"    overlay.addEventListener('click', function(e) {\n"
"      console.log('[ctx] overlay click target=', e.target.id || e.target.className);\n"
"      if (e.target === overlay) dismiss();\n"
"    });\n"
"\n"
"    var menu = document.createElement('div');\n"
"    menu.id = '__wpe_ctx_menu';\n"
"    menu.addEventListener('mousedown', function(e) { e.preventDefault(); });\n"
"    for (var i = 0; i < items.length; i++) {\n"
"      var it = items[i];\n"
"      if (it.sep) addSep(menu);\n"
"      else addItem(menu, it.title, it.action);\n"
"    }\n"
"\n"
"    overlay.appendChild(menu);\n"
"    document.body.appendChild(overlay);\n"
"    menu.style.left = x + 'px';\n"
"    menu.style.top = y + 'px';\n"
"    var rect = menu.getBoundingClientRect();\n"
"    if (rect.right > window.innerWidth)\n"
"      menu.style.left = Math.max(0, window.innerWidth - rect.width - 4) + 'px';\n"
"    if (rect.bottom > window.innerHeight)\n"
"      menu.style.top = Math.max(0, window.innerHeight - rect.height - 4) + 'px';\n"
"    console.log('[ctx] menu rendered at', menu.style.left, menu.style.top,\n"
"                'items=', menu.children.length);\n"
"  }\n"
"\n"
"  function buildItems(link, image, canBack, canFwd) {\n"
"    var items = [];\n"
"    if (link) {\n"
"      items.push({title: 'Open link', action: 1});\n"
"      items.push({title: 'Copy link address', action: 2});\n"
"      items.push({sep: true});\n"
"    }\n"
"    if (image) {\n"
"      items.push({title: 'Open image', action: 3});\n"
"      items.push({title: 'Copy image address', action: 4});\n"
"      items.push({sep: true});\n"
"    }\n"
"    if (canBack)  items.push({title: 'Back',    action: 5});\n"
"    if (canFwd)   items.push({title: 'Forward', action: 6});\n"
"    items.push({title: 'Reload', action: 7});\n"
"    return items;\n"
"  }\n"
"\n"
"  document.addEventListener('contextmenu', function(e) {\n"
"    console.log('[ctx] contextmenu event at', e.clientX, e.clientY);\n"
"    e.preventDefault();\n"
"\n"
"    var t = e.target;\n"
"    var linkEl = t.closest ? t.closest('a') : null;\n"
"    var link = linkEl ? linkEl.href : null;\n"
"    var image = (t.tagName === 'IMG') ? t.src : null;\n"
"    var canBack = window.history.length > 0;\n"
"    var canFwd = false;\n"
"    console.log('[ctx] target=', t.tagName, 'link=', !!link, 'image=', !!image);\n"
"    var items = buildItems(link, image, canBack, canFwd);\n"
"    if (!items.length) return;\n"
"    show(items, e.clientX, e.clientY);\n"
"    try {\n"
"      window.webkit.messageHandlers.contextMenuReport.postMessage({\n"
"        x: e.clientX, y: e.clientY,\n"
"        link: link, image: image\n"
"      });\n"
"    } catch (err) { console.log('[ctx] report failed', err); }\n"
"  }, true);\n"
"})();\n";
#pragma GCC diagnostic pop

// CSS for the built-in HTML context menu
static const char *contextMenuCSS =
"#__wpe_ctx_overlay {\n"
"    position: fixed;\n"
"    top: 0; left: 0; right: 0; bottom: 0;\n"
"    z-index: 2147483646;\n"
"    pointer-events: auto;\n"
"}\n"
"#__wpe_ctx_menu {\n"
"    position: fixed;\n"
"    min-width: 180px;\n"
"    max-width: 320px;\n"
"    background: #2b2b2b;\n"
"    border: 1px solid #505050;\n"
"    border-radius: 6px;\n"
"    padding: 4px 0;\n"
"    box-shadow: 0 8px 24px rgba(0,0,0,0.4);\n"
"    font-family: system-ui, -apple-system, sans-serif;\n"
"    font-size: 13px;\n"
"    color: #e0e0e0;\n"
"    z-index: 2147483647;\n"
"    overflow: hidden;\n"
"}\n"
".__wpe_ctx_item {\n"
"    padding: 8px 16px;\n"
"    cursor: default;\n"
"    user-select: none;\n"
"    white-space: nowrap;\n"
"    overflow: hidden;\n"
"    text-overflow: ellipsis;\n"
"}\n"
".__wpe_ctx_item:hover {\n"
"    background: #0060df;\n"
"    color: #ffffff;\n"
"}\n"
".__wpe_ctx_sep {\n"
"    height: 1px;\n"
"    background: #404040;\n"
"    margin: 4px 8px;\n"
"}\n";

// Log every field reported by the page.
static void onContextMenuReport(WebKitUserContentManager *manager, JSCValue *value,
                                gpointer data) {
    (void)manager; (void)data;
    if (!value || !jsc_value_is_object(value)) {
        DBG_CTX("report: not an object (value=%p)\n", (void *)value);
        return;
    }

    JSCValue *x = jsc_value_object_get_property(value, "x");
    JSCValue *y = jsc_value_object_get_property(value, "y");
    JSCValue *ln = jsc_value_object_get_property(value, "link");
    JSCValue *im = jsc_value_object_get_property(value, "image");

    // These locals are only consumed by DBG_CTX, which is a no-op when
    // DEBUG == 0. G_GNUC_UNUSED keeps -Wunused-variable quiet in that case.
    G_GNUC_UNUSED int ix = (x && jsc_value_is_number(x)) ? jsc_value_to_int32(x) : -1;
    G_GNUC_UNUSED int iy = (y && jsc_value_is_number(y)) ? jsc_value_to_int32(y) : -1;
    G_GNUC_UNUSED gboolean has_link = (ln && jsc_value_is_string(ln));
    G_GNUC_UNUSED gboolean has_img  = (im && jsc_value_is_string(im));

    DBG_CTX("report pos=(%d,%d) link=%d image=%d\n",
            ix, iy, has_link, has_img);

    g_clear_object(&x);
    g_clear_object(&y);
    g_clear_object(&ln);
    g_clear_object(&im);
}

// C side executes actions. Action ids are CtxAction values.
static void onContextMenuAction(WebKitUserContentManager *manager, JSCValue *value,
                                gpointer data) {
    (void)manager; (void)data;
    if (!savedWebView || !value) {
        DBG_CTX("action invalid: savedWebView=%p value=%p\n",
                (void *)savedWebView, (void *)value);
        return;
    }
    if (!jsc_value_is_number(value)) {
        DBG_CTX("action not a number\n");
        return;
    }

    int actionId = jsc_value_to_int32(value);
    DBG_CTX("action from JS: id=%d\n", actionId);
    WebKitWebView *webView = savedWebView;

    // -Wswitch-enum requires every enumerator to be listed explicitly.
    switch ((CtxAction)actionId) {
    case CTX_ACTION_NONE:
        DBG_CTX("  -> none\n");
        break;
    case CTX_ACTION_GO_BACK:
        DBG_CTX("  -> go_back (can=%d)\n", webkit_web_view_can_go_back(webView));
        if (webkit_web_view_can_go_back(webView)) webkit_web_view_go_back(webView);
        break;
    case CTX_ACTION_GO_FORWARD:
        DBG_CTX("  -> go_forward (can=%d)\n", webkit_web_view_can_go_forward(webView));
        if (webkit_web_view_can_go_forward(webView)) webkit_web_view_go_forward(webView);
        break;
    case CTX_ACTION_RELOAD:
        DBG_CTX("  -> reload\n");
        webkit_web_view_reload(webView);
        break;
    case CTX_ACTION_STOP:
        DBG_CTX("  -> stop\n");
        webkit_web_view_stop_loading(webView);
        break;
    case CTX_ACTION_INSPECT:
        DBG_CTX("  -> inspect (developerExtras=%d)\n", developerExtras);
        if (developerExtras) webkit_web_view_toggle_inspector(webView);
        break;
    case CTX_ACTION_SELECT_ALL:
        DBG_CTX("  -> select all\n");
        webkit_web_view_execute_editing_command(webView, "SelectAll");
        break;
    case CTX_ACTION_OPEN_LINK:
    case CTX_ACTION_COPY_LINK:
    case CTX_ACTION_OPEN_IMAGE:
    case CTX_ACTION_COPY_IMAGE:
        DBG_CTX("  -> link/image action %d not implemented in C\n", actionId);
        break;
    default:
        g_print("[ContextMenu] Unhandled action: %d\n", actionId);
        break;
    }
}

// Application activation
static void activate(GApplication *application, gpointer data) {
    (void)data;
    DBG("activate()\n");

    WebKitNetworkSession *networkSession = webkit_network_session_new(NULL, NULL);

    WebKitSettings *settings = webkit_settings_new_with_settings(
        "enable-developer-extras", developerExtras,
        "enable-webgl", webglEnabled,
        "enable-javascript", jsEnabled,
        "enable-webaudio", webAudioEnabled,
        "enable-media-stream", mediaStreamEnabled,
        NULL);

    WebKitWebContext *webContext =
        WEBKIT_WEB_CONTEXT(g_object_new(WEBKIT_TYPE_WEB_CONTEXT, NULL));

    WebKitUserContentManager *userContentManager = webkit_user_content_manager_new();

    // Handler for menu item clicks coming from JS.
    webkit_user_content_manager_register_script_message_handler(
        userContentManager, "contextMenuAction", NULL);
    g_signal_connect(userContentManager,
        "script-message-received::contextMenuAction",
        G_CALLBACK(onContextMenuAction), NULL);

    // Diagnostic handler for context info from the page.
    webkit_user_content_manager_register_script_message_handler(
        userContentManager, "contextMenuReport", NULL);
    g_signal_connect(userContentManager,
        "script-message-received::contextMenuReport",
        G_CALLBACK(onContextMenuReport), NULL);

    // Inject the JS that builds and shows the menu, unless disabled.
    if (contextMenuEnabled) {
        gchar *cssEscaped = g_strescape(contextMenuCSS, NULL);
        // The format string is a private, compile-time-controlled literal
        // with exactly one %s placeholder, so -Wformat-nonliteral can be
        // suppressed safely here.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
        gchar *script = g_strdup_printf(ctxMenuScript, cssEscaped);
#pragma GCC diagnostic pop
        WebKitUserScript *ctxScript = webkit_user_script_new(
            script,
            WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
            NULL, NULL);
        webkit_user_content_manager_add_script(userContentManager, ctxScript);
        webkit_user_script_unref(ctxScript);
        g_free(script);
        g_free(cssEscaped);
        DBG_CTX("context menu script injected\n");
    } else {
        DBG_CTX("context menu disabled (--no-contextmenu)\n");
    }

    if (!textSelectionEnabled) {
        static const char *noSelectCSS =
            "* { -webkit-user-select: none !important;"
            "    user-select: none !important; }\n"
            "input, textarea, [contenteditable] {"
            "    -webkit-user-select: text !important;"
            "    user-select: text !important; }\n";

        WebKitUserStyleSheet *sheet = webkit_user_style_sheet_new(
            noSelectCSS,
            WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
            WEBKIT_USER_STYLE_LEVEL_USER,
            NULL, NULL);
        webkit_user_content_manager_add_style_sheet(userContentManager, sheet);
        webkit_user_style_sheet_unref(sheet);
        DBG_CTX("text selection disabled via user stylesheet\n");
    }

    WebKitWebView *webView = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW,
        "web-context", webContext,
        "network-session", networkSession,
        "settings", settings,
        "user-content-manager", userContentManager,
        NULL));

    g_object_unref(settings);
    g_object_unref(userContentManager);

    savedWebView = webView;

    WPEView *wpeView = webkit_web_view_get_wpe_view(webView);
    if (wpeView) {
        DBG("WPEView = %p\n", (void *)wpeView);
        WPEDisplay *display = wpe_view_get_display(wpeView);
        if (display) {
            DBG("WPEDisplay = %p\n", (void *)display);
            g_signal_connect(display, "disconnected",
                G_CALLBACK(onDisplayDisconnected), NULL);
        }

        WPEToplevel *toplevel = wpe_view_get_toplevel(wpeView);
        if (toplevel) {
            if (windowWidth > 0 && windowHeight > 0) {
                // wpe_toplevel_resize() takes int; clamp to INT range and cast.
                int w = (int)MIN(windowWidth,  (guint)G_MAXINT);
                int h = (int)MIN(windowHeight, (guint)G_MAXINT);
                DBG("toplevel resize %dx%d\n", w, h);
                wpe_toplevel_resize(toplevel, w, h);
            }
            wpe_toplevel_set_title(toplevel, defaultTitle);
            if (fullscreenMode) {
                DBG("toplevel fullscreen\n");
                wpe_toplevel_fullscreen(toplevel);
            }
        }

        g_signal_connect(wpeView, "event", G_CALLBACK(onViewEvent), webView);
        g_signal_connect(webView, "notify::title",
            G_CALLBACK(onTitleChanged), wpeView);
    } else {
        g_warning("WPEView is NULL - WPEPlatform backend not available?");
    }

    g_signal_connect(webView, "load-changed",
        G_CALLBACK(onLoadChanged), NULL);
    g_signal_connect(webView, "decide-policy",
        G_CALLBACK(onDecidePolicy), NULL);

    if (uriArguments && uriArguments[0]) {
        GFile *file = g_file_new_for_commandline_arg(uriArguments[0]);
        char *url = g_file_get_uri(file);
        g_object_unref(file);
        g_print("[Load] %s\n", url);
        webkit_web_view_load_uri(webView, url);
        g_free(url);
    } else {
        g_print("[Load] https://mootcomb.github.io/dashboard\n");
        webkit_web_view_load_uri(webView, "https://mootcomb.github.io/dashboard");
    }

    g_object_unref(webContext);
    g_clear_object(&networkSession);

    g_application_hold(application);
}

// Entry point
int main(int argc, char *argv[]) {
    g_print("WPEPlatform (DEBUG=%d)\n", DEBUG);

    GOptionContext *context = g_option_context_new(NULL);
    g_option_context_add_main_entries(context, commandLineOptions, NULL);

    GError *error = NULL;
    if (!g_option_context_parse(context, &argc, &argv, &error)) {
        g_printerr("Cannot parse arguments: %s\n", error->message);
        g_error_free(error);
        g_option_context_free(context);
        return 1;
    }
    g_option_context_free(context);

    GApplication *app = g_application_new("org.example.WPEPlatform",
        G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    g_application_run(app, 0, NULL);
    g_object_unref(app);

    g_free(hkQuit);
    g_free(hkReload);
    g_free(hkInspector);
    g_free(hkBack);
    g_free(hkForward);
    g_free(hkFullscreen);
    g_free(hkEscape);

    if (blockedHotkeys)
        g_ptr_array_unref(blockedHotkeys);

    if (uriArguments)
        g_strfreev(uriArguments);

    return 0;
}
