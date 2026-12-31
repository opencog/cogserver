/*
 * opencog/cogserver/server/MCPServer.h
 *
 * Copyright (C) 2025 Linas Vepstas
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef _OPENCOG_MCP_SERVER_H
#define _OPENCOG_MCP_SERVER_H

#include <string>

#include <opencog/network/ServerSocket.h>
#include <opencog/cogserver/mcp-eval/McpEval.h>

namespace opencog
{
/** \addtogroup grp_server
 *  @{
 */

/**
 * This class implements a simple Model Context Protocol MCP server.
 */
class MCPServer : public ServerSocket
{
private:
	Handle _hcsn;
	McpEval* _eval;

protected:
	virtual void OnConnection(void);
	virtual void OnLine (const std::string&);

	// Read the MCP protocol's messages: newline-terminated
	// JSON-RPC lines.
	virtual std::string get_protocol_line(asio::streambuf&);

public:
    MCPServer(const Handle&, SocketManager*);
    ~MCPServer();

}; // class

/** @}*/
}  // namespace

#endif // _OPENCOG_MCP_SERVER_H
