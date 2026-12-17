/* ============================================================================
 * main.c - Punto de entrada principal, CLI, suite de autopruebas e IDE TUI
 * ----------------------------------------------------------------------------
 * Integra en un unico ejecutable portable (Linux, Windows, macOS):
 *  1. Suite de autopruebas automatizadas (--self-test) para compilador, VM,
 *     editor WordStar, depurador y generador nativo x86-64.
 *  2. Modo compilador CLI (-c / --compile) hacia codigo maquina nativo
 *     (ELF64 / PE64 .exe / Mach-O 64) o bytecode portable (.tpc).
 *  3. Modo ejecucion directa (-r / --run) sobre la VM.
 *  4. IDE retro interactivo en terminal con tema Negro/Blanco por defecto
 *     y opcion en menu Options para regresar al tema Azul Clasico.
 * Creditos: 2026 JCV
 * ============================================================================ */

#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "codegen_x64.h"
#include "compiler.h"
#include "editor.h"
#include "platform.h"
#include "vm.h"
#include <assert.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Programa Pascal de ejemplo cargado inicialmente al abrir el IDE sin archivo */
static const char *SAMPLE_HELLO =
    "program HelloTurbo;\n"
    "uses Crt;\n"
    "var\n"
    "  name: string;\n"
    "  i: integer;\n"
    "begin\n"
    "  ClrScr;\n"
    "  TextBackground(Blue);\n"
    "  TextColor(Yellow);\n"
    "  WriteLn('========================================');\n"
    "  WriteLn('   TURBO PASCAL 1.0 RETRO COMPILER (C)  ');\n"
    "  WriteLn('========================================');\n"
    "  TextColor(LightCyan);\n"
    "  Write('Enter your name: ');\n"
    "  TextColor(White);\n"
    "  ReadLn(name);\n"
    "  if Length(name) = 0 then name := 'Programmer';\n"
    "  TextColor(LightGreen);\n"
    "  WriteLn('Welcome, ', name, '!');\n"
    "  for i := 1 to 5 do\n"
    "    WriteLn('  i = ', i:2, '  sqr(i) = ', Sqr(i):4);\n"
    "  TextColor(Yellow);\n"
    "  WriteLn('Press any key to return...');\n"
    "  ReadKey;\n"
    "end.\n";

static const char *SAMPLE_FACTORIAL =
    "program FactorialDemo;\n"
    "uses Crt;\n"
    "var\n"
    "  i, total: integer;\n"
    "function Fact(n: integer): integer;\n"
    "begin\n"
    "  if n <= 1 then Fact := 1\n"
    "  else Fact := n * Fact(n - 1);\n"
    "end;\n"
    "begin\n"
    "  ClrScr;\n"
    "  total := 0;\n"
    "  for i := 1 to 8 do\n"
    "  begin\n"
    "    total := total + Fact(i);\n"
    "    WriteLn(i:2, '! = ', Fact(i):8);\n"
    "  end;\n"
    "  WriteLn('Total = ', total);\n"
    "  ReadKey;\n"
    "end.\n";

/* ---------- Suite de Autopruebas (--self-test) ---------- */

/* Compila un programa Pascal, lo ejecuta en la VM capturando salida y verifica el resultado */
static void assert_pascal(const char *code, const char *expected_sub, const char **feed, int feed_cnt) {
    TpCompileError err;
    TpProgram *prog = tp_compile(code, "TEST.PAS", &err);
    if (!prog) {
        fprintf(stderr, "Compile error %d (%d:%d): %s\n", err.code, err.line, err.col, err.message);
        exit(1);
    }
    TpVM *vm = tp_vm_create(prog);
    vm->capture_output = true;
    vm->feed_lines = feed;
    vm->feed_line_count = feed_cnt;
    TpVmStatus st = tp_vm_run(vm, DBG_RUN, 0, false);
    if (st != VM_HALTED) {
        fprintf(stderr, "VM error: %s\n", vm->error_msg);
        exit(1);
    }
    if (!vm->captured_buf || strstr(vm->captured_buf, expected_sub) == NULL) {
        fprintf(stderr, "Assertion failed! Expected '%s' in '%s'\n", expected_sub, vm->captured_buf ? vm->captured_buf : "");
        exit(1);
    }
    tp_vm_free(vm);
    tp_program_free(prog);
}

/* Ejecuta pruebas unitarias de lenguaje, editor WordStar, depurador y generador nativo x86-64 */
static int run_self_tests(void) {
    printf("Running C11 Turbo Pascal Self-Tests...\n");

    assert_pascal(
        "program Calc;\nvar i, s: integer;\nbegin\n  s := 0;\n"
        "  for i := 1 to 5 do case i of 1,2: s := s + i; 3..5: s := s + i*2; end;\n"
        "  WriteLn('SUM=', s, ' AVG=', (s / 5):4:1);\nend.",
        "SUM=27 AVG= 5.4", NULL, 0);
    printf("  PASS  Arithmetic, loops, case ranges, formatted WriteLn\n");

    assert_pascal(
        "program Rec;\nvar a, b: integer;\n"
        "function Fact(n: integer): integer; begin if n<=1 then Fact:=1 else Fact:=n*Fact(n-1); end;\n"
        "procedure Swap(var x, y: integer); var t: integer; begin t:=x; x:=y; y:=t; end;\n"
        "begin a := Fact(5); b := 10; Swap(a, b); WriteLn(a, ',', b); end.",
        "10,120", NULL, 0);
    printf("  PASS  Recursion and var pass-by-reference parameters\n");

    assert_pascal(
        "program RecWith;\ntype TPt = record x, y: integer; end;\n"
        "var pts: array[1..3] of TPt; s: string;\n"
        "begin with pts[2] do begin x := 7; y := 9; end; s := 'turbo'; s[1] := 'T';\n"
        "WriteLn(pts[2].x + pts[2].y, '-', s, '-', Length(s)); end.",
        "16-Turbo-5", NULL, 0);
    printf("  PASS  Arrays, records, with-statement, and string indexing\n");

    const char *inputs[] = {"34"};
    assert_pascal(
        "program IO;\nvar ln, sub: string; n, code: integer;\n"
        "begin ReadLn(ln); Val(ln, n, code); Inc(n, 10); Dec(n, 2); Str(n, sub);\n"
        "WriteLn(sub, ':', code, ':', Pos('2', sub), ':', Copy('TURBO', 2, 3)); end.",
        "42:0:2:URB", inputs, 1);
    printf("  PASS  ReadLn, Str, Val, Inc, Dec, Pos, Copy\n");

    /* WordStar editor test */
    TpEditor ed;
    ed_init(&ed, "alpha\nbeta\ngamma", "TEST.PAS");
    ed_handle_key(&ed, (TpKeyEvent){.kind = KEY_CTRL_CHAR, .ch = 'x'});
    assert(ed.row == 1);
    ed_handle_key(&ed, (TpKeyEvent){.kind = KEY_CTRL_CHAR, .ch = 'y'});
    assert(ed.line_count == 2);
    ed_handle_key(&ed, (TpKeyEvent){.kind = KEY_CTRL_CHAR, .ch = 'u'});
    assert(ed.line_count == 3);
    ed_set_cursor(&ed, 0, 0);
    ed_handle_key(&ed, (TpKeyEvent){.kind = KEY_CTRL_CHAR, .ch = 'k'});
    ed_handle_key(&ed, (TpKeyEvent){.kind = KEY_CHAR, .ch = 'b'});
    ed_set_cursor(&ed, 0, 5);
    ed_handle_key(&ed, (TpKeyEvent){.kind = KEY_CTRL_CHAR, .ch = 'k'});
    ed_handle_key(&ed, (TpKeyEvent){.kind = KEY_CHAR, .ch = 'k'});
    ed_set_cursor(&ed, 2, 5);
    ed_handle_key(&ed, (TpKeyEvent){.kind = KEY_CTRL_CHAR, .ch = 'k'});
    ed_handle_key(&ed, (TpKeyEvent){.kind = KEY_CHAR, .ch = 'c'});
    assert(strcmp(ed.lines[2], "gammaalpha") == 0);
    ed_free(&ed);
    printf("  PASS  WordStar editor (^Y, ^U, ^K B/K/C)\n");

    /* Pruebas de decodificacion de eventos de raton SGR 1006 */
    {
        TpKeyEvent mev;
        assert(plat_parse_mouse_sgr("<0;15;8M", &mev));
        assert(mev.kind == KEY_MOUSE && mev.mouse_action == MOUSE_PRESS && mev.mouse_btn == 0 && mev.mouse_x == 15 && mev.mouse_y == 8);
        assert(plat_parse_mouse_sgr("<32;20;9M", &mev));
        assert(mev.kind == KEY_MOUSE && mev.mouse_action == MOUSE_DRAG && mev.mouse_btn == 0 && mev.mouse_x == 20 && mev.mouse_y == 9);
        assert(plat_parse_mouse_sgr("<0;20;9m", &mev));
        assert(mev.kind == KEY_MOUSE && mev.mouse_action == MOUSE_RELEASE && mev.mouse_x == 20 && mev.mouse_y == 9);
        assert(plat_parse_mouse_sgr("<64;10;5M", &mev));
        assert(mev.kind == KEY_MOUSE && mev.mouse_action == MOUSE_WHEEL_UP);
        assert(plat_parse_mouse_sgr("<65;10;5M", &mev));
        assert(mev.kind == KEY_MOUSE && mev.mouse_action == MOUSE_WHEEL_DOWN);
        assert(!plat_parse_mouse_sgr("<bad", &mev));
        printf("  PASS  Mouse SGR 1006 decoding (press, drag, release, wheel)\n");
    }

    /* Debugger test */
    TpCompileError err;
    const char *dbg_src =
        "program D;\nvar x: integer;\nbegin\n  x := 3;\n  x := x + 4;\n  WriteLn(x);\nend.";
    TpProgram *dp = tp_compile(dbg_src, "D.PAS", &err);
    assert(dp != NULL);
    TpVM *dvm = tp_vm_create(dp);
    dvm->capture_output = true;
    dvm->breakpoints[5] = true;
    assert(tp_vm_run(dvm, DBG_RUN, 0, false) == VM_PAUSED);
    assert(dvm->current_line == 5);
    char wbuf[64];
    assert(tp_vm_inspect(dvm, "x", wbuf, sizeof(wbuf)));
    assert(strcmp(wbuf, "3") == 0);
    assert(tp_vm_run(dvm, DBG_STEP_OVER, 0, true) == VM_PAUSED);
    assert(dvm->current_line == 6);
    assert(tp_vm_inspect(dvm, "x", wbuf, sizeof(wbuf)));
    assert(strcmp(wbuf, "7") == 0);
    tp_vm_free(dvm);
    tp_program_free(dp);
    printf("  PASS  Integrated debugger (breakpoints, Step Over, Watch inspect)\n");

#if !defined(_WIN32) && !defined(__APPLE__) && (defined(__x86_64__) || defined(_M_X64))
    /* Native x86-64 machine-code ELF64 compilation & execution tests */
    {
        const char *nat_cases[3][2] = {
            {
                "program Nat1;\nvar i, s: integer;\nbegin\n  s := 0;\n"
                "  for i := 1 to 5 do case i of 1,2: s := s + i; 3..5: s := s + i*2; end;\n"
                "  WriteLn('SUM=', s, ' AVG=', (s / 5):4:1);\nend.",
                "SUM=27 AVG= 5.4"
            },
            {
                "program Nat2;\nvar a, b: integer;\n"
                "function Fact(n: integer): integer; begin if n<=1 then Fact:=1 else Fact:=n*Fact(n-1); end;\n"
                "procedure Swap(var x, y: integer); var t: integer; begin t:=x; x:=y; y:=t; end;\n"
                "begin a := Fact(5); b := 10; Swap(a, b); WriteLn(a, ',', b); end.",
                "10,120"
            },
            {
                "program Nat3;\ntype TPt = record x, y: integer; end;\n"
                "var pts: array[1..3] of TPt; s: string; n, code: integer; sub: string;\n"
                "begin with pts[2] do begin x := 7; y := 9; end; s := 'turbo'; s[1] := 'T';\n"
                "Val('42', n, code); Inc(n, 0); Str(n, sub);\n"
                "WriteLn(pts[2].x + pts[2].y, '-', s, '-', Length(s), '-', Pos('2', sub), '-', Copy('TURBO', 2, 3)); end.",
                "16-Turbo-5-2-URB"
            }
        };
        for (int k = 0; k < 3; k++) {
            TpCompileError cerr;
            TpProgram *np = tp_compile(nat_cases[k][0], "NAT.PAS", &cerr);
            assert(np != NULL);
            TpCodegenResult cres;
            assert(tp_emit_native_exe(np, TP_TARGET_LINUX_ELF64, "/tmp/tp_nat_test", &cres));
            FILE *pp = popen("/tmp/tp_nat_test", "r");
            assert(pp != NULL);
            char outbuf[512] = "";
            size_t nr = fread(outbuf, 1, sizeof(outbuf) - 1, pp);
            outbuf[nr] = '\0';
            int rc = pclose(pp);
            if (rc != 0 || strstr(outbuf, nat_cases[k][1]) == NULL) {
                fprintf(stderr, "Native ELF64 case %d failed! rc=%d out='%s' expected='%s'\n",
                        k + 1, rc, outbuf, nat_cases[k][1]);
                exit(1);
            }
            remove("/tmp/tp_nat_test");
            tp_program_free(np);
        }
        /* Verify cross-target Windows PE64 (.exe) & macOS Mach-O 64 headers */
        TpCompileError cerr;
        TpProgram *xp = tp_compile("program X; begin WriteLn('OK'); end.", "X.PAS", &cerr);
        assert(xp != NULL);
        assert(tp_emit_native_exe(xp, TP_TARGET_WIN_PE64, "/tmp/tp_nat_test.exe", NULL));
        FILE *fpe = fopen("/tmp/tp_nat_test.exe", "rb");
        assert(fpe != NULL);
        unsigned char mz[2] = {0, 0};
        assert(fread(mz, 1, 2, fpe) == 2 && mz[0] == 'M' && mz[1] == 'Z');
        fclose(fpe);
        remove("/tmp/tp_nat_test.exe");

        assert(tp_emit_native_exe(xp, TP_TARGET_MACOS_MACH64, "/tmp/tp_nat_test_mac", NULL));
        FILE *fmac = fopen("/tmp/tp_nat_test_mac", "rb");
        assert(fmac != NULL);
        unsigned char mh[4] = {0, 0, 0, 0};
        assert(fread(mh, 1, 4, fmac) == 4 && mh[0] == 0xCF && mh[1] == 0xFA && mh[2] == 0xED && mh[3] == 0xFE);
        fclose(fmac);
        remove("/tmp/tp_nat_test_mac");
        tp_program_free(xp);
        printf("  PASS  Native x86-64 machine-code compiler (ELF64 execution + PE64 + Mach-O)\n");
    }
#endif

    printf("All C11 tests passed!\n");
    return 0;
}

/* ---------- Terminal TUI IDE ---------- */

static char *read_file_alloc(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)(sz > 0 ? sz : 0) + 1);
    size_t nread = 0;
    if (sz > 0) nread = fread(buf, 1, (size_t)sz, f);
    buf[nread] = '\0';
    fclose(f);
    return buf;
}

static bool write_file_str(const char *path, const char *data) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fwrite(data, 1, strlen(data), f);
    fclose(f);
    return true;
}

static bool is_pascal_kw(const char *w, size_t len) {
    static const char *kws[] = {
        "program","uses","const","type","var","procedure","function","forward",
        "begin","end","if","then","else","case","of","for","to","downto","do",
        "while","repeat","until","with","array","record","div","mod","and",
        "or","xor","not","shl","shr","true","false","exit","break","continue","halt",NULL
    };
    char tmp[64];
    if (len == 0 || len >= sizeof(tmp)) return false;
    for (size_t i = 0; i < len; i++) tmp[i] = (char)tolower((unsigned char)w[i]);
    tmp[len] = '\0';
    for (int i = 0; kws[i]; i++) if (strcmp(tmp, kws[i]) == 0) return true;
    return false;
}

/* Estado global de la sesion del IDE en terminal */
typedef struct {
    TpEditor ed;              /* Buffer de texto y estado de teclado WordStar */
    TpProgram *prog;          /* Programa compilado actual en memoria (bytecode) */
    TpVM *vm;                 /* Instancia de maquina virtual para ejecucion/depuracion */
    bool breakpoints[4096];   /* Tabla booleana de breakpoints indexada por numero de linea */
    char watches[16][64];     /* Expresiones registradas en la ventana Watch */
    int watch_count;          /* Numero de watches activos */
    char status[512];         /* Mensaje mostrado en la barra de estado inferior */
    bool status_err;          /* True si el mensaje actual representa un error */
    bool zoomed;              /* True cuando el editor ocupa toda la altura (F5) */
    bool classic_blue;        /* False = tema Negro/Blanco por defecto; True = Azul clasico */
    int open_menu;            /* Menu desplegado (-1 = ninguno, 0..7 = indice de menu) */
    int menu_item;            /* Indice de la opcion seleccionada dentro del menu */
    bool mouse_dragging;      /* True mientras el usuario arrastra con boton izquierdo */
    int drag_anchor_row;      /* Fila inicial de seleccion con raton */
    int drag_anchor_col;      /* Columna inicial de seleccion con raton */
} IdeState;

/* Descriptor de cada opcion dentro de un menu desplegable */
typedef struct {
    const char *label;        /* Texto visible de la opcion */
    int id;                   /* Codigo numerico despachado en ide_exec_cmd */
    const char *shortcut;     /* Atajo mostrado a la derecha */
} MenuEntry;

/* Titulos de los 8 menus superiores */
static const char *MENU_TITLES[8] = {"File", "Edit", "Search", "Run", "Compile", "Debug", "Options", "Help"};

/* Matriz de submenus: Options incluye 'Zoom Window' (701) y 'Classic Blue' (702) */
static const MenuEntry MENU_ITEMS[8][8] = {
    {{"New", 101, ""}, {"Open...", 102, "F3"}, {"Save", 103, "F2"}, {"Save As...", 104, ""}, {"Load Factorial", 105, ""}, {"Exit", 106, "Alt+X"}, {NULL,0,NULL}},
    {{"Undo", 201, "Ctrl+U"}, {"Mark Begin", 202, "^K B"}, {"Mark End", 203, "^K K"}, {"Copy Block", 204, "^K C"}, {"Delete Block", 205, "^K Y"}, {"Delete Line", 206, "Ctrl+Y"}, {NULL,0,NULL}},
    {{"Find...", 301, "^Q F"}, {"Replace...", 302, "^Q A"}, {"Go to Line...", 303, ""}, {NULL,0,NULL}},
    {{"Run", 401, "Ctrl+F9"}, {"Program Reset", 402, "Ctrl+F2"}, {"Go to Cursor", 403, "F4"}, {"Trace Into", 404, "F7"}, {"Step Over", 405, "F8"}, {NULL,0,NULL}},
    {{"Compile", 501, "F9"}, {"Build Native", 502, "Alt+F9"}, {"Export .TPC", 503, ""}, {NULL,0,NULL}},
    {{"Toggle Breakpt", 601, "Ctrl+F8"}, {"Add Watch...", 602, "Ctrl+F7"}, {"Call Stack", 603, "Ctrl+F3"}, {"Clear Breakpts", 604, ""}, {NULL,0,NULL}},
    {{"Zoom Window", 701, "F5"}, {"Classic Blue", 702, ""}, {NULL,0,NULL}},
    {{"Shortcuts", 801, "F1"}, {"About", 802, ""}, {NULL,0,NULL}},
};

/* Cuadro de dialogo modal centrado con campo de entrada de texto (Abrir/Guardar/Buscar/Watch) */
static void prompt_modal(const char *title, const char *label, char *out, size_t out_sz) {
    int cols, rows;
    plat_get_term_size(&cols, &rows);
    int w = 54, h = 6;
    int x = (cols - w) / 2, y = (rows - h) / 2;
    if (x < 1) x = 1;
    if (y < 2) y = 2;

    char input[256] = "";
    size_t len = 0;

    while (true) {
        char buf[2048];
        int p = 0;
        p += snprintf(buf + p, sizeof(buf) - (size_t)p, "\x1b[?25l");
        for (int r = 0; r < h; r++) {
            p += snprintf(buf + p, sizeof(buf) - (size_t)p, "\x1b[%d;%dH\x1b[47;30m", y + r, x);
            if (r == 0) {
                p += snprintf(buf + p, sizeof(buf) - (size_t)p, "╔═ %s ", title);
                int fill = w - 4 - (int)strlen(title);
                for (int i = 0; i < fill; i++) p += snprintf(buf + p, sizeof(buf) - (size_t)p, "═");
                p += snprintf(buf + p, sizeof(buf) - (size_t)p, "╗");
            } else if (r == h - 1) {
                p += snprintf(buf + p, sizeof(buf) - (size_t)p, "╚");
                for (int i = 0; i < w - 2; i++) p += snprintf(buf + p, sizeof(buf) - (size_t)p, "═");
                p += snprintf(buf + p, sizeof(buf) - (size_t)p, "╝");
            } else {
                p += snprintf(buf + p, sizeof(buf) - (size_t)p, "║%-*s║", w - 2, "");
            }
        }
        p += snprintf(buf + p, sizeof(buf) - (size_t)p, "\x1b[%d;%dH\x1b[47;30m%s", y + 1, x + 2, label);
        p += snprintf(buf + p, sizeof(buf) - (size_t)p, "\x1b[%d;%dH\x1b[44;93m%-*s", y + 2, x + 2, w - 4, input);
        p += snprintf(buf + p, sizeof(buf) - (size_t)p, "\x1b[%d;%dH\x1b[47;30m[Enter] OK   [Esc] Cancel", y + 4, x + 2);
        p += snprintf(buf + p, sizeof(buf) - (size_t)p, "\x1b[%d;%dH\x1b[?25h", y + 2, x + 2 + (int)len);
        plat_write_str(buf);

        TpKeyEvent ev = plat_read_key();
        if (ev.kind == KEY_MOUSE && ev.mouse_action == MOUSE_PRESS && ev.mouse_btn == 0) {
            if (ev.mouse_y == y + 4 && ev.mouse_x >= x + 2 && ev.mouse_x <= x + 12) {
                snprintf(out, out_sz, "%s", input);
                return;
            }
            if ((ev.mouse_y == y + 4 && ev.mouse_x >= x + 14) ||
                ev.mouse_x < x || ev.mouse_x >= x + w || ev.mouse_y < y || ev.mouse_y >= y + h) {
                out[0] = '\0';
                return;
            }
        }
        if (ev.kind == KEY_ESC) { out[0] = '\0'; return; }
        if (ev.kind == KEY_ENTER) { snprintf(out, out_sz, "%s", input); return; }
        if (ev.kind == KEY_BACKSPACE && len > 0) input[--len] = '\0';
        else if (ev.kind == KEY_CHAR && len + 1 < sizeof(input) && (int)len < w - 5) {
            input[len++] = ev.ch;
            input[len] = '\0';
        }
    }
}

/* Ventana modal informativa de solo lectura (Ayuda, Pila de llamadas, Acerca de 2026 JCV) */
static void show_info_modal(const char *title, const char **lines, int count) {
    int cols, rows;
    plat_get_term_size(&cols, &rows);
    int w = 62, h = count + 4;
    int x = (cols - w) / 2, y = (rows - h) / 2;
    if (x < 1) x = 1;
    if (y < 2) y = 2;

    plat_write_str("\x1b[?25l");
    for (int r = 0; r < h; r++) {
        char row[512];
        int p = snprintf(row, sizeof(row), "\x1b[%d;%dH\x1b[47;30m", y + r, x);
        if (r == 0) {
            p += snprintf(row + p, sizeof(row) - (size_t)p, "╔═ %s ", title);
            for (int i = 0; i < w - 4 - (int)strlen(title); i++) p += snprintf(row + p, sizeof(row) - (size_t)p, "═");
            snprintf(row + p, sizeof(row) - (size_t)p, "╗");
        } else if (r == h - 1) {
            p += snprintf(row + p, sizeof(row) - (size_t)p, "╚");
            for (int i = 0; i < w - 2; i++) p += snprintf(row + p, sizeof(row) - (size_t)p, "═");
            snprintf(row + p, sizeof(row) - (size_t)p, "╝");
        } else if (r <= count) {
            snprintf(row + p, sizeof(row) - (size_t)p, "║ %-*s║", w - 3, lines[r - 1]);
        } else {
            snprintf(row + p, sizeof(row) - (size_t)p, "║ %-*s║", w - 3, "Press any key or click to close...");
        }
        plat_write_str(row);
    }
    while (true) {
        TpKeyEvent ev = plat_read_key();
        if (ev.kind != KEY_MOUSE || ev.mouse_action == MOUSE_PRESS) break;
    }
}

/* Mueve la ventana visible verticalmente manteniendo el cursor dentro del area visible */
static void ide_scroll_view(TpEditor *ed, int delta) {
    int max_scroll = ed->line_count - ed->view_rows;
    if (max_scroll < 0) max_scroll = 0;
    ed->scroll_top += delta;
    if (ed->scroll_top < 0) ed->scroll_top = 0;
    if (ed->scroll_top > max_scroll) ed->scroll_top = max_scroll;
    if (ed->row < ed->scroll_top) ed->row = ed->scroll_top;
    if (ed->view_rows > 0 && ed->row >= ed->scroll_top + ed->view_rows) {
        ed->row = ed->scroll_top + ed->view_rows - 1;
    }
    if (ed->row >= ed->line_count) ed->row = ed->line_count - 1;
    int len = (int)strlen(ed->lines[ed->row]);
    if (ed->col > len) ed->col = len;
}

/* Normaliza y activa un bloque seleccionado con arrastre de raton */
static void ide_set_drag_block(TpEditor *ed, int r1, int c1, int r2, int c2) {
    if (r1 == r2 && c1 == c2) {
        ed->has_block_start = false;
        ed->has_block_end = false;
        return;
    }
    if (r2 < r1 || (r2 == r1 && c2 < c1)) {
        int tr = r1, tc = c1;
        r1 = r2; c1 = c2;
        r2 = tr; c2 = tc;
    }
    ed->blk_s_row = r1;
    ed->blk_s_col = c1;
    ed->blk_e_row = r2;
    ed->blk_e_col = c2;
    ed->has_block_start = true;
    ed->has_block_end = true;
    ed->block_visible = true;
}

/* Devuelve el indice de menu (0..7) bajo la columna de pantalla 1-based, o -1 */
static int ide_menu_at_col(int mx) {
    int start = 2;
    for (int m = 0; m < 8; m++) {
        int w = (int)strlen(MENU_TITLES[m]) + 2;
        if (mx >= start && mx < start + w) return m;
        start += w;
    }
    return -1;
}

/* Dibuja toda la pantalla del IDE en terminal usando posicionamiento absoluto por fila */
static void render_ide(IdeState *st) {
    static int last_cols = 0, last_rows = 0;
    int cols, rows;
    plat_get_term_size(&cols, &rows);
    if (cols < 32) cols = 32;
    if (rows < 10) rows = 10;

    /* Limpia restos de bordes previos si el tamano de ventana cambio */
    bool size_changed = (cols != last_cols || rows != last_rows);
    last_cols = cols;
    last_rows = rows;

    /* Calcula el area disponible para el codigo descontando barras y panel inferior */
    int bottom_h = (st->zoomed || rows < 12) ? 0 : 4;
    st->ed.view_rows = rows - 4 - bottom_h;
    if (st->ed.view_rows < 3) st->ed.view_rows = 3;
    st->ed.view_cols = cols - 9;
    if (st->ed.view_cols < 8) st->ed.view_cols = 8;

    /* Ajusta desplazamiento vertical y horizontal tras cambiar el tamano de ventana */
    int max_scroll_top = st->ed.line_count - st->ed.view_rows;
    if (max_scroll_top < 0) max_scroll_top = 0;
    if (st->ed.scroll_top > max_scroll_top) st->ed.scroll_top = max_scroll_top;
    if (st->ed.scroll_top < 0) st->ed.scroll_top = 0;
    if (st->ed.row < st->ed.scroll_top) st->ed.scroll_top = st->ed.row;
    if (st->ed.row >= st->ed.scroll_top + st->ed.view_rows) {
        st->ed.scroll_top = st->ed.row - st->ed.view_rows + 1;
    }
    if (st->ed.col < st->ed.scroll_left) st->ed.scroll_left = st->ed.col;
    if (st->ed.col >= st->ed.scroll_left + st->ed.view_cols) {
        st->ed.scroll_left = st->ed.col - st->ed.view_cols + 1;
    }

    /* Paleta ANSI dinamica: fondo negro (40) + texto blanco (97) por defecto, o azul clasico (44) */
    const char *bg = st->classic_blue ? "44" : "40";
    const char *fg_norm = st->classic_blue ? "93" : "97";
    const char *fg_kw = st->classic_blue ? "97" : "96";

    /* Oculta el cursor durante el redibujo y limpia pantalla si cambio el tamano */
    plat_write_str(size_changed ? "\x1b[?25l\x1b[0m\x1b[2J\x1b[1;1H" : "\x1b[?25l\x1b[1;1H");

    /* Fila 1: Barra de menu superior recortada estrictamente a cols columnas visuales */
    plat_write_str("\x1b[47;30m ");
    int used = 1;
    for (int m = 0; m < 8; m++) {
        int mw = (int)strlen(MENU_TITLES[m]) + 2;
        if (used + mw > cols) break;
        if (st->open_menu == m) plat_write_str("\x1b[42;97m ");
        else plat_write_str("\x1b[47;30m ");
        char hdr[32];
        snprintf(hdr, sizeof(hdr), "\x1b[31m%c\x1b[%sm%s ", MENU_TITLES[m][0],
                 st->open_menu == m ? "97" : "30", MENU_TITLES[m] + 1);
        plat_write_str(hdr);
        used += mw;
    }
    plat_write_str("\x1b[47;30m");
    for (int i = used; i < cols; i++) putchar(' ');
    fflush(stdout);

    /* Fila 2: Borde superior doble con calculo exacto de columnas visuales (sin desbordar cols) */
    char info[512];
    snprintf(info, sizeof(info), "%.180s%s -- %d:%d %s%s ",
             st->ed.file_name, st->ed.modified ? "*" : "",
             st->ed.row + 1, st->ed.col + 1,
             st->ed.insert_mode ? "Ins" : "Ovr",
             st->ed.prefix == PFX_K ? " ^K-" : (st->ed.prefix == PFX_Q ? " ^Q-" : ""));
    char seq_border[32];
    snprintf(seq_border, sizeof(seq_border), "\x1b[%s;97m", bg);
    plat_write_str("\x1b[2;1H");
    plat_write_str(seq_border);
    plat_write_str("╔══[■]══ ");
    int vis_col = 9; /* "╔" (1) + "══[■]══ " (8) */
    int max_info = (cols - 1) - vis_col;
    if (max_info > 0) {
        int ilen = (int)strlen(info);
        if (ilen > max_info) ilen = max_info;
        plat_write_raw(info, (size_t)ilen);
        vis_col += ilen;
    }
    for (int i = vis_col; i < cols - 1; i++) plat_write_str("═");
    plat_write_str("╗");

    int paused_line = (st->vm && st->vm->status == VM_PAUSED) ? st->vm->current_line : -1;

    /* Calcula posicion proporcional del pulgar en la barra vertical de desplazamiento */
    int max_scroll = st->ed.line_count - st->ed.view_rows;
    int thumb_r = 1;
    if (max_scroll > 0 && st->ed.view_rows > 3) {
        thumb_r = 1 + (st->ed.scroll_top * (st->ed.view_rows - 3)) / max_scroll;
        if (thumb_r < 1) thumb_r = 1;
        if (thumb_r > st->ed.view_rows - 2) thumb_r = st->ed.view_rows - 2;
    }

    /* Filas visibles del editor posicionadas de forma absoluta en 3 .. 3 + view_rows - 1 */
    for (int r = 0; r < st->ed.view_rows; r++) {
        int line_idx = st->ed.scroll_top + r;
        int line_num = line_idx + 1;
        bool is_bp = (line_num < 4096 && st->breakpoints[line_num]);
        bool is_paused = (paused_line == line_num);

        char row_pos[24];
        snprintf(row_pos, sizeof(row_pos), "\x1b[%d;1H", 3 + r);
        plat_write_str(row_pos);
        plat_write_str(seq_border);
        plat_write_str("║");
        if (line_idx < st->ed.line_count) {
            char gutter[64];
            snprintf(gutter, sizeof(gutter), "%s\x1b[%s;96m%4d ",
                     is_paused ? "\x1b[46;30m►" : (is_bp ? "\x1b[41;97m●" : (st->classic_blue ? "\x1b[44;93m " : "\x1b[40;97m ")),
                     is_paused ? "46" : bg, line_num);
            plat_write_str(gutter);

            const char *ln = st->ed.lines[line_idx];
            int len = (int)strlen(ln);
            int max_c = cols - 8;
            for (int off = 0; off < max_c; off++) {
                int c = st->ed.scroll_left + off;
                char ch = (c < len) ? ln[c] : ' ';
                bool in_blk = (c < len) && ed_is_in_block(&st->ed, line_idx, c);

                char cell_seq[24];
                if (is_paused || in_blk) {
                    plat_write_str("\x1b[46;30m");
                } else if (c < len) {
                    if (ln[c] == '\'') snprintf(cell_seq, sizeof(cell_seq), "\x1b[%s;92m", bg);
                    else if (isdigit((unsigned char)ln[c])) snprintf(cell_seq, sizeof(cell_seq), "\x1b[%s;95m", bg);
                    else if (isalpha((unsigned char)ln[c]) || ln[c] == '_') {
                        int ws = c;
                        while (ws > 0 && (isalnum((unsigned char)ln[ws - 1]) || ln[ws - 1] == '_')) ws--;
                        int we = c;
                        while (we < len && (isalnum((unsigned char)ln[we]) || ln[we] == '_')) we++;
                        snprintf(cell_seq, sizeof(cell_seq), "\x1b[%s;%sm", bg,
                                 is_pascal_kw(ln + ws, (size_t)(we - ws)) ? fg_kw : fg_norm);
                    } else {
                        snprintf(cell_seq, sizeof(cell_seq), "\x1b[%s;%sm", bg, fg_norm);
                    }
                    plat_write_str(cell_seq);
                } else {
                    snprintf(cell_seq, sizeof(cell_seq), "\x1b[%s;%sm", bg, fg_norm);
                    plat_write_str(cell_seq);
                }
                putchar(ch);
            }
            fflush(stdout);
        } else {
            char empty_seq[24];
            snprintf(empty_seq, sizeof(empty_seq), "\x1b[%s;%sm", bg, fg_norm);
            plat_write_str(empty_seq);
            for (int i = 0; i < cols - 2; i++) putchar(' ');
            fflush(stdout);
        }
        /* Dibuja barra de desplazamiento vertical DOS en el borde derecho (col = cols) */
        plat_write_str("\x1b[46;30m");
        if (r == 0) plat_write_str("▲");
        else if (r == st->ed.view_rows - 1) plat_write_str("▼");
        else if (r == thumb_r) plat_write_str("█");
        else plat_write_str("▓");
    }

    /* Borde inferior de la ventana del editor */
    {
        char bot_pos[24];
        snprintf(bot_pos, sizeof(bot_pos), "\x1b[%d;1H", 3 + st->ed.view_rows);
        plat_write_str(bot_pos);
        plat_write_str(seq_border);
        plat_write_str("╚");
        for (int i = 0; i < cols - 2; i++) plat_write_str("═");
        plat_write_str("╝");
    }

    /* Panel inferior acoplable con estado del compilador y lista de Watches */
    if (bottom_h > 0) {
        int base_y = 4 + st->ed.view_rows;
        char st_line[512];
        char status_seq[32];
        snprintf(st_line, sizeof(st_line), "%s", st->status);
        snprintf(status_seq, sizeof(status_seq), "\x1b[%d;1H%s ", base_y,
                 st->status_err ? "\x1b[41;97m" : (st->classic_blue ? "\x1b[44;92m" : "\x1b[40;92m"));
        plat_write_str(status_seq);
        printf("%-*.*s", cols - 1, cols - 1, st_line);
        fflush(stdout);

        char watch_seq[32];
        for (int w = 0; w < 3; w++) {
            snprintf(watch_seq, sizeof(watch_seq), "\x1b[%d;1H\x1b[%s;96m ", base_y + 1 + w, bg);
            plat_write_str(watch_seq);
            if (w < st->watch_count) {
                char val[128] = "<idle>";
                if (st->vm) tp_vm_inspect(st->vm, st->watches[w], val, sizeof(val));
                char roww[256];
                snprintf(roww, sizeof(roww), "Watch %s: %s", st->watches[w], val);
                printf("%-*.*s", cols - 1, cols - 1, roww);
            } else if (w == 0 && st->watch_count == 0) {
                printf("%-*.*s", cols - 1, cols - 1, "Watches (Ctrl+F7 to add): <none>");
            } else {
                printf("%-*.*s", cols - 1, cols - 1, "");
            }
            fflush(stdout);
        }
    }

    /* Barra inferior de atajos posicionada exactamente en la fila rows */
    {
        char bpos[24];
        snprintf(bpos, sizeof(bpos), "\x1b[%d;1H\x1b[47;30m", rows);
        plat_write_str(bpos);
        const char *bar =
            st->ed.prefix == PFX_K
                ? " ^K-  B:Begin  K:End  C:Copy  V:Move  Y:DelBlk  H:Hide  S:Save  D:Done"
                : st->ed.prefix == PFX_Q
                    ? " ^Q-  F:Find  A:Replace  L:RestoreLn  Y:DelEOL  S:Sol  D:Eol  R:Top  C:End"
                    : " F1 Help  F2 Save  F3 Open  F9 Comp  ^F9 Run  F8 Step  F7 Trace  ^F8 BP  Alt+X Exit";
        printf("%-*.*s", cols, cols, bar);
        fflush(stdout);
    }

    /* Open Dropdown Menu Overlay (clamped so it never clips off right edge) */
    if (st->open_menu >= 0 && st->open_menu < 8) {
        int mx = 2;
        for (int m = 0; m < st->open_menu; m++) mx += (int)strlen(MENU_TITLES[m]) + 2;
        if (mx + 26 > cols) mx = cols - 26;
        if (mx < 1) mx = 1;
        for (int i = 0; MENU_ITEMS[st->open_menu][i].label && (2 + i) < rows; i++) {
            const MenuEntry *me = &MENU_ITEMS[st->open_menu][i];
            bool sel = (st->menu_item == i);
            char mrow[128];
            snprintf(mrow, sizeof(mrow), "\x1b[%d;%dH%s %-15s %-8s ",
                     2 + i, mx, sel ? "\x1b[42;97m" : "\x1b[47;30m", me->label, me->shortcut);
            plat_write_str(mrow);
        }
    }

    /* Posicion final del cursor en la ventana de codigo */
    int cy = 3 + (st->ed.row - st->ed.scroll_top);
    int cx = 8 + (st->ed.col - st->ed.scroll_left);
    if (cx < 8) cx = 8;
    if (cx >= cols) cx = cols - 1;
    char cur_seq[64];
    snprintf(cur_seq, sizeof(cur_seq), "\x1b[%d;%dH\x1b[?25h", cy, cx);
    plat_write_str(cur_seq);
}

/* Compila el contenido actual del editor; ante error mueve el cursor a la linea/columna exacta */
static bool ide_compile(IdeState *st) {
    char *src = ed_get_text(&st->ed);
    TpCompileError err;
    TpProgram *p = tp_compile(src, st->ed.file_name, &err);
    free(src);
    if (!p) {
        ed_set_cursor(&st->ed, err.line - 1, err.col - 1);
        st->status_err = true;
        snprintf(st->status, sizeof(st->status), "Error %d (%d:%d): %s", err.code, err.line, err.col, err.message);
        return false;
    }
    if (st->vm) { tp_vm_free(st->vm); st->vm = NULL; }
    if (st->prog) tp_program_free(st->prog);
    st->prog = p;
    st->status_err = false;
    snprintf(st->status, sizeof(st->status), "Compiled %s (%d opcodes, %.2f ms)",
             p->program_name, p->code_len, p->compile_ms);
    return true;
}

static void sync_breakpoints(IdeState *st) {
    if (!st->vm) return;
    memcpy(st->vm->breakpoints, st->breakpoints, sizeof(st->breakpoints));
}

/* Ejecuta o continua paso a paso (Run, Step Over F8, Trace Into F7, Run to Cursor F4) */
static void ide_run_mode(IdeState *st, TpDebugMode mode, int target_line) {
    bool fresh = (!st->vm || st->vm->status == VM_HALTED || st->vm->status == VM_ERROR);
    if (fresh) {
        if (!ide_compile(st)) return;
        st->vm = tp_vm_create(st->prog);
    }
    sync_breakpoints(st);
    bool skip_once = (st->vm->status == VM_PAUSED);

    if (mode == DBG_RUN) {
        plat_enable_mouse(false);
        plat_write_str("\x1b[0m\x1b[2J\x1b[H");
    }
    TpVmStatus res = tp_vm_run(st->vm, mode, target_line, skip_once);
    if (res == VM_PAUSED) {
        ed_set_cursor(&st->ed, st->vm->current_line - 1, 0);
        st->status_err = false;
        snprintf(st->status, sizeof(st->status), "Paused at line %d", st->vm->current_line);
    } else if (res == VM_ERROR) {
        st->status_err = true;
        snprintf(st->status, sizeof(st->status), "%s", st->vm->error_msg);
        if (mode == DBG_RUN) {
            plat_write_str("\r\n\x1b[91mRuntime error. Press any key...\x1b[0m");
            plat_read_key();
        }
    } else if (res == VM_HALTED) {
        st->status_err = false;
        snprintf(st->status, sizeof(st->status), "Program finished (Exit %d)", st->vm->exit_code);
        if (mode == DBG_RUN) {
            plat_write_str("\r\n\x1b[0m[Program finished — press any key to return to IDE]");
            plat_read_key();
        }
    }
    if (mode == DBG_RUN) {
        plat_enable_mouse(true);
    }
}

/* Despacha los comandos numericos del menu superior y teclas de funcion F1..F10 */
static void ide_exec_cmd(IdeState *st, int cmd, bool *running) {
    char tmp[256];
    switch (cmd) {
        case 101:
            ed_set_text(&st->ed, "program NewProg;\nuses Crt;\nbegin\n  ClrScr;\n  WriteLn('Hello!');\n  ReadKey;\nend.\n", "NONAME.PAS");
            break;
        case 102: {
            prompt_modal("Open File", "Path (or press Esc):", tmp, sizeof(tmp));
            if (tmp[0]) {
                char *data = read_file_alloc(tmp);
                if (data) {
                    ed_set_text(&st->ed, data, tmp);
                    free(data);
                    snprintf(st->status, sizeof(st->status), "Loaded %s", tmp);
                    st->status_err = false;
                } else {
                    snprintf(st->status, sizeof(st->status), "Cannot open %s", tmp);
                    st->status_err = true;
                }
            }
            break;
        }
        case 103: {
            char *txt = ed_get_text(&st->ed);
            if (write_file_str(st->ed.file_name, txt)) {
                st->ed.modified = false;
                snprintf(st->status, sizeof(st->status), "Saved %s", st->ed.file_name);
                st->status_err = false;
            } else {
                snprintf(st->status, sizeof(st->status), "Failed to save %s", st->ed.file_name);
                st->status_err = true;
            }
            free(txt);
            break;
        }
        case 104: {
            prompt_modal("Save As", "New file name:", tmp, sizeof(tmp));
            if (tmp[0]) {
                snprintf(st->ed.file_name, sizeof(st->ed.file_name), "%s", tmp);
                char *txt = ed_get_text(&st->ed);
                write_file_str(st->ed.file_name, txt);
                free(txt);
                st->ed.modified = false;
                snprintf(st->status, sizeof(st->status), "Saved %s", tmp);
            }
            break;
        }
        case 105:
            ed_set_text(&st->ed, SAMPLE_FACTORIAL, "FACTORIAL.PAS");
            snprintf(st->status, sizeof(st->status), "Loaded FACTORIAL.PAS sample");
            break;
        case 106: *running = false; break;
        case 201: ed_undo(&st->ed); break;
        case 202: ed_handle_key(&st->ed, (TpKeyEvent){.kind = KEY_CTRL_CHAR, .ch = 'k'}); ed_handle_key(&st->ed, (TpKeyEvent){.kind = KEY_CHAR, .ch = 'b'}); break;
        case 203: ed_handle_key(&st->ed, (TpKeyEvent){.kind = KEY_CTRL_CHAR, .ch = 'k'}); ed_handle_key(&st->ed, (TpKeyEvent){.kind = KEY_CHAR, .ch = 'k'}); break;
        case 204: ed_handle_key(&st->ed, (TpKeyEvent){.kind = KEY_CTRL_CHAR, .ch = 'k'}); ed_handle_key(&st->ed, (TpKeyEvent){.kind = KEY_CHAR, .ch = 'c'}); break;
        case 205: ed_handle_key(&st->ed, (TpKeyEvent){.kind = KEY_CTRL_CHAR, .ch = 'k'}); ed_handle_key(&st->ed, (TpKeyEvent){.kind = KEY_CHAR, .ch = 'y'}); break;
        case 206: ed_handle_key(&st->ed, (TpKeyEvent){.kind = KEY_CTRL_CHAR, .ch = 'y'}); break;
        case 301:
            prompt_modal("Find", "Text to find:", tmp, sizeof(tmp));
            if (tmp[0]) {
                if (!ed_find(&st->ed, tmp)) snprintf(st->status, sizeof(st->status), "Not found: %s", tmp);
            }
            break;
        case 302: {
            char q[256], r[256];
            prompt_modal("Replace (1/2)", "Find text:", q, sizeof(q));
            if (q[0]) {
                prompt_modal("Replace (2/2)", "Replace with:", r, sizeof(r));
                int n = ed_replace_all(&st->ed, q, r);
                snprintf(st->status, sizeof(st->status), "Replaced %d occurrences", n);
            }
            break;
        }
        case 303:
            prompt_modal("Go to Line", "Line number:", tmp, sizeof(tmp));
            if (tmp[0]) ed_set_cursor(&st->ed, atoi(tmp) - 1, 0);
            break;
        case 401: ide_run_mode(st, DBG_RUN, 0); break;
        case 402:
            if (st->vm) { tp_vm_free(st->vm); st->vm = NULL; }
            snprintf(st->status, sizeof(st->status), "Program reset");
            break;
        case 403: ide_run_mode(st, DBG_RUN_TO_CURSOR, st->ed.row + 1); break;
        case 404: ide_run_mode(st, DBG_STEP_INTO, 0); break;
        case 405: ide_run_mode(st, DBG_STEP_OVER, 0); break;
        case 501: ide_compile(st); break;
        case 502:
            if (ide_compile(st)) {
                char out_bin[300];
                snprintf(out_bin, sizeof(out_bin), "%s", st->ed.file_name);
                char *dot = strrchr(out_bin, '.');
                if (dot) *dot = '\0';
#ifdef _WIN32
                strcat(out_bin, ".exe");
#endif
                TpCodegenResult cres;
                if (tp_emit_native_exe(st->prog, TP_TARGET_AUTO, out_bin, &cres)) {
                    st->status_err = false;
                    snprintf(st->status, sizeof(st->status), "Built native %s (%zu bytes)", out_bin, cres.file_bytes);
                } else {
                    st->status_err = true;
                    snprintf(st->status, sizeof(st->status), "%s", cres.message);
                }
            }
            break;
        case 503:
            if (ide_compile(st)) {
                char tpc[280];
                snprintf(tpc, sizeof(tpc), "%s.tpc", st->ed.file_name);
                tp_save_tpc(st->prog, tpc);
                snprintf(st->status, sizeof(st->status), "Exported bytecode %s", tpc);
            }
            break;
        case 601: {
            int ln = st->ed.row + 1;
            if (ln < 4096) {
                st->breakpoints[ln] = !st->breakpoints[ln];
                snprintf(st->status, sizeof(st->status), "Breakpoint %s at line %d",
                         st->breakpoints[ln] ? "set" : "removed", ln);
            }
            break;
        }
        case 602:
            prompt_modal("Add Watch", "Variable name:", tmp, sizeof(tmp));
            if (tmp[0] && st->watch_count < 16) {
                snprintf(st->watches[st->watch_count++], 64, "%.60s", tmp);
            }
            break;
        case 603: {
            const char *lines[16];
            char bufs[16][80];
            int cnt = 0;
            if (st->vm && st->vm->fp > 0) {
                for (int i = st->vm->fp - 1; i >= 0 && cnt < 15; i--) {
                    snprintf(bufs[cnt], 80, "%s (line %d)",
                             st->prog->procs[st->vm->frames[i].proc_index].name,
                             st->vm->frames[i].call_line);
                    lines[cnt] = bufs[cnt];
                    cnt++;
                }
            }
            if (cnt == 0) { lines[0] = "<Main or not paused>"; cnt = 1; }
            show_info_modal("Call Stack", lines, cnt);
            break;
        }
        case 604:
            memset(st->breakpoints, 0, sizeof(st->breakpoints));
            snprintf(st->status, sizeof(st->status), "Breakpoints cleared");
            break;
        case 701: st->zoomed = !st->zoomed; break;
        case 702:
            /* Alterna entre tema Negro/Blanco por defecto y Azul Clasico */
            st->classic_blue = !st->classic_blue;
            st->status_err = false;
            snprintf(st->status, sizeof(st->status), "Theme switched to %s",
                     st->classic_blue ? "Classic Blue" : "Black / White (Default)");
            break;
        case 801: {
            const char *hlp[] = {
                "^S/^D/^E/^X : Move     ^A/^F : Word Left/Right",
                "^Y : Delete Line       ^T : Del Word   ^U : Undo",
                "^K B / ^K K / ^K C / ^K V / ^K Y : Block Ops",
                "^Q F / ^Q A / ^Q L / ^Q Y / ^Q S / ^Q D : Quick",
                "F2 Save  F3 Open  F9 Compile  Ctrl+F9 Run",
                "F8 Step  F7 Trace  F4 Cursor  ^F8 BP  Alt+X Exit"
            };
            show_info_modal("WordStar & IDE Shortcuts", hlp, 6);
            break;
        }
        case 802: {
            const char *abt[] = {
                "Turbo Pascal 1.0 Retro IDE (C11 Cross-Platform)",
                "Single-Pass Compiler + Native x86-64 / VM + Debugger",
                "Targets: Linux, Windows, macOS",
                "Credits: 2026 JCV"
            };
            show_info_modal("About", abt, 4);
            break;
        }
    }
}

/* Restaura el modo normal del terminal y desactiva rastreo de raton al cerrar el IDE */
static void cleanup_terminal(void) {
    plat_enable_mouse(false);
    plat_write_str("\x1b[0m\x1b[?25h\x1b[2J\x1b[H");
    plat_leave_raw_mode();
}

/* Bucle principal de la interfaz TUI en raw mode */
static int run_tui(const char *initial_file) {
    IdeState st;
    memset(&st, 0, sizeof(st));
    st.open_menu = -1;
    char *loaded = initial_file ? read_file_alloc(initial_file) : NULL;
    ed_init(&st.ed, loaded ? loaded : SAMPLE_HELLO, initial_file ? initial_file : "HELLO.PAS");
    free(loaded);
    snprintf(st.status, sizeof(st.status), "Ready · Mouse, WordStar (^K, ^Q, ^Y) & Debugger active");

    plat_enter_raw_mode();
    plat_enable_mouse(true);
    atexit(cleanup_terminal);

    bool running = true;
    while (running) {
        render_ide(&st);
        TpKeyEvent ev = plat_read_key();

        /* Redibuja inmediatamente cuando la terminal cambia de tamano */
        if (ev.kind == KEY_RESIZE) {
            continue;
        }

        /* Atencion prioritaria a eventos de raton SGR/X10/Win32 */
        if (ev.kind == KEY_MOUSE) {
            int cols, rows;
            plat_get_term_size(&cols, &rows);
            if (cols < 32) cols = 32;
            if (rows < 10) rows = 10;

            if (ev.mouse_action == MOUSE_WHEEL_UP) {
                if (st.open_menu < 0) ide_scroll_view(&st.ed, -3);
                continue;
            }
            if (ev.mouse_action == MOUSE_WHEEL_DOWN) {
                if (st.open_menu < 0) ide_scroll_view(&st.ed, 3);
                continue;
            }
            if (ev.mouse_action == MOUSE_RELEASE) {
                st.mouse_dragging = false;
                continue;
            }

            /* Manejo de clics/arrastres mientras hay un menu desplegado */
            if (st.open_menu >= 0) {
                int mx = 2;
                for (int m = 0; m < st.open_menu; m++) mx += (int)strlen(MENU_TITLES[m]) + 2;
                int item_cnt = 0;
                while (MENU_ITEMS[st.open_menu][item_cnt].label) item_cnt++;

                if (ev.mouse_y == 1) {
                    int m_hit = ide_menu_at_col(ev.mouse_x);
                    if (m_hit >= 0 && (ev.mouse_action == MOUSE_PRESS || ev.mouse_action == MOUSE_DRAG)) {
                        if (ev.mouse_action == MOUSE_PRESS && m_hit == st.open_menu) {
                            st.open_menu = -1;
                        } else {
                            st.open_menu = m_hit;
                            st.menu_item = 0;
                        }
                        continue;
                    }
                }
                if (ev.mouse_x >= mx && ev.mouse_x <= mx + 26 &&
                    ev.mouse_y >= 2 && ev.mouse_y < 2 + item_cnt) {
                    st.menu_item = ev.mouse_y - 2;
                    if (ev.mouse_action == MOUSE_PRESS && ev.mouse_btn == 0) {
                        int cmd = MENU_ITEMS[st.open_menu][st.menu_item].id;
                        st.open_menu = -1;
                        ide_exec_cmd(&st, cmd, &running);
                    }
                    continue;
                }
                if (ev.mouse_action == MOUSE_PRESS) {
                    st.open_menu = -1;
                    /* Permite que un clic fuera del menu actue directamente sobre la UI */
                } else {
                    continue;
                }
            }

            /* Arrastre con boton izquierdo para marcar bloque WordStar en tiempo real */
            if (ev.mouse_action == MOUSE_DRAG && st.mouse_dragging) {
                if (ev.mouse_y >= 3 && ev.mouse_y < 3 + st.ed.view_rows) {
                    int tr = st.ed.scroll_top + (ev.mouse_y - 3);
                    if (tr >= st.ed.line_count) tr = st.ed.line_count - 1;
                    int tc = st.ed.scroll_left + (ev.mouse_x >= 8 ? ev.mouse_x - 8 : 0);
                    ed_set_cursor(&st.ed, tr, tc);
                    ide_set_drag_block(&st.ed, st.drag_anchor_row, st.drag_anchor_col, st.ed.row, st.ed.col);
                }
                continue;
            }

            if (ev.mouse_action == MOUSE_PRESS && ev.mouse_btn == 0) {
                /* Clic en barra de menus superior (fila 1) */
                if (ev.mouse_y == 1) {
                    int m_hit = ide_menu_at_col(ev.mouse_x);
                    if (m_hit >= 0) { st.open_menu = m_hit; st.menu_item = 0; }
                    continue;
                }
                /* Clic en boton [■] de la esquina superior izquierda del marco (fila 2) */
                if (ev.mouse_y == 2 && ev.mouse_x >= 3 && ev.mouse_x <= 7) {
                    ide_exec_cmd(&st, 701, &running);
                    continue;
                }
                /* Clic en barra inferior de accesos rapidos */
                if (ev.mouse_y == rows && st.ed.prefix == PFX_NONE) {
                    int x = ev.mouse_x;
                    if (x >= 2 && x <= 9) ide_exec_cmd(&st, 801, &running);
                    else if (x >= 11 && x <= 18) ide_exec_cmd(&st, 103, &running);
                    else if (x >= 20 && x <= 27) ide_exec_cmd(&st, 102, &running);
                    else if (x >= 29 && x <= 36) ide_exec_cmd(&st, 501, &running);
                    else if (x >= 38 && x <= 45) ide_exec_cmd(&st, 401, &running);
                    else if (x >= 47 && x <= 54) ide_exec_cmd(&st, 405, &running);
                    else if (x >= 56 && x <= 64) ide_exec_cmd(&st, 404, &running);
                    else if (x >= 66 && x <= 72) ide_exec_cmd(&st, 601, &running);
                    else if (x >= 74 && x <= 84) ide_exec_cmd(&st, 106, &running);
                    continue;
                }
                /* Clic dentro de la ventana del editor */
                if (ev.mouse_y >= 3 && ev.mouse_y < 3 + st.ed.view_rows) {
                    int vis_r = ev.mouse_y - 3;
                    /* Barra vertical de desplazamiento en columna derecha */
                    if (ev.mouse_x == cols) {
                        if (vis_r == 0) ide_scroll_view(&st.ed, -1);
                        else if (vis_r == st.ed.view_rows - 1) ide_scroll_view(&st.ed, 1);
                        else if (vis_r < st.ed.view_rows / 2) ide_scroll_view(&st.ed, -(st.ed.view_rows / 2));
                        else ide_scroll_view(&st.ed, st.ed.view_rows / 2);
                        continue;
                    }
                    int tr = st.ed.scroll_top + vis_r;
                    if (tr >= st.ed.line_count) tr = st.ed.line_count - 1;
                    /* Clic en el margen de numeros para activar/desactivar breakpoint */
                    if (ev.mouse_x >= 2 && ev.mouse_x <= 7) {
                        int ln = tr + 1;
                        if (ln < 4096) {
                            st.breakpoints[ln] = !st.breakpoints[ln];
                            st.status_err = false;
                            snprintf(st.status, sizeof(st.status), "Breakpoint %s at line %d",
                                     st.breakpoints[ln] ? "set" : "removed", ln);
                        }
                        continue;
                    }
                    /* Clic en el area de texto: mueve cursor e inicia posible arrastre de bloque */
                    if (ev.mouse_x >= 8 && ev.mouse_x < cols) {
                        int tc = st.ed.scroll_left + (ev.mouse_x - 8);
                        ed_set_cursor(&st.ed, tr, tc);
                        st.mouse_dragging = true;
                        st.drag_anchor_row = st.ed.row;
                        st.drag_anchor_col = st.ed.col;
                        st.ed.has_block_start = false;
                        st.ed.has_block_end = false;
                    }
                }
                continue;
            }

            /* Clic derecho en el codigo: ubica cursor y alterna breakpoint en esa linea */
            if (ev.mouse_action == MOUSE_PRESS && ev.mouse_btn == 2) {
                if (ev.mouse_y >= 3 && ev.mouse_y < 3 + st.ed.view_rows) {
                    int tr = st.ed.scroll_top + (ev.mouse_y - 3);
                    if (tr >= st.ed.line_count) tr = st.ed.line_count - 1;
                    int tc = st.ed.scroll_left + (ev.mouse_x >= 8 ? ev.mouse_x - 8 : 0);
                    ed_set_cursor(&st.ed, tr, tc);
                    ide_exec_cmd(&st, 601, &running);
                }
                continue;
            }
            continue;
        }

        if (st.open_menu >= 0) {
            if (ev.kind == KEY_ESC || ev.kind == KEY_F10) { st.open_menu = -1; }
            else if (ev.kind == KEY_RIGHT) { st.open_menu = (st.open_menu + 1) % 8; st.menu_item = 0; }
            else if (ev.kind == KEY_LEFT) { st.open_menu = (st.open_menu + 7) % 8; st.menu_item = 0; }
            else if (ev.kind == KEY_DOWN) {
                st.menu_item++;
                if (!MENU_ITEMS[st.open_menu][st.menu_item].label) st.menu_item = 0;
            } else if (ev.kind == KEY_UP) {
                int cnt = 0;
                while (MENU_ITEMS[st.open_menu][cnt].label) cnt++;
                st.menu_item = (st.menu_item + cnt - 1) % cnt;
            } else if (ev.kind == KEY_ENTER) {
                int cmd = MENU_ITEMS[st.open_menu][st.menu_item].id;
                st.open_menu = -1;
                ide_exec_cmd(&st, cmd, &running);
            }
            continue;
        }

        if (ev.kind == KEY_ALT_CHAR) {
            if (ev.ch == 'x') { running = false; continue; }
            for (int m = 0; m < 8; m++) {
                if (tolower((unsigned char)MENU_TITLES[m][0]) == ev.ch) {
                    st.open_menu = m; st.menu_item = 0; break;
                }
            }
            continue;
        }

        if (ev.kind == KEY_F1) { ide_exec_cmd(&st, 801, &running); continue; }
        if (ev.kind == KEY_F2) { ide_exec_cmd(&st, 103, &running); continue; }
        if (ev.kind == KEY_F3) { ide_exec_cmd(&st, 102, &running); continue; }
        if (ev.kind == KEY_F4) { ide_exec_cmd(&st, 403, &running); continue; }
        if (ev.kind == KEY_F5) { ide_exec_cmd(&st, 701, &running); continue; }
        if (ev.kind == KEY_F7) { ide_exec_cmd(&st, 404, &running); continue; }
        if (ev.kind == KEY_F8) { ide_exec_cmd(&st, 405, &running); continue; }
        if (ev.kind == KEY_F9) { ide_exec_cmd(&st, 501, &running); continue; }
        if (ev.kind == KEY_F10) { st.open_menu = 0; st.menu_item = 0; continue; }
        if (ev.kind == KEY_CTRL_F2) { ide_exec_cmd(&st, 402, &running); continue; }
        if (ev.kind == KEY_CTRL_F3) { ide_exec_cmd(&st, 603, &running); continue; }
        if (ev.kind == KEY_CTRL_F7) { ide_exec_cmd(&st, 602, &running); continue; }
        if (ev.kind == KEY_CTRL_F8) { ide_exec_cmd(&st, 601, &running); continue; }
        if (ev.kind == KEY_CTRL_F9) { ide_exec_cmd(&st, 401, &running); continue; }
        if (ev.kind == KEY_ALT_F9) { ide_exec_cmd(&st, 502, &running); continue; }

        TpEditorAction act = ed_handle_key(&st.ed, ev);
        if (act == ED_ACT_SAVE) ide_exec_cmd(&st, 103, &running);
        else if (act == ED_ACT_SAVE_DONE) { ide_exec_cmd(&st, 103, &running); st.open_menu = 0; st.menu_item = 0; }
        else if (act == ED_ACT_FIND) ide_exec_cmd(&st, 301, &running);
        else if (act == ED_ACT_REPLACE) ide_exec_cmd(&st, 302, &running);
    }

    if (st.vm) tp_vm_free(st.vm);
    if (st.prog) tp_program_free(st.prog);
    ed_free(&st.ed);
    return 0;
}

/* Punto de entrada principal: analiza argumentos CLI (--help, --self-test, -c, -r) o inicia el IDE */
int main(int argc, char **argv) {
    plat_init_console();

    if (argc >= 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        printf("Turbo Pascal 1.0 Portable C11 IDE & Native x86-64 Machine-Code Compiler (2026 JCV)\n"
               "Usage:\n"
               "  tp [file.pas]                               Launch retro IDE (Black default / Classic Blue in Options)\n"
               "  tp -c <file.pas> [-o out] [--target <os>]   Compile to native executable\n"
               "     Targets: linux | windows | macos | bytecode (default: host OS native)\n"
               "  tp -r <file.pas|file.tpc>                   Compile and run in terminal\n"
               "  tp --self-test                              Run C11 + native x86-64 tests\n");
        return 0;
    }

    if (argc >= 2 && strcmp(argv[1], "--self-test") == 0) {
        return run_self_tests();
    }

    if (argc >= 3 && (strcmp(argv[1], "--compile") == 0 || strcmp(argv[1], "-c") == 0)) {
        const char *in_path = argv[2];
        const char *out_arg = NULL;
        TpTargetOS target = tp_default_target_os();
        bool want_bytecode = false;

        for (int i = 3; i < argc; i++) {
            if ((strcmp(argv[i], "-o") == 0 || strcmp(argv[i], "--out") == 0) && i + 1 < argc) {
                out_arg = argv[++i];
            } else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
                const char *t = argv[++i];
                if (strcmp(t, "linux") == 0) target = TP_TARGET_LINUX_ELF64;
                else if (strcmp(t, "windows") == 0 || strcmp(t, "win") == 0) target = TP_TARGET_WIN_PE64;
                else if (strcmp(t, "macos") == 0 || strcmp(t, "mac") == 0) target = TP_TARGET_MACOS_MACH64;
                else if (strcmp(t, "bytecode") == 0 || strcmp(t, "tpc") == 0) want_bytecode = true;
            } else if (strcmp(argv[i], "--bytecode") == 0) {
                want_bytecode = true;
            }
        }

        char *src = read_file_alloc(in_path);
        if (!src) { fprintf(stderr, "Cannot open %s\n", in_path); return 1; }
        TpCompileError err;
        TpProgram *p = tp_compile(src, in_path, &err);
        free(src);
        if (!p) {
            fprintf(stderr, "Error %d (%s:%d:%d): %s\n", err.code, in_path, err.line, err.col, err.message);
            return 1;
        }

        char default_out[512];
        if (!out_arg) {
            snprintf(default_out, sizeof(default_out), "%s", in_path);
            char *dot = strrchr(default_out, '.');
            if (dot) *dot = '\0';
            if (want_bytecode) strncat(default_out, ".tpc", sizeof(default_out) - strlen(default_out) - 1);
            else if (target == TP_TARGET_WIN_PE64) strncat(default_out, ".exe", sizeof(default_out) - strlen(default_out) - 1);
            out_arg = default_out;
        }

        if (want_bytecode || (strlen(out_arg) > 4 && strcmp(out_arg + strlen(out_arg) - 4, ".tpc") == 0)) {
            tp_save_tpc(p, out_arg);
            printf("Compiled %s -> %s (%d opcodes, %.2f ms)\n", in_path, out_arg, p->code_len, p->compile_ms);
        } else {
            TpCodegenResult cres;
            if (!tp_emit_native_exe(p, target, out_arg, &cres)) {
                fprintf(stderr, "Codegen error: %s\n", cres.message);
                tp_program_free(p);
                return 1;
            }
            printf("Compiled %s -> %s [%s, %zu bytes machine code, %zu bytes binary, %.2f ms]\n",
                   in_path, out_arg, tp_target_os_name(target), cres.code_bytes, cres.file_bytes, p->compile_ms);
        }
        tp_program_free(p);
        return 0;
    }

    if (argc >= 3 && (strcmp(argv[1], "-r") == 0 || strcmp(argv[1], "--run") == 0)) {
        const char *path = argv[2];
        size_t plen = strlen(path);
        TpProgram *p = NULL;
        if (plen > 4 && strcmp(path + plen - 4, ".tpc") == 0) {
            p = tp_load_tpc(path);
            if (!p) { fprintf(stderr, "Invalid .tpc file: %s\n", path); return 1; }
        } else {
            char *src = read_file_alloc(path);
            if (!src) { fprintf(stderr, "Cannot open %s\n", path); return 1; }
            TpCompileError err;
            p = tp_compile(src, path, &err);
            free(src);
            if (!p) {
                fprintf(stderr, "Error %d (%s:%d:%d): %s\n", err.code, path, err.line, err.col, err.message);
                return 1;
            }
        }
        TpVM *vm = tp_vm_create(p);
        tp_vm_run(vm, DBG_RUN, 0, false);
        int code = vm->exit_code;
        if (vm->status == VM_ERROR) { fprintf(stderr, "\n%s\n", vm->error_msg); code = 1; }
        tp_vm_free(vm);
        tp_program_free(p);
        return code;
    }

    return run_tui(argc >= 2 ? argv[1] : NULL);
}
