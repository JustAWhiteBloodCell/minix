#!/bin/bash
#
# Language features of bash that scripts use, and the features that need
# support from the system: process substitution, coprocesses, read with a
# time-out, ulimit and the [[ ]] pattern match.

# The parser reads !(...) only when extglob is on before the line.
shopt -s extglob

failures=0

check() {
	# check NAME WANT GOT
	if [ "$2" = "$3" ]; then
		echo "ok: $1"
	else
		echo "FAIL: $1: want '$2', got '$3'"
		failures=$((failures + 1))
	fi
}

check version "5.2" "${BASH_VERSINFO[0]}.${BASH_VERSINFO[1]}"

a=(one two three)
check "indexed array" "3 two" "${#a[@]} ${a[1]}"

declare -A m=([x]=1 [y]=2)
check "associative array" "2" "${m[y]}"

[[ abc == a* && abc =~ ^a(b)c$ ]]
check "[[ ]] and BASH_REMATCH" "b" "${BASH_REMATCH[1]}"

check "process substitution" "2" "$(wc -l < <(printf 'a\nb\n') | tr -d ' ')"

coproc CAT { cat; }
echo hello >&"${CAT[1]}"
read -r line <&"${CAT[0]}"
exec {CAT[1]}>&-
wait "$CAT_PID"
check "coprocess" "hello" "$line"

mapfile -t lines < <(seq 1 3 2>/dev/null || printf '1\n2\n3\n')
check "mapfile" "1 2 3" "${lines[*]}"

start=$SECONDS
read -r -t 1 x < <(sleep 3)
check "read -t time-out" "142" "$?"
check "read -t time" "1" "$(( SECONDS - start <= 2 ))"

check "here string" "abc" "$(cat <<< abc)"

check "ulimit -n" "1" "$(( $(ulimit -n) > 0 ))"

check "printf -v" "007" "$(printf -v v '%03d' 7; echo "$v")"

check "extglob" "b.c" "$(cd "$(mktemp -d)" && touch a.o b.c && echo !(*.o))"

check "brace expansion" "a1 a2 a3" "$(echo a{1..3})"

exit $((failures != 0))
