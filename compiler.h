/* ============================================================================
 * compiler.h - Compilador Pascal de una sola pasada (Lexer + Parser + IR)
 * ----------------------------------------------------------------------------
 * Define el sistema de tipos de Pascal, los codigos de operacion de la
 * representacion intermedia (bytecode) consumida tanto por la VM como por el
 * generador nativo x86-64, y las funciones de serializacion .TPC.
 * Creditos: 2026 JCV
 * ============================================================================ */

#ifndef TP_COMPILER_H
#define TP_COMPILER_H

#include <stdbool.h>
#include <stddef.h>

/* Clases de tipos estaticos del lenguaje Pascal */
typedef enum {
    TY_INTEGER = 0,   /* Entero con signo de 64 bits */
    TY_REAL,          /* Punto flotante IEEE-754 de doble precision */
    TY_BOOLEAN,       /* Logico true/false */
    TY_CHAR,          /* Caracter ASCII de 1 byte */
    TY_STRING,        /* Cadena dinamica indexada base-1 (indice 0 = longitud) */
    TY_ARRAY,         /* Arreglo unidimensional/multidimensional con rango [low..high] */
    TY_RECORD,        /* Registro con campos nombrados */
    TY_ENUM,          /* Tipo enumerado */
    TY_SUBRANGE,      /* Subrango entero [low..high] */
    TY_VOID           /* Tipo nulo usado en procedures */
} TpTypeKind;

/* Etiquetas de valor en tiempo de ejecucion (VM y runtime nativo) */
typedef enum {
    VAL_INT = 0,      /* Entero de 64 bits */
    VAL_REAL,         /* Numero real double */
    VAL_BOOL,         /* Booleano */
    VAL_CHAR,         /* Caracter */
    VAL_STR,          /* Puntero a cadena C en heap */
    VAL_STRUCT,       /* Puntero a descriptor dinamico de array o record */
    VAL_REF           /* Referencia/lvalue (variable global, local o miembro) */
} TpValKind;

typedef struct TpType TpType;

/* Descriptor de un campo dentro de un record Pascal */
typedef struct {
    char name[64];    /* Nombre del campo */
    int offset;       /* Indice de posicion dentro del arreglo data[] del struct */
    TpType *type;     /* Tipo del campo */
} TpField;

/* Descriptor de tipo compilado */
struct TpType {
    TpTypeKind kind;  /* Categoria del tipo */
    int low;          /* Limite inferior para array / subrange */
    int high;         /* Limite superior para array / subrange */
    TpType *elem_type;/* Tipo del elemento en un array */
    TpField *fields;  /* Arreglo de campos cuando kind == TY_RECORD */
    int field_count;  /* Cantidad de campos del record */
};

/* Conjunto de instrucciones de la maquina de pila (VM y entrada al codegen x86-64) */
typedef enum {
    OP_NOP = 0,           /* No operacion */
    OP_HALT,              /* Termina el programa (arg_int = codigo de salida) */
    OP_LINE_MARK,         /* Marca el numero de linea fuente para el depurador */
    OP_PUSH_INT,          /* Apila constante entera (arg_int) */
    OP_PUSH_REAL,         /* Apila constante real (arg_real) */
    OP_PUSH_BOOL,         /* Apila constante booleana (arg_int != 0) */
    OP_PUSH_STR,          /* Apila constante cadena (arg_str) */
    OP_POP,               /* Descarta el tope de la pila */
    OP_LOAD_GLOBAL,       /* Apila valor de variable global en indice arg_int */
    OP_STORE_GLOBAL,      /* Almacena valor clonado en global (maneja strings/structs) */
    OP_STORE_RAW_GLOBAL,  /* Almacena slot sin desreferenciar (usado para parametros var) */
    OP_LOAD_LOCAL,        /* Apila valor de variable local en frame actual (arg_int) */
    OP_STORE_LOCAL,       /* Almacena valor clonado en variable local (arg_int) */
    OP_STORE_RAW_LOCAL,   /* Almacena slot directo en local sin desreferenciar */
    OP_ADDR_GLOBAL,       /* Apila referencia (lvalue) a variable global */
    OP_ADDR_LOCAL,        /* Apila referencia (lvalue) a variable local o parametro var */
    OP_ADDR_MEMBER,       /* Calcula referencia hija: arg_int=1 indice string, 0 miembro struct */
    OP_LOAD_INDIRECT,     /* Desreferencia el TpRef en el tope y apila su valor */
    OP_STORE_INDIRECT,    /* Escribe valor en la referencia del tope (clonando structs) */
    OP_CLONE_STRUCT,      /* Duplica profundamente un TpStruct en heap */
    OP_INIT_ARRAY,        /* Inicializa arreglo: arg_int=addr, arg_int2=is_global, arg_type */
    OP_INIT_RECORD,       /* Inicializa registro: arg_int=addr, arg_int2=is_global, arg_type */
    OP_ADD,               /* Suma entera/real o concatenacion de cadenas */
    OP_SUB,               /* Resta entera/real */
    OP_MUL,               /* Multiplicacion entera/real */
    OP_FDIV,              /* Division real (/) siempre produce double */
    OP_IDIV,              /* Division entera (div) */
    OP_MOD,               /* Modulo entero (mod) */
    OP_NEG,               /* Cambio de signo unario */
    OP_AND,               /* AND logico/bit a bit */
    OP_OR,                /* OR logico/bit a bit */
    OP_XOR,               /* XOR logico/bit a bit */
    OP_NOT,               /* Negacion logica/bit a bit */
    OP_SHL,               /* Desplazamiento izquierdo */
    OP_SHR,               /* Desplazamiento derecho */
    OP_EQ,                /* Igualdad (=) */
    OP_NEQ,               /* Desigualdad (<>) */
    OP_LT,                /* Menor que (<) */
    OP_LTE,               /* Menor o igual (<=) */
    OP_GT,                /* Mayor que (>) */
    OP_GTE,               /* Mayor o igual (>=) */
    OP_JUMP,              /* Salto incondicional al IP arg_int */
    OP_JUMP_IF_FALSE,     /* Salta a arg_int si el tope es falso */
    OP_JUMP_IF_TRUE,      /* Salta a arg_int si el tope es verdadero */
    OP_CALL,              /* Llama a procedimiento/funcion procs[arg_int] */
    OP_RET,               /* Retorna de la subrutina actual */
    OP_BUILTIN            /* Invoca rutina de System/Crt identificada en arg_str */
} TpOpCode;

/* Instruccion individual emitida por el compilador */
typedef struct {
    TpOpCode op;          /* Codigo de operacion */
    long long arg_int;    /* Operando entero principal (direccion, IP, indice) */
    long long arg_int2;   /* Operando entero secundario (bandera is_global, etc.) */
    double arg_real;      /* Operando flotante para OP_PUSH_REAL */
    char *arg_str;        /* Cadena literal o nombre de rutina builtin */
    TpType *arg_type;     /* Puntero a tipo para OP_INIT_ARRAY / OP_INIT_RECORD */
    int line;             /* Numero de linea fuente origen */
} TpInstr;

/* Metadatos de un parametro formal */
typedef struct {
    char name[64];        /* Nombre del parametro */
    TpType *type;         /* Tipo declarado */
    bool is_var;          /* True si se pasa por referencia (var) */
    int addr;             /* Desplazamiento dentro del frame local */
} TpParamMeta;

/* Metadatos de una variable global o local */
typedef struct {
    char name[64];        /* Identificador de la variable */
    int addr;             /* Indice de slot en globales o en el frame local */
    TpType *type;         /* Tipo estatico de la variable */
} TpVarMeta;

/* Metadatos de un procedure o function compilado */
typedef struct {
    char name[64];        /* Nombre de la subrutina */
    int entry_ip;         /* IP de inicio en el arreglo code[] */
    int param_count;      /* Numero de parametros formales */
    int local_size;       /* Total de slots requeridos en el frame local */
    bool is_function;     /* True si devuelve valor (slot local 0 = Result) */
    TpType *return_type;  /* Tipo de retorno en funciones */
    TpParamMeta params[32];
    TpVarMeta locals[128];
    int local_meta_count;
    int start_line;       /* Primera linea del cuerpo begin..end */
} TpProcMeta;

/* Programa compilado completo listo para VM, serializacion .TPC o codegen nativo */
typedef struct {
    char program_name[64];
    char source_name[256];
    TpInstr *code;        /* Arreglo dinamico de instrucciones */
    int code_len;         /* Cantidad de instrucciones emitidas */
    int code_cap;         /* Capacidad reservada en code */
    TpProcMeta *procs;    /* Tabla de procedimientos y funciones */
    int proc_count;
    TpVarMeta *globals;   /* Tabla de variables globales */
    int global_count;
    TpType **types;       /* Registro de todos los TpType creados para liberacion limpia */
    int type_count;
    int type_cap;
    double compile_ms;    /* Duracion de la compilacion en milisegundos */
} TpProgram;

/* Informacion de error lexico o sintactico devuelta al IDE/CLI */
typedef struct {
    bool ok;
    int code;             /* Codigo numerico estilo Turbo Pascal */
    int line;             /* Linea del error (base 1) */
    int col;              /* Columna del error (base 1) */
    char message[256];    /* Descripcion legible del error */
} TpCompileError;

/* Compila codigo fuente Pascal en una sola pasada y retorna TpProgram o NULL si hay error */
TpProgram *tp_compile(const char *source, const char *source_name, TpCompileError *err_out);
/* Libera toda la memoria del programa compilado */
void tp_program_free(TpProgram *prog);
/* Guarda el bytecode y metadatos en disco en formato portable .TPC */
bool tp_save_tpc(const TpProgram *prog, const char *path);
/* Carga desde disco un archivo .TPC previamente compilado */
TpProgram *tp_load_tpc(const char *path);

#endif
