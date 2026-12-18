/*
 * libffi (external/mit/libffi): calls and closures through the system
 * library.
 *
 * GLib (GClosure) and the D-Bus bindings call functions with libffi. The
 * check calls a function with integer and floating-point arguments, a
 * function that takes and returns a structure by value, and a variadic
 * function. Then it makes a closure: a pointer to executable code that
 * calls a handler. The closure needs memory that is writable and
 * executable.
 */
#include <ffi.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

struct pair {
	long a;
	double b;
};

static int failures;

static void
check(const char *what, int ok)
{
	printf("%s: %s\n", ok ? "ok" : "FAIL", what);
	failures += !ok;
}

static int
add(int a, double b)
{
	return a + (int)b;
}

static struct pair
swap(struct pair p)
{
	struct pair r = { (long)p.b, (double)p.a };

	return r;
}

static int
sum(int n, ...)
{
	va_list ap;
	int s = 0;

	va_start(ap, n);
	while (n-- > 0)
		s += va_arg(ap, int);
	va_end(ap);
	return s;
}

static void
twice_plus(ffi_cif *cif, void *ret, void **args, void *data)
{
	(void)cif;
	*(ffi_arg *)ret = *(int *)args[0] * 2 + *(int *)data;
}

int
main(void)
{
	ffi_cif cif;
	ffi_arg r;

	/* int add(int, double) */
	{
		ffi_type *at[] = { &ffi_type_sint, &ffi_type_double };
		int a = 40;
		double b = 2.5;
		void *av[] = { &a, &b };

		check("prep_cif", ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 2,
		    &ffi_type_sint, at) == FFI_OK);
		ffi_call(&cif, FFI_FN(add), &r, av);
		check("call with int and double arguments", (int)r == 42);
	}

	/* struct pair swap(struct pair) */
	{
		ffi_type *elements[] = { &ffi_type_slong, &ffi_type_double,
		    NULL };
		ffi_type st;
		ffi_type *at[] = { &st };
		struct pair in = { 7, 9.0 }, out;
		void *av[] = { &in };

		memset(&st, 0, sizeof(st));
		st.type = FFI_TYPE_STRUCT;
		st.elements = elements;
		ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 1, &st, at);
		ffi_call(&cif, FFI_FN(swap), &out, av);
		check("structure by value", out.a == 9 && out.b == 7.0);
	}

	/* int sum(int n, ...) */
	{
		ffi_type *at[] = { &ffi_type_sint, &ffi_type_sint,
		    &ffi_type_sint, &ffi_type_sint };
		int n = 3, x = 1, y = 20, z = 300;
		void *av[] = { &n, &x, &y, &z };

		check("prep_cif_var", ffi_prep_cif_var(&cif, FFI_DEFAULT_ABI,
		    1, 4, &ffi_type_sint, at) == FFI_OK);
		ffi_call(&cif, FFI_FN(sum), &r, av);
		check("variadic call", (int)r == 321);
	}

	/* A closure: int (*)(int) that calls twice_plus. */
	{
		ffi_type *at[] = { &ffi_type_sint };
		static int extra = 3;
		ffi_closure *cl;
		void *code;

		cl = ffi_closure_alloc(sizeof(ffi_closure), &code);
		check("closure_alloc", cl != NULL);
		if (cl == NULL)
			return 1;
		ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 1, &ffi_type_sint, at);
		check("prep_closure_loc", ffi_prep_closure_loc(cl, &cif,
		    twice_plus, &extra, code) == FFI_OK);
		check("call of the closure", ((int (*)(int))code)(20) == 43);
		ffi_closure_free(cl);
	}

	return failures != 0;
}
