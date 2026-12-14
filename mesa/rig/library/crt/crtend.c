/* End of .ctors for the rig's mesa.library: the linker script puts *crtend.o last. */
typedef void (*func_ptr)(void);
static func_ptr ctor_end[1] __attribute__((used, section(".ctors"))) = { (func_ptr)0 };
func_ptr *mesa_ctor_end(void);
func_ptr *mesa_ctor_end(void) { return ctor_end; }
