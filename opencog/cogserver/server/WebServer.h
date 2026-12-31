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

#include <opencog/network/ServerSocket.h>
#include <opencog/network/EvalProvider.h>
#include <opencog/cogserver/server/CogServer.h>

namespace opencog
{
class GenericEval;
/** \addtogroup grp_server
 *  @{
 */

/**
 * This class implements a super-simple WebSockets server.
 * The protocol handling is in class ServerSocket; this class
 * provides the glue: routing the URL to an eval provider, and
 * shaping the HTTP replies.
 */
class WebServer : public ServerSocket
{
private:
	CogServer& _cserver;

	// Evaluator provider for this connection, resolved when the
	// connection is opened; lines and frames are evaluated through it.
	std::unique_ptr<EvalProvider> _provider;

	// HTTP handshake state.
	bool _got_first_line;
	bool _got_http_header;
	bool _got_websock_header;
	std::string _webkey;
	size_t _content_length;
	std::string _host_header;  // Host header from HTTP request
	std::string _url;

	// Every header line of the current request, for the provider
	// hand-off (begin_request). Cleared per request.
	HeaderMap _request_headers;

	// Parse the request line and headers; complete the handshake.
	void HandshakeLine(const std::string&);

	// Read _content_length bytes from the socket.
	std::string get_http_body(asio::streambuf&);

	// Read one protocol message: websocket frames when in frame I/O
	// mode, plain lines otherwise, with carriage returns stripped.
	virtual std::string get_protocol_line(asio::streambuf&);

	// Read a newline-delimited line from the socket.
	std::string get_plain_line(asio::streambuf&);

	// Read one websocket frame (text data).
	std::string get_websocket_line(void);

	// Decode the length and data of one websocket frame.
	std::string get_websocket_data(void);

	// Send a string as a websocket frame.
	void send_websocket(const std::string&);

	// Send a WebSocket pong message.
	void send_websocket_pong(void);

	// Evaluate one line (or websocket frame) with the given evaluator,
	// synchronously, on the calling thread, and return the result.
	std::string eval_line(GenericEval* eval, const std::string& line);

protected:
	virtual void OnConnection(void);
	virtual void OnLine (const std::string&);
	virtual void idle_probe(void);

	std::string html_stats(void);
	std::string favicon(void);
#ifdef HAVE_MCP
	std::string oauth_protected_resource(void);
	std::string oauth_authorization_server(void);
	std::string oauth_register_not_required(void);
#endif

	// Send with HTTP headers for shell output
	void SendWithHeader(const std::string& msg, const std::string& content_type, int status);
public:
    WebServer(const Handle&, CogServer&, SocketManager*);
    ~WebServer();

}; // class

/** @}*/
}  // namespace

#endif // _OPENCOG_WEB_SERVER_H
