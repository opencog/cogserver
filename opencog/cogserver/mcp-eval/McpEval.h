/*
 * McpEval.h
 *
 * Stub for an MCP evaluator
 * Copyright (c) 2008, 2013, 2014, 2020, 2021, 2022 Linas Vepstas <linas@linas.org>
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

#ifndef _OPENCOG_MCP_EVAL_H
#define _OPENCOG_MCP_EVAL_H

#include <string>
#include <memory>
#include <unordered_map>
#include <vector>
#include <opencog/eval/GenericEval.h>
#include <opencog/atomspace/AtomSpace.h>
#include <opencog/cogserver/mcp-tools/McpPlugin.h>

/**
 * The McpEval class implements a the generic evaluator API for
 * for processing the MCP protocol.
 */

namespace opencog {
/** \addtogroup grp_server
 *  @{
 */

class McpEval : public GenericEval
{
	private:
		McpEval(const AtomSpacePtr&);
		bool _started;
		bool _done;
		std::string _result;
		AtomSpacePtr _atomspace;

		// Plugin management
		std::vector<std::shared_ptr<McpPlugin>> _plugins;
		std::unordered_map<std::string, std::shared_ptr<McpPlugin>> _tool_to_plugin;

		// SEP-2243 per-request header state (see set_request_headers).
		bool _headers_http;
		std::string _header_protocol_version;
		std::string _header_method;
		std::string _header_name;

		// Era of the request being evaluated (see http_status_for).
		bool _last_modern;

	public:
		virtual ~McpEval();
		virtual std::string get_name(void) const { return "McpEval"; }

		virtual void begin_eval(void);
		virtual void eval_expr(const std::string&);
		virtual std::string poll_result(void);

		virtual void interrupt(void);

		// Set the per-request HTTP header values (SEP-2243 standard
		// headers). The provider calls this before each request is
		// evaluated. http=false means the request did not arrive over
		// plain HTTP (telnet console, websocket frames, raw-TCP MCP
		// port), where the header rules do not apply.
		void set_request_headers(bool http, const std::string& protocol_version,
		                         const std::string& method, const std::string& name);

		// The HTTP status for a result just produced by eval_expr:
		// JSON-RPC protocol errors map to HTTP client-error statuses
		// per the MCP spec. The provider calls this after evaluation.
		int http_status_for(const std::string& result) const;

		// Plugin registration
		void register_plugin(std::shared_ptr<McpPlugin> plugin);
		void unregister_plugin(std::shared_ptr<McpPlugin> plugin);

		// Return per-thread, per-atomspace singleton
		static McpEval* get_evaluator(const AtomSpacePtr&);
};

/** @}*/
}

#endif // _OPENCOG_MCP_EVAL_H
