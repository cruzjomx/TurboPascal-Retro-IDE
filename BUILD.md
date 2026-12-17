# Compilación en C (Linux, Windows y macOS)

Todo el compilador (con generador directo a **código máquina x86-64** ELF64/PE64/Mach-O sin ensamblador ni enlazador externo), editor WordStar, máquina virtual, depurador e IDE retro está escrito en **C11 estándar** sin dependencias externas.

## Linux (GCC o Clang)
```bash
gcc -O2 -std=c11 -Wall -Wextra platform.c compiler.c vm.c editor.c codegen_x64.c main.c -lm -o tp
# o usando make:
make && make test
```

## macOS (Clang / Xcode Command Line Tools)
```bash
clang -O2 -std=c11 -Wall -Wextra platform.c compiler.c vm.c editor.c codegen_x64.c main.c -lm -o tp
./tp --self-test
```

## Windows (MinGW-w64 / GCC o MSVC)
Con **MinGW / MSYS2 / GCC**:
```bat
gcc -O2 -std=c11 -Wall -Wextra platform.c compiler.c vm.c editor.c codegen_x64.c main.c -o tp.exe
tp.exe --self-test
```
Con **Visual Studio (MSVC `cl`)**:
```bat
cl /O2 /W3 /Fe:tp.exe platform.c compiler.c vm.c editor.c codegen_x64.c main.c
tp.exe --self-test
```

## Uso
```bash
./tp                                  # Abrir IDE retro azul en terminal
./tp programa.pas                     # Abrir archivo en el IDE
./tp -c programa.pas                  # Compilar a ejecutable nativo en código máquina
./tp -c programa.pas -o app.exe --target windows   # Compilación cruzada a Windows PE64 (.exe)
./tp -c programa.pas -o app --target linux         # Compilación cruzada a Linux ELF64
./tp -c programa.pas -o app_mac --target macos     # Compilación cruzada a macOS Mach-O 64
./tp -c programa.pas --target bytecode             # Exportar bytecode (.tpc)
./tp -r programa.pas                  # Compilar y ejecutar directamente
./tp --self-test                      # Ejecutar pruebas automatizadas (VM + código máquina)
```
