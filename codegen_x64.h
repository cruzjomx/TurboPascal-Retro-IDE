/* ============================================================================
 * codegen_x64.h - Generador directo a codigo maquina nativo x86-64
 * ----------------------------------------------------------------------------
 * Traduce el IR compilado (TpProgram) directamente a opcodes x86-64 en memoria
 * y escribe ejecutables independientes sin ensamblador ni enlazador externo:
 *   - Linux   : ELF64 con llamadas al sistema directas (sin libc)
 *   - Windows : PE32+ (.exe) con tabla IAT hacia KERNEL32.DLL
 *   - macOS   : Mach-O 64-bit con syscalls BSD de Darwin
 * Creditos: 2026 JCV
 * ============================================================================ */

#ifndef TP_CODEGEN_X64_H
#define TP_CODEGEN_X64_H

#include "compiler.h"
#include <stdbool.h>
#include <stddef.h>

/* Sistema operativo destino del ejecutable nativo generado */
typedef enum {
    TP_TARGET_AUTO = 0,       /* Detecta automaticamente el SO anfitrion */
    TP_TARGET_LINUX_ELF64,    /* Binario ejecutable ELF de 64 bits para Linux */
    TP_TARGET_WIN_PE64,       /* Ejecutable PE32+ (.exe) para Windows x64 */
    TP_TARGET_MACOS_MACH64    /* Ejecutable Mach-O de 64 bits para macOS x64 */
} TpTargetOS;

/* Estadisticas y estado devueltos tras emitir el binario nativo */
typedef struct {
    bool ok;                  /* True si la generacion y escritura concluyeron bien */
    size_t code_bytes;        /* Tamano en bytes de la seccion .text generada */
    size_t file_bytes;        /* Tamano total del archivo ejecutable en disco */
    char message[256];        /* Resumen de resultado o mensaje de error */
} TpCodegenResult;

/* Devuelve el formato ejecutable correspondiente al sistema donde corre el compilador */
TpTargetOS tp_default_target_os(void);
/* Retorna el nombre legible de la plataforma destino */
const char *tp_target_os_name(TpTargetOS os);
/* Genera codigo maquina x86-64 completo y escribe el ejecutable nativo en out_path */
bool tp_emit_native_exe(const TpProgram *prog, TpTargetOS target, const char *out_path, TpCodegenResult *res);

#endif
