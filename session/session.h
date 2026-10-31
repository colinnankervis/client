/* One game session on the communication port.
 *
 * The website has already checked the password. The caller passes
 * the raw key, the host, and the published port. This opens that
 * port, sends the login frame, and reads the view HELLO the daemon
 * speaks on success. It does not send a database name or a role.
 *
 * The frame is login/login.h. PROTO_LOGIN_MAGIC is the one magic
 * constant. This file does not define a second one, and it does not
 * parse the view stream. The account id in the HELLO is the
 * directory client-app.md already uses for the session file.
 */

#ifndef CLIENT_SESSION_H
#define CLIENT_SESSION_H

#include "login/login.h"

enum client_session_status {
	CLIENT_SESSION_OK = 0,
	CLIENT_SESSION_REFUSED = 1, /* peer closed; no error body */
	CLIENT_SESSION_FAILED = 2
};

struct client_session {
	uint64_t account_id;
	uint16_t kind; /* proto_account_kind from the HELLO */
	uint64_t expires_unix;
	uint64_t game_id;
	/* HELLO display name when name_len is 1..32 and the bytes are
	 * a profile ident. Empty means the caller keeps the typed
	 * username. Kinds other than game master and player are refused.
	 */
	char display_name[PROTO_USERNAME_MAX + 1u];
	int fd;
};

/* key is the 32 raw bytes. game_home is the absolute directory
 * client-app.md calls ~/.game.d. On OK the session file is
 * accounts/<account_id>/session, mode 0600, and fd is the open game
 * socket. The directory is not created until the HELLO is accepted.
 * On REFUSED the peer closed and no account directory was created.
 * The key is not logged.
 */
int client_session_open(struct client_session *session, const char *host,
			 uint16_t port, const uint8_t key[PROTO_TOKEN_BYTES],
			 const char *game_home);

void client_session_close(struct client_session *session);

#endif
