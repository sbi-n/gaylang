// gay-lang inside of another program.
//
//     static gay_Value move(gay_VM* vm, const gay_Value* arguments, size_t count, void* game) {
//         movePlayer(game, gay_toNumber(arguments[0]), gay_toNumber(arguments[1]));
//         return gay_null();
//     }
//
//     gay_VM* vm = gay_open();
//     gay_define(vm, "게임.이동", "(x: 게이숫자, y: 게이숫자) => 보추", move, game);
//     if (!gay_run(vm, "main.gay")) puts(gay_error(vm));
//     gay_close(vm);
//
// All text is UTF-8. Functions that return a bool return false if they failed, and gay_error tells why.
// A program can have many VMs that know nothing of each other, but only one thread at a time may use the same one.

#ifndef GAYLANG_H
#define GAYLANG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(GAY_SHARED)
#ifdef gaylang_EXPORTS
#define GAY_API __declspec(dllexport)
#else
#define GAY_API __declspec(dllimport)
#endif
#elif defined(__GNUC__)
#define GAY_API __attribute__((visibility("default")))
#else
#define GAY_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gay_VM gay_VM;

// A value of a script. Copy it as you like, but do not change the bits.
// Whatever is not a number, a boolean or 보추 stays alive until your function returns that the script has called. Outside
// of such a function it stays until gay_close. gay_openScope and gay_keep can change that.
typedef struct gay_Value {
    uint64_t bits;
} gay_Value;

typedef enum gay_Type {
    GAY_NULL, // 보추
    GAY_BOOLEAN,
    GAY_NUMBER,
    GAY_STRING,
    GAY_BUFFER,
    GAY_TABLE,
    GAY_FUNCTION,
    GAY_OBJECT // of a 게익체
} gay_Type;

// ─── The VM ────────────────────────────────────────────────

// Returns NULL if there is not enough memory.
GAY_API gay_VM* gay_open(void);
GAY_API void gay_close(gay_VM* vm);

// Every file that runs after this becomes machine code, as if it began with `#게이티브`.
GAY_API void gay_useNative(gay_VM* vm);

// Your function gets every line that a script prints. Without one, they go to the standard output.
typedef void (*gay_Print)(void* context, const char* line, size_t length);
GAY_API void gay_onPrint(gay_VM* vm, gay_Print print, void* context);

// Why the last function failed, with the place in the script. After a gay_run without errors, its warnings or "".
// The text is valid until you call the next function of the VM.
GAY_API const char* gay_error(const gay_VM* vm);

// ─── Scripts ───────────────────────────────────────────────

// Compiles a file and runs it, each time from the start. What it imports only runs the first time.
// Not possible while a script is running.
GAY_API bool gay_run(gay_VM* vm, const char* path);

// Adds a file that exists only in memory, or replaces it. It can only import other files in memory, and never sees the
// disk. gay_run looks there first.
GAY_API bool gay_addFile(gay_VM* vm, const char* path, const char* text);

// Everything that the file exports becomes known to all files that run later, and to the types in gay_define. Runs the
// file if that has not happened yet.
GAY_API bool gay_share(gay_VM* vm, const char* path);

// Gets something that a file exports, for example a function to call. The type is written as in a script. If it does
// not fit, this fails. NULL takes everything.
GAY_API bool gay_getExport(gay_VM* vm, const char* path, const char* name, const char* type, gay_Value* value);

// Calls a function. The VM checks the arguments. result gets what the function returns, or if it fails, what it threw.
// It can be NULL.
GAY_API bool gay_call(gay_VM* vm, gay_Value function, const gay_Value* arguments, size_t count, gay_Value* result);

// Ends the running gay_run or gay_call: the script fails at its next call or the next round of a loop, and cannot handle
// that. If nothing is running, nothing happens. This is the only function for other threads and for signal handlers.
GAY_API void gay_stop(gay_VM* vm);

// ─── Names for the scripts ─────────────────────────────────

// Your side of a function. The arguments always have the types that it was defined with, and there are always as many:
// what the script left out is 보추. Only the contents of tables are not checked.
typedef gay_Value (*gay_Function)(gay_VM* vm, const gay_Value* arguments, size_t count, void* context);

// Adds a function to all files that run later. A name like "게임.이동" puts it into a library. A name that exists is
// replaced, even one like `print`. Not possible while a script is running, just like gay_defineValue.
GAY_API bool gay_define(gay_VM* vm, const char* name, const char* type, gay_Function function, void* context);
GAY_API bool gay_defineValue(gay_VM* vm, const char* name, const char* type, gay_Value value);

// For `return gay_fail(vm, "...");` in your function: the script gets this error. With NULL, it is the one that the last
// function failed with.
GAY_API gay_Value gay_fail(gay_VM* vm, const char* message);

// ─── Values ────────────────────────────────────────────────

GAY_API gay_Type gay_typeOf(gay_Value value);

GAY_API gay_Value gay_null(void);
GAY_API gay_Value gay_boolean(bool value);
GAY_API gay_Value gay_number(double value);
GAY_API gay_Value gay_string(gay_VM* vm, const char* text);
GAY_API gay_Value gay_stringOfLength(gay_VM* vm, const char* text, size_t length);
GAY_API gay_Value gay_table(gay_VM* vm);
// A 게이버퍼 with a copy of the bytes, or with zeros if bytes is NULL
GAY_API gay_Value gay_buffer(gay_VM* vm, const void* bytes, size_t length);

// Like a condition in a script: only 구라 and 보추 are false.
GAY_API bool gay_toBoolean(gay_Value value);
// 0 if it is not a number
GAY_API double gay_toNumber(gay_Value value);
// Any value as `print` shows it, with a zero byte at the end. length can be NULL. The text lives as long as a value that
// you get now.
GAY_API const char* gay_toString(gay_VM* vm, gay_Value value, size_t* length);
// The bytes of a 게이버퍼 themselves: you and the script see what the other one writes. They stay in the same place as long
// as the value is alive. NULL if it is something else. length can be NULL.
GAY_API void* gay_toBytes(gay_Value value, size_t* length);

// ─── Tables and objects ────────────────────────────────────

// The value at a key, or 보추 if there is none. gay_getField is for names. Objects also have their methods there, which
// take the object as the first argument.
GAY_API gay_Value gay_get(gay_VM* vm, gay_Value table, gay_Value key);
GAY_API gay_Value gay_getField(gay_VM* vm, gay_Value table, const char* name);
// 보추 deletes the key.
GAY_API bool gay_set(gay_VM* vm, gay_Value table, gay_Value key, gay_Value value);
GAY_API bool gay_setField(gay_VM* vm, gay_Value table, const char* name, gay_Value value);

// Like `len`: the number of values in a table, of characters in a string, or of bytes in a 게이버퍼
GAY_API size_t gay_length(gay_Value value);

// Goes through a table. No key may be added meanwhile.
//     gay_Value position = gay_null(), key, value;
//     while (gay_next(vm, table, &position, &key, &value)) { ... }
GAY_API bool gay_next(gay_VM* vm, gay_Value table, gay_Value* position, gay_Value* key, gay_Value* value);

// ─── How long values live ──────────────────────────────────

// The values that you get between the two only live until gay_closeScope. For a loop, and for calls from the outside.
GAY_API size_t gay_openScope(gay_VM* vm);
GAY_API void gay_closeScope(gay_VM* vm, size_t scope);

// Keeps a value alive until gay_release, for example a function that you call later.
GAY_API gay_Value gay_keep(gay_VM* vm, gay_Value value);
GAY_API void gay_release(gay_VM* vm, gay_Value value);

#ifdef __cplusplus
}
#endif

#endif
