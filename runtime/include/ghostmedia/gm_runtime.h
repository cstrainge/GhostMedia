#ifndef GHOSTMEDIA_GM_RUNTIME_H
#define GHOSTMEDIA_GM_RUNTIME_H

#include <ghostmedia/gm_core.h>

#define GM_RUNTIME_TLS_MAX_PEERS 256u

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gm_runtime_identity gm_runtime_identity;
typedef struct gm_runtime_tcp_socket gm_runtime_tcp_socket;
typedef struct gm_runtime_tls_session gm_runtime_tls_session;
typedef struct gm_runtime_udp_socket gm_runtime_udp_socket;

gm_status gm_runtime_identity_generate(gm_runtime_identity **out_identity);
gm_status gm_runtime_identity_load(gm_bytes private_key_pkcs8, gm_bytes certificate_der,
                                   gm_runtime_identity **out_identity);
gm_status gm_runtime_identity_load_raw_ed25519(gm_bytes private_key_raw,
                                               gm_bytes certificate_der,
                                               gm_runtime_identity **out_identity);
gm_status gm_runtime_identity_renew_raw_ed25519(gm_bytes private_key_raw,
                                                gm_runtime_identity **out_identity);
gm_status gm_runtime_identity_renew_certificate(gm_bytes private_key_pkcs8,
                                                gm_runtime_identity **out_identity);
void gm_runtime_identity_destroy(gm_runtime_identity *identity);

gm_status gm_runtime_identity_private_key_pkcs8(const gm_runtime_identity *identity,
                                                gm_mut_bytes output, size_t *written);
gm_status gm_runtime_identity_certificate_der(const gm_runtime_identity *identity,
                                              gm_mut_bytes output, size_t *written);
gm_status gm_runtime_identity_spki_der(const gm_runtime_identity *identity,
                                      gm_mut_bytes output, size_t *written);
gm_status gm_runtime_identity_spki_sha256(const gm_runtime_identity *identity,
                                         gm_mut_bytes output);
gm_status gm_runtime_identity_sign(const gm_runtime_identity *identity, gm_bytes message,
                                   gm_mut_bytes output, size_t *written);

/* The raw Ed25519 key, GM_GROUP_KEY_BYTES: this computer's identity in a group. */
gm_status gm_runtime_identity_public_key(const gm_runtime_identity *identity, gm_mut_bytes output);
/* Signs an encoded configuration. The signature has GM_GROUP_SIGNATURE_BYTES and is valid for
 * nothing else. The identity must be the hub that the configuration names. */
gm_status gm_runtime_group_sign(const gm_runtime_identity *identity, gm_bytes configuration, gm_mut_bytes signature);
/* Whether the hub that the configuration names has signed it. That hub's right to change the
 * group is a separate question: see gm_group_check_next. GM_UNAUTHORIZED if not. */
gm_status gm_runtime_group_verify(gm_bytes configuration, gm_bytes signature);

gm_status gm_runtime_aes256_gcm_encrypt(gm_bytes key, gm_bytes nonce, gm_bytes aad,
                                       gm_bytes plaintext, gm_mut_bytes ciphertext,
                                       gm_mut_bytes tag);
gm_status gm_runtime_aes256_gcm_decrypt(gm_bytes key, gm_bytes nonce, gm_bytes aad,
                                       gm_bytes ciphertext, gm_bytes tag,
                                       gm_mut_bytes plaintext);
gm_status gm_runtime_random_bytes(gm_mut_bytes output);

gm_status gm_runtime_tls13_exporter_pair(const gm_runtime_identity *client_identity,
                                        const gm_runtime_identity *server_identity,
                                        gm_bytes client_expected_server_spki,
                                        gm_bytes server_expected_client_spki,
                                        gm_bytes exporter_context,
                                        gm_mut_bytes client_output,
                                        gm_mut_bytes server_output);

gm_status gm_runtime_tls_client_create(gm_runtime_tcp_socket *connection,
                                       const gm_runtime_identity *identity,
                                       gm_bytes expected_server_spki,
                                       gm_runtime_tls_session **out_session);
gm_status gm_runtime_tls_server_create(gm_runtime_tcp_socket *connection,
                                       const gm_runtime_identity *identity,
                                       gm_bytes expected_client_spki,
                                       gm_runtime_tls_session **out_session);
/* For sessions between members, docs/14, and all their connections: ghostmedia/2 instead of
 * ghostmedia/1, so 0.2 cannot join. The other end may have any of these keys: 1 to GM_RUNTIME_TLS_MAX_PEERS SPKI
 * digests in a row. The list is copied. It may have changed by the time the handshake is done,
 * so check gm_runtime_tls_peer_spki against the present one before using the session. */
gm_status gm_runtime_tls_client_create_any(gm_runtime_tcp_socket *connection,
                                           const gm_runtime_identity *identity,
                                           gm_bytes allowed_server_spki,
                                           gm_runtime_tls_session **out_session);
gm_status gm_runtime_tls_server_create_any(gm_runtime_tcp_socket *connection,
                                           const gm_runtime_identity *identity,
                                           gm_bytes allowed_client_spki,
                                           gm_runtime_tls_session **out_session);
/* The SPKI digest at the other end. GM_STATE_CONFLICT before a successful handshake. */
gm_status gm_runtime_tls_peer_spki(const gm_runtime_tls_session *session, gm_mut_bytes output);
/* The raw Ed25519 key that this digest belongs to, GM_GROUP_KEY_BYTES: the other end's identity in
 * a group. For a computer that was approved by its digest alone. Fails as the function above. */
gm_status gm_runtime_tls_peer_public_key(const gm_runtime_tls_session *session, gm_mut_bytes output);
gm_status gm_runtime_tls_handshake(gm_runtime_tls_session *session);
gm_status gm_runtime_tls_send_all(gm_runtime_tls_session *session, gm_bytes plaintext);
gm_status gm_runtime_tls_receive(gm_runtime_tls_session *session, gm_mut_bytes output,
                                 size_t *received);
/* Waits no longer than timeout_ms; 0 only takes what has already arrived. When the time runs
 * out it returns GM_OK with *received 0, and the session is still good: call it again. It may
 * return fewer bytes than asked for. */
gm_status gm_runtime_tls_receive_within(gm_runtime_tls_session *session, uint32_t timeout_ms,
                                        gm_mut_bytes output, size_t *received);
gm_status gm_runtime_tls_receive_exact(gm_runtime_tls_session *session, gm_mut_bytes output);
gm_status gm_runtime_tls_export(gm_runtime_tls_session *session, gm_bytes context,
                                gm_mut_bytes output);
void gm_runtime_tls_session_destroy(gm_runtime_tls_session *session);

gm_status gm_runtime_tcp_listen_ipv4(uint16_t port, uint32_t timeout_ms,
                                    gm_runtime_tcp_socket **out_listener);
gm_status gm_runtime_tcp_accept(gm_runtime_tcp_socket *listener, uint32_t timeout_ms,
                               gm_runtime_tcp_socket **out_connection);
gm_status gm_runtime_tcp_connect(const char *host, uint16_t port, uint32_t timeout_ms,
                                gm_runtime_tcp_socket **out_connection);
gm_status gm_runtime_tcp_send_all(gm_runtime_tcp_socket *connection, gm_bytes bytes);
gm_status gm_runtime_tcp_receive(gm_runtime_tcp_socket *connection, gm_mut_bytes output,
                                size_t *received);
gm_status gm_runtime_tcp_receive_exact(gm_runtime_tcp_socket *connection, gm_mut_bytes output);
gm_status gm_runtime_tcp_local_port(const gm_runtime_tcp_socket *socket, uint16_t *port);
gm_status gm_runtime_tcp_peer_ipv4(const gm_runtime_tcp_socket *socket, char *host,
                                   size_t host_capacity, uint16_t *port);
/* For live video: sends small writes at once and limits what the socket holds, so that a
 * slow network blocks the sender instead of building up delay. */
gm_status gm_runtime_tcp_set_low_latency(gm_runtime_tcp_socket *connection,
                                         uint32_t send_buffer_bytes);
/* The time limit for each operation on a connection. gm_runtime_tcp_accept sets it to its own
 * waiting time, which is often too short for that. */
gm_status gm_runtime_tcp_set_timeout(gm_runtime_tcp_socket *connection, uint32_t timeout_ms);
void gm_runtime_tcp_socket_destroy(gm_runtime_tcp_socket *socket);

/* IPv4-only datagram adapter used by the Phase 3 command-line slice. The
 * caller supplies the candidate peer address from the authenticated control
 * session and validates the returned source address/port before accepting a
 * datagram as media. */
gm_status gm_runtime_udp_bind_ipv4(uint16_t port, uint32_t timeout_ms,
                                   gm_runtime_udp_socket **out_socket);
gm_status gm_runtime_udp_send_to(gm_runtime_udp_socket *socket, const char *host,
                                 uint16_t port, gm_bytes datagram);
gm_status gm_runtime_udp_receive_from(gm_runtime_udp_socket *socket,
                                      gm_mut_bytes output, size_t *received,
                                      char *source_host, size_t source_host_capacity,
                                      uint16_t *source_port);
gm_status gm_runtime_udp_local_port(const gm_runtime_udp_socket *socket,
                                    uint16_t *port);
void gm_runtime_udp_socket_destroy(gm_runtime_udp_socket *socket);
const char *gm_runtime_last_error(void);

#ifdef __cplusplus
}
#endif

#endif
