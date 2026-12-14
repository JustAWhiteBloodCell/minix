/* A shared object with TLS, for the dlopen(3) check of tls.c. */
static __thread int value = 99;

int *tlsmod_get(void)
{
	return &value;
}
