# Packet batches between lwIP and the network drivers: design

This document gives the design of the batched packet protocol between the
TCP/IP service (`minix/net/lwip`, the `ndev` module) and the network
drivers (`minix/lib/libnetdriver`). The goal is gigabit Ethernet.

## The problem

Measurements on a ThinkPad T480 (I219-LM, `e1000` driver), with one TCP
stream:

| Item | Value |
|---|---|
| Receive rate | 24 MB/s |
| Send rate | 33 MB/s |
| Rate of 4 streams together | 25 MB/s |
| CPU time during receive | kernel 46 %, `e1000` 45 %, `lwip` 21 % |

The rate of 4 streams is the same as the rate of 1 stream. Thus the TCP
window is not the limit. The limit is the work for each packet.

Each packet causes these kernel calls:

1. The driver sends the reply message (`asynsend`).
2. lwIP receives the reply message.
3. lwIP sends a new request message (`asynsend`).
4. The driver receives the request message.
5. The driver copies the packet data (`sys_safecopy` or `sys_vsafecopy`).

Thus there are 5 kernel calls for each packet, and 4 of them are messages.

## The design

### 1. Descriptors in the memory of lwIP

For each driver, lwIP keeps two rings of descriptors: one for the send
queue and one for the receive queue. Each ring has `NDEV_RING` (32) slots.
A descriptor (`struct ndev_desc` in `<minix/ipc.h>`) has the grants and
the lengths of the I/O vector of one request:

```c
struct ndev_desc {
	uint32_t	nd_count;
	cp_grant_id_t	nd_grant[NDEV_IOV_MAX];
	uint16_t	nd_len[NDEV_IOV_MAX];
};
```

The request with the sequence ID `id` uses the slot `id % NDEV_RING`. lwIP
gives the driver one read grant for both rings when the driver starts. lwIP
does not change a slot until the driver replies to its request. The number
of pending requests in a queue is never more than `NDEV_RING`, thus two
pending requests never use the same slot.

### 2. One request message for a batch

`NDEV_SEND` and `NDEV_RECV` carry a batch of requests with consecutive
sequence IDs (`mess_ndev_netdriver_transfer`):

| Field | Meaning |
|---|---|
| `id` | The sequence ID of the first request |
| `count` | The number of requests |
| `grant` | The grant for the rings |
| `offset` | The offset of the ring in the grant |
| `slots` | The number of slots in the ring |

The driver copies the descriptors with one copy, or with one vector copy of
two elements when the batch goes past the end of the ring.

lwIP does not send a request when it makes it. It adds the request to the
ring, and sends one message for all new requests of a queue in
`ndev_flush()`. The main loop of lwIP calls `ndev_flush()` before it waits
for the next message. Thus all requests that one message causes go in one
batch. For example, a reply for 20 received packets gives 20 new receive
requests and the TCP acknowledgments for these packets.

`NDEV_CONF` requests use the send queue with the send requests. Before
lwIP sends an `NDEV_CONF` request, it sends the batch of send requests.
Thus the driver gets all requests in the order of their sequence IDs.

### 3. One reply message for a batch

`NDEV_SEND_REPLY` and `NDEV_RECV_REPLY` carry the results of requests with
consecutive sequence IDs (`mess_netdriver_ndev_transfer_reply`):

| Field | Meaning |
|---|---|
| `id` | The sequence ID of the first request |
| `count` | The number of results |
| `result` | The results, in order: a packet length or a negative error code |

A result is 16 bits. A message holds `NDEV_REPLY_MAX` results: 56 on amd64
and 24 on i386. `NDEV_CONF_REPLY` does not change.

libnetdriver collects the results of `finish_send()` and `finish_recv()`.
It sends one reply at the end of `netdriver_send()` and
`netdriver_recv()`, and also when the message is full or when the next
sequence ID does not follow the last one. The drivers call
`netdriver_send()` and `netdriver_recv()` once for each interrupt, thus a
reply has the results of all packets of one interrupt.

### 4. The drivers do not have to change

The driver interface (`ndr_send`, `ndr_recv`, `netdriver_copyin()`,
`netdriver_copyout()`) does not change. All drivers use libnetdriver, thus
all drivers get the batches when they are linked again.

### 5. One copy call for a batch (optional for a driver)

Each packet also costs one `SAFECOPY` kernel call for its data, and in most
drivers one write to a device register (the tail of the descriptor queue).
A driver can collect these for a batch:

* `netdriver_copyin_defer()` and `netdriver_copyout_defer()` add the copy
  to a list in libnetdriver, and do not copy at once.
* Before libnetdriver sends a reply for any of the packets, it does all
  copies of the list with one `VSAFECOPY` kernel call (at most `SCPVEC_NR`
  elements; when the list is full, libnetdriver copies earlier).
* Then libnetdriver calls `ndr_send_done` or `ndr_recv_done` of the driver.
  The driver gives the buffers to the device only in these calls, with one
  register write for all of them: until then the data is not there (send),
  or the device must not write new data in the buffer (receive).

`virtio_net` uses the deferred copies for send and receive. `e1000` uses
them only for send: on the T480, deferred receive copies made the receive
rate lower (32 MB/s, not 45), and deferred send copies made it higher (55
to 58 MB/s), because the acknowledgments of TCP go out in batches. In
QEMU, deferred receive copies double the receive rate of `e1000` (from 52
to 107 MB/s), because each register write is an exit to QEMU. The other
drivers use `netdriver_copyin()` and `netdriver_copyout()`, which copy at
once.

## Result

With batches of `n` packets, each packet costs one data copy and `4 / n`
message calls. With `n` = 8, the kernel calls for each packet go from 5 to
1.5. In the QEMU `net` suite, a burst of frames gives 32 results in one
receive reply.

Measurements on the T480, with one TCP stream to and from a computer on
the same LAN, and a download from an HTTPS mirror:

| Item | One message for each packet | Batches |
|---|---|---|
| Send rate | 33 MB/s | 77 MB/s |
| Receive rate | 24 MB/s | 48-52 MB/s |
| HTTPS download (`curl`) | 13.5 MB/s | 20.7 MB/s |
| Results in one receive reply (average) | 1 | 4 |
| Input and output errors | 0 | 0 |

## Servers stay parallel

The design adds no CPU affinity and no lock. lwIP and the drivers can run
on any CPU. Fewer messages also make less work for the big kernel lock.

## Tests

* The `net` suite with `e1000`, `virtio_net`, `rtl8139` and `dp8390` (the
  drivers that QEMU has a device for). Each card gets an address with
  DHCP, answers ping and receives a file over TCP with no change.
* Checks in the `net` suite that count the reply messages and the results
  from the driver during a burst of frames and during a TCP burst. One
  reply message must hold the results of more than one packet.
* The `smoke`, `regress` and `curl` suites.
* Rates on the T480 with one and with four TCP streams.

## Later steps

1. More pending send requests in libnetdriver (`NETDRIVER_SENDQ_MAX`), so
   that a batch of deferred copies can hold more send packets.
2. Packet buffers in memory that lwIP and the driver share (`VM_REMAP`),
   so that the driver does not copy the data with a kernel call.
