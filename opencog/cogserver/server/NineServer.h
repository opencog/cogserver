/*
 * opencog/cogserver/server/NineServer.h
 *
 * Copyright (c) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef _OPENCOG_NINE_SERVER_H
#define _OPENCOG_NINE_SERVER_H

#include <memory>
#include <string>

#include <opencog/network/ServerSocket.h>
#include <opencog/cogserver/9p/AtomFs.h>
#include <opencog/cogserver/9p/NineSession.h>

namespace opencog
{
/** \addtogroup grp_server
 *  @{
 */

/**
 * This class implements a Plan 9 (9P2000) fileserver connection,
 * exposing the CogServer's AtomSpace as a synthetic file tree (see
 * opencog/cogserver/9p/AtomFs.h for the tree layout). One instance
 * is created per network connection. 9P is port-determined: every
 * connection on the 9P port is 9P from the first byte, so this class
 * overrides handle_connection() and runs the 9P read loop itself;
 * OnLine() receives one complete raw 9P frame at a time.
 */
class NineServer : public ServerSocket
{
private:
	Handle _hcsn;
	// Declared before _session: the session (whose fids hold nodes
	// handed out by the index) must be destroyed first.
	plan9::AtomFsIndexPtr _index;
	std::unique_ptr<plan9::NineSession> _session;

	// Read a single size-prefixed binary 9P2000 message.
	std::string get_9p_message(asio::streambuf&);

protected:
	virtual void OnConnection(void);
	virtual void OnLine(const std::string&);

public:
	NineServer(const Handle&, SocketManager*);
	~NineServer();

	virtual void handle_connection(void);

}; // class

/** @}*/
}  // namespace

#endif // _OPENCOG_NINE_SERVER_H
