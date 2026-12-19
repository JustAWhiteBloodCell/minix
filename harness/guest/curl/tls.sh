#!/bin/sh
#
# Check HTTPS and the verification of certificates in curl and OpenSSL.
# The script makes a test CA and a server certificate for "localhost"
# with openssl(1), and starts "openssl s_server -WWW" in this directory.
# curl must:
#  - get a file when it has the CA certificate (--cacert),
#  - refuse the server without the CA certificate (exit status 60),
#  - refuse the server for a different host name (exit status 60),
#  - use /etc/openssl/cert.pem, the CA file of the system, by default.
# The script writes a FAIL: line for each failure.

cd "$(dirname "$0")" || exit 1
port=4433
fail=0
curl="curl -sS --max-time 20"

failed() {
	echo "FAIL: $*"
	fail=1
}

ssl() {
	openssl "$@" >>openssl.log 2>&1 || failed "openssl $1"
}

ssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 2 \
    -subj /CN=mxh-test-ca -keyout ca.key -out ca.pem \
    -addext basicConstraints=critical,CA:TRUE \
    -addext keyUsage=critical,keyCertSign
ssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
    -subj /CN=localhost -keyout server.key -out server.csr
echo "subjectAltName=DNS:localhost,IP:127.0.0.1" >server.ext
ssl x509 -req -in server.csr -CA ca.pem -CAkey ca.key -CAcreateserial \
    -days 2 -extfile server.ext -out server.pem
[ $fail -eq 0 ] || { cat openssl.log; exit 1; }

echo "hello over TLS" >index.txt
openssl s_server -accept $port -cert server.pem -key server.key -WWW \
    -quiet </dev/null >server.log 2>&1 &
server=$!
trap 'kill $server 2>/dev/null' EXIT

i=0
until $curl -o /dev/null --cacert ca.pem https://localhost:$port/index.txt \
    2>/dev/null; do
	i=$((i + 1))
	if [ $i -ge 20 ]; then
		failed "the TLS server does not answer"
		cat server.log
		exit 1
	fi
	sleep 1
done

body=$($curl --cacert ca.pem https://localhost:$port/index.txt)
[ "$body" = "hello over TLS" ] ||
	failed "curl --cacert gives '$body', not the file"

$curl -o /dev/null https://localhost:$port/index.txt 2>/dev/null
status=$?
[ $status -eq 60 ] ||
	failed "curl accepts a server that has an unknown CA (status $status, not 60)"

$curl -o /dev/null --cacert ca.pem \
    --resolve other.example:$port:127.0.0.1 \
    https://other.example:$port/index.txt 2>/dev/null
status=$?
[ $status -eq 60 ] ||
	failed "curl accepts a certificate for a different name (status $status, not 60)"

$curl -v -o /dev/null https://localhost:$port/index.txt 2>verbose.log
grep -q 'CAfile: /etc/openssl/cert.pem' verbose.log ||
	failed "curl does not use /etc/openssl/cert.pem by default"

certs=$(grep -c 'BEGIN CERTIFICATE' /etc/openssl/cert.pem)
[ "${certs:-0}" -ge 100 ] ||
	failed "/etc/openssl/cert.pem has ${certs:-no} certificates, not 100 or more"

exit $fail
