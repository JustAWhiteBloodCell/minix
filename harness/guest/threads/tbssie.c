/* tbssie.so for tbss.c: the address of the variable of tbssmod.so by the
 * initial-exec model. This is a different object: in one object, the linker
 * changes the general-dynamic access to initial-exec.
 */
extern __thread int tbss_value __attribute__((tls_model("initial-exec")));

int *tbss_ie(void)
{
	return &tbss_value;
}
