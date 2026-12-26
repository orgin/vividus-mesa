/*
 * Copyright 2026 the Vividus virtualis authors
 * SPDX-License-Identifier: MIT
 *
 * The rig's mesa.library: Mesa with virgl in an AmigaOS library with the interface of
 * mesa.library's SDK (interfaces/mesa.xml, same vector order), so programs built for
 * kas1e's mesa.library run on it unchanged. A test library for the guest only.
 *
 * - C runtime: clib4. clib4 finds its per-process data through the calling process, and
 *   programs that are not clib4 programs (newlib) get its shared fallback data. Memory goes
 *   through the allocator here (exec memory, owned by the library), so Mesa's global state
 *   does not belong to whichever program called first; it frees foreign pointers through
 *   clib4.
 * - One library lock around every call. Mesa's current context lives in plain globals
 *   (thread-local storage is compiled out on AmigaOS); before a call, the calling task's
 *   context (from its MesaMakeCurrent) is made current again if another task ran last.
 * - Expunged only when nobody has it open, without tearing down Mesa's global state (its
 *   memory is left behind): a test library.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>
#include <proto/intuition.h>
#include <proto/graphics.h>

#include "mesa_library.h"
#include "amigaos_mesa.h"

typedef void (*glapi_proc)(void);
extern glapi_proc _mesa_glapi_get_proc_address(const char *name);

#define LIBNAME "mesa.library"
#define LOCKNAME "mesa.library virgl rig lock"
#define KEEP_MAGIC 0x4b454550u   /* "KEEP" */
#define VERSION 1
#define REVISION 106
#define VSTRING "mesa.library 1.106 (25.12.2026) virgl test rig\r\n"

/* Part of the shader disk cache key (virgl_screen.c): shaders cached by another build
 * of the library are never used. */
const char mesa_rig_build_id[] = VSTRING __DATE__ " " __TIME__;

/* globals the C runtime stubs and the frontend use */
struct Library *SysBase;
struct ExecIFace *IExec;
struct Library *DOSBase;
struct DOSIFace *IDOS;
struct Library *UtilityBase;
struct UtilityIFace *IUtility;
struct Library *IntuitionBase;
struct IntuitionIFace *IIntuition;
struct Library *GfxBase;
struct GraphicsIFace *IGraphics;
struct Library *Clib4Base;
struct Interface *IClib4;

static struct Library *libBase;
static BPTR libSeg;

/* ---- constructors (crtbegin.c / crtend.c bracket .ctors) ---- */

typedef void (*func_ptr)(void);
extern func_ptr *mesa_ctor_list(void);
extern func_ptr *mesa_ctor_end(void);
extern func_ptr __init_array_start[] __attribute__((weak));
extern func_ptr __init_array_end[] __attribute__((weak));

static void run_constructors(void)
{
   for (func_ptr *p = __init_array_start; p && p < __init_array_end; p++)
      (*p)();
   func_ptr *list = mesa_ctor_list(), *end = mesa_ctor_end();
   for (func_ptr *p = end - 1; p > list; p--) {
      if (*p && *p != (func_ptr)~0)
         (*p)();
   }
}

/* ---- memory: exec memory with a header, foreign pointers to clib4 ---- */

/* Blocks of up to SMALL_MAX bytes (16-byte alignment) come from free lists per 16-byte
 * size class, carved from 64 KB chunks of exec memory; larger or more aligned blocks get
 * their own AllocVecTags. AllocVecTags/FreeVec cost 12-30 us per pair on the guest, a free
 * list well under 1 us (allocbench, vividus-virtualis tests/). The lists are guarded by the library lock: a
 * caller inside a GL call already holds it (the usual case, no extra call); anyone else
 * takes it around the list operation. Chunks are never given back (the library's memory
 * is left behind on expunge anyway). ENV:MESA_RIG_SLOW_ALLOC=1 at library load: every
 * block from AllocVecTags, as before 1.95. */

#define MEM_MAGIC 0x4d455341u   /* "MESA" */
struct mem_head {
   uint32 magic;
   uint32 size;
   void *block;                 /* AllocVecTags block, NULL for a free-list block;
                                   the next free block while on a free list */
   uint32 cls;                  /* size class of a free-list block */
};

#define SMALL_MAX 1024
#define NCLASS (SMALL_MAX / 16)
#define CHUNK_SIZE 65536

static struct SignalSemaphore *lock;
/* what outlives a reload (see libInit) */
struct rig_persist {
   struct SignalSemaphore sem;
   uint32 magic;
   struct Library *clib4base;
   struct Interface *iclib4;
};
static struct mem_head *free_list[NCLASS + 1];
static uint8 *chunk_next;
static uint32 chunk_left;
static bool slow_alloc;
static struct {
   uint32 small, big, frees, chunks, locked;
} mem_count;

void *__real_malloc(size_t);
void __real_free(void *);
void *__real_realloc(void *, size_t);

/* true when the calling task holds the library lock (inside a GL call) */
static inline bool lock_held(void)
{
   return lock->ss_Owner == ((struct ExecBase *)SysBase)->ThisTask;
}

static void *small_alloc(uint32 size, bool clear)
{
   uint32 cls = size ? (size + 15) >> 4 : 1;
   bool take = !lock_held();
   if (take) {
      IExec->ObtainSemaphore(lock);
      mem_count.locked++;
   }
   struct mem_head *h = free_list[cls];
   if (h) {
      free_list[cls] = h->block;
   } else {
      uint32 need = sizeof(struct mem_head) + (cls << 4);
      if (chunk_left < need) {
         chunk_next = IExec->AllocVecTags(CHUNK_SIZE, AVT_Type, MEMF_SHARED, TAG_DONE);
         chunk_left = chunk_next ? CHUNK_SIZE : 0;
         mem_count.chunks++;
      }
      if (chunk_left >= need) {
         h = (struct mem_head *)chunk_next;
         chunk_next += need;
         chunk_left -= need;
      }
   }
   mem_count.small++;
   if (take)
      IExec->ReleaseSemaphore(lock);
   if (!h)
      return NULL;
   h->magic = MEM_MAGIC;
   h->size = size;
   h->block = NULL;
   h->cls = cls;
   if (clear)
      memset(h + 1, 0, size);
   return h + 1;
}

static void small_free(struct mem_head *h)
{
   if (!lock)                    /* after the expunge: left behind with the rest */
      return;
   bool take = !lock_held();
   if (take)
      IExec->ObtainSemaphore(lock);
   h->magic = 0;
   h->block = free_list[h->cls];
   free_list[h->cls] = h;
   mem_count.frees++;
   if (take)
      IExec->ReleaseSemaphore(lock);
}

static void *mem_alloc(size_t size, size_t align, bool clear)
{
   if (align <= 16 && size <= SMALL_MAX && lock && !slow_alloc)
      return small_alloc(size, clear);
   if (align < 16)
      align = 16;
   mem_count.big++;
   uint8 *block = IExec->AllocVecTags(size + align + sizeof(struct mem_head),
                                      AVT_Type, MEMF_SHARED,
                                      clear ? AVT_ClearWithValue : TAG_IGNORE, 0, TAG_DONE);
   if (!block)
      return NULL;
   uintptr_t p = ((uintptr_t)block + sizeof(struct mem_head) + align - 1) & ~(uintptr_t)(align - 1);
   struct mem_head *h = (struct mem_head *)p - 1;
   h->magic = MEM_MAGIC;
   h->size = size;
   h->block = block;
   h->cls = 0;
   return (void *)p;
}

static struct mem_head *ours(void *p)
{
   struct mem_head *h = (struct mem_head *)p - 1;
   return p && ((uintptr_t)p & 15) == 0 && h->magic == MEM_MAGIC ? h : NULL;
}

/* MESA_RIG_STATS: allocator counts per frame (called by the frontend's stats line) */
void rig_mem_stats(double frames)
{
   IExec->DebugPrintF("rig: per frame: allocs %.1f small + %.1f exec, frees to lists %.1f, "
                      "outside the lock %.1f; chunks %lu so far\n",
                      mem_count.small / frames, mem_count.big / frames, mem_count.frees / frames,
                      mem_count.locked / frames, (unsigned long)mem_count.chunks);
   uint32 chunks = mem_count.chunks;
   memset(&mem_count, 0, sizeof(mem_count));
   mem_count.chunks = chunks;
}

void *__wrap_malloc(size_t size) { return mem_alloc(size, 16, false); }
void *__wrap_calloc(size_t n, size_t size)
{
   if (size && n > (size_t)-1 / size)
      return NULL;                      /* n * size overflows */
   return mem_alloc(n * size, 16, true);
}
void *__wrap_memalign(size_t align, size_t size) { return mem_alloc(size, align, false); }
void *__wrap_aligned_alloc(size_t align, size_t size) { return mem_alloc(size, align, false); }

int __wrap_posix_memalign(void **out, size_t align, size_t size)
{
   *out = mem_alloc(size, align, false);
   return *out ? 0 : 12 /* ENOMEM */;
}

void __wrap_free(void *p)
{
   struct mem_head *h = ours(p);
   if (h) {
      if (!h->block) {
         small_free(h);
      } else {
         h->magic = 0;
         IExec->FreeVec(h->block);
      }
   } else if (p) {
      __real_free(p);
   }
}

void *__wrap_realloc(void *p, size_t size)
{
   if (!p)
      return mem_alloc(size, 16, false);
   struct mem_head *h = ours(p);
   if (!h)
      return __real_realloc(p, size);
   if (size == 0) {
      __wrap_free(p);
      return NULL;
   }
   if (!h->block && size <= (h->cls << 4)) {       /* still fits its size class */
      h->size = size;
      return p;
   }
   void *n = mem_alloc(size, 16, false);
   if (n) {
      memcpy(n, p, h->size < size ? h->size : size);
      __wrap_free(p);
   }
   return n;
}

/* Mesa registers clean-up handlers with atexit() (format tables, type singletons, ...).
 * clib4 would attach them to the CALLING program, so they ran when the first client
 * exited and freed globals the still-loaded library goes on using: the next client then
 * crashed (DSI in _mesa_format_matches_format_and_type). They are kept here and never
 * run: the library outlives its clients, and its memory is left behind on expunge anyway. */
static int atexit_count;
int __wrap_atexit(void (*fn)(void))
{
   (void)fn;
   atexit_count++;
   return 0;
}

char *__wrap_strdup(const char *s)
{
   size_t n = strlen(s) + 1;
   char *d = mem_alloc(n, 16, false);
   if (d)
      memcpy(d, s, n);
   return d;
}

char *__wrap_strndup(const char *s, size_t max)
{
   size_t n = strnlen(s, max);
   char *d = mem_alloc(n + 1, 16, false);
   if (d) {
      memcpy(d, s, n);
      d[n] = 0;
   }
   return d;
}

int __wrap_vasprintf(char **out, const char *fmt, va_list ap)
{
   va_list ap2;
   va_copy(ap2, ap);
   int n = vsnprintf(NULL, 0, fmt, ap2);
   va_end(ap2);
   *out = NULL;
   if (n < 0 || !(*out = mem_alloc(n + 1, 16, false)))
      return -1;
   return vsnprintf(*out, n + 1, fmt, ap);
}

int __wrap_asprintf(char **out, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   int n = __wrap_vasprintf(out, fmt, ap);
   va_end(ap);
   return n;
}

/* ---- lock and per-task binding ---- */

struct binding {
   struct Task *task;
   void *sp_lower, *sp_upper;  /* the task's stack when bound: a task that ended without
                                * unbinding, whose Task a new task got, has another stack */
   MesaContext ctx;
   MesaDrawable draw, read;
};

#define MAX_BINDINGS 64
/* The library lock is a public system semaphore made once and kept across reloads (see
 * libInit). Declared with the allocator above, which uses it too. */
static void close_libs(void);
static struct binding bindings[MAX_BINDINGS];
static struct Task *bound_task;   /* whose context is current in Mesa */
static void *bound_sp_lower;      /* its stack then (see struct binding) */

/* A binding of a task that ended without unbinding (a crash, an exit without
 * MesaDestroyContext): its Task is gone or belongs to another task now. */
static bool binding_stale(const struct binding *b)
{
   return b->task && (b->task->tc_SPLower != b->sp_lower || b->task->tc_SPUpper != b->sp_upper);
}

static struct binding *binding_of(struct Task *t)
{
   for (int i = 0; i < MAX_BINDINGS; i++) {
      if (bindings[i].task == t) {
         if (t && binding_stale(&bindings[i])) {
            bindings[i].task = NULL;    /* a new task at an old one's address */
            return NULL;
         }
         return &bindings[i];
      }
   }
   return NULL;
}

/* a free binding; with none left, the stale ones are freed first (lock held) */
static struct binding *binding_free(void)
{
   struct binding *b = binding_of(NULL);
   if (b)
      return b;
   for (int i = 0; i < MAX_BINDINGS; i++) {
      if (binding_stale(&bindings[i])) {
         bindings[i].task = NULL;
         return &bindings[i];
      }
   }
   static bool told;
   if (!told) {
      told = true;
      IExec->DebugPrintF("[mesa rig] all %d task bindings in use: a context is not kept for a task\n",
                         MAX_BINDINGS);
   }
   return NULL;
}

/* test rig counters (frontends/amigaos, util/rig_stats.h): time spent inside the library */
extern struct { uint32_t calls; uint64_t us; } rig_lib_time;
extern int rig_stats_timing;
uint64_t rig_stats_now_us(void);
static uint64_t enter_us;

void mesa_enter(void)
{
   IExec->ObtainSemaphore(lock);
   if (rig_stats_timing) {
      enter_us = rig_stats_now_us();
      rig_lib_time.calls++;
   }
   /* the lock's owner is the caller (it just obtained it): no FindTask on every GL call
      (an interface call per glVertex; review 12-13, D L11) */
   struct Task *me = lock->ss_Owner;
   /* the same Task address with another stack: a new task where an ended one was */
   if (me != bound_task || me->tc_SPLower != bound_sp_lower) {
      struct binding *b = binding_of(me);
      if (!b || MesaMakeCurrent(b->ctx, b->draw, b->read) != MESA_STATUS_OK)
         MesaUnbindCurrent();           /* never another task's context */
      bound_task = me;
      bound_sp_lower = me->tc_SPLower;
   }
}

void mesa_leave(void)
{
   if (rig_stats_timing)
      rig_lib_time.us += rig_stats_now_us() - enter_us;
   IExec->ReleaseSemaphore(lock);
}

/* ---- which program a screen belongs to, and whether it has ended ---- */

/* The processes that have the library open. A Shell runs its commands in its own process, one
 * after another: the serial tells their openings apart. A program that ended without closing
 * the library is told from the next one by the Shell's cli_Module, the code it runs (mostly:
 * a later command can be loaded at the same address). Changed under Forbid. */
#define MAX_OPENERS 128
static struct opener {
   uint32 pid;                  /* 0: free */
   uint32 count;
   uint32 serial;               /* counts the openings by programs that had it closed */
   BPTR module;                 /* the Shell's command; 0: not known */
} openers[MAX_OPENERS];
static uint32 opener_serials;

/* The calling process's number; 0 for a plain task */
static uint32 caller_pid(void)
{
   struct Process *me = (struct Process *)IExec->FindTask(NULL);
   return me->pr_Task.tc_Node.ln_Type == NT_PROCESS ? me->pr_ProcessID : 0;
}

static struct opener *opener_of(uint32 pid)
{
   for (int i = 0; i < MAX_OPENERS; i++) {
      if (openers[i].pid == pid)
         return &openers[i];
   }
   return NULL;
}

/* 0: the process does not have the library open (or the table was full) */
static uint32 opener_serial(uint32 pid)
{
   IExec->Forbid();
   struct opener *o = pid ? opener_of(pid) : NULL;
   uint32 serial = o ? o->serial : 0;
   IExec->Permit();
   return serial;
}

/* The calling task's bindings go. Without the lock: nobody else uses or changes them, and
 * while another task is in the library, bound_task is that one (under Forbid) */
static void unbind_caller(void)
{
   struct Task *me = IExec->FindTask(NULL);
   for (int i = 0; i < MAX_BINDINGS; i++) {
      if (bindings[i].task == me)
         bindings[i].task = NULL;
   }
   if (bound_task == me)
      bound_task = NULL;                /* the next caller makes its own context current */
}

static void opener_add(void)
{
   uint32 pid = caller_pid();
   if (!pid)
      return;
   struct CommandLineInterface *cli = IDOS->Cli();
   BPTR module = cli ? cli->cli_Module : 0;
   IExec->Forbid();
   struct opener *o = opener_of(pid);
   if (o && module && o->module && module != o->module) {
      o->count = 0;                     /* the Shell's last program left it open */
      o->serial = ++opener_serials;
      o->module = module;
      unbind_caller();
   }
   if (!o && (o = opener_of(0))) {
      o->pid = pid;
      o->count = 0;
      o->serial = ++opener_serials;
      o->module = module;
   }
   if (o)
      o->count++;
   IExec->Permit();
}

/* True when the process has it open still, by another opening */
static bool opener_remove(void)
{
   uint32 pid = caller_pid();
   if (!pid)
      return false;
   IExec->Forbid();
   struct opener *o = opener_of(pid);
   bool open = o && --o->count != 0;
   if (o && !open)
      o->pid = 0;
   IExec->Permit();
   return open;
}

static uint32 pid_hook(struct Hook *h, APTR pid, struct Process *p)
{
   (void)h;
   return p->pr_ProcessID == (uint32)pid;
}

static bool process_exists(uint32 pid)
{
   struct Hook h;
   memset(&h, 0, sizeof(h));
   h.h_Entry = (HOOKFUNC)pid_hook;
   return IDOS->ProcessScan(&h, (CONST_APTR)pid, 0) != 0;
}

/* The calling program, for its screen (called by the frontend with the lock held) */
void mesa_owner_set(struct mesa_owner *o)
{
   /* first, the entries of processes that ended with the library open */
   for (int i = 0; i < MAX_OPENERS; i++) {
      uint32 pid = openers[i].pid;
      if (pid && !process_exists(pid)) {
         IExec->Forbid();
         if (openers[i].pid == pid)
            openers[i].pid = 0;
         IExec->Permit();
      }
   }
   memset(o, 0, sizeof(*o));
   o->task = IExec->FindTask(NULL);
   o->sp_lower = o->task->tc_SPLower;
   o->pid = caller_pid();
   if (o->pid) {
      o->parent = ((struct Process *)o->task)->pr_ParentID;
      o->opened = opener_serial(o->pid);
   }
}

/* Another process works with the program's contexts or drawables: the calling one, or (by) the
 * owner of the screen that one of the drawables came from */
void mesa_owner_used(struct mesa_owner *o, const struct mesa_owner *by)
{
   const int n = sizeof(o->users) / sizeof(o->users[0]);
   uint32 pid = by ? by->pid : caller_pid();
   if (o->others || (pid && pid == o->pid))
      return;
   for (int i = 0; pid && i < n; i++) {
      if (o->users[i] == pid)
         return;
   }
   for (int i = 0; pid && i < n; i++) {
      if (!o->users[i] || !process_exists(o->users[i])) {
         o->users[i] = pid;
         return;
      }
   }
   o->others = true;
}

/* True when a screen's program has ended: another program may have the same Task or the same
 * process (a Shell's), and other processes of the program may still use the contexts its owner
 * made. When in doubt it has not, and what it left stays, as it always did. */
bool mesa_owner_ended(const struct mesa_owner *o)
{
   if (o->others || !o->pid || opener_serial(o->parent))
      return false;
   for (unsigned i = 0; i < sizeof(o->users) / sizeof(o->users[0]); i++) {
      if (o->users[i] && process_exists(o->users[i]))
         return false;
   }
   if (!process_exists(o->pid))
      return true;
   /* A Shell's process goes on. The program in it has closed the library (contexts do not
    * outlive that) or ended without that (see opener_add), and the process has opened it again
    * (this call's program) or has another stack than it had then */
   if (!o->opened || opener_serial(o->pid) == o->opened)
      return false;
   return o->task == IExec->FindTask(NULL) || o->task->tc_SPLower != o->sp_lower;
}

/* A context the frontend destroys by itself */
void mesa_context_forget(MesaContext c)
{
   for (int i = 0; i < MAX_BINDINGS; i++) {
      if (bindings[i].ctx == c)
         bindings[i].task = NULL;
   }
}

/* ---- lifecycle methods ---- */

MesaStatus lib_MesaCreateWindowDrawable(struct Window *window, const struct TagItem *tags,
                                        MesaDrawable *out)
{
   mesa_enter();
   MesaStatus rc = MesaCreateWindowDrawable(window, tags, out);
   mesa_leave();
   return rc;
}

MesaStatus lib_MesaCreateBitmapDrawable(struct BitMap *bitmap, const struct TagItem *tags,
                                        MesaDrawable *out)
{
   mesa_enter();
   MesaStatus rc = MesaCreateBitmapDrawable(bitmap, tags, out);
   mesa_leave();
   return rc;
}

MesaStatus lib_MesaSetDrawableBitmap(MesaDrawable d, struct BitMap *bitmap)
{
   mesa_enter();
   MesaStatus rc = MesaSetDrawableBitmap(d, bitmap);
   mesa_leave();
   return rc;
}

MesaStatus lib_MesaDestroyDrawable(MesaDrawable d)
{
   mesa_enter();
   for (int i = 0; i < MAX_BINDINGS; i++) {
      if (bindings[i].task && bindings[i].task != bound_task &&
          (bindings[i].draw == d || bindings[i].read == d)) {
         if (binding_stale(&bindings[i])) {
            bindings[i].task = NULL;    /* its task has ended: not in use */
            continue;
         }
         mesa_leave();
         return MESA_STATUS_BUSY;       /* current in another task */
      }
   }
   MesaStatus rc = MesaDestroyDrawable(d);
   mesa_leave();
   return rc;
}

MesaStatus lib_MesaCreateContext(MesaDrawable d, const struct TagItem *tags, MesaContext *out)
{
   mesa_enter();
   MesaStatus rc = MesaCreateContext(d, tags, out);
   mesa_leave();
   return rc;
}

MesaStatus lib_MesaDestroyContext(MesaContext c)
{
   mesa_enter();
   for (int i = 0; i < MAX_BINDINGS; i++) {
      if (bindings[i].task && bindings[i].ctx == c) {
         if (bindings[i].task == bound_task)
            MesaUnbindCurrent();
         bindings[i].task = NULL;
      }
   }
   MesaStatus rc = MesaDestroyContext(c);
   mesa_leave();
   return rc;
}

MesaStatus lib_MesaMakeCurrent(MesaContext c, MesaDrawable draw, MesaDrawable read)
{
   mesa_enter();
   struct Task *me = IExec->FindTask(NULL);
   struct binding *b = binding_of(me);
   MesaStatus rc = MesaMakeCurrent(c, draw, read);
   if (rc == MESA_STATUS_OK) {
      if (!c) {
         if (b)
            b->task = NULL;
      } else {
         if (!b)
            b = binding_free();
         if (b) {
            b->task = me;
            b->sp_lower = me->tc_SPLower;
            b->sp_upper = me->tc_SPUpper;
            b->ctx = c;
            b->draw = draw;
            b->read = read ? read : draw;
         }
      }
   }
   mesa_leave();
   return rc;
}

MesaStatus lib_MesaUnbindCurrent(void)
{
   mesa_enter();
   struct binding *b = binding_of(IExec->FindTask(NULL));
   if (b)
      b->task = NULL;
   MesaStatus rc = MesaUnbindCurrent();
   mesa_leave();
   return rc;
}

MesaStatus lib_MesaSwapBuffers(MesaDrawable d)
{
   mesa_enter();
   MesaStatus rc = MesaSwapBuffers(d);
   mesa_leave();
   return rc;
}

MesaGLProc lib_MesaGetProcAddress(const char *name)
{
   if (!name)
      return NULL;
   unsigned lo = 0, hi = mesa_proc_count;
   while (lo < hi) {
      unsigned mid = (lo + hi) / 2;
      int c = strcmp(name, mesa_procs[mid].name);
      if (c == 0)
         return (MesaGLProc)mesa_procs[mid].entry;
      if (c < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return NULL;
}

/* ---- interfaces and library ---- */

uint32 mesa_iface_Obtain(struct Interface *Self) { return ++Self->Data.RefCount; }
uint32 mesa_iface_Release(struct Interface *Self) { return --Self->Data.RefCount; }

static uint32 lm_Obtain(struct LibraryManagerInterface *Self) { return ++Self->Data.RefCount; }
static uint32 lm_Release(struct LibraryManagerInterface *Self) { return --Self->Data.RefCount; }

static struct Library *lm_Open(struct LibraryManagerInterface *Self, uint32 version)
{
   struct Library *lib = Self->Data.LibBase;
   lib->lib_OpenCnt++;
   opener_add();
   return lib;
}

static BPTR lm_Close(struct LibraryManagerInterface *Self)
{
   struct Library *lib = Self->Data.LibBase;
   lib->lib_OpenCnt--;
   if (opener_remove())
      return 0;                         /* one of several openings: the program goes on */
   /* a program that ends without unbinding its context */
   IExec->Forbid();
   unbind_caller();
   IExec->Permit();
   return 0;
}

static BPTR lm_Expunge(struct LibraryManagerInterface *Self)
{
   /* Unloaded when nobody has it open, so a new build can be tried without a reboot.
    * Avail FLUSH does not expunge anything on the QEMU guest; libflush (vividus-virtualis) does
    * (RemLibrary). Mesa's global state is not torn down: its memory is left behind. */
   if (libBase->lib_OpenCnt != 0) {
      libBase->lib_Flags |= LIBF_DELEXP;
      return 0;
   }
   IExec->Remove(&libBase->lib_Node);
   lock = NULL;                  /* kept for the next load (see libInit) */
   close_libs();
   IExec->DeleteLibrary(libBase);
   IExec->DebugPrintF("[mesa rig] expunged\n");
   /* The code and data stay loaded (no segment list to unload): clib4's pthread start-up
    * left pointers into this library behind (an exit hook in clib4's shared data, an open
    * timer request), which must not dangle. Costs the library's size (about 22 MB) per
    * reload, until the next reboot. */
   (void)libSeg;
   return ZERO;
}

static const APTR lib_manager_vectors[] = {
   (APTR)lm_Obtain, (APTR)lm_Release, NULL, NULL, (APTR)lm_Open, (APTR)lm_Close,
   (APTR)lm_Expunge, NULL, (APTR)-1 };

static const struct TagItem lib_managerTags[] = {
   { MIT_Name, (Tag)"__library" }, { MIT_VectorTable, (Tag)lib_manager_vectors },
   { MIT_Version, 1 }, { TAG_DONE, 0 } };
static const struct TagItem main_Tags[] = {
   { MIT_Name, (Tag)"main" }, { MIT_VectorTable, (Tag)mesa_main_vectors },
   { MIT_Version, MESA_MAIN_INTERFACE_VERSION }, { TAG_DONE, 0 } };
static const CONST_APTR libInterfaces[] = { lib_managerTags, main_Tags, NULL };

static struct Interface *open_iface(const char *name, int version, struct Library **base)
{
   *base = IExec->OpenLibrary(name, version);
   return *base ? IExec->GetInterface(*base, "main", 1, NULL) : NULL;
}

static void close_iface(struct Interface **iface, struct Library **base)
{
   if (*iface)
      IExec->DropInterface(*iface);
   if (*base)
      IExec->CloseLibrary(*base);
   *iface = NULL;
   *base = NULL;
}

static void close_libs(void)
{
   /* clib4 stays open (one open, kept across reloads, see libInit): the expunge runs in
    * the caller's RemLibrary under Forbid, and closing clib4 there did clean-up for the
    * CALLING process: from a newlib program it waited forever, from a clib4 program it
    * took that program's stdio away. */
   IClib4 = NULL;
   Clib4Base = NULL;
   close_iface((struct Interface **)&IGraphics, &GfxBase);
   close_iface((struct Interface **)&IIntuition, &IntuitionBase);
   close_iface((struct Interface **)&IUtility, &UtilityBase);
   close_iface((struct Interface **)&IDOS, &DOSBase);
}

static struct Library *libInit(struct Library *lib, BPTR seglist, struct ExecIFace *iexec)
{
   IExec = iexec;
   SysBase = iexec->Data.LibBase;
   libBase = lib;
   libSeg = seglist;
   lib->lib_Node.ln_Type = NT_LIBRARY;
   lib->lib_Node.ln_Pri = 0;
   lib->lib_Node.ln_Name = (STRPTR)LIBNAME;
   lib->lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
   lib->lib_Version = VERSION;
   lib->lib_Revision = REVISION;
   lib->lib_IdString = (STRPTR)VSTRING;

   IDOS = (struct DOSIFace *)open_iface("dos.library", 53, &DOSBase);
   IUtility = (struct UtilityIFace *)open_iface("utility.library", 53, &UtilityBase);
   IIntuition = (struct IntuitionIFace *)open_iface("intuition.library", 53, &IntuitionBase);
   IGraphics = (struct GraphicsIFace *)open_iface("graphics.library", 54, &GfxBase);

   /* Kept across reloads in a public semaphore found by name: the library lock and the
    * library's one open of clib4.library (closing clib4 in the expunge is not safe, see
    * close_libs). */
   IExec->Forbid();
   struct rig_persist *keep = (struct rig_persist *)IExec->FindSemaphore((STRPTR)LOCKNAME);
   IExec->Permit();
   if (!keep) {
      keep = IExec->AllocSysObjectTags(ASOT_SEMAPHORE, ASOSEM_Size, sizeof(struct rig_persist),
                                       ASOSEM_Name, (Tag)LOCKNAME, ASOSEM_CopyName, TRUE,
                                       ASOSEM_Public, TRUE, TAG_DONE);
      if (keep) {
         keep->magic = KEEP_MAGIC;
         keep->iclib4 = open_iface("clib4.library", 2, &keep->clib4base);
      }
   }
   if (keep && keep->magic == KEEP_MAGIC) {
      lock = &keep->sem;
      IClib4 = keep->iclib4;
      Clib4Base = keep->clib4base;
   }
   if (!lock || !IDOS || !IUtility || !IIntuition || !IGraphics || !IClib4) {
      IExec->DebugPrintF("[mesa rig] libInit: a library is missing (clib4 %p)\n", IClib4);
      lock = NULL;
      close_libs();
      return NULL;
   }
   char var[8];
   slow_alloc = IDOS->GetVar("MESA_RIG_SLOW_ALLOC", var, sizeof(var), 0) > 0 && var[0] == '1';
   /* The constructors include clib4's __pthread_init_func, which takes signals from the
    * calling task (ramlib) for a "main thread" and never gives them back: two AllocSignal
    * and one for a message port, on every load. After about four reloads ramlib had none
    * left, the port could not be made, and clib4 called OpenDevice with a NULL request:
    * SetPatch's OpenDevice patch crashed (the "reload crash"). Nothing waits on those
    * signals in ramlib, so they are freed again here. */
   struct Task *me = IExec->FindTask(NULL);
   uint32 sigs_before = me->tc_SigAlloc;
   run_constructors();
   uint32 sigs_taken = me->tc_SigAlloc & ~sigs_before;
   for (int bit = 0; bit < 32; bit++) {
      if (sigs_taken & (1u << bit))
         IExec->FreeSignal(bit);
   }

   /* Mesa's entry points for the interface's GL functions */
   unsigned missing = 0;
   for (unsigned i = 0; i < mesa_proc_count; i++) {
      mesa_gl_entry[i] = (void *)_mesa_glapi_get_proc_address(mesa_gl_names[i]);
      if (!mesa_gl_entry[i])
         missing++;
   }
   IExec->DebugPrintF("[mesa rig] libInit %p: %lu GL functions, %lu not in Mesa\n", lib,
                      (unsigned long)mesa_proc_count, (unsigned long)missing);
   return lib;
}

static const struct TagItem libCreateTags[] = {
   { CLT_DataSize, sizeof(struct Library) }, { CLT_InitFunc, (Tag)libInit },
   { CLT_Interfaces, (Tag)libInterfaces }, { TAG_DONE, 0 } };

static const struct Resident lib_res __attribute__((used)) = {
   RTC_MATCHWORD, (struct Resident *)&lib_res, (APTR)(&lib_res + 1),
   RTF_NATIVE | RTF_AUTOINIT, VERSION, NT_LIBRARY, 0, (STRPTR)LIBNAME, (STRPTR)VSTRING,
   (APTR)libCreateTags };

/* A library run as a program does nothing. */
int32 _start(void) { return RETURN_FAIL; }
