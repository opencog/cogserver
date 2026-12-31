/*
 * opencog/cogserver/server/NineServer.h
 *
 * Copyright (c) 2026 Dan Regima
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
 * is created per network connection. The socket runs in 9P framing
 * mode (act_as_9p()), and overrides get_protocol_line() to read
 * complete 9P frames; OnLine() receives one complete raw 9P frame
 * at a time.
 */
class NineServer : public ServerSocket
{
private:
	Handle _hcsn;
	// Declared before _session: the session (whose fids hold nodes
	// handed out by the index) must be destroyed first.
	plan9::AtomFsIndexPtr _index;
	std::unique_ptr<plan9::NineSession> _session;

protected:
	virtual void OnConnection(void);
	virtual void OnLine(const std::string&);

	// Read a single size-prefixed binary 9P2000 message.
	virtual std::string get_protocol_line(asio::streambuf&);

	// 9P sockets are never probed: any unsolicited bytes would
	// corrupt the length-prefixed message stream and desynchronize
	// the client.
	virtual void idle_probe(void);

public:
	NineServer(const Handle&, SocketManager*);
	~NineServer();

}; // class

/** @}*/
}  // namespace

#endif // _OPENCOG_NINE_SERVER_H
