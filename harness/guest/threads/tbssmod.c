/* tbssmod.so for tbss.c: a variable in .tbss only, and its address by the
 * general-dynamic model (__tls_get_addr).
 */
__thread int tbss_value;

int *tbss_gd(void)
{
	return &tbss_value;
}
