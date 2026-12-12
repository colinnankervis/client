/* Key bindings loaded from the client config.
 *
 * by_action is indexed by the PROTO_ACTION_* value. Its length is
 * one past PROTO_ACTION_ATTACK. Spawn is action 26 and has no
 * slot. A zero byte and a zero code means that action has no key.
 * Capability, birth, and claim stay zero.
 * Each bind is one byte or one named key, not both. Codes are UP,
 * DOWN, LEFT, RIGHT, ENTER, and F1 through F12. CLIENT_KEY_F12 is
 * that last function-key code. quit, say, and gm are the client's
 * own keys. They are not protocol actions. The four cursor keys
 * are optional. A file that leaves one unset still uses that arrow
 * when the word is not already bound. An omitted gm bind uses ':'
 * when that byte is not already bound. An omitted scan bind uses
 * 'i' when that byte is not already bound. An omitted attack bind
 * uses 'f' when that byte is not already bound.
 */

#ifndef GAME_CLIENT_CONFIG_H
#define GAME_CLIENT_CONFIG_H

enum {
	CLIENT_KEY_NONE = 0,
	CLIENT_KEY_UP = 1,
	CLIENT_KEY_DOWN = 2,
	CLIENT_KEY_LEFT = 3,
	CLIENT_KEY_RIGHT = 4,
	CLIENT_KEY_ENTER = 5,
	CLIENT_KEY_F1 = 6,
	CLIENT_KEY_F12 = 17
};

enum { CLIENT_BIND_COUNT = 26 };

struct client_key {
	unsigned char byte;
	unsigned char code;
};

struct client_binds {
	struct client_key by_action[CLIENT_BIND_COUNT];
	struct client_key quit;
	struct client_key say;
	struct client_key gm;
	struct client_key cursor_up;
	struct client_key cursor_down;
	struct client_key cursor_left;
	struct client_key cursor_right;
};

extern struct client_binds client_binds;

#endif
