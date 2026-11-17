#ifndef FORMATTER_H
#define FORMATTER_H

#ifdef __cplusplus
extern "C" {
#endif

// Ejecuta el formateador de código CLI (itsuki fmt [archivos...] [--check])
int run_formatter(int argc, char* argv[]);

// Formatea una cadena de código fuente en memoria y retorna el texto formateado
char* itsuki_format_code(const char* source);

#ifdef __cplusplus
}
#endif

#endif // FORMATTER_H

