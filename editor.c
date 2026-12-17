/* ============================================================================
 * editor.c - Implementacion del editor de texto compatible con WordStar
 * ----------------------------------------------------------------------------
 * Maneja el arreglo dinamico de lineas, autoindentacion al pulsar Enter,
 * deshacer multinivel (hasta 64 pasos), restauracion de linea (^Q L),
 * operaciones sobre bloques (^K B/K/C/V/Y/H) y busqueda/reemplazo (^Q F/A).
 * Creditos: 2026 JCV
 * ============================================================================ */

#include "editor.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Duplica una cadena C en memoria dinamica garantizando puntero valido no nulo */
static char *ed_strdup(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

/* Guarda el texto original de la fila recien visitada para permitir ^Q L (Restore Line) */
static void capture_orig_line(TpEditor *ed) {
    if (ed->row != ed->orig_line_row) {
        ed->orig_line_row = ed->row;
        free(ed->orig_line_text);
        ed->orig_line_text = ed_strdup(ed->lines[ed->row]);
    }
}

/* Mantiene el cursor dentro de los limites validos y ajusta scroll_top/scroll_left */
static void clamp_cursor(TpEditor *ed) {
    if (ed->line_count <= 0) {
        ed->lines[0] = ed_strdup("");
        ed->line_count = 1;
    }
    if (ed->row < 0) ed->row = 0;
    if (ed->row >= ed->line_count) ed->row = ed->line_count - 1;
    int len = (int)strlen(ed->lines[ed->row]);
    if (ed->col < 0) ed->col = 0;
    if (ed->col > len) ed->col = len;

    if (ed->row < ed->scroll_top) ed->scroll_top = ed->row;
    if (ed->view_rows > 0 && ed->row >= ed->scroll_top + ed->view_rows) {
        ed->scroll_top = ed->row - ed->view_rows + 1;
    }
    if (ed->col < ed->scroll_left) ed->scroll_left = ed->col;
    if (ed->view_cols > 0 && ed->col >= ed->scroll_left + ed->view_cols) {
        ed->scroll_left = ed->col - ed->view_cols + 1;
    }
    capture_orig_line(ed);
}

/* Almacena una instantanea completa del documento en la pila Undo (descarta el mas antiguo si pasa de 64) */
static void push_undo(TpEditor *ed) {
    if (ed->undo_top >= 64) {
        for (int i = 0; i < ed->undo_stack[0].line_count; i++) free(ed->undo_stack[0].lines[i]);
        free(ed->undo_stack[0].lines);
        memmove(&ed->undo_stack[0], &ed->undo_stack[1], 63 * sizeof(TpUndoSnap));
        ed->undo_top = 63;
    }
    TpUndoSnap *sn = &ed->undo_stack[ed->undo_top++];
    sn->line_count = ed->line_count;
    sn->row = ed->row;
    sn->col = ed->col;
    sn->lines = (char **)malloc((size_t)ed->line_count * sizeof(char *));
    for (int i = 0; i < ed->line_count; i++) sn->lines[i] = ed_strdup(ed->lines[i]);
}

/* Inicializa el estado base del editor con modo Insert activo y texto inicial */
void ed_init(TpEditor *ed, const char *initial_text, const char *file_name) {
    memset(ed, 0, sizeof(*ed));
    ed->insert_mode = true;
    ed->block_visible = true;
    ed->view_rows = 18;
    ed->view_cols = 72;
    ed->orig_line_row = -1;
    ed_set_text(ed, initial_text ? initial_text : "", file_name ? file_name : "NONAME.PAS");
}

void ed_free(TpEditor *ed) {
    for (int i = 0; i < ed->line_count; i++) free(ed->lines[i]);
    free(ed->lines);
    free(ed->orig_line_text);
    for (int u = 0; u < ed->undo_top; u++) {
        for (int i = 0; i < ed->undo_stack[u].line_count; i++) free(ed->undo_stack[u].lines[i]);
        free(ed->undo_stack[u].lines);
    }
}

void ed_set_text(TpEditor *ed, const char *text, const char *file_name) {
    for (int i = 0; i < ed->line_count; i++) free(ed->lines[i]);
    free(ed->lines);
    ed->line_cap = 64;
    ed->line_count = 0;
    ed->lines = (char **)malloc((size_t)ed->line_cap * sizeof(char *));

    const char *p = text ? text : "";
    while (true) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0 && p[len - 1] == '\r') len--;
        if (ed->line_count >= ed->line_cap) {
            ed->line_cap *= 2;
            ed->lines = (char **)realloc(ed->lines, (size_t)ed->line_cap * sizeof(char *));
        }
        char *ln = (char *)malloc(len + 1);
        memcpy(ln, p, len);
        ln[len] = '\0';
        ed->lines[ed->line_count++] = ln;
        if (!nl) break;
        p = nl + 1;
    }

    ed->row = 0; ed->col = 0;
    ed->scroll_top = 0; ed->scroll_left = 0;
    ed->modified = false;
    ed->has_block_start = false;
    ed->has_block_end = false;
    ed->prefix = PFX_NONE;
    if (file_name) snprintf(ed->file_name, sizeof(ed->file_name), "%s", file_name);
    ed->orig_line_row = -1;
    clamp_cursor(ed);
}

char *ed_get_text(const TpEditor *ed) {
    size_t total = 1;
    for (int i = 0; i < ed->line_count; i++) total += strlen(ed->lines[i]) + 1;
    char *out = (char *)malloc(total);
    char *dst = out;
    for (int i = 0; i < ed->line_count; i++) {
        size_t n = strlen(ed->lines[i]);
        memcpy(dst, ed->lines[i], n);
        dst += n;
        if (i + 1 < ed->line_count) *dst++ = '\n';
    }
    *dst = '\0';
    return out;
}

void ed_set_cursor(TpEditor *ed, int row, int col) {
    ed->row = row;
    ed->col = col;
    clamp_cursor(ed);
}

bool ed_undo(TpEditor *ed) {
    if (ed->undo_top <= 0) return false;
    TpUndoSnap *sn = &ed->undo_stack[--ed->undo_top];
    for (int i = 0; i < ed->line_count; i++) free(ed->lines[i]);
    free(ed->lines);
    ed->line_cap = sn->line_count + 16;
    ed->line_count = sn->line_count;
    ed->lines = (char **)malloc((size_t)ed->line_cap * sizeof(char *));
    for (int i = 0; i < sn->line_count; i++) ed->lines[i] = sn->lines[i];
    free(sn->lines);
    ed->row = sn->row;
    ed->col = sn->col;
    ed->modified = true;
    clamp_cursor(ed);
    return true;
}

static void insert_line_at(TpEditor *ed, int idx, const char *str) {
    if (ed->line_count >= ed->line_cap) {
        ed->line_cap *= 2;
        ed->lines = (char **)realloc(ed->lines, (size_t)ed->line_cap * sizeof(char *));
    }
    for (int i = ed->line_count; i > idx; i--) ed->lines[i] = ed->lines[i - 1];
    ed->lines[idx] = ed_strdup(str);
    ed->line_count++;
}

/* Inserta un caracter respetando el modo Insert o Overwrite */
static void insert_char(TpEditor *ed, char ch) {
    push_undo(ed);
    char *ln = ed->lines[ed->row];
    int len = (int)strlen(ln);
    if (ed->insert_mode || ed->col >= len) {
        char *n = (char *)malloc((size_t)len + 2);
        memcpy(n, ln, (size_t)ed->col);
        n[ed->col] = ch;
        memcpy(n + ed->col + 1, ln + ed->col, (size_t)(len - ed->col + 1));
        free(ln);
        ed->lines[ed->row] = n;
    } else {
        ln[ed->col] = ch;
    }
    ed->col++;
    ed->modified = true;
    clamp_cursor(ed);
}

/* Divide la linea en el cursor; si move_cursor=true aplica autoindentacion (Enter) y si false mantiene posicion (^N) */
static void insert_newline(TpEditor *ed, bool move_cursor) {
    push_undo(ed);
    char *ln = ed->lines[ed->row];
    int indent = 0;
    if (move_cursor) {
        while (ln[indent] == ' ' || ln[indent] == '\t') indent++;
        if (indent > ed->col) indent = ed->col;
    }
    int tail_len = (int)strlen(ln + ed->col);
    char *next = (char *)malloc((size_t)indent + (size_t)tail_len + 1);
    memset(next, ' ', (size_t)indent);
    memcpy(next + indent, ln + ed->col, (size_t)tail_len + 1);
    ln[ed->col] = '\0';
    insert_line_at(ed, ed->row + 1, next);
    free(next);
    if (move_cursor) {
        ed->row++;
        ed->col = indent;
    }
    ed->modified = true;
    clamp_cursor(ed);
}

/* Elimina la linea completa actual (Ctrl+Y) */
static void delete_line(TpEditor *ed) {
    push_undo(ed);
    if (ed->line_count == 1) {
        free(ed->lines[0]);
        ed->lines[0] = ed_strdup("");
        ed->col = 0;
    } else {
        free(ed->lines[ed->row]);
        for (int i = ed->row; i < ed->line_count - 1; i++) ed->lines[i] = ed->lines[i + 1];
        ed->line_count--;
    }
    ed->modified = true;
    clamp_cursor(ed);
}

static void delete_char_at(TpEditor *ed) {
    push_undo(ed);
    char *ln = ed->lines[ed->row];
    int len = (int)strlen(ln);
    if (ed->col < len) {
        memmove(ln + ed->col, ln + ed->col + 1, (size_t)(len - ed->col));
        ed->modified = true;
    } else if (ed->row < ed->line_count - 1) {
        char *nxt = ed->lines[ed->row + 1];
        char *joined = (char *)malloc((size_t)len + strlen(nxt) + 1);
        memcpy(joined, ln, (size_t)len);
        strcpy(joined + len, nxt);
        free(ln);
        free(nxt);
        ed->lines[ed->row] = joined;
        for (int i = ed->row + 1; i < ed->line_count - 1; i++) ed->lines[i] = ed->lines[i + 1];
        ed->line_count--;
        ed->modified = true;
    }
    clamp_cursor(ed);
}

static void backspace_char(TpEditor *ed) {
    if (ed->col > 0) {
        push_undo(ed);
        char *ln = ed->lines[ed->row];
        int len = (int)strlen(ln);
        memmove(ln + ed->col - 1, ln + ed->col, (size_t)(len - ed->col + 1));
        ed->col--;
        ed->modified = true;
    } else if (ed->row > 0) {
        push_undo(ed);
        int prev_len = (int)strlen(ed->lines[ed->row - 1]);
        char *joined = (char *)malloc((size_t)prev_len + strlen(ed->lines[ed->row]) + 1);
        strcpy(joined, ed->lines[ed->row - 1]);
        strcat(joined, ed->lines[ed->row]);
        free(ed->lines[ed->row - 1]);
        free(ed->lines[ed->row]);
        ed->lines[ed->row - 1] = joined;
        for (int i = ed->row; i < ed->line_count - 1; i++) ed->lines[i] = ed->lines[i + 1];
        ed->line_count--;
        ed->row--;
        ed->col = prev_len;
        ed->modified = true;
    }
    clamp_cursor(ed);
}

static void delete_word_right(TpEditor *ed) {
    push_undo(ed);
    char *ln = ed->lines[ed->row];
    int len = (int)strlen(ln);
    if (ed->col >= len) {
        delete_char_at(ed);
        return;
    }
    int end = ed->col;
    if (isalnum((unsigned char)ln[end]) || ln[end] == '_') {
        while (end < len && (isalnum((unsigned char)ln[end]) || ln[end] == '_')) end++;
        while (end < len && ln[end] == ' ') end++;
    } else {
        while (end < len && !(isalnum((unsigned char)ln[end]) || ln[end] == '_')) end++;
    }
    memmove(ln + ed->col, ln + end, (size_t)(len - end + 1));
    ed->modified = true;
    clamp_cursor(ed);
}

static bool block_valid(const TpEditor *ed) {
    if (!ed->block_visible || !ed->has_block_start || !ed->has_block_end) return false;
    return ed->blk_s_row < ed->blk_e_row || (ed->blk_s_row == ed->blk_e_row && ed->blk_s_col < ed->blk_e_col);
}

bool ed_is_in_block(const TpEditor *ed, int r, int c) {
    if (!block_valid(ed)) return false;
    if (r < ed->blk_s_row || r > ed->blk_e_row) return false;
    if (r == ed->blk_s_row && r == ed->blk_e_row) return c >= ed->blk_s_col && c < ed->blk_e_col;
    if (r == ed->blk_s_row) return c >= ed->blk_s_col;
    if (r == ed->blk_e_row) return c < ed->blk_e_col;
    return true;
}

static char *get_block_text(const TpEditor *ed) {
    if (!block_valid(ed)) return NULL;
    size_t cap = 256, len = 0;
    char *out = (char *)malloc(cap);
    for (int r = ed->blk_s_row; r <= ed->blk_e_row; r++) {
        const char *ln = ed->lines[r];
        int l = (int)strlen(ln);
        int cs = (r == ed->blk_s_row) ? ed->blk_s_col : 0;
        int ce = (r == ed->blk_e_row) ? ed->blk_e_col : l;
        if (cs > l) cs = l;
        if (ce > l) ce = l;
        int span = ce > cs ? ce - cs : 0;
        while (len + (size_t)span + 3 >= cap) { cap *= 2; out = (char *)realloc(out, cap); }
        memcpy(out + len, ln + cs, (size_t)span);
        len += (size_t)span;
        if (r < ed->blk_e_row) out[len++] = '\n';
    }
    out[len] = '\0';
    return out;
}

static void insert_text_at_cursor(TpEditor *ed, const char *txt) {
    if (!txt || !*txt) return;
    for (size_t i = 0; txt[i]; i++) {
        if (txt[i] == '\n') insert_newline(ed, true);
        else insert_char(ed, txt[i]);
    }
}

static void delete_block(TpEditor *ed) {
    if (!block_valid(ed)) return;
    push_undo(ed);
    int sr = ed->blk_s_row, sc = ed->blk_s_col;
    int er = ed->blk_e_row, ec = ed->blk_e_col;
    char *prefix = (char *)malloc((size_t)sc + 1);
    memcpy(prefix, ed->lines[sr], (size_t)sc);
    prefix[sc] = '\0';
    const char *suffix = ed->lines[er] + ec;
    char *joined = (char *)malloc((size_t)sc + strlen(suffix) + 1);
    strcpy(joined, prefix);
    strcat(joined, suffix);
    free(prefix);

    for (int r = sr; r <= er; r++) free(ed->lines[r]);
    int removed = er - sr;
    ed->lines[sr] = joined;
    for (int r = sr + 1; r < ed->line_count - removed; r++) {
        ed->lines[r] = ed->lines[r + removed];
    }
    ed->line_count -= removed;
    ed->row = sr;
    ed->col = sc;
    ed->has_block_start = false;
    ed->has_block_end = false;
    ed->modified = true;
    clamp_cursor(ed);
}

bool ed_find(TpEditor *ed, const char *query) {
    if (!query || !*query) return false;
    size_t qlen = strlen(query);
    int r = ed->row, c = ed->col + 1;
    for (int pass = 0; pass < 2; pass++) {
        for (; r < ed->line_count; r++) {
            const char *ln = ed->lines[r];
            int l = (int)strlen(ln);
            for (int pos = c; pos <= l - (int)qlen; pos++) {
                bool eq = true;
                for (size_t k = 0; k < qlen; k++) {
                    if (tolower((unsigned char)ln[pos + k]) != tolower((unsigned char)query[k])) { eq = false; break; }
                }
                if (eq) {
                    ed->row = r; ed->col = pos;
                    ed->has_block_start = true; ed->blk_s_row = r; ed->blk_s_col = pos;
                    ed->has_block_end = true; ed->blk_e_row = r; ed->blk_e_col = pos + (int)qlen;
                    ed->block_visible = true;
                    clamp_cursor(ed);
                    return true;
                }
            }
            c = 0;
        }
        r = 0; c = 0;
    }
    return false;
}

int ed_replace_all(TpEditor *ed, const char *query, const char *repl) {
    if (!query || !*query) return 0;
    push_undo(ed);
    int count = 0;
    size_t qlen = strlen(query), rlen = strlen(repl ? repl : "");
    for (int r = 0; r < ed->line_count; r++) {
        char *ln = ed->lines[r];
        char buf[4096];
        size_t out = 0;
        for (size_t i = 0; ln[i] && out + rlen + 2 < sizeof(buf);) {
            bool match = (strlen(ln + i) >= qlen);
            for (size_t k = 0; match && k < qlen; k++) {
                if (tolower((unsigned char)ln[i + k]) != tolower((unsigned char)query[k])) match = false;
            }
            if (match) {
                memcpy(buf + out, repl ? repl : "", rlen);
                out += rlen;
                i += qlen;
                count++;
            } else {
                buf[out++] = ln[i++];
            }
        }
        buf[out] = '\0';
        free(ln);
        ed->lines[r] = ed_strdup(buf);
    }
    if (count > 0) ed->modified = true;
    clamp_cursor(ed);
    return count;
}

static void move_word_left(TpEditor *ed) {
    int r = ed->row, c = ed->col;
    if (c == 0) { if (r > 0) { r--; c = (int)strlen(ed->lines[r]); } }
    else {
        const char *ln = ed->lines[r];
        while (c > 0 && !(isalnum((unsigned char)ln[c - 1]) || ln[c - 1] == '_')) c--;
        while (c > 0 && (isalnum((unsigned char)ln[c - 1]) || ln[c - 1] == '_')) c--;
    }
    ed->row = r; ed->col = c; clamp_cursor(ed);
}

static void move_word_right(TpEditor *ed) {
    int r = ed->row, c = ed->col;
    const char *ln = ed->lines[r];
    int l = (int)strlen(ln);
    if (c >= l) { if (r < ed->line_count - 1) { r++; c = 0; } }
    else {
        while (c < l && (isalnum((unsigned char)ln[c]) || ln[c] == '_')) c++;
        while (c < l && !(isalnum((unsigned char)ln[c]) || ln[c] == '_')) c++;
    }
    ed->row = r; ed->col = c; clamp_cursor(ed);
}

/* Maquina de estados principal WordStar: atiende prefijos ^K, ^Q, atajos Ctrl y teclas estandar */
TpEditorAction ed_handle_key(TpEditor *ed, TpKeyEvent ev) {
    char ch_l = (char)tolower((unsigned char)ev.ch);

    /* Segunda pulsacion tras Ctrl+K (operaciones de bloque y archivo) */
    if (ed->prefix == PFX_K) {
        ed->prefix = PFX_NONE;
        if (ev.kind == KEY_ESC || (ev.kind == KEY_CTRL_CHAR && ch_l == 'u')) return ED_ACT_ABORT;
        if (ev.kind == KEY_CHAR || ev.kind == KEY_CTRL_CHAR) {
            switch (ch_l) {
                case 'b': ed->has_block_start = true; ed->blk_s_row = ed->row; ed->blk_s_col = ed->col; ed->block_visible = true; return ED_ACT_NONE;
                case 'k': ed->has_block_end = true; ed->blk_e_row = ed->row; ed->blk_e_col = ed->col; ed->block_visible = true; return ED_ACT_NONE;
                case 'c': { char *t = get_block_text(ed); insert_text_at_cursor(ed, t); free(t); return ED_ACT_NONE; }
                case 'v': { char *t = get_block_text(ed); if (t) { delete_block(ed); insert_text_at_cursor(ed, t); free(t); } return ED_ACT_NONE; }
                case 'y': delete_block(ed); return ED_ACT_NONE;
                case 'h': ed->block_visible = !ed->block_visible; return ED_ACT_NONE;
                case 's': return ED_ACT_SAVE;
                case 'd': return ED_ACT_SAVE_DONE;
            }
        }
        return ED_ACT_NONE;
    }

    /* Segunda pulsacion tras Ctrl+Q (comandos rapidos de busqueda y navegacion) */
    if (ed->prefix == PFX_Q) {
        ed->prefix = PFX_NONE;
        if (ev.kind == KEY_ESC || (ev.kind == KEY_CTRL_CHAR && ch_l == 'u')) return ED_ACT_ABORT;
        if (ev.kind == KEY_CHAR || ev.kind == KEY_CTRL_CHAR) {
            switch (ch_l) {
                case 'f': return ED_ACT_FIND;
                case 'a': return ED_ACT_REPLACE;
                case 'l':
                    if (ed->orig_line_text) {
                        push_undo(ed);
                        free(ed->lines[ed->row]);
                        ed->lines[ed->row] = ed_strdup(ed->orig_line_text);
                        ed->modified = true;
                        clamp_cursor(ed);
                    }
                    return ED_ACT_NONE;
                case 'y':
                    push_undo(ed);
                    ed->lines[ed->row][ed->col] = '\0';
                    ed->modified = true;
                    clamp_cursor(ed);
                    return ED_ACT_NONE;
                case 's': ed->col = 0; clamp_cursor(ed); return ED_ACT_NONE;
                case 'd': ed->col = (int)strlen(ed->lines[ed->row]); clamp_cursor(ed); return ED_ACT_NONE;
                case 'r': ed->row = 0; ed->col = 0; clamp_cursor(ed); return ED_ACT_NONE;
                case 'c': ed->row = ed->line_count - 1; ed->col = (int)strlen(ed->lines[ed->row]); clamp_cursor(ed); return ED_ACT_NONE;
            }
        }
        return ED_ACT_NONE;
    }

    if (ev.kind == KEY_CTRL_CHAR) {
        switch (ch_l) {
            case 'k': ed->prefix = PFX_K; return ED_ACT_NONE;
            case 'q': ed->prefix = PFX_Q; return ED_ACT_NONE;
            case 's': if (ed->col > 0) ed->col--; else if (ed->row > 0) { ed->row--; ed->col = (int)strlen(ed->lines[ed->row]); } clamp_cursor(ed); return ED_ACT_NONE;
            case 'd': if (ed->col < (int)strlen(ed->lines[ed->row])) ed->col++; else if (ed->row < ed->line_count - 1) { ed->row++; ed->col = 0; } clamp_cursor(ed); return ED_ACT_NONE;
            case 'e': ed->row--; clamp_cursor(ed); return ED_ACT_NONE;
            case 'x': ed->row++; clamp_cursor(ed); return ED_ACT_NONE;
            case 'a': move_word_left(ed); return ED_ACT_NONE;
            case 'f': move_word_right(ed); return ED_ACT_NONE;
            case 'w': if (ed->scroll_top > 0) ed->scroll_top--; if (ed->row >= ed->scroll_top + ed->view_rows) ed->row = ed->scroll_top + ed->view_rows - 1; clamp_cursor(ed); return ED_ACT_NONE;
            case 'z': if (ed->scroll_top < ed->line_count - 1) ed->scroll_top++; if (ed->row < ed->scroll_top) ed->row = ed->scroll_top; clamp_cursor(ed); return ED_ACT_NONE;
            case 'r': ed->row -= ed->view_rows; clamp_cursor(ed); return ED_ACT_NONE;
            case 'c': ed->row += ed->view_rows; clamp_cursor(ed); return ED_ACT_NONE;
            case 'y': delete_line(ed); return ED_ACT_NONE;
            case 't': delete_word_right(ed); return ED_ACT_NONE;
            case 'g': delete_char_at(ed); return ED_ACT_NONE;
            case 'n': insert_newline(ed, false); return ED_ACT_NONE;
            case 'v': ed->insert_mode = !ed->insert_mode; return ED_ACT_NONE;
            case 'u': ed_undo(ed); return ED_ACT_NONE;
            default: break;
        }
    }

    switch (ev.kind) {
        case KEY_LEFT: if (ed->col > 0) ed->col--; else if (ed->row > 0) { ed->row--; ed->col = (int)strlen(ed->lines[ed->row]); } clamp_cursor(ed); break;
        case KEY_RIGHT: if (ed->col < (int)strlen(ed->lines[ed->row])) ed->col++; else if (ed->row < ed->line_count - 1) { ed->row++; ed->col = 0; } clamp_cursor(ed); break;
        case KEY_UP: ed->row--; clamp_cursor(ed); break;
        case KEY_DOWN: ed->row++; clamp_cursor(ed); break;
        case KEY_CTRL_LEFT: move_word_left(ed); break;
        case KEY_CTRL_RIGHT: move_word_right(ed); break;
        case KEY_HOME: ed->col = 0; clamp_cursor(ed); break;
        case KEY_END: ed->col = (int)strlen(ed->lines[ed->row]); clamp_cursor(ed); break;
        case KEY_PGUP: ed->row -= ed->view_rows; clamp_cursor(ed); break;
        case KEY_PGDN: ed->row += ed->view_rows; clamp_cursor(ed); break;
        case KEY_INS: ed->insert_mode = !ed->insert_mode; break;
        case KEY_DEL: delete_char_at(ed); break;
        case KEY_BACKSPACE: backspace_char(ed); break;
        case KEY_ENTER: insert_newline(ed, true); break;
        case KEY_TAB: insert_char(ed, ' '); insert_char(ed, ' '); break;
        case KEY_CHAR: insert_char(ed, ev.ch); break;
        default: break;
    }
    return ED_ACT_NONE;
}
