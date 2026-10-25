/* Key characters loaded from the client config. by_action is indexed
 * by the PROTO_ACTION_* value. 0 means that action has no key.
 * quit and say are the client's own keys. They are not protocol
 * actions.
 */

#ifndef GAME_CLIENT_CONFIG_H
#define GAME_CLIENT_CONFIG_H

struct client_binds {
	unsigned char by_action[17];
	unsigned char quit;
	unsigned char say;
};

extern struct client_binds client_binds;

#endif
