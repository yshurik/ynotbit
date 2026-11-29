/* The SOCKS5 handshake the node speaks to a proxy (Tor among them): the destination as an
 * address, or as a name the proxy resolves itself, and every form of reply a proxy may send. */
#include "config.h"
#include <stdio.h>
#include <string.h>
#include "ntb-proxy.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

struct session {
        struct ntb_buffer in, out;
        struct ntb_proxy *proxy;
};

static void feed(struct session *s, const void *data, size_t length) {
        ntb_buffer_append(&s->in, data, length);
}

static bool process(struct session *s) {
        struct ntb_error *error = NULL;
        bool ok = ntb_proxy_process_commands(s->proxy, &error);
        if (!ok)
                ntb_error_free(error);
        return ok;
}

static void finish(struct session *s) {
        ntb_proxy_free(s->proxy);
        ntb_buffer_destroy(&s->in);
        ntb_buffer_destroy(&s->out);
}

/* A handshake as far as the request: the proxy takes "no authentication". */
static int to_the_request(struct session *s) {
        CHECK(s->out.length == 3 && !memcmp(s->out.data, "\x05\x01\x00", 3));
        feed(s, "\x05\x00", 2);
        CHECK(process(s));
        return 0;
}

static int by_address(struct session *s, const char *text) {
        struct ntb_netaddress address;
        CHECK(ntb_netaddress_from_string(&address, text, 8444));
        ntb_buffer_init(&s->in);
        ntb_buffer_init(&s->out);
        s->proxy = ntb_proxy_new(&address, &s->in, &s->out);
        return to_the_request(s);
}

/* The reply to the request, in two pieces, with the first bytes of the peer behind it. */
static int takes_reply(const void *reply, size_t length) {
        struct session s;
        CHECK(by_address(&s, "192.0.2.1:8444") == 0);
        feed(&s, reply, 5);
        CHECK(process(&s));
        CHECK(!ntb_proxy_is_connected(s.proxy));
        feed(&s, (const uint8_t *) reply + 5, length - 5);
        feed(&s, "XY", 2);
        CHECK(process(&s));
        CHECK(ntb_proxy_is_connected(s.proxy));
        CHECK(s.in.length == 2 && !memcmp(s.in.data, "XY", 2));
        finish(&s);
        return 0;
}

int main(void) {
        struct session s;

        CHECK(by_address(&s, "192.0.2.1:8080") == 0);
        CHECK(s.out.length == 13 &&
              !memcmp(s.out.data + 3, "\x05\x01\x00\x01\xc0\x00\x02\x01\x1f\x90", 10));
        finish(&s);

        /* IPv4 (what Tor answers with), IPv6 and a name: each is a success. */
        CHECK(takes_reply("\x05\x00\x00\x01\0\0\0\0\0\0", 10) == 0);
        CHECK(takes_reply("\x05\x00\x00\x04\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 22) == 0);
        CHECK(takes_reply("\x05\x00\x00\x03\x03" "abc\x00\x50", 10) == 0);

        /* A refusal is a failure. */
        CHECK(by_address(&s, "192.0.2.1:8444") == 0);
        feed(&s, "\x05\x05\x00\x01\0\0\0\0\0\0", 10);
        CHECK(!process(&s));
        finish(&s);

        /* A name goes to the proxy as it is: no lookup of ours tells anyone whom we look for. */
        ntb_buffer_init(&s.in);
        ntb_buffer_init(&s.out);
        s.proxy = ntb_proxy_new_for_name("bootstrap8444.bitmessage.org", 8444, &s.in, &s.out);
        CHECK(to_the_request(&s) == 0);
        CHECK(s.out.length == 3 + 5 + 28 + 2);
        CHECK(!memcmp(s.out.data + 3, "\x05\x01\x00\x03\x1c" "bootstrap8444.bitmessage.org"
                      "\x20\xfc", 5 + 28 + 2));
        feed(&s, "\x05\x00\x00\x01\0\0\0\0\0\0", 10);
        CHECK(process(&s));
        CHECK(ntb_proxy_is_connected(s.proxy));
        finish(&s);
        return 0;
}
