/*
 * \brief  Session of one end of a fifo between components
 *
 * A session is an open of a fifo, by the last element of its label (the
 * fifo's name) and the session argument 'end' (1 reader, 2 writer, 3
 * both). All sessions of a fifo share one ring (android_fifo/ring.h) in the
 * dataspace: the data never passes the server. The server counts the ends
 * in the ring's header and signals the sessions of a fifo when its ends
 * change; 'wake' signals the other sessions of the fifo, for the side
 * that found the ring's 'waiting' flag of the other side set.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#ifndef _INCLUDE__ANDROID_FIFO_SESSION__ANDROID_FIFO_SESSION_H_
#define _INCLUDE__ANDROID_FIFO_SESSION__ANDROID_FIFO_SESSION_H_

#include <android_fifo/ring.h>
#include <base/rpc.h>
#include <base/rpc_client.h>
#include <base/signal.h>
#include <dataspace/capability.h>
#include <session/session.h>

namespace Android_fifo_session {
	struct Session;
	struct Session_client;
}


struct Android_fifo_session::Session : Genode::Session
{
	static char const *service_name() { return "Android_fifo"; }

	/* the ring is the server's, a session pays for its own state */
	enum { CAP_QUOTA = 4, RAM_QUOTA = 8*1024 };

	enum End : unsigned { READER = 1, WRITER = 2 };

	virtual Genode::Dataspace_capability dataspace() = 0;

	/**
	 * Signal for a change of the other side or of the ends
	 */
	virtual void sigh(Genode::Signal_context_capability) = 0;

	/**
	 * Signal the other sessions of the fifo
	 */
	virtual void wake() = 0;

	GENODE_RPC(Rpc_dataspace, Genode::Dataspace_capability, dataspace);
	GENODE_RPC(Rpc_sigh, void, sigh, Genode::Signal_context_capability);
	GENODE_RPC(Rpc_wake, void, wake);

	GENODE_RPC_INTERFACE(Rpc_dataspace, Rpc_sigh, Rpc_wake);
};


struct Android_fifo_session::Session_client : Genode::Rpc_client<Session>
{
	explicit Session_client(Genode::Capability<Session> cap)
	: Genode::Rpc_client<Session>(cap) { }

	Genode::Dataspace_capability dataspace() override { return call<Rpc_dataspace>(); }
	void sigh(Genode::Signal_context_capability s) override { call<Rpc_sigh>(s); }
	void wake() override { call<Rpc_wake>(); }
};

#endif /* _INCLUDE__ANDROID_FIFO_SESSION__ANDROID_FIFO_SESSION_H_ */
