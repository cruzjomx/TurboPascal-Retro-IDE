/* ============================================================================
 * vm.h - Maquina Virtual de pila y motor de depuracion paso a paso
 * ----------------------------------------------------------------------------
 * Ejecuta el bytecode generado por compiler.c, soporta paso por referencia
 * mediante cadenas TpRef, breakpoints por linea, Step Over, Trace Into,
 * Run to Cursor e inspeccion de variables para el panel Watch.
 * Creditos: 2026 JCV
 * ============================================================================ */

#ifndef TP_VM_H
#define TP_VM_H

#include "compiler.h"
#include <stdbool.h>

typedef struct TpStruct TpStruct;
typedef struct TpRef TpRef;

/* Cadena de referencia (lvalue) usada para asignaciones, var params e indexado */
struct TpRef {
    int ref_kind;     /* 0 = variable global, 1 = local/parametro, 2 = miembro/indice */
    int addr;         /* Indice del slot base (global o local) */
    int frame_idx;    /* Indice del marco de llamada cuando ref_kind == 1 */
    TpRef *parent;    /* Referencia padre cuando ref_kind == 2 */
    int index;        /* Indice del elemento/campo o caracter base-1 de cadena */
    bool is_str_idx;  /* True si accede a un caracter s[i] */
};

/* Celda de valor etiquetada usada en pila de operandos, globales y locales */
typedef struct {
    TpValKind kind;
    union {
        long long i;
        double r;
        bool b;
        char c;
        char *s;
        TpStruct *st;
        TpRef *ref;
    } v;
} TpVal;

/* Contenedor dinamico para arreglos y registros Pascal */
struct TpStruct {
    bool is_array;            /* True = array; False = record */
    int low;                  /* Limite inferior declarado del arreglo */
    int count;                /* Total de elementos o campos almacenados en data[] */
    TpVal *data;              /* Arreglo contiguo de valores hijos */
    char field_names[64][64]; /* Nombres de campos para inspeccion en depuracion */
};

/* Registro de activacion (Stack Frame) por cada llamada a procedure/function */
typedef struct {
    int proc_index;   /* Indice en prog->procs */
    int return_ip;    /* Direccion de retorno en el bytecode */
    int call_line;    /* Linea desde donde se realizo la llamada (Call Stack) */
    TpVal *locals;    /* Arreglo dinamico de variables locales y parametros */
    int local_count;
} TpFrame;

/* Modos de ejecucion del depurador integrado */
typedef enum {
    DBG_RUN = 0,        /* Ejecucion continua hasta terminar o tocar un breakpoint */
    DBG_STEP_INTO,      /* Avanza una linea fuente entrando en subrutinas (F7) */
    DBG_STEP_OVER,      /* Avanza una linea fuente sin detenerse dentro de llamadas (F8) */
    DBG_RUN_TO_CURSOR   /* Corre hasta alcanzar target_line (F4) */
} TpDebugMode;

/* Estados posibles de la maquina virtual */
typedef enum {
    VM_IDLE = 0,
    VM_RUNNING,
    VM_PAUSED,
    VM_HALTED,
    VM_ERROR
} TpVmStatus;

/* Instancia completa de ejecucion de la VM */
typedef struct {
    TpProgram *prog;          /* Programa compilado que se ejecuta */
    int ip;                   /* Puntero de instruccion actual */
    TpVal stack[4096];        /* Pila de evaluacion */
    int sp;                   /* Tope actual de la pila */
    TpVal *globals;           /* Variables globales del programa */
    int global_count;
    TpFrame frames[256];      /* Pila de llamadas a procedimientos */
    int fp;                   /* Profundidad actual de frames */
    TpVmStatus status;
    int current_line;         /* Ultima linea Pascal ejecutada */
    int exit_code;            /* Codigo de salida pasado a Halt(n) */
    char error_msg[256];      /* Mensaje ante error en tiempo de ejecucion */
    unsigned int rng_state;   /* Semilla LCG para Random / Randomize */

    /* Soporte de breakpoints y captura de E/S para pruebas automatizadas e IDE */
    bool breakpoints[4096];
    bool capture_output;
    char *captured_buf;
    size_t captured_len;
    size_t captured_cap;
    const char **feed_lines;
    int feed_line_count;
    int feed_line_idx;
    int crt_x;
    int crt_y;
} TpVM;

/* Crea e inicializa una VM lista para ejecutar el programa compilado */
TpVM *tp_vm_create(TpProgram *prog);
/* Libera la VM y sus estructuras asociadas */
void tp_vm_free(TpVM *vm);
/* Reinicia registros, pila y estado de ejecucion para correr desde el inicio */
void tp_vm_reset(TpVM *vm);
/* Ejecuta el bytecode bajo el modo de depuracion indicado */
TpVmStatus tp_vm_run(TpVM *vm, TpDebugMode mode, int target_line, bool skip_current_once);
/* Formatea un TpVal a texto legible para mostrarlo en Watches */
void tp_val_format(const TpVal *val, char *out, size_t out_sz);
/* Evalua una expresion simple (variable, elemento o campo) en el contexto actual */
bool tp_vm_inspect(TpVM *vm, const char *expr, char *out, size_t out_sz);

#endif
