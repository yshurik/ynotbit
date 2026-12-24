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
#ifndef _WIN32
#include <unistd.h>
#include <fcntl.h>
#endif
#include <string.h>
#include <errno.h>
#include <openssl/sha.h>
#include <openssl/ripemd.h>
#include <stdio.h>
#include <inttypes.h>
#include <assert.h>
#ifdef _WIN32
#include "ntb-win32.h"
#define socket(d, t, p) ntb_win32_socket(d, t, p)
#define connect(s, a, l) ntb_win32_connect(s, a, l)
#define accept(s, a, l) ntb_win32_accept(s, a, l)
#define bind(s, a, l) ntb_win32_bind(s, a, l)
#define listen(s, b) ntb_win32_listen(s, b)
#define getsockopt(s, lv, n, v, l) ntb_win32_getsockopt(s, lv, n, v, l)
#define setsockopt(s, lv, n, v, l) ntb_win32_setsockopt(s, lv, n, v, l)
#define read(s, b, n) ntb_win32_recv(s, b, n)
#define write(s, b, n) ntb_win32_send(s, b, n)
#endif

#include "ntb-connection.h"
#include "ntb-proto.h"
#include "ntb-util.h"
#include "ntb-slice.h"
#include "ntb-main-context.h"
#include "ntb-buffer.h"
#include "ntb-log.h"
#include "ntb-store.h"
#include "ntb-file-error.h"
#include "ntb-socket.h"
#include "ntb-proxy.h"
#include "ntb-tls.h"

#define NTB_CONNECTION_MAX_MESSAGE_SIZE (128 * 1024 * 1024)

/* Time in minutes between each check for whether we should send a pong
 * command and whether the remote end has gone silent */
#define NTB_CONNECTION_PONG_CHECK_INTERVAL 3

/* Minimum time in seconds between sending each pong command if no
 * other data has been sent */
#define NTB_CONNECTION_PONG_INTERVAL (5 * 60)

/* Time in seconds after which we will consider a remote connection to
 * be dead if we don't receive any data */
#define NTB_CONNECTION_TIMEOUT (10 * 60)

/* If this assert fails then notbit clients won't recognise the pongs
 * from each other correctly */
NTB_STATIC_ASSERT(NTB_CONNECTION_PONG_CHECK_INTERVAL * 60 +
                  NTB_CONNECTION_PONG_INTERVAL < NTB_CONNECTION_TIMEOUT,
                  "The pong check and timeout values aren't going to work");

struct ntb_connection {
        struct ntb_netaddress remote_address;
        char *remote_address_string;
        struct ntb_main_context_source *socket_source;
        struct ntb_main_context_source *timer_source;
        int sock;

        struct ntb_proxy *proxy;

        struct ntb_buffer in_buf;
        struct ntb_buffer out_buf;

        /* Once TLS starts, in_buf and out_buf carry the plaintext
         * commands and tls_in and tls_out the bytes on the wire. */
        struct ntb_tls *tls;
        struct ntb_buffer tls_in;
        struct ntb_buffer tls_out;
        /* Set by ntb_connection_start_tls while a command is being
         * handled: the bytes after that command are already TLS */
        bool tls_starting;

        struct ntb_signal event_signal;

        bool connect_succeeded;

        /* Position in out_buf of the start of a command. Used for
         * functions that build up a command on the fly */
        size_t command_start;

        /* We only load one blob from the store at a time. If we are
         * currently loading a blob then this is its cookie */
        struct ntb_store_cookie *load_cookie;

        /* List of queued loads that already have a blob. This can be
         * directly copied into the out buffer next time we need to
         * write */
        struct ntb_list ready_objects;
        struct ntb_list objects_to_load;

        /* The last time we wrote anything to the socket. This is used
         * to determine when we need to send a pong event to keep the
         * connection alive */
        uint64_t last_write_time;
        /* Similarly for the last time we received anything. This is
         * used to detect peers that have gone silent */
        uint64_t last_read_time;
};

struct ntb_connection_queue_entry {
        struct ntb_list link;
        uint8_t hash[NTB_PROTO_HASH_LENGTH];
        struct ntb_blob *blob;
};

NTB_SLICE_ALLOCATOR(struct ntb_connection,
                    ntb_connection_allocator);
NTB_SLICE_ALLOCATOR(struct ntb_connection_queue_entry,
                    ntb_connection_queue_entry_allocator);

static bool
emit_event(struct ntb_connection *conn,
           enum ntb_connection_event_type type,
           struct ntb_connection_event *event)
{
        event->type = type;
        event->connection = conn;
        return ntb_signal_emit(&conn->event_signal, event);
}

static void
remove_sources(struct ntb_connection *conn)
{
        if (conn->socket_source) {
                ntb_main_context_remove_source(conn->socket_source);
                conn->socket_source = NULL;
        }
        if (conn->timer_source) {
                ntb_main_context_remove_source(conn->timer_source);
                conn->timer_source = NULL;
        }
}

static void
set_error_state(struct ntb_connection *conn)
{
        struct ntb_connection_event event;

        /* Stop polling for further events */
        remove_sources(conn);

        emit_event(conn,
                   conn->connect_succeeded ?
                   NTB_CONNECTION_EVENT_ERROR :
                   NTB_CONNECTION_EVENT_CONNECT_FAILED,
                   &event);
}

static void
handle_error(struct ntb_connection *conn)
{
        int value;
#ifdef _WIN32
        int value_len = sizeof(value);
#else
        unsigned int value_len = sizeof(value);
#endif

        if (getsockopt(conn->sock,
                       SOL_SOCKET,
                       SO_ERROR,
                       &value,
                       &value_len) == -1 ||
            value_len != sizeof(value) ||
            value == 0) {
                ntb_log("Unknown error on socket for %s",
                        conn->remote_address_string);
        } else if (conn->connect_succeeded) {
                ntb_log("Error on socket for %s: %s",
                        conn->remote_address_string,
                        strerror(value));
        } else {
                ntb_log("Error connecting to %s: %s",
                        conn->remote_address_string,
                        strerror(value));
        }

        set_error_state(conn);
}

static void
get_hex_string(const uint8_t *data,
               int length,
               char *string)
{
        int i;

        for (i = 0; i < length; i++)
                snprintf(string + i * 2, 3, "%02x", data[i]);
}

static bool
connection_is_ready_to_write(struct ntb_connection *conn)
{
        bool has_commands = (conn->out_buf.length > 0 ||
                             !ntb_list_empty(&conn->ready_objects));

        /* Commands wait for the handshake; until then only the
         * handshake itself goes out */
        if (conn->tls)
                return (conn->tls_out.length > 0 ||
                        (has_commands &&
                         ntb_tls_handshake_done(conn->tls)));

        return has_commands;
}

static void
update_poll_flags(struct ntb_connection *conn)
{
        enum ntb_main_context_poll_flags flags = NTB_MAIN_CONTEXT_POLL_IN;

        if (connection_is_ready_to_write(conn))
                flags |= NTB_MAIN_CONTEXT_POLL_OUT;

        ntb_main_context_modify_poll(conn->socket_source, flags);
}

static void
free_queue_entry(struct ntb_connection_queue_entry *entry)
{
        if (entry->blob)
                ntb_blob_unref(entry->blob);
        ntb_list_remove(&entry->link);
        ntb_slice_free(&ntb_connection_queue_entry_allocator, entry);
}

static bool
addr_command_handler(struct ntb_connection *conn,
                     const uint8_t *data,
                     uint32_t command_length)
{
        struct ntb_connection_addr_event event;
        uint64_t n_addresses, n_read = 0;
        ssize_t addr_length;

        if (!ntb_proto_get_var_int(&data, &command_length, &n_addresses))
                goto error;

        for (; n_read < n_addresses; n_read++) {
                addr_length =
                        ntb_proto_get_command(data,
                                              command_length,

                                              NTB_PROTO_ARGUMENT_64,
                                              &event.timestamp,

                                              NTB_PROTO_ARGUMENT_32,
                                              &event.stream,

                                              NTB_PROTO_ARGUMENT_64,
                                              &event.services,

                                              NTB_PROTO_ARGUMENT_NETADDRESS,
                                              &event.address,

                                              NTB_PROTO_ARGUMENT_END);

                if (addr_length == -1) {
                        /* MiNode 0.3.3 counts one entry more than it
                         * sends. Keep the ones that arrived and the
                         * peer, as for any addr cut short. */
                        ntb_log("Short addr command from %s: "
                                "%" PRIu64 " of %" PRIu64 " entries",
                                conn->remote_address_string,
                                n_read,
                                n_addresses);
                        break;
                }

                command_length -= addr_length;
                data += addr_length;

                if (!emit_event(conn,
                                NTB_CONNECTION_EVENT_ADDR,
                                &event.base))
                        return false;
        }

        return true;

error:
        ntb_log("Invalid addr command received from %s",
                conn->remote_address_string);
        set_error_state(conn);
        return false;
}

static bool
getdata_command_handler(struct ntb_connection *conn,
                        const uint8_t *data,
                        uint32_t command_length)
{
        struct ntb_connection_getdata_event event;

        if (!ntb_proto_get_var_int(&data, &command_length, &event.n_hashes))
                goto error;

        if (command_length < event.n_hashes * NTB_PROTO_HASH_LENGTH)
                goto error;

        event.hashes = data;

        return emit_event(conn,
                          NTB_CONNECTION_EVENT_GETDATA,
                          &event.base);

        return true;

error:
        ntb_log("Invalid addr command received from %s",
                conn->remote_address_string);
        set_error_state(conn);
        return false;
}

static bool
version_command_handler(struct ntb_connection *conn,
                        const uint8_t *data,
                        uint32_t command_length)
{
        struct ntb_connection_version_event event;
        uint64_t dummy_64;

        if (ntb_proto_get_command(data,
                                  command_length,

                                  NTB_PROTO_ARGUMENT_32,
                                  &event.version,

                                  NTB_PROTO_ARGUMENT_64,
                                  &event.services,

                                  NTB_PROTO_ARGUMENT_64,
                                  &event.timestamp,

                                  NTB_PROTO_ARGUMENT_64,
                                  &dummy_64,
                                  NTB_PROTO_ARGUMENT_NETADDRESS,
                                  &event.addr_recv,

                                  NTB_PROTO_ARGUMENT_64,
                                  &dummy_64,
                                  NTB_PROTO_ARGUMENT_NETADDRESS,
                                  &event.addr_from,

                                  NTB_PROTO_ARGUMENT_64,
                                  &event.nonce,

                                  NTB_PROTO_ARGUMENT_VAR_STR,
                                  &event.user_agent,

                                  NTB_PROTO_ARGUMENT_VAR_INT_LIST,
                                  &event.stream_numbers,

                                  NTB_PROTO_ARGUMENT_END) == -1) {
                ntb_log("Invalid version command received from %s",
                        conn->remote_address_string);
                set_error_state(conn);
                return false;
        }

        return emit_event(conn,
                          NTB_CONNECTION_EVENT_VERSION,
                          &event.base);
}

static bool
verack_command_handler(struct ntb_connection *conn,
                       const uint8_t *data,
                       uint32_t command_length)
{
        struct ntb_connection_event event;

        return emit_event(conn, NTB_CONNECTION_EVENT_VERACK, &event);
}

static bool
object_command_handler(struct ntb_connection *conn,
                       const uint8_t *data,
                       uint32_t command_length)
{
        struct ntb_connection_object_event event;

        event.object_data_length = command_length;
        event.object_data = data;

        return emit_event(conn,
                          NTB_CONNECTION_EVENT_OBJECT,
                          &event.base);
}

static bool
inv_command_handler(struct ntb_connection *conn,
                    const uint8_t *data,
                    uint32_t command_length)
{
        struct ntb_connection_inv_event event;

        if (!ntb_proto_get_var_int(&data,
                                   &command_length,
                                   &event.n_inventories) ||
            command_length < event.n_inventories * NTB_PROTO_HASH_LENGTH) {
                ntb_log("Invalid inv command received from %s",
                        conn->remote_address_string);
                set_error_state(conn);
                return false;
        }

        event.inventories = data;

        return emit_event(conn,
                          NTB_CONNECTION_EVENT_INV,
                          &event.base);
}

static void
send_pong(struct ntb_connection *conn)
{
        ntb_proto_add_command(&conn->out_buf, "pong", NTB_PROTO_ARGUMENT_END);
        update_poll_flags(conn);
}

static bool
ping_command_handler(struct ntb_connection *conn,
                     const uint8_t *data,
                     uint32_t command_length)
{
        send_pong(conn);

        return true;
}

static bool
error_command_handler(struct ntb_connection *conn,
                      const uint8_t *data,
                      uint32_t length)
{
        uint64_t severity, retry;
        struct ntb_proto_var_str inventory, reason;
        struct ntb_connection_rejected_event event;
        char text[513];
        unsigned i;
        if (!ntb_proto_get_var_int(&data, &length, &severity) || severity > 2 ||
            !ntb_proto_get_var_int(&data, &length, &retry) ||
            !ntb_proto_get_var_str(&data, &length, &inventory) || inventory.length > 32 ||
            !ntb_proto_get_var_str(&data, &length, &reason) || reason.length > 512 || length) {
                ntb_log("Malformed error from %s", conn->remote_address_string);
                set_error_state(conn);
                return false;
        }
        for (i = 0; i < reason.length; i++)
                text[i] = reason.data[i] >= 32 && reason.data[i] < 127 ? reason.data[i] : '?';
        text[i] = 0;
        ntb_log("Peer error %" PRIu64 " from %s: %s", severity, conn->remote_address_string, text);
        if (severity != 2)
                return true;
        event.retry_seconds = MIN(retry, 3600);
        return emit_event(conn, NTB_CONNECTION_EVENT_REJECTED, &event.base);
}

static const struct {
        const char *command_name;
        bool (* func)(struct ntb_connection *conn,
                      const uint8_t *data,
                      uint32_t command_length);
} command_handlers[] = {
        { "object", object_command_handler },
        { "inv", inv_command_handler },
        { "version", version_command_handler },
        { "addr", addr_command_handler },
        { "getdata", getdata_command_handler },
        { "verack", verack_command_handler },
        { "ping", ping_command_handler },
        { "error", error_command_handler }
};

static bool
process_command(struct ntb_connection *conn,
                const uint8_t *data,
                uint32_t command_length)
{
        char hex_a[9], hex_b[9];
        uint8_t hash[SHA512_DIGEST_LENGTH];
        int i;

        if (memcmp(data, ntb_proto_magic, sizeof ntb_proto_magic)) {
                get_hex_string(data, sizeof ntb_proto_magic, hex_a);
                ntb_log("Invalid command magic from %s (%s)",
                        conn->remote_address_string, hex_a);
                set_error_state(conn);
                return false;
        }

        if (!ntb_proto_check_command_string(data + 4)) {
                ntb_log("Invalid command string from %s",
                        conn->remote_address_string);
                set_error_state(conn);
                return false;
        }

        SHA512(data + NTB_PROTO_HEADER_SIZE, command_length, hash);

        /* Compare the checksum */
        if (memcmp(hash, data + 20, 4)) {
                get_hex_string(data + 20, 4, hex_a);
                get_hex_string(hash, 4, hex_b);
                ntb_log("Invalid checksum for %s command "
                        "received from %s (%s != %s)",
                        data + 4,
                        conn->remote_address_string,
                        hex_a,
                        hex_b);
                set_error_state(conn);
                return false;
        }

        for (i = 0; i < NTB_N_ELEMENTS(command_handlers); i++) {
                if (!strcmp((const char *) data + 4,
                            command_handlers[i].command_name))
                        return command_handlers[i].func(conn,
                                                        data +
                                                        NTB_PROTO_HEADER_SIZE,
                                                        command_length);
        }

        /* Unknown command which we'll just ignore */
        return true;
}

static bool
process_proxy(struct ntb_connection *conn)
{
        struct ntb_error *error = NULL;
        struct ntb_connection_event event;

        if (conn->proxy == NULL)
                return true;

        if (ntb_proxy_process_commands(conn->proxy, &error)) {
                update_poll_flags(conn);

                if (ntb_proxy_is_connected(conn->proxy)) {
                        ntb_proxy_free(conn->proxy);
                        conn->proxy = NULL;

                        if (!emit_event(conn,
                                        NTB_CONNECTION_EVENT_PROXY_CONNECTED,
                                        &event))
                                return false;
                }
                return true;
        } else {
                ntb_log("Connect failed for %s: %s",
                        conn->remote_address_string,
                        error->message);
                ntb_error_free(error);
                set_error_state(conn);
                return false;
        }
}

static bool
tls_receive(struct ntb_connection *conn,
            const uint8_t *data,
            size_t length);

static void
process_commands(struct ntb_connection *conn)
{
        uint32_t command_length;
        uint8_t *data = conn->in_buf.data;
        size_t length = conn->in_buf.length;

        while (true) {
                if (length < NTB_PROTO_HEADER_SIZE)
                        break;

                command_length = ntb_proto_get_32(data + 16);

                /* Limit the length of a command or the client would
                 * be able to pretend it's going to send a really long
                 * message and we'd just keep growing the buffer
                 * until we run out of memory and abort */
                if (command_length > NTB_CONNECTION_MAX_MESSAGE_SIZE) {
                        ntb_log("Client %s sent a command that is too long "
                                "(%" PRIu32 ")",
                                conn->remote_address_string,
                                command_length);
                        set_error_state(conn);
                        return;
                }

                if (length < NTB_PROTO_HEADER_SIZE + command_length)
                        break;

                if (!process_command(conn, data, command_length))
                        return;

                data += command_length + NTB_PROTO_HEADER_SIZE;
                length -= command_length + NTB_PROTO_HEADER_SIZE;

                if (conn->tls_starting) {
                        /* The rest is the start of the TLS stream */
                        conn->tls_starting = false;
                        ntb_buffer_set_length(&conn->tls_in, 0);
                        ntb_buffer_append(&conn->tls_in, data, length);
                        conn->in_buf.length = 0;
                        tls_receive(conn,
                                    conn->tls_in.data,
                                    conn->tls_in.length);
                        return;
                }
        }

        memmove(conn->in_buf.data, data, length);
        conn->in_buf.length = length;
}

/* Moves whatever the TLS session has to send into tls_out, encrypting
 * the queued commands once the handshake is done */
static bool
tls_flush(struct ntb_connection *conn)
{
        if (!ntb_tls_send(conn->tls, &conn->out_buf, &conn->tls_out)) {
                ntb_log("TLS failed for %s", conn->remote_address_string);
                set_error_state(conn);
                return false;
        }

        update_poll_flags(conn);
        return true;
}

static bool
tls_receive(struct ntb_connection *conn,
            const uint8_t *data,
            size_t length)
{
        bool was_done = ntb_tls_handshake_done(conn->tls);

        if (!ntb_tls_receive(conn->tls, data, length, &conn->in_buf)) {
                ntb_log("TLS handshake or record failed for %s",
                        conn->remote_address_string);
                set_error_state(conn);
                return false;
        }

        if (!was_done && ntb_tls_handshake_done(conn->tls))
                ntb_log("TLS established with %s (%s)",
                        conn->remote_address_string,
                        ntb_tls_description(conn->tls));

        if (!tls_flush(conn))
                return false;

        process_commands(conn);
        return true;
}

bool
ntb_connection_start_tls(struct ntb_connection *conn,
                         bool server)
{
        conn->tls = ntb_tls_new(server);
        if (conn->tls == NULL) {
                ntb_log("Could not start TLS for %s",
                        conn->remote_address_string);
                set_error_state(conn);
                return false;
        }

        /* What is queued so far (our verack) still goes out in the
         * clear, ahead of the handshake */
        ntb_buffer_set_length(&conn->tls_out, 0);
        ntb_buffer_append(&conn->tls_out,
                          conn->out_buf.data,
                          conn->out_buf.length);
        conn->out_buf.length = 0;
        conn->tls_starting = true;

        return tls_flush(conn);
}

static void
handle_read(struct ntb_connection *conn)
{
        struct ntb_buffer *buf = conn->tls ? &conn->tls_in : &conn->in_buf;
        int got;

        if (conn->tls)
                ntb_buffer_set_length(buf, 0);

        ntb_buffer_ensure_size(buf, buf->length + 16384);

        do {
                got = read(conn->sock,
                           buf->data + buf->length,
                           buf->size - buf->length);
        } while (got == -1 && errno == EINTR);

        if (got == 0) {
                ntb_log("Connection closed for %s",
                        conn->remote_address_string);
                set_error_state(conn);
        } else if (got == -1) {
                if (ntb_file_error_from_errno(errno) != NTB_FILE_ERROR_AGAIN) {
                        ntb_log("Error reading from socket for %s: %s",
                                conn->remote_address_string,
                                strerror(errno));
                        set_error_state(conn);
                }
        } else {
                conn->last_read_time =
                        ntb_main_context_get_monotonic_clock(NULL);
                buf->length += got;

                if (conn->tls)
                        tls_receive(conn, buf->data, buf->length);
                else if (process_proxy(conn)) {
                        if (conn->proxy == NULL)
                                process_commands(conn);
                }
        }
}

static void
load_cb(struct ntb_blob *blob,
        void *user_data)
{
        struct ntb_connection *conn = user_data;
        struct ntb_connection_queue_entry *entry;

        assert(!ntb_list_empty(&conn->objects_to_load));

        entry = ntb_container_of(conn->objects_to_load.next,
                                 struct ntb_connection_queue_entry,
                                 link);

        assert(entry->blob == NULL);

        if (blob == NULL) {
                /* blob will be NULL if the load failed. In that case
                 * we can’t do anything so just abandon the object. */
                free_queue_entry(entry);
        } else {
                ntb_list_remove(&entry->link);

                entry->blob = ntb_blob_ref(blob);

                ntb_list_insert(conn->ready_objects.prev, &entry->link);
        }

        conn->load_cookie = NULL;

        update_poll_flags(conn);
}

static void
maybe_queue_load(struct ntb_connection *conn)
{
        struct ntb_connection_queue_entry *entry;

        if (conn->load_cookie)
                return;

        /* We only want to load one blob at a time because we can
         * probably load items from the disk faster than we can write
         * to the socket so it we don't do this then it might end up
         * loading the whole database into memory if a peer requests
         * everything */
        if (!ntb_list_empty(&conn->ready_objects))
                return;

        if (ntb_list_empty(&conn->objects_to_load))
                return;

        entry = ntb_container_of(conn->objects_to_load.next,
                                 struct ntb_connection_queue_entry,
                                 link);
        conn->load_cookie = ntb_store_load_blob(NULL, /* default store */
                                                entry->hash,
                                                load_cb,
                                                conn);
}

void
ntb_connection_send_blob(struct ntb_connection *conn,
                         const uint8_t *hash,
                         struct ntb_blob *blob)
{
        struct ntb_connection_queue_entry *entry;

        entry = ntb_slice_alloc(&ntb_connection_queue_entry_allocator);

        memcpy(entry->hash, hash, NTB_PROTO_HASH_LENGTH);

        if (blob) {
                entry->blob = ntb_blob_ref(blob);
                ntb_list_insert(conn->ready_objects.prev, &entry->link);
                update_poll_flags(conn);
        } else {
                entry->blob = NULL;
                ntb_list_insert(conn->objects_to_load.prev, &entry->link);
                maybe_queue_load(conn);
        }
}

static void
add_ready_objects(struct ntb_connection *conn)
{
        struct ntb_connection_queue_entry *entry;
        size_t command_start;

        /* Keep adding objects until we either run out or we've filled
         * 1024 bytes. We don't want to add too many in one go because
         * otherwise we'll just be pointlessly copying all of the data
         * to another buffer. The socket buffer wouldn't be large
         * enough to hold all of them */
        while (conn->out_buf.length < 1024 &&
               !ntb_list_empty(&conn->ready_objects)) {
                entry = ntb_container_of(conn->ready_objects.next,
                                         struct ntb_connection_queue_entry,
                                         link);

                command_start = conn->out_buf.length;
                ntb_proto_begin_command(&conn->out_buf, "object");
                ntb_buffer_append(&conn->out_buf,
                                  entry->blob->data,
                                  entry->blob->size);
                ntb_proto_end_command(&conn->out_buf, command_start);

                free_queue_entry(entry);

                maybe_queue_load(conn);
        }
}

static void
handle_write(struct ntb_connection *conn)
{
        struct ntb_buffer *buf = conn->tls ? &conn->tls_out : &conn->out_buf;
        int wrote;

        if (conn->tls) {
                /* Encrypt a little at a time, as the plain path does */
                if (conn->tls_out.length < 16384) {
                        if (ntb_tls_handshake_done(conn->tls))
                                add_ready_objects(conn);
                        if (!tls_flush(conn))
                                return;
                }
        } else {
                add_ready_objects(conn);
        }

        do {
                wrote = write(conn->sock, buf->data, buf->length);
        } while (wrote == -1 && errno == EINTR);

        if (wrote == -1) {
                if (ntb_file_error_from_errno(errno) != NTB_FILE_ERROR_AGAIN) {
                        ntb_log("Error writing to socket for %s: %s",
                                conn->remote_address_string,
                                strerror(errno));
                        set_error_state(conn);
                }
        } else {
                memmove(buf->data, buf->data + wrote, buf->length - wrote);
                buf->length -= wrote;

                conn->last_write_time =
                        ntb_main_context_get_monotonic_clock(NULL);

                update_poll_flags(conn);
        }
}

static void
connection_poll_cb(struct ntb_main_context_source *source,
                   int fd,
                   enum ntb_main_context_poll_flags flags, void *user_data)
{
        struct ntb_connection *conn = user_data;

        /* If the connection ever becomes ready for writing then we
         * know it has successfully connected */
        if ((flags & (NTB_MAIN_CONTEXT_POLL_OUT |
                      NTB_MAIN_CONTEXT_POLL_ERROR)) ==
            NTB_MAIN_CONTEXT_POLL_OUT &&
            conn->proxy == NULL &&
            !conn->connect_succeeded) {
                conn->connect_succeeded = true;
                ntb_log("Connected to %s", conn->remote_address_string);
        }

        if (flags & NTB_MAIN_CONTEXT_POLL_ERROR)
                handle_error(conn);
        else if (flags & NTB_MAIN_CONTEXT_POLL_IN)
                handle_read(conn);
        else if (flags & NTB_MAIN_CONTEXT_POLL_OUT)
                handle_write(conn);
}

static void
pong_check_cb(struct ntb_main_context_source *source,
              void *user_data)
{
        struct ntb_connection *conn = user_data;
        uint64_t now = ntb_main_context_get_monotonic_clock(NULL);

        if ((now - conn->last_read_time) / 1000000 >= NTB_CONNECTION_TIMEOUT) {
                ntb_log("No data received from %s for %" PRIu64 " seconds. "
                        "Closing connection",
                        conn->remote_address_string,
                        (now - conn->last_read_time) / 1000000);
                set_error_state(conn);
                return;
        }

        if ((now - conn->last_write_time) / 1000000 >=
            NTB_CONNECTION_PONG_INTERVAL &&
            !connection_is_ready_to_write(conn) &&
            conn->proxy == NULL)
                send_pong(conn);
}

static void
free_queue_entry_list(struct ntb_list *list)
{
        struct ntb_connection_queue_entry *entry, *tmp;

        ntb_list_for_each_safe(entry, tmp, list, link)
                free_queue_entry(entry);
}

void
ntb_connection_free(struct ntb_connection *conn)
{
        remove_sources(conn);

        free_queue_entry_list(&conn->ready_objects);
        free_queue_entry_list(&conn->objects_to_load);

        if (conn->load_cookie)
                ntb_store_cancel_task(conn->load_cookie);

        ntb_free(conn->remote_address_string);
        ntb_buffer_destroy(&conn->in_buf);
        ntb_buffer_destroy(&conn->out_buf);
        ntb_buffer_destroy(&conn->tls_in);
        ntb_buffer_destroy(&conn->tls_out);
        if (conn->tls)
                ntb_tls_free(conn->tls);
        ntb_close(conn->sock);

        if (conn->proxy)
                ntb_proxy_free(conn->proxy);

        ntb_slice_free(&ntb_connection_allocator, conn);
}

static struct ntb_connection *
ntb_connection_new_for_socket(int sock,
                              const struct ntb_netaddress *remote_address)
{
        struct ntb_connection *conn;

        conn = ntb_slice_alloc(&ntb_connection_allocator);

        conn->sock = sock;
        conn->remote_address = *remote_address;
        conn->remote_address_string = ntb_netaddress_to_string(remote_address);
        conn->connect_succeeded = false;
        conn->proxy = NULL;

        ntb_signal_init(&conn->event_signal);

        conn->socket_source =
                ntb_main_context_add_poll(NULL, /* context */
                                          sock,
                                          NTB_MAIN_CONTEXT_POLL_IN,
                                          connection_poll_cb,
                                          conn);
        conn->timer_source =
                ntb_main_context_add_timer(NULL,
                                           NTB_CONNECTION_PONG_CHECK_INTERVAL,
                                           pong_check_cb,
                                           conn);

        ntb_buffer_init(&conn->in_buf);
        ntb_buffer_init(&conn->out_buf);
        ntb_buffer_init(&conn->tls_in);
        ntb_buffer_init(&conn->tls_out);
        conn->tls = NULL;
        conn->tls_starting = false;

        ntb_list_init(&conn->objects_to_load);
        ntb_list_init(&conn->ready_objects);
        conn->load_cookie = NULL;

        conn->last_write_time = ntb_main_context_get_monotonic_clock(NULL);
        conn->last_read_time = conn->last_write_time;

        return conn;
}

struct ntb_signal *
ntb_connection_get_event_signal(struct ntb_connection *conn)
{
        return &conn->event_signal;
}

const char *
ntb_connection_get_remote_address_string(struct ntb_connection *conn)
{
        return conn->remote_address_string;
}

const struct ntb_netaddress *
ntb_connection_get_remote_address(struct ntb_connection *conn)
{
        return &conn->remote_address;
}

static int
connect_socket(const struct ntb_netaddress *address,
               struct ntb_error **error)
{
        struct ntb_netaddress_native native_address;
        char *address_string;
        int sock;

        ntb_netaddress_to_native(address, &native_address);

        sock = socket(native_address.sockaddr.sa_family == AF_INET6 ?
                      PF_INET6 : PF_INET,
                      SOCK_STREAM,
                      0);
        if (sock == -1) {
                ntb_file_error_set(error,
                                   errno,
                                   "Failed to create socket: %s",
                                   strerror(errno));
                return -1;
        }

        if (!ntb_socket_set_nonblock(sock, error)) {
                ntb_close(sock);
                return -1;
        }
        ntb_socket_set_keepalive(sock);

        if (connect(sock,
                    &native_address.sockaddr,
                    native_address.length) == -1 &&
            errno != EINPROGRESS) {
                address_string = ntb_netaddress_to_string(address);
                ntb_file_error_set(error,
                                   errno,
                                   "Failed to connect to %s: %s",
                                   address_string,
                                   strerror(errno));
                ntb_free(address_string);
                ntb_close(sock);
                return -1;
        }

        return sock;
}

struct ntb_connection *
ntb_connection_connect(const struct ntb_netaddress *address,
                       struct ntb_error **error)
{
        int sock = connect_socket(address, error);

        if (sock == -1)
                return NULL;

        return ntb_connection_new_for_socket(sock, address);
}

struct ntb_connection *
ntb_connection_connect_proxy(const struct ntb_netaddress *proxy,
                             const struct ntb_netaddress *address,
                             struct ntb_error **error)
{
        struct ntb_connection *conn;
        int sock = connect_socket(proxy, error);

        if (sock == -1)
                return NULL;

        conn = ntb_connection_new_for_socket(sock, address);

        conn->proxy = ntb_proxy_new(address,
                                    &conn->in_buf,
                                    &conn->out_buf);

        update_poll_flags(conn);

        return conn;
}

struct ntb_connection *
ntb_connection_connect_proxy_name(const struct ntb_netaddress *proxy,
                                  const char *name,
                                  uint16_t port,
                                  struct ntb_error **error)
{
        struct ntb_netaddress unknown;
        struct ntb_connection *conn;
        char port_string[8];
        int sock = connect_socket(proxy, error);

        if (sock == -1)
                return NULL;

        /* Its address is the proxy's business: only the name shows */
        memset(&unknown, 0, sizeof unknown);
        unknown.port = port;
        conn = ntb_connection_new_for_socket(sock, &unknown);
        snprintf(port_string, sizeof port_string, "%u", (unsigned) port);
        ntb_free(conn->remote_address_string);
        conn->remote_address_string =
                ntb_strconcat(name, ":", port_string, NULL);

        conn->proxy = ntb_proxy_new_for_name(name,
                                             port,
                                             &conn->in_buf,
                                             &conn->out_buf);

        update_poll_flags(conn);

        return conn;
}

bool
ntb_connection_is_tls(struct ntb_connection *conn)
{
        return conn->tls && ntb_tls_handshake_done(conn->tls);
}

struct ntb_connection *
ntb_connection_accept(int server_sock,
                      struct ntb_error **error)
{
        struct ntb_netaddress address;
        struct ntb_netaddress_native native_address;
        struct ntb_connection *conn;
        int sock;

        native_address.length = sizeof native_address.sockaddr_in6;

        do {
                sock = accept(server_sock,
                              &native_address.sockaddr,
                              &native_address.length);
        } while (sock == -1 && errno == EINTR);

        if (sock == -1) {
                ntb_file_error_set(error,
                                   errno,
                                   "Error accepting connection: %s",
                                   strerror(errno));
                return NULL;
        }

        if (!ntb_socket_set_nonblock(sock, error)) {
                ntb_close(sock);
                return NULL;
        }
        ntb_socket_set_keepalive(sock);

        ntb_netaddress_from_native(&address, &native_address);

        conn = ntb_connection_new_for_socket(sock, &address);

        conn->connect_succeeded = true;

        return conn;
}

void
ntb_connection_send_verack(struct ntb_connection *conn)
{
        ntb_proto_add_command(&conn->out_buf,
                              "verack",
                              NTB_PROTO_ARGUMENT_END);

        update_poll_flags(conn);
}

/* Actively pull the peer's known-address list instead of only waiting for
 * unsolicited addr gossip -- without it, discovering new peers depends
 * entirely on what an already-connected peer happens to volunteer on its
 * own schedule. */
void
ntb_connection_send_getaddr(struct ntb_connection *conn)
{
        ntb_proto_add_command(&conn->out_buf,
                              "getaddr",
                              NTB_PROTO_ARGUMENT_END);

        update_poll_flags(conn);
}

void
ntb_connection_send_version(struct ntb_connection *conn,
                            uint64_t nonce,
                            uint16_t local_port)
{
        struct ntb_netaddress local_address;
        uint64_t services = NTB_PROTO_SERVICES;

        if (ntb_tls_available())
                services |= NTB_PROTO_NODE_SSL;

        /* The address part of the local address is ignored by the
         * peers because they can just use the public-facing remote
         * peer address instead. In order to avoid giving away
         * unnecessary information about the local network we'll send
         * zeroes here instead */
        memset(local_address.host, 0, sizeof(local_address.host));
        local_address.port = local_port;

        ntb_proto_add_command(&conn->out_buf,
                              "version",

                              NTB_PROTO_ARGUMENT_32,
                              NTB_PROTO_VERSION,

                              NTB_PROTO_ARGUMENT_64,
                              services,

                              NTB_PROTO_ARGUMENT_64,
                              ntb_main_context_get_wall_clock(NULL),

                              NTB_PROTO_ARGUMENT_64,
                              services,
                              NTB_PROTO_ARGUMENT_NETADDRESS,
                              &conn->remote_address,

                              NTB_PROTO_ARGUMENT_64,
                              services,
                              NTB_PROTO_ARGUMENT_NETADDRESS,
                              &local_address,

                              NTB_PROTO_ARGUMENT_64,
                              nonce,

                              NTB_PROTO_ARGUMENT_VAR_STR,
#ifdef YNOTBIT_VERSION
                              "/ynotbit:" YNOTBIT_VERSION "/",
#else
                              "/notbit:" VERSION "/",
#endif

                              /* Number of streams */
                              NTB_PROTO_ARGUMENT_VAR_INT,
                              UINT64_C(1),

                              /* The one stream */
                              NTB_PROTO_ARGUMENT_VAR_INT,
                              UINT64_C(1),

                              NTB_PROTO_ARGUMENT_END);

        update_poll_flags(conn);
}

static int
get_n_hashes_for_command(struct ntb_connection *conn)
{
        return (conn->out_buf.length -
                conn->command_start -
                1 -
                NTB_PROTO_HEADER_SIZE) / NTB_PROTO_HASH_LENGTH;
}

static void
begin_hash_command(struct ntb_connection *conn,
                   const char *command)
{
        conn->command_start = conn->out_buf.length;

        ntb_proto_begin_command(&conn->out_buf, command);

        /* Reserve space for a 1-byte varint. If we need more than
         * this then we'll split the command up on the fly */
        ntb_buffer_ensure_size(&conn->out_buf, conn->out_buf.length + 1);
        conn->out_buf.length += 1;
}

static void
end_hash_command(struct ntb_connection *conn)
{
        int n_hashes = get_n_hashes_for_command(conn);

        if (n_hashes == 0) {
                /* Abandon the command if there weren't any hashes */
                conn->out_buf.length = conn->command_start;
        } else {
                /* Update the number of hashes */
                conn->out_buf.data[conn->command_start +
                                   NTB_PROTO_HEADER_SIZE] = n_hashes;
                ntb_proto_end_command(&conn->out_buf, conn->command_start);
        }

        update_poll_flags(conn);
}

static void
add_hash_for_command(struct ntb_connection *conn,
                     const char *command,
                     const uint8_t *hash)
{
        int n_hashes = get_n_hashes_for_command(conn);

        /* If we can't fit further hashes into a 1-byte varint then
         * we'll start another command */
        if (n_hashes >= NTB_CONNECTION_MAX_HASHES) {
                end_hash_command(conn);
                begin_hash_command(conn, command);
        }

        ntb_buffer_append(&conn->out_buf, hash, NTB_PROTO_HASH_LENGTH);
}

void
ntb_connection_begin_getdata(struct ntb_connection *conn)
{
        begin_hash_command(conn, "getdata");
}

void
ntb_connection_add_getdata_hash(struct ntb_connection *conn,
                                const uint8_t *hash)
{
        add_hash_for_command(conn, "getdata", hash);
}

void
ntb_connection_end_getdata(struct ntb_connection *conn)
{
        end_hash_command(conn);
}

void
ntb_connection_begin_inv(struct ntb_connection *conn)
{
        begin_hash_command(conn, "inv");
}

void
ntb_connection_add_inv_hash(struct ntb_connection *conn,
                                const uint8_t *hash)
{
        add_hash_for_command(conn, "inv", hash);
}

void
ntb_connection_end_inv(struct ntb_connection *conn)
{
        end_hash_command(conn);
}

void
ntb_connection_begin_addr(struct ntb_connection *conn)
{
        conn->command_start = conn->out_buf.length;

        ntb_proto_begin_command(&conn->out_buf, "addr");

        /* Reserve space for a 1-byte varint. If we need more than
         * this then we'll split the command up on the fly */
        ntb_buffer_ensure_size(&conn->out_buf, conn->out_buf.length + 1);
        conn->out_buf.length += 1;
}

static int
get_n_hashes_for_addr(struct ntb_connection *conn)
{
        return (conn->out_buf.length -
                conn->command_start -
                1 -
                NTB_PROTO_HEADER_SIZE) /
                (sizeof (uint64_t) +
                 sizeof (uint32_t) +
                 sizeof (uint64_t) +
                 16 + 2);
}

void
ntb_connection_add_addr_address(struct ntb_connection *conn,
                                int64_t timestamp,
                                uint32_t stream,
                                uint64_t services,
                                const struct ntb_netaddress *address)
{
        int n_hashes = get_n_hashes_for_addr(conn);

        /* If we can't fit further hashes into a 1-byte varint then
         * we'll start another command */
        if (n_hashes >= NTB_CONNECTION_MAX_HASHES) {
                ntb_connection_end_addr(conn);
                ntb_connection_begin_addr(conn);
        }

        ntb_proto_add_64(&conn->out_buf, timestamp);
        ntb_proto_add_32(&conn->out_buf, stream);
        ntb_proto_add_64(&conn->out_buf, services);
        ntb_proto_add_netaddress(&conn->out_buf, address);
}

void
ntb_connection_end_addr(struct ntb_connection *conn)
{
        int n_hashes = get_n_hashes_for_addr(conn);

        if (n_hashes == 0) {
                /* Abandon the command if there weren't any hashes */
                conn->out_buf.length = conn->command_start;
        } else {
                /* Update the number of hashes */
                conn->out_buf.data[conn->command_start +
                                   NTB_PROTO_HEADER_SIZE] = n_hashes;
                ntb_proto_end_command(&conn->out_buf, conn->command_start);
        }

        update_poll_flags(conn);
}
