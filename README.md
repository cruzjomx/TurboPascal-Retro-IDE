# Turbo Pascal 1.0 Retro IDE \& Native Compiler

A cross-platform **Turbo Pascal 1.0** inspired Integrated Development Environment, single-pass recursive-descent compiler, x86-64 native machine-code emitter, bytecode virtual machine, WordStar editor, and interactive debugger.

Designed to compile cleanly into a **single zero-dependency portable executable** on **Linux, Windows, and macOS** (C11), alongside a browser-based retro TUI and portable Node.js CLI.

**Credits:** 2026 JCV

---

## Key Features

- **Single-Pass Compiler + Two Execution Backends**
    - Fast recursive-descent Pascal compiler with accurate line/column error reporting (`Error 85: ";" expected`, etc.).
    - **Native x86-64 Machine-Code Generator** emitting standalone executables directly in **ELF64** (Linux), **PE64** **`.exe`** (Windows), and **Mach-O 64** (macOS) without external assemblers or linkers.
    - **Portable Bytecode VM (`.tpc`)** for instant execution, interactive stepping, `System` + `Crt` runtime support, and expression inspection.
- **Classic Retro TUI with Theme Toggle**
    - **Black background / white text** by default, with a one-click option (`Options -> Classic Blue Theme` / `Alt+B`) to switch back to the classic `#0000AA` Borland Blue palette.
    - Responsive layout \& terminal resize handling (`SIGWINCH`, Windows console polling, and `ResizeObserver` on Web).
    - Top dropdown menu bar, double-line window borders, dockable compiler/watch panel, context-sensitive bottom shortcut bar, and `Alt+F5` User Screen.
- **WordStar / Turbo Pascal Editor + Mouse Support**
    - Complete WordStar navigation (`^S`, `^D`, `^E`, `^X`, `^A`, `^F`, `^W`, `^Z`, `^R`, `^C`), quick commands (`^Q F/A/L/Y/S/D/R/C`), persistent block operations (`^K B/K/C/V/Y/H/S/D/R/W`), and multi-level Undo (`^U`).
    - Full **mouse support** (SGR 1006 / X10 / Windows Console \& browser): cursor placement, left-drag block selection, double-click word selection, wheel scrolling, vertical scrollbar navigation, gutter breakpoint toggles, clickable menus/shortcut bar, and right-click context menu.
- **Integrated Source-Level Debugger**
    - Toggle breakpoints (`Ctrl+F8` or click line gutter), **Step Over** (`F8`), **Trace Into** (`F7`), **Run to Cursor** (`F4`), **Program Reset** (`Ctrl+F2`), **Watches** (`Ctrl+F7`), **Evaluate/Modify** (`Ctrl+F4`), and **Call Stack** (`Ctrl+F3`).

---

## Language \& Standard Library Support

- **Structure \& Declarations:** `program`, `uses`, `const`, `type`, `var`, `procedure`, `function` (recursion, pass-by-value, and `var` pass-by-reference parameters).
- **Types:** `integer`, `real`, `boolean`, `char`, `string`, `array[a..b] of T` (including multidimensional), `record`, subranges, and enums.
- **Control Flow:** `begin..end`, `if..then..else`, `case..of..else` (including ranges `a..b`), `for..to/downto..do`, `while..do`, `repeat..until`, `with`, `exit`, `break`, `continue`.
- **Built-in** **`System`** **\&** **`Crt`** **Units:**
    - `Write`, `WriteLn`, `Read`, `ReadLn` (with `:width` and `:width:decimals` formatting)
    - `ClrScr`, `GotoXY`, `TextColor`, `TextBackground`, `KeyPressed`, `ReadKey`, `Delay`, `WhereX`, `WhereY`
    - `Inc`, `Dec`, `Length`, `Copy`, `Concat`, `Pos`, `UpCase`, `Ord`, `Chr`, `Str`, `Val`, `Abs`, `Sqr`, `Sqrt`, `Random`, `Randomize`, `Halt`

---

## Repository Structure

```
├── c-src/              # Standalone C11 implementation (zero external dependencies)
│   ├── compiler.c/h    # Single-pass recursive-descent Pascal compiler
│   ├── codegen_x64.c/h # Native x86-64 machine-code backend (ELF64 / PE64 / Mach-O)
│   ├── vm.c/h          # Stack/reference bytecode VM & debugger hooks
│   ├── editor.c/h      # WordStar editor buffer, block markers & Undo stack
│   ├── platform.c/h    # Cross-platform raw console, SIGWINCH, mouse & timers
│   ├── main.c          # Terminal TUI IDE, CLI driver & C11 self-test suite
│   ├── Makefile        # Cross-platform GNU Make build configuration
│   └── BUILD.md        # Platform-specific compiler notes
├── src/                # TypeScript core, Web Retro IDE & Node.js CLI
│   ├── compiler/       # Lexer, syntax highlighter, single-pass compiler & .tpc format
│   ├── vm/             # Bytecode interpreter & 80x25 Crt screen buffer
│   ├── editor/         # Headless WordStar state machine
│   ├── debugger/       # Breakpoints, stepping, watches & call stack inspection
│   ├── tui/            # React retro TUI, modal dialogs & User Screen
│   ├── cli/            # Portable terminal IDE & CLI entry point (tp.ts)
│   └── examples/       # Sample Pascal programs (HELLO, FACTORIAL, SNAKE_CRT, etc.)
└── tests/              # Automated compiler, VM, editor & debugger tests
```

---

## Building the C11 Native Binary (Zero Dependencies)

### Linux (GCC or Clang)

```
cd c-src
make && make test
# Or compile directly:
cc -O2 -std=c11 -Wall -Wextra -Wpedantic platform.c compiler.c vm.c editor.c codegen_x64.c main.c -lm -o tp
./tp --self-test
```

### macOS (Clang / Xcode CLT)

```
cd c-src
clang -O2 -std=c11 -Wall -Wextra -Wpedantic platform.c compiler.c vm.c editor.c codegen_x64.c main.c -lm -o tp
./tp --self-test
```

### Windows (MinGW-w64 / GCC or MSVC)

```
cd c-src
gcc -O2 -std=c11 -Wall -Wextra platform.c compiler.c vm.c editor.c codegen_x64.c main.c -o tp.exe
tp.exe --self-test
```

Using **Visual Studio (`cl`)**:

```
cd c-src
cl /O2 /W3 /Fe:tp.exe platform.c compiler.c vm.c editor.c codegen_x64.c main.c
tp.exe --self-test
```

---

## Usage (C11 Native Binary)

```
./tp                                        # Launch interactive terminal IDE
./tp program.pas                            # Open a Pascal source file in the IDE
./tp -c program.pas                         # Compile to native host executable
./tp -c program.pas -o app --target linux   # Cross-compile native Linux ELF64 binary
./tp -c program.pas -o app.exe --target windows # Cross-compile Windows PE64 (.exe)
./tp -c program.pas -o app_mac --target macos   # Cross-compile macOS Mach-O 64 binary
./tp -c program.pas --target bytecode       # Export portable .tpc bytecode
./tp -r program.pas                         # Compile and run directly in terminal
./tp --self-test                            # Run full C11 + x86-64 automated tests
```

---

---

## Keyboard \& Mouse Reference

| Shortcut | Action |
| --- | --- |
| `F1` / `F2` / `F3` | Help / Save / Open |
| `F9` / `Ctrl+F9` / `Alt+F9` | Compile / Run / Build Native Executable |
| `F8` / `F7` / `F4` / `Ctrl+F2` | Step Over / Trace Into / Run to Cursor / Reset |
| `Ctrl+F8` / `Ctrl+F7` / `Ctrl+F3` | Toggle Breakpoint / Add Watch / Call Stack |
| `F5` / `Alt+B` / `Alt+X` | Zoom Window / Classic Blue Theme / Exit |
| `Ctrl+K` + `B/K/C/V/Y/H/S/D` | Block Begin, End, Copy, Move, Delete, Hide, Save, Done |
| `Ctrl+Q` + `F/A/L/Y/S/D/R/C` | Find, Replace, Restore Line, Del EOL, Line/File Bounds |
| `Ctrl+S/D/E/X`, `Ctrl+A/F`, `Ctrl+Y`, `Ctrl+U` | WordStar Cursor Movement, Delete Line, Undo |
| Mouse Click / Drag / Wheel / Right-Click | Move Cursor, Select Block, Scroll, Gutter Breakpoints, Context Menu |
