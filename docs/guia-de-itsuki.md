# Itsuki

Itsuki es un lenguaje compilado que genera ensamblador nativo x86-64/x86-32. Su sintaxis es familiar si venís de C o C++, pero con keywords propias (`func`, `var`, `namespace` explícito) e interoperabilidad directa con C.

> Esta guía asume que ya sabés programar.

```itsuki
#include <fundamental.huki>

func main() -> void {
    printf("¡Hola, Itsuki!\n");
}
```

Compilalo y ejecutalo con el CLI:

```bash
itsuki run hola.suki        # compila y ejecuta
itsuki build hola.suki -o hola  # genera un binario
itsuki fmt .                    # formatea el codigo fuente del proyecto
```

## Comentarios

```itsuki
// Comentario de una línea.

/* Comentario
   multilínea. */
```

## Variables y constantes

Las variables se declaran con `var`, las constantes con `const`:

```itsuki
var x: int = 10;        // declaración con tipo explícito
var y = 20;             // inferida a partir del valor inicial
const MAX: int = 100;   // constante
var f: float = 3.14f;   // sufijo f para float
var d: double = 2.718281828;
var c: char = 'A';
var ok: bool = true;
var nada: int* = null;   // null, NULL y nullptr son equivalentes
```

## Interpolación de Cadenas (f"...")

Las cadenas interpoladas permiten incrustar variables o expresiones directamente entre llaves `{}`:

```itsuki
var nombre = "Itsuki";
var version = 6;
var mensaje = f"Bienvenido a {nombre} v{version}!";
println(mensaje);
println(f"Interpolado directo: {nombre} ({version})");
```

## Tipos primitivos

| Enteros | Flotantes | Otros |
| --- | --- | --- |
| `int8`, `int16`, `int`, `int64` | `float` (SSE2) | `char` |
| `uint8`, `uint16`, `uint32`, `uint64` | `double` | `bool`, `void`, `string` |
| `unsigned`, `unsigned int`, `unsigned long` | `unsigned float` | `long`, `short` |

### Soporte para `unsigned`

Itsuki cuenta con la palabra clave `unsigned`, compatible tanto en forma aislada como en combinación con tipos estándar:

```itsuki
var u: unsigned = 100;              // equivalente a unsigned int / uint32 (32 bits)
var a: unsigned int = 4000000000;   // uint32 (32 bits sin signo)
var b: unsigned long = 12000000000; // uint64 (64 bits sin signo)
var c: unsigned short = 50000;      // uint16 (16 bits sin signo)
var d: unsigned char = 250;         // uint8 (8 bits sin signo)
var f: unsigned float = 3.14159f;   // float de precisión simple
```

Las operaciones con tipos sin signo aplican aritmética sin signo nativa en ensamblador x86-64 (saltos `ja`/`jb`/`jae`/`jbe`, divisiones lógicas `divq`/`divl`, desplazamientos lógicos `shrl`/`shrq` y formato `%u`/`%llu` en interpolación de cadenas).

Literales numéricos: decimales (`42`), hexadecimales (`0xFF`), flotantes con punto, notación científica (`1e10`) y sufijo `f` (`1.5f`).

## Operadores

```itsuki
// Aritméticos
a + b;
a - b;
a * b;
a / b;
a % b;

a++;
a--;
++a;
--a;

// Comparación
a == b;
a != b;
a < b;
a > b;
a <= b;
a >= b;

// Lógicos
a && b;
a || b;
!a;

// Bit a bit
a & b;
a | b;
a ^ b;
~a;
a << b;
a >> b;

// Asignación
x = b;
x += b;
x -= b;
x *= b;
x /= b;
x %= b;
x &= b;
x |= b;
x ^= b;
x <<= b;
x >>= b;

// Otros
a ? b : c;      // condicional ternario
obj->campo;     // acceso en puntero a struct
ns::nombre;     // resolución de namespace
```

## Estructuras de control

```itsuki
// Condicionales: if / else if / else
if (x > 10) {
    printf("grande\n");
} else if (x > 5) {
    printf("medio\n");
} else {
    printf("chico\n");
}

// while
while (x > 0) {
    x--;
}

// do-while: el cuerpo se ejecuta al menos una vez
do {
    x++;
} while (x < 10);

// for clásico de C: init; condición; actualización
for (var i: int = 0; i < 10; i++) {
    printf("%d\n", i);
}

// switch / case / default
switch (x) {
    case 1:
        printf("uno\n");
        break;
    case 2:
    case 3:
        printf("dos o tres\n");
        break;
    default:
        printf("otro\n");
        break;
}

// break y continue
while (true) {
    if (x == 5) break;
    if (x % 2 == 0) continue;
    x++;
}
```

## Funciones

Se declaran con `func`; el tipo de retorno se indica con `->`. El tipo por defecto de retorno es `void`:

```itsuki
func sumar(a: int, b: int) -> int {
    return a + b;
}

func saludar() -> void {
    printf("hola\n");
}

// Prototipo (declaración sin cuerpo) — típico en archivos .huki
func restar(a: int, b: int) -> int;

// Retorno múltiple de valores (Tuplas)
func dividir(a: int, b: int) -> (int, bool) {
    if (b == 0) return (0, false);
    return (a / b, true);
}

// Desempaquetado en variables:
var (cociente, ok) = dividir(42, 6);
(cociente, ok) = (10, true); // reasignación múltiple

// Modificadores
inline func duplicar(x: int) -> int { return x * 2; }
static func contador() -> int { ... }
extern func de_c(x: int) -> int;   // definida en otro lado (interop C)
```

## Punteros y arreglos

Sintaxis tipo C:

```itsuki
var p: int* = &x;         // puntero y dirección
var y: int = *p;          // desreferencia
var matriz: int**;        // puntero doble

var nums: int[10];        // arreglo de tamaño fijo
nums[0] = 1;

var tam: int[constante];  // el tamaño puede ser una constante de enum
```

### Comprobación de límites (Bounds Checking)

Itsuki cuenta con verificación de límites en arreglos tanto en tiempo de compilación como en tiempo de ejecución:

- **En tiempo de compilación**: Si se intenta indexar un arreglo de tamaño fijo con una constante fuera de rango (ej. `nums[10]` o `nums[-1]` en un arreglo de 10 elementos), el analizador semántico detiene la compilación y emite un diagnóstico detallado con la línea exacta y sugerencia de solución.
- **En tiempo de ejecución**: En compilaciones normales (sin `-O3`), los accesos con variables dinámicas (`nums[i]`) se validan mediante una única instrucción de comparación sin signo (`cmp $bound, %reg` + `jb`). Si el índice está fuera del rango válido (`0 <= i < bound`), el programa aborta inmediatamente con un mensaje descriptivo:
  ```text
  [Itsuki Panic] Indice fuera de rango en app.suki:15:
    Acceso a nums[12], pero el arreglo solo tiene 10 elementos.
  ```
- **Modo alto rendimiento (`-O3`)**: Al compilar con bandera de optimización `-O3`, las comprobaciones en tiempo de ejecución se omiten al 100% para lograr rendimiento nativo puro y cero sobrecarga de CPU.

## struct, union, enum y typedef

```itsuki
struct Punto {
    var x: int;
    var y: int;
};

struct Punto origen;              // uso
func mover(p: struct Punto*) -> void;  // tipo struct en firma

union Dato {
    var como_int: int;
    var como_float: float;
};

enum Color {
    ROJO, VERDE, AZUL            // constantes evaluadas en compile-time
};

enum Niveles {
    BAJO = 1,
    MEDIO = 5,
    ALTO = 10
};

typedef int entero;               // alias de tipo
typedef struct Punto Punto_t;
var z: entero = 3;
```

## Namespaces

Todo lo declarado vive en namespaces; el acceso es con `::`:

```itsuki
namespace geometria {
    struct Punto { var x: int; var y: int; };
    func origen() -> struct Punto;
}

var p: geometria::Punto;
geometria::origen();

// using importa los nombres al scope actual
using geometria::Punto;
var q: Punto;

// Encadenado
var s: fundamental::string;
```

## Clases, Herencia y Polimorfismo

Itsuki soporta orientación a objetos completa con herencia, especificadores de acceso (`public`, `private`, `protected`) y polimorfismo dinámico en tiempo de ejecución (mediante tablas virtuales / VTables y punteros `__vptr`):

- **Operador `:-:`**: define la relación de herencia entre clases (e.g., `class Perro :-: Animal`), evitando ambigüedades con el `:` utilizado en anotaciones de tipo (`var x: int;`).
- **`virtual`**: declara un método dinámicamente despachable en la clase base.
- **`override`**: indica explícitamente que la clase derivada sobrescribe un método virtual (se acepta tanto como prefijo `override func ...` como sufijo `func ... override`).
- **Despacho dinámico**: al invocar un método virtual a través de un puntero a la clase base (`var a: Animal* = &perro; a->sonido();`), se ejecuta la implementación de la clase concreta real instanciada.

```itsuki
#include <fundamental.huki>

class Animal {
public:
    virtual func sonido() -> void {
        println("Animal: sonido generico");
    }

    virtual func moverse() -> void {
        println("Animal: se mueve");
    }
};

class Perro :-: Animal {
public:
    // Sobrescritura con prefijo override
    override func sonido() -> void {
        println("Perro: guau guau!");
    }

    // Sobrescritura con sufijo override
    func moverse() -> void override {
        println("Perro: corre a 4 patas");
    }
};

class Gato :-: Animal {
public:
    override func sonido() -> void {
        println("Gato: miau miau!");
    }
    // moverse() no se sobrescribe; hereda directamente la implementacion de Animal
};

func hacer_sonar(a: Animal*) -> void {
    a->sonido();  // Despacho polimorfico dinamico (VTable)
    a->moverse();
}

func main() -> int {
    var p: Perro;
    var g: Gato;

    var ptr: Animal* = &p;
    hacer_sonar(ptr); // Ejecuta Perro::sonido y Perro::moverse

    ptr = &g;
    hacer_sonar(ptr); // Ejecuta Gato::sonido y Animal::moverse

    return 0;
}
```

## Templates

Genéricos estilo C++, instanciados en compile-time:

```itsuki
template <typename T>
struct Par {
    var primero: T;
    var segundo: T;
};

var par: Par<int>;      // instancia con tipo concreto

template <typename T>
func primero_de(p: Par<T>*) -> T {
    return p->primero;
}
```

## Ensamblador en línea

```itsuki
__asm__ ("mov rax, 42");
```

Para interoperar con C, usá `extern func` (definida en otro lado) o incluí `c.huki`, que expone la libc:

```itsuki
extern func version_c() -> int;

#include <c.huki>
func main() -> void {
    var f: void* = fopen("datos.txt", "r");
    fclose(f);
}
```

## Módulos y archivos de cabecera (.huki)

Los headers de Itsuki usan la extensión **`.huki`** y se incluyen con `#include`. Las implementaciones van en `.suki`:

```itsuki
// matematicas.huki — solo declaraciones
#pragma once
#include <fundamental.huki>

namespace matematicas {
    func es_primo(n: int) -> int;
}
```

```itsuki
// matematicas.suki — implementación
#include "matematicas.huki"

namespace matematicas {
    func es_primo(n: int) -> int {
        if (n < 2) { return 0; }
        for (var i: int = 2; i * i <= n; i++) {
            if (n % i == 0) { return 0; }
        }
        return 1;
    }
}
```

Headers estándar que trae la instalación (en `lib/`):

- **`fundamental.huki`** — core: memoria (`malloc`, `free`), strings estilo C (`strlen`, `strcmp`), conversión (`atoi`, `itoa`), matemática básica (`abs`, `min`, `max`, `sqrt`), E/S (`printf`, `getchar`), archivos (`file_read_all`, `file_write_all`) y el struct dinámico `Vector`.
- **`math.huki`** — matemática extendida en el namespace `math`: `pow`, `gcd`, `factorial`, `is_prime`, constantes escaladas (`PI_APPROX`), trigonometría entera.
- **`string.huki`** — strings dinámicos tipo "clase": `struct String`, `string_new`, `string_append`, `string_equals`, `string_c_str`.
- **`c.huki`** — binding directo a la libc vía `extern "C"`: `fopen`, `fread`, `sprintf`, `system`, `getenv`, `qsort`.

Además existe `#import`, que el gestor de paquetes integrado resuelve desde GitHub.

```itsuki
#include <fundamental.huki>   // header local de la instalación
#include "mi_modulo.huki"     // header propio del proyecto
#import "usuario/repo"        // paquete remoto vía gestor integrado
```

## Optimizaciones de Rendimiento del Compilador

Itsuki incorpora un backend generador de código con optimizaciones automáticas de nivel de producción:

1. **Tail Call Optimization (TCO - Optimización de Llamada Terminal)**:
   - Cuando una función se invoca a sí misma en posición de retorno (`return func(...)`), el compilador reutiliza el marco de pila actual actualizando los parámetros y saltando a la etiqueta de entrada de la función en lugar de realizar una llamada `call` nueva.
   - **Consumo de pila $O(1)$**: Permite recursiones profundas (millones de iteraciones) a velocidad de bucle nativo sin desbordamiento de pila (*stack overflow*).

2. **Reducción de Fuerza Aritmética (Strength Reduction)**:
   - Las divisiones y módulos enteros entre potencias de 2 (`/ 2^k`, `% 2^k`) se transforman automáticamente en desplazamientos aritméticos (`sarq`/`sarl`) y máscaras de bits (`andq`/`andl`) con compensación de signo, reemplazando la costosa instrucción `idiv` (~40 ciclos) por operaciones de un solo ciclo.
   - Aplica a expresiones binarias y a operadores de asignación compuesta (`*=`, `/=`, `%=`) tanto en variables locales como globales.

3. **Desenrollado de Bucles (Loop Unrolling)**:
   - Al compilar con `-O2` o `-O3`, los bucles pequeños de conteo constante (`for (var i = 0; i < N; i++)` con $1 \le N \le 4$) y sin saltos de control se desenrollan en código lineal directo, eliminando bifurcaciones y penalizaciones de predicción de salto.

4. **Optimizador Peephole Avanzado**:
   - **Eliminación de Push/Pop en Expresiones Binarias**: Convierte secuencias de evaluación `pushq %rax` / `popq %rcx` en transferencias directas de registros `movq %rax, %rcx`, ahorrando accesos a memoria de pila.
   - **Dead Store Elimination (DSE)**: Suprime escrituras redundantes a variables de memoria si son sobrescritas inmediatamente.
   - **Jump Forwarding (Aplanamiento de Trampolines)**: Detecta y redirige saltos intermedios directos a su etiqueta final, minimizando saltos en cascada.

5. **Asignación de Registros (Register Allocation con `%rbx` y `%r12`)**:
   - Asigna variables locales de alta frecuencia (contadores de bucle y acumuladores) directamente a registros preservados (*callee-saved*: `%ebx`/`%rbx` y `%r12d`/`%r12`), eliminando por completo el tráfico de lectura/escritura a la pila durante la ejecución de bucles.
   - Preserva y restaura de forma transparente el valor de los registros en el prólogo y epílogo de la función respetando la ABI de x86_64.

6. **Movimiento de Código Invariante de Bucles (LICM - Loop-Invariant Code Motion)**:
   - Detecta declaraciones de variables y cálculos dentro de bucles `for` y `while` cuyos operandos no cambian ni son mutados dentro del cuerpo del bucle, elevándolos (*hoisting*) automáticamente fuera del bucle para que se calculen exactamente una sola vez.

7. **Eliminación de Subexpresiones Comunes (CSE) y Simplificación Algebraica**:
   - Plegado recursivo de identidades algebraicas puras en tiempo de compilación: `(E) - (E) -> 0`, `(E) / (E) -> 1`, `(E) == (E) -> 1`, `(E) != (E) -> 0`, `(E) <= (E) -> 1`, etc.
   - Reutilización a nivel de bloque de expresiones idénticas calculadas previamente.

8. **Inlining Automático de Funciones Hoja (Leaf Function Auto-Inlining)**:
   - Al compilar con `-O2` o `-O3`, las funciones hoja pequeñas (sin llamadas a otras funciones, sin bucles y con $\le 5$ sentencias) se inlinean de forma automática, eliminando el coste de `call`/`ret` y los prólogos/epílogos de pila.

9. **Vectorización SIMD (SSE2 de 128 bits)**:
   - Rutinas nativas en tiempo de ejecución (`lib/runtime64.c` y `lib/runtime.s`) para procesar 4 enteros de 32 bits o 4 números flotantes de precisión simple por ciclo de instrucción:
     - `simd_add_i32`, `simd_sub_i32`, `simd_mul_i32`
     - `simd_add_f32`, `simd_sub_f32`, `simd_mul_f32`, `simd_dot_f32`, `simd_scale_f32`
   - Disponibles a través de `#include <fundamental.huki>`.

10. **Optimización de Cadenas Pequeñas (SSO - Small String Optimization)**:
    - La estructura `struct String` (`lib/string.huki`) incluye un búfer interno de 16 bytes (`char sso[16]`). Para cadenas de hasta 15 caracteres más terminador nulo, el búfer opera en la memoria de la propia estructura sin realizar asignaciones dinámicas `malloc`, acelerando radicalmente la manipulación de cadenas cortas.

11. **Inspección de Ensamblador Directo (`-S`)**:
   - Permite compilar y conservar el código fuente en ensamblador optimizado:
     ```bash
     itsuki -S programa.suki -o programa.s
     ```

## Diagnósticos

Los errores de sintaxis se reportan estilo Rust/Clang, con posición (línea/columna), el fragmento culpable subrayado y una sugerencia concreta ("coloca un punto y coma ';' al final de la instrucción").

## Listo

Tenés lo esencial. Para profundizar, el código fuente del compilador (en `linux/src/` o `windows/src/`) es la referencia final: `lexer.c` define todas las palabras clave, `parser.c` la gramática aceptada.