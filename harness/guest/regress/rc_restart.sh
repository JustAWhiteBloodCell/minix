#!/bin/sh
# Checks that "rc-service SERVICE restart" ends after the services that need
# SERVICE are started again: "rc-service networking restart" must not end
# while sshd is still stopped.
#
# Root cause: a restart stops the services that need the service, and starts
# them again. start_services() of openrc-run(8) did not wait for them, also
# without rc_parallel. A normal start waits for each service.
#
# The check uses two services of its own. The second one needs the first one,
# and its start takes 2 seconds.

fail=0
BASE=mxh_base
USER=mxh_user
DIR=/etc/init.d

FAIL() { echo "FAIL: $*"; fail=1; }

cleanup()
{
	rc-service $BASE stop >/dev/null 2>&1
	rm -f $DIR/$BASE $DIR/$USER
	rc-update -u >/dev/null 2>&1
}
trap cleanup 0

cat >$DIR/$BASE <<'EOF'
#!/sbin/openrc-run
start() { return 0; }
stop() { return 0; }
EOF
cat >$DIR/$USER <<EOF
#!/sbin/openrc-run
depend() { need $BASE; }
start() { sleep 2; }
stop() { return 0; }
EOF
chmod 755 $DIR/$BASE $DIR/$USER

rc-service $USER start >/dev/null 2>&1 || FAIL "start of $USER"
rc-service $BASE restart >/dev/null 2>&1 || FAIL "restart of $BASE"
rc-service $BASE status >/dev/null 2>&1 || FAIL "$BASE is not started"
rc-service $USER status >/dev/null 2>&1 ||
    FAIL "the restart of $BASE ended before $USER was started again"

# A service that was stopped before the restart must stay stopped.
sleep 3
rc-service $USER stop >/dev/null 2>&1
rc-service $BASE restart >/dev/null 2>&1
rc-service $USER status >/dev/null 2>&1 &&
    FAIL "the restart of $BASE started $USER, which was stopped"

[ $fail = 0 ] && echo "restart of a service with dependent services: ok"
exit $fail
