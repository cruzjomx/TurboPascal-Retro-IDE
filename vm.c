/* ============================================================================
 * vm.c - Maquina Virtual de pila y depurador integrado
 * ----------------------------------------------------------------------------
 * Interpreta las instrucciones emitidas por compiler.c. Gestiona:
 *  - Valores dinamicos (enteros, reales, booleanos, chars, strings y structs)
 *  - Paso por referencia y asignacion a arreglos/records/cadenas via TpRef
 *  - Biblioteca estandar System (WriteLn, ReadLn, Str, Val, Pos, Copy, Math)
 *    y unidad Crt (ClrScr, GotoXY, TextColor, TextBackground, ReadKey, Delay)
 *  - Control de depuracion por linea (breakpoints, Step Over, Trace Into)
 * Creditos: 2026 JCV
 * ============================================================================ */

#include "vm.h"
#include "platform.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Duplica una cadena C en memoria dinamica (nunca retorna NULL para entrada no nula) */
static char *vm_strdup(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

/* Comparacion de identificadores insensible a mayusculas para Watch/Builtins */
static int vm_stricmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

/* Constructores rapidos de celdas TpVal */
static TpVal make_int(long long v) { TpVal r; r.kind = VAL_INT; r.v.i = v; return r; }
static TpVal make_real(double v) { TpVal r; r.kind = VAL_REAL; r.v.r = v; return r; }
static TpVal make_bool(bool v) { TpVal r; r.kind = VAL_BOOL; r.v.b = v; return r; }
static TpVal make_char(char v) { TpVal r; r.kind = VAL_CHAR; r.v.c = v; return r; }
static TpVal make_str(const char *s) { TpVal r; r.kind = VAL_STR; r.v.s = vm_strdup(s); return r; }

/* Copia profunda de arreglos y registros para garantizar semantica por valor en Pascal */
static TpVal clone_val(const TpVal *v) {
    if (v->kind == VAL_STR) return make_str(v->v.s);
    if (v->kind == VAL_STRUCT && v->v.st) {
        TpStruct *src = v->v.st;
        TpStruct *dst = (TpStruct *)calloc(1, sizeof(TpStruct));
        dst->is_array = src->is_array;
        dst->low = src->low;
        dst->count = src->count;
        memcpy(dst->field_names, src->field_names, sizeof(dst->field_names));
        dst->data = (TpVal *)calloc((size_t)(src->count > 0 ? src->count : 1), sizeof(TpVal));
        for (int i = 0; i < src->count; i++) dst->data[i] = clone_val(&src->data[i]);
        TpVal r; r.kind = VAL_STRUCT; r.v.st = dst;
        return r;
    }
    return *v;
}

/* Construye recursivamente el valor inicial cero/vacio segun el TpType declarado */
static TpVal default_for_type(const TpType *ty) {
    if (!ty) return make_int(0);
    switch (ty->kind) {
        case TY_INTEGER:
        case TY_ENUM:
        case TY_SUBRANGE:
            return make_int(ty->low);
        case TY_REAL: return make_real(0.0);
        case TY_BOOLEAN: return make_bool(false);
        case TY_CHAR: return make_char('\0');
        case TY_STRING: return make_str("");
        case TY_ARRAY: {
            int cnt = ty->high - ty->low + 1;
            if (cnt < 0) cnt = 0;
            TpStruct *st = (TpStruct *)calloc(1, sizeof(TpStruct));
            st->is_array = true;
            st->low = ty->low;
            st->count = cnt;
            st->data = (TpVal *)calloc((size_t)(cnt > 0 ? cnt : 1), sizeof(TpVal));
            for (int i = 0; i < cnt; i++) st->data[i] = default_for_type(ty->elem_type);
            TpVal r; r.kind = VAL_STRUCT; r.v.st = st;
            return r;
        }
        case TY_RECORD: {
            int cnt = ty->field_count;
            TpStruct *st = (TpStruct *)calloc(1, sizeof(TpStruct));
            st->is_array = false;
            st->count = cnt;
            st->data = (TpVal *)calloc((size_t)(cnt > 0 ? cnt : 1), sizeof(TpVal));
            for (int i = 0; i < cnt; i++) {
                snprintf(st->field_names[i], 64, "%s", ty->fields[i].name);
                st->data[i] = default_for_type(ty->fields[i].type);
            }
            TpVal r; r.kind = VAL_STRUCT; r.v.st = st;
            return r;
        }
        default: return make_int(0);
    }
}

/* Lee el valor almacenado en una referencia (global, local o miembro anidado) */
static TpVal read_ref(TpVM *vm, const TpRef *ref) {
    if (ref->ref_kind == 0) return vm->globals[ref->addr];
    if (ref->ref_kind == 1) return vm->frames[ref->frame_idx].locals[ref->addr];
    TpVal parent = read_ref(vm, ref->parent);
    if (ref->is_str_idx && parent.kind == VAL_STR) {
        int len = (int)strlen(parent.v.s);
        if (ref->index == 0) return make_char((char)len);
        if (ref->index >= 1 && ref->index <= len) return make_char(parent.v.s[ref->index - 1]);
        return make_char('\0');
    }
    if (parent.kind == VAL_STRUCT && parent.v.st) {
        if (ref->index < 0 || ref->index >= parent.v.st->count) {
            vm->status = VM_ERROR;
            snprintf(vm->error_msg, sizeof(vm->error_msg), "Runtime error 201: Range check error");
            return make_int(0);
        }
        return parent.v.st->data[ref->index];
    }
    return make_int(0);
}

/* Escribe un valor en una referencia (global, local, indice de string o miembro de struct) */
static void write_ref(TpVM *vm, const TpRef *ref, TpVal val) {
    if (ref->ref_kind == 0) {
        vm->globals[ref->addr] = val;
        return;
    }
    if (ref->ref_kind == 1) {
        vm->frames[ref->frame_idx].locals[ref->addr] = val;
        return;
    }
    TpVal parent = read_ref(vm, ref->parent);
    if (ref->is_str_idx && parent.kind == VAL_STR) {
        char ch = (val.kind == VAL_CHAR) ? val.v.c : (val.kind == VAL_STR ? val.v.s[0] : (char)val.v.i);
        int len = (int)strlen(parent.v.s);
        if (ref->index >= 1) {
            int new_len = ref->index > len ? ref->index : len;
            char *buf = (char *)malloc((size_t)new_len + 1);
            memset(buf, ' ', (size_t)new_len);
            memcpy(buf, parent.v.s, (size_t)len);
            buf[ref->index - 1] = ch;
            buf[new_len] = '\0';
            write_ref(vm, ref->parent, make_str(buf));
            free(buf);
        }
        return;
    }
    if (parent.kind == VAL_STRUCT && parent.v.st) {
        if (ref->index < 0 || ref->index >= parent.v.st->count) {
            vm->status = VM_ERROR;
            snprintf(vm->error_msg, sizeof(vm->error_msg), "Runtime error 201: Range check error");
            return;
        }
        parent.v.st->data[ref->index] = val;
    }
}

/* Desapila un valor; si es referencia indirecta la desreferencia automaticamente */
static TpVal pop_val(TpVM *vm) {
    TpVal v = vm->stack[--vm->sp];
    if (v.kind == VAL_REF) return read_ref(vm, v.v.ref);
    return v;
}

/* Desapila un puntero de referencia verificando que corresponda a un lvalue valido */
static TpRef *pop_ref(TpVM *vm) {
    TpVal v = vm->stack[--vm->sp];
    if (v.kind == VAL_REF) return v.v.ref;
    vm->status = VM_ERROR;
    snprintf(vm->error_msg, sizeof(vm->error_msg), "Runtime error 204: Reference expected");
    return NULL;
}

static double to_double(const TpVal *v) {
    if (v->kind == VAL_REAL) return v->v.r;
    if (v->kind == VAL_INT) return (double)v->v.i;
    if (v->kind == VAL_BOOL) return v->v.b ? 1.0 : 0.0;
    if (v->kind == VAL_CHAR) return (double)(unsigned char)v->v.c;
    return 0.0;
}

static long long to_ll(const TpVal *v) {
    if (v->kind == VAL_INT) return v->v.i;
    if (v->kind == VAL_REAL) return (long long)v->v.r;
    if (v->kind == VAL_BOOL) return v->v.b ? 1 : 0;
    if (v->kind == VAL_CHAR) return (long long)(unsigned char)v->v.c;
    return 0;
}

static void to_cstr(const TpVal *v, char *buf, size_t sz) {
    if (v->kind == VAL_STR) snprintf(buf, sz, "%s", v->v.s ? v->v.s : "");
    else if (v->kind == VAL_CHAR) { buf[0] = v->v.c; buf[1] = '\0'; }
    else if (v->kind == VAL_BOOL) snprintf(buf, sz, "%s", v->v.b ? "TRUE" : "FALSE");
    else if (v->kind == VAL_INT) snprintf(buf, sz, "%lld", v->v.i);
    else if (v->kind == VAL_REAL) snprintf(buf, sz, "%g", v->v.r);
    else snprintf(buf, sz, "<struct>");
}

/* Emite texto por pantalla o al buffer de captura durante las autopruebas */
static void vm_emit_output(TpVM *vm, const char *s) {
    size_t len = strlen(s);
    if (vm->capture_output) {
        if (vm->captured_len + len + 1 >= vm->captured_cap) {
            vm->captured_cap = vm->captured_cap ? (vm->captured_cap * 2 + len + 1) : (len + 256);
            vm->captured_buf = (char *)realloc(vm->captured_buf, vm->captured_cap);
        }
        memcpy(vm->captured_buf + vm->captured_len, s, len);
        vm->captured_len += len;
        vm->captured_buf[vm->captured_len] = '\0';
    } else {
        plat_write_raw(s, len);
    }
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\n') { vm->crt_x = 1; vm->crt_y++; }
        else vm->crt_x++;
    }
}

/* Lee una linea desde las entradas inyectadas (tests) o desde el teclado en raw mode */
static void vm_read_line(TpVM *vm, char *buf, size_t sz) {
    if (vm->feed_lines && vm->feed_line_idx < vm->feed_line_count) {
        snprintf(buf, sz, "%s", vm->feed_lines[vm->feed_line_idx++]);
        vm_emit_output(vm, buf);
        vm_emit_output(vm, "\n");
        return;
    }
    size_t pos = 0;
    while (pos + 1 < sz) {
        TpKeyEvent ev = plat_read_key();
        if (ev.kind == KEY_ENTER) {
            vm_emit_output(vm, "\n");
            break;
        }
        if (ev.kind == KEY_BACKSPACE) {
            if (pos > 0) {
                pos--;
                vm_emit_output(vm, "\b \b");
            }
        } else if (ev.kind == KEY_CHAR) {
            buf[pos++] = ev.ch;
            char tmp[2] = {ev.ch, '\0'};
            vm_emit_output(vm, tmp);
        }
    }
    buf[pos] = '\0';
}

/* Ejecuta rutinas integradas de las unidades System y Crt (E/S, cadenas, ANSI y matematicas) */
static void exec_builtin(TpVM *vm, const TpInstr *in) {
    const char *name = in->arg_str ? in->arg_str : "";
    static const int ANSI_FG[16] = {30,34,32,36,31,35,33,37,90,94,92,96,91,95,93,97};
    static const int ANSI_BG[8]  = {40,44,42,46,41,45,43,47};

    if (strncmp(name, "write:", 6) == 0 || strncmp(name, "writeln:", 8) == 0) {
        bool nl = (name[5] == 'l');
        const char *spec = strchr(name, ':') + 1;
        int modes[32], n = 0;
        if (*spec) {
            const char *p = spec;
            while (*p && n < 32) {
                modes[n++] = *p - '0';
                p++;
                if (*p == ',') p++;
            }
        }
        char *parts[32];
        for (int i = n - 1; i >= 0; i--) {
            int w = -1, d = -1;
            if (modes[i] == 2) { d = (int)to_ll(&(TpVal){0}); d = (int)pop_val(vm).v.i; w = (int)pop_val(vm).v.i; }
            else if (modes[i] == 1) { w = (int)pop_val(vm).v.i; }
            TpVal val = pop_val(vm);
            char raw[512];
            if (val.kind == VAL_REAL && d >= 0) snprintf(raw, sizeof(raw), "%.*f", d, val.v.r);
            else if (val.kind == VAL_REAL) snprintf(raw, sizeof(raw), "%g", val.v.r);
            else to_cstr(&val, raw, sizeof(raw));

            int rlen = (int)strlen(raw);
            if (w > rlen) {
                char *padded = (char *)malloc((size_t)w + 1);
                memset(padded, ' ', (size_t)(w - rlen));
                memcpy(padded + (w - rlen), raw, (size_t)rlen + 1);
                parts[i] = padded;
            } else {
                parts[i] = vm_strdup(raw);
            }
        }
        for (int i = 0; i < n; i++) {
            vm_emit_output(vm, parts[i]);
            free(parts[i]);
        }
        if (nl) vm_emit_output(vm, "\n");
        return;
    }

    if (strcmp(name, "readln") == 0) {
        int count = (int)in->arg_int;
        TpRef *refs[16];
        int kinds[16];
        for (int i = count - 1; i >= 0; i--) {
            kinds[i] = (int)pop_val(vm).v.i;
            refs[i] = pop_ref(vm);
        }
        char line[512];
        vm_read_line(vm, line, sizeof(line));
        char *cursor = line;
        for (int i = 0; i < count; i++) {
            if (!refs[i]) continue;
            if (kinds[i] == TY_STRING) {
                write_ref(vm, refs[i], make_str(cursor));
                cursor += strlen(cursor);
            } else if (kinds[i] == TY_CHAR) {
                write_ref(vm, refs[i], make_char(*cursor ? *cursor++ : '\0'));
            } else if (kinds[i] == TY_REAL) {
                char *end = NULL;
                double v = strtod(cursor, &end);
                write_ref(vm, refs[i], make_real(v));
                if (end) cursor = end;
            } else {
                char *end = NULL;
                long long v = strtoll(cursor, &end, 10);
                write_ref(vm, refs[i], make_int(v));
                if (end) cursor = end;
            }
        }
        return;
    }

    if (strcmp(name, "clrscr") == 0) {
        if (!vm->capture_output) plat_write_str("\x1b[2J\x1b[H");
        vm->crt_x = 1; vm->crt_y = 1;
        return;
    }
    if (strcmp(name, "clreol") == 0) {
        if (!vm->capture_output) plat_write_str("\x1b[K");
        return;
    }
    if (strcmp(name, "gotoxy") == 0) {
        int y = (int)to_ll(&(TpVal){VAL_INT, {.i = pop_val(vm).v.i}});
        TpVal vx = pop_val(vm);
        int x = (int)to_ll(&vx);
        vm->crt_x = x < 1 ? 1 : x;
        vm->crt_y = y < 1 ? 1 : y;
        if (!vm->capture_output) {
            char seq[32];
            snprintf(seq, sizeof(seq), "\x1b[%d;%dH", vm->crt_y, vm->crt_x);
            plat_write_str(seq);
        }
        return;
    }
    if (strcmp(name, "textcolor") == 0) {
        TpVal vc = pop_val(vm);
        int c = ((int)to_ll(&vc) % 16 + 16) % 16;
        if (!vm->capture_output) {
            char seq[16];
            snprintf(seq, sizeof(seq), "\x1b[%dm", ANSI_FG[c]);
            plat_write_str(seq);
        }
        return;
    }
    if (strcmp(name, "textbackground") == 0) {
        TpVal vc = pop_val(vm);
        int c = ((int)to_ll(&vc) % 8 + 8) % 8;
        if (!vm->capture_output) {
            char seq[16];
            snprintf(seq, sizeof(seq), "\x1b[%dm", ANSI_BG[c]);
            plat_write_str(seq);
        }
        return;
    }
    if (strcmp(name, "normvideo") == 0) {
        if (!vm->capture_output) plat_write_str("\x1b[0m");
        return;
    }
    if (strcmp(name, "wherex") == 0) { vm->stack[vm->sp++] = make_int(vm->crt_x); return; }
    if (strcmp(name, "wherey") == 0) { vm->stack[vm->sp++] = make_int(vm->crt_y); return; }
    if (strcmp(name, "keypressed") == 0) {
        vm->stack[vm->sp++] = make_bool(vm->capture_output ? false : plat_kbhit());
        return;
    }
    if (strcmp(name, "readkey") == 0) {
        if (vm->capture_output) {
            vm->stack[vm->sp++] = make_char('\0');
        } else {
            TpKeyEvent ev = plat_read_key();
            vm->stack[vm->sp++] = make_char(ev.kind == KEY_CHAR ? ev.ch : (ev.kind == KEY_ENTER ? '\r' : '\0'));
        }
        return;
    }
    if (strcmp(name, "delay") == 0) {
        TpVal vd = pop_val(vm);
        if (!vm->capture_output) plat_sleep_ms((int)to_ll(&vd));
        return;
    }

    if (strcmp(name, "inc") == 0 || strcmp(name, "dec") == 0) {
        long long delta = 1;
        if (in->arg_int == 2) { TpVal d = pop_val(vm); delta = to_ll(&d); }
        TpRef *ref = pop_ref(vm);
        if (!ref) return;
        TpVal cur = read_ref(vm, ref);
        long long sign = (strcmp(name, "inc") == 0) ? 1 : -1;
        if (cur.kind == VAL_CHAR) write_ref(vm, ref, make_char((char)(cur.v.c + sign * delta)));
        else write_ref(vm, ref, make_int(to_ll(&cur) + sign * delta));
        return;
    }

    if (strcmp(name, "length") == 0) {
        TpVal v = pop_val(vm);
        char b[512]; to_cstr(&v, b, sizeof(b));
        vm->stack[vm->sp++] = make_int((long long)strlen(b));
        return;
    }
    if (strcmp(name, "copy") == 0) {
        TpVal vc = pop_val(vm); int cnt = (int)to_ll(&vc);
        TpVal vi = pop_val(vm); int idx = (int)to_ll(&vi);
        TpVal vs = pop_val(vm);
        char b[512]; to_cstr(&vs, b, sizeof(b));
        int len = (int)strlen(b);
        int start = idx > 1 ? idx - 1 : 0;
        if (start > len) start = len;
        if (cnt < 0) cnt = 0;
        if (start + cnt > len) cnt = len - start;
        char out[512];
        memcpy(out, b + start, (size_t)cnt);
        out[cnt] = '\0';
        vm->stack[vm->sp++] = make_str(out);
        return;
    }
    if (strcmp(name, "concat") == 0) {
        int argc = (int)in->arg_int;
        char parts[16][512];
        for (int i = argc - 1; i >= 0; i--) {
            TpVal v = pop_val(vm);
            to_cstr(&v, parts[i], 512);
        }
        char out[1024];
        size_t pos = 0;
        for (int i = 0; i < argc && pos + 1 < sizeof(out); i++) {
            size_t len = strlen(parts[i]);
            size_t avail = sizeof(out) - 1 - pos;
            if (len > avail) len = avail;
            memcpy(out + pos, parts[i], len);
            pos += len;
        }
        out[pos] = '\0';
        vm->stack[vm->sp++] = make_str(out);
        return;
    }
    if (strcmp(name, "pos") == 0) {
        TpVal vs = pop_val(vm);
        TpVal vsub = pop_val(vm);
        char s[512], sub[512];
        to_cstr(&vs, s, sizeof(s));
        to_cstr(&vsub, sub, sizeof(sub));
        char *f = strstr(s, sub);
        vm->stack[vm->sp++] = make_int(f ? (long long)(f - s + 1) : 0);
        return;
    }
    if (strcmp(name, "delete") == 0) {
        TpVal vc = pop_val(vm); int cnt = (int)to_ll(&vc);
        TpVal vi = pop_val(vm); int idx = (int)to_ll(&vi);
        TpRef *ref = pop_ref(vm);
        if (!ref) return;
        TpVal cur = read_ref(vm, ref);
        char s[512]; to_cstr(&cur, s, sizeof(s));
        int len = (int)strlen(s);
        int start = idx > 1 ? idx - 1 : 0;
        if (start < len && cnt > 0) {
            int rem = len - (start + cnt);
            if (rem < 0) rem = 0;
            memmove(s + start, s + (start + cnt < len ? start + cnt : len), (size_t)rem + 1);
        }
        write_ref(vm, ref, make_str(s));
        return;
    }
    if (strcmp(name, "insert") == 0) {
        TpVal vi = pop_val(vm); int idx = (int)to_ll(&vi);
        TpRef *ref = pop_ref(vm);
        TpVal vsub = pop_val(vm);
        if (!ref) return;
        TpVal cur = read_ref(vm, ref);
        char s[512], sub[512], out[1024];
        to_cstr(&cur, s, sizeof(s));
        to_cstr(&vsub, sub, sizeof(sub));
        int len = (int)strlen(s);
        int pos = idx > 1 ? idx - 1 : 0;
        if (pos > len) pos = len;
        memcpy(out, s, (size_t)pos);
        out[pos] = '\0';
        strncat(out, sub, sizeof(out) - strlen(out) - 1);
        strncat(out, s + pos, sizeof(out) - strlen(out) - 1);
        write_ref(vm, ref, make_str(out));
        return;
    }
    if (strcmp(name, "upcase") == 0) {
        TpVal v = pop_val(vm);
        char c = (v.kind == VAL_CHAR) ? v.v.c : (v.kind == VAL_STR ? v.v.s[0] : '\0');
        vm->stack[vm->sp++] = make_char((char)toupper((unsigned char)c));
        return;
    }
    if (strcmp(name, "ord") == 0) {
        TpVal v = pop_val(vm);
        if (v.kind == VAL_CHAR) vm->stack[vm->sp++] = make_int((unsigned char)v.v.c);
        else if (v.kind == VAL_STR) vm->stack[vm->sp++] = make_int((unsigned char)v.v.s[0]);
        else vm->stack[vm->sp++] = make_int(to_ll(&v));
        return;
    }
    if (strcmp(name, "chr") == 0) {
        TpVal v = pop_val(vm);
        vm->stack[vm->sp++] = make_char((char)to_ll(&v));
        return;
    }
    if (strcmp(name, "str") == 0) {
        TpRef *ref = pop_ref(vm);
        TpVal v = pop_val(vm);
        if (!ref) return;
        char b[128]; to_cstr(&v, b, sizeof(b));
        write_ref(vm, ref, make_str(b));
        return;
    }
    if (strcmp(name, "val") == 0) {
        TpRef *cref = pop_ref(vm);
        TpRef *nref = pop_ref(vm);
        TpVal vs = pop_val(vm);
        if (!cref || !nref) return;
        char s[256]; to_cstr(&vs, s, sizeof(s));
        char *end = NULL;
        long long n = strtoll(s, &end, 10);
        if (s[0] && end && *end == '\0') {
            write_ref(vm, nref, make_int(n));
            write_ref(vm, cref, make_int(0));
        } else {
            write_ref(vm, nref, make_int(0));
            write_ref(vm, cref, make_int(1));
        }
        return;
    }
    if (strcmp(name, "abs") == 0) {
        TpVal v = pop_val(vm);
        if (v.kind == VAL_REAL) vm->stack[vm->sp++] = make_real(fabs(v.v.r));
        else { long long i = to_ll(&v); vm->stack[vm->sp++] = make_int(i < 0 ? -i : i); }
        return;
    }
    if (strcmp(name, "sqr") == 0) {
        TpVal v = pop_val(vm);
        if (v.kind == VAL_REAL) vm->stack[vm->sp++] = make_real(v.v.r * v.v.r);
        else { long long i = to_ll(&v); vm->stack[vm->sp++] = make_int(i * i); }
        return;
    }
    if (strcmp(name, "sqrt") == 0) { TpVal v = pop_val(vm); vm->stack[vm->sp++] = make_real(sqrt(to_double(&v))); return; }
    if (strcmp(name, "sin") == 0)  { TpVal v = pop_val(vm); vm->stack[vm->sp++] = make_real(sin(to_double(&v))); return; }
    if (strcmp(name, "cos") == 0)  { TpVal v = pop_val(vm); vm->stack[vm->sp++] = make_real(cos(to_double(&v))); return; }
    if (strcmp(name, "round") == 0){ TpVal v = pop_val(vm); vm->stack[vm->sp++] = make_int((long long)llround(to_double(&v))); return; }
    if (strcmp(name, "trunc") == 0){ TpVal v = pop_val(vm); vm->stack[vm->sp++] = make_int((long long)to_double(&v)); return; }
    if (strcmp(name, "odd") == 0)  { TpVal v = pop_val(vm); vm->stack[vm->sp++] = make_bool((to_ll(&v) & 1) != 0); return; }
    if (strcmp(name, "succ") == 0) {
        TpVal v = pop_val(vm);
        if (v.kind == VAL_CHAR) vm->stack[vm->sp++] = make_char((char)(v.v.c + 1));
        else vm->stack[vm->sp++] = make_int(to_ll(&v) + 1);
        return;
    }
    if (strcmp(name, "pred") == 0) {
        TpVal v = pop_val(vm);
        if (v.kind == VAL_CHAR) vm->stack[vm->sp++] = make_char((char)(v.v.c - 1));
        else vm->stack[vm->sp++] = make_int(to_ll(&v) - 1);
        return;
    }
    if (strcmp(name, "randomize") == 0) {
        vm->rng_state = (unsigned int)time(NULL) ^ 0x5f3759dfU;
        return;
    }
    if (strcmp(name, "random") == 0) {
        vm->rng_state = vm->rng_state * 1664525U + 1013904223U;
        double r = (double)vm->rng_state / 4294967296.0;
        if (in->arg_int == 1) {
            TpVal vl = pop_val(vm);
            long long lim = to_ll(&vl);
            if (lim < 1) lim = 1;
            vm->stack[vm->sp++] = make_int((long long)(r * (double)lim));
        } else {
            vm->stack[vm->sp++] = make_real(r);
        }
        return;
    }
}

/* Reserva la estructura TpVM y prepara los slots globales del programa */
TpVM *tp_vm_create(TpProgram *prog) {
    TpVM *vm = (TpVM *)calloc(1, sizeof(TpVM));
    vm->prog = prog;
    vm->rng_state = 123456789U;
    tp_vm_reset(vm);
    return vm;
}

/* Libera pila de llamadas, globales y buffer de captura */
void tp_vm_free(TpVM *vm) {
    if (!vm) return;
    free(vm->globals);
    for (int i = 0; i < vm->fp; i++) free(vm->frames[i].locals);
    free(vm->captured_buf);
    free(vm);
}

/* Reinicia el estado de ejecucion para correr o depurar desde la instruccion 0 */
void tp_vm_reset(TpVM *vm) {
    for (int i = 0; i < vm->fp; i++) free(vm->frames[i].locals);
    free(vm->globals);
    vm->ip = 0;
    vm->sp = 0;
    vm->fp = 0;
    vm->global_count = vm->prog->global_count > 0 ? vm->prog->global_count : 1;
    vm->globals = (TpVal *)calloc((size_t)vm->global_count, sizeof(TpVal));
    vm->status = VM_IDLE;
    vm->current_line = 1;
    vm->exit_code = 0;
    vm->error_msg[0] = '\0';
    vm->captured_len = 0;
    if (vm->captured_buf) vm->captured_buf[0] = '\0';
    vm->feed_line_idx = 0;
    vm->crt_x = 1;
    vm->crt_y = 1;
}

/* Bucle principal de interpretacion fetch-decode-execute con soporte de depuracion por linea */
TpVmStatus tp_vm_run(TpVM *vm, TpDebugMode mode, int target_line, bool skip_current_once) {
    int start_line = (vm->status == VM_IDLE) ? -1 : vm->current_line;
    int start_depth = vm->fp;
    bool skip_once = skip_current_once;
    vm->status = VM_RUNNING;

    while (vm->status == VM_RUNNING) {
        if (vm->ip < 0 || vm->ip >= vm->prog->code_len) {
            vm->status = VM_HALTED;
            break;
        }
        const TpInstr *in = &vm->prog->code[vm->ip];

        /* Intercepta marcadores de linea para pausar en breakpoints, Step Over o Trace Into */
        if (in->op == OP_LINE_MARK) {
            int ln = (int)in->arg_int;
            if (skip_once && ln == start_line && vm->fp == start_depth) {
                skip_once = false;
            } else {
                bool pause = false;
                if (mode == DBG_RUN && ln >= 0 && ln < 4096 && vm->breakpoints[ln]) pause = true;
                else if (mode == DBG_RUN_TO_CURSOR && ln == target_line) pause = true;
                else if (mode == DBG_STEP_INTO && ln != start_line) pause = true;
                else if (mode == DBG_STEP_OVER && vm->fp <= start_depth && ln != start_line) pause = true;

                if (pause) {
                    vm->current_line = ln;
                    vm->status = VM_PAUSED;
                    return VM_PAUSED;
                }
            }
        }

        vm->ip++;
        switch (in->op) {
            case OP_NOP: break;
            case OP_LINE_MARK: vm->current_line = (int)in->arg_int; break;
            case OP_HALT:
                vm->exit_code = vm->sp > 0 ? (int)to_ll(&(TpVal){VAL_INT, {.i = pop_val(vm).v.i}}) : 0;
                vm->status = VM_HALTED;
                break;
            case OP_PUSH_INT: vm->stack[vm->sp++] = make_int(in->arg_int); break;
            case OP_PUSH_REAL: vm->stack[vm->sp++] = make_real(in->arg_real); break;
            case OP_PUSH_BOOL: vm->stack[vm->sp++] = make_bool(in->arg_int != 0); break;
            case OP_PUSH_STR:
                if (in->arg_int == 1) vm->stack[vm->sp++] = make_char(in->arg_str ? in->arg_str[0] : '\0');
                else vm->stack[vm->sp++] = make_str(in->arg_str);
                break;
            case OP_POP: if (vm->sp > 0) vm->sp--; break;
            case OP_LOAD_GLOBAL: vm->stack[vm->sp++] = vm->globals[in->arg_int]; break;
            case OP_STORE_GLOBAL: vm->globals[in->arg_int] = pop_val(vm); break;
            case OP_STORE_RAW_GLOBAL: vm->globals[in->arg_int] = vm->stack[--vm->sp]; break;
            case OP_LOAD_LOCAL: vm->stack[vm->sp++] = vm->frames[vm->fp - 1].locals[in->arg_int]; break;
            case OP_STORE_LOCAL: vm->frames[vm->fp - 1].locals[in->arg_int] = pop_val(vm); break;
            case OP_STORE_RAW_LOCAL: vm->frames[vm->fp - 1].locals[in->arg_int] = vm->stack[--vm->sp]; break;
            case OP_ADDR_GLOBAL: {
                TpRef *r = (TpRef *)calloc(1, sizeof(TpRef));
                r->ref_kind = 0; r->addr = (int)in->arg_int;
                TpVal v; v.kind = VAL_REF; v.v.ref = r;
                vm->stack[vm->sp++] = v;
                break;
            }
            case OP_ADDR_LOCAL: {
                TpRef *r = (TpRef *)calloc(1, sizeof(TpRef));
                r->ref_kind = 1; r->frame_idx = vm->fp - 1; r->addr = (int)in->arg_int;
                TpVal v; v.kind = VAL_REF; v.v.ref = r;
                vm->stack[vm->sp++] = v;
                break;
            }
            case OP_ADDR_MEMBER: {
                TpVal idxv = pop_val(vm);
                TpRef *parent = pop_ref(vm);
                if (!parent) break;
                TpRef *r = (TpRef *)calloc(1, sizeof(TpRef));
                r->ref_kind = 2; r->parent = parent; r->index = (int)to_ll(&idxv);
                r->is_str_idx = (in->arg_int == 1);
                TpVal v; v.kind = VAL_REF; v.v.ref = r;
                vm->stack[vm->sp++] = v;
                break;
            }
            case OP_LOAD_INDIRECT: {
                TpRef *r = pop_ref(vm);
                if (r) vm->stack[vm->sp++] = read_ref(vm, r);
                break;
            }
            case OP_STORE_INDIRECT: {
                TpVal val = pop_val(vm);
                TpRef *r = pop_ref(vm);
                if (r) write_ref(vm, r, val);
                break;
            }
            case OP_CLONE_STRUCT: {
                TpVal val = pop_val(vm);
                vm->stack[vm->sp++] = clone_val(&val);
                break;
            }
            case OP_INIT_ARRAY:
            case OP_INIT_RECORD: {
                TpVal st = default_for_type(in->arg_type);
                if (in->arg_int2 == 1) vm->globals[in->arg_int] = st;
                else vm->frames[vm->fp - 1].locals[in->arg_int] = st;
                break;
            }
            case OP_ADD: {
                TpVal b = pop_val(vm), a = pop_val(vm);
                if (a.kind == VAL_STR || b.kind == VAL_STR) {
                    char sa[512], sb[512], out[1024];
                    to_cstr(&a, sa, sizeof(sa)); to_cstr(&b, sb, sizeof(sb));
                    snprintf(out, sizeof(out), "%s%s", sa, sb);
                    vm->stack[vm->sp++] = make_str(out);
                } else if (a.kind == VAL_REAL || b.kind == VAL_REAL) {
                    vm->stack[vm->sp++] = make_real(to_double(&a) + to_double(&b));
                } else {
                    vm->stack[vm->sp++] = make_int(to_ll(&a) + to_ll(&b));
                }
                break;
            }
            case OP_SUB: {
                TpVal b = pop_val(vm), a = pop_val(vm);
                if (a.kind == VAL_REAL || b.kind == VAL_REAL) vm->stack[vm->sp++] = make_real(to_double(&a) - to_double(&b));
                else vm->stack[vm->sp++] = make_int(to_ll(&a) - to_ll(&b));
                break;
            }
            case OP_MUL: {
                TpVal b = pop_val(vm), a = pop_val(vm);
                if (a.kind == VAL_REAL || b.kind == VAL_REAL) vm->stack[vm->sp++] = make_real(to_double(&a) * to_double(&b));
                else vm->stack[vm->sp++] = make_int(to_ll(&a) * to_ll(&b));
                break;
            }
            case OP_FDIV: {
                TpVal b = pop_val(vm), a = pop_val(vm);
                double db = to_double(&b);
                if (db == 0.0) { vm->status = VM_ERROR; snprintf(vm->error_msg, sizeof(vm->error_msg), "Runtime error 200: Division by zero"); }
                else vm->stack[vm->sp++] = make_real(to_double(&a) / db);
                break;
            }
            case OP_IDIV: {
                TpVal b = pop_val(vm), a = pop_val(vm);
                long long ib = to_ll(&b);
                if (ib == 0) { vm->status = VM_ERROR; snprintf(vm->error_msg, sizeof(vm->error_msg), "Runtime error 200: Division by zero"); }
                else vm->stack[vm->sp++] = make_int(to_ll(&a) / ib);
                break;
            }
            case OP_MOD: {
                TpVal b = pop_val(vm), a = pop_val(vm);
                long long ib = to_ll(&b);
                if (ib == 0) { vm->status = VM_ERROR; snprintf(vm->error_msg, sizeof(vm->error_msg), "Runtime error 200: Division by zero"); }
                else vm->stack[vm->sp++] = make_int(to_ll(&a) % ib);
                break;
            }
            case OP_NEG: {
                TpVal a = pop_val(vm);
                if (a.kind == VAL_REAL) vm->stack[vm->sp++] = make_real(-a.v.r);
                else vm->stack[vm->sp++] = make_int(-to_ll(&a));
                break;
            }
            case OP_AND: {
                TpVal b = pop_val(vm), a = pop_val(vm);
                if (a.kind == VAL_BOOL && b.kind == VAL_BOOL) vm->stack[vm->sp++] = make_bool(a.v.b && b.v.b);
                else vm->stack[vm->sp++] = make_int(to_ll(&a) & to_ll(&b));
                break;
            }
            case OP_OR: {
                TpVal b = pop_val(vm), a = pop_val(vm);
                if (a.kind == VAL_BOOL && b.kind == VAL_BOOL) vm->stack[vm->sp++] = make_bool(a.v.b || b.v.b);
                else vm->stack[vm->sp++] = make_int(to_ll(&a) | to_ll(&b));
                break;
            }
            case OP_XOR: {
                TpVal b = pop_val(vm), a = pop_val(vm);
                if (a.kind == VAL_BOOL && b.kind == VAL_BOOL) vm->stack[vm->sp++] = make_bool(a.v.b != b.v.b);
                else vm->stack[vm->sp++] = make_int(to_ll(&a) ^ to_ll(&b));
                break;
            }
            case OP_NOT: {
                TpVal a = pop_val(vm);
                if (a.kind == VAL_BOOL) vm->stack[vm->sp++] = make_bool(!a.v.b);
                else vm->stack[vm->sp++] = make_int(~to_ll(&a));
                break;
            }
            case OP_SHL: { TpVal b = pop_val(vm), a = pop_val(vm); vm->stack[vm->sp++] = make_int(to_ll(&a) << to_ll(&b)); break; }
            case OP_SHR: { TpVal b = pop_val(vm), a = pop_val(vm); vm->stack[vm->sp++] = make_int(to_ll(&a) >> to_ll(&b)); break; }
            case OP_EQ:
            case OP_NEQ:
            case OP_LT:
            case OP_LTE:
            case OP_GT:
            case OP_GTE: {
                TpVal b = pop_val(vm), a = pop_val(vm);
                int cmp = 0;
                if (a.kind == VAL_STR || b.kind == VAL_STR || (a.kind == VAL_CHAR && b.kind == VAL_CHAR)) {
                    char sa[512], sb[512];
                    to_cstr(&a, sa, sizeof(sa)); to_cstr(&b, sb, sizeof(sb));
                    cmp = strcmp(sa, sb);
                } else if (a.kind == VAL_REAL || b.kind == VAL_REAL) {
                    double da = to_double(&a), db = to_double(&b);
                    cmp = (da < db) ? -1 : (da > db ? 1 : 0);
                } else {
                    long long ia = to_ll(&a), ib = to_ll(&b);
                    cmp = (ia < ib) ? -1 : (ia > ib ? 1 : 0);
                }
                bool res = false;
                if (in->op == OP_EQ) res = (cmp == 0);
                else if (in->op == OP_NEQ) res = (cmp != 0);
                else if (in->op == OP_LT) res = (cmp < 0);
                else if (in->op == OP_LTE) res = (cmp <= 0);
                else if (in->op == OP_GT) res = (cmp > 0);
                else if (in->op == OP_GTE) res = (cmp >= 0);
                vm->stack[vm->sp++] = make_bool(res);
                break;
            }
            case OP_JUMP: vm->ip = (int)in->arg_int; break;
            case OP_JUMP_IF_FALSE: { TpVal c = pop_val(vm); if (!c.v.b) vm->ip = (int)in->arg_int; break; }
            case OP_JUMP_IF_TRUE: { TpVal c = pop_val(vm); if (c.v.b) vm->ip = (int)in->arg_int; break; }
            case OP_CALL: {
                int pidx = (int)in->arg_int;
                int argc = (int)in->arg_int2;
                TpProcMeta *meta = &vm->prog->procs[pidx];
                TpFrame *fr = &vm->frames[vm->fp++];
                fr->proc_index = pidx;
                fr->return_ip = vm->ip;
                fr->call_line = vm->current_line;
                fr->local_count = meta->local_size > 0 ? meta->local_size : 1;
                fr->locals = (TpVal *)calloc((size_t)fr->local_count, sizeof(TpVal));
                for (int i = argc - 1; i >= 0; i--) {
                    fr->locals[meta->params[i].addr] = vm->stack[--vm->sp];
                }
                if (meta->is_function) {
                    fr->locals[0] = make_int(0);
                }
                vm->ip = meta->entry_ip;
                break;
            }
            case OP_RET: {
                if (vm->fp == 0) { vm->status = VM_HALTED; break; }
                TpFrame *fr = &vm->frames[--vm->fp];
                TpProcMeta *meta = &vm->prog->procs[fr->proc_index];
                if (meta->is_function) {
                    vm->stack[vm->sp++] = fr->locals[0];
                }
                vm->ip = fr->return_ip;
                free(fr->locals);
                break;
            }
            case OP_BUILTIN:
                exec_builtin(vm, in);
                break;
        }
    }
    return vm->status;
}

void tp_val_format(const TpVal *val, char *out, size_t out_sz) {
    if (!val) { snprintf(out, out_sz, "<null>"); return; }
    if (val->kind == VAL_STR) snprintf(out, out_sz, "'%s'", val->v.s ? val->v.s : "");
    else if (val->kind == VAL_CHAR) snprintf(out, out_sz, "'%c'", val->v.c);
    else if (val->kind == VAL_STRUCT && val->v.st) {
        snprintf(out, out_sz, val->v.st->is_array ? "[array:%d]" : "(record:%d)", val->v.st->count);
    } else to_cstr(val, out, out_sz);
}

bool tp_vm_inspect(TpVM *vm, const char *expr, char *out, size_t out_sz) {
    if (!vm || !expr || !*expr) return false;
    if (vm->fp > 0) {
        TpFrame *fr = &vm->frames[vm->fp - 1];
        TpProcMeta *meta = &vm->prog->procs[fr->proc_index];
        for (int i = 0; i < meta->local_meta_count; i++) {
            if (vm_stricmp(meta->locals[i].name, expr) == 0) {
                TpVal v = fr->locals[meta->locals[i].addr];
                if (v.kind == VAL_REF) v = read_ref(vm, v.v.ref);
                tp_val_format(&v, out, out_sz);
                return true;
            }
        }
    }
    for (int i = 0; i < vm->prog->global_count; i++) {
        if (vm_stricmp(vm->prog->globals[i].name, expr) == 0) {
            tp_val_format(&vm->globals[vm->prog->globals[i].addr], out, out_sz);
            return true;
        }
    }
    snprintf(out, out_sz, "Unknown identifier");
    return false;
}
