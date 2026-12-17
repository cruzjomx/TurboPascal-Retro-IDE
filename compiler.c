/* ============================================================================
 * compiler.c - Compilador Pascal de una sola pasada (Lexer + Parser + IR)
 * ----------------------------------------------------------------------------
 * Convierte codigo fuente Pascal en instrucciones para maquina de pila:
 *  1. Tokenizador (tokenize_all): soporta comentarios {}, (**), //, cadenas
 *     con comillas dobles '' escapadas, literales #N y hexadecimales $FF.
 *  2. Tabla de simbolos por ambitos (TpScope): maneja variables, constantes,
 *     tipos definidos (record, array, enum, subrange), forward y sentencias with.
 *  3. Analizador sintactico descendente recursivo (parse_declarations /
 *     compile_stmt / compile_expr) con recuperacion de errores via setjmp/longjmp.
 *  4. Persistencia binaria .TPC (tp_save_tpc / tp_load_tpc).
 * Creditos: 2026 JCV
 * ============================================================================ */

#include "compiler.h"
#include "platform.h"
#include <ctype.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Duplica una cadena C en el heap (retorna NULL si la entrada es NULL) */
static char *tp_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

/* Comparacion de cadenas insensible a mayusculas (Pascal no distingue caso) */
static int tp_stricmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        a++;
        b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

/* ---------- Lexer ---------- */

typedef enum {
    TK_EOF = 0,
    TK_IDENT,
    TK_INT,
    TK_REAL,
    TK_STR,
    TK_CHAR,
    TK_PLUS,
    TK_MINUS,
    TK_STAR,
    TK_SLASH,
    TK_ASSIGN,
    TK_EQ,
    TK_NEQ,
    TK_LT,
    TK_LTE,
    TK_GT,
    TK_GTE,
    TK_LPAREN,
    TK_RPAREN,
    TK_LBRACK,
    TK_RBRACK,
    TK_COMMA,
    TK_COLON,
    TK_SEMI,
    TK_DOT,
    TK_DOTDOT,
    /* Keywords */
    KW_PROGRAM,
    KW_USES,
    KW_CONST,
    KW_TYPE,
    KW_VAR,
    KW_PROCEDURE,
    KW_FUNCTION,
    KW_FORWARD,
    KW_BEGIN,
    KW_END,
    KW_IF,
    KW_THEN,
    KW_ELSE,
    KW_CASE,
    KW_OF,
    KW_FOR,
    KW_TO,
    KW_DOWNTO,
    KW_DO,
    KW_WHILE,
    KW_REPEAT,
    KW_UNTIL,
    KW_WITH,
    KW_ARRAY,
    KW_RECORD,
    KW_DIV,
    KW_MOD,
    KW_AND,
    KW_OR,
    KW_XOR,
    KW_NOT,
    KW_SHL,
    KW_SHR,
    KW_TRUE,
    KW_FALSE,
    KW_EXIT,
    KW_BREAK,
    KW_CONTINUE,
    KW_HALT
} TpTokenKind;

typedef struct {
    TpTokenKind kind;
    char lexeme[256];
    int line;
    int col;
    long long int_val;
    double real_val;
} TpToken;

static const struct {
    const char *word;
    TpTokenKind kind;
} KEYWORDS[] = {
    {"program", KW_PROGRAM}, {"uses", KW_USES}, {"const", KW_CONST},
    {"type", KW_TYPE}, {"var", KW_VAR}, {"procedure", KW_PROCEDURE},
    {"function", KW_FUNCTION}, {"forward", KW_FORWARD}, {"begin", KW_BEGIN},
    {"end", KW_END}, {"if", KW_IF}, {"then", KW_THEN}, {"else", KW_ELSE},
    {"case", KW_CASE}, {"of", KW_OF}, {"for", KW_FOR}, {"to", KW_TO},
    {"downto", KW_DOWNTO}, {"do", KW_DO}, {"while", KW_WHILE},
    {"repeat", KW_REPEAT}, {"until", KW_UNTIL}, {"with", KW_WITH},
    {"array", KW_ARRAY}, {"record", KW_RECORD}, {"div", KW_DIV},
    {"mod", KW_MOD}, {"and", KW_AND}, {"or", KW_OR}, {"xor", KW_XOR},
    {"not", KW_NOT}, {"shl", KW_SHL}, {"shr", KW_SHR}, {"true", KW_TRUE},
    {"false", KW_FALSE}, {"exit", KW_EXIT}, {"break", KW_BREAK},
    {"continue", KW_CONTINUE}, {"halt", KW_HALT}, {NULL, TK_EOF}
};

/* ---------- Estado Interno del Compilador y Tabla de Simbolos ---------- */

typedef enum {
    SYM_VAR,      /* Variable global o local */
    SYM_CONST,    /* Constante nombrada (const X = ...) */
    SYM_TYPE,     /* Alias o definicion de tipo (type T = ...) */
    SYM_PROC,     /* Procedimiento (procedure) */
    SYM_FUNC,     /* Funcion con valor de retorno (function) */
    SYM_PARAM,    /* Parametro formal (por valor o por referencia var) */
    SYM_ENUMVAL   /* Miembro constante de un tipo enumerado */
} TpSymKind;

/* Entrada en la tabla de simbolos de un ambito */
typedef struct {
    char name[64];
    TpSymKind kind;
    TpType *type;
    int scope_level;
    int addr;
    bool is_var_param;
    TpValKind const_kind;
    long long const_int;
    double const_real;
    bool const_bool;
    char const_str[256];
    int proc_index;
    bool forward;
} TpSym;

/* Ambito lexico (nivel 0 = global; nivel >= 1 = subrutina o bloque with) */
typedef struct {
    int level;
    TpSym syms[256];
    int sym_count;
    int with_var_addr;
    TpType *with_type;
} TpScope;

/* Pila de contexto para resolver Break y Continue dentro de ciclos */
typedef struct {
    int break_jumps[64];
    int break_count;
    int cont_jumps[64];
    int cont_count;
    int cont_target;
} TpLoopCtx;

/* Contexto general compartido durante toda la pasada de compilacion */
typedef struct {
    TpToken *tokens;       /* Flujo lineal de tokens producido por el lexer */
    int tok_count;
    int pos;               /* Indice del token actual bajo analisis */
    TpProgram *prog;       /* Programa IR resultante */
    TpScope scopes[32];    /* Pila de ambitos anidados */
    int scope_depth;
    TpProcMeta *cur_proc;  /* Subrutina actualmente compilada (NULL en bloque principal) */
    int cur_proc_idx;
    int cur_local_count;
    TpLoopCtx loops[32];   /* Pila de bucles activos para break/continue */
    int loop_depth;
    int last_marked_line;  /* Evita emitir OP_LINE_MARK duplicados en la misma linea */
    TpCompileError err;
    jmp_buf abort_jmp;     /* Salto rapido ante error sintactico o semantico */
} Compiler;

/* Registra un nuevo descriptor de tipo dentro de prog->types para liberarlo al final */
static TpType *alloc_type(Compiler *c, TpTypeKind kind) {
    TpType *t = (TpType *)calloc(1, sizeof(TpType));
    t->kind = kind;
    if (c->prog->type_count >= c->prog->type_cap) {
        c->prog->type_cap = c->prog->type_cap ? c->prog->type_cap * 2 : 32;
        c->prog->types = (TpType **)realloc(c->prog->types, (size_t)c->prog->type_cap * sizeof(TpType *));
    }
    c->prog->types[c->prog->type_count++] = t;
    return t;
}

/* Reporta error exacto de linea/columna y aborta limpiamente mediante longjmp */
static void fail_at(Compiler *c, int code, const TpToken *tok, const char *fmt, ...) {
    c->err.ok = false;
    c->err.code = code;
    c->err.line = tok ? tok->line : 1;
    c->err.col = tok ? tok->col : 1;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->err.message, sizeof(c->err.message), fmt, ap);
    va_end(ap);
    longjmp(c->abort_jmp, 1);
}

/* Analizador lexico: convierte el texto fuente Pascal completo en un arreglo de TpToken */
static bool tokenize_all(const char *src, TpToken **out_toks, int *out_count, TpCompileError *err) {
    int cap = 256, count = 0;
    TpToken *toks = (TpToken *)malloc((size_t)cap * sizeof(TpToken));
    int i = 0, line = 1, col = 1;

    #define PUSH_TOK(k, lxm, ln, cl, iv, rv) do { \
        if (count >= cap) { cap *= 2; toks = (TpToken *)realloc(toks, (size_t)cap * sizeof(TpToken)); } \
        TpToken *tk = &toks[count++]; \
        memset(tk, 0, sizeof(*tk)); \
        tk->kind = (k); \
        snprintf(tk->lexeme, sizeof(tk->lexeme), "%s", (lxm)); \
        tk->line = (ln); tk->col = (cl); tk->int_val = (iv); tk->real_val = (rv); \
    } while (0)

    while (src[i]) {
        char ch = src[i];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            if (ch == '\n') { line++; col = 1; } else col++;
            i++;
            continue;
        }
        if (ch == '{') {
            int sl = line, sc = col;
            i++; col++;
            while (src[i] && src[i] != '}') {
                if (src[i] == '\n') { line++; col = 1; } else col++;
                i++;
            }
            if (!src[i]) {
                err->ok = false; err->code = 2; err->line = sl; err->col = sc;
                snprintf(err->message, sizeof(err->message), "Unexpected end of file in comment");
                free(toks);
                return false;
            }
            i++; col++;
            continue;
        }
        if (ch == '(' && src[i + 1] == '*') {
            int sl = line, sc = col;
            i += 2; col += 2;
            while (src[i] && !(src[i] == '*' && src[i + 1] == ')')) {
                if (src[i] == '\n') { line++; col = 1; } else col++;
                i++;
            }
            if (!src[i]) {
                err->ok = false; err->code = 2; err->line = sl; err->col = sc;
                snprintf(err->message, sizeof(err->message), "Unexpected end of file in comment");
                free(toks);
                return false;
            }
            i += 2; col += 2;
            continue;
        }
        if (ch == '/' && src[i + 1] == '/') {
            while (src[i] && src[i] != '\n') i++;
            continue;
        }

        int tl = line, tc = col;

        if (ch == '\'') {
            i++; col++;
            char buf[256];
            int len = 0;
            bool closed = false;
            while (src[i] && src[i] != '\n' && src[i] != '\r') {
                if (src[i] == '\'') {
                    i++; col++;
                    if (src[i] == '\'') {
                        if (len < 254) buf[len++] = '\'';
                        i++; col++;
                    } else {
                        closed = true;
                        break;
                    }
                } else {
                    if (len < 254) buf[len++] = src[i];
                    i++; col++;
                }
            }
            buf[len] = '\0';
            if (!closed) {
                err->ok = false; err->code = 8; err->line = tl; err->col = tc;
                snprintf(err->message, sizeof(err->message), "String constant exceeds line");
                free(toks);
                return false;
            }
            if (len == 1) PUSH_TOK(TK_CHAR, buf, tl, tc, (unsigned char)buf[0], 0.0);
            else PUSH_TOK(TK_STR, buf, tl, tc, 0, 0.0);
            continue;
        }

        if (ch == '#') {
            i++; col++;
            long long val = 0;
            if (src[i] == '$') {
                i++; col++;
                while (isxdigit((unsigned char)src[i])) {
                    char c = src[i++]; col++;
                    val = val * 16 + (isdigit((unsigned char)c) ? c - '0' : tolower((unsigned char)c) - 'a' + 10);
                }
            } else {
                while (isdigit((unsigned char)src[i])) {
                    val = val * 10 + (src[i++] - '0'); col++;
                }
            }
            char cb[2] = {(char)val, '\0'};
            PUSH_TOK(TK_CHAR, cb, tl, tc, val, 0.0);
            continue;
        }

        if (ch == '$') {
            i++; col++;
            long long val = 0;
            while (isxdigit((unsigned char)src[i])) {
                char c = src[i++]; col++;
                val = val * 16 + (isdigit((unsigned char)c) ? c - '0' : tolower((unsigned char)c) - 'a' + 10);
            }
            PUSH_TOK(TK_INT, "$hex", tl, tc, val, 0.0);
            continue;
        }

        if (isdigit((unsigned char)ch)) {
            char nb[64];
            int nl = 0;
            bool is_real = false;
            while (isdigit((unsigned char)src[i]) && nl < 60) {
                nb[nl++] = src[i++]; col++;
            }
            if (src[i] == '.' && src[i + 1] != '.' && isdigit((unsigned char)src[i + 1])) {
                is_real = true;
                nb[nl++] = src[i++]; col++;
                while (isdigit((unsigned char)src[i]) && nl < 60) {
                    nb[nl++] = src[i++]; col++;
                }
            }
            if (src[i] == 'e' || src[i] == 'E') {
                is_real = true;
                nb[nl++] = src[i++]; col++;
                if (src[i] == '+' || src[i] == '-') { nb[nl++] = src[i++]; col++; }
                while (isdigit((unsigned char)src[i]) && nl < 60) {
                    nb[nl++] = src[i++]; col++;
                }
            }
            nb[nl] = '\0';
            if (is_real) PUSH_TOK(TK_REAL, nb, tl, tc, 0, strtod(nb, NULL));
            else PUSH_TOK(TK_INT, nb, tl, tc, strtoll(nb, NULL, 10), 0.0);
            continue;
        }

        if (isalpha((unsigned char)ch) || ch == '_') {
            char id[256];
            int il = 0;
            while ((isalnum((unsigned char)src[i]) || src[i] == '_') && il < 254) {
                id[il++] = src[i++]; col++;
            }
            id[il] = '\0';
            TpTokenKind kw = TK_IDENT;
            for (int k = 0; KEYWORDS[k].word; k++) {
                if (tp_stricmp(id, KEYWORDS[k].word) == 0) {
                    kw = KEYWORDS[k].kind;
                    break;
                }
            }
            PUSH_TOK(kw, id, tl, tc, 0, 0.0);
            continue;
        }

        if (ch == ':' && src[i + 1] == '=') { PUSH_TOK(TK_ASSIGN, ":=", tl, tc, 0, 0); i += 2; col += 2; continue; }
        if (ch == '<' && src[i + 1] == '>') { PUSH_TOK(TK_NEQ, "<>", tl, tc, 0, 0); i += 2; col += 2; continue; }
        if (ch == '<' && src[i + 1] == '=') { PUSH_TOK(TK_LTE, "<=", tl, tc, 0, 0); i += 2; col += 2; continue; }
        if (ch == '>' && src[i + 1] == '=') { PUSH_TOK(TK_GTE, ">=", tl, tc, 0, 0); i += 2; col += 2; continue; }
        if (ch == '.' && src[i + 1] == '.') { PUSH_TOK(TK_DOTDOT, "..", tl, tc, 0, 0); i += 2; col += 2; continue; }

        TpTokenKind sk = TK_EOF;
        char slx[2] = {ch, '\0'};
        switch (ch) {
            case '+': sk = TK_PLUS; break;
            case '-': sk = TK_MINUS; break;
            case '*': sk = TK_STAR; break;
            case '/': sk = TK_SLASH; break;
            case '=': sk = TK_EQ; break;
            case '<': sk = TK_LT; break;
            case '>': sk = TK_GT; break;
            case '(': sk = TK_LPAREN; break;
            case ')': sk = TK_RPAREN; break;
            case '[': sk = TK_LBRACK; break;
            case ']': sk = TK_RBRACK; break;
            case ',': sk = TK_COMMA; break;
            case ':': sk = TK_COLON; break;
            case ';': sk = TK_SEMI; break;
            case '.': sk = TK_DOT; break;
            default: break;
        }
        if (sk != TK_EOF) {
            PUSH_TOK(sk, slx, tl, tc, 0, 0);
            i++; col++;
            continue;
        }

        err->ok = false; err->code = 10; err->line = tl; err->col = tc;
        snprintf(err->message, sizeof(err->message), "Illegal character '%c'", ch);
        free(toks);
        return false;
    }

    PUSH_TOK(TK_EOF, "", line, col, 0, 0);
    *out_toks = toks;
    *out_count = count;
    return true;
    #undef PUSH_TOK
}

/* ---------- Parser Helpers ---------- */

/* Primitivas de navegacion sobre el flujo de tokens y emision de instrucciones */
static const TpToken *cur(Compiler *c) {
    return &c->tokens[c->pos < c->tok_count ? c->pos : c->tok_count - 1];
}

static const TpToken *peek_tok(Compiler *c, int off) {
    int idx = c->pos + off;
    if (idx >= c->tok_count) idx = c->tok_count - 1;
    return &c->tokens[idx];
}

/* Consume el token actual solo si coincide con el tipo esperado k */
static bool match(Compiler *c, TpTokenKind k) {
    if (cur(c)->kind == k) {
        c->pos++;
        return true;
    }
    return false;
}

/* Exige el token k o dispara error de compilacion con el mensaje indicado */
static const TpToken *expect_tok(Compiler *c, TpTokenKind k, int code, const char *msg) {
    const TpToken *t = cur(c);
    if (t->kind != k) fail_at(c, code, t, "%s", msg);
    c->pos++;
    return t;
}

/* Agrega una instruccion al arreglo dinamico de bytecode y devuelve su indice (IP) */
static int emit(Compiler *c, TpOpCode op, long long a1, long long a2, const char *str, TpType *ty, int line) {
    TpProgram *p = c->prog;
    if (p->code_len >= p->code_cap) {
        p->code_cap = p->code_cap ? p->code_cap * 2 : 256;
        p->code = (TpInstr *)realloc(p->code, (size_t)p->code_cap * sizeof(TpInstr));
    }
    TpInstr *in = &p->code[p->code_len];
    memset(in, 0, sizeof(*in));
    in->op = op;
    in->arg_int = a1;
    in->arg_int2 = a2;
    in->arg_str = str ? tp_strdup(str) : NULL;
    in->arg_type = ty;
    in->line = line;
    return p->code_len++;
}

/* Emite OP_PUSH_REAL preservando el literal double exacto */
static int emit_real(Compiler *c, double val, int line) {
    int idx = emit(c, OP_PUSH_REAL, 0, 0, NULL, NULL, line);
    c->prog->code[idx].arg_real = val;
    return idx;
}

/* Inserta marcador de linea fuente para sincronizar breakpoints y pasos de depuracion */
static void mark_line(Compiler *c, int line) {
    if (line != c->last_marked_line) {
        c->last_marked_line = line;
        emit(c, OP_LINE_MARK, line, 0, NULL, NULL, line);
    }
}

/* Rellena la direccion destino de un salto emitido previamente (backpatching) */
static void patch_jump(Compiler *c, int ip, int target) {
    c->prog->code[ip].arg_int = target;
}

/* Busca un simbolo desde el ambito mas interno hasta el global, incluyendo campos de sentencias with */
static TpSym *lookup_sym(Compiler *c, const char *name, int *with_addr, int *field_off, int *with_level) {
    if (with_addr) *with_addr = -1;
    if (field_off) *field_off = -1;
    for (int s = c->scope_depth - 1; s >= 0; s--) {
        TpScope *sc = &c->scopes[s];
        if (sc->with_type && sc->with_var_addr >= 0) {
            for (int f = 0; f < sc->with_type->field_count; f++) {
                if (tp_stricmp(sc->with_type->fields[f].name, name) == 0) {
                    if (with_addr) *with_addr = sc->with_var_addr;
                    if (field_off) *field_off = sc->with_type->fields[f].offset;
                    if (with_level) *with_level = sc->level;
                    static TpSym tmp;
                    memset(&tmp, 0, sizeof(tmp));
                    tmp.kind = SYM_VAR;
                    tmp.type = sc->with_type->fields[f].type;
                    tmp.scope_level = sc->level;
                    tmp.addr = sc->with_var_addr;
                    return &tmp;
                }
            }
        }
        for (int i = sc->sym_count - 1; i >= 0; i--) {
            if (tp_stricmp(sc->syms[i].name, name) == 0) {
                return &sc->syms[i];
            }
        }
    }
    return NULL;
}

static TpSym *add_sym(Compiler *c, const TpSym *sym, const TpToken *tok) {
    TpScope *sc = &c->scopes[c->scope_depth - 1];
    for (int i = 0; i < sc->sym_count; i++) {
        if (tp_stricmp(sc->syms[i].name, sym->name) == 0) {
            if (sc->syms[i].forward && (sym->kind == SYM_PROC || sym->kind == SYM_FUNC)) {
                return &sc->syms[i];
            }
            fail_at(c, 4, tok, "Duplicate identifier \"%s\"", sym->name);
        }
    }
    sc->syms[sc->sym_count] = *sym;
    return &sc->syms[sc->sym_count++];
}

static bool is_builtin_proc(const char *s) {
    const char *list[] = {
        "write", "writeln", "read", "readln", "clrscr", "clreol", "gotoxy",
        "textcolor", "textbackground", "normvideo", "delay", "inc", "dec",
        "delete", "insert", "str", "val", "randomize", "halt", NULL
    };
    for (int i = 0; list[i]; i++) if (tp_stricmp(s, list[i]) == 0) return true;
    return false;
}

static bool is_builtin_func(const char *s) {
    const char *list[] = {
        "length", "copy", "concat", "pos", "upcase", "ord", "chr", "abs",
        "sqr", "sqrt", "sin", "cos", "round", "trunc", "odd", "succ", "pred",
        "random", "keypressed", "readkey", "wherex", "wherey", NULL
    };
    for (int i = 0; list[i]; i++) if (tp_stricmp(s, list[i]) == 0) return true;
    return false;
}

static TpType *compile_expr(Compiler *c);
static void compile_stmt(Compiler *c);
static void parse_declarations(Compiler *c, bool is_local);

typedef struct {
    TpValKind kind;
    long long i;
    double r;
    bool b;
    char s[256];
    TpType *type;
} ConstEval;

static ConstEval eval_const(Compiler *c) {
    bool neg = false;
    if (match(c, TK_MINUS)) neg = true;
    else match(c, TK_PLUS);

    const TpToken *t = cur(c);
    ConstEval res;
    memset(&res, 0, sizeof(res));

    if (t->kind == TK_INT) {
        c->pos++;
        res.kind = VAL_INT;
        res.i = neg ? -t->int_val : t->int_val;
        res.type = alloc_type(c, TY_INTEGER);
        return res;
    }
    if (t->kind == TK_REAL) {
        c->pos++;
        res.kind = VAL_REAL;
        res.r = neg ? -t->real_val : t->real_val;
        res.type = alloc_type(c, TY_REAL);
        return res;
    }
    if (t->kind == KW_TRUE || t->kind == KW_FALSE) {
        c->pos++;
        res.kind = VAL_BOOL;
        res.b = (t->kind == KW_TRUE);
        res.type = alloc_type(c, TY_BOOLEAN);
        return res;
    }
    if (t->kind == TK_CHAR) {
        c->pos++;
        res.kind = VAL_CHAR;
        res.i = t->int_val;
        snprintf(res.s, sizeof(res.s), "%s", t->lexeme);
        res.type = alloc_type(c, TY_CHAR);
        return res;
    }
    if (t->kind == TK_STR) {
        c->pos++;
        res.kind = VAL_STR;
        snprintf(res.s, sizeof(res.s), "%s", t->lexeme);
        res.type = alloc_type(c, TY_STRING);
        return res;
    }
    if (t->kind == TK_IDENT) {
        c->pos++;
        TpSym *sym = lookup_sym(c, t->lexeme, NULL, NULL, NULL);
        if (!sym || (sym->kind != SYM_CONST && sym->kind != SYM_ENUMVAL)) {
            fail_at(c, 62, t, "Constant expected, got \"%s\"", t->lexeme);
        }
        res.kind = sym->const_kind;
        res.i = neg ? -sym->const_int : sym->const_int;
        res.r = neg ? -sym->const_real : sym->const_real;
        res.b = sym->const_bool;
        snprintf(res.s, sizeof(res.s), "%s", sym->const_str);
        res.type = sym->type;
        return res;
    }
    fail_at(c, 62, t, "Constant expression expected");
    return res;
}

static TpType *parse_type(Compiler *c) {
    const TpToken *t = cur(c);
    if (match(c, TK_LPAREN)) {
        TpType *et = alloc_type(c, TY_ENUM);
        int idx = 0;
        do {
            const TpToken *it = expect_tok(c, TK_IDENT, 20, "Enum identifier expected");
            TpSym s;
            memset(&s, 0, sizeof(s));
            snprintf(s.name, sizeof(s.name), "%.63s", it->lexeme);
            s.kind = SYM_ENUMVAL;
            s.type = alloc_type(c, TY_INTEGER);
            s.const_kind = VAL_INT;
            s.const_int = idx++;
            add_sym(c, &s, it);
        } while (match(c, TK_COMMA));
        expect_tok(c, TK_RPAREN, 89, "\")\" expected");
        et->low = 0;
        et->high = idx - 1;
        return et;
    }

    if (match(c, KW_ARRAY)) {
        expect_tok(c, TK_LBRACK, 90, "\"[\" expected");
        int lows[8], highs[8], dims = 0;
        do {
            ConstEval lo = eval_const(c);
            expect_tok(c, TK_DOTDOT, 74, "\"..\" expected");
            ConstEval hi = eval_const(c);
            lows[dims] = (int)lo.i;
            highs[dims] = (int)hi.i;
            dims++;
        } while (match(c, TK_COMMA));
        expect_tok(c, TK_RBRACK, 91, "\"]\" expected");
        expect_tok(c, KW_OF, 8, "\"of\" expected");
        TpType *elem = parse_type(c);
        for (int d = dims - 1; d >= 0; d--) {
            TpType *arr = alloc_type(c, TY_ARRAY);
            arr->low = lows[d];
            arr->high = highs[d];
            arr->elem_type = elem;
            elem = arr;
        }
        return elem;
    }

    if (match(c, KW_RECORD)) {
        TpType *rec = alloc_type(c, TY_RECORD);
        TpField fields[64];
        int fcount = 0;
        while (cur(c)->kind != KW_END && cur(c)->kind != TK_EOF) {
            char names[16][64];
            int ncnt = 0;
            do {
                const TpToken *ft = expect_tok(c, TK_IDENT, 20, "Field identifier expected");
                snprintf(names[ncnt++], 64, "%.63s", ft->lexeme);
            } while (match(c, TK_COMMA));
            expect_tok(c, TK_COLON, 86, "\":\" expected");
            TpType *ft = parse_type(c);
            for (int k = 0; k < ncnt; k++) {
                snprintf(fields[fcount].name, 64, "%.63s", names[k]);
                fields[fcount].offset = fcount;
                fields[fcount].type = ft;
                fcount++;
            }
            if (cur(c)->kind != KW_END) match(c, TK_SEMI);
        }
        expect_tok(c, KW_END, 14, "\"end\" expected");
        rec->field_count = fcount;
        rec->fields = (TpField *)malloc((size_t)(fcount > 0 ? fcount : 1) * sizeof(TpField));
        if (fcount > 0) memcpy(rec->fields, fields, (size_t)fcount * sizeof(TpField));
        return rec;
    }

    if (t->kind == TK_IDENT && tp_stricmp(t->lexeme, "string") == 0) {
        c->pos++;
        if (match(c, TK_LBRACK)) {
            eval_const(c);
            expect_tok(c, TK_RBRACK, 91, "\"]\" expected");
        }
        return alloc_type(c, TY_STRING);
    }

    if (t->kind == TK_IDENT && peek_tok(c, 1)->kind != TK_DOTDOT) {
        TpSym *sym = lookup_sym(c, t->lexeme, NULL, NULL, NULL);
        if (sym && sym->kind == SYM_TYPE) {
            c->pos++;
            return sym->type;
        }
    }

    ConstEval lo = eval_const(c);
    if (match(c, TK_DOTDOT)) {
        ConstEval hi = eval_const(c);
        TpType *sr = alloc_type(c, TY_SUBRANGE);
        sr->low = (int)lo.i;
        sr->high = (int)hi.i;
        return sr;
    }

    fail_at(c, 3, t, "Type identifier expected, got \"%s\"", t->lexeme);
    return NULL;
}

/* Compila una referencia modificable (lvalue): variable simple, miembro con "with",
 * elemento de arreglo multidimension, caracter indexado s[i] o campo de record (.campo),
 * dejando en la pila la referencia OP_ADDR_* lista para leer o escribir. */
static TpType *compile_lvalue_ref(Compiler *c) {
    const TpToken *tok = expect_tok(c, TK_IDENT, 20, "Variable identifier expected");
    int with_addr = -1, field_off = -1, with_lvl = 0;
    TpSym *sym = lookup_sym(c, tok->lexeme, &with_addr, &field_off, &with_lvl);
    if (!sym) fail_at(c, 3, tok, "Unknown identifier \"%s\"", tok->lexeme);

    TpType *cur_type = sym->type;
    if (with_addr >= 0 && field_off >= 0) {
        emit(c, with_lvl == 0 ? OP_LOAD_GLOBAL : OP_LOAD_LOCAL, with_addr, 0, NULL, NULL, tok->line);
        emit(c, OP_PUSH_INT, field_off, 0, NULL, NULL, tok->line);
        emit(c, OP_ADDR_MEMBER, 0, 0, NULL, NULL, tok->line);
    } else if (sym->kind == SYM_FUNC && c->cur_proc && tp_stricmp(sym->name, c->cur_proc->name) == 0) {
        emit(c, OP_ADDR_LOCAL, 0, 0, NULL, NULL, tok->line);
        cur_type = c->cur_proc->return_type;
    } else if (sym->kind == SYM_VAR || sym->kind == SYM_PARAM) {
        if (sym->is_var_param) emit(c, OP_LOAD_LOCAL, sym->addr, 0, NULL, NULL, tok->line);
        else if (sym->scope_level == 0) emit(c, OP_ADDR_GLOBAL, sym->addr, 0, NULL, NULL, tok->line);
        else emit(c, OP_ADDR_LOCAL, sym->addr, 0, NULL, NULL, tok->line);
    } else {
        fail_at(c, 36, tok, "Variable expected, got \"%s\"", tok->lexeme);
    }

    while (true) {
        if (match(c, TK_LBRACK)) {
            do {
                if (cur_type->kind == TY_ARRAY) {
                    compile_expr(c);
                    if (cur_type->low != 0) {
                        emit(c, OP_PUSH_INT, cur_type->low, 0, NULL, NULL, tok->line);
                        emit(c, OP_SUB, 0, 0, NULL, NULL, tok->line);
                    }
                    emit(c, OP_ADDR_MEMBER, 0, 0, NULL, NULL, tok->line);
                    cur_type = cur_type->elem_type;
                } else if (cur_type->kind == TY_STRING) {
                    compile_expr(c);
                    emit(c, OP_ADDR_MEMBER, 1, 0, NULL, NULL, tok->line);
                    cur_type = alloc_type(c, TY_CHAR);
                } else {
                    fail_at(c, 28, cur(c), "Array or string expected for indexing");
                }
            } while (match(c, TK_COMMA));
            expect_tok(c, TK_RBRACK, 91, "\"]\" expected");
        } else if (match(c, TK_DOT)) {
            if (cur_type->kind != TY_RECORD) fail_at(c, 32, cur(c), "Record expected");
            const TpToken *ft = expect_tok(c, TK_IDENT, 20, "Field name expected");
            int found_off = -1;
            TpType *found_ty = NULL;
            for (int f = 0; f < cur_type->field_count; f++) {
                if (tp_stricmp(cur_type->fields[f].name, ft->lexeme) == 0) {
                    found_off = cur_type->fields[f].offset;
                    found_ty = cur_type->fields[f].type;
                    break;
                }
            }
            if (found_off < 0) fail_at(c, 33, ft, "Unknown field \"%s\"", ft->lexeme);
            emit(c, OP_PUSH_INT, found_off, 0, NULL, NULL, ft->line);
            emit(c, OP_ADDR_MEMBER, 0, 0, NULL, NULL, ft->line);
            cur_type = found_ty;
        } else {
            break;
        }
    }
    return cur_type;
}

/* Compila la invocacion a procedure o function verificando parametros por valor vs var (referencia).
 * Clona arreglos/records al pasarlos por valor para respetar la semantica Pascal. */
static TpType *compile_call(Compiler *c, int proc_idx, const TpToken *tok, bool is_func) {
    TpProcMeta *meta = &c->prog->procs[proc_idx];
    bool has_parens = match(c, TK_LPAREN);
    int argc = 0;
    if (has_parens && cur(c)->kind != TK_RPAREN) {
        do {
            if (argc >= meta->param_count) fail_at(c, 45, cur(c), "Too many arguments");
            if (meta->params[argc].is_var) {
                compile_lvalue_ref(c);
            } else {
                TpType *at = compile_expr(c);
                if (at->kind == TY_ARRAY || at->kind == TY_RECORD) {
                    emit(c, OP_CLONE_STRUCT, 0, 0, NULL, NULL, tok->line);
                }
            }
            argc++;
        } while (match(c, TK_COMMA));
    }
    if (has_parens) expect_tok(c, TK_RPAREN, 89, "\")\" expected");
    if (argc < meta->param_count) fail_at(c, 44, tok, "Too few arguments");
    emit(c, OP_CALL, proc_idx, argc, NULL, NULL, tok->line);
    return is_func ? meta->return_type : alloc_type(c, TY_VOID);
}

/* Compila llamadas integradas de System/Crt (WriteLn con ancho:decimales, ReadLn, Str, Val, etc.) */
static TpType *compile_builtin(Compiler *c, const char *name, const TpToken *tok, bool as_expr) {
    if (tp_stricmp(name, "write") == 0 || tp_stricmp(name, "writeln") == 0) {
        char fmt[128] = "";
        int flen = 0;
        if (match(c, TK_LPAREN) && cur(c)->kind != TK_RPAREN) {
            int idx = 0;
            do {
                compile_expr(c);
                int mode = 0;
                if (match(c, TK_COLON)) {
                    compile_expr(c);
                    mode = 1;
                    if (match(c, TK_COLON)) {
                        compile_expr(c);
                        mode = 2;
                    }
                }
                if (idx > 0 && flen < 120) fmt[flen++] = ',';
                fmt[flen++] = (char)('0' + mode);
                idx++;
            } while (match(c, TK_COMMA));
            expect_tok(c, TK_RPAREN, 89, "\")\" expected");
        } else if (cur(c)->kind == TK_RPAREN) {
            c->pos++;
        }
        fmt[flen] = '\0';
        emit(c, OP_BUILTIN, 0, 0, tp_stricmp(name, "writeln") == 0 ? "writeln" : "write", NULL, tok->line);
        /* store fmt in arg_int2? Better: encode in arg_str as "writeln:0,2" */
        char tag[160];
        snprintf(tag, sizeof(tag), "%s:%s", tp_stricmp(name, "writeln") == 0 ? "writeln" : "write", fmt);
        free(c->prog->code[c->prog->code_len - 1].arg_str);
        c->prog->code[c->prog->code_len - 1].arg_str = tp_strdup(tag);
        return alloc_type(c, TY_VOID);
    }

    if (tp_stricmp(name, "read") == 0 || tp_stricmp(name, "readln") == 0) {
        int count = 0;
        if (match(c, TK_LPAREN)) {
            if (cur(c)->kind != TK_RPAREN) {
                do {
                    TpType *vt = compile_lvalue_ref(c);
                    emit(c, OP_PUSH_INT, (long long)vt->kind, 0, NULL, NULL, tok->line);
                    count++;
                } while (match(c, TK_COMMA));
            }
            expect_tok(c, TK_RPAREN, 89, "\")\" expected");
        }
        emit(c, OP_BUILTIN, count, 0, "readln", NULL, tok->line);
        return alloc_type(c, TY_VOID);
    }

    if (tp_stricmp(name, "inc") == 0 || tp_stricmp(name, "dec") == 0) {
        expect_tok(c, TK_LPAREN, 88, "\"(\" expected");
        compile_lvalue_ref(c);
        int nargs = 1;
        if (match(c, TK_COMMA)) { compile_expr(c); nargs = 2; }
        expect_tok(c, TK_RPAREN, 89, "\")\" expected");
        emit(c, OP_BUILTIN, nargs, 0, tp_stricmp(name, "inc") == 0 ? "inc" : "dec", NULL, tok->line);
        return alloc_type(c, TY_VOID);
    }

    if (tp_stricmp(name, "str") == 0) {
        expect_tok(c, TK_LPAREN, 88, "\"(\" expected");
        compile_expr(c);
        expect_tok(c, TK_COMMA, 87, "\",\" expected");
        compile_lvalue_ref(c);
        expect_tok(c, TK_RPAREN, 89, "\")\" expected");
        emit(c, OP_BUILTIN, 2, 0, "str", NULL, tok->line);
        return alloc_type(c, TY_VOID);
    }

    if (tp_stricmp(name, "val") == 0) {
        expect_tok(c, TK_LPAREN, 88, "\"(\" expected");
        compile_expr(c);
        expect_tok(c, TK_COMMA, 87, "\",\" expected");
        compile_lvalue_ref(c);
        expect_tok(c, TK_COMMA, 87, "\",\" expected");
        compile_lvalue_ref(c);
        expect_tok(c, TK_RPAREN, 89, "\")\" expected");
        emit(c, OP_BUILTIN, 3, 0, "val", NULL, tok->line);
        return alloc_type(c, TY_VOID);
    }

    if (tp_stricmp(name, "delete") == 0) {
        expect_tok(c, TK_LPAREN, 88, "\"(\" expected");
        compile_lvalue_ref(c);
        expect_tok(c, TK_COMMA, 87, "\",\" expected");
        compile_expr(c);
        expect_tok(c, TK_COMMA, 87, "\",\" expected");
        compile_expr(c);
        expect_tok(c, TK_RPAREN, 89, "\")\" expected");
        emit(c, OP_BUILTIN, 3, 0, "delete", NULL, tok->line);
        return alloc_type(c, TY_VOID);
    }

    if (tp_stricmp(name, "insert") == 0) {
        expect_tok(c, TK_LPAREN, 88, "\"(\" expected");
        compile_expr(c);
        expect_tok(c, TK_COMMA, 87, "\",\" expected");
        compile_lvalue_ref(c);
        expect_tok(c, TK_COMMA, 87, "\",\" expected");
        compile_expr(c);
        expect_tok(c, TK_RPAREN, 89, "\")\" expected");
        emit(c, OP_BUILTIN, 3, 0, "insert", NULL, tok->line);
        return alloc_type(c, TY_VOID);
    }

    int argc = 0;
    if (match(c, TK_LPAREN)) {
        if (cur(c)->kind != TK_RPAREN) {
            do { compile_expr(c); argc++; } while (match(c, TK_COMMA));
        }
        expect_tok(c, TK_RPAREN, 89, "\")\" expected");
    }

    if (tp_stricmp(name, "halt") == 0) {
        if (argc == 0) emit(c, OP_PUSH_INT, 0, 0, NULL, NULL, tok->line);
        emit(c, OP_HALT, 0, 0, NULL, NULL, tok->line);
        return alloc_type(c, TY_VOID);
    }

    char lower[64];
    size_t i;
    for (i = 0; i < sizeof(lower) - 1 && name[i]; i++) lower[i] = (char)tolower((unsigned char)name[i]);
    lower[i] = '\0';

    emit(c, OP_BUILTIN, argc, 0, lower, NULL, tok->line);
    if (!as_expr && is_builtin_func(lower)) {
        emit(c, OP_POP, 0, 0, NULL, NULL, tok->line);
    }

    if (strcmp(lower, "copy") == 0 || strcmp(lower, "concat") == 0) return alloc_type(c, TY_STRING);
    if (strcmp(lower, "upcase") == 0 || strcmp(lower, "chr") == 0 || strcmp(lower, "readkey") == 0) return alloc_type(c, TY_CHAR);
    if (strcmp(lower, "odd") == 0 || strcmp(lower, "keypressed") == 0) return alloc_type(c, TY_BOOLEAN);
    if (strcmp(lower, "sqrt") == 0 || strcmp(lower, "sin") == 0 || strcmp(lower, "cos") == 0 || (strcmp(lower, "random") == 0 && argc == 0)) {
        return alloc_type(c, TY_REAL);
    }
    return alloc_type(c, TY_INTEGER);
}

/* Jerarquia de precedencia de expresiones descendente recursiva:
 *  compile_factor -> literales, constantes, llamadas, lvalues, signos unarios y "not"
 *  compile_term -> *, /, div, mod, and, shl, shr
 *  compile_simple_expr -> +, -, or, xor
 *  compile_expr -> operadores relacionales (=, <>, <, <=, >, >=) */
static TpType *compile_factor(Compiler *c) {
    const TpToken *t = cur(c);
    if (t->kind == TK_INT) { c->pos++; emit(c, OP_PUSH_INT, t->int_val, 0, NULL, NULL, t->line); return alloc_type(c, TY_INTEGER); }
    if (t->kind == TK_REAL) { c->pos++; emit_real(c, t->real_val, t->line); return alloc_type(c, TY_REAL); }
    if (t->kind == TK_CHAR) { c->pos++; emit(c, OP_PUSH_STR, 1, 0, t->lexeme, NULL, t->line); return alloc_type(c, TY_CHAR); }
    if (t->kind == TK_STR) { c->pos++; emit(c, OP_PUSH_STR, 0, 0, t->lexeme, NULL, t->line); return alloc_type(c, TY_STRING); }
    if (t->kind == KW_TRUE || t->kind == KW_FALSE) {
        c->pos++;
        emit(c, OP_PUSH_BOOL, t->kind == KW_TRUE ? 1 : 0, 0, NULL, NULL, t->line);
        return alloc_type(c, TY_BOOLEAN);
    }
    if (match(c, KW_NOT)) {
        TpType *ty = compile_factor(c);
        emit(c, OP_NOT, 0, 0, NULL, NULL, t->line);
        return ty;
    }
    if (match(c, TK_MINUS)) {
        TpType *ty = compile_factor(c);
        emit(c, OP_NEG, 0, 0, NULL, NULL, t->line);
        return ty;
    }
    if (match(c, TK_PLUS)) return compile_factor(c);
    if (match(c, TK_LPAREN)) {
        TpType *ty = compile_expr(c);
        expect_tok(c, TK_RPAREN, 89, "\")\" expected");
        return ty;
    }
    if (t->kind == TK_IDENT) {
        if (tp_stricmp(t->lexeme, "result") == 0 && c->cur_proc && c->cur_proc->is_function) {
            c->pos++;
            emit(c, OP_LOAD_LOCAL, 0, 0, NULL, NULL, t->line);
            return c->cur_proc->return_type;
        }
        TpSym *sym = lookup_sym(c, t->lexeme, NULL, NULL, NULL);
        if (sym) {
            if (sym->kind == SYM_CONST || sym->kind == SYM_ENUMVAL) {
                c->pos++;
                if (sym->const_kind == VAL_REAL) emit_real(c, sym->const_real, t->line);
                else if (sym->const_kind == VAL_BOOL) emit(c, OP_PUSH_BOOL, sym->const_bool ? 1 : 0, 0, NULL, NULL, t->line);
                else if (sym->const_kind == VAL_STR || sym->const_kind == VAL_CHAR) {
                    emit(c, OP_PUSH_STR, sym->const_kind == VAL_CHAR ? 1 : 0, 0, sym->const_str, NULL, t->line);
                } else emit(c, OP_PUSH_INT, sym->const_int, 0, NULL, NULL, t->line);
                return sym->type;
            }
            if (sym->kind == SYM_FUNC) {
                c->pos++;
                return compile_call(c, sym->proc_index, t, true);
            }
            if (sym->kind == SYM_VAR || sym->kind == SYM_PARAM) {
                TpType *vt = compile_lvalue_ref(c);
                emit(c, OP_LOAD_INDIRECT, 0, 0, NULL, NULL, t->line);
                return vt;
            }
        }
        if (is_builtin_func(t->lexeme)) {
            c->pos++;
            return compile_builtin(c, t->lexeme, t, true);
        }
        fail_at(c, 3, t, "Unknown identifier \"%s\"", t->lexeme);
    }
    fail_at(c, 60, t, "Expression expected, got \"%s\"", t->lexeme);
    return NULL;
}

static TpType *compile_term(Compiler *c) {
    TpType *left = compile_factor(c);
    while (cur(c)->kind == TK_STAR || cur(c)->kind == TK_SLASH || cur(c)->kind == KW_DIV ||
           cur(c)->kind == KW_MOD || cur(c)->kind == KW_AND || cur(c)->kind == KW_SHL || cur(c)->kind == KW_SHR) {
        const TpToken *op = cur(c);
        c->pos++;
        TpType *right = compile_factor(c);
        switch (op->kind) {
            case TK_STAR:
                emit(c, OP_MUL, 0, 0, NULL, NULL, op->line);
                if (left->kind == TY_REAL || right->kind == TY_REAL) left = alloc_type(c, TY_REAL);
                break;
            case TK_SLASH:
                emit(c, OP_FDIV, 0, 0, NULL, NULL, op->line);
                left = alloc_type(c, TY_REAL);
                break;
            case KW_DIV: emit(c, OP_IDIV, 0, 0, NULL, NULL, op->line); left = alloc_type(c, TY_INTEGER); break;
            case KW_MOD: emit(c, OP_MOD, 0, 0, NULL, NULL, op->line); left = alloc_type(c, TY_INTEGER); break;
            case KW_AND: emit(c, OP_AND, 0, 0, NULL, NULL, op->line); break;
            case KW_SHL: emit(c, OP_SHL, 0, 0, NULL, NULL, op->line); break;
            case KW_SHR: emit(c, OP_SHR, 0, 0, NULL, NULL, op->line); break;
            default: break;
        }
    }
    return left;
}

static TpType *compile_simple_expr(Compiler *c) {
    TpType *left = compile_term(c);
    while (cur(c)->kind == TK_PLUS || cur(c)->kind == TK_MINUS || cur(c)->kind == KW_OR || cur(c)->kind == KW_XOR) {
        const TpToken *op = cur(c);
        c->pos++;
        TpType *right = compile_term(c);
        switch (op->kind) {
            case TK_PLUS:
                emit(c, OP_ADD, 0, 0, NULL, NULL, op->line);
                if (left->kind == TY_STRING || right->kind == TY_STRING) left = alloc_type(c, TY_STRING);
                else if (left->kind == TY_REAL || right->kind == TY_REAL) left = alloc_type(c, TY_REAL);
                break;
            case TK_MINUS:
                emit(c, OP_SUB, 0, 0, NULL, NULL, op->line);
                if (left->kind == TY_REAL || right->kind == TY_REAL) left = alloc_type(c, TY_REAL);
                break;
            case KW_OR: emit(c, OP_OR, 0, 0, NULL, NULL, op->line); break;
            case KW_XOR: emit(c, OP_XOR, 0, 0, NULL, NULL, op->line); break;
            default: break;
        }
    }
    return left;
}

static TpType *compile_expr(Compiler *c) {
    TpType *left = compile_simple_expr(c);
    TpTokenKind k = cur(c)->kind;
    if (k == TK_EQ || k == TK_NEQ || k == TK_LT || k == TK_LTE || k == TK_GT || k == TK_GTE) {
        int line = cur(c)->line;
        c->pos++;
        compile_simple_expr(c);
        TpOpCode op = OP_EQ;
        if (k == TK_NEQ) op = OP_NEQ;
        else if (k == TK_LT) op = OP_LT;
        else if (k == TK_LTE) op = OP_LTE;
        else if (k == TK_GT) op = OP_GT;
        else if (k == TK_GTE) op = OP_GTE;
        emit(c, op, 0, 0, NULL, NULL, line);
        return alloc_type(c, TY_BOOLEAN);
    }
    return left;
}

/* Reserva un slot temporal (global o local) usado por ciclos for (limite) y case/with */
static int alloc_temp_slot(Compiler *c, bool *is_global) {
    if (c->cur_proc) {
        *is_global = false;
        return c->cur_local_count++;
    }
    *is_global = true;
    return c->prog->global_count++;
}

/* Compila una sentencia Pascal: begin..end, if..then..else, while, repeat, for, case, with,
 * break, continue, exit, halt, asignaciones y llamadas a procedimientos. */
static void compile_stmt(Compiler *c) {
    const TpToken *t = cur(c);
    if (t->kind == TK_SEMI || t->kind == KW_END || t->kind == KW_ELSE || t->kind == KW_UNTIL) return;

    mark_line(c, t->line);

    if (match(c, KW_BEGIN)) {
        while (cur(c)->kind != KW_END && cur(c)->kind != TK_EOF) {
            compile_stmt(c);
            if (cur(c)->kind == TK_SEMI) c->pos++;
            else if (cur(c)->kind != KW_END) expect_tok(c, TK_SEMI, 85, "\";\" expected");
        }
        expect_tok(c, KW_END, 14, "\"end\" expected");
        return;
    }

    if (match(c, KW_IF)) {
        compile_expr(c);
        expect_tok(c, KW_THEN, 52, "\"then\" expected");
        int jf = emit(c, OP_JUMP_IF_FALSE, 0, 0, NULL, NULL, t->line);
        compile_stmt(c);
        if (match(c, KW_ELSE)) {
            int je = emit(c, OP_JUMP, 0, 0, NULL, NULL, cur(c)->line);
            patch_jump(c, jf, c->prog->code_len);
            compile_stmt(c);
            patch_jump(c, je, c->prog->code_len);
        } else {
            patch_jump(c, jf, c->prog->code_len);
        }
        return;
    }

    if (match(c, KW_WHILE)) {
        int start = c->prog->code_len;
        TpLoopCtx *lc = &c->loops[c->loop_depth++];
        memset(lc, 0, sizeof(*lc));
        lc->cont_target = start;
        compile_expr(c);
        expect_tok(c, KW_DO, 54, "\"do\" expected");
        int jout = emit(c, OP_JUMP_IF_FALSE, 0, 0, NULL, NULL, t->line);
        compile_stmt(c);
        emit(c, OP_JUMP, start, 0, NULL, NULL, t->line);
        patch_jump(c, jout, c->prog->code_len);
        for (int i = 0; i < lc->break_count; i++) patch_jump(c, lc->break_jumps[i], c->prog->code_len);
        c->loop_depth--;
        return;
    }

    if (match(c, KW_REPEAT)) {
        int start = c->prog->code_len;
        TpLoopCtx *lc = &c->loops[c->loop_depth++];
        memset(lc, 0, sizeof(*lc));
        lc->cont_target = -1;
        while (cur(c)->kind != KW_UNTIL && cur(c)->kind != TK_EOF) {
            compile_stmt(c);
            if (cur(c)->kind == TK_SEMI) c->pos++;
            else if (cur(c)->kind != KW_UNTIL) expect_tok(c, TK_SEMI, 85, "\";\" expected");
        }
        expect_tok(c, KW_UNTIL, 53, "\"until\" expected");
        int cond_ip = c->prog->code_len;
        for (int i = 0; i < lc->cont_count; i++) patch_jump(c, lc->cont_jumps[i], cond_ip);
        compile_expr(c);
        emit(c, OP_JUMP_IF_FALSE, start, 0, NULL, NULL, t->line);
        for (int i = 0; i < lc->break_count; i++) patch_jump(c, lc->break_jumps[i], c->prog->code_len);
        c->loop_depth--;
        return;
    }

    if (match(c, KW_FOR)) {
        const TpToken *vt = expect_tok(c, TK_IDENT, 20, "Loop variable expected");
        TpSym *sym = lookup_sym(c, vt->lexeme, NULL, NULL, NULL);
        if (!sym || (sym->kind != SYM_VAR && sym->kind != SYM_PARAM)) {
            fail_at(c, 36, vt, "Loop variable expected");
        }
        TpSym loop_sym = *sym;

        #define PUSH_LV() do { \
            if (loop_sym.is_var_param) emit(c, OP_LOAD_LOCAL, loop_sym.addr, 0, NULL, NULL, vt->line); \
            else if (loop_sym.scope_level == 0) emit(c, OP_ADDR_GLOBAL, loop_sym.addr, 0, NULL, NULL, vt->line); \
            else emit(c, OP_ADDR_LOCAL, loop_sym.addr, 0, NULL, NULL, vt->line); \
        } while (0)

        expect_tok(c, TK_ASSIGN, 51, "\":=\" expected");
        PUSH_LV();
        compile_expr(c);
        emit(c, OP_STORE_INDIRECT, 0, 0, NULL, NULL, vt->line);

        bool downto = false;
        if (match(c, KW_TO)) downto = false;
        else if (match(c, KW_DOWNTO)) downto = true;
        else fail_at(c, 55, cur(c), "\"to\" or \"downto\" expected");

        bool lim_glob = false;
        int lim_addr = alloc_temp_slot(c, &lim_glob);
        compile_expr(c);
        emit(c, lim_glob ? OP_STORE_GLOBAL : OP_STORE_LOCAL, lim_addr, 0, NULL, NULL, vt->line);
        expect_tok(c, KW_DO, 54, "\"do\" expected");

        int check_ip = c->prog->code_len;
        PUSH_LV();
        emit(c, OP_LOAD_INDIRECT, 0, 0, NULL, NULL, vt->line);
        emit(c, lim_glob ? OP_LOAD_GLOBAL : OP_LOAD_LOCAL, lim_addr, 0, NULL, NULL, vt->line);
        emit(c, downto ? OP_GTE : OP_LTE, 0, 0, NULL, NULL, vt->line);
        int exit_j = emit(c, OP_JUMP_IF_FALSE, 0, 0, NULL, NULL, vt->line);

        TpLoopCtx *lc = &c->loops[c->loop_depth++];
        memset(lc, 0, sizeof(*lc));
        lc->cont_target = -1;
        compile_stmt(c);

        int step_ip = c->prog->code_len;
        for (int i = 0; i < lc->cont_count; i++) patch_jump(c, lc->cont_jumps[i], step_ip);

        PUSH_LV();
        PUSH_LV();
        emit(c, OP_LOAD_INDIRECT, 0, 0, NULL, NULL, vt->line);
        emit(c, OP_PUSH_INT, 1, 0, NULL, NULL, vt->line);
        emit(c, downto ? OP_SUB : OP_ADD, 0, 0, NULL, NULL, vt->line);
        emit(c, OP_STORE_INDIRECT, 0, 0, NULL, NULL, vt->line);
        emit(c, OP_JUMP, check_ip, 0, NULL, NULL, vt->line);
        patch_jump(c, exit_j, c->prog->code_len);
        for (int i = 0; i < lc->break_count; i++) patch_jump(c, lc->break_jumps[i], c->prog->code_len);
        c->loop_depth--;
        #undef PUSH_LV
        return;
    }

    if (match(c, KW_CASE)) {
        bool eg = false;
        int eaddr = alloc_temp_slot(c, &eg);
        compile_expr(c);
        emit(c, eg ? OP_STORE_GLOBAL : OP_STORE_LOCAL, eaddr, 0, NULL, NULL, t->line);
        expect_tok(c, KW_OF, 8, "\"of\" expected");

        int end_jumps[64], end_cnt = 0;
        while (cur(c)->kind != KW_END && cur(c)->kind != KW_ELSE && cur(c)->kind != TK_EOF) {
            int mj[64], mcnt = 0;
            do {
                ConstEval lo = eval_const(c);
                if (match(c, TK_DOTDOT)) {
                    ConstEval hi = eval_const(c);
                    emit(c, eg ? OP_LOAD_GLOBAL : OP_LOAD_LOCAL, eaddr, 0, NULL, NULL, t->line);
                    emit(c, OP_PUSH_INT, lo.i, 0, NULL, NULL, t->line);
                    emit(c, OP_GTE, 0, 0, NULL, NULL, t->line);
                    int sk = emit(c, OP_JUMP_IF_FALSE, 0, 0, NULL, NULL, t->line);
                    emit(c, eg ? OP_LOAD_GLOBAL : OP_LOAD_LOCAL, eaddr, 0, NULL, NULL, t->line);
                    emit(c, OP_PUSH_INT, hi.i, 0, NULL, NULL, t->line);
                    emit(c, OP_LTE, 0, 0, NULL, NULL, t->line);
                    mj[mcnt++] = emit(c, OP_JUMP_IF_TRUE, 0, 0, NULL, NULL, t->line);
                    patch_jump(c, sk, c->prog->code_len);
                } else {
                    emit(c, eg ? OP_LOAD_GLOBAL : OP_LOAD_LOCAL, eaddr, 0, NULL, NULL, t->line);
                    if (lo.kind == VAL_CHAR || lo.kind == VAL_STR) {
                        emit(c, OP_PUSH_STR, lo.kind == VAL_CHAR ? 1 : 0, 0, lo.s, NULL, t->line);
                    } else {
                        emit(c, OP_PUSH_INT, lo.i, 0, NULL, NULL, t->line);
                    }
                    emit(c, OP_EQ, 0, 0, NULL, NULL, t->line);
                    mj[mcnt++] = emit(c, OP_JUMP_IF_TRUE, 0, 0, NULL, NULL, t->line);
                }
            } while (match(c, TK_COMMA));
            expect_tok(c, TK_COLON, 86, "\":\" expected");
            int next_br = emit(c, OP_JUMP, 0, 0, NULL, NULL, cur(c)->line);
            for (int i = 0; i < mcnt; i++) patch_jump(c, mj[i], c->prog->code_len);
            compile_stmt(c);
            end_jumps[end_cnt++] = emit(c, OP_JUMP, 0, 0, NULL, NULL, cur(c)->line);
            patch_jump(c, next_br, c->prog->code_len);
            if (cur(c)->kind == TK_SEMI) c->pos++;
        }
        if (match(c, KW_ELSE)) {
            while (cur(c)->kind != KW_END && cur(c)->kind != TK_EOF) {
                compile_stmt(c);
                if (cur(c)->kind == TK_SEMI) c->pos++;
                else if (cur(c)->kind != KW_END) break;
            }
        }
        expect_tok(c, KW_END, 14, "\"end\" expected");
        for (int i = 0; i < end_cnt; i++) patch_jump(c, end_jumps[i], c->prog->code_len);
        return;
    }

    if (match(c, KW_WITH)) {
        int pushed = 0;
        do {
            TpType *rt = compile_lvalue_ref(c);
            if (rt->kind != TY_RECORD) fail_at(c, 32, cur(c), "Record expected in \"with\"");
            bool wg = false;
            int waddr = alloc_temp_slot(c, &wg);
            emit(c, wg ? OP_STORE_RAW_GLOBAL : OP_STORE_RAW_LOCAL, waddr, 0, NULL, NULL, t->line);
            TpScope *sc = &c->scopes[c->scope_depth++];
            memset(sc, 0, sizeof(*sc));
            sc->level = wg ? 0 : 1;
            sc->with_var_addr = waddr;
            sc->with_type = rt;
            pushed++;
        } while (match(c, TK_COMMA));
        expect_tok(c, KW_DO, 54, "\"do\" expected");
        compile_stmt(c);
        c->scope_depth -= pushed;
        return;
    }

    if (match(c, KW_BREAK)) {
        if (c->loop_depth == 0) fail_at(c, 125, t, "\"break\" outside loop");
        TpLoopCtx *lc = &c->loops[c->loop_depth - 1];
        lc->break_jumps[lc->break_count++] = emit(c, OP_JUMP, 0, 0, NULL, NULL, t->line);
        return;
    }
    if (match(c, KW_CONTINUE)) {
        if (c->loop_depth == 0) fail_at(c, 126, t, "\"continue\" outside loop");
        TpLoopCtx *lc = &c->loops[c->loop_depth - 1];
        if (lc->cont_target >= 0) emit(c, OP_JUMP, lc->cont_target, 0, NULL, NULL, t->line);
        else lc->cont_jumps[lc->cont_count++] = emit(c, OP_JUMP, 0, 0, NULL, NULL, t->line);
        return;
    }
    if (match(c, KW_EXIT)) {
        emit(c, c->cur_proc ? OP_RET : OP_HALT, 0, 0, NULL, NULL, t->line);
        return;
    }
    if (match(c, KW_HALT)) {
        if (match(c, TK_LPAREN)) {
            if (cur(c)->kind != TK_RPAREN) compile_expr(c);
            else emit(c, OP_PUSH_INT, 0, 0, NULL, NULL, t->line);
            expect_tok(c, TK_RPAREN, 89, "\")\" expected");
        } else {
            emit(c, OP_PUSH_INT, 0, 0, NULL, NULL, t->line);
        }
        emit(c, OP_HALT, 0, 0, NULL, NULL, t->line);
        return;
    }

    if (t->kind == TK_IDENT) {
        if (tp_stricmp(t->lexeme, "result") == 0 && c->cur_proc && c->cur_proc->is_function && peek_tok(c, 1)->kind == TK_ASSIGN) {
            c->pos += 2;
            emit(c, OP_ADDR_LOCAL, 0, 0, NULL, NULL, t->line);
            compile_expr(c);
            emit(c, OP_STORE_INDIRECT, 0, 0, NULL, NULL, t->line);
            return;
        }
        if (is_builtin_proc(t->lexeme) || is_builtin_func(t->lexeme)) {
            c->pos++;
            compile_builtin(c, t->lexeme, t, false);
            return;
        }
        TpSym *sym = lookup_sym(c, t->lexeme, NULL, NULL, NULL);
        if (!sym) fail_at(c, 3, t, "Unknown identifier \"%s\"", t->lexeme);
        if (sym->kind == SYM_FUNC && c->cur_proc && tp_stricmp(sym->name, c->cur_proc->name) == 0 && peek_tok(c, 1)->kind == TK_ASSIGN) {
            c->pos += 2;
            emit(c, OP_ADDR_LOCAL, 0, 0, NULL, NULL, t->line);
            compile_expr(c);
            emit(c, OP_STORE_INDIRECT, 0, 0, NULL, NULL, t->line);
            return;
        }
        if (sym->kind == SYM_PROC || sym->kind == SYM_FUNC) {
            c->pos++;
            compile_call(c, sym->proc_index, t, sym->kind == SYM_FUNC);
            if (sym->kind == SYM_FUNC) emit(c, OP_POP, 0, 0, NULL, NULL, t->line);
            return;
        }
        TpType *lhs = compile_lvalue_ref(c);
        expect_tok(c, TK_ASSIGN, 51, "\":=\" expected");
        TpType *rhs = compile_expr(c);
        if ((lhs->kind == TY_ARRAY || lhs->kind == TY_RECORD) && rhs->kind == lhs->kind) {
            emit(c, OP_CLONE_STRUCT, 0, 0, NULL, NULL, t->line);
        }
        emit(c, OP_STORE_INDIRECT, 0, 0, NULL, NULL, t->line);
        return;
    }

    fail_at(c, 113, t, "Error in statement near \"%s\"", t->lexeme);
}

static void emit_init_composite(Compiler *c, int addr, bool is_global, TpType *ty, int line) {
    if (ty->kind == TY_ARRAY) {
        emit(c, OP_INIT_ARRAY, addr, is_global ? 1 : 0, NULL, ty, line);
    } else if (ty->kind == TY_RECORD) {
        emit(c, OP_INIT_RECORD, addr, is_global ? 1 : 0, NULL, ty, line);
    }
}

/* Analiza en ciclo las secciones const, type, var y (a nivel global) procedure/function */
static void parse_declarations(Compiler *c, bool is_local) {
    while (true) {
        if (match(c, KW_CONST)) {
            while (cur(c)->kind == TK_IDENT) {
                const TpToken *it = cur(c);
                c->pos++;
                TpType *et = NULL;
                if (match(c, TK_COLON)) et = parse_type(c);
                expect_tok(c, TK_EQ, 84, "\"=\" expected");
                ConstEval ce = eval_const(c);
                expect_tok(c, TK_SEMI, 85, "\";\" expected");
                TpSym s;
                memset(&s, 0, sizeof(s));
                snprintf(s.name, sizeof(s.name), "%.63s", it->lexeme);
                s.kind = SYM_CONST;
                s.type = et ? et : ce.type;
                s.scope_level = is_local ? 1 : 0;
                s.const_kind = ce.kind;
                s.const_int = ce.i;
                s.const_real = ce.r;
                s.const_bool = ce.b;
                snprintf(s.const_str, sizeof(s.const_str), "%s", ce.s);
                add_sym(c, &s, it);
            }
        } else if (match(c, KW_TYPE)) {
            while (cur(c)->kind == TK_IDENT) {
                const TpToken *it = cur(c);
                c->pos++;
                expect_tok(c, TK_EQ, 84, "\"=\" expected");
                TpType *td = parse_type(c);
                expect_tok(c, TK_SEMI, 85, "\";\" expected");
                TpSym s;
                memset(&s, 0, sizeof(s));
                snprintf(s.name, sizeof(s.name), "%.63s", it->lexeme);
                s.kind = SYM_TYPE;
                s.type = td;
                s.scope_level = is_local ? 1 : 0;
                add_sym(c, &s, it);
            }
        } else if (match(c, KW_VAR)) {
            while (cur(c)->kind == TK_IDENT) {
                TpToken vtoks[16];
                int vcnt = 0;
                do {
                    vtoks[vcnt++] = *expect_tok(c, TK_IDENT, 20, "Identifier expected");
                } while (match(c, TK_COMMA));
                expect_tok(c, TK_COLON, 86, "\":\" expected");
                TpType *vt = parse_type(c);
                expect_tok(c, TK_SEMI, 85, "\";\" expected");
                for (int i = 0; i < vcnt; i++) {
                    int addr = is_local ? c->cur_local_count++ : c->prog->global_count++;
                    TpSym s;
                    memset(&s, 0, sizeof(s));
                    snprintf(s.name, sizeof(s.name), "%.63s", vtoks[i].lexeme);
                    s.kind = SYM_VAR;
                    s.type = vt;
                    s.scope_level = is_local ? 1 : 0;
                    s.addr = addr;
                    add_sym(c, &s, &vtoks[i]);
                    if (!is_local) {
                        c->prog->globals = (TpVarMeta *)realloc(
                            c->prog->globals,
                            (size_t)c->prog->global_count * sizeof(TpVarMeta));
                        snprintf(c->prog->globals[addr].name, 64, "%.63s", vtoks[i].lexeme);
                        c->prog->globals[addr].addr = addr;
                        c->prog->globals[addr].type = vt;
                    } else if (c->cur_proc) {
                        TpVarMeta *lm = &c->cur_proc->locals[c->cur_proc->local_meta_count++];
                        snprintf(lm->name, 64, "%.63s", vtoks[i].lexeme);
                        lm->addr = addr;
                        lm->type = vt;
                    }
                    emit_init_composite(c, addr, !is_local, vt, vtoks[i].line);
                }
            }
        } else if (!is_local && (cur(c)->kind == KW_PROCEDURE || cur(c)->kind == KW_FUNCTION)) {
            bool is_func = match(c, KW_FUNCTION);
            if (!is_func) expect_tok(c, KW_PROCEDURE, 13, "\"procedure\" expected");
            const TpToken *pt = expect_tok(c, TK_IDENT, 20, "Procedure name expected");
            TpSym *existing = lookup_sym(c, pt->lexeme, NULL, NULL, NULL);
            bool completing_fwd = (existing && existing->forward);

            TpProcMeta *saved_proc = c->cur_proc;
            int saved_local = c->cur_local_count;
            c->cur_local_count = is_func ? 1 : 0;

            TpParamMeta params[32];
            int pcnt = 0;
            if (match(c, TK_LPAREN)) {
                if (cur(c)->kind != TK_RPAREN) {
                    do {
                        bool is_var = match(c, KW_VAR);
                        TpToken ptoks[16];
                        int n = 0;
                        do {
                            ptoks[n++] = *expect_tok(c, TK_IDENT, 20, "Parameter name expected");
                        } while (match(c, TK_COMMA));
                        expect_tok(c, TK_COLON, 86, "\":\" expected");
                        TpType *ptype = parse_type(c);
                        for (int k = 0; k < n; k++) {
                            snprintf(params[pcnt].name, 64, "%.63s", ptoks[k].lexeme);
                            params[pcnt].type = ptype;
                            params[pcnt].is_var = is_var;
                            params[pcnt].addr = c->cur_local_count++;
                            pcnt++;
                        }
                    } while (match(c, TK_SEMI));
                }
                expect_tok(c, TK_RPAREN, 89, "\")\" expected");
            }

            TpType *ret_ty = alloc_type(c, TY_VOID);
            if (is_func) {
                expect_tok(c, TK_COLON, 86, "\":\" expected");
                ret_ty = parse_type(c);
            }
            expect_tok(c, TK_SEMI, 85, "\";\" expected");

            int pidx;
            if (completing_fwd) {
                pidx = existing->proc_index;
                existing->forward = false;
            } else {
                pidx = c->prog->proc_count++;
                c->prog->procs = (TpProcMeta *)realloc(
                    c->prog->procs, (size_t)c->prog->proc_count * sizeof(TpProcMeta));
                TpSym s;
                memset(&s, 0, sizeof(s));
                snprintf(s.name, sizeof(s.name), "%.63s", pt->lexeme);
                s.kind = is_func ? SYM_FUNC : SYM_PROC;
                s.type = ret_ty;
                s.proc_index = pidx;
                add_sym(c, &s, pt);
                existing = &c->scopes[0].syms[c->scopes[0].sym_count - 1];
            }

            TpProcMeta *pm = &c->prog->procs[pidx];
            memset(pm, 0, sizeof(*pm));
            snprintf(pm->name, sizeof(pm->name), "%.63s", pt->lexeme);
            pm->param_count = pcnt;
            if (pcnt > 0) memcpy(pm->params, params, (size_t)pcnt * sizeof(TpParamMeta));
            pm->is_function = is_func;
            pm->return_type = ret_ty;
            pm->start_line = pt->line;

            if (match(c, KW_FORWARD)) {
                expect_tok(c, TK_SEMI, 85, "\";\" expected");
                existing->forward = true;
                c->cur_proc = saved_proc;
                c->cur_local_count = saved_local;
                continue;
            }

            int jover = emit(c, OP_JUMP, 0, 0, NULL, NULL, pt->line);
            pm->entry_ip = c->prog->code_len;
            c->cur_proc = pm;

            TpScope *lsc = &c->scopes[c->scope_depth++];
            memset(lsc, 0, sizeof(*lsc));
            lsc->level = 1;
            for (int i = 0; i < pcnt; i++) {
                TpSym ps;
                memset(&ps, 0, sizeof(ps));
                snprintf(ps.name, sizeof(ps.name), "%.63s", params[i].name);
                ps.kind = SYM_PARAM;
                ps.type = params[i].type;
                ps.scope_level = 1;
                ps.addr = params[i].addr;
                ps.is_var_param = params[i].is_var;
                lsc->syms[lsc->sym_count++] = ps;

                TpVarMeta *lm = &pm->locals[pm->local_meta_count++];
                snprintf(lm->name, 64, "%.63s", params[i].name);
                lm->addr = params[i].addr;
                lm->type = params[i].type;
            }

            parse_declarations(c, true);
            expect_tok(c, KW_BEGIN, 13, "\"begin\" expected");
            while (cur(c)->kind != KW_END && cur(c)->kind != TK_EOF) {
                compile_stmt(c);
                if (cur(c)->kind == TK_SEMI) c->pos++;
                else if (cur(c)->kind != KW_END) expect_tok(c, TK_SEMI, 85, "\";\" expected");
            }
            const TpToken *et = expect_tok(c, KW_END, 14, "\"end\" expected");
            expect_tok(c, TK_SEMI, 85, "\";\" expected");
            emit(c, OP_RET, 0, 0, NULL, NULL, et->line);
            pm->local_size = c->cur_local_count;
            patch_jump(c, jover, c->prog->code_len);

            c->scope_depth--;
            c->cur_proc = saved_proc;
            c->cur_local_count = saved_local;
        } else {
            break;
        }
    }
}

static void add_builtin_const(Compiler *c, const char *name, TpValKind kind, long long iv, double rv) {
    TpSym s;
    memset(&s, 0, sizeof(s));
    snprintf(s.name, sizeof(s.name), "%s", name);
    s.kind = SYM_CONST;
    s.type = alloc_type(c, kind == VAL_REAL ? TY_REAL : TY_INTEGER);
    s.const_kind = kind;
    s.const_int = iv;
    s.const_real = rv;
    c->scopes[0].syms[c->scopes[0].sym_count++] = s;
}

static void add_builtin_type(Compiler *c, const char *name, TpTypeKind k) {
    TpSym s;
    memset(&s, 0, sizeof(s));
    snprintf(s.name, sizeof(s.name), "%s", name);
    s.kind = SYM_TYPE;
    s.type = alloc_type(c, k);
    c->scopes[0].syms[c->scopes[0].sym_count++] = s;
}

/* Punto de entrada del compilador: registra tipos/constantes predefinidos, analiza
 * declaraciones (const/type/var/procedure/function) y compila el bloque principal begin..end. */
TpProgram *tp_compile(const char *source, const char *source_name, TpCompileError *err_out) {
    double t0 = plat_now_ms();
    TpCompileError dummy;
    TpCompileError * volatile target_err = err_out ? err_out : &dummy;
    memset(target_err, 0, sizeof(*target_err));

    /* Fase 1: Analisis lexico completo */
    TpToken *toks = NULL;
    int tok_count = 0;
    if (!tokenize_all(source ? source : "", &toks, &tok_count, target_err)) {
        return NULL;
    }

    Compiler c;
    memset(&c, 0, sizeof(c));
    c.tokens = toks;
    c.tok_count = tok_count;
    c.last_marked_line = -1;
    c.prog = (TpProgram *)calloc(1, sizeof(TpProgram));
    snprintf(c.prog->program_name, sizeof(c.prog->program_name), "NONAME");
    snprintf(c.prog->source_name, sizeof(c.prog->source_name), "%.255s", source_name ? source_name : "NONAME.PAS");

    /* Registra tipos primitivos integrados en el ambito global (nivel 0) */
    c.scope_depth = 1;
    add_builtin_type(&c, "integer", TY_INTEGER);
    add_builtin_type(&c, "longint", TY_INTEGER);
    add_builtin_type(&c, "shortint", TY_INTEGER);
    add_builtin_type(&c, "byte", TY_INTEGER);
    add_builtin_type(&c, "word", TY_INTEGER);
    add_builtin_type(&c, "real", TY_REAL);
    add_builtin_type(&c, "double", TY_REAL);
    add_builtin_type(&c, "boolean", TY_BOOLEAN);
    add_builtin_type(&c, "char", TY_CHAR);
    add_builtin_type(&c, "string", TY_STRING);

    /* Constantes de color de la unidad Crt y constantes matematicas estandar */
    const char *crt_names[] = {
        "black", "blue", "green", "cyan", "red", "magenta", "brown", "lightgray",
        "darkgray", "lightblue", "lightgreen", "lightcyan", "lightred", "lightmagenta", "yellow", "white"
    };
    for (int i = 0; i < 16; i++) add_builtin_const(&c, crt_names[i], VAL_INT, i, 0.0);
    add_builtin_const(&c, "maxint", VAL_INT, 2147483647LL, 0.0);
    add_builtin_const(&c, "pi", VAL_REAL, 0, 3.14159265358979323846);

    /* Si ocurre algun error semantico/sintactico, fail_at salta aqui y libera todo */
    if (setjmp(c.abort_jmp) != 0) {
        *target_err = c.err;
        free(toks);
        tp_program_free(c.prog);
        return NULL;
    }

    /* Encabezado opcional "program Nombre;" y clausula "uses Crt, ...;" */
    if (match(&c, KW_PROGRAM)) {
        const TpToken *nt = expect_tok(&c, TK_IDENT, 20, "Program name expected");
        snprintf(c.prog->program_name, sizeof(c.prog->program_name), "%.63s", nt->lexeme);
        if (match(&c, TK_LPAREN)) {
            while (cur(&c)->kind != TK_RPAREN && cur(&c)->kind != TK_EOF) c.pos++;
            expect_tok(&c, TK_RPAREN, 89, "\")\" expected");
        }
        expect_tok(&c, TK_SEMI, 85, "\";\" expected");
    }

    if (match(&c, KW_USES)) {
        do { expect_tok(&c, TK_IDENT, 20, "Unit name expected"); } while (match(&c, TK_COMMA));
        expect_tok(&c, TK_SEMI, 85, "\";\" expected");
    }

    /* Analiza declaraciones globales y compila procedimientos/funciones */
    parse_declarations(&c, false);

    /* Verifica que toda declaracion adelantada (forward) haya tenido su implementacion */
    for (int i = 0; i < c.scopes[0].sym_count; i++) {
        if (c.scopes[0].syms[i].forward) {
            fail_at(&c, 112, cur(&c), "Unsatisfied forward declaration \"%s\"", c.scopes[0].syms[i].name);
        }
    }

    /* Compila el cuerpo principal del programa terminado en "end." */
    expect_tok(&c, KW_BEGIN, 13, "\"begin\" expected");
    while (cur(&c)->kind != KW_END && cur(&c)->kind != TK_EOF) {
        compile_stmt(&c);
        if (cur(&c)->kind == TK_SEMI) c.pos++;
        else if (cur(&c)->kind != KW_END) expect_tok(&c, TK_SEMI, 85, "\";\" expected");
    }
    const TpToken *et = expect_tok(&c, KW_END, 14, "\"end\" expected");
    expect_tok(&c, TK_DOT, 83, "\".\" expected at end of program");
    emit(&c, OP_HALT, 0, 0, NULL, NULL, et->line);

    c.prog->compile_ms = plat_now_ms() - t0;
    target_err->ok = true;
    free(toks);
    return c.prog;
}

/* Libera toda la memoria dinamica asociada a un programa compilado */
void tp_program_free(TpProgram *prog) {
    if (!prog) return;
    for (int i = 0; i < prog->code_len; i++) {
        free(prog->code[i].arg_str);
    }
    free(prog->code);
    free(prog->procs);
    free(prog->globals);
    for (int i = 0; i < prog->type_count; i++) {
        free(prog->types[i]->fields);
        free(prog->types[i]);
    }
    free(prog->types);
    free(prog);
}

/* Serializa el programa compilado en formato binario portable con cabecera "TPC1" */
bool tp_save_tpc(const TpProgram *prog, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    const char magic[4] = {'T', 'P', 'C', '1'};
    fwrite(magic, 1, 4, f);
    fwrite(prog->program_name, 1, sizeof(prog->program_name), f);
    fwrite(&prog->global_count, sizeof(int), 1, f);
    fwrite(&prog->proc_count, sizeof(int), 1, f);
    fwrite(&prog->code_len, sizeof(int), 1, f);
    for (int i = 0; i < prog->proc_count; i++) {
        fwrite(&prog->procs[i], sizeof(TpProcMeta), 1, f);
    }
    for (int i = 0; i < prog->code_len; i++) {
        const TpInstr *in = &prog->code[i];
        fwrite(&in->op, sizeof(TpOpCode), 1, f);
        fwrite(&in->arg_int, sizeof(long long), 1, f);
        fwrite(&in->arg_int2, sizeof(long long), 1, f);
        fwrite(&in->arg_real, sizeof(double), 1, f);
        fwrite(&in->line, sizeof(int), 1, f);
        int slen = in->arg_str ? (int)strlen(in->arg_str) : -1;
        fwrite(&slen, sizeof(int), 1, f);
        if (slen > 0) fwrite(in->arg_str, 1, (size_t)slen, f);
    }
    fclose(f);
    return true;
}

/* Deserializa un archivo .tpc verificando la firma magica "TPC1" */
TpProgram *tp_load_tpc(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char magic[4];
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "TPC1", 4) != 0) {
        fclose(f);
        return NULL;
    }
    TpProgram *p = (TpProgram *)calloc(1, sizeof(TpProgram));
    if (fread(p->program_name, 1, sizeof(p->program_name), f) != sizeof(p->program_name)) {
        fclose(f); tp_program_free(p); return NULL;
    }
    if (fread(&p->global_count, sizeof(int), 1, f) != 1 ||
        fread(&p->proc_count, sizeof(int), 1, f) != 1 ||
        fread(&p->code_len, sizeof(int), 1, f) != 1) {
        fclose(f); tp_program_free(p); return NULL;
    }
    p->code_cap = p->code_len > 0 ? p->code_len : 1;
    if (p->proc_count > 0) {
        p->procs = (TpProcMeta *)calloc((size_t)p->proc_count, sizeof(TpProcMeta));
        if (fread(p->procs, sizeof(TpProcMeta), (size_t)p->proc_count, f) != (size_t)p->proc_count) {
            fclose(f); tp_program_free(p); return NULL;
        }
    }
    p->code = (TpInstr *)calloc((size_t)p->code_cap, sizeof(TpInstr));
    for (int i = 0; i < p->code_len; i++) {
        TpInstr *in = &p->code[i];
        int slen = -1;
        if (fread(&in->op, sizeof(TpOpCode), 1, f) != 1 ||
            fread(&in->arg_int, sizeof(long long), 1, f) != 1 ||
            fread(&in->arg_int2, sizeof(long long), 1, f) != 1 ||
            fread(&in->arg_real, sizeof(double), 1, f) != 1 ||
            fread(&in->line, sizeof(int), 1, f) != 1 ||
            fread(&slen, sizeof(int), 1, f) != 1) {
            fclose(f); tp_program_free(p); return NULL;
        }
        if (slen >= 0) {
            in->arg_str = (char *)malloc((size_t)slen + 1);
            if (slen > 0 && fread(in->arg_str, 1, (size_t)slen, f) != (size_t)slen) {
                fclose(f); tp_program_free(p); return NULL;
            }
            in->arg_str[slen] = '\0';
        }
    }
    fclose(f);
    return p;
}
