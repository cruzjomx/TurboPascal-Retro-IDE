#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#include <sys/stat.h>
#endif

#include "codegen_x64.h"
#include "platform.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * codegen_x64.c - Compilador directo a codigo maquina nativo x86-64
 * ----------------------------------------------------------------------------
 * Traduce cada instruccion del IR Pascal a opcodes binarios x86-64 propios
 * sin depender de ensambladores (nasm/as) ni enlazadores externos (ld/link).
 *
 * Convencion interna de registros permanentes durante la ejecucion nativa:
 *   R15 = Base de la seccion .bss (almacena puntero de heap, globales, pilas)
 *   R14 = Puntero al marco actual de variables locales (LSTACK)
 *   R13 = Puntero al tope de la pila de operandos de 16 bytes por slot (OSTACK)
 *   R12 = Base del arreglo de variables globales (4096 slots de 16 bytes)
 * Cada slot mide 16 bytes: [+0] etiqueta TpValKind (8B), [+8] payload (8B).
 *
 * Salidas nativas soportadas:
 *   - Linux   : ELF64 ejecutable estatico usando syscalls directas (sin libc)
 *   - Windows : PE32+ (.exe) importando KERNEL32.DLL via tabla IAT
 *   - macOS   : Mach-O 64-bit ejecutable usando syscalls BSD de Darwin
 * Creditos: 2026 JCV
 * ============================================================================ */

/* Indices hardware x86-64 de los 16 registros de proposito general */
enum {
    REG_RAX = 0, REG_RCX = 1, REG_RDX = 2, REG_RBX = 3,
    REG_RSP = 4, REG_RBP = 5, REG_RSI = 6, REG_RDI = 7,
    REG_R8  = 8, REG_R9  = 9, REG_R10 = 10, REG_R11 = 11,
    REG_R12 = 12, REG_R13 = 13, REG_R14 = 14, REG_R15 = 15
};

/* Codigos de condicion x86-64 para instrucciones Jcc (0F 8x) y SETcc (0F 9x) */
enum {
    CC_O  = 0x0, CC_NO = 0x1, CC_B  = 0x2, CC_AE = 0x3,
    CC_E  = 0x4, CC_NE = 0x5, CC_BE = 0x6, CC_A  = 0x7,
    CC_S  = 0x8, CC_NS = 0x9, CC_L  = 0xC, CC_GE = 0xD,
    CC_LE = 0xE, CC_G  = 0xF
};

/* Mapa de memoria en .bss anclado al registro R15 */
#define BSS_OFF_HEAP_PTR    0       /* Siguiente direccion libre del bump-allocator */
#define BSS_OFF_OSTACK_BASE 8       /* Base original de la pila de evaluacion */
#define BSS_OFF_GLOBALS_PTR 16      /* Puntero a variables globales */
#define BSS_OFF_LSTACK_PTR  24      /* Puntero al frame local activo */
#define BSS_OFF_RNG_STATE   32      /* Estado del generador pseudoaleatorio LCG */
#define BSS_OFF_WIN_STDIN   40      /* Handle STD_INPUT_HANDLE en Windows */
#define BSS_OFF_WIN_STDOUT  48      /* Handle STD_OUTPUT_HANDLE en Windows */
#define BSS_OFF_FP_SCRATCH  56      /* Celda temporal de 8B para FPU x87 sin/cos */
#define BSS_OFF_CRT_X       64      /* Coordenada columna actual en consola (1-based) */
#define BSS_OFF_CRT_Y       72      /* Coordenada fila actual en consola (1-based) */
#define BSS_OFF_TMP_STR     128     /* Buffer temporal de 1024 bytes para cadenas */
#define BSS_OFF_TMP_STR2    1152    /* Segundo buffer temporal de 1024 bytes */
#define BSS_OFF_IO_BUF      2176    /* Buffer auxiliar de lectura ReadLn */
#define BSS_OFF_GLOBALS     4096    /* 4096 variables globales x 16 bytes = 65536 */
#define BSS_OFF_OSTACK      69632   /* 4096 slots de pila x 16 bytes = 65536 */
#define BSS_OFF_LSTACK      135168  /* 8192 slots de marcos locales = 131072 */
#define BSS_OFF_HEAP        266240  /* Heap lineal de 4 MB para strings y structs */
#define BSS_TOTAL_SIZE      (266240u + 4u * 1024u * 1024u)

/* Windows KERNEL32 IAT slots */
enum {
    IAT_EXIT_PROCESS = 0,
    IAT_GET_STD_HANDLE = 1,
    IAT_WRITE_FILE = 2,
    IAT_READ_FILE = 3,
    IAT_SLEEP = 4,
    IAT_GET_TICK_COUNT64 = 5,
    IAT_COUNT = 6
};

/* Runtime routines */
enum {
    RT_SYS_EXIT = 0,
    RT_SYS_WRITE,
    RT_SYS_READ_BYTE,
    RT_SYS_SLEEP_MS,
    RT_SYS_TICK_MS,
    RT_ALLOC,
    RT_STRLEN,
    RT_STRDUP,
    RT_READ_REF,
    RT_POP_VAL,
    RT_POP_REF,
    RT_PUSH_VAL,
    RT_CLONE_STRUCT,
    RT_WRITE_REF,
    RT_INIT_TYPE,
    RT_TO_INT,
    RT_TO_DOUBLE,
    RT_TO_CSTR,
    RT_WRITE_STR_Z,
    RT_WRITE_INT,
    RT_WRITE_REAL,
    RT_WRITE_FORMATTED,
    RT_READLN_LINE,
    RT_STR_TO_INT,
    RT_STR_TO_REAL,
    RT_STR_CONCAT,
    RT_STR_CMP,
    RT_STR_COPY,
    RT_STR_POS,
    RT_STR_DELETE,
    RT_STR_INSERT,
    RT_OP_ADD,
    RT_OP_SUB,
    RT_OP_MUL,
    RT_OP_FDIV,
    RT_OP_IDIV,
    RT_OP_MOD,
    RT_OP_CMP,
    RT_MATH_SQRT,
    RT_MATH_SIN,
    RT_MATH_COS,
    RT_MATH_ROUND,
    RT_MATH_RANDOM,
    RT_COUNT
};

typedef enum {
    RELOC_TEXT_OFF = 0, /* target = absolute offset inside .text */
    RELOC_RT,           /* target = RT_* index */
    RELOC_IP,           /* target = bytecode ip */
    RELOC_RODATA,       /* target = offset inside .rodata */
    RELOC_BSS,          /* target = offset inside .bss */
    RELOC_IAT           /* target = IAT_* slot (Windows) */
} RelocKind;

typedef struct {
    size_t patch_off; /* offset in .text of 32-bit disp32 */
    size_t next_ip_off;
    RelocKind kind;
    int target;
} Reloc;

typedef struct {
    TpTargetOS target;
    uint8_t *text;
    size_t text_len;
    size_t text_cap;

    uint8_t *rodata;
    size_t rodata_len;
    size_t rodata_cap;

    Reloc *relocs;
    size_t reloc_count;
    size_t reloc_cap;

    size_t rt_off[RT_COUNT];
    size_t *ip_off;
    int ip_count;

    /* Common constant offsets in .rodata */
    int ro_empty_str;
    int ro_true_str;
    int ro_false_str;
    int ro_nl_str;
    int ro_clrscr_str;
    int ro_clreol_str;
    int ro_normvideo_str;
    int ro_ansi_fg[16];
    int ro_ansi_bg[8];
    int ro_csi_str;
    int ro_semi_str;
    int ro_H_str;
} Cg;

static void cg_grow_text(Cg *g, size_t need) {
    if (g->text_len + need <= g->text_cap) return;
    while (g->text_len + need > g->text_cap) {
        g->text_cap = g->text_cap ? g->text_cap * 2 : 8192;
    }
    g->text = (uint8_t *)realloc(g->text, g->text_cap);
}

static void emit_u8(Cg *g, uint8_t b) {
    cg_grow_text(g, 1);
    g->text[g->text_len++] = b;
}

static void emit_u32(Cg *g, uint32_t v) {
    cg_grow_text(g, 4);
    g->text[g->text_len++] = (uint8_t)(v & 0xFF);
    g->text[g->text_len++] = (uint8_t)((v >> 8) & 0xFF);
    g->text[g->text_len++] = (uint8_t)((v >> 16) & 0xFF);
    g->text[g->text_len++] = (uint8_t)((v >> 24) & 0xFF);
}

static void emit_u64(Cg *g, uint64_t v) {
    emit_u32(g, (uint32_t)(v & 0xFFFFFFFFULL));
    emit_u32(g, (uint32_t)(v >> 32));
}

static void add_reloc(Cg *g, size_t patch_off, size_t next_ip_off, RelocKind kind, int target) {
    if (g->reloc_count >= g->reloc_cap) {
        g->reloc_cap = g->reloc_cap ? g->reloc_cap * 2 : 256;
        g->relocs = (Reloc *)realloc(g->relocs, g->reloc_cap * sizeof(Reloc));
    }
    Reloc *r = &g->relocs[g->reloc_count++];
    r->patch_off = patch_off;
    r->next_ip_off = next_ip_off;
    r->kind = kind;
    r->target = target;
}

static int rodata_add_bytes(Cg *g, const void *data, size_t len, size_t align) {
    while (g->rodata_len % align != 0) {
        if (g->rodata_len + 1 > g->rodata_cap) {
            g->rodata_cap = g->rodata_cap ? g->rodata_cap * 2 : 2048;
            g->rodata = (uint8_t *)realloc(g->rodata, g->rodata_cap);
        }
        g->rodata[g->rodata_len++] = 0;
    }
    int off = (int)g->rodata_len;
    if (g->rodata_len + len > g->rodata_cap) {
        while (g->rodata_len + len > g->rodata_cap) {
            g->rodata_cap = g->rodata_cap ? g->rodata_cap * 2 : 2048;
        }
        g->rodata = (uint8_t *)realloc(g->rodata, g->rodata_cap);
    }
    memcpy(g->rodata + g->rodata_len, data, len);
    g->rodata_len += len;
    return off;
}

static int rodata_add_str(Cg *g, const char *s) {
    if (!s) s = "";
    size_t len = strlen(s) + 1;
    /* Deduplicate */
    for (size_t i = 0; i + len <= g->rodata_len; i++) {
        if (memcmp(g->rodata + i, s, len) == 0) return (int)i;
    }
    return rodata_add_bytes(g, s, len, 1);
}

/* Serializa recursivamente un TpType hacia .rodata (16 bytes por nodo: kind, low, high/cnt, elem/fields)
 * para que la rutina nativa RT_INIT_FROM_TYPE pueda inicializar arreglos y records anidados sin depender de la VM. */
static int rodata_add_type(Cg *g, const TpType *ty) {
    int32_t node[4] = {0, 0, 0, 0};
    if (!ty) return rodata_add_bytes(g, node, sizeof(node), 4);
    node[0] = (int32_t)ty->kind;
    node[1] = (int32_t)ty->low;
    if (ty->kind == TY_ARRAY) {
        node[2] = (int32_t)ty->high;
        node[3] = rodata_add_type(g, ty->elem_type);
        return rodata_add_bytes(g, node, sizeof(node), 4);
    }
    if (ty->kind == TY_RECORD) {
        int cnt = ty->field_count;
        int32_t foffs[64];
        for (int i = 0; i < cnt && i < 64; i++) {
            foffs[i] = rodata_add_type(g, ty->fields[i].type);
        }
        int arr_off = (cnt > 0) ? rodata_add_bytes(g, foffs, (size_t)cnt * sizeof(int32_t), 4) : 0;
        node[2] = (int32_t)cnt;
        node[3] = (int32_t)arr_off;
        return rodata_add_bytes(g, node, sizeof(node), 4);
    }
    return rodata_add_bytes(g, node, sizeof(node), 4);
}

/* ---------- Emisores de instrucciones x86-64 (ModR/M, REX, SIB) ---------- */

/* Emite prefijo REX (0x40..0x4F) solo si w=64 bits o si algun registro usa R8..R15 */
static void emit_rex(Cg *g, bool w, int reg, int idx, int rm) {
    uint8_t b = 0x40;
    if (w) b |= 0x08;
    if (reg & 8) b |= 0x04;
    if (idx & 8) b |= 0x02;
    if (rm & 8) b |= 0x01;
    if (b != 0x40) emit_u8(g, b);
}

static void emit_rex_force(Cg *g, bool w, int reg, int idx, int rm) {
    uint8_t b = 0x40;
    if (w) b |= 0x08;
    if (reg & 8) b |= 0x04;
    if (idx & 8) b |= 0x02;
    if (rm & 8) b |= 0x01;
    emit_u8(g, b);
}

/* Emite el byte ModR/M = [mod:2][reg:3][rm:3] para codificar modos de direccionamiento */
static void emit_modrm(Cg *g, int mod, int reg, int rm) {
    emit_u8(g, (uint8_t)(((mod & 3) << 6) | ((reg & 7) << 3) | (rm & 7)));
}

/* Emite operando de memoria [base + disp32] insertando SIB (0x24) cuando base es RSP/R12
 * y forzando disp32 cuando disp!=0 o cuando base es RBP/R13 (codificacion ModR/M exige disp) */
static void emit_mem_disp32(Cg *g, int reg, int base, int32_t disp) {
    int need_disp = (disp != 0 || (base & 7) == 5);
    int mod = need_disp ? 2 : 0;
    emit_modrm(g, mod, reg, base);
    if ((base & 7) == 4) emit_u8(g, 0x24); /* SIB for RSP / R12 */
    if (need_disp) emit_u32(g, (uint32_t)disp);
}

static void push_r(Cg *g, int r) {
    if (r & 8) emit_u8(g, 0x41);
    emit_u8(g, (uint8_t)(0x50 + (r & 7)));
}

static void pop_r(Cg *g, int r) {
    if (r & 8) emit_u8(g, 0x41);
    emit_u8(g, (uint8_t)(0x58 + (r & 7)));
}

static void ret_ins(Cg *g) { emit_u8(g, 0xC3); }
static void syscall_ins(Cg *g) { emit_u8(g, 0x0F); emit_u8(g, 0x05); }
static void cqo_ins(Cg *g) { emit_u8(g, 0x48); emit_u8(g, 0x99); }

static void mov_rr(Cg *g, int dst, int src) {
    emit_rex(g, true, src, 0, dst);
    emit_u8(g, 0x89);
    emit_modrm(g, 3, src, dst);
}

static void mov32_rr(Cg *g, int dst, int src) {
    emit_rex(g, false, src, 0, dst);
    emit_u8(g, 0x89);
    emit_modrm(g, 3, src, dst);
}

static void mov_r_imm64(Cg *g, int dst, uint64_t imm) {
    if (imm <= 0x7FFFFFFFULL) {
        if (imm == 0) {
            emit_rex(g, false, dst, 0, dst);
            emit_u8(g, 0x31);
            emit_modrm(g, 3, dst, dst);
            return;
        }
        if (dst & 8) emit_u8(g, 0x41);
        emit_u8(g, (uint8_t)(0xB8 + (dst & 7)));
        emit_u32(g, (uint32_t)imm);
        return;
    }
    emit_rex(g, true, 0, 0, dst);
    emit_u8(g, (uint8_t)(0xB8 + (dst & 7)));
    emit_u64(g, imm);
}

static void mov_r_imm32s(Cg *g, int dst, int32_t imm) {
    if (imm >= 0) { mov_r_imm64(g, dst, (uint64_t)(uint32_t)imm); return; }
    emit_rex(g, true, 0, 0, dst);
    emit_u8(g, 0xC7);
    emit_modrm(g, 3, 0, dst);
    emit_u32(g, (uint32_t)imm);
}

static void mov_rm(Cg *g, int dst, int base, int32_t disp) {
    emit_rex(g, true, dst, 0, base);
    emit_u8(g, 0x8B);
    emit_mem_disp32(g, dst, base, disp);
}

static void mov32_rm(Cg *g, int dst, int base, int32_t disp) {
    emit_rex(g, false, dst, 0, base);
    emit_u8(g, 0x8B);
    emit_mem_disp32(g, dst, base, disp);
}

static void movsxd_rm(Cg *g, int dst, int base, int32_t disp) {
    emit_rex(g, true, dst, 0, base);
    emit_u8(g, 0x63);
    emit_mem_disp32(g, dst, base, disp);
}

static void mov_mr(Cg *g, int base, int32_t disp, int src) {
    emit_rex(g, true, src, 0, base);
    emit_u8(g, 0x89);
    emit_mem_disp32(g, src, base, disp);
}

static void mov_m_imm32(Cg *g, int base, int32_t disp, int32_t imm) {
    emit_rex(g, true, 0, 0, base);
    emit_u8(g, 0xC7);
    emit_mem_disp32(g, 0, base, disp);
    emit_u32(g, (uint32_t)imm);
}

static void movzx_r8_m(Cg *g, int dst, int base, int32_t disp) {
    emit_rex(g, true, dst, 0, base);
    emit_u8(g, 0x0F); emit_u8(g, 0xB6);
    emit_mem_disp32(g, dst, base, disp);
}

static void mov_m8_r(Cg *g, int base, int32_t disp, int src) {
    if (src >= 4 || base >= 8) emit_rex_force(g, false, src, 0, base);
    emit_u8(g, 0x88);
    emit_mem_disp32(g, src, base, disp);
}

static void mov_m8_imm(Cg *g, int base, int32_t disp, uint8_t imm) {
    emit_rex(g, false, 0, 0, base);
    emit_u8(g, 0xC6);
    emit_mem_disp32(g, 0, base, disp);
    emit_u8(g, imm);
}

static void lea_m(Cg *g, int dst, int base, int32_t disp) {
    emit_rex(g, true, dst, 0, base);
    emit_u8(g, 0x8D);
    emit_mem_disp32(g, dst, base, disp);
}

static void lea_rip(Cg *g, int dst, RelocKind kind, int target) {
    emit_rex(g, true, dst, 0, 0);
    emit_u8(g, 0x8D);
    emit_u8(g, (uint8_t)(((dst & 7) << 3) | 5));
    size_t p = g->text_len;
    emit_u32(g, 0);
    add_reloc(g, p, g->text_len, kind, target);
}

static void add_rr(Cg *g, int dst, int src) {
    emit_rex(g, true, src, 0, dst);
    emit_u8(g, 0x01);
    emit_modrm(g, 3, src, dst);
}

static void sub_rr(Cg *g, int dst, int src) {
    emit_rex(g, true, src, 0, dst);
    emit_u8(g, 0x29);
    emit_modrm(g, 3, src, dst);
}

static void add_ri(Cg *g, int dst, int32_t imm) {
    emit_rex(g, true, 0, 0, dst);
    emit_u8(g, 0x81);
    emit_modrm(g, 3, 0, dst);
    emit_u32(g, (uint32_t)imm);
}

static void sub_ri(Cg *g, int dst, int32_t imm) {
    emit_rex(g, true, 0, 0, dst);
    emit_u8(g, 0x81);
    emit_modrm(g, 3, 5, dst);
    emit_u32(g, (uint32_t)imm);
}

static void imul_rr(Cg *g, int dst, int src) {
    emit_rex(g, true, dst, 0, src);
    emit_u8(g, 0x0F); emit_u8(g, 0xAF);
    emit_modrm(g, 3, dst, src);
}

static void idiv_r(Cg *g, int divisor) {
    emit_rex(g, true, 0, 0, divisor);
    emit_u8(g, 0xF7);
    emit_modrm(g, 3, 7, divisor);
}

static void neg_r(Cg *g, int r) {
    emit_rex(g, true, 0, 0, r);
    emit_u8(g, 0xF7);
    emit_modrm(g, 3, 3, r);
}

static void not_r(Cg *g, int r) {
    emit_rex(g, true, 0, 0, r);
    emit_u8(g, 0xF7);
    emit_modrm(g, 3, 2, r);
}

static void and_rr(Cg *g, int dst, int src) {
    emit_rex(g, true, src, 0, dst);
    emit_u8(g, 0x21);
    emit_modrm(g, 3, src, dst);
}

static void and_ri(Cg *g, int dst, int32_t imm) {
    emit_rex(g, true, 0, 0, dst);
    emit_u8(g, 0x81);
    emit_modrm(g, 3, 4, dst);
    emit_u32(g, (uint32_t)imm);
}

static void or_rr(Cg *g, int dst, int src) {
    emit_rex(g, true, src, 0, dst);
    emit_u8(g, 0x09);
    emit_modrm(g, 3, src, dst);
}

static void xor_rr(Cg *g, int dst, int src) {
    emit_rex(g, true, src, 0, dst);
    emit_u8(g, 0x31);
    emit_modrm(g, 3, src, dst);
}

static void shl_cl(Cg *g, int dst) {
    emit_rex(g, true, 0, 0, dst);
    emit_u8(g, 0xD3);
    emit_modrm(g, 3, 4, dst);
}

static void sar_cl(Cg *g, int dst) {
    emit_rex(g, true, 0, 0, dst);
    emit_u8(g, 0xD3);
    emit_modrm(g, 3, 7, dst);
}

static void shl_imm8(Cg *g, int dst, uint8_t imm) {
    emit_rex(g, true, 0, 0, dst);
    emit_u8(g, 0xC1);
    emit_modrm(g, 3, 4, dst);
    emit_u8(g, imm);
}

static void cmp_rr(Cg *g, int a, int b) {
    emit_rex(g, true, b, 0, a);
    emit_u8(g, 0x39);
    emit_modrm(g, 3, b, a);
}

static void cmp_ri(Cg *g, int a, int32_t imm) {
    emit_rex(g, true, 0, 0, a);
    emit_u8(g, 0x81);
    emit_modrm(g, 3, 7, a);
    emit_u32(g, (uint32_t)imm);
}

static void cmp_m_imm32(Cg *g, int base, int32_t disp, int32_t imm) {
    emit_rex(g, true, 0, 0, base);
    emit_u8(g, 0x81);
    emit_mem_disp32(g, 7, base, disp);
    emit_u32(g, (uint32_t)imm);
}

static void test_rr(Cg *g, int a, int b) {
    emit_rex(g, true, b, 0, a);
    emit_u8(g, 0x85);
    emit_modrm(g, 3, b, a);
}

static void setcc_r64(Cg *g, int cc, int dst) {
    if (dst >= 4) emit_rex_force(g, false, 0, 0, dst);
    emit_u8(g, 0x0F);
    emit_u8(g, (uint8_t)(0x90 + cc));
    emit_modrm(g, 3, 0, dst);
    /* movzx dst, dst_low8 */
    emit_rex(g, true, dst, 0, dst);
    emit_u8(g, 0x0F);
    emit_u8(g, 0xB6);
    emit_modrm(g, 3, dst, dst);
}

/* Saltos y llamadas con desplazamiento relativo disp32 parched posteriormente */
static size_t jmp_placeholder(Cg *g) {
    emit_u8(g, 0xE9);
    size_t p = g->text_len;
    emit_u32(g, 0);
    return p;
}

static size_t jcc_placeholder(Cg *g, int cc) {
    emit_u8(g, 0x0F);
    emit_u8(g, (uint8_t)(0x80 + cc));
    size_t p = g->text_len;
    emit_u32(g, 0);
    return p;
}

/* Rellena un salto condicional/incondicional pendiente apuntando a la posicion actual text_len */
static void patch_here(Cg *g, size_t disp_off) {
    int32_t rel = (int32_t)((int64_t)g->text_len - (int64_t)(disp_off + 4));
    g->text[disp_off + 0] = (uint8_t)(rel & 0xFF);
    g->text[disp_off + 1] = (uint8_t)((rel >> 8) & 0xFF);
    g->text[disp_off + 2] = (uint8_t)((rel >> 16) & 0xFF);
    g->text[disp_off + 3] = (uint8_t)((rel >> 24) & 0xFF);
}

static void jmp_reloc(Cg *g, RelocKind kind, int target) {
    size_t p = jmp_placeholder(g);
    add_reloc(g, p, g->text_len, kind, target);
}

static void jcc_reloc(Cg *g, int cc, RelocKind kind, int target) {
    size_t p = jcc_placeholder(g, cc);
    add_reloc(g, p, g->text_len, kind, target);
}

static void call_rt(Cg *g, int rt_id) {
    emit_u8(g, 0xE8);
    size_t p = g->text_len;
    emit_u32(g, 0);
    add_reloc(g, p, g->text_len, RELOC_RT, rt_id);
}

static void call_ip(Cg *g, int ip) {
    emit_u8(g, 0xE8);
    size_t p = g->text_len;
    emit_u32(g, 0);
    add_reloc(g, p, g->text_len, RELOC_IP, ip);
}

static void call_iat(Cg *g, int iat_slot) {
    emit_u8(g, 0xFF);
    emit_u8(g, 0x15);
    size_t p = g->text_len;
    emit_u32(g, 0);
    add_reloc(g, p, g->text_len, RELOC_IAT, iat_slot);
}

/* SSE2 & x87 */
static void movq_xr(Cg *g, int xmm, int gp) {
    emit_u8(g, 0x66);
    emit_rex(g, true, xmm, 0, gp);
    emit_u8(g, 0x0F); emit_u8(g, 0x6E);
    emit_modrm(g, 3, xmm, gp);
}

static void movq_rx(Cg *g, int gp, int xmm) {
    emit_u8(g, 0x66);
    emit_rex(g, true, xmm, 0, gp);
    emit_u8(g, 0x0F); emit_u8(g, 0x7E);
    emit_modrm(g, 3, xmm, gp);
}

static void sse_sd(Cg *g, uint8_t op, int dst, int src) {
    emit_u8(g, 0xF2);
    emit_rex(g, false, dst, 0, src);
    emit_u8(g, 0x0F); emit_u8(g, op);
    emit_modrm(g, 3, dst, src);
}

static void cvtsi2sd(Cg *g, int xmm, int gp) {
    emit_u8(g, 0xF2);
    emit_rex(g, true, xmm, 0, gp);
    emit_u8(g, 0x0F); emit_u8(g, 0x2A);
    emit_modrm(g, 3, xmm, gp);
}

static void cvttsd2si(Cg *g, int gp, int xmm) {
    emit_u8(g, 0xF2);
    emit_rex(g, true, gp, 0, xmm);
    emit_u8(g, 0x0F); emit_u8(g, 0x2C);
    emit_modrm(g, 3, gp, xmm);
}

static void ucomisd(Cg *g, int x1, int x2) {
    emit_u8(g, 0x66);
    emit_rex(g, false, x1, 0, x2);
    emit_u8(g, 0x0F); emit_u8(g, 0x2E);
    emit_modrm(g, 3, x1, x2);
}

static void fld_m64(Cg *g, int base, int32_t disp) {
    emit_rex(g, false, 0, 0, base);
    emit_u8(g, 0xDD);
    emit_mem_disp32(g, 0, base, disp);
}

static void fstp_m64(Cg *g, int base, int32_t disp) {
    emit_rex(g, false, 0, 0, base);
    emit_u8(g, 0xDD);
    emit_mem_disp32(g, 3, base, disp);
}

/* ============================================================================
 *  Rutinas nativas de tiempo de ejecucion embebidas directamente en .text
 *  (llamadas al sistema por SO, manejo de heap/pila/structs, E/S y math)
 * ============================================================================ */

static void emit_runtime_os(Cg *g) {
    /* 1. RT_SYS_EXIT(rdi = code) */
    g->rt_off[RT_SYS_EXIT] = g->text_len;
    if (g->target == TP_TARGET_WIN_PE64) {
        mov_rr(g, REG_RCX, REG_RDI);
        and_ri(g, REG_RSP, -16);
        sub_ri(g, REG_RSP, 32);
        call_iat(g, IAT_EXIT_PROCESS);
        ret_ins(g);
    } else {
        mov_r_imm64(g, REG_RAX, g->target == TP_TARGET_MACOS_MACH64 ? 0x2000001ULL : 60ULL);
        syscall_ins(g);
        ret_ins(g);
    }

    /* 2. RT_SYS_WRITE(rdi = buf, rsi = len) */
    g->rt_off[RT_SYS_WRITE] = g->text_len;
    if (g->target == TP_TARGET_WIN_PE64) {
        push_r(g, REG_RBP);
        mov_rr(g, REG_RBP, REG_RSP);
        and_ri(g, REG_RSP, -16);
        sub_ri(g, REG_RSP, 48);
        mov_rm(g, REG_RCX, REG_R15, BSS_OFF_WIN_STDOUT);
        mov_rr(g, REG_RDX, REG_RDI);
        mov32_rr(g, REG_R8, REG_RSI);
        lea_m(g, REG_R9, REG_RSP, 36);
        mov_m_imm32(g, REG_RSP, 32, 0);
        call_iat(g, IAT_WRITE_FILE);
        mov_rr(g, REG_RSP, REG_RBP);
        pop_r(g, REG_RBP);
        ret_ins(g);
    } else {
        mov_rr(g, REG_RDX, REG_RSI);
        mov_rr(g, REG_RSI, REG_RDI);
        mov_r_imm64(g, REG_RDI, 1);
        mov_r_imm64(g, REG_RAX, g->target == TP_TARGET_MACOS_MACH64 ? 0x2000004ULL : 1ULL);
        syscall_ins(g);
        ret_ins(g);
    }

    /* 3. RT_SYS_READ_BYTE() -> rax = byte (0..255) or -1 */
    g->rt_off[RT_SYS_READ_BYTE] = g->text_len;
    if (g->target == TP_TARGET_WIN_PE64) {
        push_r(g, REG_RBP);
        mov_rr(g, REG_RBP, REG_RSP);
        and_ri(g, REG_RSP, -16);
        sub_ri(g, REG_RSP, 64);
        mov_m_imm32(g, REG_RSP, 40, 0);
        mov_rm(g, REG_RCX, REG_R15, BSS_OFF_WIN_STDIN);
        lea_m(g, REG_RDX, REG_RSP, 48);
        mov_r_imm64(g, REG_R8, 1);
        lea_m(g, REG_R9, REG_RSP, 40);
        mov_m_imm32(g, REG_RSP, 32, 0);
        call_iat(g, IAT_READ_FILE);
        test_rr(g, REG_RAX, REG_RAX);
        size_t j_eof1 = jcc_placeholder(g, CC_E);
        mov32_rm(g, REG_RAX, REG_RSP, 40);
        test_rr(g, REG_RAX, REG_RAX);
        size_t j_eof2 = jcc_placeholder(g, CC_E);
        movzx_r8_m(g, REG_RAX, REG_RSP, 48);
        size_t j_done = jmp_placeholder(g);
        patch_here(g, j_eof1);
        patch_here(g, j_eof2);
        mov_r_imm32s(g, REG_RAX, -1);
        patch_here(g, j_done);
        mov_rr(g, REG_RSP, REG_RBP);
        pop_r(g, REG_RBP);
        ret_ins(g);
    } else {
        sub_ri(g, REG_RSP, 16);
        mov_r_imm64(g, REG_RDI, 0);
        mov_rr(g, REG_RSI, REG_RSP);
        mov_r_imm64(g, REG_RDX, 1);
        mov_r_imm64(g, REG_RAX, g->target == TP_TARGET_MACOS_MACH64 ? 0x2000003ULL : 0ULL);
        syscall_ins(g);
        cmp_ri(g, REG_RAX, 1);
        size_t j_eof = jcc_placeholder(g, CC_NE);
        movzx_r8_m(g, REG_RAX, REG_RSP, 0);
        size_t j_done = jmp_placeholder(g);
        patch_here(g, j_eof);
        mov_r_imm32s(g, REG_RAX, -1);
        patch_here(g, j_done);
        add_ri(g, REG_RSP, 16);
        ret_ins(g);
    }

    /* 4. RT_SYS_SLEEP_MS(rdi = ms) */
    g->rt_off[RT_SYS_SLEEP_MS] = g->text_len;
    if (g->target == TP_TARGET_WIN_PE64) {
        push_r(g, REG_RBP);
        mov_rr(g, REG_RBP, REG_RSP);
        and_ri(g, REG_RSP, -16);
        sub_ri(g, REG_RSP, 32);
        mov_rr(g, REG_RCX, REG_RDI);
        call_iat(g, IAT_SLEEP);
        mov_rr(g, REG_RSP, REG_RBP);
        pop_r(g, REG_RBP);
        ret_ins(g);
    } else if (g->target == TP_TARGET_LINUX_ELF64) {
        sub_ri(g, REG_RSP, 16);
        mov_rr(g, REG_RAX, REG_RDI);
        cqo_ins(g);
        mov_r_imm64(g, REG_RCX, 1000);
        idiv_r(g, REG_RCX);
        mov_mr(g, REG_RSP, 0, REG_RAX); /* tv_sec */
        mov_r_imm64(g, REG_RAX, 1000000);
        imul_rr(g, REG_RDX, REG_RAX);
        mov_mr(g, REG_RSP, 8, REG_RDX); /* tv_nsec */
        mov_rr(g, REG_RDI, REG_RSP);
        mov_r_imm64(g, REG_RSI, 0);
        mov_r_imm64(g, REG_RAX, 35); /* sys_nanosleep */
        syscall_ins(g);
        add_ri(g, REG_RSP, 16);
        ret_ins(g);
    } else {
        /* macOS select(0, NULL, NULL, NULL, &timeval) */
        sub_ri(g, REG_RSP, 16);
        mov_rr(g, REG_RAX, REG_RDI);
        cqo_ins(g);
        mov_r_imm64(g, REG_RCX, 1000);
        idiv_r(g, REG_RCX);
        mov_mr(g, REG_RSP, 0, REG_RAX);
        mov_r_imm64(g, REG_RAX, 1000);
        imul_rr(g, REG_RDX, REG_RAX);
        mov_mr(g, REG_RSP, 8, REG_RDX);
        mov_r_imm64(g, REG_RDI, 0);
        mov_r_imm64(g, REG_RSI, 0);
        mov_r_imm64(g, REG_RDX, 0);
        mov_r_imm64(g, REG_R10, 0);
        mov_rr(g, REG_R8, REG_RSP);
        mov_r_imm64(g, REG_RAX, 0x200005D);
        syscall_ins(g);
        add_ri(g, REG_RSP, 16);
        ret_ins(g);
    }

    /* 5. RT_SYS_TICK_MS() -> rax */
    g->rt_off[RT_SYS_TICK_MS] = g->text_len;
    if (g->target == TP_TARGET_WIN_PE64) {
        push_r(g, REG_RBP);
        mov_rr(g, REG_RBP, REG_RSP);
        and_ri(g, REG_RSP, -16);
        sub_ri(g, REG_RSP, 32);
        call_iat(g, IAT_GET_TICK_COUNT64);
        mov_rr(g, REG_RSP, REG_RBP);
        pop_r(g, REG_RBP);
        ret_ins(g);
    } else if (g->target == TP_TARGET_LINUX_ELF64) {
        sub_ri(g, REG_RSP, 16);
        mov_r_imm64(g, REG_RDI, 1); /* CLOCK_MONOTONIC */
        mov_rr(g, REG_RSI, REG_RSP);
        mov_r_imm64(g, REG_RAX, 228); /* clock_gettime */
        syscall_ins(g);
        mov_rm(g, REG_RAX, REG_RSP, 0);
        mov_r_imm64(g, REG_RCX, 1000);
        imul_rr(g, REG_RAX, REG_RCX);
        mov_rm(g, REG_RDX, REG_RSP, 8);
        push_r(g, REG_RAX);
        mov_rr(g, REG_RAX, REG_RDX);
        cqo_ins(g);
        mov_r_imm64(g, REG_RCX, 1000000);
        idiv_r(g, REG_RCX);
        pop_r(g, REG_RCX);
        add_rr(g, REG_RAX, REG_RCX);
        add_ri(g, REG_RSP, 16);
        ret_ins(g);
    } else {
        sub_ri(g, REG_RSP, 16);
        mov_rr(g, REG_RDI, REG_RSP);
        mov_r_imm64(g, REG_RSI, 0);
        mov_r_imm64(g, REG_RAX, 0x2000074); /* gettimeofday */
        syscall_ins(g);
        mov_rm(g, REG_RAX, REG_RSP, 0);
        mov_r_imm64(g, REG_RCX, 1000);
        imul_rr(g, REG_RAX, REG_RCX);
        add_ri(g, REG_RSP, 16);
        ret_ins(g);
    }
}

static void emit_runtime_core(Cg *g) {
    /* RT_ALLOC(rdi = size) -> rax */
    g->rt_off[RT_ALLOC] = g->text_len;
    add_ri(g, REG_RDI, 15);
    and_ri(g, REG_RDI, -16);
    mov_rm(g, REG_RAX, REG_R15, BSS_OFF_HEAP_PTR);
    mov_rr(g, REG_RCX, REG_RAX);
    add_rr(g, REG_RCX, REG_RDI);
    mov_mr(g, REG_R15, BSS_OFF_HEAP_PTR, REG_RCX);
    ret_ins(g);

    /* RT_STRLEN(rdi = s) -> rax */
    g->rt_off[RT_STRLEN] = g->text_len;
    mov_r_imm64(g, REG_RAX, 0);
    test_rr(g, REG_RDI, REG_RDI);
    size_t j_null = jcc_placeholder(g, CC_E);
    size_t loop_len = g->text_len;
    movzx_r8_m(g, REG_RCX, REG_RDI, 0);
    test_rr(g, REG_RCX, REG_RCX);
    size_t j_end = jcc_placeholder(g, CC_E);
    add_ri(g, REG_RDI, 1);
    add_ri(g, REG_RAX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)loop_len);
    patch_here(g, j_null);
    patch_here(g, j_end);
    ret_ins(g);

    /* RT_STRDUP(rdi = s) -> rax */
    g->rt_off[RT_STRDUP] = g->text_len;
    push_r(g, REG_RBX);
    push_r(g, REG_RDI);
    call_rt(g, RT_STRLEN);
    mov_rr(g, REG_RBX, REG_RAX);
    lea_m(g, REG_RDI, REG_RAX, 1);
    call_rt(g, RT_ALLOC);
    pop_r(g, REG_RSI); /* src */
    mov_rr(g, REG_RDX, REG_RAX); /* save dst */
    test_rr(g, REG_RSI, REG_RSI);
    size_t j_empty = jcc_placeholder(g, CC_E);
    mov_r_imm64(g, REG_RCX, 0);
    size_t cp_loop = g->text_len;
    cmp_rr(g, REG_RCX, REG_RBX);
    size_t j_cp_done = jcc_placeholder(g, CC_GE);
    push_r(g, REG_RDI);
    mov_rr(g, REG_RDI, REG_RSI); add_rr(g, REG_RDI, REG_RCX);
    movzx_r8_m(g, REG_R8, REG_RDI, 0);
    mov_rr(g, REG_RDI, REG_RDX); add_rr(g, REG_RDI, REG_RCX);
    mov_m8_r(g, REG_RDI, 0, REG_R8);
    pop_r(g, REG_RDI);
    add_ri(g, REG_RCX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)cp_loop);
    patch_here(g, j_cp_done);
    patch_here(g, j_empty);
    mov_rr(g, REG_RDI, REG_RDX); add_rr(g, REG_RDI, REG_RBX);
    mov_m8_imm(g, REG_RDI, 0, 0);
    mov_rr(g, REG_RAX, REG_RDX);
    pop_r(g, REG_RBX);
    ret_ins(g);

    /* RT_READ_REF(rsi = slot_ptr) -> rax=kind, rdx=payload */
    g->rt_off[RT_READ_REF] = g->text_len;
    size_t rr_loop = g->text_len;
    mov_rm(g, REG_RAX, REG_RSI, 0);
    mov_rm(g, REG_RDX, REG_RSI, 8);
    cmp_ri(g, REG_RAX, VAL_REF);
    size_t j_not_ref = jcc_placeholder(g, CC_NE);
    mov_rr(g, REG_RSI, REG_RDX);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)rr_loop);
    patch_here(g, j_not_ref);
    cmp_ri(g, REG_RAX, 7); /* VAL_CHAR_REF */
    size_t j_not_ch = jcc_placeholder(g, CC_NE);
    /* pair = rdx -> [0]=str_slot_ptr, [8]=idx1 */
    push_r(g, REG_RBX);
    mov_rm(g, REG_RSI, REG_RDX, 0);
    mov_rm(g, REG_RBX, REG_RDX, 8); /* idx1 */
    call_rt(g, RT_READ_REF); /* rdx = str ptr */
    mov_rr(g, REG_RDI, REG_RDX);
    push_r(g, REG_RDX);
    call_rt(g, RT_STRLEN); /* rax = len */
    pop_r(g, REG_RDX);
    cmp_ri(g, REG_RBX, 0);
    size_t j_idx_nz = jcc_placeholder(g, CC_NE);
    mov_rr(g, REG_RDX, REG_RAX); /* s[0] = len */
    mov_r_imm64(g, REG_RAX, VAL_CHAR);
    pop_r(g, REG_RBX);
    ret_ins(g);
    patch_here(g, j_idx_nz);
    cmp_ri(g, REG_RBX, 1);
    size_t j_oob1 = jcc_placeholder(g, CC_L);
    cmp_rr(g, REG_RBX, REG_RAX);
    size_t j_oob2 = jcc_placeholder(g, CC_G);
    add_rr(g, REG_RDX, REG_RBX);
    movzx_r8_m(g, REG_RDX, REG_RDX, -1);
    mov_r_imm64(g, REG_RAX, VAL_CHAR);
    pop_r(g, REG_RBX);
    ret_ins(g);
    patch_here(g, j_oob1);
    patch_here(g, j_oob2);
    mov_r_imm64(g, REG_RAX, VAL_CHAR);
    mov_r_imm64(g, REG_RDX, 0);
    pop_r(g, REG_RBX);
    patch_here(g, j_not_ch);
    ret_ins(g);

    /* RT_POP_VAL() -> rax=kind, rdx=payload */
    g->rt_off[RT_POP_VAL] = g->text_len;
    sub_ri(g, REG_R13, 16);
    mov_rr(g, REG_RSI, REG_R13);
    jmp_reloc(g, RELOC_RT, RT_READ_REF);

    /* RT_POP_REF() -> rax=kind (6 or 7), rdx=payload */
    g->rt_off[RT_POP_REF] = g->text_len;
    sub_ri(g, REG_R13, 16);
    mov_rm(g, REG_RAX, REG_R13, 0);
    mov_rm(g, REG_RDX, REG_R13, 8);
    ret_ins(g);

    /* RT_PUSH_VAL(rax=kind, rdx=payload) */
    g->rt_off[RT_PUSH_VAL] = g->text_len;
    mov_mr(g, REG_R13, 0, REG_RAX);
    mov_mr(g, REG_R13, 8, REG_RDX);
    add_ri(g, REG_R13, 16);
    ret_ins(g);

    /* RT_CLONE_STRUCT(rsi = struct_ptr) -> rax = new struct_ptr */
    g->rt_off[RT_CLONE_STRUCT] = g->text_len;
    push_r(g, REG_RBX);
    push_r(g, REG_RBP);
    push_r(g, REG_RSI); /* src */
    mov_rm(g, REG_RBX, REG_RSI, 8); /* count */
    mov_rr(g, REG_RDI, REG_RBX);
    add_ri(g, REG_RDI, 1);
    shl_imm8(g, REG_RDI, 4);
    call_rt(g, RT_ALLOC); /* rax = dst */
    pop_r(g, REG_RSI);
    mov_rr(g, REG_RBP, REG_RAX); /* rbp = dst */
    mov_rm(g, REG_RCX, REG_RSI, 0);
    mov_mr(g, REG_RBP, 0, REG_RCX); /* is_array */
    mov_mr(g, REG_RBP, 8, REG_RBX); /* count */
    mov_r_imm64(g, REG_RCX, 0);
    size_t cl_loop = g->text_len;
    cmp_rr(g, REG_RCX, REG_RBX);
    size_t cl_done = jcc_placeholder(g, CC_GE);
    mov_rr(g, REG_R8, REG_RCX); add_ri(g, REG_R8, 1); shl_imm8(g, REG_R8, 4);
    mov_rr(g, REG_R9, REG_RSI); add_rr(g, REG_R9, REG_R8);
    mov_rm(g, REG_RAX, REG_R9, 0);
    mov_rm(g, REG_RDX, REG_R9, 8);
    cmp_ri(g, REG_RAX, VAL_STRUCT);
    size_t not_st = jcc_placeholder(g, CC_NE);
    push_r(g, REG_RSI); push_r(g, REG_RCX);
    mov_rr(g, REG_RSI, REG_RDX);
    call_rt(g, RT_CLONE_STRUCT);
    mov_rr(g, REG_RDX, REG_RAX);
    mov_r_imm64(g, REG_RAX, VAL_STRUCT);
    pop_r(g, REG_RCX); pop_r(g, REG_RSI);
    patch_here(g, not_st);
    mov_rr(g, REG_R8, REG_RCX); add_ri(g, REG_R8, 1); shl_imm8(g, REG_R8, 4);
    mov_rr(g, REG_R9, REG_RBP); add_rr(g, REG_R9, REG_R8);
    mov_mr(g, REG_R9, 0, REG_RAX);
    mov_mr(g, REG_R9, 8, REG_RDX);
    add_ri(g, REG_RCX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)cl_loop);
    patch_here(g, cl_done);
    mov_rr(g, REG_RAX, REG_RBP);
    pop_r(g, REG_RBP);
    pop_r(g, REG_RBX);
    ret_ins(g);

    /* RT_WRITE_REF(rdi = ref_kind, rsi = ref_payload, rax = val_kind, rdx = val_payload) */
    g->rt_off[RT_WRITE_REF] = g->text_len;
    cmp_ri(g, REG_RDI, 7); /* VAL_CHAR_REF */
    size_t j_wr_normal = jcc_placeholder(g, CC_NE);
    /* CHAR_REF: rsi = { str_slot, idx1 } */
    push_r(g, REG_RBX);
    push_r(g, REG_RBP);
    /* get char in rbx */
    cmp_ri(g, REG_RAX, VAL_STR);
    size_t j_not_s = jcc_placeholder(g, CC_NE);
    movzx_r8_m(g, REG_RBX, REG_RDX, 0);
    size_t j_got_ch = jmp_placeholder(g);
    patch_here(g, j_not_s);
    mov_rr(g, REG_RBX, REG_RDX);
    patch_here(g, j_got_ch);
    /* resolve str_slot */
    mov_rm(g, REG_R8, REG_RSI, 0); /* str_slot */
    size_t j_res_s = g->text_len;
    cmp_m_imm32(g, REG_R8, 0, VAL_REF);
    size_t j_res_done = jcc_placeholder(g, CC_NE);
    mov_rm(g, REG_R8, REG_R8, 8);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)j_res_s);
    patch_here(g, j_res_done);
    mov_rm(g, REG_R9, REG_RSI, 8); /* idx1 */
    cmp_ri(g, REG_R9, 1);
    size_t j_ch_skip = jcc_placeholder(g, CC_L);
    push_r(g, REG_R8);
    push_r(g, REG_R9);
    mov_rm(g, REG_RDI, REG_R8, 8); /* old str */
    push_r(g, REG_RDI);
    call_rt(g, RT_STRLEN); /* rax = old_len */
    pop_r(g, REG_RSI); /* old str */
    pop_r(g, REG_R9);  /* idx1 */
    mov_rr(g, REG_RBP, REG_RAX); /* old_len */
    mov_rr(g, REG_RCX, REG_RAX); /* new_len = max(old_len, idx1) */
    cmp_rr(g, REG_RCX, REG_R9);
    size_t j_keep_len = jcc_placeholder(g, CC_GE);
    mov_rr(g, REG_RCX, REG_R9);
    patch_here(g, j_keep_len);
    push_r(g, REG_RSI); push_r(g, REG_R9); push_r(g, REG_RCX);
    lea_m(g, REG_RDI, REG_RCX, 1);
    call_rt(g, RT_ALLOC); /* rax = new buf */
    pop_r(g, REG_RCX); pop_r(g, REG_R9); pop_r(g, REG_RSI);
    /* fill spaces */
    mov_r_imm64(g, REG_R10, 0);
    size_t sp_fill = g->text_len;
    cmp_rr(g, REG_R10, REG_RCX);
    size_t sp_done = jcc_placeholder(g, CC_GE);
    mov_rr(g, REG_R11, REG_RAX); add_rr(g, REG_R11, REG_R10);
    mov_m8_imm(g, REG_R11, 0, ' ');
    add_ri(g, REG_R10, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)sp_fill);
    patch_here(g, sp_done);
    /* copy old_len bytes */
    test_rr(g, REG_RSI, REG_RSI);
    size_t no_old = jcc_placeholder(g, CC_E);
    mov_r_imm64(g, REG_R10, 0);
    size_t cp_old = g->text_len;
    cmp_rr(g, REG_R10, REG_RBP);
    size_t cp_old_done = jcc_placeholder(g, CC_GE);
    mov_rr(g, REG_R11, REG_RSI); add_rr(g, REG_R11, REG_R10);
    movzx_r8_m(g, REG_RDX, REG_R11, 0);
    mov_rr(g, REG_R11, REG_RAX); add_rr(g, REG_R11, REG_R10);
    mov_m8_r(g, REG_R11, 0, REG_RDX);
    add_ri(g, REG_R10, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)cp_old);
    patch_here(g, cp_old_done);
    patch_here(g, no_old);
    /* set new char + NUL */
    mov_rr(g, REG_R11, REG_RAX); add_rr(g, REG_R11, REG_R9);
    mov_m8_r(g, REG_R11, -1, REG_RBX);
    mov_rr(g, REG_R11, REG_RAX); add_rr(g, REG_R11, REG_RCX);
    mov_m8_imm(g, REG_R11, 0, 0);
    pop_r(g, REG_R8);
    mov_m_imm32(g, REG_R8, 0, VAL_STR);
    mov_mr(g, REG_R8, 8, REG_RAX);
    size_t j_ch_end = jmp_placeholder(g);
    patch_here(g, j_ch_skip);
    pop_r(g, REG_R8);
    patch_here(g, j_ch_end);
    pop_r(g, REG_RBP);
    pop_r(g, REG_RBX);
    ret_ins(g);

    patch_here(g, j_wr_normal);
    size_t wr_res = g->text_len;
    cmp_m_imm32(g, REG_RSI, 0, VAL_REF);
    size_t wr_res_done = jcc_placeholder(g, CC_NE);
    mov_rm(g, REG_RSI, REG_RSI, 8);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)wr_res);
    patch_here(g, wr_res_done);
    cmp_ri(g, REG_RAX, VAL_STRUCT);
    size_t wr_no_clone = jcc_placeholder(g, CC_NE);
    push_r(g, REG_RSI);
    mov_rr(g, REG_RSI, REG_RDX);
    call_rt(g, RT_CLONE_STRUCT);
    mov_rr(g, REG_RDX, REG_RAX);
    mov_r_imm64(g, REG_RAX, VAL_STRUCT);
    pop_r(g, REG_RSI);
    patch_here(g, wr_no_clone);
    mov_mr(g, REG_RSI, 0, REG_RAX);
    mov_mr(g, REG_RSI, 8, REG_RDX);
    ret_ins(g);

    /* RT_INIT_TYPE(rdi = rodata_desc_ptr) -> rax=kind, rdx=payload */
    g->rt_off[RT_INIT_TYPE] = g->text_len;
    movsxd_rm(g, REG_RAX, REG_RDI, 0); /* kind */
    movsxd_rm(g, REG_RCX, REG_RDI, 4); /* low */
    movsxd_rm(g, REG_R8, REG_RDI, 8);  /* high or field_count */
    movsxd_rm(g, REG_R9, REG_RDI, 12); /* sub_off */
    cmp_ri(g, REG_RAX, TY_REAL);
    size_t j_nr = jcc_placeholder(g, CC_NE);
    mov_r_imm64(g, REG_RAX, VAL_REAL); mov_r_imm64(g, REG_RDX, 0); ret_ins(g);
    patch_here(g, j_nr);
    cmp_ri(g, REG_RAX, TY_BOOLEAN);
    size_t j_nb = jcc_placeholder(g, CC_NE);
    mov_r_imm64(g, REG_RAX, VAL_BOOL); mov_r_imm64(g, REG_RDX, 0); ret_ins(g);
    patch_here(g, j_nb);
    cmp_ri(g, REG_RAX, TY_CHAR);
    size_t j_nc = jcc_placeholder(g, CC_NE);
    mov_r_imm64(g, REG_RAX, VAL_CHAR); mov_r_imm64(g, REG_RDX, 0); ret_ins(g);
    patch_here(g, j_nc);
    cmp_ri(g, REG_RAX, TY_STRING);
    size_t j_ns = jcc_placeholder(g, CC_NE);
    mov_r_imm64(g, REG_RAX, VAL_STR);
    lea_rip(g, REG_RDX, RELOC_RODATA, g->ro_empty_str);
    ret_ins(g);
    patch_here(g, j_ns);
    cmp_ri(g, REG_RAX, TY_ARRAY);
    size_t j_na = jcc_placeholder(g, CC_NE);
    /* TY_ARRAY */
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    sub_rr(g, REG_R8, REG_RCX); add_ri(g, REG_R8, 1); /* cnt */
    cmp_ri(g, REG_R8, 0);
    size_t j_apos = jcc_placeholder(g, CC_GE);
    mov_r_imm64(g, REG_R8, 0);
    patch_here(g, j_apos);
    mov_rr(g, REG_RBX, REG_R8); /* cnt */
    push_r(g, REG_R9); /* elem_off */
    lea_m(g, REG_RDI, REG_RBX, 1); shl_imm8(g, REG_RDI, 4);
    call_rt(g, RT_ALLOC);
    mov_rr(g, REG_RBP, REG_RAX); /* struct_ptr */
    mov_m_imm32(g, REG_RBP, 0, 1); /* is_array = 1 */
    mov_mr(g, REG_RBP, 8, REG_RBX);
    pop_r(g, REG_R9); /* elem_off */
    lea_rip(g, REG_RSI, RELOC_RODATA, 0);
    add_rr(g, REG_R9, REG_RSI); /* elem desc ptr */
    mov_r_imm64(g, REG_RCX, 0);
    size_t ia_loop = g->text_len;
    cmp_rr(g, REG_RCX, REG_RBX);
    size_t ia_done = jcc_placeholder(g, CC_GE);
    push_r(g, REG_RCX); push_r(g, REG_R9);
    mov_rr(g, REG_RDI, REG_R9);
    call_rt(g, RT_INIT_TYPE);
    pop_r(g, REG_R9); pop_r(g, REG_RCX);
    mov_rr(g, REG_R10, REG_RCX); add_ri(g, REG_R10, 1); shl_imm8(g, REG_R10, 4);
    add_rr(g, REG_R10, REG_RBP);
    mov_mr(g, REG_R10, 0, REG_RAX);
    mov_mr(g, REG_R10, 8, REG_RDX);
    add_ri(g, REG_RCX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)ia_loop);
    patch_here(g, ia_done);
    mov_r_imm64(g, REG_RAX, VAL_STRUCT);
    mov_rr(g, REG_RDX, REG_RBP);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX);
    ret_ins(g);
    patch_here(g, j_na);

    cmp_ri(g, REG_RAX, TY_RECORD);
    size_t j_nrec = jcc_placeholder(g, CC_NE);
    /* TY_RECORD: r8 = field_count, r9 = foffs rodata offset */
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    mov_rr(g, REG_RBX, REG_R8);
    push_r(g, REG_R9);
    lea_m(g, REG_RDI, REG_RBX, 1); shl_imm8(g, REG_RDI, 4);
    call_rt(g, RT_ALLOC);
    mov_rr(g, REG_RBP, REG_RAX);
    mov_m_imm32(g, REG_RBP, 0, 0); /* is_array = 0 */
    mov_mr(g, REG_RBP, 8, REG_RBX);
    pop_r(g, REG_R9);
    lea_rip(g, REG_RSI, RELOC_RODATA, 0);
    add_rr(g, REG_R9, REG_RSI); /* int32_t foffs[] */
    mov_r_imm64(g, REG_RCX, 0);
    size_t ir_loop = g->text_len;
    cmp_rr(g, REG_RCX, REG_RBX);
    size_t ir_done = jcc_placeholder(g, CC_GE);
    push_r(g, REG_RCX); push_r(g, REG_R9);
    mov_rr(g, REG_R10, REG_RCX); shl_imm8(g, REG_R10, 2);
    add_rr(g, REG_R10, REG_R9);
    movsxd_rm(g, REG_RDI, REG_R10, 0);
    lea_rip(g, REG_RSI, RELOC_RODATA, 0);
    add_rr(g, REG_RDI, REG_RSI);
    call_rt(g, RT_INIT_TYPE);
    pop_r(g, REG_R9); pop_r(g, REG_RCX);
    mov_rr(g, REG_R10, REG_RCX); add_ri(g, REG_R10, 1); shl_imm8(g, REG_R10, 4);
    add_rr(g, REG_R10, REG_RBP);
    mov_mr(g, REG_R10, 0, REG_RAX);
    mov_mr(g, REG_R10, 8, REG_RDX);
    add_ri(g, REG_RCX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)ir_loop);
    patch_here(g, ir_done);
    mov_r_imm64(g, REG_RAX, VAL_STRUCT);
    mov_rr(g, REG_RDX, REG_RBP);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX);
    ret_ins(g);
    patch_here(g, j_nrec);

    /* default int/enum/subrange */
    mov_r_imm64(g, REG_RAX, VAL_INT);
    mov_rr(g, REG_RDX, REG_RCX);
    ret_ins(g);
}

static void emit_runtime_conv_io(Cg *g) {
    /* RT_TO_INT(rax=kind, rdx=payload) -> rax */
    g->rt_off[RT_TO_INT] = g->text_len;
    cmp_ri(g, REG_RAX, VAL_REAL);
    size_t j_nr = jcc_placeholder(g, CC_NE);
    movq_xr(g, 0, REG_RDX);
    cvttsd2si(g, REG_RAX, 0);
    ret_ins(g);
    patch_here(g, j_nr);
    mov_rr(g, REG_RAX, REG_RDX);
    ret_ins(g);

    /* RT_TO_DOUBLE(rax=kind, rdx=payload) -> xmm0 */
    g->rt_off[RT_TO_DOUBLE] = g->text_len;
    cmp_ri(g, REG_RAX, VAL_REAL);
    size_t j_nd = jcc_placeholder(g, CC_NE);
    movq_xr(g, 0, REG_RDX);
    ret_ins(g);
    patch_here(g, j_nd);
    cvtsi2sd(g, 0, REG_RDX);
    ret_ins(g);

    /* RT_WRITE_STR_Z(rdi = str) */
    g->rt_off[RT_WRITE_STR_Z] = g->text_len;
    push_r(g, REG_RDI);
    call_rt(g, RT_STRLEN);
    pop_r(g, REG_RDI);
    mov_rr(g, REG_RSI, REG_RAX);
    jmp_reloc(g, RELOC_RT, RT_SYS_WRITE);

    /* RT_TO_CSTR(rax=kind, rdx=payload, rdi=buf512) -> rax = buf512 */
    g->rt_off[RT_TO_CSTR] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP); push_r(g, REG_RDI);
    cmp_ri(g, REG_RAX, VAL_STR);
    size_t j_c_ns = jcc_placeholder(g, CC_NE);
    mov_rr(g, REG_RSI, REG_RDX);
    mov_r_imm64(g, REG_RCX, 0);
    size_t cs_cp = g->text_len;
    mov_rr(g, REG_R8, REG_RSI); add_rr(g, REG_R8, REG_RCX);
    movzx_r8_m(g, REG_R9, REG_R8, 0);
    mov_rr(g, REG_R8, REG_RDI); add_rr(g, REG_R8, REG_RCX);
    mov_m8_r(g, REG_R8, 0, REG_R9);
    test_rr(g, REG_R9, REG_R9);
    size_t cs_done = jcc_placeholder(g, CC_E);
    add_ri(g, REG_RCX, 1);
    cmp_ri(g, REG_RCX, 500);
    jcc_reloc(g, CC_L, RELOC_TEXT_OFF, (int)cs_cp);
    mov_m8_imm(g, REG_R8, 1, 0);
    patch_here(g, cs_done);
    pop_r(g, REG_RAX); pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, j_c_ns);

    cmp_ri(g, REG_RAX, VAL_CHAR);
    size_t j_c_nc = jcc_placeholder(g, CC_NE);
    mov_m8_r(g, REG_RDI, 0, REG_RDX);
    mov_m8_imm(g, REG_RDI, 1, 0);
    pop_r(g, REG_RAX); pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, j_c_nc);

    cmp_ri(g, REG_RAX, VAL_BOOL);
    size_t j_c_nb = jcc_placeholder(g, CC_NE);
    test_rr(g, REG_RDX, REG_RDX);
    size_t j_bf = jcc_placeholder(g, CC_E);
    lea_rip(g, REG_RSI, RELOC_RODATA, g->ro_true_str);
    size_t j_bc = jmp_placeholder(g);
    patch_here(g, j_bf);
    lea_rip(g, REG_RSI, RELOC_RODATA, g->ro_false_str);
    patch_here(g, j_bc);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)cs_cp);
    patch_here(g, j_c_nb);

    /* Int (or Real fallback to rounded int if no prec) */
    cmp_ri(g, REG_RAX, VAL_REAL);
    size_t j_c_nreal = jcc_placeholder(g, CC_NE);
    /* Real -> integer + 4 decimals if non-integer */
    movq_xr(g, 0, REG_RDX);
    cvttsd2si(g, REG_RBX, 0); /* int part */
    /* store int part digits */
    mov_rr(g, REG_RAX, REG_RBX);
    size_t j_do_int_conv = jmp_placeholder(g);
    patch_here(g, j_c_nreal);
    mov_rr(g, REG_RAX, REG_RDX);
    patch_here(g, j_do_int_conv);

    /* Convert RAX signed int64 into RDI buf */
    mov_rr(g, REG_RBP, REG_RDI);
    mov_r_imm64(g, REG_RCX, 0); /* len */
    test_rr(g, REG_RAX, REG_RAX);
    size_t j_pos = jcc_placeholder(g, CC_GE);
    mov_m8_imm(g, REG_RBP, 0, '-');
    add_ri(g, REG_RBP, 1);
    neg_r(g, REG_RAX);
    patch_here(g, j_pos);
    /* build digits reversed in BSS_OFF_IO_BUF */
    lea_m(g, REG_RSI, REG_R15, BSS_OFF_IO_BUF);
    mov_r_imm64(g, REG_R8, 0);
    size_t dig_lp = g->text_len;
    cqo_ins(g);
    mov_r_imm64(g, REG_R9, 10);
    idiv_r(g, REG_R9);
    add_ri(g, REG_RDX, '0');
    mov_rr(g, REG_R10, REG_RSI); add_rr(g, REG_R10, REG_R8);
    mov_m8_r(g, REG_R10, 0, REG_RDX);
    add_ri(g, REG_R8, 1);
    test_rr(g, REG_RAX, REG_RAX);
    jcc_reloc(g, CC_NE, RELOC_TEXT_OFF, (int)dig_lp);
    /* reverse into RBP */
    mov_r_imm64(g, REG_RCX, 0);
    size_t rev_lp = g->text_len;
    sub_ri(g, REG_R8, 1);
    mov_rr(g, REG_R10, REG_RSI); add_rr(g, REG_R10, REG_R8);
    movzx_r8_m(g, REG_RDX, REG_R10, 0);
    mov_rr(g, REG_R10, REG_RBP); add_rr(g, REG_R10, REG_RCX);
    mov_m8_r(g, REG_R10, 0, REG_RDX);
    add_ri(g, REG_RCX, 1);
    cmp_ri(g, REG_R8, 0);
    jcc_reloc(g, CC_G, RELOC_TEXT_OFF, (int)rev_lp);
    mov_rr(g, REG_R10, REG_RBP); add_rr(g, REG_R10, REG_RCX);
    mov_m8_imm(g, REG_R10, 0, 0);
    pop_r(g, REG_RAX); pop_r(g, REG_RBP); pop_r(g, REG_RBX);
    ret_ins(g);

    /* Helper: emit_pad_spaces(rdi = needed_len, rsi = width) -> writes (width-needed) spaces */
    /* RT_WRITE_INT(rdi = int64, rsi = width) */
    g->rt_off[RT_WRITE_INT] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    mov_rr(g, REG_RBX, REG_RSI); /* width */
    mov_r_imm64(g, REG_RAX, VAL_INT);
    mov_rr(g, REG_RDX, REG_RDI);
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
    call_rt(g, RT_TO_CSTR);
    mov_rr(g, REG_RBP, REG_RAX);
    mov_rr(g, REG_RDI, REG_RAX);
    call_rt(g, RT_STRLEN); /* rax = len */
    sub_rr(g, REG_RBX, REG_RAX); /* pad = width - len */
    size_t wi_pad = g->text_len;
    cmp_ri(g, REG_RBX, 0);
    size_t wi_done = jcc_placeholder(g, CC_LE);
    mov_m8_imm(g, REG_R15, BSS_OFF_IO_BUF, ' ');
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_IO_BUF);
    mov_r_imm64(g, REG_RSI, 1);
    call_rt(g, RT_SYS_WRITE);
    sub_ri(g, REG_RBX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)wi_pad);
    patch_here(g, wi_done);
    mov_rr(g, REG_RDI, REG_RBP);
    call_rt(g, RT_WRITE_STR_Z);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX);
    ret_ins(g);

    /* RT_WRITE_REAL(xmm0 = val, rdi = width, rsi = prec) */
    g->rt_off[RT_WRITE_REAL] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    push_r(g, REG_RDI); /* width */
    push_r(g, REG_RSI); /* prec (may be -1) */
    /* if prec < 0 use prec = 4 */
    cmp_ri(g, REG_RSI, 0);
    size_t wr_p_ok = jcc_placeholder(g, CC_GE);
    mov_r_imm64(g, REG_RSI, 4);
    patch_here(g, wr_p_ok);
    mov_rr(g, REG_RBX, REG_RSI); /* prec */
    /* Check negative */
    xor_rr(g, REG_R8, REG_R8); /* neg flag */
    mov_r_imm64(g, REG_RAX, 0);
    movq_xr(g, 1, REG_RAX);
    ucomisd(g, 0, 1);
    size_t wr_pos = jcc_placeholder(g, CC_AE);
    mov_r_imm64(g, REG_R8, 1);
    mov_r_imm64(g, REG_RAX, 0x8000000000000000ULL);
    movq_xr(g, 1, REG_RAX);
    movq_rx(g, REG_RCX, 0);
    xor_rr(g, REG_RCX, REG_RAX);
    movq_xr(g, 0, REG_RCX);
    patch_here(g, wr_pos);
    /* scale = 10^prec in RAX */
    mov_r_imm64(g, REG_RAX, 1);
    mov_rr(g, REG_RCX, REG_RBX);
    size_t p10 = g->text_len;
    cmp_ri(g, REG_RCX, 0);
    size_t p10_d = jcc_placeholder(g, CC_LE);
    mov_r_imm64(g, REG_R9, 10);
    imul_rr(g, REG_RAX, REG_R9);
    sub_ri(g, REG_RCX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)p10);
    patch_here(g, p10_d);
    mov_rr(g, REG_R9, REG_RAX); /* scale */
    /* scaled = round(xmm0 * scale) = (int64)(xmm0 * scale + 0.5) */
    cvtsi2sd(g, 1, REG_R9);
    sse_sd(g, 0x59, 0, 1); /* mulsd */
    mov_r_imm64(g, REG_RAX, 0x3FE0000000000000ULL); /* 0.5 */
    movq_xr(g, 2, REG_RAX);
    sse_sd(g, 0x58, 0, 2); /* addsd */
    cvttsd2si(g, REG_RAX, 0); /* total integer value */
    cqo_ins(g);
    idiv_r(g, REG_R9); /* rax = int_part, rdx = frac_part */
    push_r(g, REG_RDX); /* frac */
    push_r(g, REG_R8);  /* neg */
    /* Build string in BSS_OFF_TMP_STR */
    lea_m(g, REG_RBP, REG_R15, BSS_OFF_TMP_STR);
    pop_r(g, REG_R8);
    test_rr(g, REG_R8, REG_R8);
    size_t no_neg = jcc_placeholder(g, CC_E);
    mov_m8_imm(g, REG_RBP, 0, '-');
    add_ri(g, REG_RBP, 1);
    patch_here(g, no_neg);
    push_r(g, REG_RBP);
    mov_rr(g, REG_RDX, REG_RAX);
    mov_r_imm64(g, REG_RAX, VAL_INT);
    mov_rr(g, REG_RDI, REG_RBP);
    call_rt(g, RT_TO_CSTR);
    mov_rr(g, REG_RDI, REG_RAX);
    call_rt(g, RT_STRLEN);
    pop_r(g, REG_RBP);
    add_rr(g, REG_RBP, REG_RAX);
    pop_r(g, REG_RDX); /* frac */
    cmp_ri(g, REG_RBX, 0);
    size_t no_frac = jcc_placeholder(g, CC_LE);
    mov_m8_imm(g, REG_RBP, 0, '.');
    add_ri(g, REG_RBP, 1);
    /* Write prec digits of frac right-to-left */
    mov_rr(g, REG_RCX, REG_RBX);
    mov_rr(g, REG_RAX, REG_RDX);
    size_t fdig = g->text_len;
    sub_ri(g, REG_RCX, 1);
    cqo_ins(g);
    mov_r_imm64(g, REG_R9, 10);
    idiv_r(g, REG_R9);
    add_ri(g, REG_RDX, '0');
    mov_rr(g, REG_R10, REG_RBP); add_rr(g, REG_R10, REG_RCX);
    mov_m8_r(g, REG_R10, 0, REG_RDX);
    cmp_ri(g, REG_RCX, 0);
    jcc_reloc(g, CC_G, RELOC_TEXT_OFF, (int)fdig);
    add_rr(g, REG_RBP, REG_RBX);
    patch_here(g, no_frac);
    mov_m8_imm(g, REG_RBP, 0, 0);

    pop_r(g, REG_RSI); /* orig prec (unused now) */
    pop_r(g, REG_RBX); /* width */
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
    call_rt(g, RT_STRLEN);
    sub_rr(g, REG_RBX, REG_RAX);
    size_t wr_pad = g->text_len;
    cmp_ri(g, REG_RBX, 0);
    size_t wr_pad_d = jcc_placeholder(g, CC_LE);
    mov_m8_imm(g, REG_R15, BSS_OFF_IO_BUF, ' ');
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_IO_BUF);
    mov_r_imm64(g, REG_RSI, 1);
    call_rt(g, RT_SYS_WRITE);
    sub_ri(g, REG_RBX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)wr_pad);
    patch_here(g, wr_pad_d);
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
    call_rt(g, RT_WRITE_STR_Z);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX);
    ret_ins(g);

    /* RT_WRITE_FORMATTED(rax=kind, rdx=payload, rdi=width, rsi=prec) */
    g->rt_off[RT_WRITE_FORMATTED] = g->text_len;
    cmp_ri(g, REG_RAX, VAL_INT);
    size_t wf_ni = jcc_placeholder(g, CC_NE);
    mov_rr(g, REG_RSI, REG_RDI);
    mov_rr(g, REG_RDI, REG_RDX);
    jmp_reloc(g, RELOC_RT, RT_WRITE_INT);
    patch_here(g, wf_ni);
    cmp_ri(g, REG_RAX, VAL_REAL);
    size_t wf_nr = jcc_placeholder(g, CC_NE);
    movq_xr(g, 0, REG_RDX);
    jmp_reloc(g, RELOC_RT, RT_WRITE_REAL);
    patch_here(g, wf_nr);
    /* str / char / bool with optional width */
    push_r(g, REG_RBX);
    mov_rr(g, REG_RBX, REG_RDI); /* width */
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
    call_rt(g, RT_TO_CSTR);
    mov_rr(g, REG_RDI, REG_RAX);
    call_rt(g, RT_STRLEN);
    sub_rr(g, REG_RBX, REG_RAX);
    size_t ws_pad = g->text_len;
    cmp_ri(g, REG_RBX, 0);
    size_t ws_pad_d = jcc_placeholder(g, CC_LE);
    mov_m8_imm(g, REG_R15, BSS_OFF_IO_BUF, ' ');
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_IO_BUF);
    mov_r_imm64(g, REG_RSI, 1);
    call_rt(g, RT_SYS_WRITE);
    sub_ri(g, REG_RBX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)ws_pad);
    patch_here(g, ws_pad_d);
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
    call_rt(g, RT_WRITE_STR_Z);
    pop_r(g, REG_RBX);
    ret_ins(g);

    /* RT_READLN_LINE(rdi = buf512) -> rax = len */
    g->rt_off[RT_READLN_LINE] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    mov_rr(g, REG_RBP, REG_RDI);
    mov_r_imm64(g, REG_RBX, 0);
    size_t rl_lp = g->text_len;
    call_rt(g, RT_SYS_READ_BYTE);
    cmp_ri(g, REG_RAX, 0);
    size_t rl_eof = jcc_placeholder(g, CC_L);
    cmp_ri(g, REG_RAX, '\n');
    size_t rl_nl = jcc_placeholder(g, CC_E);
    cmp_ri(g, REG_RAX, '\r');
    jcc_reloc(g, CC_E, RELOC_TEXT_OFF, (int)rl_lp);
    cmp_ri(g, REG_RBX, 500);
    jcc_reloc(g, CC_GE, RELOC_TEXT_OFF, (int)rl_lp);
    mov_rr(g, REG_R8, REG_RBP); add_rr(g, REG_R8, REG_RBX);
    mov_m8_r(g, REG_R8, 0, REG_RAX);
    add_ri(g, REG_RBX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)rl_lp);
    patch_here(g, rl_eof);
    patch_here(g, rl_nl);
    mov_rr(g, REG_R8, REG_RBP); add_rr(g, REG_R8, REG_RBX);
    mov_m8_imm(g, REG_R8, 0, 0);
    mov_rr(g, REG_RAX, REG_RBX);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX);
    ret_ins(g);

    /* RT_STR_TO_INT(rdi = s, rsi = err_out_ptr_or_0) -> rax */
    g->rt_off[RT_STR_TO_INT] = g->text_len;
    mov_r_imm64(g, REG_RAX, 0);
    mov_r_imm64(g, REG_RCX, 1); /* sign */
    mov_r_imm64(g, REG_R8, 0);  /* digits seen */
    /* skip spaces */
    size_t sk = g->text_len;
    movzx_r8_m(g, REG_RDX, REG_RDI, 0);
    cmp_ri(g, REG_RDX, ' ');
    size_t sk_sp = jcc_placeholder(g, CC_E);
    cmp_ri(g, REG_RDX, '\t');
    size_t sk_done = jcc_placeholder(g, CC_NE);
    patch_here(g, sk_sp);
    add_ri(g, REG_RDI, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)sk);
    patch_here(g, sk_done);
    cmp_ri(g, REG_RDX, '-');
    size_t not_m = jcc_placeholder(g, CC_NE);
    mov_r_imm32s(g, REG_RCX, -1); add_ri(g, REG_RDI, 1);
    size_t sgn_d = jmp_placeholder(g);
    patch_here(g, not_m);
    cmp_ri(g, REG_RDX, '+');
    size_t not_p = jcc_placeholder(g, CC_NE);
    add_ri(g, REG_RDI, 1);
    patch_here(g, not_p);
    patch_here(g, sgn_d);
    size_t d_lp = g->text_len;
    movzx_r8_m(g, REG_RDX, REG_RDI, 0);
    cmp_ri(g, REG_RDX, '0');
    size_t d_end1 = jcc_placeholder(g, CC_L);
    cmp_ri(g, REG_RDX, '9');
    size_t d_end2 = jcc_placeholder(g, CC_G);
    mov_r_imm64(g, REG_R9, 10);
    imul_rr(g, REG_RAX, REG_R9);
    sub_ri(g, REG_RDX, '0');
    add_rr(g, REG_RAX, REG_RDX);
    mov_r_imm64(g, REG_R8, 1);
    add_ri(g, REG_RDI, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)d_lp);
    patch_here(g, d_end1);
    patch_here(g, d_end2);
    imul_rr(g, REG_RAX, REG_RCX);
    test_rr(g, REG_RSI, REG_RSI);
    size_t no_eo = jcc_placeholder(g, CC_E);
    /* error = 0 iff r8==1 && *rdi=='\0' */
    mov_r_imm64(g, REG_R9, 1);
    test_rr(g, REG_R8, REG_R8);
    size_t e_bad = jcc_placeholder(g, CC_E);
    movzx_r8_m(g, REG_RDX, REG_RDI, 0);
    test_rr(g, REG_RDX, REG_RDX);
    size_t e_bad2 = jcc_placeholder(g, CC_NE);
    mov_r_imm64(g, REG_R9, 0);
    patch_here(g, e_bad);
    patch_here(g, e_bad2);
    mov_mr(g, REG_RSI, 0, REG_R9);
    patch_here(g, no_eo);
    ret_ins(g);

    /* RT_STR_TO_REAL(rdi = s) -> xmm0 */
    g->rt_off[RT_STR_TO_REAL] = g->text_len;
    push_r(g, REG_RDI);
    mov_r_imm64(g, REG_RSI, 0);
    call_rt(g, RT_STR_TO_INT);
    cvtsi2sd(g, 0, REG_RAX);
    pop_r(g, REG_RDI);
    ret_ins(g);
}

static void emit_runtime_strings_math(Cg *g) {
    /* RT_STR_CONCAT(rdi = s1, rsi = s2) -> rax */
    g->rt_off[RT_STR_CONCAT] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    push_r(g, REG_RDI); push_r(g, REG_RSI);
    call_rt(g, RT_STRLEN); mov_rr(g, REG_RBX, REG_RAX);
    pop_r(g, REG_RDI); push_r(g, REG_RDI);
    call_rt(g, RT_STRLEN); mov_rr(g, REG_RBP, REG_RAX);
    lea_m(g, REG_RDI, REG_RBX, 1); add_rr(g, REG_RDI, REG_RBP);
    call_rt(g, RT_ALLOC); /* rax = out */
    pop_r(g, REG_RSI); /* s2 */
    pop_r(g, REG_RDI); /* s1 */
    /* copy s1 */
    mov_r_imm64(g, REG_RCX, 0);
    size_t c1 = g->text_len;
    cmp_rr(g, REG_RCX, REG_RBX);
    size_t c1d = jcc_placeholder(g, CC_GE);
    mov_rr(g, REG_R8, REG_RDI); add_rr(g, REG_R8, REG_RCX);
    movzx_r8_m(g, REG_RDX, REG_R8, 0);
    mov_rr(g, REG_R8, REG_RAX); add_rr(g, REG_R8, REG_RCX);
    mov_m8_r(g, REG_R8, 0, REG_RDX);
    add_ri(g, REG_RCX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)c1);
    patch_here(g, c1d);
    /* copy s2 */
    mov_r_imm64(g, REG_RCX, 0);
    size_t c2 = g->text_len;
    cmp_rr(g, REG_RCX, REG_RBP);
    size_t c2d = jcc_placeholder(g, CC_GE);
    mov_rr(g, REG_R8, REG_RSI); add_rr(g, REG_R8, REG_RCX);
    movzx_r8_m(g, REG_RDX, REG_R8, 0);
    mov_rr(g, REG_R8, REG_RAX); add_rr(g, REG_R8, REG_RBX); add_rr(g, REG_R8, REG_RCX);
    mov_m8_r(g, REG_R8, 0, REG_RDX);
    add_ri(g, REG_RCX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)c2);
    patch_here(g, c2d);
    mov_rr(g, REG_R8, REG_RAX); add_rr(g, REG_R8, REG_RBX); add_rr(g, REG_R8, REG_RBP);
    mov_m8_imm(g, REG_R8, 0, 0);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX);
    ret_ins(g);

    /* RT_STR_CMP(rdi = s1, rsi = s2) -> rax (-1, 0, 1) */
    g->rt_off[RT_STR_CMP] = g->text_len;
    size_t sc_lp = g->text_len;
    movzx_r8_m(g, REG_RAX, REG_RDI, 0);
    movzx_r8_m(g, REG_RDX, REG_RSI, 0);
    cmp_rr(g, REG_RAX, REG_RDX);
    size_t j_diff = jcc_placeholder(g, CC_NE);
    test_rr(g, REG_RAX, REG_RAX);
    size_t j_eq = jcc_placeholder(g, CC_E);
    add_ri(g, REG_RDI, 1); add_ri(g, REG_RSI, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)sc_lp);
    patch_here(g, j_eq);
    mov_r_imm64(g, REG_RAX, 0); ret_ins(g);
    patch_here(g, j_diff);
    size_t j_gt = jcc_placeholder(g, CC_G);
    mov_r_imm32s(g, REG_RAX, -1); ret_ins(g);
    patch_here(g, j_gt);
    mov_r_imm64(g, REG_RAX, 1); ret_ins(g);

    /* RT_STR_COPY(rdi = s, rsi = idx1, rdx = cnt) -> rax */
    g->rt_off[RT_STR_COPY] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    push_r(g, REG_RDI); push_r(g, REG_RSI); push_r(g, REG_RDX);
    call_rt(g, RT_STRLEN); /* rax = len */
    pop_r(g, REG_RDX); pop_r(g, REG_RSI); pop_r(g, REG_RDI);
    sub_ri(g, REG_RSI, 1);
    cmp_ri(g, REG_RSI, 0); size_t j_s0 = jcc_placeholder(g, CC_GE);
    mov_r_imm64(g, REG_RSI, 0);
    patch_here(g, j_s0);
    cmp_rr(g, REG_RSI, REG_RAX); size_t j_sl = jcc_placeholder(g, CC_LE);
    mov_rr(g, REG_RSI, REG_RAX);
    patch_here(g, j_sl);
    cmp_ri(g, REG_RDX, 0); size_t j_c0 = jcc_placeholder(g, CC_GE);
    mov_r_imm64(g, REG_RDX, 0);
    patch_here(g, j_c0);
    mov_rr(g, REG_RCX, REG_RAX); sub_rr(g, REG_RCX, REG_RSI); /* max cnt */
    cmp_rr(g, REG_RDX, REG_RCX); size_t j_cl = jcc_placeholder(g, CC_LE);
    mov_rr(g, REG_RDX, REG_RCX);
    patch_here(g, j_cl);
    mov_rr(g, REG_RBX, REG_RDI); add_rr(g, REG_RBX, REG_RSI); /* src start */
    mov_rr(g, REG_RBP, REG_RDX); /* cnt */
    lea_m(g, REG_RDI, REG_RBP, 1);
    call_rt(g, RT_ALLOC); /* rax = out */
    mov_r_imm64(g, REG_RCX, 0);
    size_t cp_lp = g->text_len;
    cmp_rr(g, REG_RCX, REG_RBP); size_t cp_d = jcc_placeholder(g, CC_GE);
    mov_rr(g, REG_R8, REG_RBX); add_rr(g, REG_R8, REG_RCX);
    movzx_r8_m(g, REG_RDX, REG_R8, 0);
    mov_rr(g, REG_R8, REG_RAX); add_rr(g, REG_R8, REG_RCX);
    mov_m8_r(g, REG_R8, 0, REG_RDX);
    add_ri(g, REG_RCX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)cp_lp);
    patch_here(g, cp_d);
    mov_rr(g, REG_R8, REG_RAX); add_rr(g, REG_R8, REG_RBP);
    mov_m8_imm(g, REG_R8, 0, 0);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX);
    ret_ins(g);

    /* RT_STR_POS(rdi = sub, rsi = s) -> rax = 1-based idx or 0 */
    g->rt_off[RT_STR_POS] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    mov_rr(g, REG_RBP, REG_RDI); /* sub */
    mov_rr(g, REG_RBX, REG_RSI); /* s */
    movzx_r8_m(g, REG_RAX, REG_RBP, 0);
    test_rr(g, REG_RAX, REG_RAX);
    size_t p_nf = jcc_placeholder(g, CC_E);
    mov_r_imm64(g, REG_RCX, 0);
    size_t p_outer = g->text_len;
    mov_rr(g, REG_R8, REG_RBX); add_rr(g, REG_R8, REG_RCX);
    movzx_r8_m(g, REG_RAX, REG_R8, 0);
    test_rr(g, REG_RAX, REG_RAX);
    size_t p_eof = jcc_placeholder(g, CC_E);
    mov_r_imm64(g, REG_RDX, 0);
    size_t p_inner = g->text_len;
    mov_rr(g, REG_R9, REG_RBP); add_rr(g, REG_R9, REG_RDX);
    movzx_r8_m(g, REG_R10, REG_R9, 0);
    test_rr(g, REG_R10, REG_R10);
    size_t p_hit = jcc_placeholder(g, CC_E);
    mov_rr(g, REG_R9, REG_R8); add_rr(g, REG_R9, REG_RDX);
    movzx_r8_m(g, REG_R11, REG_R9, 0);
    cmp_rr(g, REG_R10, REG_R11);
    size_t p_miss = jcc_placeholder(g, CC_NE);
    add_ri(g, REG_RDX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)p_inner);
    patch_here(g, p_miss);
    add_ri(g, REG_RCX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)p_outer);
    patch_here(g, p_hit);
    lea_m(g, REG_RAX, REG_RCX, 1);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, p_nf);
    patch_here(g, p_eof);
    mov_r_imm64(g, REG_RAX, 0);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX);
    ret_ins(g);

    /* RT_STR_DELETE(rdi = s, rsi = idx1, rdx = cnt) -> rax = new str */
    g->rt_off[RT_STR_DELETE] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    push_r(g, REG_RDI); push_r(g, REG_RSI); push_r(g, REG_RDX);
    call_rt(g, RT_STRDUP);
    mov_rr(g, REG_RBX, REG_RAX); /* mutable copy */
    mov_rr(g, REG_RDI, REG_RBX);
    call_rt(g, RT_STRLEN); /* rax = len */
    pop_r(g, REG_RDX); pop_r(g, REG_RSI); pop_r(g, REG_RDI);
    sub_ri(g, REG_RSI, 1);
    cmp_ri(g, REG_RSI, 0); size_t d_s0 = jcc_placeholder(g, CC_GE); mov_r_imm64(g, REG_RSI, 0); patch_here(g, d_s0);
    cmp_rr(g, REG_RSI, REG_RAX); size_t d_done = jcc_placeholder(g, CC_GE);
    cmp_ri(g, REG_RDX, 0); size_t d_done2 = jcc_placeholder(g, CC_LE);
    mov_rr(g, REG_RCX, REG_RSI); add_rr(g, REG_RCX, REG_RDX);
    cmp_rr(g, REG_RCX, REG_RAX); size_t d_cap = jcc_placeholder(g, CC_LE); mov_rr(g, REG_RCX, REG_RAX); patch_here(g, d_cap);
    size_t d_mv = g->text_len;
    cmp_rr(g, REG_RCX, REG_RAX); size_t d_mvd = jcc_placeholder(g, CC_G);
    mov_rr(g, REG_R8, REG_RBX); add_rr(g, REG_R8, REG_RCX);
    movzx_r8_m(g, REG_R9, REG_R8, 0);
    mov_rr(g, REG_R8, REG_RBX); add_rr(g, REG_R8, REG_RSI);
    mov_m8_r(g, REG_R8, 0, REG_R9);
    add_ri(g, REG_RSI, 1); add_ri(g, REG_RCX, 1);
    jmp_reloc(g, RELOC_TEXT_OFF, (int)d_mv);
    patch_here(g, d_mvd);
    patch_here(g, d_done);
    patch_here(g, d_done2);
    mov_rr(g, REG_RAX, REG_RBX);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX);
    ret_ins(g);

    /* RT_STR_INSERT(rdi = sub, rsi = s, rdx = idx1) -> rax */
    g->rt_off[RT_STR_INSERT] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    push_r(g, REG_RDI); push_r(g, REG_RSI); push_r(g, REG_RDX);
    mov_rr(g, REG_RDI, REG_RSI);
    mov_rr(g, REG_RSI, REG_RDX);
    mov_r_imm64(g, REG_RDX, 0); /* temp */
    pop_r(g, REG_RDX); /* idx1 */
    push_r(g, REG_RDX);
    /* prefix = copy(s, 1, idx1-1) */
    sub_ri(g, REG_RDX, 1);
    mov_r_imm64(g, REG_RSI, 1);
    call_rt(g, RT_STR_COPY); /* rax = prefix */
    mov_rr(g, REG_RBX, REG_RAX);
    pop_r(g, REG_RDX); pop_r(g, REG_RSI); pop_r(g, REG_RDI); /* sub=rdi, s=rsi, idx1=rdx */
    push_r(g, REG_RSI); push_r(g, REG_RDX);
    mov_rr(g, REG_RSI, REG_RDI);
    mov_rr(g, REG_RDI, REG_RBX);
    call_rt(g, RT_STR_CONCAT); /* rax = prefix + sub */
    mov_rr(g, REG_RBX, REG_RAX);
    pop_r(g, REG_RSI); /* idx1 */
    pop_r(g, REG_RDI); /* s */
    cmp_ri(g, REG_RSI, 1); size_t ins_p1 = jcc_placeholder(g, CC_GE); mov_r_imm64(g, REG_RSI, 1); patch_here(g, ins_p1);
    mov_r_imm64(g, REG_RDX, 512);
    call_rt(g, RT_STR_COPY); /* rax = tail */
    mov_rr(g, REG_RDI, REG_RBX);
    mov_rr(g, REG_RSI, REG_RAX);
    call_rt(g, RT_STR_CONCAT);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX);
    ret_ins(g);

    /* RT_OP_ADD: pops b, a from r13, pushes a+b */
    g->rt_off[RT_OP_ADD] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    call_rt(g, RT_POP_VAL); mov_rr(g, REG_RBX, REG_RAX); mov_rr(g, REG_RBP, REG_RDX); /* b */
    call_rt(g, RT_POP_VAL); /* a in rax, rdx */
    cmp_ri(g, REG_RAX, VAL_STR); size_t j_a_s = jcc_placeholder(g, CC_E);
    cmp_ri(g, REG_RBX, VAL_STR); size_t j_b_ns = jcc_placeholder(g, CC_NE);
    patch_here(g, j_a_s);
    /* string concat */
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
    call_rt(g, RT_TO_CSTR);
    pop_r(g, REG_RDX); pop_r(g, REG_RAX);
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR2);
    call_rt(g, RT_TO_CSTR);
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
    lea_m(g, REG_RSI, REG_R15, BSS_OFF_TMP_STR2);
    call_rt(g, RT_STR_CONCAT);
    mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_STR);
    call_rt(g, RT_PUSH_VAL);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, j_b_ns);

    cmp_ri(g, REG_RAX, VAL_REAL); size_t j_ar = jcc_placeholder(g, CC_E);
    cmp_ri(g, REG_RBX, VAL_REAL); size_t j_nreal = jcc_placeholder(g, CC_NE);
    patch_here(g, j_ar);
    call_rt(g, RT_TO_DOUBLE); /* xmm0 = a */
    movq_rx(g, REG_RCX, 0); push_r(g, REG_RCX);
    mov_rr(g, REG_RAX, REG_RBX); mov_rr(g, REG_RDX, REG_RBP);
    call_rt(g, RT_TO_DOUBLE); /* xmm0 = b */
    pop_r(g, REG_RCX); movq_xr(g, 1, REG_RCX); /* xmm1 = a */
    sse_sd(g, 0x58, 1, 0); /* addsd xmm1, xmm0 */
    movq_rx(g, REG_RDX, 1); mov_r_imm64(g, REG_RAX, VAL_REAL);
    call_rt(g, RT_PUSH_VAL);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, j_nreal);
    add_rr(g, REG_RDX, REG_RBP);
    mov_r_imm64(g, REG_RAX, VAL_INT);
    call_rt(g, RT_PUSH_VAL);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);

    /* RT_OP_SUB */
    g->rt_off[RT_OP_SUB] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    call_rt(g, RT_POP_VAL); mov_rr(g, REG_RBX, REG_RAX); mov_rr(g, REG_RBP, REG_RDX);
    call_rt(g, RT_POP_VAL);
    cmp_ri(g, REG_RAX, VAL_REAL); size_t sr1 = jcc_placeholder(g, CC_E);
    cmp_ri(g, REG_RBX, VAL_REAL); size_t snr = jcc_placeholder(g, CC_NE);
    patch_here(g, sr1);
    call_rt(g, RT_TO_DOUBLE);
    movq_rx(g, REG_RCX, 0); push_r(g, REG_RCX);
    mov_rr(g, REG_RAX, REG_RBX); mov_rr(g, REG_RDX, REG_RBP);
    call_rt(g, RT_TO_DOUBLE);
    pop_r(g, REG_RCX); movq_xr(g, 1, REG_RCX);
    sse_sd(g, 0x5C, 1, 0); /* subsd xmm1, xmm0 */
    movq_rx(g, REG_RDX, 1); mov_r_imm64(g, REG_RAX, VAL_REAL);
    call_rt(g, RT_PUSH_VAL);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, snr);
    sub_rr(g, REG_RDX, REG_RBP);
    mov_r_imm64(g, REG_RAX, VAL_INT);
    call_rt(g, RT_PUSH_VAL);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);

    /* RT_OP_MUL */
    g->rt_off[RT_OP_MUL] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    call_rt(g, RT_POP_VAL); mov_rr(g, REG_RBX, REG_RAX); mov_rr(g, REG_RBP, REG_RDX);
    call_rt(g, RT_POP_VAL);
    cmp_ri(g, REG_RAX, VAL_REAL); size_t mr1 = jcc_placeholder(g, CC_E);
    cmp_ri(g, REG_RBX, VAL_REAL); size_t mnr = jcc_placeholder(g, CC_NE);
    patch_here(g, mr1);
    call_rt(g, RT_TO_DOUBLE);
    movq_rx(g, REG_RCX, 0); push_r(g, REG_RCX);
    mov_rr(g, REG_RAX, REG_RBX); mov_rr(g, REG_RDX, REG_RBP);
    call_rt(g, RT_TO_DOUBLE);
    pop_r(g, REG_RCX); movq_xr(g, 1, REG_RCX);
    sse_sd(g, 0x59, 1, 0); /* mulsd xmm1, xmm0 */
    movq_rx(g, REG_RDX, 1); mov_r_imm64(g, REG_RAX, VAL_REAL);
    call_rt(g, RT_PUSH_VAL);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, mnr);
    imul_rr(g, REG_RDX, REG_RBP);
    mov_r_imm64(g, REG_RAX, VAL_INT);
    call_rt(g, RT_PUSH_VAL);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);

    /* RT_OP_FDIV */
    g->rt_off[RT_OP_FDIV] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    call_rt(g, RT_POP_VAL); mov_rr(g, REG_RBX, REG_RAX); mov_rr(g, REG_RBP, REG_RDX);
    call_rt(g, RT_POP_VAL);
    call_rt(g, RT_TO_DOUBLE);
    movq_rx(g, REG_RCX, 0); push_r(g, REG_RCX);
    mov_rr(g, REG_RAX, REG_RBX); mov_rr(g, REG_RDX, REG_RBP);
    call_rt(g, RT_TO_DOUBLE);
    pop_r(g, REG_RCX); movq_xr(g, 1, REG_RCX);
    sse_sd(g, 0x5E, 1, 0); /* divsd xmm1, xmm0 */
    movq_rx(g, REG_RDX, 1); mov_r_imm64(g, REG_RAX, VAL_REAL);
    call_rt(g, RT_PUSH_VAL);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);

    /* RT_OP_IDIV */
    g->rt_off[RT_OP_IDIV] = g->text_len;
    push_r(g, REG_RBX);
    call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); mov_rr(g, REG_RBX, REG_RAX);
    call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT);
    test_rr(g, REG_RBX, REG_RBX);
    size_t dz1 = jcc_placeholder(g, CC_NE);
    mov_r_imm64(g, REG_RDI, 200); call_rt(g, RT_SYS_EXIT);
    patch_here(g, dz1);
    cqo_ins(g); idiv_r(g, REG_RBX);
    mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_INT);
    call_rt(g, RT_PUSH_VAL);
    pop_r(g, REG_RBX); ret_ins(g);

    /* RT_OP_MOD */
    g->rt_off[RT_OP_MOD] = g->text_len;
    push_r(g, REG_RBX);
    call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); mov_rr(g, REG_RBX, REG_RAX);
    call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT);
    test_rr(g, REG_RBX, REG_RBX);
    size_t dz2 = jcc_placeholder(g, CC_NE);
    mov_r_imm64(g, REG_RDI, 200); call_rt(g, RT_SYS_EXIT);
    patch_here(g, dz2);
    cqo_ins(g); idiv_r(g, REG_RBX);
    mov_r_imm64(g, REG_RAX, VAL_INT);
    call_rt(g, RT_PUSH_VAL);
    pop_r(g, REG_RBX); ret_ins(g);

    /* RT_OP_CMP() -> rax = -1, 0, 1 */
    g->rt_off[RT_OP_CMP] = g->text_len;
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    call_rt(g, RT_POP_VAL); mov_rr(g, REG_RBX, REG_RAX); mov_rr(g, REG_RBP, REG_RDX);
    call_rt(g, RT_POP_VAL);
    cmp_ri(g, REG_RAX, VAL_STR); size_t cm_s1 = jcc_placeholder(g, CC_E);
    cmp_ri(g, REG_RBX, VAL_STR); size_t cm_ns = jcc_placeholder(g, CC_NE);
    patch_here(g, cm_s1);
    push_r(g, REG_RBX); push_r(g, REG_RBP);
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR); call_rt(g, RT_TO_CSTR);
    pop_r(g, REG_RDX); pop_r(g, REG_RAX);
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR2); call_rt(g, RT_TO_CSTR);
    lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
    lea_m(g, REG_RSI, REG_R15, BSS_OFF_TMP_STR2);
    call_rt(g, RT_STR_CMP);
    pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, cm_ns);

    cmp_ri(g, REG_RAX, VAL_REAL); size_t cm_r1 = jcc_placeholder(g, CC_E);
    cmp_ri(g, REG_RBX, VAL_REAL); size_t cm_nr = jcc_placeholder(g, CC_NE);
    patch_here(g, cm_r1);
    call_rt(g, RT_TO_DOUBLE);
    movq_rx(g, REG_RCX, 0); push_r(g, REG_RCX);
    mov_rr(g, REG_RAX, REG_RBX); mov_rr(g, REG_RDX, REG_RBP);
    call_rt(g, RT_TO_DOUBLE);
    pop_r(g, REG_RCX); movq_xr(g, 1, REG_RCX); /* xmm1 = a, xmm0 = b */
    ucomisd(g, 1, 0);
    size_t r_lt = jcc_placeholder(g, CC_B);
    size_t r_gt = jcc_placeholder(g, CC_A);
    mov_r_imm64(g, REG_RAX, 0); pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, r_lt); mov_r_imm32s(g, REG_RAX, -1); pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, r_gt); mov_r_imm64(g, REG_RAX, 1); pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, cm_nr);

    cmp_rr(g, REG_RDX, REG_RBP);
    size_t i_lt = jcc_placeholder(g, CC_L);
    size_t i_gt = jcc_placeholder(g, CC_G);
    mov_r_imm64(g, REG_RAX, 0); pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, i_lt); mov_r_imm32s(g, REG_RAX, -1); pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);
    patch_here(g, i_gt); mov_r_imm64(g, REG_RAX, 1); pop_r(g, REG_RBP); pop_r(g, REG_RBX); ret_ins(g);

    /* RT_MATH_SQRT(xmm0) -> xmm0 */
    g->rt_off[RT_MATH_SQRT] = g->text_len;
    sse_sd(g, 0x51, 0, 0);
    ret_ins(g);

    /* RT_MATH_SIN(xmm0) -> xmm0 */
    g->rt_off[RT_MATH_SIN] = g->text_len;
    movq_rx(g, REG_RAX, 0);
    mov_mr(g, REG_R15, BSS_OFF_FP_SCRATCH, REG_RAX);
    fld_m64(g, REG_R15, BSS_OFF_FP_SCRATCH);
    emit_u8(g, 0xD9); emit_u8(g, 0xFE); /* fsin */
    fstp_m64(g, REG_R15, BSS_OFF_FP_SCRATCH);
    mov_rm(g, REG_RAX, REG_R15, BSS_OFF_FP_SCRATCH);
    movq_xr(g, 0, REG_RAX);
    ret_ins(g);

    /* RT_MATH_COS(xmm0) -> xmm0 */
    g->rt_off[RT_MATH_COS] = g->text_len;
    movq_rx(g, REG_RAX, 0);
    mov_mr(g, REG_R15, BSS_OFF_FP_SCRATCH, REG_RAX);
    fld_m64(g, REG_R15, BSS_OFF_FP_SCRATCH);
    emit_u8(g, 0xD9); emit_u8(g, 0xFF); /* fcos */
    fstp_m64(g, REG_R15, BSS_OFF_FP_SCRATCH);
    mov_rm(g, REG_RAX, REG_R15, BSS_OFF_FP_SCRATCH);
    movq_xr(g, 0, REG_RAX);
    ret_ins(g);

    /* RT_MATH_ROUND(xmm0) -> rax */
    g->rt_off[RT_MATH_ROUND] = g->text_len;
    mov_r_imm64(g, REG_RAX, 0x3FE0000000000000ULL);
    movq_xr(g, 1, REG_RAX);
    mov_r_imm64(g, REG_RAX, 0); movq_xr(g, 2, REG_RAX);
    ucomisd(g, 0, 2);
    size_t r_neg = jcc_placeholder(g, CC_B);
    sse_sd(g, 0x58, 0, 1);
    cvttsd2si(g, REG_RAX, 0); ret_ins(g);
    patch_here(g, r_neg);
    sse_sd(g, 0x5C, 0, 1);
    cvttsd2si(g, REG_RAX, 0); ret_ins(g);

    /* RT_MATH_RANDOM() -> rax (32-bit unsigned) */
    g->rt_off[RT_MATH_RANDOM] = g->text_len;
    mov_rm(g, REG_RAX, REG_R15, BSS_OFF_RNG_STATE);
    mov_r_imm64(g, REG_RCX, 1664525ULL);
    imul_rr(g, REG_RAX, REG_RCX);
    add_ri(g, REG_RAX, 1013904223);
    mov_r_imm64(g, REG_RCX, 0xFFFFFFFFULL);
    and_rr(g, REG_RAX, REG_RCX);
    mov_mr(g, REG_R15, BSS_OFF_RNG_STATE, REG_RAX);
    ret_ins(g);
}

/* ============================================================================
 *  Traductor Bytecode IR Pascal -> Codigo Maquina x86-64 nativo
 * ============================================================================ */

static int builtin_cmp_name(const char *s, const char *target) {
    return strcmp(s ? s : "", target) == 0;
}

/* Genera codigo maquina x86-64 directo para rutinas estandar de System y Crt
 * (Write/WriteLn con formato, Read/ReadLn, cadenas, trigonometria/aleatorios y ANSI Crt) */
static void emit_builtin_x64(Cg *g, const TpInstr *in) {
    const char *name = in->arg_str ? in->arg_str : "";

    if (strncmp(name, "write:", 6) == 0 || strncmp(name, "writeln:", 8) == 0) {
        bool is_nl = (name[5] == 'l');
        const char *spec = strchr(name, ':') + 1;
        int modes[32];
        int n = 0;
        int total_slots = 0;
        if (spec && *spec) {
            const char *p = spec;
            while (*p && n < 32) {
                int m = *p - '0';
                modes[n++] = m;
                total_slots += (m + 1);
                p++;
                if (*p == ',') p++;
            }
        }
        int cur_slot_off = -(total_slots * 16);
        for (int i = 0; i < n; i++) {
            int m = modes[i];
            int val_off = cur_slot_off;
            int w_off = val_off + 16;
            int d_off = val_off + 32;
            cur_slot_off += (m + 1) * 16;

            if (m >= 1) {
                /* read width (auto-deref if needed) */
                mov_rm(g, REG_RAX, REG_R13, w_off);
                mov_rm(g, REG_RDX, REG_R13, w_off + 8);
                cmp_ri(g, REG_RAX, VAL_REF);
                size_t wnr = jcc_placeholder(g, CC_NE);
                lea_m(g, REG_RSI, REG_R13, w_off); call_rt(g, RT_READ_REF);
                patch_here(g, wnr);
                call_rt(g, RT_TO_INT);
                mov_rr(g, REG_RDI, REG_RAX);
            } else {
                mov_r_imm64(g, REG_RDI, 0);
            }

            if (m == 2) {
                push_r(g, REG_RDI);
                mov_rm(g, REG_RAX, REG_R13, d_off);
                mov_rm(g, REG_RDX, REG_R13, d_off + 8);
                cmp_ri(g, REG_RAX, VAL_REF);
                size_t dnr = jcc_placeholder(g, CC_NE);
                lea_m(g, REG_RSI, REG_R13, d_off); call_rt(g, RT_READ_REF);
                patch_here(g, dnr);
                call_rt(g, RT_TO_INT);
                mov_rr(g, REG_RSI, REG_RAX);
                pop_r(g, REG_RDI);
            } else {
                mov_r_imm32s(g, REG_RSI, -1);
            }

            mov_rm(g, REG_RAX, REG_R13, val_off);
            mov_rm(g, REG_RDX, REG_R13, val_off + 8);
            cmp_ri(g, REG_RAX, VAL_REF);
            size_t no_ref = jcc_placeholder(g, CC_NE);
            push_r(g, REG_RDI); push_r(g, REG_RSI);
            lea_m(g, REG_RSI, REG_R13, val_off);
            call_rt(g, RT_READ_REF);
            pop_r(g, REG_RSI); pop_r(g, REG_RDI);
            patch_here(g, no_ref);
            cmp_ri(g, REG_RAX, 7);
            size_t no_cref = jcc_placeholder(g, CC_NE);
            push_r(g, REG_RDI); push_r(g, REG_RSI);
            lea_m(g, REG_RSI, REG_R13, val_off);
            call_rt(g, RT_READ_REF);
            pop_r(g, REG_RSI); pop_r(g, REG_RDI);
            patch_here(g, no_cref);
            call_rt(g, RT_WRITE_FORMATTED);
        }
        if (total_slots > 0) sub_ri(g, REG_R13, total_slots * 16);
        if (is_nl) {
            lea_rip(g, REG_RDI, RELOC_RODATA, g->ro_nl_str);
            call_rt(g, RT_WRITE_STR_Z);
        }
        return;
    }

    if (builtin_cmp_name(name, "read") || builtin_cmp_name(name, "readln")) {
        int count = (int)in->arg_int;
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_IO_BUF);
        call_rt(g, RT_READLN_LINE);
        lea_m(g, REG_RBX, REG_R15, BSS_OFF_IO_BUF);
        for (int i = 0; i < count; i++) {
            int off = -(count - i) * 32;
            mov_rm(g, REG_R9, REG_R13, off + 24); /* type kind */
            push_r(g, REG_RBX);
            cmp_ri(g, REG_R9, TY_STRING);
            size_t nr_s = jcc_placeholder(g, CC_NE);
            mov_rr(g, REG_RDI, REG_RBX);
            call_rt(g, RT_STRDUP);
            mov_rr(g, REG_RDX, REG_RAX);
            mov_r_imm64(g, REG_RAX, VAL_STR);
            pop_r(g, REG_RBX);
            size_t done_rd = jmp_placeholder(g);
            patch_here(g, nr_s);
            cmp_ri(g, REG_R9, TY_CHAR);
            size_t nr_c = jcc_placeholder(g, CC_NE);
            movzx_r8_m(g, REG_RDX, REG_RBX, 0);
            mov_r_imm64(g, REG_RAX, VAL_CHAR);
            pop_r(g, REG_RBX);
            size_t done_rd2 = jmp_placeholder(g);
            patch_here(g, nr_c);
            cmp_ri(g, REG_R9, TY_REAL);
            size_t nr_r = jcc_placeholder(g, CC_NE);
            mov_rr(g, REG_RDI, REG_RBX);
            call_rt(g, RT_STR_TO_REAL);
            movq_rx(g, REG_RDX, 0);
            mov_r_imm64(g, REG_RAX, VAL_REAL);
            pop_r(g, REG_RBX);
            size_t done_rd3 = jmp_placeholder(g);
            patch_here(g, nr_r);
            mov_rr(g, REG_RDI, REG_RBX);
            mov_r_imm64(g, REG_RSI, 0);
            call_rt(g, RT_STR_TO_INT);
            mov_rr(g, REG_RDX, REG_RAX);
            mov_r_imm64(g, REG_RAX, VAL_INT);
            pop_r(g, REG_RBX);
            patch_here(g, done_rd);
            patch_here(g, done_rd2);
            patch_here(g, done_rd3);
            mov_rm(g, REG_RDI, REG_R13, off);
            mov_rm(g, REG_RSI, REG_R13, off + 8);
            call_rt(g, RT_WRITE_REF);
        }
        if (count > 0) sub_ri(g, REG_R13, count * 32);
        return;
    }

    if (builtin_cmp_name(name, "clrscr")) {
        mov_m_imm32(g, REG_R15, BSS_OFF_CRT_X, 1);
        mov_m_imm32(g, REG_R15, BSS_OFF_CRT_Y, 1);
        lea_rip(g, REG_RDI, RELOC_RODATA, g->ro_clrscr_str);
        call_rt(g, RT_WRITE_STR_Z);
        return;
    }
    if (builtin_cmp_name(name, "clreol")) {
        lea_rip(g, REG_RDI, RELOC_RODATA, g->ro_clreol_str);
        call_rt(g, RT_WRITE_STR_Z);
        return;
    }
    if (builtin_cmp_name(name, "normvideo")) {
        lea_rip(g, REG_RDI, RELOC_RODATA, g->ro_normvideo_str);
        call_rt(g, RT_WRITE_STR_Z);
        return;
    }
    if (builtin_cmp_name(name, "gotoxy")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); mov_rr(g, REG_RBX, REG_RAX); /* y */
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); /* x */
        cmp_ri(g, REG_RAX, 1); size_t gx1 = jcc_placeholder(g, CC_GE); mov_r_imm64(g, REG_RAX, 1); patch_here(g, gx1);
        cmp_ri(g, REG_RBX, 1); size_t gy1 = jcc_placeholder(g, CC_GE); mov_r_imm64(g, REG_RBX, 1); patch_here(g, gy1);
        mov_mr(g, REG_R15, BSS_OFF_CRT_X, REG_RAX);
        mov_mr(g, REG_R15, BSS_OFF_CRT_Y, REG_RBX);
        lea_rip(g, REG_RDI, RELOC_RODATA, g->ro_csi_str); call_rt(g, RT_WRITE_STR_Z);
        mov_rm(g, REG_RDI, REG_R15, BSS_OFF_CRT_Y); mov_r_imm64(g, REG_RSI, 0); call_rt(g, RT_WRITE_INT);
        lea_rip(g, REG_RDI, RELOC_RODATA, g->ro_semi_str); call_rt(g, RT_WRITE_STR_Z);
        mov_rm(g, REG_RDI, REG_R15, BSS_OFF_CRT_X); mov_r_imm64(g, REG_RSI, 0); call_rt(g, RT_WRITE_INT);
        lea_rip(g, REG_RDI, RELOC_RODATA, g->ro_H_str); call_rt(g, RT_WRITE_STR_Z);
        return;
    }
    if (builtin_cmp_name(name, "textcolor")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT);
        and_ri(g, REG_RAX, 15);
        size_t ends[16];
        for (int c = 0; c < 16; c++) {
            cmp_ri(g, REG_RAX, c);
            size_t jn = jcc_placeholder(g, CC_NE);
            lea_rip(g, REG_RDI, RELOC_RODATA, g->ro_ansi_fg[c]);
            call_rt(g, RT_WRITE_STR_Z);
            ends[c] = jmp_placeholder(g);
            patch_here(g, jn);
        }
        for (int c = 0; c < 16; c++) patch_here(g, ends[c]);
        return;
    }
    if (builtin_cmp_name(name, "textbackground")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT);
        and_ri(g, REG_RAX, 7);
        size_t ends[8];
        for (int c = 0; c < 8; c++) {
            cmp_ri(g, REG_RAX, c);
            size_t jn = jcc_placeholder(g, CC_NE);
            lea_rip(g, REG_RDI, RELOC_RODATA, g->ro_ansi_bg[c]);
            call_rt(g, RT_WRITE_STR_Z);
            ends[c] = jmp_placeholder(g);
            patch_here(g, jn);
        }
        for (int c = 0; c < 8; c++) patch_here(g, ends[c]);
        return;
    }
    if (builtin_cmp_name(name, "wherex")) {
        mov_rm(g, REG_RDX, REG_R15, BSS_OFF_CRT_X); mov_r_imm64(g, REG_RAX, VAL_INT);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "wherey")) {
        mov_rm(g, REG_RDX, REG_R15, BSS_OFF_CRT_Y); mov_r_imm64(g, REG_RAX, VAL_INT);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "keypressed")) {
        mov_r_imm64(g, REG_RAX, VAL_BOOL); mov_r_imm64(g, REG_RDX, 0);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "readkey")) {
        call_rt(g, RT_SYS_READ_BYTE);
        cmp_ri(g, REG_RAX, 0); size_t rk_ok = jcc_placeholder(g, CC_GE);
        mov_r_imm64(g, REG_RAX, 0);
        patch_here(g, rk_ok);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_CHAR);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "delay")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT);
        mov_rr(g, REG_RDI, REG_RAX);
        call_rt(g, RT_SYS_SLEEP_MS); return;
    }

    if (builtin_cmp_name(name, "inc") || builtin_cmp_name(name, "dec")) {
        int sign = builtin_cmp_name(name, "inc") ? 1 : -1;
        if (in->arg_int == 2) {
            call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT);
        } else {
            mov_r_imm64(g, REG_RAX, 1);
        }
        if (sign < 0) neg_r(g, REG_RAX);
        push_r(g, REG_RAX); /* delta */
        call_rt(g, RT_POP_REF);
        push_r(g, REG_RAX); push_r(g, REG_RDX);
        /* read cur */
        mov_mr(g, REG_R13, 0, REG_RAX);
        mov_mr(g, REG_R13, 8, REG_RDX);
        mov_rr(g, REG_RSI, REG_R13);
        call_rt(g, RT_READ_REF); /* rax = cur kind, rdx = cur val */
        pop_r(g, REG_RSI); pop_r(g, REG_RDI); pop_r(g, REG_RCX); /* rcx=delta */
        add_rr(g, REG_RDX, REG_RCX);
        call_rt(g, RT_WRITE_REF);
        return;
    }

    if (builtin_cmp_name(name, "length")) {
        call_rt(g, RT_POP_VAL);
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
        call_rt(g, RT_TO_CSTR);
        mov_rr(g, REG_RDI, REG_RAX);
        call_rt(g, RT_STRLEN);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_INT);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "copy")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); push_r(g, REG_RAX); /* cnt */
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); push_r(g, REG_RAX); /* idx */
        call_rt(g, RT_POP_VAL);
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
        call_rt(g, RT_TO_CSTR);
        mov_rr(g, REG_RDI, REG_RAX);
        pop_r(g, REG_RSI); pop_r(g, REG_RDX);
        call_rt(g, RT_STR_COPY);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_STR);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "concat")) {
        int argc = (int)in->arg_int;
        if (argc <= 0) {
            mov_r_imm64(g, REG_RAX, VAL_STR);
            lea_rip(g, REG_RDX, RELOC_RODATA, g->ro_empty_str);
            call_rt(g, RT_PUSH_VAL); return;
        }
        lea_rip(g, REG_RDI, RELOC_RODATA, g->ro_empty_str);
        call_rt(g, RT_STRDUP);
        /* Build from first to last using stack offsets */
        push_r(g, REG_RAX); /* acc */
        for (int i = 0; i < argc; i++) {
            int off = -(argc - i) * 16;
            mov_rm(g, REG_RAX, REG_R13, off);
            mov_rm(g, REG_RDX, REG_R13, off + 8);
            cmp_ri(g, REG_RAX, VAL_REF);
            size_t nr = jcc_placeholder(g, CC_NE);
            lea_m(g, REG_RSI, REG_R13, off); call_rt(g, RT_READ_REF);
            patch_here(g, nr);
            lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
            call_rt(g, RT_TO_CSTR);
            mov_rr(g, REG_RSI, REG_RAX);
            pop_r(g, REG_RDI);
            call_rt(g, RT_STR_CONCAT);
            push_r(g, REG_RAX);
        }
        pop_r(g, REG_RDX);
        sub_ri(g, REG_R13, argc * 16);
        mov_r_imm64(g, REG_RAX, VAL_STR);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "pos")) {
        call_rt(g, RT_POP_VAL); /* s */
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR2);
        call_rt(g, RT_TO_CSTR);
        call_rt(g, RT_POP_VAL); /* sub */
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
        call_rt(g, RT_TO_CSTR);
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
        lea_m(g, REG_RSI, REG_R15, BSS_OFF_TMP_STR2);
        call_rt(g, RT_STR_POS);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_INT);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "delete")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); push_r(g, REG_RAX); /* cnt */
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); push_r(g, REG_RAX); /* idx */
        call_rt(g, RT_POP_REF); push_r(g, REG_RAX); push_r(g, REG_RDX);
        mov_mr(g, REG_R13, 0, REG_RAX); mov_mr(g, REG_R13, 8, REG_RDX);
        mov_rr(g, REG_RSI, REG_R13); call_rt(g, RT_READ_REF);
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR); call_rt(g, RT_TO_CSTR);
        pop_r(g, REG_R8); pop_r(g, REG_R9); pop_r(g, REG_RSI); pop_r(g, REG_RDX);
        push_r(g, REG_R9); push_r(g, REG_R8);
        mov_rr(g, REG_RDI, REG_RAX);
        call_rt(g, RT_STR_DELETE);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_STR);
        pop_r(g, REG_RSI); pop_r(g, REG_RDI);
        call_rt(g, RT_WRITE_REF); return;
    }
    if (builtin_cmp_name(name, "insert")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); push_r(g, REG_RAX); /* idx */
        call_rt(g, RT_POP_REF); push_r(g, REG_RAX); push_r(g, REG_RDX);
        call_rt(g, RT_POP_VAL); /* sub */
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR2); call_rt(g, RT_TO_CSTR);
        pop_r(g, REG_RDX); pop_r(g, REG_RAX); push_r(g, REG_RAX); push_r(g, REG_RDX);
        mov_mr(g, REG_R13, 0, REG_RAX); mov_mr(g, REG_R13, 8, REG_RDX);
        mov_rr(g, REG_RSI, REG_R13); call_rt(g, RT_READ_REF);
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR); call_rt(g, RT_TO_CSTR);
        pop_r(g, REG_R8); pop_r(g, REG_R9); pop_r(g, REG_RDX);
        push_r(g, REG_R9); push_r(g, REG_R8);
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR2);
        lea_m(g, REG_RSI, REG_R15, BSS_OFF_TMP_STR);
        call_rt(g, RT_STR_INSERT);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_STR);
        pop_r(g, REG_RSI); pop_r(g, REG_RDI);
        call_rt(g, RT_WRITE_REF); return;
    }
    if (builtin_cmp_name(name, "upcase")) {
        call_rt(g, RT_POP_VAL);
        cmp_ri(g, REG_RAX, VAL_STR); size_t u_ns = jcc_placeholder(g, CC_NE);
        movzx_r8_m(g, REG_RDX, REG_RDX, 0);
        patch_here(g, u_ns);
        cmp_ri(g, REG_RDX, 'a'); size_t u_d1 = jcc_placeholder(g, CC_L);
        cmp_ri(g, REG_RDX, 'z'); size_t u_d2 = jcc_placeholder(g, CC_G);
        sub_ri(g, REG_RDX, 32);
        patch_here(g, u_d1); patch_here(g, u_d2);
        mov_r_imm64(g, REG_RAX, VAL_CHAR);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "ord")) {
        call_rt(g, RT_POP_VAL);
        cmp_ri(g, REG_RAX, VAL_STR); size_t o_ns = jcc_placeholder(g, CC_NE);
        movzx_r8_m(g, REG_RDX, REG_RDX, 0);
        patch_here(g, o_ns);
        mov_r_imm64(g, REG_RAX, VAL_INT);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "chr")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT);
        and_ri(g, REG_RAX, 255);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_CHAR);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "str")) {
        call_rt(g, RT_POP_REF); push_r(g, REG_RAX); push_r(g, REG_RDX);
        call_rt(g, RT_POP_VAL);
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR);
        call_rt(g, RT_TO_CSTR);
        mov_rr(g, REG_RDI, REG_RAX);
        call_rt(g, RT_STRDUP);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_STR);
        pop_r(g, REG_RSI); pop_r(g, REG_RDI);
        call_rt(g, RT_WRITE_REF); return;
    }
    if (builtin_cmp_name(name, "val")) {
        call_rt(g, RT_POP_REF); push_r(g, REG_RAX); push_r(g, REG_RDX); /* cref */
        call_rt(g, RT_POP_REF); push_r(g, REG_RAX); push_r(g, REG_RDX); /* nref */
        call_rt(g, RT_POP_VAL);
        lea_m(g, REG_RDI, REG_R15, BSS_OFF_TMP_STR); call_rt(g, RT_TO_CSTR);
        mov_rr(g, REG_RDI, REG_RAX);
        lea_m(g, REG_RSI, REG_R15, BSS_OFF_FP_SCRATCH);
        call_rt(g, RT_STR_TO_INT);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_INT);
        pop_r(g, REG_RSI); pop_r(g, REG_RDI);
        call_rt(g, RT_WRITE_REF);
        mov_rm(g, REG_RDX, REG_R15, BSS_OFF_FP_SCRATCH);
        mov_r_imm64(g, REG_RAX, VAL_INT);
        pop_r(g, REG_RSI); pop_r(g, REG_RDI);
        call_rt(g, RT_WRITE_REF); return;
    }
    if (builtin_cmp_name(name, "abs")) {
        call_rt(g, RT_POP_VAL);
        cmp_ri(g, REG_RAX, VAL_REAL); size_t a_nr = jcc_placeholder(g, CC_NE);
        mov_r_imm64(g, REG_RCX, 0x7FFFFFFFFFFFFFFFULL);
        and_rr(g, REG_RDX, REG_RCX);
        call_rt(g, RT_PUSH_VAL); ret_ins(g);
        patch_here(g, a_nr);
        cmp_ri(g, REG_RDX, 0); size_t a_p = jcc_placeholder(g, CC_GE); neg_r(g, REG_RDX); patch_here(g, a_p);
        mov_r_imm64(g, REG_RAX, VAL_INT);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "sqr")) {
        call_rt(g, RT_POP_VAL);
        cmp_ri(g, REG_RAX, VAL_REAL); size_t sq_nr = jcc_placeholder(g, CC_NE);
        movq_xr(g, 0, REG_RDX); sse_sd(g, 0x59, 0, 0); movq_rx(g, REG_RDX, 0);
        call_rt(g, RT_PUSH_VAL); ret_ins(g);
        patch_here(g, sq_nr);
        imul_rr(g, REG_RDX, REG_RDX);
        mov_r_imm64(g, REG_RAX, VAL_INT);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "sqrt")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_DOUBLE); call_rt(g, RT_MATH_SQRT);
        movq_rx(g, REG_RDX, 0); mov_r_imm64(g, REG_RAX, VAL_REAL); call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "sin")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_DOUBLE); call_rt(g, RT_MATH_SIN);
        movq_rx(g, REG_RDX, 0); mov_r_imm64(g, REG_RAX, VAL_REAL); call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "cos")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_DOUBLE); call_rt(g, RT_MATH_COS);
        movq_rx(g, REG_RDX, 0); mov_r_imm64(g, REG_RAX, VAL_REAL); call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "round")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_DOUBLE); call_rt(g, RT_MATH_ROUND);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_INT); call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "trunc")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_INT); call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "odd")) {
        call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); and_ri(g, REG_RAX, 1);
        mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_BOOL); call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "succ") || builtin_cmp_name(name, "pred")) {
        int d = builtin_cmp_name(name, "succ") ? 1 : -1;
        call_rt(g, RT_POP_VAL);
        add_ri(g, REG_RDX, d);
        cmp_ri(g, REG_RAX, VAL_CHAR); size_t sp_c = jcc_placeholder(g, CC_E);
        mov_r_imm64(g, REG_RAX, VAL_INT);
        patch_here(g, sp_c);
        call_rt(g, RT_PUSH_VAL); return;
    }
    if (builtin_cmp_name(name, "randomize")) {
        call_rt(g, RT_SYS_TICK_MS);
        mov_mr(g, REG_R15, BSS_OFF_RNG_STATE, REG_RAX); return;
    }
    if (builtin_cmp_name(name, "random")) {
        if (in->arg_int == 1) {
            call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); push_r(g, REG_RAX);
            call_rt(g, RT_MATH_RANDOM);
            pop_r(g, REG_RCX);
            cmp_ri(g, REG_RCX, 1); size_t r_ok = jcc_placeholder(g, CC_GE); mov_r_imm64(g, REG_RCX, 1); patch_here(g, r_ok);
            cqo_ins(g); idiv_r(g, REG_RCX);
            mov_r_imm64(g, REG_RAX, VAL_INT);
            call_rt(g, RT_PUSH_VAL);
        } else {
            call_rt(g, RT_MATH_RANDOM);
            cvtsi2sd(g, 0, REG_RAX);
            mov_r_imm64(g, REG_RAX, 0x3DF0000000000000ULL); /* 1 / 2^32 */
            movq_xr(g, 1, REG_RAX);
            sse_sd(g, 0x59, 0, 1);
            movq_rx(g, REG_RDX, 0);
            mov_r_imm64(g, REG_RAX, VAL_REAL);
            call_rt(g, RT_PUSH_VAL);
        }
        return;
    }
}

/* Traduce el programa completo de IR a codigo maquina x86-64: prepara .rodata,
 * emite el prologo de arranque, incrusta el runtime nativo y compila cada opcode. */
static void compile_program_to_x64(Cg *g, const TpProgram *prog) {
    /* Registra cadenas constantes y secuencias ANSI Crt en la seccion .rodata */
    g->ro_empty_str = rodata_add_str(g, "");
    g->ro_true_str  = rodata_add_str(g, "TRUE");
    g->ro_false_str = rodata_add_str(g, "FALSE");
    g->ro_nl_str    = rodata_add_str(g, "\n");
    g->ro_clrscr_str = rodata_add_str(g, "\x1b[2J\x1b[H");
    g->ro_clreol_str = rodata_add_str(g, "\x1b[K");
    g->ro_normvideo_str = rodata_add_str(g, "\x1b[0m");
    g->ro_csi_str  = rodata_add_str(g, "\x1b[");
    g->ro_semi_str = rodata_add_str(g, ";");
    g->ro_H_str    = rodata_add_str(g, "H");
    static const int ANSI_FG[16] = {30,34,32,36,31,35,33,37,90,94,92,96,91,95,93,97};
    static const int ANSI_BG[8]  = {40,44,42,46,41,45,43,47};
    for (int i = 0; i < 16; i++) {
        char buf[16]; snprintf(buf, sizeof(buf), "\x1b[%dm", ANSI_FG[i]);
        g->ro_ansi_fg[i] = rodata_add_str(g, buf);
    }
    for (int i = 0; i < 8; i++) {
        char buf[16]; snprintf(buf, sizeof(buf), "\x1b[%dm", ANSI_BG[i]);
        g->ro_ansi_bg[i] = rodata_add_str(g, buf);
    }

    /* Entry stub at offset 0 of .text */
    and_ri(g, REG_RSP, -16);
    lea_rip(g, REG_R15, RELOC_BSS, 0);
    lea_m(g, REG_R12, REG_R15, BSS_OFF_GLOBALS);
    lea_m(g, REG_R13, REG_R15, BSS_OFF_OSTACK);
    lea_m(g, REG_R14, REG_R15, BSS_OFF_LSTACK);
    mov_mr(g, REG_R15, BSS_OFF_OSTACK_BASE, REG_R13);
    mov_mr(g, REG_R15, BSS_OFF_GLOBALS_PTR, REG_R12);
    mov_mr(g, REG_R15, BSS_OFF_LSTACK_PTR, REG_R14);
    lea_m(g, REG_RAX, REG_R15, BSS_OFF_HEAP);
    mov_mr(g, REG_R15, BSS_OFF_HEAP_PTR, REG_RAX);
    mov_r_imm64(g, REG_RAX, 123456789ULL);
    mov_mr(g, REG_R15, BSS_OFF_RNG_STATE, REG_RAX);
    mov_m_imm32(g, REG_R15, BSS_OFF_CRT_X, 1);
    mov_m_imm32(g, REG_R15, BSS_OFF_CRT_Y, 1);

    if (g->target == TP_TARGET_WIN_PE64) {
        sub_ri(g, REG_RSP, 32);
        mov_r_imm32s(g, REG_RCX, -10); /* STD_INPUT_HANDLE */
        call_iat(g, IAT_GET_STD_HANDLE);
        mov_mr(g, REG_R15, BSS_OFF_WIN_STDIN, REG_RAX);
        mov_r_imm32s(g, REG_RCX, -11); /* STD_OUTPUT_HANDLE */
        call_iat(g, IAT_GET_STD_HANDLE);
        mov_mr(g, REG_R15, BSS_OFF_WIN_STDOUT, REG_RAX);
        add_ri(g, REG_RSP, 32);
    }

    jmp_reloc(g, RELOC_IP, 0);

    /* Emit runtime library */
    emit_runtime_os(g);
    emit_runtime_core(g);
    emit_runtime_conv_io(g);
    emit_runtime_strings_math(g);

    /* Translate every Pascal IR instruction */
    g->ip_count = prog->code_len;
    g->ip_off = (size_t *)calloc((size_t)(prog->code_len + 1), sizeof(size_t));

    for (int ip = 0; ip < prog->code_len; ip++) {
        g->ip_off[ip] = g->text_len;
        const TpInstr *in = &prog->code[ip];

        switch (in->op) {
            case OP_NOP:
            case OP_LINE_MARK:
                break;

            case OP_HALT: {
                mov_rm(g, REG_RAX, REG_R15, BSS_OFF_OSTACK_BASE);
                cmp_rr(g, REG_R13, REG_RAX);
                size_t j_zero = jcc_placeholder(g, CC_LE);
                call_rt(g, RT_POP_VAL);
                call_rt(g, RT_TO_INT);
                mov_rr(g, REG_RDI, REG_RAX);
                size_t j_exit = jmp_placeholder(g);
                patch_here(g, j_zero);
                mov_r_imm64(g, REG_RDI, 0);
                patch_here(g, j_exit);
                call_rt(g, RT_SYS_EXIT);
                break;
            }

            case OP_PUSH_INT:
                mov_r_imm64(g, REG_RAX, VAL_INT);
                mov_r_imm64(g, REG_RDX, (uint64_t)in->arg_int);
                call_rt(g, RT_PUSH_VAL);
                break;

            case OP_PUSH_REAL: {
                uint64_t bits = 0;
                memcpy(&bits, &in->arg_real, sizeof(bits));
                mov_r_imm64(g, REG_RAX, VAL_REAL);
                mov_r_imm64(g, REG_RDX, bits);
                call_rt(g, RT_PUSH_VAL);
                break;
            }

            case OP_PUSH_BOOL:
                mov_r_imm64(g, REG_RAX, VAL_BOOL);
                mov_r_imm64(g, REG_RDX, in->arg_int ? 1ULL : 0ULL);
                call_rt(g, RT_PUSH_VAL);
                break;

            case OP_PUSH_STR:
                if (in->arg_int == 1) {
                    uint8_t ch = (uint8_t)(in->arg_str ? in->arg_str[0] : 0);
                    mov_r_imm64(g, REG_RAX, VAL_CHAR);
                    mov_r_imm64(g, REG_RDX, ch);
                    call_rt(g, RT_PUSH_VAL);
                } else {
                    int ro = rodata_add_str(g, in->arg_str);
                    mov_r_imm64(g, REG_RAX, VAL_STR);
                    lea_rip(g, REG_RDX, RELOC_RODATA, ro);
                    call_rt(g, RT_PUSH_VAL);
                }
                break;

            case OP_POP:
                sub_ri(g, REG_R13, 16);
                break;

            case OP_LOAD_GLOBAL:
                mov_rm(g, REG_RAX, REG_R12, (int32_t)(in->arg_int * 16));
                mov_rm(g, REG_RDX, REG_R12, (int32_t)(in->arg_int * 16 + 8));
                call_rt(g, RT_PUSH_VAL);
                break;

            case OP_STORE_GLOBAL:
                call_rt(g, RT_POP_VAL);
                mov_mr(g, REG_R12, (int32_t)(in->arg_int * 16), REG_RAX);
                mov_mr(g, REG_R12, (int32_t)(in->arg_int * 16 + 8), REG_RDX);
                break;

            case OP_STORE_RAW_GLOBAL:
                sub_ri(g, REG_R13, 16);
                mov_rm(g, REG_RAX, REG_R13, 0);
                mov_rm(g, REG_RDX, REG_R13, 8);
                mov_mr(g, REG_R12, (int32_t)(in->arg_int * 16), REG_RAX);
                mov_mr(g, REG_R12, (int32_t)(in->arg_int * 16 + 8), REG_RDX);
                break;

            case OP_LOAD_LOCAL:
                mov_rm(g, REG_RAX, REG_R14, (int32_t)(in->arg_int * 16));
                mov_rm(g, REG_RDX, REG_R14, (int32_t)(in->arg_int * 16 + 8));
                call_rt(g, RT_PUSH_VAL);
                break;

            case OP_STORE_LOCAL:
                call_rt(g, RT_POP_VAL);
                mov_mr(g, REG_R14, (int32_t)(in->arg_int * 16), REG_RAX);
                mov_mr(g, REG_R14, (int32_t)(in->arg_int * 16 + 8), REG_RDX);
                break;

            case OP_STORE_RAW_LOCAL:
                sub_ri(g, REG_R13, 16);
                mov_rm(g, REG_RAX, REG_R13, 0);
                mov_rm(g, REG_RDX, REG_R13, 8);
                mov_mr(g, REG_R14, (int32_t)(in->arg_int * 16), REG_RAX);
                mov_mr(g, REG_R14, (int32_t)(in->arg_int * 16 + 8), REG_RDX);
                break;

            case OP_ADDR_GLOBAL:
                mov_r_imm64(g, REG_RAX, VAL_REF);
                lea_m(g, REG_RDX, REG_R12, (int32_t)(in->arg_int * 16));
                call_rt(g, RT_PUSH_VAL);
                break;

            case OP_ADDR_LOCAL:
                mov_r_imm64(g, REG_RAX, VAL_REF);
                lea_m(g, REG_RDX, REG_R14, (int32_t)(in->arg_int * 16));
                call_rt(g, RT_PUSH_VAL);
                break;

            case OP_ADDR_MEMBER:
                call_rt(g, RT_POP_VAL);
                call_rt(g, RT_TO_INT);
                push_r(g, REG_RAX); /* idx */
                call_rt(g, RT_POP_REF);
                if (in->arg_int == 1) {
                    /* string index: alloc pair { slot_ptr, idx } */
                    /* resolve ref chain */
                    size_t rsl = g->text_len;
                    cmp_ri(g, REG_RAX, VAL_REF);
                    size_t rsl_d = jcc_placeholder(g, CC_NE);
                    cmp_m_imm32(g, REG_RDX, 0, VAL_REF);
                    size_t rsl_d2 = jcc_placeholder(g, CC_NE);
                    mov_rm(g, REG_RDX, REG_RDX, 8);
                    jmp_reloc(g, RELOC_TEXT_OFF, (int)rsl);
                    patch_here(g, rsl_d); patch_here(g, rsl_d2);
                    push_r(g, REG_RDX);
                    mov_r_imm64(g, REG_RDI, 16);
                    call_rt(g, RT_ALLOC);
                    pop_r(g, REG_RDX);
                    pop_r(g, REG_RCX); /* idx */
                    mov_mr(g, REG_RAX, 0, REG_RDX);
                    mov_mr(g, REG_RAX, 8, REG_RCX);
                    mov_rr(g, REG_RDX, REG_RAX);
                    mov_r_imm64(g, REG_RAX, 7); /* VAL_CHAR_REF */
                    call_rt(g, RT_PUSH_VAL);
                } else {
                    mov_mr(g, REG_R13, 0, REG_RAX);
                    mov_mr(g, REG_R13, 8, REG_RDX);
                    mov_rr(g, REG_RSI, REG_R13);
                    call_rt(g, RT_READ_REF); /* rdx = struct ptr */
                    pop_r(g, REG_RCX); /* idx */
                    add_ri(g, REG_RCX, 1);
                    shl_imm8(g, REG_RCX, 4);
                    add_rr(g, REG_RDX, REG_RCX);
                    mov_r_imm64(g, REG_RAX, VAL_REF);
                    call_rt(g, RT_PUSH_VAL);
                }
                break;

            case OP_LOAD_INDIRECT:
                call_rt(g, RT_POP_REF);
                mov_mr(g, REG_R13, 0, REG_RAX);
                mov_mr(g, REG_R13, 8, REG_RDX);
                mov_rr(g, REG_RSI, REG_R13);
                call_rt(g, RT_READ_REF);
                call_rt(g, RT_PUSH_VAL);
                break;

            case OP_STORE_INDIRECT:
                call_rt(g, RT_POP_VAL); push_r(g, REG_RAX); push_r(g, REG_RDX);
                call_rt(g, RT_POP_REF);
                mov_rr(g, REG_RDI, REG_RAX);
                mov_rr(g, REG_RSI, REG_RDX);
                pop_r(g, REG_RDX); pop_r(g, REG_RAX);
                call_rt(g, RT_WRITE_REF);
                break;

            case OP_CLONE_STRUCT:
                call_rt(g, RT_POP_VAL);
                cmp_ri(g, REG_RAX, VAL_STRUCT);
                size_t nc = jcc_placeholder(g, CC_NE);
                mov_rr(g, REG_RSI, REG_RDX);
                call_rt(g, RT_CLONE_STRUCT);
                mov_rr(g, REG_RDX, REG_RAX);
                mov_r_imm64(g, REG_RAX, VAL_STRUCT);
                patch_here(g, nc);
                call_rt(g, RT_PUSH_VAL);
                break;

            case OP_INIT_ARRAY:
            case OP_INIT_RECORD: {
                int td_off = rodata_add_type(g, in->arg_type);
                lea_rip(g, REG_RDI, RELOC_RODATA, td_off);
                call_rt(g, RT_INIT_TYPE);
                if (in->arg_int2 == 1) {
                    mov_mr(g, REG_R12, (int32_t)(in->arg_int * 16), REG_RAX);
                    mov_mr(g, REG_R12, (int32_t)(in->arg_int * 16 + 8), REG_RDX);
                } else {
                    mov_mr(g, REG_R14, (int32_t)(in->arg_int * 16), REG_RAX);
                    mov_mr(g, REG_R14, (int32_t)(in->arg_int * 16 + 8), REG_RDX);
                }
                break;
            }

            case OP_ADD: call_rt(g, RT_OP_ADD); break;
            case OP_SUB: call_rt(g, RT_OP_SUB); break;
            case OP_MUL: call_rt(g, RT_OP_MUL); break;
            case OP_FDIV: call_rt(g, RT_OP_FDIV); break;
            case OP_IDIV: call_rt(g, RT_OP_IDIV); break;
            case OP_MOD: call_rt(g, RT_OP_MOD); break;

            case OP_NEG:
                call_rt(g, RT_POP_VAL);
                cmp_ri(g, REG_RAX, VAL_REAL);
                size_t ng_nr = jcc_placeholder(g, CC_NE);
                mov_r_imm64(g, REG_RCX, 0x8000000000000000ULL);
                xor_rr(g, REG_RDX, REG_RCX);
                call_rt(g, RT_PUSH_VAL);
                size_t ng_d = jmp_placeholder(g);
                patch_here(g, ng_nr);
                call_rt(g, RT_TO_INT);
                neg_r(g, REG_RAX);
                mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_INT);
                call_rt(g, RT_PUSH_VAL);
                patch_here(g, ng_d);
                break;

            case OP_AND:
                call_rt(g, RT_POP_VAL); mov_rr(g, REG_RBX, REG_RAX); mov_rr(g, REG_RCX, REG_RDX);
                call_rt(g, RT_POP_VAL);
                and_rr(g, REG_RDX, REG_RCX);
                cmp_ri(g, REG_RAX, VAL_BOOL); size_t ab1 = jcc_placeholder(g, CC_NE);
                cmp_ri(g, REG_RBX, VAL_BOOL); size_t ab2 = jcc_placeholder(g, CC_E);
                patch_here(g, ab1); mov_r_imm64(g, REG_RAX, VAL_INT);
                patch_here(g, ab2);
                call_rt(g, RT_PUSH_VAL); break;

            case OP_OR:
                call_rt(g, RT_POP_VAL); mov_rr(g, REG_RBX, REG_RAX); mov_rr(g, REG_RCX, REG_RDX);
                call_rt(g, RT_POP_VAL);
                or_rr(g, REG_RDX, REG_RCX);
                cmp_ri(g, REG_RAX, VAL_BOOL); size_t ob1 = jcc_placeholder(g, CC_NE);
                cmp_ri(g, REG_RBX, VAL_BOOL); size_t ob2 = jcc_placeholder(g, CC_E);
                patch_here(g, ob1); mov_r_imm64(g, REG_RAX, VAL_INT);
                patch_here(g, ob2);
                call_rt(g, RT_PUSH_VAL); break;

            case OP_XOR:
                call_rt(g, RT_POP_VAL); mov_rr(g, REG_RBX, REG_RAX); mov_rr(g, REG_RCX, REG_RDX);
                call_rt(g, RT_POP_VAL);
                xor_rr(g, REG_RDX, REG_RCX);
                cmp_ri(g, REG_RAX, VAL_BOOL); size_t xb1 = jcc_placeholder(g, CC_NE);
                cmp_ri(g, REG_RBX, VAL_BOOL); size_t xb2 = jcc_placeholder(g, CC_E);
                patch_here(g, xb1); mov_r_imm64(g, REG_RAX, VAL_INT);
                patch_here(g, xb2);
                call_rt(g, RT_PUSH_VAL); break;

            case OP_NOT:
                call_rt(g, RT_POP_VAL);
                cmp_ri(g, REG_RAX, VAL_BOOL);
                size_t nb = jcc_placeholder(g, CC_NE);
                xor_rr(g, REG_RCX, REG_RCX); cmp_ri(g, REG_RDX, 0); setcc_r64(g, CC_E, REG_RDX);
                size_t nd = jmp_placeholder(g);
                patch_here(g, nb);
                not_r(g, REG_RDX); mov_r_imm64(g, REG_RAX, VAL_INT);
                patch_here(g, nd);
                call_rt(g, RT_PUSH_VAL); break;

            case OP_SHL:
                call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); push_r(g, REG_RAX);
                call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT);
                pop_r(g, REG_RCX);
                shl_cl(g, REG_RAX);
                mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_INT);
                call_rt(g, RT_PUSH_VAL); break;

            case OP_SHR:
                call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT); push_r(g, REG_RAX);
                call_rt(g, RT_POP_VAL); call_rt(g, RT_TO_INT);
                pop_r(g, REG_RCX);
                sar_cl(g, REG_RAX);
                mov_rr(g, REG_RDX, REG_RAX); mov_r_imm64(g, REG_RAX, VAL_INT);
                call_rt(g, RT_PUSH_VAL); break;

            case OP_EQ: case OP_NEQ: case OP_LT: case OP_LTE: case OP_GT: case OP_GTE: {
                call_rt(g, RT_OP_CMP);
                cmp_ri(g, REG_RAX, 0);
                int cc = CC_E;
                if (in->op == OP_NEQ) cc = CC_NE;
                else if (in->op == OP_LT) cc = CC_L;
                else if (in->op == OP_LTE) cc = CC_LE;
                else if (in->op == OP_GT) cc = CC_G;
                else if (in->op == OP_GTE) cc = CC_GE;
                setcc_r64(g, cc, REG_RDX);
                mov_r_imm64(g, REG_RAX, VAL_BOOL);
                call_rt(g, RT_PUSH_VAL);
                break;
            }

            case OP_JUMP:
                jmp_reloc(g, RELOC_IP, (int)in->arg_int);
                break;

            case OP_JUMP_IF_FALSE:
                call_rt(g, RT_POP_VAL);
                test_rr(g, REG_RDX, REG_RDX);
                jcc_reloc(g, CC_E, RELOC_IP, (int)in->arg_int);
                break;

            case OP_JUMP_IF_TRUE:
                call_rt(g, RT_POP_VAL);
                test_rr(g, REG_RDX, REG_RDX);
                jcc_reloc(g, CC_NE, RELOC_IP, (int)in->arg_int);
                break;

            case OP_CALL: {
                int pidx = (int)in->arg_int;
                int argc = (int)in->arg_int2;
                const TpProcMeta *pm = &prog->procs[pidx];
                int fsize = (pm->local_size > 0 ? pm->local_size : 1) * 16;

                push_r(g, REG_R14);
                mov_rm(g, REG_R8, REG_R15, BSS_OFF_LSTACK_PTR);
                lea_m(g, REG_R9, REG_R8, fsize);
                mov_mr(g, REG_R15, BSS_OFF_LSTACK_PTR, REG_R9);

                if (pm->is_function) {
                    mov_m_imm32(g, REG_R8, 0, VAL_INT);
                    mov_m_imm32(g, REG_R8, 8, 0);
                }
                for (int i = argc - 1; i >= 0; i--) {
                    sub_ri(g, REG_R13, 16);
                    mov_rm(g, REG_RAX, REG_R13, 0);
                    mov_rm(g, REG_RDX, REG_R13, 8);
                    mov_mr(g, REG_R8, pm->params[i].addr * 16, REG_RAX);
                    mov_mr(g, REG_R8, pm->params[i].addr * 16 + 8, REG_RDX);
                }
                mov_rr(g, REG_R14, REG_R8);
                call_ip(g, pm->entry_ip);
                if (pm->is_function) {
                    mov_rm(g, REG_RAX, REG_R14, 0);
                    mov_rm(g, REG_RDX, REG_R14, 8);
                    call_rt(g, RT_PUSH_VAL);
                }
                mov_mr(g, REG_R15, BSS_OFF_LSTACK_PTR, REG_R14);
                pop_r(g, REG_R14);
                break;
            }

            case OP_RET:
                ret_ins(g);
                break;

            case OP_BUILTIN:
                emit_builtin_x64(g, in);
                break;
        }
    }

    g->ip_off[prog->code_len] = g->text_len;
    mov_r_imm64(g, REG_RDI, 0);
    call_rt(g, RT_SYS_EXIT);
}

/* ============================================================================
 *  Escritores de ejecutables finales: ELF64 (Linux), PE32+ (.exe), Mach-O 64
 * ============================================================================ */

/* Redondea v al siguiente multiplo de a (potencia de 2) para alinear secciones */
static size_t align_up(size_t v, size_t a) {
    return (v + a - 1) & ~(a - 1);
}

/* Escritores little-endian portables de enteros de 16, 32 y 64 bits en buffer */
static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8);
}
static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF); p[3] = (uint8_t)((v >> 24) & 0xFF);
}
static void put_u64(uint8_t *p, uint64_t v) {
    put_u32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    put_u32(p + 4, (uint32_t)(v >> 32));
}

/* Resuelve todos los desplazamientos relativos RIP-relative (disp32) una vez conocidas
 * las direcciones virtuales finales de .text, .rodata, .bss e IAT. */
static void patch_all_relocs(Cg *g, uint64_t text_va, uint64_t rodata_va, uint64_t bss_va, uint64_t iat_va) {
    for (size_t i = 0; i < g->reloc_count; i++) {
        const Reloc *r = &g->relocs[i];
        uint64_t target_va = 0;
        switch (r->kind) {
            case RELOC_TEXT_OFF: target_va = text_va + (uint64_t)r->target; break;
            case RELOC_RT:       target_va = text_va + g->rt_off[r->target]; break;
            case RELOC_IP:       target_va = text_va + g->ip_off[r->target]; break;
            case RELOC_RODATA:   target_va = rodata_va + (uint64_t)r->target; break;
            case RELOC_BSS:      target_va = bss_va + (uint64_t)r->target; break;
            case RELOC_IAT:      target_va = iat_va + (uint64_t)r->target * 8ULL; break;
        }
        uint64_t next_va = text_va + r->next_ip_off;
        int32_t disp = (int32_t)((int64_t)target_va - (int64_t)next_va);
        put_u32(g->text + r->patch_off, (uint32_t)disp);
    }
}

/* Construye un ejecutable Linux ELF64 x86-64 estatico de 2 segmentos PT_LOAD:
 *  - Segmento 0 (R|X): cabecera ELF + Phdrs + .text + .rodata mapeado en 0x400000
 *  - Segmento 1 (R|W): .bss inicializado a cero por el kernel (heap, pilas y globales) */
static bool write_elf64(Cg *g, const char *out_path, TpCodegenResult *res) {
    const uint64_t base_va = 0x400000ULL;
    const size_t text_off = 0x1000;
    const uint64_t text_va = base_va + text_off;
    const size_t ro_off = text_off + align_up(g->text_len, 16);
    const uint64_t ro_va = base_va + ro_off;
    const size_t seg1_end = ro_off + g->rodata_len;
    const size_t seg2_off = align_up(seg1_end, 0x1000);
    const uint64_t bss_va = base_va + seg2_off;

    patch_all_relocs(g, text_va, ro_va, bss_va, 0);

    uint8_t *img = (uint8_t *)calloc(1, seg1_end);
    /* Elf64_Ehdr (64 bytes) */
    img[0] = 0x7F; img[1] = 'E'; img[2] = 'L'; img[3] = 'F';
    img[4] = 2; /* ELFCLASS64 */
    img[5] = 1; /* ELFDATA2LSB */
    img[6] = 1; /* EV_CURRENT */
    put_u16(img + 16, 2);      /* ET_EXEC */
    put_u16(img + 18, 62);     /* EM_X86_64 */
    put_u32(img + 20, 1);      /* EV_CURRENT */
    put_u64(img + 24, text_va); /* e_entry */
    put_u64(img + 32, 64);     /* e_phoff */
    put_u16(img + 52, 64);     /* e_ehsize */
    put_u16(img + 54, 56);     /* e_phentsize */
    put_u16(img + 56, 2);      /* e_phnum */

    /* Phdr 0: PT_LOAD R|X (headers + .text + .rodata) */
    uint8_t *ph0 = img + 64;
    put_u32(ph0 + 0, 1);           /* PT_LOAD */
    put_u32(ph0 + 4, 5);           /* PF_R | PF_X */
    put_u64(ph0 + 8, 0);           /* p_offset */
    put_u64(ph0 + 16, base_va);    /* p_vaddr */
    put_u64(ph0 + 24, base_va);    /* p_paddr */
    put_u64(ph0 + 32, seg1_end);   /* p_filesz */
    put_u64(ph0 + 40, seg1_end);   /* p_memsz */
    put_u64(ph0 + 48, 0x1000);     /* p_align */

    /* Phdr 1: PT_LOAD R|W (.bss zero-filled) */
    uint8_t *ph1 = img + 64 + 56;
    put_u32(ph1 + 0, 1);           /* PT_LOAD */
    put_u32(ph1 + 4, 6);           /* PF_R | PF_W */
    put_u64(ph1 + 8, seg2_off);    /* p_offset */
    put_u64(ph1 + 16, bss_va);     /* p_vaddr */
    put_u64(ph1 + 24, bss_va);     /* p_paddr */
    put_u64(ph1 + 32, 0);          /* p_filesz */
    put_u64(ph1 + 40, BSS_TOTAL_SIZE); /* p_memsz */
    put_u64(ph1 + 48, 0x1000);

    memcpy(img + text_off, g->text, g->text_len);
    if (g->rodata_len > 0) memcpy(img + ro_off, g->rodata, g->rodata_len);

    FILE *f = fopen(out_path, "wb");
    if (!f) { free(img); return false; }
    size_t nw = fwrite(img, 1, seg1_end, f);
    fclose(f);
    free(img);
    if (nw != seg1_end) return false;

#ifndef _WIN32
    chmod(out_path, 0755);
#endif

    if (res) {
        res->ok = true;
        res->code_bytes = g->text_len;
        res->file_bytes = seg1_end;
    }
    return true;
}

/* Construye un ejecutable Windows x86-64 PE32+ (.exe) con consola CUI e Import Table
 * minima apuntando a KERNEL32.DLL (ExitProcess, GetStdHandle, WriteFile, ReadFile, Sleep, GetTickCount64) */
static bool write_pe64(Cg *g, const char *out_path, TpCodegenResult *res) {
    static const char *k32_funcs[IAT_COUNT] = {
        "ExitProcess", "GetStdHandle", "WriteFile", "ReadFile", "Sleep", "GetTickCount64"
    };
    const uint64_t image_base = 0x00400000ULL;
    const size_t hdr_raw_sz = 0x400;
    const size_t text_rva = 0x1000;
    const size_t text_raw_sz = align_up(g->text_len, 0x200);
    const size_t rdata_rva = text_rva + align_up(g->text_len > 0 ? g->text_len : 1, 0x1000);

    /* Layout inside .rdata: [rodata padded to 8] [ImportDesc(40)] [ILT(56)] [IAT(56)] ["KERNEL32.DLL\0"] [Hint/Names...] */
    const size_t ro_sz_aligned = align_up(g->rodata_len, 8);
    const size_t idesc_off = ro_sz_aligned;
    const size_t ilt_off = idesc_off + 40;
    const size_t iat_off = ilt_off + 8 * (IAT_COUNT + 1);
    const size_t dll_name_off = iat_off + 8 * (IAT_COUNT + 1);
    const char *dll_name = "KERNEL32.DLL";
    size_t cur_off = dll_name_off + align_up(strlen(dll_name) + 1, 2);
    size_t hn_offs[IAT_COUNT];
    for (int i = 0; i < IAT_COUNT; i++) {
        hn_offs[i] = cur_off;
        cur_off += align_up(2 + strlen(k32_funcs[i]) + 1, 2);
    }
    const size_t rdata_vsz = cur_off;
    const size_t rdata_raw_sz = align_up(rdata_vsz, 0x200);
    const size_t bss_rva = rdata_rva + align_up(rdata_vsz, 0x1000);

    patch_all_relocs(
        g,
        image_base + text_rva,
        image_base + rdata_rva,
        image_base + bss_rva,
        image_base + rdata_rva + iat_off);

    const size_t text_file_off = hdr_raw_sz;
    const size_t rdata_file_off = text_file_off + text_raw_sz;
    const size_t total_file_sz = rdata_file_off + rdata_raw_sz;

    uint8_t *img = (uint8_t *)calloc(1, total_file_sz);
    /* DOS Header */
    img[0] = 'M'; img[1] = 'Z';
    put_u32(img + 0x3C, 0x80); /* e_lfanew */

    /* PE Signature + COFF FileHeader */
    uint8_t *pe = img + 0x80;
    pe[0] = 'P'; pe[1] = 'E'; pe[2] = 0; pe[3] = 0;
    put_u16(pe + 4, 0x8664); /* AMD64 */
    put_u16(pe + 6, 3);      /* 3 sections (.text, .rdata, .bss) */
    put_u16(pe + 20, 240);   /* SizeOfOptionalHeader */
    put_u16(pe + 22, 0x0023); /* RELOCS_STRIPPED | EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE */

    /* Optional Header (PE32+) */
    uint8_t *opt = pe + 24;
    put_u16(opt + 0, 0x020B); /* PE32+ */
    opt[2] = 1;
    put_u32(opt + 4, (uint32_t)text_raw_sz);
    put_u32(opt + 8, (uint32_t)rdata_raw_sz);
    put_u32(opt + 12, BSS_TOTAL_SIZE);
    put_u32(opt + 16, (uint32_t)text_rva); /* AddressOfEntryPoint */
    put_u32(opt + 20, (uint32_t)text_rva); /* BaseOfCode */
    put_u64(opt + 24, image_base);
    put_u32(opt + 32, 0x1000); /* SectionAlignment */
    put_u32(opt + 36, 0x200);  /* FileAlignment */
    put_u16(opt + 40, 6); put_u16(opt + 48, 6); /* OS & Subsys 6.0 */
    put_u32(opt + 56, (uint32_t)(bss_rva + align_up(BSS_TOTAL_SIZE, 0x1000))); /* SizeOfImage */
    put_u32(opt + 60, (uint32_t)hdr_raw_sz);
    put_u16(opt + 68, 3); /* IMAGE_SUBSYSTEM_WINDOWS_CUI */
    put_u64(opt + 72, 0x100000); put_u64(opt + 80, 0x10000);
    put_u64(opt + 88, 0x100000); put_u64(opt + 96, 0x1000);
    put_u32(opt + 108, 16); /* NumberOfRvaAndSizes */
    /* DataDirectory[1] = Import Table */
    put_u32(opt + 112 + 8, (uint32_t)(rdata_rva + idesc_off));
    put_u32(opt + 112 + 12, 40);
    /* DataDirectory[12] = IAT */
    put_u32(opt + 112 + 12 * 8, (uint32_t)(rdata_rva + iat_off));
    put_u32(opt + 112 + 12 * 8 + 4, 8 * (IAT_COUNT + 1));

    /* Section Headers */
    uint8_t *sh = opt + 240;
    memcpy(sh + 0, ".text", 5);
    put_u32(sh + 8, (uint32_t)g->text_len);
    put_u32(sh + 12, (uint32_t)text_rva);
    put_u32(sh + 16, (uint32_t)text_raw_sz);
    put_u32(sh + 20, (uint32_t)text_file_off);
    put_u32(sh + 36, 0x60000020); /* CNT_CODE | MEM_EXECUTE | MEM_READ */

    sh += 40;
    memcpy(sh + 0, ".rdata", 6);
    put_u32(sh + 8, (uint32_t)rdata_vsz);
    put_u32(sh + 12, (uint32_t)rdata_rva);
    put_u32(sh + 16, (uint32_t)rdata_raw_sz);
    put_u32(sh + 20, (uint32_t)rdata_file_off);
    put_u32(sh + 36, 0x40000040); /* CNT_INITIALIZED_DATA | MEM_READ */

    sh += 40;
    memcpy(sh + 0, ".bss", 4);
    put_u32(sh + 8, BSS_TOTAL_SIZE);
    put_u32(sh + 12, (uint32_t)bss_rva);
    put_u32(sh + 16, 0);
    put_u32(sh + 20, 0);
    put_u32(sh + 36, 0xC0000080); /* CNT_UNINITIALIZED_DATA | MEM_READ | MEM_WRITE */

    /* Copy sections */
    memcpy(img + text_file_off, g->text, g->text_len);
    uint8_t *rd = img + rdata_file_off;
    if (g->rodata_len > 0) memcpy(rd, g->rodata, g->rodata_len);
    put_u32(rd + idesc_off + 0, (uint32_t)(rdata_rva + ilt_off));
    put_u32(rd + idesc_off + 12, (uint32_t)(rdata_rva + dll_name_off));
    put_u32(rd + idesc_off + 16, (uint32_t)(rdata_rva + iat_off));
    memcpy(rd + dll_name_off, dll_name, strlen(dll_name) + 1);
    for (int i = 0; i < IAT_COUNT; i++) {
        uint64_t rva = (uint64_t)(rdata_rva + hn_offs[i]);
        put_u64(rd + ilt_off + (size_t)i * 8, rva);
        put_u64(rd + iat_off + (size_t)i * 8, rva);
        memcpy(rd + hn_offs[i] + 2, k32_funcs[i], strlen(k32_funcs[i]) + 1);
    }

    FILE *f = fopen(out_path, "wb");
    if (!f) { free(img); return false; }
    size_t nw = fwrite(img, 1, total_file_sz, f);
    fclose(f);
    free(img);
    if (nw != total_file_sz) return false;

    if (res) {
        res->ok = true;
        res->code_bytes = g->text_len;
        res->file_bytes = total_file_sz;
    }
    return true;
}

/* Construye un ejecutable macOS x86-64 Mach-O (MH_EXECUTE) con segmentos __PAGEZERO,
 * __TEXT (__text + .rodata), __DATA (__bss zerofill) y punto de entrada via LC_UNIXTHREAD */
static bool write_macho64(Cg *g, const char *out_path, TpCodegenResult *res) {
    const uint64_t vm_base = 0x100000000ULL;
    const size_t text_off = 0x1000;
    const uint64_t text_va = vm_base + text_off;
    const size_t ro_off = text_off + align_up(g->text_len, 16);
    const uint64_t ro_va = vm_base + ro_off;
    const size_t file_sz = align_up(ro_off + g->rodata_len, 0x1000);
    const uint64_t data_va = vm_base + file_sz;

    patch_all_relocs(g, text_va, ro_va, data_va, 0);

    uint8_t *img = (uint8_t *)calloc(1, file_sz);
    /* mach_header_64 (32 bytes) */
    put_u32(img + 0, 0xFEEDFACFU); /* MH_MAGIC_64 */
    put_u32(img + 4, 0x01000007U); /* CPU_TYPE_X86_64 */
    put_u32(img + 8, 3);           /* CPU_SUBTYPE_X86_64_ALL */
    put_u32(img + 12, 2);          /* MH_EXECUTE */
    put_u32(img + 16, 4);          /* ncmds */
    /* sizeofcmds = 72 (__PAGEZERO) + 152 (__TEXT+sec) + 152 (__DATA+sec) + 184 (LC_UNIXTHREAD) = 560 */
    put_u32(img + 20, 560);
    put_u32(img + 24, 1); /* MH_NOUNDEFS */

    uint8_t *lc = img + 32;
    /* 1. LC_SEGMENT_64 __PAGEZERO (72) */
    put_u32(lc + 0, 0x19); put_u32(lc + 4, 72);
    memcpy(lc + 8, "__PAGEZERO", 10);
    put_u64(lc + 32, vm_base);
    lc += 72;

    /* 2. LC_SEGMENT_64 __TEXT + __text section (72 + 80 = 152) */
    put_u32(lc + 0, 0x19); put_u32(lc + 4, 152);
    memcpy(lc + 8, "__TEXT", 6);
    put_u64(lc + 24, vm_base); put_u64(lc + 32, file_sz);
    put_u64(lc + 40, 0);       put_u64(lc + 48, file_sz);
    put_u32(lc + 56, 7); put_u32(lc + 60, 5); /* R|X */
    put_u32(lc + 64, 1); /* nsects */
    lc += 72;
    memcpy(lc + 0, "__text", 6); memcpy(lc + 16, "__TEXT", 6);
    put_u64(lc + 32, text_va); put_u64(lc + 40, g->text_len);
    put_u32(lc + 48, (uint32_t)text_off); put_u32(lc + 52, 4);
    put_u32(lc + 64, 0x80000400U); /* S_ATTR_PURE_INSTRUCTIONS | SOME_INSTRUCTIONS */
    lc += 80;

    /* 3. LC_SEGMENT_64 __DATA + __bss section (152) */
    put_u32(lc + 0, 0x19); put_u32(lc + 4, 152);
    memcpy(lc + 8, "__DATA", 6);
    put_u64(lc + 24, data_va); put_u64(lc + 32, align_up(BSS_TOTAL_SIZE, 0x1000));
    put_u32(lc + 56, 7); put_u32(lc + 60, 3); /* R|W */
    put_u32(lc + 64, 1);
    lc += 72;
    memcpy(lc + 0, "__bss", 5); memcpy(lc + 16, "__DATA", 6);
    put_u64(lc + 32, data_va); put_u64(lc + 40, BSS_TOTAL_SIZE);
    put_u32(lc + 64, 1); /* S_ZEROFILL */
    lc += 80;

    /* 4. LC_UNIXTHREAD (184 bytes: cmd=5, cmdsize=184, flavor=4, count=42, rip at +16 + 16*8 = +144) */
    put_u32(lc + 0, 5); put_u32(lc + 4, 184);
    put_u32(lc + 8, 4); put_u32(lc + 12, 42);
    put_u64(lc + 16 + 16 * 8, text_va); /* rip */

    memcpy(img + text_off, g->text, g->text_len);
    if (g->rodata_len > 0) memcpy(img + ro_off, g->rodata, g->rodata_len);

    FILE *f = fopen(out_path, "wb");
    if (!f) { free(img); return false; }
    size_t nw = fwrite(img, 1, file_sz, f);
    fclose(f);
    free(img);
    if (nw != file_sz) return false;

#ifndef _WIN32
    chmod(out_path, 0755);
#endif

    if (res) {
        res->ok = true;
        res->code_bytes = g->text_len;
        res->file_bytes = file_sz;
    }
    return true;
}

TpTargetOS tp_default_target_os(void) {
#if defined(_WIN32)
    return TP_TARGET_WIN_PE64;
#elif defined(__APPLE__)
    return TP_TARGET_MACOS_MACH64;
#else
    return TP_TARGET_LINUX_ELF64;
#endif
}

const char *tp_target_os_name(TpTargetOS os) {
    switch (os) {
        case TP_TARGET_LINUX_ELF64: return "Linux x86-64 ELF64";
        case TP_TARGET_WIN_PE64:    return "Windows x86-64 PE64 (.exe)";
        case TP_TARGET_MACOS_MACH64:return "macOS x86-64 Mach-O";
        default:                    return "Auto";
    }
}

/* API publica del generador nativo: compila el IR a x86-64 y escribe el binario para target */
bool tp_emit_native_exe(const TpProgram *prog, TpTargetOS target, const char *out_path, TpCodegenResult *res) {
    if (res) memset(res, 0, sizeof(*res));
    if (!prog || !out_path || !*out_path) {
        if (res) snprintf(res->message, sizeof(res->message), "Invalid program or output path");
        return false;
    }
    if (target == TP_TARGET_AUTO) target = tp_default_target_os();

    Cg g;
    memset(&g, 0, sizeof(g));
    g.target = target;
    compile_program_to_x64(&g, prog);

    bool ok = false;
    if (target == TP_TARGET_LINUX_ELF64) ok = write_elf64(&g, out_path, res);
    else if (target == TP_TARGET_WIN_PE64) ok = write_pe64(&g, out_path, res);
    else if (target == TP_TARGET_MACOS_MACH64) ok = write_macho64(&g, out_path, res);

    if (res) {
        if (ok) {
            snprintf(res->message, sizeof(res->message),
                     "Built %s (%zu bytes machine code, %zu bytes executable)",
                     tp_target_os_name(target), res->code_bytes, res->file_bytes);
        } else {
            snprintf(res->message, sizeof(res->message), "Failed to write %s", out_path);
        }
    }

    free(g.text);
    free(g.rodata);
    free(g.relocs);
    free(g.ip_off);
    return ok;
}
