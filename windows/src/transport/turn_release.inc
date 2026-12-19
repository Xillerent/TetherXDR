// Included in libjuice conn_poll.c before conn_poll_cleanup. conn_destroy
// already holds the registry mutex, the resolver has joined, and the UDP
// socket and send mutex are still live. Do not wait for replies under lock.
#include "random.h"

static void txdr_release_turn(juice_agent_t *agent) {
    for (int i = 0; i < agent->entries_count; ++i) {
        const agent_stun_entry_t *entry = &agent->entries[i];
        if (entry->type != AGENT_STUN_ENTRY_TYPE_RELAY || !entry->relayed.len ||
            entry->record.socktype == SOCK_STREAM ||
            !entry->turn || !entry->turn->password || !entry->turn->credentials.nonce[0])
            continue;

        // RFC 8656 section 8: LIFETIME must be present even when zero.
        // Use the original socket and credentials and a fresh transaction.
        stun_message_t msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_class = STUN_CLASS_REQUEST;
        msg.msg_method = STUN_METHOD_REFRESH;
        msg.credentials = entry->turn->credentials;
        msg.lifetime_set = true;
        msg.lifetime = 0;
        juice_random(msg.transaction_id, STUN_TRANSACTION_ID_SIZE);
        char packet[4096];
        int size = stun_write(packet, sizeof(packet), &msg, entry->turn->password);
        if (size <= 0 || conn_poll_send(agent, &entry->record, packet, size, 0) < 0)
            JLOG_WARN("Could not send TURN allocation release");
        else
            JLOG_INFO("Sent TURN Refresh with zero lifetime");
    }
}
