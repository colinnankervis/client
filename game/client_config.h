/* Key characters loaded from the client config. by_action is indexed
 * by the PROTO_ACTION_* value. 0 means that action has no key.
 * quit is the client's own key. It is not a protocol action.
 */

#ifndef GAME_CLIENT_CONFIG_H
#define GAME_CLIENT_CONFIG_H

struct client_binds {
	unsigned char by_action[17];
	unsigned char quit;
};

extern struct client_binds client_binds;

#endif
