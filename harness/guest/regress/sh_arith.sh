# Arithmetic expansion of sh(1) knows all the operators of POSIX.
#
# Root cause of the issue: the arithmetic of sh had no assignment
# operators ("=", "+=" and the others) and no conditional operator
# ("? :"), and a variable that was not set gave a syntax error, not 0.
# "&&" and "||" gave the value of an operand, not 1. The functions.sh
# of OpenRC uses ": $(( EINFO_INDENT = ${EINFO_INDENT:-0} + 2 ))", thus
# each service that called eindent stopped with "arith: syntax error".
#
# Run the check with the shell to examine: SH=/path/to/sh sh sh_arith.sh.
# The default is /bin/sh.

SH=${SH:-/bin/sh}
fail=0

# check NAME EXPECTED SCRIPT: SCRIPT must write EXPECTED.
check()
{
	got=$("$SH" -c "$3" 2>&1)
	if [ "$got" = "$2" ]; then
		echo "ok: $1"
	else
		echo "FAIL: $1: got \"$got\", expected \"$2\""
		fail=1
	fi
}

check "assignment" "5 5" 'x=1; echo $(( x = 5 )) $x'
check "assignment of an expression" "7" 'unset i; : $(( i = ${i:-0} + 7 )); echo $i'
check "compound assignment" "12 4 8 2 0 1 16 4 0 3 3" \
	'a=10; b=$(( a += 2 )); c=$(( a -= 8 )); d=$(( a *= 2 ))
	 e=$(( a /= 4 )); f=$(( a %= 2 )); g=$(( a |= 1 ))
	 h=$(( a <<= 4 )); i=$(( a >>= 2 )); j=$(( a &= 3 ))
	 k=$(( a ^= 3 )); echo $b $c $d $e $f $g $h $i $j $k $a'
check "right-associative assignment" "4 4 4" 'echo $(( p = q = 4 )) $p $q'
check "conditional operator" "10 20 3" \
	'echo $(( 1 ? 10 : 20 )) $(( 0 ? 10 : 20 )) $(( 0 ? 1 : 0 ? 2 : 3 ))'
check "variable that is not set" "0 1" 'unset u; echo $(( u )) $(( u + 1 ))'
check "empty variable" "0" 'e=; echo $(( e ))'
check "logical operators give 0 or 1" "1 1 0 1" \
	'echo $(( 5 && 7 )) $(( 0 || 9 )) $(( 0 && 1 )) $(( !0 ))'
check "no evaluation after && and ||" "0 1 0" \
	'n=0; echo $(( 0 && (n = 5) )) $(( 1 || (n = 6) )) $n'
check "no evaluation in the branch that ? : does not take" "1 0" \
	'n=0; echo $(( 1 ? 1 : (n = 7) )) $n'
check "no division by zero in an operand that is not evaluated" "0" \
	'echo $(( 0 && 1 / 0 ))'
check "precedence" "14 20 1 -3 6" \
	'echo $(( 2 + 3 * 4 )) $(( (2 + 3) * 4 )) $(( 1 + 2 == 3 )) $(( -1 - 2 )) $(( 1 << 2 | 2 ))'
check "numbers" "255 8 10" 'echo $(( 0xff )) $(( 010 )) $(( 10 ))'
check "variable with a number" "42" 'v=42; echo $(( v ))'
check "division by zero is an error" "error" \
	'(echo $(( 1 / 0 ))) 2>/dev/null || echo error'
check "syntax error" "error" \
	'(echo $(( 1 + ))) 2>/dev/null || echo error'

exit $fail
