/* ============================================================================
 * platform.h - Capa de abstraccion de consola/terminal multiplataforma
 * ----------------------------------------------------------------------------
 * Unifica el control de terminal (modo raw, lectura de teclas especiales,
 * tamano de pantalla, temporizacion y escritura ANSI) para Linux, macOS y Windows.
 * Creditos: 2026 JCV
 * ============================================================================ */

#ifndef TP_PLATFORM_H
#define TP_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>

/* Codigos normalizados de teclado que el editor y la VM reciben sin depender del SO */
typedef enum {
    KEY_NONE = 0,     /* Sin tecla disponible / secuencia desconocida */
    KEY_CHAR,         /* Caracter ASCII imprimible almacenado en ev.ch */
    KEY_ENTER,        /* Retorno de carro o nueva linea */
    KEY_BACKSPACE,    /* Borrado hacia la izquierda (BS / DEL 127) */
    KEY_TAB,          /* Tabulador horizontal */
    KEY_ESC,          /* Tecla Escape aislada */
    KEY_UP,           /* Flecha arriba */
    KEY_DOWN,         /* Flecha abajo */
    KEY_LEFT,         /* Flecha izquierda */
    KEY_RIGHT,        /* Flecha derecha */
    KEY_HOME,         /* Inicio de linea */
    KEY_END,          /* Fin de linea */
    KEY_PGUP,         /* Pagina arriba */
    KEY_PGDN,         /* Pagina abajo */
    KEY_INS,          /* Alternar modo Insert / Overwrite */
    KEY_DEL,          /* Suprimir caracter bajo el cursor */
    KEY_F1,           /* Ayuda del IDE */
    KEY_F2,           /* Guardar archivo */
    KEY_F3,           /* Abrir archivo */
    KEY_F4,           /* Ejecutar hasta el cursor */
    KEY_F5,           /* Zoom de ventana */
    KEY_F6,           /* Cambiar panel */
    KEY_F7,           /* Trace Into (depurar entrando a llamadas) */
    KEY_F8,           /* Step Over (depurar paso sobre llamada) */
    KEY_F9,           /* Compilar programa */
    KEY_F10,          /* Activar barra de menus */
    KEY_CTRL_CHAR,    /* Combinacion Ctrl+Letra ('a'..'z' en ev.ch) */
    KEY_ALT_CHAR,     /* Combinacion Alt+Letra ('a'..'z' en ev.ch) */
    KEY_CTRL_F2,      /* Reiniciar ejecucion del programa */
    KEY_CTRL_F3,      /* Ver pila de llamadas (Call Stack) */
    KEY_CTRL_F4,      /* Evaluar/Modificar expresion */
    KEY_CTRL_F7,      /* Agregar observador (Watch) */
    KEY_CTRL_F8,      /* Activar/desactivar breakpoint en linea actual */
    KEY_CTRL_F9,      /* Compilar y ejecutar programa */
    KEY_ALT_F5,       /* Mostrar pantalla de usuario */
    KEY_ALT_F9,       /* Compilar a binario nativo x86-64 */
    KEY_CTRL_LEFT,    /* Saltar palabra a la izquierda */
    KEY_CTRL_RIGHT,   /* Saltar palabra a la derecha */
    KEY_MOUSE,        /* Evento de raton (clic, arrastre, liberacion o rueda) */
    KEY_RESIZE        /* Cambio de tamano de la ventana de terminal (SIGWINCH / consola) */
} TpKeyKind;

/* Acciones normalizadas de raton recibidas desde terminales SGR/X10/Windows */
typedef enum {
    MOUSE_NONE = 0,     /* Sin accion de raton */
    MOUSE_PRESS,        /* Pulsacion de boton (0=izq, 1=medio, 2=der) */
    MOUSE_RELEASE,      /* Liberacion de boton */
    MOUSE_DRAG,         /* Movimiento mientras se mantiene un boton presionado */
    MOUSE_WHEEL_UP,     /* Giro de rueda hacia arriba */
    MOUSE_WHEEL_DOWN    /* Giro de rueda hacia abajo */
} TpMouseAction;

/* Evento de entrada devuelto por plat_read_key() */
typedef struct {
    TpKeyKind kind;             /* Tipo de tecla o evento KEY_MOUSE decodificado */
    char ch;                    /* Caracter ASCII asociado (cuando aplica) */
    TpMouseAction mouse_action; /* Accion de raton cuando kind == KEY_MOUSE */
    int mouse_btn;              /* Boton: 0=izquierdo, 1=central, 2=derecho */
    int mouse_x;                /* Columna de terminal base 1 */
    int mouse_y;                /* Fila de terminal base 1 */
} TpKeyEvent;

/* Inicializa la consola (UTF-8 y secuencias ANSI/VT en Windows o POSIX) */
void plat_init_console(void);
/* Activa el modo sin buffer ni eco, deshabilitando Ctrl+S/Ctrl+Q en POSIX */
void plat_enter_raw_mode(void);
/* Restaura la configuracion original de la terminal al salir */
void plat_leave_raw_mode(void);
/* Habilita o deshabilita el rastreo de clics, arrastre y rueda del raton en terminal */
void plat_enable_mouse(bool enable);
/* Decodifica una secuencia SGR de raton ("<pb;px;pyM" o "m") hacia TpKeyEvent */
bool plat_parse_mouse_sgr(const char *seq, TpKeyEvent *ev);
/* Consulta dimensiones actuales de la terminal en columnas y filas */
void plat_get_term_size(int *cols, int *rows);
/* Devuelve true si hay al menos un byte pendiente en stdin sin bloquear */
bool plat_kbhit(void);
/* Lee un byte de entrada con tiempo maximo en ms (-1 = espera bloqueante) */
int plat_read_byte(int timeout_ms);
/* Decodifica secuencias de escape ANSI o codigos extendidos Win32 en TpKeyEvent */
TpKeyEvent plat_read_key(void);
/* Suspende la ejecucion durante ms milisegundos */
void plat_sleep_ms(int ms);
/* Devuelve marca de tiempo monotona en milisegundos para medir compilacion */
double plat_now_ms(void);
/* Escribe un buffer binario/texto exacto en stdout y hace flush inmediato */
void plat_write_raw(const char *s, size_t len);
/* Escribe una cadena terminada en NUL en stdout y hace flush inmediato */
void plat_write_str(const char *s);

#endif
