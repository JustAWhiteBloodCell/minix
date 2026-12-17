#!/bin/sh
# wait(1) gives the exit status of a background job that ended while the
# shell waited for a foreground command. The shell reaps the background
# job in that wait, and it must keep the job for a later wait.
fail=0

check() {
	if [ "$2" != "$3" ]; then
		echo "FAIL: $1: status $2, expected $3"
		fail=1
	fi
}

true & p=$!
sleep 2
wait $p
check "wait for a job that exited with 0" $? 0

(exit 7) & p=$!
sleep 2
wait $p
check "wait for a job that exited with 7" $? 7

sleep 1 & p=$!
sleep 2
wait %1 2>/dev/null
check "wait for job %1 that ended" $? 0

sleep 1 & p=$!
wait $p
check "wait for a job that runs" $? 0

exit $fail
