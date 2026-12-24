// The notbit entry points the relay bridge calls, declared here so the node needs none of notbit.
// The Qt bridge (src/relay_api.h) keeps its own copy until the tools stop re-execing themselves.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#include "ntb-peer-stats.h"
struct ntb_network;
void ntb_network_tick(struct ntb_network *);
void ntb_network_every_second(struct ntb_network *nw, int64_t wall_now);
void ntb_network_get_peer_stats(struct ntb_network *, struct ntb_network_peer_stats *);
void ntb_network_for_each_peer(struct ntb_network *,
                               void (*)(const struct ntb_network_peer_info *, void *), void *);
int ntb_network_connected_peers(struct ntb_network *);
int ntb_network_pending_objects(struct ntb_network *);
int ntb_network_listen_port(struct ntb_network *);
int ntb_network_submit(struct ntb_network *, const uint8_t *, size_t);
void ntb_network_offer(struct ntb_network *, const uint8_t *);
struct ntb_store;
void ntb_store_object_stats(struct ntb_store *, int64_t *, int64_t *);
#ifdef __cplusplus
}
#endif
