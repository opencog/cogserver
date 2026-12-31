/*
 * opencog/cogserver/server/WebServer.h
 *
 * Copyright (C) 2022 Linas Vepstas
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef _OPENCOG_WEB_SERVER_H
#define _OPENCOG_WEB_SERVER_H

#include <memory>
#include <string>

#include <opencog/network/ConsoleSocket.h>
#include <opencog/network/EvalProvider.h>
#include <opencog/cogserver/server/CogServer.h>
#include <opencog/cogserver/server/Request.h>

namespace opencog
{
class GenericEval;
/** \addtogroup grp_server
 *  @{
 */

/**
 * This class implements a super-simple WebSockets server.
 * The actual WebSockets protocol is handled in class ServerSocket.
 * The shell handling is in class ConsoleSocket.
 * All that we do is provide some glue.
 */
class WebServer : public ConsoleSocket
{
private:
	CogServer& _cserver;
	Request* _request;

	// Evaluator provider for websocket connections, resolved when the
	// connection is opened; websocket frames are evaluated through it,
	// without a shell. Null for plain-HTTP connections.
	std::unique_ptr<EvalProvider> _provider;

	// Evaluate one line (or websocket frame) with the given evaluator,
	// synchronously, on the calling thread, and return the result.
	std::string eval_line(GenericEval* eval, const std::string& line);

protected:
	virtual void OnConnection(void);
	virtual void OnLine (const std::string&);

	std::string html_stats(void);
	std::string favicon(void);
#ifdef HAVE_MCP
	std::string oauth_protected_resource(void);
	std::string oauth_authorization_server(void);
	std::string oauth_register_not_required(void);
#endif

	// Send with HTTP headers for shell output
	void SendWithHeader(const std::string& msg, const std::string& content_type);
public:
    WebServer(const Handle&, CogServer&, SocketManager*);
    ~WebServer();

}; // class

/** @}*/
}  // namespace

#endif // _OPENCOG_WEB_SERVER_H
