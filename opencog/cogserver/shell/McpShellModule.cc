/*
 * McpShellModule.cc
 *
 * Simple MCP shell
 * Copyright (c) 2008, 2020, 2021 Linas Vepstas <linas@linas.org>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License v3 as
 * published by the Free Software Foundation and including the exceptions
 * at http://opencog.org/wiki/Licenses
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program; if not, write to:
 * Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include <opencog/util/Logger.h>
#include <opencog/util/oc_assert.h>
#include <opencog/cogserver/atoms/CogServerNode.h>
#include <opencog/cogserver/server/Module.h>
#include <opencog/cogserver/server/Request.h>
#include <opencog/network/ConsoleSocket.h>
#include <opencog/cogserver/mcp-eval/McpEval.h>

#include "McpShell.h"
#include "ShellModule.h"

using namespace opencog;

DEFINE_SHELL_MODULE(McpShellModule);
DECLARE_MODULE(McpShellModule);

McpShellModule::McpShellModule(const Handle& hcsn) : Module(hcsn)
{
}

void McpShellModule::init(void)
{
	CogServerNodeCast(_hcsn)->registerRequest(shelloutRequest::info().id,
	                           &shelloutFactory);
}

McpShellModule::~McpShellModule()
{
	CogServerNodeCast(_hcsn)->unregisterRequest(shelloutRequest::info().id);
}

const RequestClassInfo&
McpShellModule::shelloutRequest::info(void)
{
	static const RequestClassInfo _cci("mcp",
		"Enter the MCP shell",
		"Usage: mcp [hush] [quiet]\n\n"
		"Enter the Model Context Protocol (MCP) shell. This shell provides\n"
		"a shell that implements MCP. It goes through the same MCP code as\n"
		"provided at the CogServer MCP port, the only difference being that\n"
		"this might be easier to use when debugging the MCP implementation\n"
		"by hand.\n\n"
		"Example usage: `{\"methods\":\"tools/list\",\"jsonrpc\":\"2.0\",\"id\":1}`\n"
		"will return all MCP tools currently available.\n"
		"By default, this prints a prompt. To get a shell without a prompt,\n"
		"say `mcp hush` or `mcp quiet`\n"
		"To exit the shell, send a ^D (ctrl-D) or a single . on a line by itself.\n",
		true, false);
	return _cci;
}

/**
 * Register this shell with the console.
 */
bool
McpShellModule::shelloutRequest::execute(void)
{
	ConsoleSocket *con = this->get_console();
	OC_ASSERT(con, "Invalid Request object");

	McpShell *sh = new McpShell(_cogserver.getHandle());
	sh->set_socket(con);

	if (!_parameters.empty())
	{
		bool hush = false;
		std::string &arg = _parameters.front();
		if (arg == "quiet" || arg == "hush") hush = true;
		sh->hush_prompt(hush);

		if (hush) { send(""); return true; }
	}

	std::string rv =
		"Entering MCP shell; use ^D or a single . on a "
		"line by itself to exit.\n" + sh->get_prompt();
	send(rv);
	return true;
}

// MCP results are JSON-RPC: application/json, and an empty result
// is a notification acknowledgement: 202 Accepted, no body (MCP
// Streamable HTTP). The provider also hands the SEP-2243 standard
// headers to McpEval, which cross-checks them against the body.
DECLARE_PROVIDER2(McpShellModule, McpEval, get_evaluator,
	virtual std::string get_content_type() const { return "application/json"; }
	virtual int get_status(const std::string& result) const
	{
		if (result.empty()) return 202;
		return McpEval::get_evaluator(AtomSpaceCast(_hcsn->getAtomSpace()))
			->http_status_for(result);
	}
	virtual void begin_request(const HeaderMap& headers, bool is_http););

// SEP-2243 standard headers: extract the ones MCP cross-checks and
// hand them to McpEval. Only plain-HTTP requests carry headers;
// websocket frames and the other transports skip the rules.
void McpEvalProvider::begin_request(const HeaderMap& headers, bool is_http)
{
	std::string version;
	std::string method;
	std::string name;
	HeaderMap::const_iterator it;
	it = headers.find("mcp-protocol-version");
	if (headers.end() != it) version = it->second;
	it = headers.find("mcp-method");
	if (headers.end() != it) method = it->second;
	it = headers.find("mcp-name");
	if (headers.end() != it) name = it->second;
	McpEval::get_evaluator(AtomSpaceCast(_hcsn->getAtomSpace()))
		->set_request_headers(is_http, version, method, name);
}

/* ===================== END OF FILE ============================ */
