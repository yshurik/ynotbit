/*
 * Notbit - A Bitmessage client
 * Copyright (C) 2013, 2017  Neil Roberts
 *
 * Permission to use, copy, modify, distribute, and sell this software and its
 * documentation for any purpose is hereby granted without fee, provided that
 * the above copyright notice appear in all copies and that both that copyright
 * notice and this permission notice appear in supporting documentation, and
 * that the name of the copyright holders not be used in advertising or
 * publicity pertaining to distribution of the software without specific,
 * written prior permission.  The copyright holders make no representations
 * about the suitability of this software for any purpose.  It is provided "as
 * is" without express or implied warranty.
 *
 * THE COPYRIGHT HOLDERS DISCLAIM ALL WARRANTIES WITH REGARD TO THIS SOFTWARE,
 * INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS, IN NO
 * EVENT SHALL THE COPYRIGHT HOLDERS BE LIABLE FOR ANY SPECIAL, INDIRECT OR
 * CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE,
 * DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER
 * TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

#include "config.h"

#include <stdbool.h>
#include <stdint.h>
#ifndef _WIN32
#include <unistd.h>
#include <fcntl.h>
#endif
#include <string.h>
#include <errno.h>
#ifndef _WIN32
#include <arpa/inet.h>
#endif
#include <assert.h>
#include <stdlib.h>
#include <openssl/rand.h>
#include <inttypes.h>
#ifdef _WIN32
#include "ntb-win32.h"
#define socket(d, t, p) ntb_win32_socket(d, t, p)
#define connect(s, a, l) ntb_win32_connect(s, a, l)
#define accept(s, a, l) ntb_win32_accept(s, a, l)
#define bind(s, a, l) ntb_win32_bind(s, a, l)
#define listen(s, b) ntb_win32_listen(s, b)
#define getsockname(s, a, l) ntb_win32_getsockname(s, a, (int *) (l))
#define getsockopt(s, lv, n, v, l) ntb_win32_getsockopt(s, lv, n, v, l)
#define setsockopt(s, lv, n, v, l) ntb_win32_setsockopt(s, lv, n, v, l)
#define read(s, b, n) ntb_win32_recv(s, b, n)
#define write(s, b, n) ntb_win32_send(s, b, n)
#endif

#include "ntb-util.h"
#include "ntb-slice.h"
#include "ntb-connection.h"
#include "ntb-log.h"
#include "ntb-list.h"
#include "ntb-network.h"
#include "ntb-hash-table.h"
#include "ntb-pow.h"
#include "ntb-store.h"
#include "ntb-file-error.h"
#include "ntb-socket.h"
#include "ntb-dns-bootstrap.h"
#include "ntb-peer-policy.h"
#include "ntb-catch-up.h"
#include "ntb-tls.h"

struct ntb_error_domain
ntb_network_error;

/* We will always try to keep at least this many connections open to
 * the network. These only count the outgoing connections and not the
 * incoming ones because otherwise it would be easy for someone to
 * connect to this node 8 times simultaneously in order to prevent it
 * from talking to any one else. */
#define NTB_NETWORK_NUM_OUTGOING_PEERS 8

/* Amount of memory to use in bytes for in-memory cached objects. If
 * this gets full then the least-recently used ones will be removed
 * from memory. If they are needed again they will have to requested
 * from the disk cache. */
#define NTB_NETWORK_MEMORY_CACHE_SIZE (64 * 1024 * 1024)

/* Time in minutes between each garbage collection run */
#define NTB_NETWORK_GC_TIMEOUT 10

/* Time in seconds after which we'll delete a stub inventory so that
 * we could get it again if another peer advertised it */
#define NTB_NETWORK_MAX_STUB_INVENTORY_AGE (5 * 60)

/* Downloads are spread over every peer that advertises an object rather
 * than all asked of whichever peer advertised it first: each peer has at
 * most this many objects requested at a time. */
#define NTB_NETWORK_MAX_REQUESTS_PER_PEER 500

/* PyBitmessage silently drops getdata that arrives too soon after the
 * handshake (its "anti-intersection delay"), so the first request to a
 * PyBitmessage peer waits this many seconds. It drops them for
 * ceil(log20(n + 2)) * 5.2 seconds, where n is the number of nodes it
 * knows: 10.4 from 19, 15.6 from 399 and 20.8 from 7999. 16 seconds
 * cover every peer that knows fewer than 7999. */
#define NTB_NETWORK_REQUEST_QUIET_TIME 16

/* How often what a peer has listed is asked for */
#define NTB_NETWORK_PUMP_INTERVAL_US UINT64_C(250000)

/* A peer that delivers nothing for this many seconds while it has
 * requests outstanding is stalled: its requests are released for other
 * peers that advertised the same objects, and it is left alone for a
 * while before being asked again. */
#define NTB_NETWORK_REQUEST_STALL_TIME 45
#define NTB_NETWORK_REQUEST_PAUSE_TIME 15

/* The most advertised-but-not-yet-requested hashes kept per peer: the
 * protocol's own limit for one inv message. */
#define NTB_NETWORK_MAX_WANTED_PER_PEER 50000

/* Time in seconds after which we'll stop advertising an addr */
#define NTB_NETWORK_MAX_ADDR_AGE (3 * 60 * 60)
#define NTB_NETWORK_MAX_ADDRESSES 4096

/* Time in seconds before we'll retry connecting to an addr */
#define NTB_NETWORK_MIN_RECONNECT_TIME 60

/* Frequency in minutes which we'll save the address list. This is
 * only triggered when the address list changes. This is set to the
 * same as the GC timeout so that it will use the same bucket */
#define NTB_NETWORK_SAVE_ADDR_LIST_TIMEOUT NTB_NETWORK_GC_TIMEOUT

/* If we end up with this many incoming connections then we'll stop accepting
 * new ones. The default: a node can be told to want more, up to the limits
 * below, which keep what is asked within the file descriptors and the
 * bandwidth of a machine. */
#define NTB_NETWORK_MAX_INCOMING_PEERS 8
#define NTB_NETWORK_LIMIT_OUTGOING_PEERS 64
#define NTB_NETWORK_LIMIT_INCOMING_PEERS 512

/* We only keep track of up to this many rejected inventories. If we
 * end up with more then we'll delete the older ones. This is intended
 * to reduce the possibility of using the rejected inventories as a
 * DOS vector */
#define NTB_NETWORK_MAX_REJECTED_INVENTORIES 16384

/* Seconds between attempts to get the configured listen port back after
 * it was taken at startup, see ntb_network_listen_on_port. Tests shorten
 * it with YNOTBIT_LISTEN_RETRY_SECONDS. */
#define NTB_NETWORK_LISTEN_RETRY_SECONDS (15 * 60)

/* More than this between two calls of ntb_network_every_second, which come
 * once a second, means that the computer has slept. Tests shorten it with
 * YNOTBIT_SLEEP_SECONDS. */
#define NTB_NETWORK_SLEEP_SECONDS 60

/* For this long after a sleep a connection that fails is not held against its
 * address, see connection_failed. */
#define NTB_NETWORK_WAKE_GRACE_SECONDS 60

enum ntb_network_peer_state {
        /* If we initiated the connection then we will go through these
         * two steps before the connection is considered established.
         * First we will send a version command, then wait for the
         * verack and then finally wait for the version. At that point
         * we will post a verack and we are connected */
        NTB_NETWORK_PEER_STATE_AWAITING_VERACK_OUT,
        NTB_NETWORK_PEER_STATE_AWAITING_VERSION_OUT,

        /* If the peer initiated the connection then we will go
         * through these two steps instead. First we will wait for a
         * version, then we will send a verack and a version, then we
         * will wait for a verack. Once we receive that we are
         * connected */
        NTB_NETWORK_PEER_STATE_AWAITING_VERSION_IN,
        NTB_NETWORK_PEER_STATE_AWAITING_VERACK_IN,

        NTB_NETWORK_PEER_STATE_CONNECTED
};

enum ntb_network_direction {
        /* Outgoing means we actively made the connection and incoming
         * means we accepted the connection from a listening
         * socket. */
        NTB_NETWORK_OUTGOING,
        NTB_NETWORK_INCOMING
};

enum ntb_network_addr_type {
        /* The addr is in the hard-coded list of default addresses */
        NTB_NETWORK_ADDR_DEFAULT,
        /* The addr was explicitly added by a command line option */
        NTB_NETWORK_ADDR_EXPLICITLY_ADDED,
        /* The addr was discovered by a peer */
        NTB_NETWORK_ADDR_DISCOVERED
};

struct ntb_network_addr {
        struct ntb_list link;
        struct ntb_netaddress address;

        int64_t advertise_time;
        uint32_t stream;
        uint64_t services;

        uint64_t last_connect_time;
        uint64_t next_attempt_us;
        int64_t last_success_wall, last_attempt_wall, retry_wall;
        unsigned consecutive_failures;

        bool connected;

        enum ntb_network_addr_type type;
};

struct ntb_network_peer {
        struct ntb_list link;
        struct ntb_connection *connection;
        struct ntb_network_addr *addr;
        struct ntb_listener event_listener;
        struct ntb_network *network;

        struct ntb_list requested_inventories;

        /* Hashes this peer advertised that we didn't have, oldest first,
         * waiting to be requested from it (see pump_requests). Entries
         * before wanted_start have been consumed. */
        struct ntb_buffer wanted;
        size_t wanted_start;
        uint64_t connected_us, progress_us, paused_until_us;
        /* Set for PyBitmessage peers, see NTB_NETWORK_REQUEST_QUIET_TIME */
        bool drops_early_getdata;

        enum ntb_network_peer_state state;
        bool received_version;
        uint64_t services; /* from its version: NTB_PROTO_NODE_SSL */
        uint64_t setup_started_us;
        bool neutral_close;
        enum ntb_network_direction direction;
        char user_agent[64]; /* from its version, printable */
        uint64_t objects_received;
        /* Reached by name through the proxy: its address is not known */
        bool by_name;
        /* An inv has come from it, with hashes or with none, and whether it has
         * been counted among the peers that told what they have
         * (ntb-catch-up.h) */
        bool sent_inv, counted;
        /* What its clock would show when the monotonic one is at 0, from the
         * time in its version (ntb_peer_clock) */
        int64_t clock;
};

struct ntb_network_listen_socket {
        struct ntb_list link;
        struct ntb_netaddress address;
        int sock;
        struct ntb_main_context_source *source;
        struct ntb_network *nw;
};

struct ntb_network {
        struct ntb_main_context_source *gc_source;

        struct ntb_list listen_sockets;
        /* The port asked for while the node listens on another one
         * because it was taken, or NULL */
        char *preferred_listen_port;
        uint64_t listen_retry_us, listen_retry_interval_us;
        /* Why the node fell back, for the log, which opens only after
         * the listen sockets: the first tick writes it */
        char *listen_fallback_note;

        int n_outgoing_peers;
        int n_incoming_peers;
        /* How many of each are wanted: a desktop's own few, or a service's more */
        int max_outgoing_peers;
        int max_incoming_peers;
        struct ntb_list peers;

        int n_unconnected_addrs;
        struct ntb_list addrs;
        bool only_use_explicit_addresses;
        bool allow_private_addresses;

        uint64_t dial_refill_us;
        unsigned dial_tokens;
        uint64_t last_pump_us;
        uint64_t attempts, setup_timeouts, rejections;
        /* Whether what was there to be had has come, see ntb-catch-up.h */
        struct ntb_catch_up catch_up;
        /* The hashes it waits for, those of them that have not come yet */
        struct ntb_buffer awaited;
        /* How far this computer's clock was ahead of those of the counted peers
         * the last time there were any (ntb_network_every_second), 0 before.
         * Whether it is wrong, for the status and the log, follows from this. */
        int64_t clock_off;
        /* How a sleep is noticed (ntb_network_every_second): the wall clock at
         * the last call, 0 before the first, and the gap that is one. Until
         * grace_end_wall a failed connection is not held against its address */
        int64_t last_second_wall, sleep_seconds, grace_end_wall;

        uint64_t nonce;

        struct ntb_hash_table *inventory_hash;

        size_t in_memory_cache_size;

        struct ntb_list in_memory_inventories;
        struct ntb_list on_disk_inventories;
        struct ntb_list rejected_inventories;
        int n_rejected_inventories;

        struct ntb_signal new_object_signal;

        bool addr_dirty;
        uint64_t last_save_us;

        struct ntb_list delayed_broadcasts;

        struct ntb_netaddress proxy_address;
        bool use_proxy;
        bool bootstrap_enabled;
        struct ntb_dns_bootstrap_job *bootstrap_job;
        uint64_t next_bootstrap_us;
        unsigned bootstrap_backoff;
        /* Behind a proxy: a bootstrap host is reached through it by name */
        bool proxy_bootstrap_enabled;
        unsigned proxy_bootstrap_count;
};

enum ntb_network_inv_state {
        /* Stub objects are those that we have sent a requested for
         * but haven't received yet. We don't know anything about the
         * details of the object yet */
        NTB_NETWORK_INV_STATE_STUB,
        /* Rejected objects are those that we have received but that
         * we don't care about, such as those whose proof-of-work is
         * too low or that have a bad time stamp */
        NTB_NETWORK_INV_STATE_REJECTED,

        /* The next two states represent those that we are willing to
         * distribute */

        /* Stored in the disk cache and will need to be retrieved */
        NTB_NETWORK_INV_STATE_ON_DISK,
        /* Stored in the in-memory cache */
        NTB_NETWORK_INV_STATE_IN_MEMORY
};

struct ntb_network_inventory {
        enum ntb_network_inv_state state;
        uint8_t hash[NTB_PROTO_HASH_LENGTH];

        /* Each inventory will be in a list. Which list that is
         * depends on the state. For stub objects it will be within
         * the list of requested items for a peer. The other states
         * each have their own list in ntb_network */
        struct ntb_list link;

        union {
                struct {
                        /* Monotonic time that we sent a request for
                         * this item */
                        uint64_t last_request_time;
                        /* The peer whose requested_inventories holds it */
                        struct ntb_network_peer *requester;
                };

                struct {
                        /* All types apart from the stub type
                         * (including the rejected inventories) have a
                         * expiry time which we'll use to garbage
                         * collect when the item gets too old */
                        int64_t expires_time;

                        struct ntb_blob *blob;
                };
        };
};

struct ntb_network_delayed_broadcast {
        struct ntb_list link;
        uint8_t hash[NTB_PROTO_HASH_LENGTH];
        struct ntb_main_context_source *source;
        struct ntb_network *nw;
};

NTB_SLICE_ALLOCATOR(struct ntb_network_inventory,
                    ntb_network_inventory_allocator);
NTB_SLICE_ALLOCATOR(struct ntb_network_peer,
                    ntb_network_peer_allocator);
NTB_SLICE_ALLOCATOR(struct ntb_network_addr,
                    ntb_network_addr_allocator);

/* This project used to hard-code a hand-picked "from the official Python
 * client" address list here. Verified by direct TCP connect: all 10 were
 * dead (0/10 reachable) -- unsurprising for addresses frozen in source since
 * this fork's 2014 origin, since long-running node operators rotate. A
 * hard-coded list goes stale by nature and, worse, actively slowed down
 * connecting to real peers: connect_queue_cb() picks a random eligible
 * candidate, so with dead entries in the pool a large fraction of picks
 * burned a multi-second TCP connect timeout before trying a live one.
 * Discovery now relies on DNS bootstrap (self-updating -- whoever controls
 * the DNS records can rotate them without a client update), the persisted
 * peer history from previous runs, and unsolicited addr gossip from peers. */

static void dns_bootstrap_cb(const struct ntb_netaddress *, void *);

static void
update_all_listen_socket_sources(struct ntb_network *nw);

static bool
connection_event_cb(struct ntb_listener *listener,
                    void *data);

static void
save_addr_list_cb(struct ntb_main_context_source *source,
                  void *user_data)
{
        struct ntb_network *nw = user_data;
        struct ntb_buffer buffer;
        struct ntb_network_addr *addr;
        struct ntb_store_addr *store_addr;
        int n_addrs = 0;
        int64_t now = ntb_main_context_get_wall_clock(NULL);
        int64_t age;

        ntb_buffer_init(&buffer);

        ntb_list_for_each(addr, &nw->addrs, link) {
                if (!ntb_peer_retained(now, addr->advertise_time, addr->last_success_wall) &&
                    addr->type == NTB_NETWORK_ADDR_DISCOVERED)
                        continue;

                ntb_buffer_ensure_size(&buffer,
                                       buffer.length + sizeof *store_addr);
                store_addr =
                        (struct ntb_store_addr *) (buffer.data + buffer.length);
                store_addr->timestamp = addr->advertise_time;
                store_addr->stream = addr->stream;
                store_addr->services = addr->services;
                store_addr->address = addr->address;
                store_addr->last_success = addr->last_success_wall;
                store_addr->last_attempt = addr->last_attempt_wall;
                store_addr->retry = addr->retry_wall;
                store_addr->failures = addr->consecutive_failures;
                buffer.length += sizeof *store_addr;
                n_addrs++;
        }

        /* This function takes ownership of the buffer */
        ntb_store_save_addr_list(NULL, /* default store */
                                 (struct ntb_store_addr *) buffer.data,
                                 n_addrs);

        nw->addr_dirty = false;
        nw->last_save_us = ntb_main_context_get_monotonic_clock(NULL);
}

static void
free_inventory(struct ntb_network_inventory *inv)
{
        switch (inv->state) {
        case NTB_NETWORK_INV_STATE_IN_MEMORY:
                assert(inv->blob);
                ntb_blob_unref(inv->blob);
                break;
        case NTB_NETWORK_INV_STATE_ON_DISK:
                assert(inv->blob == NULL);
                break;
        case NTB_NETWORK_INV_STATE_STUB:
        case NTB_NETWORK_INV_STATE_REJECTED:
                break;
        }

        ntb_slice_free(&ntb_network_inventory_allocator, inv);
}

/* How long a failure keeps this address away depends on what it is: one the
 * operator named, one that has worked lately, or one nobody knows. */
static enum ntb_peer_kind
addr_kind(const struct ntb_network_addr *addr)
{
        if (addr->type == NTB_NETWORK_ADDR_EXPLICITLY_ADDED)
                return NTB_PEER_EXPLICIT;
        if (ntb_peer_proven(ntb_main_context_get_wall_clock(NULL), addr->last_success_wall))
                return NTB_PEER_PROVEN;
        return NTB_PEER_DISCOVERED;
}

static void
dial_again_after(struct ntb_network *nw, struct ntb_network_addr *addr, unsigned delay)
{
        addr->next_attempt_us = ntb_main_context_get_monotonic_clock(NULL) + delay * UINT64_C(1000000);
        addr->retry_wall = ntb_main_context_get_wall_clock(NULL) + delay;
        nw->addr_dirty = true;
}

static void
address_failed(struct ntb_network *nw, struct ntb_network_addr *addr, unsigned retry)
{
        unsigned delay;
        if (addr->consecutive_failures < 32)
                addr->consecutive_failures++;
        delay = ntb_peer_backoff_kind(addr_kind(addr), addr->consecutive_failures,
                                      (unsigned) rand());
        delay = MAX(delay, MIN(retry, 3600));
        dial_again_after(nw, addr, delay);
}

/* Whether the computer has slept and woken in the last minute. It goes by the
 * wall clock: the monotonic one is read once for each turn of the main loop and
 * can still be from before the sleep. Connections that died in the sleep are
 * reported by the first poll after it, before ntb_network_every_second has
 * noticed anything, so a clock that is already far past its last call counts
 * as well. */
static bool
woke_lately(const struct ntb_network *nw)
{
        int64_t now = ntb_main_context_get_wall_clock(NULL);

        return now < nw->grace_end_wall ||
               (nw->last_second_wall &&
                now - nw->last_second_wall > nw->sleep_seconds);
}

/* A connection could not be made, or was lost. Right after a wake it may be our
 * own network that is not back yet, and counting that would put the best
 * addresses away for a minute or more, one after the other: they are tried
 * again in seconds, as an address the operator named is, and nothing is counted.
 * A peer that answers with a refusal is not one of these, for then the network
 * is there (NTB_CONNECTION_EVENT_REJECTED). */
static void
connection_failed(struct ntb_network *nw, struct ntb_network_addr *addr)
{
        if (woke_lately(nw))
                dial_again_after(nw, addr,
                                 ntb_peer_backoff_kind(NTB_PEER_EXPLICIT, 1,
                                                       (unsigned) rand()));
        else
                address_failed(nw, addr, 0);
}

static void
remove_peer(struct ntb_network *nw,
            struct ntb_network_peer *peer)
{
        struct ntb_network_inventory *inventory, *tmp;

        ntb_list_for_each_safe(inventory, tmp,
                               &peer->requested_inventories,
                               link) {
                ntb_hash_table_remove(nw->inventory_hash, inventory);
                free_inventory(inventory);
        }
        ntb_buffer_destroy(&peer->wanted);

        if (peer->addr && !peer->neutral_close)
                connection_failed(nw, peer->addr);
        ntb_connection_free(peer->connection);

        if (peer->addr) {
                nw->n_unconnected_addrs++;
                peer->addr->connected = false;
        }
        switch (peer->direction) {
        case NTB_NETWORK_OUTGOING:
                nw->n_outgoing_peers--;
                break;
        case NTB_NETWORK_INCOMING:
                nw->n_incoming_peers--;
                break;
        }

        ntb_list_remove(&peer->link);
        ntb_slice_free(&ntb_network_peer_allocator, peer);

        update_all_listen_socket_sources(nw);
}

static void
remove_addr(struct ntb_network *nw,
            struct ntb_network_addr *addr)
{
        assert(!addr->connected);

        ntb_list_remove(&addr->link);
        ntb_slice_free(&ntb_network_addr_allocator, addr);
        nw->n_unconnected_addrs--;
}

static bool
can_connect_to_addr(struct ntb_network *nw,
                    struct ntb_network_addr *addr)
{
        uint64_t now = ntb_main_context_get_monotonic_clock(NULL);

        if (addr->connected)
                return false;
        if (!nw->allow_private_addresses) {
                struct ntb_network_peer *peer;
                ntb_list_for_each(peer, &nw->peers, link) {
                        const struct ntb_netaddress *remote = ntb_connection_get_remote_address(peer->connection);
                        if (!memcmp(remote->host, addr->address.host, sizeof remote->host))
                                return false;
                }
        }

        if (now < addr->next_attempt_us)
                return false;

        if (nw->only_use_explicit_addresses &&
            addr->type != NTB_NETWORK_ADDR_EXPLICITLY_ADDED)
                return false;

        return true;
}

static void
send_version_to_peer(struct ntb_network *nw,
                     struct ntb_network_peer *peer)
{
        uint16_t local_port;
        struct ntb_network_listen_socket *listen_socket;

        if (ntb_list_empty(&nw->listen_sockets)) {
                local_port = NTB_PROTO_DEFAULT_PORT;
        } else {
                listen_socket =
                        ntb_container_of(nw->listen_sockets.next,
                                         struct ntb_network_listen_socket,
                                         link);
                local_port = listen_socket->address.port;
        }

        ntb_connection_send_version(peer->connection, nw->nonce, local_port);
}

static struct ntb_network_peer *
add_peer(struct ntb_network *nw,
         struct ntb_connection *conn)
{
        struct ntb_network_peer *peer;
        struct ntb_signal *command_signal;

        peer = ntb_slice_alloc(&ntb_network_peer_allocator);

        peer->state = NTB_NETWORK_PEER_STATE_AWAITING_VERACK_OUT;
        peer->received_version = false;
        peer->services = 0;
        peer->setup_started_us = ntb_main_context_get_monotonic_clock(NULL);
        peer->neutral_close = false;
        peer->user_agent[0] = '\0';
        peer->objects_received = 0;
        peer->by_name = false;
        peer->sent_inv = false;
        peer->counted = false;
        peer->clock = 0;

        command_signal = ntb_connection_get_event_signal(conn);
        ntb_signal_add(command_signal, &peer->event_listener);

        peer->event_listener.notify = connection_event_cb;
        peer->network = nw;
        peer->addr = NULL;
        peer->connection = conn;

        ntb_list_init(&peer->requested_inventories);
        ntb_buffer_init(&peer->wanted);
        peer->wanted_start = 0;
        peer->connected_us = 0;
        peer->progress_us = 0;
        peer->paused_until_us = 0;
        peer->drops_early_getdata = false;

        ntb_list_insert(&nw->peers, &peer->link);

        update_all_listen_socket_sources(nw);

        return peer;
}

static bool
connect_to_addr(struct ntb_network *nw,
                struct ntb_network_addr *addr)
{
        struct ntb_connection *connection;
        struct ntb_network_peer *peer;
        struct ntb_error *error = NULL;

        addr->last_connect_time = ntb_main_context_get_monotonic_clock(NULL);
        nw->attempts++;
        addr->last_attempt_wall = ntb_main_context_get_wall_clock(NULL);
        nw->addr_dirty = true;

        if (nw->use_proxy) {
                connection = ntb_connection_connect_proxy(&nw->proxy_address,
                                                          &addr->address,
                                                          &error);
        } else {
                connection = ntb_connection_connect(&addr->address, &error);
        }

        if (connection == NULL) {
                ntb_log("%s", error->message);
                ntb_error_clear(&error);
                connection_failed(nw, addr);
                return false;
        }

        peer = add_peer(nw, connection);

        peer->addr = addr;

        peer->direction = NTB_NETWORK_OUTGOING;
        nw->n_outgoing_peers++;

        if (!nw->use_proxy)
                send_version_to_peer(nw, peer);

        return true;
}

static bool
has_peer_by_name(struct ntb_network *nw)
{
        struct ntb_network_peer *peer;

        ntb_list_for_each(peer, &nw->peers, link) {
                if (peer->by_name)
                        return true;
        }

        return false;
}

/* Behind a proxy our own resolver is not asked (it would learn whom we look
 * for): the proxy is given a bootstrap host's name, one of them at a time and
 * each in turn. */
static void
bootstrap_through_proxy(struct ntb_network *nw)
{
        const struct ntb_bootstrap_host *host =
                &ntb_bootstrap_hosts[nw->proxy_bootstrap_count++ %
                                     NTB_N_BOOTSTRAP_HOSTS];
        struct ntb_connection *connection;
        struct ntb_network_peer *peer;
        struct ntb_error *error = NULL;

        nw->attempts++;
        connection = ntb_connection_connect_proxy_name(&nw->proxy_address,
                                                       host->name,
                                                       host->port,
                                                       &error);
        if (connection == NULL) {
                ntb_log("%s", error->message);
                ntb_error_clear(&error);
                return;
        }

        peer = add_peer(nw, connection);
        peer->by_name = true;
        peer->direction = NTB_NETWORK_OUTGOING;
        nw->n_outgoing_peers++;
}

static void
schedule_next_bootstrap(struct ntb_network *nw, uint64_t now)
{
        nw->next_bootstrap_us = now + (nw->bootstrap_backoff + (unsigned) rand() % 16) * UINT64_C(1000000);
        nw->bootstrap_backoff = MIN(nw->bootstrap_backoff * 2, 900);
}

void
ntb_network_for_each_peer(struct ntb_network *nw,
                          void (*callback)(const struct ntb_network_peer_info *,
                                           void *),
                          void *user_data)
{
        uint64_t now = ntb_main_context_get_monotonic_clock(NULL);
        struct ntb_network_peer *peer;

        ntb_list_for_each(peer, &nw->peers, link) {
                struct ntb_network_peer_info info;

                if (peer->state != NTB_NETWORK_PEER_STATE_CONNECTED)
                        continue;

                info.address = ntb_connection_get_remote_address_string(peer->connection);
                info.user_agent = peer->user_agent;
                info.outgoing = peer->direction == NTB_NETWORK_OUTGOING;
                info.tls = ntb_connection_is_tls(peer->connection);
                info.connected_seconds = (now - peer->connected_us) / 1000000;
                info.objects = peer->objects_received;
                callback(&info, user_data);
        }
}

void
ntb_network_get_peer_stats(struct ntb_network *nw,
                           struct ntb_network_peer_stats *stats)
{
        struct ntb_network_peer *peer;
        struct ntb_network_addr *addr;
        memset(stats, 0, sizeof *stats);
        ntb_list_for_each(peer, &nw->peers, link) {
                if (peer->direction == NTB_NETWORK_OUTGOING) {
                        if (peer->state == NTB_NETWORK_PEER_STATE_CONNECTED)
                                stats->established_outgoing++;
                        else
                                stats->pending_outgoing++;
                } else if (peer->state == NTB_NETWORK_PEER_STATE_CONNECTED) {
                        stats->established_incoming++;
                }
        }
        ntb_list_for_each(addr, &nw->addrs, link) {
                stats->known_addresses++;
                stats->eligible_addresses += can_connect_to_addr(nw, addr);
        }
        stats->attempts = nw->attempts;
        stats->setup_timeouts = nw->setup_timeouts;
        stats->rejections = nw->rejections;
        stats->lists = nw->catch_up.lists;
        stats->clock_off = nw->clock_off;
        stats->caught_up = nw->catch_up.done &&
                           !ntb_clock_wrong(nw->clock_off);
}

static void
pump_requests(struct ntb_network *nw, struct ntb_network_peer *peer);
static void
release_stalled_requests(struct ntb_network *nw, struct ntb_network_peer *peer);
static size_t
n_wanted(const struct ntb_network_peer *peer);

static void
retry_preferred_listen_port(struct ntb_network *nw);

void
ntb_network_tick(struct ntb_network *nw)
{
        uint64_t now = ntb_main_context_get_monotonic_clock(NULL);
        struct ntb_network_peer *peer, *tmp;
        struct ntb_network_addr *addr, *selected;
        struct ntb_network_peer_stats stats;
        unsigned pending_limit = nw->use_proxy ? 4 : 16;
        /* The tick runs on every main loop iteration; downloads are topped up
         * four times a second, and by nothing else (see pump_requests) */
        bool pump = now - nw->last_pump_us >= NTB_NETWORK_PUMP_INTERVAL_US;

        if (pump)
                nw->last_pump_us = now;

        if (nw->listen_fallback_note) {
                ntb_log("Cannot listen on port %s (%s); listening on port "
                        "%d and trying again every %" PRIu64 " seconds",
                        nw->preferred_listen_port,
                        nw->listen_fallback_note,
                        ntb_network_listen_port(nw),
                        nw->listen_retry_interval_us / 1000000);
                ntb_free(nw->listen_fallback_note);
                nw->listen_fallback_note = NULL;
        }

        if (nw->preferred_listen_port && now >= nw->listen_retry_us) {
                nw->listen_retry_us = now + nw->listen_retry_interval_us;
                retry_preferred_listen_port(nw);
        }

        if (nw->bootstrap_job && ntb_dns_bootstrap_poll(nw->bootstrap_job, dns_bootstrap_cb, nw)) {
                ntb_dns_bootstrap_free(nw->bootstrap_job);
                nw->bootstrap_job = NULL;
        }
        ntb_network_get_peer_stats(nw, &stats);
        if (nw->bootstrap_enabled && !nw->bootstrap_job && stats.established_outgoing < 5 &&
            now >= nw->next_bootstrap_us) {
                nw->bootstrap_job = ntb_dns_bootstrap_start();
                schedule_next_bootstrap(nw, now);
        }
        if (nw->proxy_bootstrap_enabled && stats.established_outgoing < 5 &&
            now >= nw->next_bootstrap_us && !has_peer_by_name(nw)) {
                bootstrap_through_proxy(nw);
                schedule_next_bootstrap(nw, now);
        }
        ntb_list_for_each_safe(peer, tmp, &nw->peers, link) {
                if (pump && peer->received_version) {
                        release_stalled_requests(nw, peer);
                        pump_requests(nw, peer);
                }
                /* While hashes wait on a queue, the loop must not sleep past
                 * the next pump: with nothing else to do it sleeps a second */
                if (n_wanted(peer))
                        ntb_main_context_wake_within(
                                NULL,
                                nw->last_pump_us +
                                NTB_NETWORK_PUMP_INTERVAL_US - now);
                if (peer->state == NTB_NETWORK_PEER_STATE_CONNECTED)
                        continue;
                if (peer->direction == NTB_NETWORK_OUTGOING &&
                    stats.established_outgoing >= nw->max_outgoing_peers) {
                        peer->neutral_close = true;
                        remove_peer(nw, peer);
                } else if (ntb_peer_setup_expired(now, peer->setup_started_us, nw->use_proxy)) {
                        nw->setup_timeouts++;
                        ntb_log("Peer setup timed out: %s",
                                ntb_connection_get_remote_address_string(peer->connection));
                        remove_peer(nw, peer);
                }
        }
        if (nw->addr_dirty && now - nw->last_save_us >= UINT64_C(2000000))
                save_addr_list_cb(NULL, nw);
        ntb_network_get_peer_stats(nw, &stats);
        if (now - nw->dial_refill_us >= UINT64_C(1000000)) {
                nw->dial_tokens = 4;
                nw->dial_refill_us = now;
        }
        while (stats.established_outgoing < nw->max_outgoing_peers &&
               stats.pending_outgoing < pending_limit && nw->dial_tokens) {
                /* Reservoir sampling is uniform and never indexes past the list. */
                unsigned count = 0;
                struct ntb_network_addr *preferred = NULL;
                unsigned preferred_count = 0;
                selected = NULL;
                ntb_list_for_each(addr, &nw->addrs, link) {
                        if (!can_connect_to_addr(nw, addr))
                                continue;
                        if ((unsigned) rand() % ++count == 0)
                                selected = addr;
                        if (addr->last_success_wall &&
                            (unsigned) rand() % ++preferred_count == 0)
                                preferred = addr;
                }
                if (preferred && nw->attempts % 4 != 3)
                        selected = preferred;
                if (!selected)
                        break;
                nw->dial_tokens--;
                if (connect_to_addr(nw, selected)) {
                        selected->connected = true;
                        nw->n_unconnected_addrs--;
                        stats.pending_outgoing++;
                }
        }
}

static struct ntb_network_addr *
new_addr(struct ntb_network *nw)
{
        struct ntb_network_addr *addr;

        addr = ntb_slice_alloc(&ntb_network_addr_allocator);
        memset(addr, 0, sizeof *addr);

        ntb_list_insert(&nw->addrs, &addr->link);
        addr->connected = false;
        addr->type = NTB_NETWORK_ADDR_DISCOVERED;
        nw->n_unconnected_addrs++;

        addr->last_connect_time = 0;

        return addr;
}

static void
broadcast_addr(struct ntb_network *nw,
               struct ntb_network_addr *addr)
{
        struct ntb_network_peer *peer;

        ntb_list_for_each(peer, &nw->peers, link) {
                if (peer->state == NTB_NETWORK_PEER_STATE_CONNECTED) {
                        ntb_connection_begin_addr(peer->connection);
                        ntb_connection_add_addr_address(peer->connection,
                                                        addr->advertise_time,
                                                        addr->stream,
                                                        addr->services,
                                                        &addr->address);
                        ntb_connection_end_addr(peer->connection);
                }
        }
}

static void
queue_save_addr_list(struct ntb_network *nw)
{
        nw->addr_dirty = true;
}

static struct ntb_network_addr *
find_address(struct ntb_network *nw,
             const struct ntb_netaddress *address)
{
        struct ntb_network_addr *addr;

        ntb_list_for_each(addr, &nw->addrs, link) {
                if (!memcmp(addr->address.host,
                            address->host,
                            sizeof address->host) &&
                    addr->address.port == address->port)
                        return addr;
        }

        return NULL;
}

static struct ntb_network_addr *
add_addr(struct ntb_network *nw,
         int64_t timestamp,
         uint32_t stream,
         uint64_t services,
         const struct ntb_netaddress *address)
{
        int64_t now = ntb_main_context_get_wall_clock(NULL);
        struct ntb_network_addr *addr;

        /* Keep dialing history longer than the gossip advertisement window. */
        if (timestamp <= 0 || stream != 1 || !address->port ||
            (timestamp <= now && now - timestamp >= 86400))
                return NULL;

        /* Don't let addresses be advertised in the future */
        if (timestamp > now)
                timestamp = now;

        /* Check if we already have this addr */
        addr = find_address(nw, address);
        if (addr) {
                if (addr->advertise_time < timestamp) {
                        addr->advertise_time = timestamp;
                        queue_save_addr_list(nw);
                        broadcast_addr(nw, addr);
                }
                return addr;
        }

        if (ntb_list_length(&nw->addrs) >= NTB_NETWORK_MAX_ADDRESSES)
                return NULL;
        addr = new_addr(nw);
        addr->advertise_time = timestamp;
        addr->stream = stream;
        addr->services = services;
        addr->address = *address;

        queue_save_addr_list(nw);

        broadcast_addr(nw, addr);


        return addr;
}

static void
send_addresses(struct ntb_network *nw,
               struct ntb_network_peer *peer)
{
        struct ntb_network_addr *addr;
        int64_t now = ntb_main_context_get_wall_clock(NULL);
        int64_t age;

        ntb_connection_begin_addr(peer->connection);

        ntb_list_for_each(addr, &nw->addrs, link) {
                age = now - addr->advertise_time;

                if (age > NTB_NETWORK_MAX_ADDR_AGE)
                        continue;

                ntb_connection_add_addr_address(peer->connection,
                                                addr->advertise_time,
                                                addr->stream,
                                                addr->services,
                                                &addr->address);
        }

        ntb_connection_end_addr(peer->connection);
}

static void
send_inventory_list(int64_t now,
                    struct ntb_list *list,
                    struct ntb_network_peer *peer)
{
        struct ntb_network_inventory *inv;

        ntb_list_for_each(inv, list, link) {
                if (inv->expires_time <= now)
                        continue;

                ntb_connection_add_inv_hash(peer->connection, inv->hash);
        }
}

static void
send_inventory(struct ntb_network *nw,
               struct ntb_network_peer *peer)
{
        int64_t now = ntb_main_context_get_wall_clock(NULL);

        ntb_connection_begin_inv(peer->connection);

        send_inventory_list(now, &nw->in_memory_inventories, peer);
        send_inventory_list(now, &nw->on_disk_inventories, peer);

        ntb_connection_end_inv(peer->connection);
}

static bool
connection_established(struct ntb_network *nw,
                       struct ntb_network_peer *peer)
{
        struct ntb_network_peer_stats stats;
        ntb_network_get_peer_stats(nw, &stats);
        if (peer->direction == NTB_NETWORK_OUTGOING &&
            stats.established_outgoing >= nw->max_outgoing_peers) {
                peer->neutral_close = true;
                remove_peer(nw, peer);
                return false;
        }
        peer->state = NTB_NETWORK_PEER_STATE_CONNECTED;
        /* PyBitmessage's rule: TLS when the other side offers it. The
         * side that accepted the connection is the TLS server. */
        if ((peer->services & NTB_PROTO_NODE_SSL) && ntb_tls_available() &&
            !ntb_connection_start_tls(peer->connection,
                                      peer->direction == NTB_NETWORK_INCOMING))
                return false;
        if (peer->addr && peer->direction == NTB_NETWORK_OUTGOING) {
                peer->addr->last_success_wall = ntb_main_context_get_wall_clock(NULL);
                peer->addr->consecutive_failures = 0;
                peer->addr->next_attempt_us = 0;
                peer->addr->retry_wall = 0;
                queue_save_addr_list(nw);
        }
        send_addresses(nw, peer);
        send_inventory(nw, peer);
        /* Optional extension. PyBitmessage sends addr unsolicited after the
         * handshake and does not implement getaddr. */
        ntb_connection_send_getaddr(peer->connection);
        return true;
}

static bool
handle_version(struct ntb_network *nw,
               struct ntb_network_peer *peer,
               struct ntb_connection_version_event *event)
{
        const char *remote_address_string =
                ntb_connection_get_remote_address_string(peer->connection);
        struct ntb_network_addr *addr;
        struct ntb_netaddress remote_address;
        char user_agent_buf[64];
        uint64_t stream = 1;
        const uint8_t *p;
        uint32_t length;
        int i;

        /* Sanitize the user agent by stripping dodgy-looking
         * characters and cropping to a maximum length */
        for (i = 0;
             i < MIN(event->user_agent.length, sizeof user_agent_buf - 1);
             i++) {
                if (event->user_agent.data[i] < ' ' ||
                    event->user_agent.data[i] > 0x7f)
                        user_agent_buf[i] = '?';
                else
                        user_agent_buf[i] = event->user_agent.data[i];
        }
        user_agent_buf[i] = '\0';
        memcpy(peer->user_agent, user_agent_buf, i + 1);
        peer->drops_early_getdata = strncmp(user_agent_buf, "/PyBitmessage:",
                                            strlen("/PyBitmessage:")) == 0;

        ntb_log("Received version command from %s with user agent %s",
                remote_address_string,
                user_agent_buf);

        if (event->nonce == nw->nonce) {
                ntb_log("Connected to self from %s", remote_address_string);
                remove_peer(nw, peer);
                return false;
        }

        if (event->version != NTB_PROTO_VERSION) {
                ntb_log("Client %s is using unsupported protocol version "
                        "%" PRIu32,
                        remote_address_string,
                        event->version);
                remove_peer(nw, peer);
                return false;
        }

        if (event->stream_numbers.n_ints >= 1) {
                p = event->stream_numbers.values;
                length = 16;
                ntb_proto_get_var_int(&p, &length, &stream);
        }

        remote_address = *ntb_connection_get_remote_address(peer->connection);
        remote_address.port = event->addr_from.port;
        /* A host reached by name has no address of ours to remember */
        addr = peer->by_name ? NULL : add_addr(nw,
                                               event->timestamp,
                                               stream,
                                               event->services,
                                               &remote_address);

        if (addr && peer->addr == NULL && !addr->connected) {
                peer->addr = addr;
                addr->connected = true;
                nw->n_unconnected_addrs--;
        }

        /* The first version alone says when this peer came and what its clock
         * shows. Another one would be a second say about the clock, and would
         * put off the time from which its silence counts (ntb_peer_told). */
        if (!peer->received_version) {
                peer->connected_us = ntb_main_context_get_monotonic_clock(NULL);
                peer->clock = ntb_peer_clock(event->timestamp,
                                             peer->connected_us);
        }
        peer->received_version = true;
        peer->services = event->services;
        ntb_connection_send_verack(peer->connection);

        switch (peer->state) {
        case NTB_NETWORK_PEER_STATE_AWAITING_VERACK_OUT:
        case NTB_NETWORK_PEER_STATE_AWAITING_VERACK_IN:
        case NTB_NETWORK_PEER_STATE_CONNECTED:
                break;

        case NTB_NETWORK_PEER_STATE_AWAITING_VERSION_OUT:
                return connection_established(nw, peer);

        case NTB_NETWORK_PEER_STATE_AWAITING_VERSION_IN:
                send_version_to_peer(nw, peer);
                peer->state = NTB_NETWORK_PEER_STATE_AWAITING_VERACK_IN;
                break;
        }

        return true;
}

static bool
handle_verack(struct ntb_network *nw,
              struct ntb_network_peer *peer)
{
        switch (peer->state) {
        case NTB_NETWORK_PEER_STATE_AWAITING_VERACK_OUT:
                if (peer->received_version)
                        return connection_established(nw, peer);
                else
                        peer->state = NTB_NETWORK_PEER_STATE_AWAITING_VERSION_OUT;
                break;

        case NTB_NETWORK_PEER_STATE_AWAITING_VERACK_IN:
                return connection_established(nw, peer);

        case NTB_NETWORK_PEER_STATE_AWAITING_VERSION_OUT:
        case NTB_NETWORK_PEER_STATE_AWAITING_VERSION_IN:
        case NTB_NETWORK_PEER_STATE_CONNECTED:
                break;
        }

        return true;
}

static void
request_inventory(struct ntb_network *nw,
                  struct ntb_network_peer *peer,
                  const uint8_t *hash)
{
        struct ntb_network_inventory *inv;

        inv = ntb_slice_alloc(&ntb_network_inventory_allocator);

        inv->state = NTB_NETWORK_INV_STATE_STUB;
        memcpy(inv->hash, hash, NTB_PROTO_HASH_LENGTH);

        inv->last_request_time = ntb_main_context_get_monotonic_clock(NULL);
        inv->requester = peer;

        ntb_list_insert(&peer->requested_inventories, &inv->link);

        ntb_hash_table_set(nw->inventory_hash, inv);

        ntb_connection_add_getdata_hash(peer->connection, hash);
}

static size_t
n_wanted(const struct ntb_network_peer *peer)
{
        return (peer->wanted.length - peer->wanted_start) / NTB_PROTO_HASH_LENGTH;
}

static void
queue_wanted(struct ntb_network_peer *peer, const uint8_t *hash)
{
        if (n_wanted(peer) < NTB_NETWORK_MAX_WANTED_PER_PEER)
                ntb_buffer_append(&peer->wanted, hash, NTB_PROTO_HASH_LENGTH);
}

/* Requests objects this peer advertised, up to its share of requests in
 * flight. A hash already requested from another peer stays queued here,
 * so that if that peer stalls this one can still be asked for it. Only the
 * tick calls this: it walks the whole queue, which the peer fills, so no
 * message of a peer may set it off */
static void
pump_requests(struct ntb_network *nw, struct ntb_network_peer *peer)
{
        uint64_t now = ntb_main_context_get_monotonic_clock(NULL);
        struct ntb_network_inventory *inv;
        uint8_t hash[NTB_PROTO_HASH_LENGTH];
        size_t in_flight, scan;
        bool started = false;

        /* Peers may pipeline inv ahead of finishing the handshake; their
         * version is enough to know what they are. */
        if (!peer->received_version ||
            (peer->drops_early_getdata &&
             now < peer->connected_us +
                   NTB_NETWORK_REQUEST_QUIET_TIME * UINT64_C(1000000)) ||
            now < peer->paused_until_us)
                return;

        in_flight = ntb_list_length(&peer->requested_inventories);

        for (scan = n_wanted(peer);
             scan > 0 && in_flight < NTB_NETWORK_MAX_REQUESTS_PER_PEER;
             scan--) {
                memcpy(hash, peer->wanted.data + peer->wanted_start,
                       NTB_PROTO_HASH_LENGTH);
                peer->wanted_start += NTB_PROTO_HASH_LENGTH;
                inv = ntb_hash_table_get(nw->inventory_hash, hash);

                if (inv == NULL) {
                        if (!started) {
                                ntb_connection_begin_getdata(peer->connection);
                                if (in_flight == 0)
                                        peer->progress_us = now;
                                started = true;
                        }
                        request_inventory(nw, peer, hash);
                        in_flight++;
                } else if (inv->state == NTB_NETWORK_INV_STATE_STUB &&
                           inv->requester != peer) {
                        queue_wanted(peer, hash);
                }
        }

        if (started)
                ntb_connection_end_getdata(peer->connection);

        /* Drop the consumed front once it's most of the buffer */
        if (peer->wanted_start > peer->wanted.length / 2) {
                memmove(peer->wanted.data,
                        peer->wanted.data + peer->wanted_start,
                        peer->wanted.length - peer->wanted_start);
                peer->wanted.length -= peer->wanted_start;
                peer->wanted_start = 0;
        }
}

/* A peer that has stopped delivering gives its requests back: other peers
 * that advertised the same objects pick them up, and the hashes go back
 * on this peer's own queue for after its pause. */
static void
release_stalled_requests(struct ntb_network *nw, struct ntb_network_peer *peer)
{
        uint64_t now = ntb_main_context_get_monotonic_clock(NULL);
        struct ntb_network_inventory *inv, *tmp;

        if (ntb_list_empty(&peer->requested_inventories) ||
            now - peer->progress_us <
            NTB_NETWORK_REQUEST_STALL_TIME * UINT64_C(1000000))
                return;

        ntb_list_for_each_safe(inv, tmp, &peer->requested_inventories, link) {
                queue_wanted(peer, inv->hash);
                ntb_list_remove(&inv->link);
                ntb_hash_table_remove(nw->inventory_hash, inv);
                free_inventory(inv);
        }

        peer->paused_until_us =
                now + NTB_NETWORK_REQUEST_PAUSE_TIME * UINT64_C(1000000);
}

static bool
handle_inv(struct ntb_network *nw,
           struct ntb_network_peer *peer,
           struct ntb_connection_inv_event *event)
{
        struct ntb_network_inventory *inv;
        const uint8_t *hash;
        uint64_t i;

        /* Told what it has, even if that is nothing. notbit's nodes send a long
         * list in pieces: a full one is not taken for the last */
        if (event->n_inventories != NTB_CONNECTION_MAX_HASHES)
                peer->sent_inv = true;

        for (i = 0; i < event->n_inventories; i++) {
                hash = event->inventories + i * NTB_PROTO_HASH_LENGTH;
                inv = ntb_hash_table_get(nw->inventory_hash, hash);

                /* Kept also while another peer is asked for it: if that one
                 * stalls or goes, it is asked of this one */
                if (inv == NULL ||
                    (inv->state == NTB_NETWORK_INV_STATE_STUB &&
                     inv->requester != peer))
                        queue_wanted(peer, hash);
        }

        /* Nothing is asked for here: a pump walks the whole queue, which the
         * peer fills, so it must not run as often as the peer likes. The tick
         * runs it */
        return true;
}

static bool
should_reject(const uint8_t *payload,
              size_t payload_length,
              int64_t expires_time,
              const char *source_note)
{
        int64_t now = ntb_main_context_get_wall_clock(NULL);
        int64_t remaining_time;

        if (expires_time + NTB_PROTO_EXTRA_AGE <= now) {
                ntb_log("Rejecting object from %s which already expired "
                        "%" PRIi64 " seconds ago",
                        source_note,
                        now - expires_time);
                return true;
        }

        remaining_time = expires_time - now;

        if (remaining_time >= NTB_PROTO_MAX_AGE) {
                ntb_log("Rejecting object from %s which expires "
                        "in %" PRIi64 " seconds",
                        source_note,
                        expires_time - now);
                return true;
        }

        if (!ntb_pow_check(payload,
                           payload_length,
                           NTB_PROTO_MIN_POW_PER_BYTE,
                           NTB_PROTO_MIN_POW_EXTRA_BYTES,
                           remaining_time)) {
                ntb_log("Rejecting object from %s because the proof-of-work is "
                        "too low",
                        source_note);
                return true;
        }

        return false;
}

static bool
handle_addr(struct ntb_network *nw,
            struct ntb_network_peer *peer,
            struct ntb_connection_addr_event *event)
{
        if (ntb_netaddress_is_allowed(&event->address,
                                      nw->allow_private_addresses)) {
                add_addr(nw,
                         event->timestamp,
                         event->stream,
                         event->services,
                         &event->address);
        }

        return true;
}

static void
use_inventory(struct ntb_network *nw,
              struct ntb_network_inventory *inv)
{
        if (inv->state != NTB_NETWORK_INV_STATE_IN_MEMORY)
                return;

        /* Move the item to the beginning of the list to make it the
         * last thing to be removed when the cache is full. */
        ntb_list_remove(&inv->link);
        ntb_list_insert(&nw->in_memory_inventories, &inv->link);
}

static bool
handle_getdata(struct ntb_network *nw,
               struct ntb_network_peer *peer,
               struct ntb_connection_getdata_event *event)
{
        struct ntb_network_inventory *inv;
        uint64_t i;

        for (i = 0; i < event->n_hashes; i++) {
                inv = ntb_hash_table_get(nw->inventory_hash,
                                         event->hashes + i *
                                         NTB_PROTO_HASH_LENGTH);
                if (inv && inv->state != NTB_NETWORK_INV_STATE_REJECTED) {
                        use_inventory(nw, inv);
                        ntb_connection_send_blob(peer->connection,
                                                 inv->hash,
                                                 inv->blob);
                }
        }

        return true;
}

static void
broadcast_inv(struct ntb_network *nw,
              const uint8_t *hash)
{
        struct ntb_network_peer *peer;

        ntb_list_for_each(peer, &nw->peers, link) {
                if (peer->state == NTB_NETWORK_PEER_STATE_CONNECTED) {
                        ntb_connection_begin_inv(peer->connection);
                        ntb_connection_add_inv_hash(peer->connection, hash);
                        ntb_connection_end_inv(peer->connection);
                }
        }
}

static void
free_delayed_broadcast(struct ntb_network_delayed_broadcast *data)
{
        ntb_list_remove(&data->link);
        ntb_main_context_remove_source(data->source);
        ntb_free(data);
}

static void
broadcast_delayed_inv_cb(struct ntb_main_context_source *source,
                         void *user_data)
{
        struct ntb_network_delayed_broadcast *data = user_data;

        broadcast_inv(data->nw, data->hash);
        free_delayed_broadcast(data);
}

static void
broadcast_delayed_inv(struct ntb_network *nw,
                      const uint8_t *hash)
{
        struct ntb_network_delayed_broadcast *data;
        int delay = rand() % 3 + 1;

        data = ntb_alloc(sizeof *data);

        memcpy(data->hash, hash, NTB_PROTO_HASH_LENGTH);
        data->nw = nw;
        ntb_list_insert(&nw->delayed_broadcasts, &data->link);
        data->source = ntb_main_context_add_timer(NULL,
                                                  delay,
                                                  broadcast_delayed_inv_cb,
                                                  data);
}

static void
reject_inventory(struct ntb_network *nw,
                 struct ntb_network_inventory *inv)
{
        struct ntb_network_inventory *old_inv;

        inv->state = NTB_NETWORK_INV_STATE_REJECTED;

        if (nw->n_rejected_inventories >=
            NTB_NETWORK_MAX_REJECTED_INVENTORIES) {
                /* Remove the rejected inventory that was added the
                 * earliest */
                old_inv = ntb_container_of(nw->rejected_inventories.prev,
                                           struct ntb_network_inventory,
                                           link);
                ntb_list_remove(&old_inv->link);
                ntb_hash_table_remove(nw->inventory_hash, old_inv);
                free_inventory(old_inv);
        } else {
                nw->n_rejected_inventories++;
        }

        ntb_list_insert(&nw->rejected_inventories, &inv->link);
}

static void
add_in_memory_inventory(struct ntb_network *nw,
                        struct ntb_network_inventory *inv)
{
        struct ntb_network_inventory *last_inv;

        assert(inv->blob);

        nw->in_memory_cache_size += inv->blob->size;
        ntb_list_insert(&nw->in_memory_inventories, &inv->link);
        inv->state = NTB_NETWORK_INV_STATE_IN_MEMORY;

        /* Prune the cache. Keep removing the last entry (ie, the
         * least-recently used) until the cache size is again below
         * the threshold or there is only one item left. */
        while (nw->in_memory_cache_size > NTB_NETWORK_MEMORY_CACHE_SIZE) {
                last_inv = ntb_container_of(nw->in_memory_inventories.prev,
                                            struct ntb_network_inventory,
                                            link);

                if (last_inv == inv)
                        break;

                assert(last_inv->blob);

                nw->in_memory_cache_size -= last_inv->blob->size;
                ntb_blob_unref(last_inv->blob);
                last_inv->blob = NULL;
                ntb_list_remove(&last_inv->link);
                ntb_list_insert(&nw->on_disk_inventories, &last_inv->link);
                last_inv->state = NTB_NETWORK_INV_STATE_ON_DISK;
        }
}

static void
add_object(struct ntb_network *nw,
           const uint8_t *object_data,
           size_t object_data_length,
           struct ntb_blob *blob,
           enum ntb_network_add_object_flags flags,
           const char *source_note)
{
        struct ntb_network_inventory *inv;
        uint8_t hash[NTB_PROTO_HASH_LENGTH];
        struct ntb_proto_object_header header;
        ssize_t header_size;

        header_size = ntb_proto_get_object_header(object_data,
                                                  object_data_length,
                                                  &header);

        if (header_size == -1) {
                ntb_log("Invalid object command received from %s",
                        source_note);
                return;
        }

        ntb_proto_double_hash(object_data,
                              object_data_length,
                              hash);

        inv = ntb_hash_table_get(nw->inventory_hash, hash);

        if (inv == NULL) {
                inv = ntb_slice_alloc(&ntb_network_inventory_allocator);
                memcpy(inv->hash, hash, NTB_PROTO_HASH_LENGTH);
                ntb_hash_table_set(nw->inventory_hash, inv);
        } else if (inv->state == NTB_NETWORK_INV_STATE_STUB) {
                ntb_list_remove(&inv->link);
        } else {
                /* We've already got this object so we'll just ignore it */
                return;
        }

        inv->expires_time = header.expires_time;

        if (!(flags & NTB_NETWORK_SKIP_VALIDATION) &&
            should_reject(object_data,
                          object_data_length,
                          header.expires_time,
                          source_note)) {
                reject_inventory(nw, inv);
        } else {
                if (blob) {
                        inv->blob = ntb_blob_ref(blob);
                } else {
                        inv->blob = ntb_blob_new(object_data,
                                                 object_data_length);
                }

                ntb_store_save_blob(NULL, hash, inv->blob);

                add_in_memory_inventory(nw, inv);

                if ((flags & NTB_NETWORK_DELAY))
                        broadcast_delayed_inv(nw, hash);
                else
                        broadcast_inv(nw, hash);

                ntb_signal_emit(&nw->new_object_signal, inv->blob);
        }
}

static bool
handle_object(struct ntb_network *nw,
              struct ntb_network_peer *peer,
              struct ntb_connection_object_event *event)
{
        peer->progress_us = ntb_main_context_get_monotonic_clock(NULL);
        peer->objects_received++;

        add_object(nw,
                   event->object_data,
                   event->object_data_length,
                   NULL, /* let add_object create the blob */
                   0, /* no flags */
                   ntb_connection_get_remote_address_string(peer->connection));

        return true;
}

static bool
connection_event_cb(struct ntb_listener *listener,
                    void *data)
{
        struct ntb_connection_event *event = data;
        struct ntb_network_peer *peer =
                ntb_container_of(listener,
                                 struct ntb_network_peer,
                                 event_listener);
        struct ntb_network *nw = peer->network;

        switch (event->type) {
        case NTB_CONNECTION_EVENT_REJECTED:
                nw->rejections++;
                if (peer->addr) {
                        address_failed(nw, peer->addr,
                            ((struct ntb_connection_rejected_event *) event)->retry_seconds);
                        peer->neutral_close = true;
                }
                remove_peer(nw, peer);
                return false;

        case NTB_CONNECTION_EVENT_ERROR:
        case NTB_CONNECTION_EVENT_CONNECT_FAILED:
                remove_peer(nw, peer);
                return false;

        case NTB_CONNECTION_EVENT_PROXY_CONNECTED:
                send_version_to_peer(nw, peer);
                return true;

        case NTB_CONNECTION_EVENT_VERSION:
                return handle_version(nw,
                                      peer,
                                      (struct ntb_connection_version_event *)
                                      event);

        case NTB_CONNECTION_EVENT_VERACK:
                return handle_verack(nw, peer);

        case NTB_CONNECTION_EVENT_INV:
                return handle_inv(nw,
                                  peer,
                                  (struct ntb_connection_inv_event *)
                                  event);

        case NTB_CONNECTION_EVENT_ADDR:
                return handle_addr(nw,
                                   peer,
                                   (struct ntb_connection_addr_event *)
                                   event);

        case NTB_CONNECTION_EVENT_GETDATA:
                return handle_getdata(nw,
                                      peer,
                                      (struct ntb_connection_getdata_event *)
                                      event);

        case NTB_CONNECTION_EVENT_OBJECT:
                return handle_object(nw,
                                     peer,
                                     (struct ntb_connection_object_event *)
                                     event);
        }

        return true;
}

static void
gc_requested_inventories(struct ntb_network *nw,
                         struct ntb_network_peer *peer)
{
        struct ntb_network_inventory *inv, *tmp;
        uint64_t now = ntb_main_context_get_monotonic_clock(NULL);

        ntb_list_for_each_safe(inv, tmp, &peer->requested_inventories, link) {
                if (now - inv->last_request_time >=
                    NTB_NETWORK_MAX_STUB_INVENTORY_AGE * UINT64_C(1000000)) {
                        ntb_list_remove(&inv->link);
                        ntb_hash_table_remove(nw->inventory_hash, inv);
                        free_inventory(inv);
                }
        }
}

static void
gc_inventories(struct ntb_network *nw,
               struct ntb_list *list)
{
        struct ntb_network_inventory *inv, *tmp;
        int64_t now = ntb_main_context_get_wall_clock(NULL);

        ntb_list_for_each_safe(inv, tmp, list, link) {
                if (inv->expires_time + NTB_PROTO_EXTRA_AGE <= now) {
                        if (inv->state == NTB_NETWORK_INV_STATE_REJECTED)
                                nw->n_rejected_inventories--;
                        else
                                ntb_store_delete_object(NULL, inv->hash);
                        ntb_list_remove(&inv->link);
                        ntb_hash_table_remove(nw->inventory_hash, inv);
                        free_inventory(inv);
                }
        }
}

static void
gc_addrs(struct ntb_network *nw)
{
        struct ntb_network_addr *addr, *tmp;
        int64_t now = ntb_main_context_get_wall_clock(NULL);

        ntb_list_for_each_safe(addr, tmp, &nw->addrs, link) {
                if (!ntb_peer_retained(now, addr->advertise_time, addr->last_success_wall) &&
                    addr->type == NTB_NETWORK_ADDR_DISCOVERED &&
                    !addr->connected)
                        remove_addr(nw, addr);
        }
}

static void
gc_timeout_cb(struct ntb_main_context_source *source,
              void *user_data)
{
        struct ntb_network *nw = user_data;
        struct ntb_network_peer *peer;

        ntb_list_for_each(peer, &nw->peers, link)
                gc_requested_inventories(nw, peer);

        gc_inventories(nw, &nw->in_memory_inventories);
        gc_inventories(nw, &nw->on_disk_inventories);
        gc_inventories(nw, &nw->rejected_inventories);

        gc_addrs(nw);
}

void
ntb_network_add_blob(struct ntb_network *nw,
                     struct ntb_blob *blob,
                     enum ntb_network_add_object_flags flags,
                     const char *source_note)
{
        add_object(nw,
                   blob->data,
                   blob->size,
                   blob,
                   flags,
                   source_note);
}

void
ntb_network_add_object_from_data(struct ntb_network *nw,
                                 const uint8_t *object_data,
                                 size_t object_data_length,
                                 enum ntb_network_add_object_flags flags,
                                 const char *source_note)
{
        add_object(nw,
                   object_data,
                   object_data_length,
                   NULL, /* let add_object create the blob */
                   flags,
                   source_note);
}

static void
store_for_each_blob_cb(const uint8_t *hash,
                       int64_t expires_time,
                       void *user_data)
{
        struct ntb_network *nw = user_data;
        struct ntb_network_inventory *inv;

        inv = ntb_hash_table_get(nw->inventory_hash, hash);

        /* Presumably this could only happen if somehow the store
         * reported the same hash twice. However it's probably better
         * to be safe */
        if (inv)
                return;

        inv = ntb_slice_alloc(&ntb_network_inventory_allocator);
        memcpy(inv->hash, hash, NTB_PROTO_HASH_LENGTH);
        inv->expires_time = expires_time;
        inv->blob = NULL;
        ntb_hash_table_set(nw->inventory_hash, inv);
        ntb_list_insert(&nw->on_disk_inventories, &inv->link);
        inv->state = NTB_NETWORK_INV_STATE_ON_DISK;
}

static void
store_for_each_addr_cb(const struct ntb_store_addr *addr,
                       void *user_data)
{
        struct ntb_network *nw = user_data;

        int64_t now = ntb_main_context_get_wall_clock(NULL);
        int64_t advertised = MIN(addr->timestamp, now);
        int64_t success = MIN(addr->last_success, now);
        struct ntb_network_addr *entry;
        if (addr->stream != 1 || !addr->address.port ||
            !ntb_peer_retained(now, advertised, success))
                return;
        /* Legacy local test stores can contain loopback endpoints under -L. */
        if (!nw->allow_private_addresses && !ntb_netaddress_is_allowed(&addr->address, false))
                return;
        entry = find_address(nw, &addr->address);
        if (!entry) {
                if (ntb_list_length(&nw->addrs) >= NTB_NETWORK_MAX_ADDRESSES)
                        return;
                entry = new_addr(nw);
                entry->address = addr->address;
        }
        entry->advertise_time = MAX(entry->advertise_time, advertised);
        entry->stream = 1;
        entry->services = addr->services;
        entry->last_success_wall = MAX(entry->last_success_wall, success);
        entry->last_attempt_wall = MIN(addr->last_attempt, now);
        /* A peer the operator named is dialed at once: what an earlier run
         * saved of its failures (an app that was quit all night) is no reason
         * to wait. Others wait for what their kind allows, no longer. */
        if (entry->type == NTB_NETWORK_ADDR_EXPLICITLY_ADDED) {
                entry->consecutive_failures = 0;
                entry->retry_wall = 0;
                entry->next_attempt_us = 0;
                return;
        }
        entry->consecutive_failures = MIN(addr->failures, 32);
        entry->retry_wall = MIN(addr->retry, now + (int64_t) ntb_peer_retry_limit(addr_kind(entry)));
        if (entry->retry_wall > now)
                entry->next_attempt_us = ntb_main_context_get_monotonic_clock(NULL) +
                    (entry->retry_wall - now) * UINT64_C(1000000);
}

static void
dns_bootstrap_cb(const struct ntb_netaddress *net_address,
                 void *user_data)
{
        struct ntb_network *nw = user_data;
        struct ntb_network_addr *addr;

        if (!ntb_netaddress_is_allowed(net_address,
                                       nw->allow_private_addresses) ||
            find_address(nw, net_address) != NULL ||
            ntb_list_length(&nw->addrs) >= NTB_NETWORK_MAX_ADDRESSES)
                return;

        addr = new_addr(nw);

        addr->address = *net_address;
        addr->advertise_time = 0;
        addr->stream = 1;
        addr->services = NTB_PROTO_SERVICES;
        addr->type = NTB_NETWORK_ADDR_DEFAULT;
        nw->bootstrap_backoff = 60;
}

void
ntb_network_load_store(struct ntb_network *nw, bool bootstrap, bool dns)
{
        ntb_store_for_each_blob(NULL, store_for_each_blob_cb, nw);
        ntb_store_for_each_addr(NULL, store_for_each_addr_cb, nw);
        bootstrap = bootstrap && !nw->only_use_explicit_addresses;
        nw->bootstrap_enabled = bootstrap && dns && !nw->use_proxy;
        nw->proxy_bootstrap_enabled = bootstrap && nw->use_proxy;
        nw->bootstrap_backoff = 60;
}

static void
remove_listen_socket(struct ntb_network_listen_socket *listen_socket)
{
        if (listen_socket->source)
                ntb_main_context_remove_source(listen_socket->source);
        ntb_list_remove(&listen_socket->link);
        ntb_close(listen_socket->sock);
        free(listen_socket);
}

static void
listen_socket_source_cb(struct ntb_main_context_source *source,
                        int fd,
                        enum ntb_main_context_poll_flags flags,
                        void *user_data)
{
        struct ntb_network_listen_socket *listen_socket = user_data;
        struct ntb_network *nw = listen_socket->nw;
        struct ntb_connection *conn;
        struct ntb_error *error = NULL;
        struct ntb_network_peer *peer;

        conn = ntb_connection_accept(fd, &error);

        if (conn == NULL) {
                if (error->domain != &ntb_file_error ||
                    error->code != NTB_FILE_ERROR_AGAIN) {
                        ntb_log("%s", error->message);
                        remove_listen_socket(listen_socket);
                }
                ntb_error_free(error);
                return;
        }

        ntb_log("Accepted connection from %s",
                ntb_connection_get_remote_address_string(conn));

        peer = add_peer(nw, conn);
        peer->state = NTB_NETWORK_PEER_STATE_AWAITING_VERSION_IN;

        peer->direction = NTB_NETWORK_INCOMING;
        nw->n_incoming_peers++;
        /* Counted now, so the limit is the limit and not one more. */
        update_all_listen_socket_sources(nw);
}

static void
update_listen_socket_source(struct ntb_network *nw,
                            struct ntb_network_listen_socket *listen_socket)
{
        if (nw->n_incoming_peers >= nw->max_incoming_peers) {
                if (listen_socket->source) {
                        ntb_main_context_remove_source(listen_socket->source);
                        listen_socket->source = NULL;
                }
        } else if (listen_socket->source == NULL) {
                listen_socket->source =
                        ntb_main_context_add_poll(NULL,
                                                  listen_socket->sock,
                                                  NTB_MAIN_CONTEXT_POLL_IN,
                                                  listen_socket_source_cb,
                                                  listen_socket);
        }
}

static void
update_all_listen_socket_sources(struct ntb_network *nw)
{
        struct ntb_network_listen_socket *listen_socket;

        ntb_list_for_each(listen_socket, &nw->listen_sockets, link)
                update_listen_socket_source(nw, listen_socket);
}

static struct ntb_network_addr *
add_addr_string(struct ntb_network *nw,
                const char *address,
                struct ntb_error **error)
{
        struct ntb_network_addr *addr;

        addr = new_addr(nw);

        if (!ntb_netaddress_from_string(&addr->address,
                                        address,
                                        NTB_PROTO_DEFAULT_PORT)) {
                ntb_set_error(error,
                              &ntb_network_error,
                              NTB_NETWORK_ERROR_INVALID_ADDRESS,
                              "Peer address %s is invalid",
                              address);
                remove_addr(nw, addr);

                return NULL;
        }

        addr->advertise_time = 0;
        addr->stream = 1;
        addr->services = NTB_PROTO_SERVICES;

        return addr;
}

struct ntb_network *
ntb_network_new(void)
{
        struct ntb_network *nw = ntb_alloc(sizeof *nw);
        memset(nw, 0, sizeof *nw);
        size_t hash_offset;
        const char *sleep_env = getenv("YNOTBIT_SLEEP_SECONDS");
        long sleep_seconds = sleep_env ? atol(sleep_env) : 0;

        nw->sleep_seconds = sleep_seconds > 0 ? sleep_seconds :
                NTB_NETWORK_SLEEP_SECONDS;

        ntb_list_init(&nw->listen_sockets);
        ntb_list_init(&nw->peers);
        ntb_list_init(&nw->addrs);
        ntb_list_init(&nw->on_disk_inventories);
        ntb_list_init(&nw->in_memory_inventories);
        ntb_list_init(&nw->rejected_inventories);
        nw->in_memory_cache_size = 0;
        nw->n_rejected_inventories = 0;
        ntb_list_init(&nw->delayed_broadcasts);

        ntb_signal_init(&nw->new_object_signal);
        ntb_buffer_init(&nw->awaited);

        nw->n_outgoing_peers = 0;
        nw->n_incoming_peers = 0;
        nw->max_outgoing_peers = NTB_NETWORK_NUM_OUTGOING_PEERS;
        nw->max_incoming_peers = NTB_NETWORK_MAX_INCOMING_PEERS;
        nw->n_unconnected_addrs = 0;
        nw->dial_refill_us = ntb_main_context_get_monotonic_clock(NULL);
        nw->dial_tokens = 4;
        nw->only_use_explicit_addresses = false;
        nw->allow_private_addresses = false;

        nw->addr_dirty = false;

        nw->use_proxy = false;

        hash_offset = NTB_STRUCT_OFFSET(struct ntb_network_inventory, hash);
        nw->inventory_hash = ntb_hash_table_new(hash_offset);

        /* For some reason OpenSSL adds the unitialised bytes of this
         * buffer as a source of entropy. This trips up Valgrind so we
         * can avoid the problem by clearing it first. I don't think
         * this will affect the entropy because if it wasn't cleared
         * it would probably end up with a repeatable value anyway.
         * This value doesn't need to be cryptographically secure. */
        memset(&nw->nonce, 0, sizeof nw->nonce);
        RAND_bytes((unsigned char *) &nw->nonce, sizeof nw->nonce);


        nw->gc_source = ntb_main_context_add_timer(NULL,
                                                   NTB_NETWORK_GC_TIMEOUT,
                                                   gc_timeout_cb,
                                                   nw);

        return nw;
}

bool
ntb_network_add_listen_address(struct ntb_network *nw,
                               const char *address,
                               struct ntb_error **error)
{
        struct ntb_network_listen_socket *listen_socket;
        struct ntb_netaddress netaddress;
        struct ntb_netaddress_native native_address;
        const int true_value = true, false_value = false;
        int sock;

        if (!ntb_netaddress_from_string(&netaddress,
                                        address,
                                        NTB_PROTO_DEFAULT_PORT)) {
                ntb_set_error(error,
                              &ntb_network_error,
                              NTB_NETWORK_ERROR_INVALID_ADDRESS,
                              "The listen address %s is invalid", address);
                return false;
        }

        ntb_netaddress_to_native(&netaddress, &native_address);

        sock = socket(native_address.sockaddr.sa_family == AF_INET6 ?
                      PF_INET6 : PF_INET, SOCK_STREAM, 0);
        if (sock == -1) {
                ntb_file_error_set(error,
                                   errno,
                                   "Failed to create socket: %s",
                                   strerror(errno));
                return false;
        }

        setsockopt(sock,
                   SOL_SOCKET, SO_REUSEADDR,
                   &true_value, sizeof true_value);

        /* "[::]" takes IPv4 connections too only where IPV6_V6ONLY is
         * off, and Windows (and some systems' settings) turn it on */
        if (native_address.sockaddr.sa_family == AF_INET6)
                setsockopt(sock,
                           IPPROTO_IPV6, IPV6_V6ONLY,
                           &false_value, sizeof false_value);

        if (!ntb_socket_set_nonblock(sock, error))
                goto error;

        if (bind(sock, &native_address.sockaddr, native_address.length) == -1) {
                ntb_file_error_set(error,
                                   errno,
                                   "Failed to bind socket: %s",
                                   strerror(errno));
                goto error;
        }

        if (listen(sock, 10) == -1) {
                ntb_file_error_set(error,
                                   errno,
                                   "Failed to make socket listen: %s",
                                   strerror(errno));
                goto error;
        }

        /* The port the system picked when asked for port 0 */
        if (getsockname(sock,
                        &native_address.sockaddr,
                        &native_address.length) == -1) {
                ntb_file_error_set(error,
                                   errno,
                                   "Failed to get the socket address: %s",
                                   strerror(errno));
                goto error;
        }

        listen_socket = ntb_alloc(sizeof *listen_socket);
        listen_socket->sock = sock;
        listen_socket->nw = nw;
        ntb_list_insert(&nw->listen_sockets, &listen_socket->link);

        ntb_netaddress_from_native(&listen_socket->address, &native_address);

        listen_socket->source = NULL;

        update_listen_socket_source(nw, listen_socket);

        return true;

error:
        ntb_close(sock);
        return false;
}

bool
ntb_network_add_listen_port(struct ntb_network *nw,
                            const char *port,
                            struct ntb_error **error)
{
        struct ntb_error *local_error = NULL;
        char *full_address;
        bool res;

        /* First try listening on an IPv6 address, which should accept
         * IPv4 connections as well. Some servers have IPv6 disabled
         * so if it doesn't work fall back to IPv4 */
        full_address = ntb_strconcat("[::]:", port, NULL);
        res = ntb_network_add_listen_address(nw, full_address, &local_error);
        ntb_free(full_address);

        if (res)
                return true;

        if (local_error->domain == &ntb_file_error &&
            (local_error->code == NTB_FILE_ERROR_PFNOSUPPORT ||
             local_error->code == NTB_FILE_ERROR_AFNOSUPPORT)) {
                ntb_error_free(local_error);
        } else {
                ntb_error_propagate(error, local_error);
                return false;
        }

        full_address = ntb_strconcat("0.0.0.0:", port, NULL);
        res = ntb_network_add_listen_address(nw, full_address, error);
        ntb_free(full_address);

        return res;
}

static void
retry_preferred_listen_port(struct ntb_network *nw)
{
        struct ntb_network_listen_socket *listen_socket, *tmp, *preferred;
        struct ntb_error *error = NULL;

        if (!ntb_network_add_listen_port(nw,
                                         nw->preferred_listen_port,
                                         &error)) {
                ntb_log("Port %s is still unavailable: %s",
                        nw->preferred_listen_port,
                        error->message);
                ntb_error_free(error);
                return;
        }

        /* The new socket is first in the list, so versions sent from
         * now on advertise it. Connections accepted on the old port
         * stay open. */
        preferred = ntb_container_of(nw->listen_sockets.next,
                                     struct ntb_network_listen_socket,
                                     link);
        ntb_list_for_each_safe(listen_socket, tmp, &nw->listen_sockets, link) {
                if (listen_socket != preferred)
                        remove_listen_socket(listen_socket);
        }

        ntb_log("Listening on port %s again", nw->preferred_listen_port);

        ntb_free(nw->preferred_listen_port);
        nw->preferred_listen_port = NULL;
}

bool
ntb_network_listen_on_port(struct ntb_network *nw,
                           const char *port,
                           struct ntb_error **error)
{
        struct ntb_error *local_error = NULL;
        const char *retry_env = getenv("YNOTBIT_LISTEN_RETRY_SECONDS");
        long retry_seconds = retry_env ? atol(retry_env) : 0;

        if (retry_seconds <= 0)
                retry_seconds = NTB_NETWORK_LISTEN_RETRY_SECONDS;

        if (ntb_network_add_listen_port(nw, port, &local_error))
                return true;

        /* Another program has the port: listen anyway, on a port the
         * system picks, rather than not run at all */
        ntb_free(nw->listen_fallback_note);
        nw->listen_fallback_note = ntb_strdup(local_error->message);
        ntb_error_free(local_error);

        if (!ntb_network_add_listen_port(nw, "0", error))
                return false;

        ntb_free(nw->preferred_listen_port);
        nw->preferred_listen_port = ntb_strdup(port);
        nw->listen_retry_interval_us = retry_seconds * UINT64_C(1000000);
        nw->listen_retry_us = ntb_main_context_get_monotonic_clock(NULL) +
                nw->listen_retry_interval_us;

        return true;
}

int
ntb_network_listen_port(struct ntb_network *nw)
{
        struct ntb_network_listen_socket *listen_socket;

        if (ntb_list_empty(&nw->listen_sockets))
                return 0;

        listen_socket = ntb_container_of(nw->listen_sockets.next,
                                         struct ntb_network_listen_socket,
                                         link);
        return listen_socket->address.port;
}

bool
ntb_network_add_peer_address(struct ntb_network *nw,
                             const char *address,
                             struct ntb_error **error)
{
        struct ntb_network_addr *addr;

        addr = add_addr_string(nw, address, error);

        if (addr == NULL)
                return false;

        addr->type = NTB_NETWORK_ADDR_EXPLICITLY_ADDED;
        /* A peer the operator names is wanted now, whatever was known of it. */
        addr->consecutive_failures = 0;
        addr->next_attempt_us = 0;
        addr->retry_wall = 0;

        return true;
}

struct ntb_signal *
ntb_network_get_new_object_signal(struct ntb_network *nw)
{
        return &nw->new_object_signal;
}

void
ntb_network_set_peer_limits(struct ntb_network *nw,
                            int outgoing,
                            int incoming)
{
        if (outgoing > 0)
                nw->max_outgoing_peers = MIN(outgoing, NTB_NETWORK_LIMIT_OUTGOING_PEERS);
        if (incoming > 0)
                nw->max_incoming_peers = MIN(incoming, NTB_NETWORK_LIMIT_INCOMING_PEERS);
        update_all_listen_socket_sources(nw);
}

void
ntb_network_set_only_use_explicit_addresses(struct ntb_network *nw,
                                            bool value)
{
        nw->only_use_explicit_addresses = value;
}

void
ntb_network_set_allow_private_addresses(struct ntb_network *nw,
                                        bool value)
{
        nw->allow_private_addresses = value;
}

void
ntb_network_set_proxy_address(struct ntb_network *nw,
                              const struct ntb_netaddress *addr)
{
        nw->use_proxy = true;
        nw->proxy_address = *addr;
}

enum ntb_network_object_location
ntb_network_get_object(struct ntb_network *nw,
                       const uint8_t *hash,
                       struct ntb_blob **blob)
{
        struct ntb_network_inventory *inv;

        inv = ntb_hash_table_get(nw->inventory_hash, hash);

        if (inv == NULL)
                return NTB_NETWORK_OBJECT_LOCATION_NOWHERE;

        switch (inv->state) {
        case NTB_NETWORK_INV_STATE_ON_DISK:
                if (blob)
                        *blob = NULL;
                return NTB_NETWORK_OBJECT_LOCATION_STORE;
        case NTB_NETWORK_INV_STATE_IN_MEMORY:
                assert(inv->blob);
                if (blob)
                        *blob = inv->blob;
                return NTB_NETWORK_OBJECT_LOCATION_MEMORY;
        default:
                return NTB_NETWORK_OBJECT_LOCATION_NOWHERE;
        }
}

static void
free_listen_sockets(struct ntb_network *nw)
{
        struct ntb_network_listen_socket *listen_socket, *tmp;

        ntb_list_for_each_safe(listen_socket, tmp, &nw->listen_sockets, link)
                remove_listen_socket(listen_socket);
}

static void
free_peers(struct ntb_network *nw)
{
        struct ntb_network_peer *peer, *tmp;

        ntb_list_for_each_safe(peer, tmp, &nw->peers, link) {
                peer->neutral_close = true;
                remove_peer(nw, peer);
        }
}

static void
free_addrs(struct ntb_network *nw)
{
        struct ntb_network_addr *addr, *tmp;

        ntb_list_for_each_safe(addr, tmp, &nw->addrs, link)
                remove_addr(nw, addr);
}

static void
free_inventories_in_list(struct ntb_list *list)
{
        struct ntb_network_inventory *inv, *tmp;

        ntb_list_for_each_safe(inv, tmp, list, link)
                free_inventory(inv);
}

static void
free_delayed_broadcasts(struct ntb_list *list)
{
        struct ntb_network_delayed_broadcast *data, *tmp;

        ntb_list_for_each_safe(data, tmp, list, link)
                free_delayed_broadcast(data);
}

void
ntb_network_free(struct ntb_network *nw)
{
        ntb_dns_bootstrap_free(nw->bootstrap_job);
        if (nw->addr_dirty)
                save_addr_list_cb(NULL, nw);

        ntb_main_context_remove_source(nw->gc_source);
        ntb_free(nw->preferred_listen_port);
        ntb_free(nw->listen_fallback_note);

        free_peers(nw);
        free_addrs(nw);
        free_listen_sockets(nw);
        free_inventories_in_list(&nw->in_memory_inventories);
        free_inventories_in_list(&nw->on_disk_inventories);
        free_inventories_in_list(&nw->rejected_inventories);

        free_delayed_broadcasts(&nw->delayed_broadcasts);

        ntb_hash_table_free(nw->inventory_hash);
        ntb_buffer_destroy(&nw->awaited);


        assert(nw->n_outgoing_peers == 0);
        assert(nw->n_incoming_peers == 0);
        assert(nw->n_unconnected_addrs == 0);

        free(nw);
}

/* Desktop bridge: called only on the network event-loop thread. */
int ntb_network_connected_peers(struct ntb_network *nw)
{
        int count = 0;
        struct ntb_network_peer *peer;
        ntb_list_for_each(peer, &nw->peers, link)
                if (peer->state == NTB_NETWORK_PEER_STATE_CONNECTED) count++;
        return count;
}
/* Desktop bridge: objects we've sent a getdata for but haven't received yet
 * (NTB_NETWORK_INV_STATE_STUB), summed across every peer's own list -- the
 * same "still downloading" backlog PyBitmessage's status bar shows. */
int ntb_network_pending_objects(struct ntb_network *nw)
{
        int count = 0, queued = 0;
        struct ntb_network_peer *peer;
        ntb_list_for_each(peer, &nw->peers, link) {
                /* Peers advertise much the same objects, so the largest
                 * queue of still-unrequested ones stands in for the
                 * backlog rather than their sum. */
                int unrequested = 0;
                size_t i;
                count += ntb_list_length(&peer->requested_inventories);
                for (i = peer->wanted_start; i < peer->wanted.length;
                     i += NTB_PROTO_HASH_LENGTH)
                        if (!ntb_hash_table_get(nw->inventory_hash,
                                                peer->wanted.data + i))
                                unrequested++;
                queued = MAX(queued, unrequested);
        }
        return count + queued;
}

/* Writes down what the judgement of ntb-catch-up.h waits for: what the
 * connected outgoing peers have listed and is not here, asked of them or
 * waiting in their queues. It is done once and nothing is added later, so what
 * is listed from then on, by them or by others, cannot put the end off. An
 * object that several of them have listed is written several times, which does
 * no harm: only "nothing" and "less than before" are read from the count. */
static void
write_down_awaited(struct ntb_network *nw)
{
        struct ntb_network_inventory *inv;
        struct ntb_network_peer *peer;

        ntb_list_for_each(peer, &nw->peers, link) {
                if (peer->direction != NTB_NETWORK_OUTGOING ||
                    peer->state != NTB_NETWORK_PEER_STATE_CONNECTED)
                        continue;

                ntb_list_for_each(inv, &peer->requested_inventories, link)
                        ntb_buffer_append(&nw->awaited,
                                          inv->hash,
                                          NTB_PROTO_HASH_LENGTH);
                if (n_wanted(peer))
                        ntb_buffer_append(&nw->awaited,
                                          peer->wanted.data +
                                          peer->wanted_start,
                                          n_wanted(peer) *
                                          NTB_PROTO_HASH_LENGTH);
        }
}

/* How many of those written down are still to come. What has come is taken out,
 * so it is looked up only until it is found. A queue may also name what was
 * here already: the first count takes that out. */
static int
count_awaited(struct ntb_network *nw)
{
        struct ntb_network_inventory *inv;
        size_t i, kept = 0;

        for (i = 0; i < nw->awaited.length; i += NTB_PROTO_HASH_LENGTH) {
                inv = ntb_hash_table_get(nw->inventory_hash,
                                         nw->awaited.data + i);
                if (inv && inv->state != NTB_NETWORK_INV_STATE_STUB)
                        continue;
                memmove(nw->awaited.data + kept,
                        nw->awaited.data + i,
                        NTB_PROTO_HASH_LENGTH);
                kept += NTB_PROTO_HASH_LENGTH;
        }
        nw->awaited.length = kept;

        return kept / NTB_PROTO_HASH_LENGTH;
}

/* The judgement is made, or starts again. */
static void
drop_awaited(struct ntb_network *nw)
{
        ntb_buffer_destroy(&nw->awaited);
        ntb_buffer_init(&nw->awaited);
}

/* The computer has slept if more than sleep_seconds went by since the last
 * call, which comes once a second: what the connections held is old and many of
 * them are dead, so they are all made anew. The caller then finds no peer and
 * starts the count of ntb-catch-up.h again. This is looked at here, not in
 * ntb_network_tick: the computer can fall asleep between the two, and the time
 * that goes into the status has to be the one that decides, so that no status
 * written after the wake says what was so before it. The first call has no last
 * one, and a clock that was set back is no sleep. */
static void
notice_sleep(struct ntb_network *nw, int64_t wall_now)
{
        int64_t since = wall_now - nw->last_second_wall;

        if (nw->last_second_wall && since > nw->sleep_seconds) {
                ntb_log("Slept for %" PRIi64 " seconds: connecting again", since);
                nw->grace_end_wall = wall_now + NTB_NETWORK_WAKE_GRACE_SECONDS;
                free_peers(nw);
        }
        nw->last_second_wall = wall_now;
}

/* One line in the log when this computer's clock turns out to be wrong, and one
 * when it is right again. */
static void
note_clock(const struct ntb_network *nw, bool was_wrong)
{
        if (ntb_clock_wrong(nw->clock_off) == was_wrong)
                return;

        if (was_wrong)
                ntb_log("The clock of this computer is right again");
        else
                ntb_log("The clock of this computer is %" PRIi64 " seconds %s "
                        "the others: not caught up",
                        nw->clock_off < 0 ? -nw->clock_off : nw->clock_off,
                        nw->clock_off < 0 ? "behind" : "ahead of");
}

/* Desktop bridge: once a second, before any count is taken for the status.
 * Notices a sleep, counts the outgoing peers that have told what they have since
 * the last call, and looks how far this computer's clock is from theirs and
 * whether the node has caught up (ntb-catch-up.h). */
void
ntb_network_every_second(struct ntb_network *nw, int64_t wall_now)
{
        uint64_t now = ntb_main_context_get_monotonic_clock(NULL);
        struct ntb_network_peer *peer;
        int64_t clocks[NTB_NETWORK_LIMIT_OUTGOING_PEERS];
        unsigned told = 0;
        bool connected = false;

        notice_sleep(nw, wall_now);

        ntb_list_for_each(peer, &nw->peers, link) {
                if (peer->direction != NTB_NETWORK_OUTGOING ||
                    peer->state != NTB_NETWORK_PEER_STATE_CONNECTED)
                        continue;
                connected = true;
                if (!peer->counted &&
                    ntb_peer_told(now, peer->connected_us, peer->sent_inv)) {
                        peer->counted = true;
                        ntb_catch_up_list(&nw->catch_up, now);
                }
                if (peer->counted && told < NTB_N_ELEMENTS(clocks))
                        clocks[told++] = peer->clock;
        }

        /* While nobody tells anything, it stays as it was: a wrong clock is not
         * right because the peers that said so are gone. */
        if (told > 0) {
                bool was_wrong = ntb_clock_wrong(nw->clock_off);

                nw->clock_off = ntb_clock_off(clocks, told, now, wall_now);
                note_clock(nw, was_wrong);
        }

        if (!connected) {
                ntb_catch_up_reset(&nw->catch_up);
                drop_awaited(nw);
        } else if (!nw->catch_up.done &&
                   ntb_catch_up_enough(&nw->catch_up, now)) {
                if (!nw->catch_up.counting)
                        write_down_awaited(nw);
                ntb_catch_up_judge(&nw->catch_up, now,
                                   count_awaited(nw) +
                                   ntb_store_unsaved_objects(NULL));
                if (nw->catch_up.done)
                        drop_awaited(nw);
        }
}

void ntb_network_offer(struct ntb_network *nw, const uint8_t *hash)
{
        broadcast_inv(nw, hash);
}

int ntb_network_submit(struct ntb_network *nw, const uint8_t *object, size_t length)
{
        uint8_t hash[NTB_PROTO_HASH_LENGTH];
        ntb_proto_double_hash(object, length, hash);
        ntb_network_add_object_from_data(nw, object, length, 0, "local encrypted outbox");
        return ntb_network_get_object(nw, hash, NULL) != NTB_NETWORK_OBJECT_LOCATION_NOWHERE;
}
