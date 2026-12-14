/* Start of .ctors for the rig's mesa.library: the linker script puts *crtbegin.o first. */
typedef void (*func_ptr)(void);
static func_ptr ctor_list[1] __attribute__((used, section(".ctors"))) = { (func_ptr)~0 };
func_ptr *mesa_ctor_list(void);
func_ptr *mesa_ctor_list(void) { return ctor_list; }
