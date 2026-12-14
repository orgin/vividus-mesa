/* Forced include for the AmigaOS 4 (clib4) Mesa build: glibc types clib4 lacks. */
#ifndef OS4COMPAT_H
#define OS4COMPAT_H
typedef unsigned int uint;
typedef unsigned short ushort;
#endif

/* Thread-local storage compiled out: the rig serialises every call into Mesa (one library
 * lock, the caller's context bound first), so plain globals are right, and GCC's emulated
 * TLS would need pthread keys in tasks that are not clib4 threads. */
#define __thread
#define thread_local
#define _Thread_local
