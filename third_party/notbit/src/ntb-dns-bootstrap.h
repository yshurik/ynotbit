/*
 * Notbit - A Bitmessage client
 * Copyright (C) 2014  Neil Roberts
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

#ifndef NTB_DNS_BOOTSTRAP_H
#define NTB_DNS_BOOTSTRAP_H

#include "ntb-netaddress.h"

/* The hosts a node that knows no peer asks for one: by DNS, or, behind a
 * proxy, by name through it. */
#define NTB_N_BOOTSTRAP_HOSTS 2

struct ntb_bootstrap_host {
        const char *name;
        uint16_t port;
};

extern const struct ntb_bootstrap_host
ntb_bootstrap_hosts[NTB_N_BOOTSTRAP_HOSTS];

typedef void
(* ntb_dns_bootstrap_func)(const struct ntb_netaddress *address,
                           void *user_data);

void
ntb_dns_bootstrap(ntb_dns_bootstrap_func callback,
                  void *user_data);


/* Resolver work stays off the network loop. Poll and free on the owning thread. */
struct ntb_dns_bootstrap_job;
struct ntb_dns_bootstrap_job *ntb_dns_bootstrap_start(void);
bool ntb_dns_bootstrap_poll(struct ntb_dns_bootstrap_job *, ntb_dns_bootstrap_func, void *);
void ntb_dns_bootstrap_free(struct ntb_dns_bootstrap_job *);

#endif /* NTB_DNS_BOOTSTRAP_H */
