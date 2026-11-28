/**
 * @file ml_tcp.c
 * @brief MicroLink v2 TCP Socket API
 *
 * Provides TCP connections over the Tailscale VPN tunnel.
 * Uses standard BSD sockets routed through the WireGuard netif.
 *
 * lwIP routes 100.64.0.0/10 traffic through the WG netif automatically
 * (set up in ml_wg_mgr.c). This module triggers the WG handshake,
 * waits for tunnel establishment, then lets standard TCP through.
 *
 * Runs on the application's task. The peer table and WireGuard handshake
 * state belong to the wg_mgr task, so the handshake (and CallMeMaybe) is
 * requested through its queue (ML_PEER_REQ_HANDSHAKE), and the tunnel state
 * is read from the session table wg_mgr publishes (ml_wg_mgr_peer_is_up).
 */

#include "microlink_internal.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include <fcntl.h>
#include <string.h>

static const char *TAG = "ml_tcp";

/* Ask wg_mgr for a handshake + CallMeMaybe toward dest_ip */
static void tcp_request_handshake(microlink_t *ml, uint32_t dest_ip) {
    esp_err_t err = ml_wg_mgr_post_request(ml, ML_PEER_REQ_HANDSHAKE, dest_ip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not queue WG handshake request (%s)", esp_err_to_name(err));
    }
}

/* ============================================================================
 * Internal Types
 * ========================================================================== */

struct microlink_tcp_socket {
    microlink_t *ml;
    int fd;
    uint32_t peer_ip;
    uint16_t peer_port;
    bool connected;
};

static bool tcp_cancelled(microlink_cancel_cb_t cancelled, void *user_data) {
    return cancelled && cancelled(user_data);
}

static void tcp_poll_delay(microlink_cancel_cb_t cancelled, void *user_data) {
    for (int i = 0; i < 10; ++i) {
        if (tcp_cancelled(cancelled, user_data)) return;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* ============================================================================
 * Public API
 * ========================================================================== */

microlink_tcp_socket_t *microlink_tcp_connect(microlink_t *ml, uint32_t dest_ip,
                                                uint16_t dest_port,
                                                uint32_t timeout_ms) {
    if (!ml || dest_ip == 0 || dest_port == 0) {
        ESP_LOGE(TAG, "Invalid args");
        return NULL;
    }
    if (ml->state != ML_STATE_CONNECTED) {
        ESP_LOGE(TAG, "Not connected to Tailscale (state=%d)", ml->state);
        return NULL;
    }

    char ip_str[16];
    microlink_ip_to_str(dest_ip, ip_str);
    ESP_LOGI(TAG, "TCP connect to %s:%u (timeout=%lums)", ip_str, dest_port,
             (unsigned long)timeout_ms);

    /* Trigger WG handshake + DISCO to wake up the peer connection.
     * The tunnel may already be up if there's been recent traffic (wg_mgr
     * then leaves the session alone). */
    tcp_request_handshake(ml, dest_ip);

    /* Wait for WG tunnel to establish with this peer.
     * Poll ml_wg_mgr_peer_is_up() — once the WG handshake completes,
     * lwIP can route TCP through the tunnel. Without a valid session,
     * connect() will fail with EHOSTUNREACH. */
    uint32_t wait_ms = 0;
    uint32_t max_wait = timeout_ms > 0 ? timeout_ms : 15000;
    bool tunnel_up = ml_wg_mgr_peer_is_up(ml, dest_ip);

    while (!tunnel_up && wait_ms < max_wait) {
        vTaskDelay(pdMS_TO_TICKS(500));
        wait_ms += 500;

        tunnel_up = ml_wg_mgr_peer_is_up(ml, dest_ip);

        /* Re-trigger handshake every 5s in case the first was dropped */
        if (!tunnel_up && (wait_ms % 5000) == 0) {
            ESP_LOGI(TAG, "WG tunnel not up after %lums, re-triggering handshake",
                     (unsigned long)wait_ms);
            tcp_request_handshake(ml, dest_ip);
        }
    }

    if (tunnel_up) {
        ESP_LOGI(TAG, "WG tunnel up after %lums", (unsigned long)wait_ms);
    } else {
        ESP_LOGW(TAG, "WG tunnel not up after %lums, attempting connect anyway",
                 (unsigned long)max_wait);
    }

    /* Create TCP socket */
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        ESP_LOGE(TAG, "socket() failed: %d", errno);
        return NULL;
    }

    /* Bind to our VPN IP so lwIP routes through the WG netif.
     * Without this, the PPP default route may catch 100.x.x.x traffic
     * and send it out the cellular modem raw (unroutable). */
    if (ml->vpn_ip == 0) {
        ESP_LOGE(TAG, "VPN address is not assigned; refusing unbound TCP");
        close(fd);
        return NULL;
    }
    {
        struct sockaddr_in src = {
            .sin_family = AF_INET,
            .sin_port = 0,  /* ephemeral */
            .sin_addr.s_addr = htonl(ml->vpn_ip),
        };
        if (bind(fd, (struct sockaddr *)&src, sizeof(src)) != 0) {
            ESP_LOGE(TAG, "bind() to VPN IP failed: errno=%d", errno);
            close(fd);
            return NULL;
        } else {
            char src_str[16];
            microlink_ip_to_str(ml->vpn_ip, src_str);
            ESP_LOGI(TAG, "TCP socket bound to VPN IP %s", src_str);
        }
    }

    /* Set connect/send timeout */
    uint32_t remaining = (timeout_ms > wait_ms) ? (timeout_ms - wait_ms) : 10000;
    struct timeval tv = {
        .tv_sec = remaining / 1000,
        .tv_usec = (remaining % 1000) * 1000,
    };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    /* Set recv timeout */
    struct timeval rtv = { .tv_sec = 10, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));

    /* TCP keepalive for long-lived connections over VPN */
    int keepalive = 1;
    int keepidle = 30;
    int keepintvl = 10;
    int keepcnt = 3;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &keepidle, sizeof(keepidle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &keepintvl, sizeof(keepintvl));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &keepcnt, sizeof(keepcnt));

    /* Disable Nagle for low-latency sends */
    int nodelay = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    /* Connect */
    struct sockaddr_in dest = {
        .sin_family = AF_INET,
        .sin_port = htons(dest_port),
    };
    /* Convert host byte order IP to network byte order */
    dest.sin_addr.s_addr = htonl(dest_ip);

    int64_t t_start = esp_timer_get_time();

    if (connect(fd, (struct sockaddr *)&dest, sizeof(dest)) != 0) {
        int err = errno;
        ESP_LOGE(TAG, "connect() to %s:%u failed: errno=%d", ip_str, dest_port, err);

        /* If tunnel wasn't ready, retry once after triggering handshake again */
        if (err == EHOSTUNREACH || err == ENETUNREACH || err == ETIMEDOUT) {
            close(fd);
            ESP_LOGI(TAG, "Retrying after re-triggering WG handshake...");
            tcp_request_handshake(ml, dest_ip);
            vTaskDelay(pdMS_TO_TICKS(3000));

            fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (fd < 0) return NULL;

            /* Bind to VPN IP for routing */
            if (ml->vpn_ip != 0) {
                struct sockaddr_in retry_src = {
                    .sin_family = AF_INET,
                    .sin_port = 0,
                    .sin_addr.s_addr = htonl(ml->vpn_ip),
                };
                if (bind(fd, (struct sockaddr *)&retry_src, sizeof(retry_src)) != 0) {
                    ESP_LOGE(TAG, "retry bind() to VPN IP failed: errno=%d", errno);
                    close(fd);
                    return NULL;
                }
            }

            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
            setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

            if (connect(fd, (struct sockaddr *)&dest, sizeof(dest)) != 0) {
                ESP_LOGE(TAG, "Retry connect() failed: errno=%d", errno);
                close(fd);
                return NULL;
            }
        } else {
            close(fd);
            return NULL;
        }
    }

    int64_t t_end = esp_timer_get_time();
    ESP_LOGI(TAG, "TCP connected to %s:%u (%ld ms)", ip_str, dest_port,
             (long)((t_end - t_start) / 1000));

    /* Allocate handle */
    microlink_tcp_socket_t *sock = calloc(1, sizeof(microlink_tcp_socket_t));
    if (!sock) {
        close(fd);
        return NULL;
    }
    sock->ml = ml;
    sock->fd = fd;
    sock->peer_ip = dest_ip;
    sock->peer_port = dest_port;
    sock->connected = true;

    return sock;
}

microlink_tcp_socket_t *microlink_tcp_connect_bounded(
    microlink_t *ml, uint32_t dest_ip, uint16_t dest_port, uint32_t timeout_ms,
    microlink_cancel_cb_t cancelled, void *user_data) {
    if (!ml || dest_ip == 0 || dest_port == 0 || ml->state != ML_STATE_CONNECTED ||
        tcp_cancelled(cancelled, user_data)) return NULL;

    const uint32_t limit_ms = timeout_ms ? timeout_ms : 15000;
    const int64_t deadline_us = esp_timer_get_time() + (int64_t)limit_ms * 1000;
    tcp_request_handshake(ml, dest_ip);
    while (!ml_wg_mgr_peer_is_up(ml, dest_ip) && esp_timer_get_time() < deadline_us) {
        if (tcp_cancelled(cancelled, user_data)) return NULL;
        tcp_poll_delay(cancelled, user_data);
        if (tcp_cancelled(cancelled, user_data)) return NULL;
    }
    if (tcp_cancelled(cancelled, user_data) || esp_timer_get_time() >= deadline_us) return NULL;

    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) return NULL;
    if (ml->vpn_ip == 0) {
        close(fd);
        return NULL;
    }
    struct sockaddr_in src = {
        .sin_family = AF_INET,
        .sin_port = 0,
        .sin_addr.s_addr = htonl(ml->vpn_ip),
    };
    if (bind(fd, (struct sockaddr *)&src, sizeof(src)) != 0) {
        ESP_LOGE(TAG, "bounded connect bind() to VPN IP failed: errno=%d", errno);
        close(fd);
        return NULL;
    }

    const int original_flags = fcntl(fd, F_GETFL, 0);
    if (original_flags < 0 || fcntl(fd, F_SETFL, original_flags | O_NONBLOCK) < 0) {
        close(fd);
        return NULL;
    }
    struct sockaddr_in dest = {
        .sin_family = AF_INET,
        .sin_port = htons(dest_port),
        .sin_addr.s_addr = htonl(dest_ip),
    };
    int connect_result = connect(fd, (struct sockaddr *)&dest, sizeof(dest));
    if (connect_result != 0 && errno != EINPROGRESS && errno != EWOULDBLOCK) {
        close(fd);
        return NULL;
    }
    while (connect_result != 0 && esp_timer_get_time() < deadline_us) {
        if (tcp_cancelled(cancelled, user_data)) {
            close(fd);
            return NULL;
        }
        fd_set write_set;
        FD_ZERO(&write_set);
        FD_SET(fd, &write_set);
        struct timeval timeout = {.tv_sec = 0, .tv_usec = 100000};
        const int selected = select(fd + 1, NULL, &write_set, NULL, &timeout);
        if (selected > 0 && FD_ISSET(fd, &write_set)) {
            int socket_error = 0;
            socklen_t error_length = sizeof(socket_error);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &error_length) != 0 || socket_error != 0) {
                close(fd);
                return NULL;
            }
            connect_result = 0;
            break;
        }
        if (selected < 0 && errno != EINTR) {
            close(fd);
            return NULL;
        }
    }
    if (connect_result != 0 || tcp_cancelled(cancelled, user_data)) {
        close(fd);
        return NULL;
    }
    if (fcntl(fd, F_SETFL, original_flags) < 0) {
        close(fd);
        return NULL;
    }

    struct timeval short_timeout = {.tv_sec = 0, .tv_usec = 100000};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &short_timeout, sizeof(short_timeout));
    struct timeval read_timeout = {.tv_sec = 0, .tv_usec = 100000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &read_timeout, sizeof(read_timeout));
    int nodelay = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    microlink_tcp_socket_t *sock = calloc(1, sizeof(*sock));
    if (!sock) {
        close(fd);
        return NULL;
    }
    sock->ml = ml;
    sock->fd = fd;
    sock->peer_ip = dest_ip;
    sock->peer_port = dest_port;
    sock->connected = true;
    return sock;
}

esp_err_t microlink_tcp_send_bounded(microlink_tcp_socket_t *sock, const void *data,
                                    size_t len, uint32_t timeout_ms,
                                    microlink_cancel_cb_t cancelled, void *user_data) {
    if (!sock || !sock->connected || sock->fd < 0) return ESP_ERR_INVALID_STATE;
    if (!data || len == 0 || timeout_ms == 0) return ESP_ERR_INVALID_ARG;
    const int64_t deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    size_t sent = 0;
    while (sent < len) {
        if (tcp_cancelled(cancelled, user_data)) return ESP_ERR_INVALID_STATE;
        if (esp_timer_get_time() >= deadline_us) return ESP_ERR_TIMEOUT;
        const int count = send(sock->fd, (const uint8_t *)data + sent, len - sent, 0);
        if (count > 0) {
            sent += (size_t)count;
            continue;
        }
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            tcp_poll_delay(cancelled, user_data);
            continue;
        }
        sock->connected = false;
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t microlink_tcp_send(microlink_tcp_socket_t *sock, const void *data, size_t len) {
    return microlink_tcp_send_bounded(sock, data, len, 15000, NULL, NULL);
}

int microlink_tcp_recv(microlink_tcp_socket_t *sock, void *buffer, size_t len,
                        uint32_t timeout_ms) {
    if (!sock || !sock->connected || sock->fd < 0) return -1;
    if (!buffer || len == 0) return -1;

    if (timeout_ms > 0) {
        struct timeval tv = {
            .tv_sec = timeout_ms / 1000,
            .tv_usec = (timeout_ms % 1000) * 1000,
        };
        setsockopt(sock->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }

    int n = recv(sock->fd, buffer, len, 0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;  /* Timeout, no data */
        }
        ESP_LOGE(TAG, "TCP recv failed: errno=%d", errno);
        sock->connected = false;
        return -1;
    }
    if (n == 0) {
        /* Peer closed connection */
        ESP_LOGI(TAG, "TCP peer closed connection");
        sock->connected = false;
        return -1;
    }

    return n;
}

bool microlink_tcp_is_connected(const microlink_tcp_socket_t *sock) {
    return sock && sock->connected && sock->fd >= 0;
}

void microlink_tcp_close(microlink_tcp_socket_t *sock) {
    if (!sock) return;

    if (sock->fd >= 0) {
        /* Graceful shutdown */
        shutdown(sock->fd, SHUT_RDWR);
        close(sock->fd);
        sock->fd = -1;
    }

    char ip_str[16];
    microlink_ip_to_str(sock->peer_ip, ip_str);
    ESP_LOGI(TAG, "TCP socket to %s:%u closed", ip_str, sock->peer_port);

    sock->connected = false;
    free(sock);
}
