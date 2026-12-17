/* ============================================================================
 * platform.c - Implementacion de entrada/salida de terminal multiplataforma
 * ----------------------------------------------------------------------------
 * Provee inicializacion UTF-8/VT, modo raw (termios en POSIX / ConsoleAPI en
 * Windows), medicion de tamano de ventana y decodificador de secuencias de
 * teclado (flechas, teclas F1..F10, Ctrl+F*, Alt+Letra, ^A..^Z).
 * Creditos: 2026 JCV
 * ============================================================================ */

#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <conio.h>
#include <windows.h>

#ifndef ENABLE_QUICK_EDIT_MODE
#define ENABLE_QUICK_EDIT_MODE 0x0040
#endif
#ifndef ENABLE_EXTENDED_FLAGS
#define ENABLE_EXTENDED_FLAGS 0x0080
#endif

/* Respaldos de los modos de consola previos para restaurar al salir en Windows */
static DWORD g_orig_in_mode = 0;
static DWORD g_orig_out_mode = 0;
static bool g_raw_active = false;

/* Configura paginas de codigo UTF-8 y procesado de secuencias ANSI en cmd/PowerShell */
void plat_init_console(void) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(hOut, &mode)) {
        g_orig_out_mode = mode;
        SetConsoleMode(hOut, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
}

void plat_enter_raw_mode(void) {
    if (g_raw_active) return;
    plat_init_console();
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(hIn, &mode)) {
        g_orig_in_mode = mode;
        /* Desactiva QuickEdit para que los clics no queden atrapados en seleccion de consola */
        DWORD raw = mode & ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT | ENABLE_PROCESSED_INPUT | ENABLE_QUICK_EDIT_MODE);
        raw |= ENABLE_EXTENDED_FLAGS | ENABLE_MOUSE_INPUT | ENABLE_VIRTUAL_TERMINAL_INPUT;
        SetConsoleMode(hIn, raw);
    }
    g_raw_active = true;
}

void plat_leave_raw_mode(void) {
    if (!g_raw_active) return;
    plat_enable_mouse(false);
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    SetConsoleMode(hIn, g_orig_in_mode);
    SetConsoleMode(hOut, g_orig_out_mode);
    g_raw_active = false;
}

void plat_get_term_size(int *cols, int *rows) {
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &csbi)) {
        *cols = csbi.srWindow.Right - csbi.srWindow.Left + 1;
        *rows = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
    } else {
        *cols = 80;
        *rows = 25;
    }
}

bool plat_kbhit(void) {
    return _kbhit() != 0;
}

int plat_read_byte(int timeout_ms) {
    if (timeout_ms >= 0) {
        int elapsed = 0;
        while (!_kbhit()) {
            if (elapsed >= timeout_ms) return -1;
            Sleep(5);
            elapsed += 5;
        }
    }
    return _getch();
}

void plat_sleep_ms(int ms) {
    if (ms > 0) Sleep((DWORD)ms);
}

double plat_now_ms(void) {
    LARGE_INTEGER freq, cnt;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&cnt);
    return (double)cnt.QuadPart * 1000.0 / (double)freq.QuadPart;
}

#else

/* Modo terminal en sistemas POSIX (Linux y macOS) mediante termios, ioctl y SIGWINCH */
#include <errno.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

static struct termios g_orig_termios; /* Configuracion original guardada al iniciar */
static bool g_raw_active = false;     /* Evita reconfigurar o restaurar dos veces */
static volatile sig_atomic_t g_sigwinch_flag = 0; /* Bandera activada por SIGWINCH al redimensionar */
static struct sigaction g_orig_winch;
static bool g_winch_installed = false;

static void tp_handle_sigwinch(int sig) {
    (void)sig;
    g_sigwinch_flag = 1;
}

void plat_init_console(void) {
    /* Linux y macOS manejan UTF-8 y codigos de escape ANSI de forma nativa */
}

/* Desactiva eco, modo canonico, senales (^C/^Z) y control de flujo XON/XOFF (^S/^Q) */
void plat_enter_raw_mode(void) {
    if (g_raw_active || !isatty(STDIN_FILENO)) return;
    if (tcgetattr(STDIN_FILENO, &g_orig_termios) == 0) {
        struct termios raw = g_orig_termios;
        /* Apaga IXON/IXOFF para que Ctrl+S y Ctrl+Q lleguen directo al editor WordStar */
        raw.c_iflag &= (tcflag_t)~(BRKINT | ICRNL | INPCK | ISTRIP | IXON | IXOFF);
        raw.c_oflag &= (tcflag_t)~(OPOST);
        raw.c_cflag |= (CS8);
        raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | IEXTEN | ISIG);
        raw.c_cc[VMIN] = 1;  /* Retorna en cuanto llega al menos 1 byte */
        raw.c_cc[VTIME] = 0; /* Sin timeout interno de termios */
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
        g_raw_active = true;
    }
    if (!g_winch_installed) {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = tp_handle_sigwinch;
        /* Sin SA_RESTART para que read() despierte de inmediato al redimensionar */
        if (sigaction(SIGWINCH, &sa, &g_orig_winch) == 0) {
            g_winch_installed = true;
        }
    }
}

/* Restaura los atributos termios originales y manejador SIGWINCH al cerrar el IDE */
void plat_leave_raw_mode(void) {
    if (!g_raw_active) return;
    plat_enable_mouse(false);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig_termios);
    if (g_winch_installed) {
        sigaction(SIGWINCH, &g_orig_winch, NULL);
        g_winch_installed = false;
    }
    g_raw_active = false;
}

void plat_get_term_size(int *cols, int *rows) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        *cols = ws.ws_col;
        *rows = ws.ws_row;
    } else {
        *cols = 80;
        *rows = 24;
    }
}

bool plat_kbhit(void) {
    if (!isatty(STDIN_FILENO)) return false;
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    struct timeval tv = {0, 0};
    return select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) > 0;
}

int plat_read_byte(int timeout_ms) {
    if (timeout_ms >= 0) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(STDIN_FILENO, &fds);
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        if (select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv) <= 0) {
            return -1;
        }
    }
    unsigned char ch = 0;
    ssize_t n = read(STDIN_FILENO, &ch, 1);
    return (n == 1) ? (int)ch : -1;
}

void plat_sleep_ms(int ms) {
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

double plat_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

#endif

/* Escritura directa de bytes sin formato ni salto automatico */
void plat_write_raw(const char *s, size_t len) {
    if (len > 0) {
        fwrite(s, 1, len, stdout);
        fflush(stdout);
    }
}

/* Escritura de cadena C completa con vaciado inmediato hacia la terminal */
void plat_write_str(const char *s) {
    if (s) {
        fputs(s, stdout);
        fflush(stdout);
    }
}

/* Normaliza letras ASCII mayusculas a minusculas sin depender del locale */
static char to_lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

/* Estado global para evitar emitir secuencias repetidas de activacion de raton */
static bool g_mouse_enabled = false;

/* Activa o desactiva el protocolo SGR 1006 + arrastre 1002 + clics 1000 en la terminal */
void plat_enable_mouse(bool enable) {
    if (enable == g_mouse_enabled) return;
    g_mouse_enabled = enable;
    if (enable) {
        plat_write_str("\x1b[?1000h\x1b[?1002h\x1b[?1006h");
    } else {
        plat_write_str("\x1b[?1006l\x1b[?1002l\x1b[?1000l");
    }
}

/* Decodifica una secuencia SGR recibida tras "ESC [" con formato "<btn;col;rowM" o "...m" */
bool plat_parse_mouse_sgr(const char *seq, TpKeyEvent *ev) {
    if (!seq || seq[0] != '<' || !ev) return false;
    int pb = 0, px = 0, py = 0;
    const char *p = seq + 1;
    if (*p < '0' || *p > '9') return false;
    while (*p >= '0' && *p <= '9') { pb = pb * 10 + (*p - '0'); p++; }
    if (*p != ';') return false;
    p++;
    if (*p < '0' || *p > '9') return false;
    while (*p >= '0' && *p <= '9') { px = px * 10 + (*p - '0'); p++; }
    if (*p != ';') return false;
    p++;
    if (*p < '0' || *p > '9') return false;
    while (*p >= '0' && *p <= '9') { py = py * 10 + (*p - '0'); p++; }
    if ((*p != 'M' && *p != 'm') || p[1] != '\0') return false;

    memset(ev, 0, sizeof(*ev));
    ev->kind = KEY_MOUSE;
    ev->mouse_x = px;
    ev->mouse_y = py;

    if ((pb & 64) != 0) {
        /* Bit 64 indica rueda del raton: bit 0 en 0 = arriba, 1 = abajo */
        ev->mouse_action = (pb & 1) == 0 ? MOUSE_WHEEL_UP : MOUSE_WHEEL_DOWN;
        ev->mouse_btn = 0;
    } else if (*p == 'm') {
        ev->mouse_action = MOUSE_RELEASE;
        ev->mouse_btn = pb & 3;
    } else if ((pb & 32) != 0) {
        ev->mouse_action = MOUSE_DRAG;
        ev->mouse_btn = pb & 3;
    } else {
        ev->mouse_action = MOUSE_PRESS;
        ev->mouse_btn = pb & 3;
    }
    return true;
}

/* Lee el siguiente evento de teclado/raton y detecta redimensionamiento de terminal */
TpKeyEvent plat_read_key(void) {
    TpKeyEvent ev;
    memset(&ev, 0, sizeof(ev));
#ifdef _WIN32
    static int last_c = 0, last_r = 0;
    if (last_c == 0) plat_get_term_size(&last_c, &last_r);
    int b = -1;
    while (true) {
        b = plat_read_byte(80);
        if (b >= 0) break;
        int cur_c = 0, cur_r = 0;
        plat_get_term_size(&cur_c, &cur_r);
        if (cur_c != last_c || cur_r != last_r) {
            last_c = cur_c;
            last_r = cur_r;
            ev.kind = KEY_RESIZE;
            return ev;
        }
    }
#else
    if (g_sigwinch_flag) {
        g_sigwinch_flag = 0;
        ev.kind = KEY_RESIZE;
        return ev;
    }
    int b = plat_read_byte(-1);
    if (b < 0) {
        if (g_sigwinch_flag || errno == EINTR) {
            g_sigwinch_flag = 0;
            ev.kind = KEY_RESIZE;
        }
        return ev;
    }
#endif

#ifdef _WIN32
    /* Windows console extended keys (0 or 224) */
    if (b == 0 || b == 224) {
        int ext = plat_read_byte(50);
        switch (ext) {
            case 72: ev.kind = KEY_UP; return ev;
            case 80: ev.kind = KEY_DOWN; return ev;
            case 75: ev.kind = KEY_LEFT; return ev;
            case 77: ev.kind = KEY_RIGHT; return ev;
            case 71: ev.kind = KEY_HOME; return ev;
            case 79: ev.kind = KEY_END; return ev;
            case 73: ev.kind = KEY_PGUP; return ev;
            case 81: ev.kind = KEY_PGDN; return ev;
            case 82: ev.kind = KEY_INS; return ev;
            case 83: ev.kind = KEY_DEL; return ev;
            case 59: ev.kind = KEY_F1; return ev;
            case 60: ev.kind = KEY_F2; return ev;
            case 61: ev.kind = KEY_F3; return ev;
            case 62: ev.kind = KEY_F4; return ev;
            case 63: ev.kind = KEY_F5; return ev;
            case 64: ev.kind = KEY_F6; return ev;
            case 65: ev.kind = KEY_F7; return ev;
            case 66: ev.kind = KEY_F8; return ev;
            case 67: ev.kind = KEY_F9; return ev;
            case 68: ev.kind = KEY_F10; return ev;
            case 95: ev.kind = KEY_CTRL_F2; return ev;
            case 96: ev.kind = KEY_CTRL_F3; return ev;
            case 97: ev.kind = KEY_CTRL_F4; return ev;
            case 100: ev.kind = KEY_CTRL_F7; return ev;
            case 101: ev.kind = KEY_CTRL_F8; return ev;
            case 102: ev.kind = KEY_CTRL_F9; return ev;
            case 108: ev.kind = KEY_ALT_F5; return ev;
            case 112: ev.kind = KEY_ALT_F9; return ev;
            case 115: ev.kind = KEY_CTRL_LEFT; return ev;
            case 116: ev.kind = KEY_CTRL_RIGHT; return ev;
            case 45: ev.kind = KEY_ALT_CHAR; ev.ch = 'x'; return ev;
            case 33: ev.kind = KEY_ALT_CHAR; ev.ch = 'f'; return ev;
            case 18: ev.kind = KEY_ALT_CHAR; ev.ch = 'e'; return ev;
            case 31: ev.kind = KEY_ALT_CHAR; ev.ch = 's'; return ev;
            case 19: ev.kind = KEY_ALT_CHAR; ev.ch = 'r'; return ev;
            case 46: ev.kind = KEY_ALT_CHAR; ev.ch = 'c'; return ev;
            case 32: ev.kind = KEY_ALT_CHAR; ev.ch = 'd'; return ev;
            case 24: ev.kind = KEY_ALT_CHAR; ev.ch = 'o'; return ev;
            case 35: ev.kind = KEY_ALT_CHAR; ev.ch = 'h'; return ev;
            default: break;
        }
    }
#endif

    /* Enter (CR/LF), Backspace (DEL 127 o BS 8), Tab y combinaciones Ctrl+A..Z (bytes 1..26) */
    if (b == '\r' || b == '\n') {
        ev.kind = KEY_ENTER;
        return ev;
    }
    if (b == 127 || b == 8) {
        ev.kind = KEY_BACKSPACE;
        return ev;
    }
    if (b == '\t') {
        ev.kind = KEY_TAB;
        return ev;
    }
    if (b >= 1 && b <= 26) {
        ev.kind = KEY_CTRL_CHAR;
        ev.ch = (char)('a' + b - 1); /* Byte 1 = 'a' (^A), ..., 26 = 'z' (^Z) */
        return ev;
    }
    /* Prefijo ESC (27): distingue ESC puro, teclas SS3 (ESC O), CSI (ESC [) o Alt+Letra */
    if (b == 27) {
        int b1 = plat_read_byte(35); /* Espera breve 35 ms para distinguir ESC solo vs secuencia */
        if (b1 < 0) {
            ev.kind = KEY_ESC;
            return ev;
        }
        if (b1 == 'O') {
            int b2 = plat_read_byte(35);
            if (b2 == 'P') ev.kind = KEY_F1;
            else if (b2 == 'Q') ev.kind = KEY_F2;
            else if (b2 == 'R') ev.kind = KEY_F3;
            else if (b2 == 'S') ev.kind = KEY_F4;
            else if (b2 == 'H') ev.kind = KEY_HOME;
            else if (b2 == 'F') ev.kind = KEY_END;
            return ev;
        }
        if (b1 == '[') {
            char seq[32];
            int len = 0;
            int first_c = plat_read_byte(35);
            if (first_c == 'M') {
                /* Respaldo para protocolo clasico X10 (ESC [M cb cx cy) en terminales antiguas */
                int cb = plat_read_byte(35);
                int cx = plat_read_byte(35);
                int cy = plat_read_byte(35);
                if (cb >= 32 && cx >= 33 && cy >= 33) {
                    int btn = cb - 32;
                    ev.kind = KEY_MOUSE;
                    ev.mouse_x = cx - 32;
                    ev.mouse_y = cy - 32;
                    if ((btn & 64) != 0) {
                        ev.mouse_action = (btn & 1) == 0 ? MOUSE_WHEEL_UP : MOUSE_WHEEL_DOWN;
                    } else if ((btn & 3) == 3) {
                        ev.mouse_action = MOUSE_RELEASE;
                    } else if ((btn & 32) != 0) {
                        ev.mouse_action = MOUSE_DRAG;
                        ev.mouse_btn = btn & 3;
                    } else {
                        ev.mouse_action = MOUSE_PRESS;
                        ev.mouse_btn = btn & 3;
                    }
                }
                return ev;
            }
            if (first_c >= 0) {
                seq[len++] = (char)first_c;
                if (!((first_c >= 'A' && first_c <= 'Z') || first_c == '~' || first_c == 'm')) {
                    while (len < 30) {
                        int c = plat_read_byte(35);
                        if (c < 0) break;
                        seq[len++] = (char)c;
                        /* SGR mouse termina en 'M' (presion/arrastre) o 'm' (liberacion) */
                        if ((c >= 'A' && c <= 'Z') || c == '~' || c == 'm') break;
                    }
                }
            }
            seq[len] = '\0';
            if (seq[0] == '<' && plat_parse_mouse_sgr(seq, &ev)) {
                return ev;
            }
            if (strcmp(seq, "A") == 0) ev.kind = KEY_UP;
            else if (strcmp(seq, "B") == 0) ev.kind = KEY_DOWN;
            else if (strcmp(seq, "C") == 0) ev.kind = KEY_RIGHT;
            else if (strcmp(seq, "D") == 0) ev.kind = KEY_LEFT;
            else if (strcmp(seq, "H") == 0 || strcmp(seq, "1~") == 0) ev.kind = KEY_HOME;
            else if (strcmp(seq, "F") == 0 || strcmp(seq, "4~") == 0) ev.kind = KEY_END;
            else if (strcmp(seq, "2~") == 0) ev.kind = KEY_INS;
            else if (strcmp(seq, "3~") == 0) ev.kind = KEY_DEL;
            else if (strcmp(seq, "5~") == 0) ev.kind = KEY_PGUP;
            else if (strcmp(seq, "6~") == 0) ev.kind = KEY_PGDN;
            else if (strcmp(seq, "11~") == 0) ev.kind = KEY_F1;
            else if (strcmp(seq, "12~") == 0) ev.kind = KEY_F2;
            else if (strcmp(seq, "13~") == 0) ev.kind = KEY_F3;
            else if (strcmp(seq, "14~") == 0) ev.kind = KEY_F4;
            else if (strcmp(seq, "15~") == 0) ev.kind = KEY_F5;
            else if (strcmp(seq, "17~") == 0) ev.kind = KEY_F6;
            else if (strcmp(seq, "18~") == 0) ev.kind = KEY_F7;
            else if (strcmp(seq, "19~") == 0) ev.kind = KEY_F8;
            else if (strcmp(seq, "20~") == 0) ev.kind = KEY_F9;
            else if (strcmp(seq, "21~") == 0) ev.kind = KEY_F10;
            else if (strcmp(seq, "1;5D") == 0) ev.kind = KEY_CTRL_LEFT;
            else if (strcmp(seq, "1;5C") == 0) ev.kind = KEY_CTRL_RIGHT;
            else if (strcmp(seq, "1;5Q") == 0 || strcmp(seq, "12;5~") == 0) ev.kind = KEY_CTRL_F2;
            else if (strcmp(seq, "1;5R") == 0 || strcmp(seq, "13;5~") == 0) ev.kind = KEY_CTRL_F3;
            else if (strcmp(seq, "1;5S") == 0 || strcmp(seq, "14;5~") == 0) ev.kind = KEY_CTRL_F4;
            else if (strcmp(seq, "18;5~") == 0) ev.kind = KEY_CTRL_F7;
            else if (strcmp(seq, "19;5~") == 0) ev.kind = KEY_CTRL_F8;
            else if (strcmp(seq, "20;5~") == 0) ev.kind = KEY_CTRL_F9;
            else if (strcmp(seq, "15;3~") == 0) ev.kind = KEY_ALT_F5;
            else if (strcmp(seq, "20;3~") == 0) ev.kind = KEY_ALT_F9;
            return ev;
        }
        if ((b1 >= 'a' && b1 <= 'z') || (b1 >= 'A' && b1 <= 'Z')) {
            ev.kind = KEY_ALT_CHAR;
            ev.ch = to_lower_ascii((char)b1);
            return ev;
        }
        ev.kind = KEY_ESC;
        return ev;
    }

    if (b >= 32 && b < 127) {
        ev.kind = KEY_CHAR;
        ev.ch = (char)b;
        return ev;
    }

    return ev;
}
