/* ============================================================================
 * editor.h - Editor de texto compatible con WordStar / Turbo Pascal 1.0
 * ----------------------------------------------------------------------------
 * Gestiona el arreglo dinamico de lineas, cursor, scroll, seleccion de bloque
 * (^K B/K/C/V/Y/H), comandos rapidos (^Q F/A/L/Y/S/D/R/C) y pila Undo (^U).
 * Creditos: 2026 JCV
 * ============================================================================ */

#ifndef TP_EDITOR_H
#define TP_EDITOR_H

#include "platform.h"
#include <stdbool.h>

/* Maquina de estados de prefijos para comandos de dos pulsaciones (^K y ^Q) */
typedef enum {
    PFX_NONE = 0,     /* Sin prefijo pendiente */
    PFX_K,            /* Esperando segunda tecla tras Ctrl+K */
    PFX_Q             /* Esperando segunda tecla tras Ctrl+Q */
} TpPrefixMode;

/* Acciones de alto nivel que el editor delega al bucle principal del IDE */
typedef enum {
    ED_ACT_NONE = 0,  /* El editor resolvio la tecla internamente */
    ED_ACT_SAVE,      /* Solicita guardar el archivo (^K S) */
    ED_ACT_SAVE_DONE, /* Solicita guardar y regresar al menu (^K D) */
    ED_ACT_FIND,      /* Solicita abrir dialogo Buscar (^Q F) */
    ED_ACT_REPLACE,   /* Solicita abrir dialogo Reemplazar (^Q A) */
    ED_ACT_ABORT      /* Cancelo un prefijo pendiente (^U o Esc) */
} TpEditorAction;

/* Instantanea de texto y cursor guardada en la pila de deshacer (Ctrl+U) */
typedef struct {
    char **lines;     /* Copia del arreglo de lineas antes de la edicion */
    int line_count;   /* Total de lineas guardadas en la instantanea */
    int row;          /* Fila del cursor antes de la edicion */
    int col;          /* Columna del cursor antes de la edicion */
} TpUndoSnap;

/* Estado completo de un documento abierto en el editor */
typedef struct {
    char **lines;           /* Arreglo dinamico de cadenas terminadas en NUL */
    int line_count;         /* Numero actual de lineas en el buffer */
    int line_cap;           /* Capacidad reservada en el arreglo lines */
    int row;                /* Fila actual del cursor (base 0) */
    int col;                /* Columna actual del cursor (base 0) */
    int scroll_top;         /* Primera fila visible en la ventana */
    int scroll_left;        /* Primera columna visible (scroll horizontal) */
    int view_rows;          /* Alto util de la ventana en filas */
    int view_cols;          /* Ancho util de la ventana en columnas */
    bool insert_mode;       /* True = Insert; False = Overwrite (^V / Ins) */
    bool modified;          /* True si el archivo tiene cambios sin guardar */
    TpPrefixMode prefix;    /* Estado de prefijo compuesto (^K / ^Q) */
    char file_name[256];    /* Ruta o nombre del archivo activo */

    /* Marcadores de bloque seleccionado (^K B inicio, ^K K fin) */
    bool has_block_start;
    bool has_block_end;
    int blk_s_row, blk_s_col;
    int blk_e_row, blk_e_col;
    bool block_visible;     /* Controlado con ^K H */

    /* Respaldo de la linea original para restauracion rapida (^Q L) */
    int orig_line_row;
    char *orig_line_text;

    /* Pila circular de hasta 64 pasos para Undo (Ctrl+U) */
    TpUndoSnap undo_stack[64];
    int undo_top;
} TpEditor;

/* Inicializa el editor con texto inicial y nombre de archivo */
void ed_init(TpEditor *ed, const char *initial_text, const char *file_name);
/* Libera todas las lineas, respaldo de linea e historial Undo */
void ed_free(TpEditor *ed);
/* Reemplaza por completo el contenido del buffer y reinicia marcadores */
void ed_set_text(TpEditor *ed, const char *text, const char *file_name);
/* Serializa las lineas actuales a un unico string con '\n' (el llamador debe hacer free) */
char *ed_get_text(const TpEditor *ed);
/* Posiciona el cursor y ajusta el viewport para mantenerlo visible */
void ed_set_cursor(TpEditor *ed, int row, int col);
/* Restaura la ultima instantanea guardada en la pila Undo */
bool ed_undo(TpEditor *ed);
/* Busca la siguiente coincidencia insensible a mayusculas y la selecciona como bloque */
bool ed_find(TpEditor *ed, const char *query);
/* Reemplaza todas las ocurrencias de query por repl y retorna el total cambiado */
int ed_replace_all(TpEditor *ed, const char *query, const char *repl);
/* Indica si la celda (r, c) pertenece al bloque actualmente marcado */
bool ed_is_in_block(const TpEditor *ed, int r, int c);
/* Procesa una tecla cruda usando la maquina de estados WordStar */
TpEditorAction ed_handle_key(TpEditor *ed, TpKeyEvent ev);

#endif
