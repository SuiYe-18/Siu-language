/* mod_game.c - docs/04, console and game-facing modules: audio, input, game.
 *
 *   150 audio.beep(freq[, ms])   -> nil   Play a tone through the PC speaker
 *   151 audio.play(path[, loop]) -> nil   Play a .wav file asynchronously
 *   152 audio.stop()             -> nil   Stop any sound started by audio.play
 *   153 input.kbhit()             -> bool  True when a key or a mouse event is pending
 *   154 input.key()               -> str   Next key as a name ("up", "enter", "a"); "" if none
 *   155 input.mouse()             -> map?  {x,y,button,event} or nil when nothing is pending
 *   156 input.flush()             -> nil   Drop pending console input
 *   157 game.clear()              -> nil   Blank the screen and home the cursor
 *   158 game.goto(x, y)            -> nil   Move the cursor to a zero-based column/row
 *   159 game.color(fg[, bg])      -> int   Set the console colours, return the previous attributes
 *   160 game.size()               -> map   {cols, rows} of the console buffer
 *   161 game.title(s)             -> nil   Set the console window title
 *   162 game.cursor(show)         -> nil   Show or hide the cursor
 *   163 game.wait(ms)             -> int   Sleep and return the milliseconds actually waited
 *
 * Failure codes: E0515 (invalid argument type/value), E9000 (Win32 call failed).
 * Every function tolerates a redirected stdin/stdout: the console handles are
 * checked before use and the call degrades to a no-op result instead of raising.
 */
#include "stdlib.h"
#include "errors.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#include <conio.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- helpers */

static bool console_in(void) {
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode;
    return h != NULL && h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode) != 0;
}

static bool console_out(void) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode;
    return h != NULL && h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode) != 0;
}

/* UTF-8 -> UTF-16 for the *W console calls; caller frees. NULL on failure. */
static wchar_t *to_wide(const char *s) {
    if (!s) s = "";
    int need = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (need <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)need * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, need) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

/* Key name for the second byte of an extended (0x00 / 0xE0) key sequence. */
static const char *extended_key_name(int scan) {
    switch (scan) {
    case 72: return "up";
    case 80: return "down";
    case 75: return "left";
    case 77: return "right";
    case 71: return "home";
    case 79: return "end";
    case 73: return "pgup";
    case 81: return "pgdn";
    case 82: return "insert";
    case 83: return "delete";
    case 59: case 84: case 94: case 104: case 114: case 124: return "f1";
    case 60: case 85: case 95: case 105: case 115: case 125: return "f2";
    case 61: case 86: case 96: case 106: case 116: case 126: return "f3";
    case 62: case 87: case 97: case 107: case 117: case 127: return "f4";
    case 63: case 88: case 98: case 108: case 118: case 128: return "f5";
    case 64: case 89: case 99: case 109: case 119: case 129: return "f6";
    case 65: case 90: case 100: case 110: case 120: case 130: return "f7";
    case 66: case 91: case 101: case 111: case 121: case 131: return "f8";
    case 67: case 92: case 102: case 112: case 122: return "f9";
    case 68: case 93: case 103: case 113: case 123: return "f10";
    case 133: return "f11";
    case 134: return "f12";
    default: return "";
    }
}

/* ------------------------------------------------------------------ audio */

static Status fn_beep(NativeCall *c) {
    if (nat_check_arity(c, 1, 2) != SIU_OK) return SIU_ERR;
    int64_t freq = 0, ms = 200;
    if (nat_get_int(c, 0, &freq) != SIU_OK) return SIU_ERR;
    if (c->argc > 1 && nat_get_int(c, 1, &ms) != SIU_OK) return SIU_ERR;
    if (freq < 37 || freq > 32767) {
        return nat_raise(c, SIU_E0515,
                         "audio.beep: frequency must be 37..32767 Hz, got %lld",
                         (long long)freq);
    }
    if (ms < 0 || ms > 5000) {
        return nat_raise(c, SIU_E0515,
                         "audio.beep: duration must be 0..5000 ms, got %lld",
                         (long long)ms);
    }
    Beep((DWORD)freq, (DWORD)ms);
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_play(NativeCall *c) {
    if (nat_check_arity(c, 1, 2) != SIU_OK) return SIU_ERR;
    Str *path = NULL;
    bool loop = false;
    if (nat_get_str(c, 0, &path) != SIU_OK) return SIU_ERR;
    if (c->argc > 1 && nat_get_bool(c, 1, &loop) != SIU_OK) return SIU_ERR;
    wchar_t *w = to_wide(path->data);
    if (!w) return nat_raise(c, SIU_E9000, "audio.play: cannot convert the path to UTF-16");
    DWORD flags = SND_FILENAME | SND_ASYNC | SND_NODEFAULT | (loop ? SND_LOOP : 0);
    BOOL ok = PlaySoundW(w, NULL, flags);
    free(w);
    if (!ok) {
        return nat_raise(c, SIU_E9000, "audio.play: cannot play \"%s\"", path->data);
    }
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_sound_stop(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    PlaySoundW(NULL, NULL, 0);
    nat_return_nil(c);
    return SIU_OK;
}

/* ------------------------------------------------------------------ input */

static Status fn_kbhit(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    bool any = false;
    if (console_in()) any = _kbhit() != 0;
    nat_return(c, v_bool(any));
    return SIU_OK;
}

static Status fn_key(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    if (!console_in() || _kbhit() == 0) {
        nat_return(c, v_str(""));
        return SIU_OK;
    }
    int ch = _getch();
    char buf[2];
    if (ch == 0 || ch == 224) {
        int scan = _getch();
        const char *nm = extended_key_name(scan);
        if (nm[0]) {
            nat_return(c, v_str(nm));
        } else {
            char code[16];
            snprintf(code, sizeof code, "key%02x", scan & 0xFF);
            nat_return(c, v_str(code));
        }
        return SIU_OK;
    }
    switch (ch) {
    case 13: nat_return(c, v_str("enter"));     return SIU_OK;
    case 27: nat_return(c, v_str("esc"));       return SIU_OK;
    case 9:  nat_return(c, v_str("tab"));       return SIU_OK;
    case 8:  nat_return(c, v_str("backspace")); return SIU_OK;
    case 32: nat_return(c, v_str("space"));     return SIU_OK;
    case 3:  nat_return(c, v_str("ctrl-c"));    return SIU_OK;
    default: break;
    }
    buf[0] = (char)ch;
    buf[1] = '\0';
    nat_return(c, v_str(buf));
    return SIU_OK;
}

static Status fn_mouse(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    if (!console_in()) {
        nat_return(c, v_nil());
        return SIU_OK;
    }
    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (!GetConsoleMode(hin, &mode)) {
        nat_return(c, v_nil());
        return SIU_OK;
    }
    /* Mouse events only arrive once the mode asks for them and quick edit is off. */
    DWORD want = (mode | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS) & ~ENABLE_QUICK_EDIT_MODE;
    SetConsoleMode(hin, want);

    INPUT_RECORD rec;
    DWORD got = 0;
    bool found = false;
    while (PeekConsoleInputW(hin, &rec, 1, &got) && got == 1) {
        if (rec.EventType == MOUSE_EVENT) {
            if (ReadConsoleInputW(hin, &rec, 1, &got) && got == 1) found = true;
            break;
        }
        /* Never swallow keyboard input: leave it for input.key / read_line. */
        break;
    }
    SetConsoleMode(hin, mode);

    if (!found) {
        nat_return(c, v_nil());
        return SIU_OK;
    }
    const MOUSE_EVENT_RECORD *m = &rec.Event.MouseEvent;
    const char *ev = "move";
    int button = 0;
    DWORD flags = m->dwEventFlags;
    DWORD state = m->dwButtonState;
    if (flags & MOUSE_WHEELED) {
        ev = ((short)HIWORD(state) > 0) ? "wheel_up" : "wheel_down";
    } else if (flags & MOUSE_HWHEELED) {
        ev = ((short)HIWORD(state) > 0) ? "wheel_right" : "wheel_left";
    } else if (flags & MOUSE_MOVED) {
        ev = "move";
    } else {
        ev = state ? "down" : "up";
    }
    if (state & FROM_LEFT_1ST_BUTTON_PRESSED) button = 1;
    else if (state & RIGHTMOST_BUTTON_PRESSED) button = 2;
    else if (state & FROM_LEFT_2ND_BUTTON_PRESSED) button = 3;

    Map *mo = map_new();
    if (!mo) return nat_raise(c, SIU_E9000, "input.mouse: out of memory");
    map_set(mo, "x", v_int((int64_t)m->dwMousePosition.X));
    map_set(mo, "y", v_int((int64_t)m->dwMousePosition.Y));
    map_set(mo, "button", v_int(button));
    map_set(mo, "event", v_str(ev));
    nat_return(c, v_map(mo));
    return SIU_OK;
}

static Status fn_flush(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
    if (hin && hin != INVALID_HANDLE_VALUE) FlushConsoleInputBuffer(hin);
    while (_kbhit()) (void)_getch();
    nat_return_nil(c);
    return SIU_OK;
}

/* ------------------------------------------------------------------- game */

static Status fn_clear(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    if (console_out()) {
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        CONSOLE_SCREEN_BUFFER_INFO info;
        if (GetConsoleScreenBufferInfo(h, &info)) {
            DWORD cells = (DWORD)info.dwSize.X * (DWORD)info.dwSize.Y;
            DWORD written = 0;
            COORD home;
            home.X = 0;
            home.Y = 0;
            FillConsoleOutputCharacterW(h, L' ', cells, home, &written);
            FillConsoleOutputAttribute(h, info.wAttributes, cells, home, &written);
            SetConsoleCursorPosition(h, home);
        }
    }
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_goto(NativeCall *c) {
    if (nat_check_arity(c, 2, 2) != SIU_OK) return SIU_ERR;
    int64_t x = 0, y = 0;
    if (nat_get_int(c, 0, &x) != SIU_OK) return SIU_ERR;
    if (nat_get_int(c, 1, &y) != SIU_OK) return SIU_ERR;
    if (x < 0 || y < 0 || x > 32767 || y > 32767) {
        return nat_raise(c, SIU_E0515,
                         "game.goto: column and row must be 0..32767, got %lld,%lld",
                         (long long)x, (long long)y);
    }
    if (console_out()) {
        COORD pos;
        pos.X = (SHORT)x;
        pos.Y = (SHORT)y;
        SetConsoleCursorPosition(GetStdHandle(STD_OUTPUT_HANDLE), pos);
    }
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_color(NativeCall *c) {
    if (nat_check_arity(c, 1, 2) != SIU_OK) return SIU_ERR;
    int64_t fg = 0, bg = -1;
    if (nat_get_int(c, 0, &fg) != SIU_OK) return SIU_ERR;
    if (c->argc > 1 && nat_get_int(c, 1, &bg) != SIU_OK) return SIU_ERR;
    if (fg < 0 || fg > 15) {
        return nat_raise(c, SIU_E0515,
                         "game.color: foreground must be 0..15, got %lld", (long long)fg);
    }
    if (bg != -1 && (bg < 0 || bg > 15)) {
        return nat_raise(c, SIU_E0515,
                         "game.color: background must be 0..15, got %lld", (long long)bg);
    }
    int64_t prev = 7;
    if (console_out()) {
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        CONSOLE_SCREEN_BUFFER_INFO info;
        if (GetConsoleScreenBufferInfo(h, &info)) {
            prev = (int64_t)info.wAttributes;
            WORD attr = (WORD)(fg | ((bg == -1 ? (prev >> 4) : bg) << 4));
            SetConsoleTextAttribute(h, attr);
        }
    }
    nat_return(c, v_int(prev));
    return SIU_OK;
}

static Status fn_size(NativeCall *c) {
    if (nat_check_arity(c, 0, 0) != SIU_OK) return SIU_ERR;
    int64_t cols = 80, rows = 25;
    if (console_out()) {
        CONSOLE_SCREEN_BUFFER_INFO info;
        if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
            cols = (int64_t)info.dwSize.X;
            rows = (int64_t)info.dwSize.Y;
        }
    }
    Map *m = map_new();
    if (!m) return nat_raise(c, SIU_E9000, "game.size: out of memory");
    map_set(m, "cols", v_int(cols));
    map_set(m, "rows", v_int(rows));
    nat_return(c, v_map(m));
    return SIU_OK;
}

static Status fn_title(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s = NULL;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    wchar_t *w = to_wide(s->data);
    if (!w) return nat_raise(c, SIU_E9000, "game.title: cannot convert the title to UTF-16");
    SetConsoleTitleW(w);
    free(w);
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_cursor(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    bool show = true;
    if (nat_get_bool(c, 0, &show) != SIU_OK) return SIU_ERR;
    if (console_out()) {
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        CONSOLE_CURSOR_INFO info;
        if (GetConsoleCursorInfo(h, &info)) {
            info.bVisible = show ? TRUE : FALSE;
            SetConsoleCursorInfo(h, &info);
        }
    }
    nat_return_nil(c);
    return SIU_OK;
}

static Status fn_wait(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    int64_t ms = 0;
    if (nat_get_int(c, 0, &ms) != SIU_OK) return SIU_ERR;
    if (ms < 0) {
        return nat_raise(c, SIU_E0515,
                         "game.wait: argument must not be negative, got %lld", (long long)ms);
    }
    LARGE_INTEGER freq, a, b;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&a);
    Sleep((DWORD)ms);
    QueryPerformanceCounter(&b);
    int64_t waited = ms;
    if (freq.QuadPart > 0) {
        waited = (int64_t)(((b.QuadPart - a.QuadPart) * 1000LL) / freq.QuadPart);
    }
    nat_return(c, v_int(waited));
    return SIU_OK;
}

/* --------------------------------------------------------------- registry */

static const NativeEntry entries[] = {
    { "audio", "beep",   fn_beep,       1, 2, false,
      "beep(freq[, ms]) -> nil",   "nil",  "raise:SIU-E0515", false, 150 },
    { "audio", "play",   fn_play,       1, 2, false,
      "play(path[, loop]) -> nil", "nil",  "raise:SIU-E0515|SIU-E9000", false, 151 },
    { "audio", "stop",   fn_sound_stop, 0, 0, false,
      "stop() -> nil",             "nil",  "none",            false, 152 },
    { "input", "kbhit",  fn_kbhit,      0, 0, false,
      "kbhit() -> bool",           "bool", "none",            false, 153 },
    { "input", "key",    fn_key,        0, 0, false,
      "key() -> str",              "str",  "none",            false, 154 },
    { "input", "mouse",  fn_mouse,      0, 0, false,
      "mouse() -> map?",           "map",  "raise:SIU-E9000", false, 155 },
    { "input", "flush",  fn_flush,      0, 0, false,
      "flush() -> nil",            "nil",  "none",            false, 156 },
    { "game",  "clear",  fn_clear,      0, 0, false,
      "clear() -> nil",            "nil",  "none",            false, 157 },
    { "game",  "goto",   fn_goto,       2, 2, false,
      "goto(x, y) -> nil",         "nil",  "raise:SIU-E0515", false, 158 },
    { "game",  "color",  fn_color,      1, 2, false,
      "color(fg[, bg]) -> int",    "int",  "raise:SIU-E0515", false, 159 },
    { "game",  "size",   fn_size,       0, 0, false,
      "size() -> map",             "map",  "raise:SIU-E9000", false, 160 },
    { "game",  "title",  fn_title,      1, 1, false,
      "title(s) -> nil",           "nil",  "raise:SIU-E0515|SIU-E9000", false, 161 },
    { "game",  "cursor", fn_cursor,     1, 1, false,
      "cursor(show) -> nil",       "nil",  "raise:SIU-E0515", false, 162 },
    { "game",  "wait",   fn_wait,       1, 1, false,
      "wait(ms) -> int",           "int",  "raise:SIU-E0515", false, 163 },
};

size_t mod_game_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof entries / sizeof entries[0];
}
