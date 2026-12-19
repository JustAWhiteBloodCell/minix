/*-
 * Copyright (c) 1993
 *	The Regents of the University of California.  All rights reserved.
 *
 * This code is derived from software contributed to Berkeley by
 * Kenneth Almquist.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the University nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * Arithmetic expansion: $((expression)).
 *
 * The evaluator reads the expression of the POSIX shell language with
 * recursive descent. It knows all the operators of the POSIX shell, with
 * the precedence of C:
 *
 *	( )
 *	unary + - ! ~
 *	* / %
 *	+ -
 *	<< >>
 *	< <= > >=
 *	== !=
 *	&
 *	^
 *	|
 *	&&
 *	||
 *	? :
 *	= *= /= %= += -= <<= >>= &= ^= |=
 *
 * A variable name gives the value of the variable. A variable that is not
 * set or that is empty gives 0. The assignment operators set the variable.
 * The operand that "&&", "||" and "? :" do not evaluate has no effect: it
 * does not set variables, and division by zero in it is not an error.
 */

#include <ctype.h>
#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "shell.h"
#include "expand.h"
#include "builtins.h"
#include "error.h"
#include "output.h"
#include "memalloc.h"
#include "var.h"

enum token {
	T_END, T_NUM, T_NAME, T_LPAREN, T_RPAREN, T_QUESTION, T_COLON,
	T_OR, T_AND, T_BOR, T_BXOR, T_BAND, T_EQ, T_NE,
	T_LT, T_GT, T_LE, T_GE, T_LSHIFT, T_RSHIFT,
	T_ADD, T_SUB, T_MUL, T_DIV, T_REM, T_NOT, T_BNOT,
	T_ASSIGN,		/* "=" or an operator with "=", see 'assignop' */
};

struct arith_state {
	const char *start;	/* the expression */
	const char *p;		/* the next character */
	enum token tok;		/* the current token */
	enum token assignop;	/* T_ASSIGN: the operator, or T_END for "=" */
	intmax_t num;		/* T_NUM: the value */
	const char *name;	/* T_NAME: the name, 'namelen' characters */
	size_t namelen;
	int noeval;		/* > 0: do not evaluate, only parse */
};

static intmax_t expr(struct arith_state *);

__dead static void
arith_error(struct arith_state *st, const char *msg)
{
	error("arith: %s: \"%s\"", msg, st->start);
}

/* The operators, the longest first. */
static const struct {
	const char *text;
	enum token tok;
	enum token assignop;
} ops[] = {
	{ "<<=", T_ASSIGN, T_LSHIFT }, { ">>=", T_ASSIGN, T_RSHIFT },
	{ "||", T_OR, T_END }, { "&&", T_AND, T_END },
	{ "==", T_EQ, T_END }, { "!=", T_NE, T_END },
	{ "<=", T_LE, T_END }, { ">=", T_GE, T_END },
	{ "<<", T_LSHIFT, T_END }, { ">>", T_RSHIFT, T_END },
	{ "*=", T_ASSIGN, T_MUL }, { "/=", T_ASSIGN, T_DIV },
	{ "%=", T_ASSIGN, T_REM }, { "+=", T_ASSIGN, T_ADD },
	{ "-=", T_ASSIGN, T_SUB }, { "&=", T_ASSIGN, T_BAND },
	{ "^=", T_ASSIGN, T_BXOR }, { "|=", T_ASSIGN, T_BOR },
	{ "(", T_LPAREN, T_END }, { ")", T_RPAREN, T_END },
	{ "?", T_QUESTION, T_END }, { ":", T_COLON, T_END },
	{ "|", T_BOR, T_END }, { "^", T_BXOR, T_END }, { "&", T_BAND, T_END },
	{ "<", T_LT, T_END }, { ">", T_GT, T_END },
	{ "+", T_ADD, T_END }, { "-", T_SUB, T_END },
	{ "*", T_MUL, T_END }, { "/", T_DIV, T_END }, { "%", T_REM, T_END },
	{ "!", T_NOT, T_END }, { "~", T_BNOT, T_END },
	{ "=", T_ASSIGN, T_END },
};

/* Read the next token. */
static void
next(struct arith_state *st)
{
	const char *p;
	char *end;
	size_t i, len;

	while (isspace((unsigned char)*st->p))
		st->p++;
	p = st->p;

	if (*p == '\0') {
		st->tok = T_END;
		return;
	}
	if (isdigit((unsigned char)*p)) {
		st->num = strtoimax(p, &end, 0);
		if (isalnum((unsigned char)*end) || *end == '_')
			arith_error(st, "bad number");
		st->p = end;
		st->tok = T_NUM;
		return;
	}
	if (isalpha((unsigned char)*p) || *p == '_') {
		st->name = p;
		while (isalnum((unsigned char)*p) || *p == '_')
			p++;
		st->namelen = (size_t)(p - st->name);
		st->p = p;
		st->tok = T_NAME;
		return;
	}
	for (i = 0; i < __arraycount(ops); i++) {
		len = strlen(ops[i].text);
		if (strncmp(p, ops[i].text, len) == 0) {
			st->p = p + len;
			st->tok = ops[i].tok;
			st->assignop = ops[i].assignop;
			return;
		}
	}
	arith_error(st, "syntax error");
}

/*
 * Copy the name of the current token to 'buf'. The evaluator does not
 * allocate on the stack of the shell: the expansion that calls arith()
 * builds its result there.
 */
#define NAME_MAX_LEN	255

static void
name_copy(struct arith_state *st, char buf[NAME_MAX_LEN + 1])
{
	if (st->namelen > NAME_MAX_LEN)
		arith_error(st, "name too long");
	memcpy(buf, st->name, st->namelen);
	buf[st->namelen] = '\0';
}

/* The value of a variable: 0 if it is not set or empty. */
static intmax_t
var_value(const char *name)
{
	const char *v;
	char *end;
	intmax_t n;

	v = lookupvar(name);
	if (v == NULL)
		return 0;
	while (isspace((unsigned char)*v))
		v++;
	if (*v == '\0')
		return 0;
	n = strtoimax(v, &end, 0);
	while (isspace((unsigned char)*end))
		end++;
	if (*end != '\0')
		error("arith: %s: bad number: \"%s\"", name, v);
	return n;
}

/* Calculate 'a op b' for a binary operator. */
static intmax_t
binop(struct arith_state *st, enum token op, intmax_t a, intmax_t b)
{
	switch (op) {
	case T_BOR:	return a | b;
	case T_BXOR:	return a ^ b;
	case T_BAND:	return a & b;
	case T_EQ:	return a == b;
	case T_NE:	return a != b;
	case T_LT:	return a < b;
	case T_GT:	return a > b;
	case T_LE:	return a <= b;
	case T_GE:	return a >= b;
	case T_LSHIFT:	return (intmax_t)((uintmax_t)a << (b & 63));
	case T_RSHIFT:	return a >> (b & 63);
	case T_ADD:	return (intmax_t)((uintmax_t)a + (uintmax_t)b);
	case T_SUB:	return (intmax_t)((uintmax_t)a - (uintmax_t)b);
	case T_MUL:	return (intmax_t)((uintmax_t)a * (uintmax_t)b);
	case T_DIV:
	case T_REM:
		if (st->noeval)
			return 0;
		if (b == 0)
			arith_error(st, "division by zero");
		if (a == INTMAX_MIN && b == -1)
			return op == T_DIV ? a : 0;
		return op == T_DIV ? a / b : a % b;
	default:
		arith_error(st, "syntax error");
	}
}

static intmax_t
primary(struct arith_state *st)
{
	char name[NAME_MAX_LEN + 1];
	intmax_t v;

	switch (st->tok) {
	case T_NUM:
		v = st->num;
		next(st);
		return v;
	case T_NAME:
		name_copy(st, name);
		v = st->noeval ? 0 : var_value(name);
		next(st);
		return v;
	case T_LPAREN:
		next(st);
		v = expr(st);
		if (st->tok != T_RPAREN)
			arith_error(st, "missing )");
		next(st);
		return v;
	default:
		arith_error(st, "syntax error");
	}
}

static intmax_t
unary(struct arith_state *st)
{
	enum token op = st->tok;
	intmax_t v;

	switch (op) {
	case T_ADD:
	case T_SUB:
	case T_NOT:
	case T_BNOT:
		next(st);
		v = unary(st);
		if (op == T_SUB)
			return (intmax_t)(0 - (uintmax_t)v);
		if (op == T_NOT)
			return !v;
		if (op == T_BNOT)
			return ~v;
		return v;
	default:
		return primary(st);
	}
}

/* The precedence of a binary operator, from 1 (lowest) to 8. */
static int
precedence(enum token tok)
{
	switch (tok) {
	case T_BOR:	return 1;
	case T_BXOR:	return 2;
	case T_BAND:	return 3;
	case T_EQ: case T_NE:	return 4;
	case T_LT: case T_GT: case T_LE: case T_GE:	return 5;
	case T_LSHIFT: case T_RSHIFT:	return 6;
	case T_ADD: case T_SUB:	return 7;
	case T_MUL: case T_DIV: case T_REM:	return 8;
	default:	return 0;
	}
}

/* Binary operators with precedence 'min' or higher, left to right. */
static intmax_t
binary(struct arith_state *st, int min)
{
	intmax_t a, b;
	enum token op;
	int prec;

	a = unary(st);
	while ((prec = precedence(st->tok)) >= min) {
		op = st->tok;
		next(st);
		b = binary(st, prec + 1);
		a = binop(st, op, a, b);
	}
	return a;
}

static intmax_t
logical_and(struct arith_state *st)
{
	intmax_t a, b;

	a = binary(st, 1);
	while (st->tok == T_AND) {
		next(st);
		if (!a)
			st->noeval++;
		b = binary(st, 1);
		if (!a)
			st->noeval--;
		a = a && b;
	}
	return a;
}

static intmax_t
logical_or(struct arith_state *st)
{
	intmax_t a, b;

	a = logical_and(st);
	while (st->tok == T_OR) {
		next(st);
		if (a)
			st->noeval++;
		b = logical_and(st);
		if (a)
			st->noeval--;
		a = a || b;
	}
	return a;
}

static intmax_t
conditional(struct arith_state *st)
{
	intmax_t c, a, b;

	c = logical_or(st);
	if (st->tok != T_QUESTION)
		return c;
	next(st);
	if (!c)
		st->noeval++;
	a = expr(st);
	if (!c)
		st->noeval--;
	if (st->tok != T_COLON)
		arith_error(st, "missing :");
	next(st);
	if (c)
		st->noeval++;
	b = conditional(st);
	if (c)
		st->noeval--;
	return c ? a : b;
}

/* An assignment, or a conditional expression. */
static intmax_t
expr(struct arith_state *st)
{
	struct arith_state save;
	enum token op;
	char name[NAME_MAX_LEN + 1];
	intmax_t v;
	char buf[sizeof(intmax_t) * CHAR_BIT / 3 + 3];

	if (st->tok != T_NAME)
		return conditional(st);

	save = *st;
	next(st);
	if (st->tok != T_ASSIGN) {
		*st = save;
		return conditional(st);
	}
	op = st->assignop;
	name_copy(&save, name);
	next(st);
	v = expr(st);
	if (st->noeval)
		return 0;
	if (op != T_END)
		v = binop(st, op, var_value(name), v);
	fmtstr(buf, sizeof(buf), "%" PRIdMAX, v);
	setvar(name, buf, 0);
	return v;
}

intmax_t
arith(const char *s)
{
	struct arith_state st;
	intmax_t result;

	memset(&st, 0, sizeof(st));
	st.start = st.p = s;
	next(&st);
	result = expr(&st);
	if (st.tok != T_END)
		arith_error(&st, "syntax error");
	return result;
}

/*
 *  The exp(1) builtin.
 */
int
expcmd(int argc, char **argv)
{
	const char *p;
	char *concat;
	char **ap;
	intmax_t i;

	if (argc > 1) {
		p = argv[1];
		if (argc > 2) {
			/*
			 * concatenate arguments
			 */
			STARTSTACKSTR(concat);
			ap = argv + 2;
			for (;;) {
				while (*p)
					STPUTC(*p++, concat);
				if ((p = *ap++) == NULL)
					break;
				STPUTC(' ', concat);
			}
			STPUTC('\0', concat);
			p = grabstackstr(concat);
		}
	} else
		p = "";

	i = arith(p);

	out1fmt("%"PRIdMAX"\n", i);
	return (! i);
}
