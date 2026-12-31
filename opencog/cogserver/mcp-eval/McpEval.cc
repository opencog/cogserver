/**
 * McpEval.cc
 *
 * MCP protocol evaluator
 *
 * Copyright (c) 2008, 2014, 2015, 2020, 2021, 2022 Linas Vepstas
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

#include <chrono>
#include <ctime>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <json/json.h>

#include <opencog/util/Logger.h>
#include <opencog/cogserver/mcp-tools/McpPlugin.h>
#include <opencog/cogserver/mcp-tools/McpPlugAtomSpace.h>
#include <opencog/cogserver/mcp-tools/McpPlugEcho.h>
#include "McpEval.h"

using namespace opencog;
using namespace std::chrono_literals;

McpEval::McpEval(const AtomSpacePtr& asp)
	: GenericEval(), _atomspace(asp)
{
	_started = false;
	_done = false;
	_headers_http = false;
	_last_modern = false;

	// Install the built-in plugins once, at creation. They used to be
	// re-registered on every get_evaluator() call, which duplicated the
	// whole tool list on each request.
	register_plugin(std::make_shared<McpPlugEcho>());
	register_plugin(std::make_shared<McpPlugAtomSpace>(asp.get()));
}

// Helper function to convert Json::Value to compact string
static std::string json_to_string(const Json::Value& value) {
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    return Json::writeString(builder, value);
}

/* ============================================================== */
/**
 * MCP protocol version handling.
 *
 * kSupportedVersions lists the protocol revisions this server
 * implements, newest first: the modern 2026-07-28 revision (stateless,
 * per-request _meta envelopes, no handshake) and the legacy 2025-06-18
 * initialize-handshake revision. A dual-era server picks its behavior
 * from how the client opens: a request carrying the modern _meta
 * envelope is served per 2026-07-28; an initialize handshake selects
 * legacy semantics.
 */
static const std::vector<std::string> kSupportedVersions{"2026-07-28", "2025-06-18"};

// The first modern-era protocol revision. ISO-8601 date strings sort
// correctly under plain string comparison, so a requested version at
// or beyond this is a modern-era request.
static const std::string kModernEraStart = "2026-07-28";

static const char* const kServerName = "CogServer MCP";
static const char* const kServerVersion = "0.4.0";
static const char* const kServerInstructions =
	"The CogServer MCP provides access to a live, running instance of the "
	"AtomSpace. It allows the MCP client to view and manipulate the contents "
	"of the AtomSpace. This includes creating and deleting Atoms, changing "
	"the Values attached to them, running the executable Atoms, and sending "
	"messages to those Atoms that implement an Object interface.";

// Reserved _meta keys the modern era uses for per-request and
// per-response protocol fields.
static const std::string kMetaProtocolVersion =
	"io.modelcontextprotocol/protocolVersion";
static const std::string kMetaClientCapabilities =
	"io.modelcontextprotocol/clientCapabilities";
static const std::string kMetaServerInfo =
	"io.modelcontextprotocol/serverInfo";

// A protocol revision is a YYYY-MM-DD date string.
static bool is_protocol_version_string(const std::string& version)
{
	if (10 != version.size()) return false;
	for (size_t i = 0; i < 10; i++)
	{
		if (4 == i || 7 == i)
		{
			if ('-' != version[i]) return false;
		}
		else if (0 == isdigit(static_cast<unsigned char>(version[i]))) return false;
	}
	return true;
}

static bool is_supported_version(const std::string& version)
{
	return std::find(kSupportedVersions.begin(), kSupportedVersions.end(), version)
	       != kSupportedVersions.end();
}

static Json::Value supported_versions_array(void)
{
	Json::Value versions(Json::arrayValue);
	for (const auto& version : kSupportedVersions) versions.append(version);
	return versions;
}

// Extract the protocol version requested by an initialize call.
// The classic shape carries it as params.protocolVersion (a string);
// newer clients may instead carry a params.protocols array whose
// entries are plain version strings or {protocolVersion} objects.
// Accept both shapes defensively. Returns "" if no version is named.
static std::string requested_protocol_version(const Json::Value& params)
{
	if (params.isMember("protocolVersion") && params["protocolVersion"].isString())
		return params["protocolVersion"].asString();

	if (params.isMember("protocols") && params["protocols"].isArray())
	{
		const Json::Value& protocols = params["protocols"];
		for (Json::ArrayIndex i = 0; i < protocols.size(); i++)
		{
			const Json::Value& entry = protocols[i];
			if (entry.isString()) return entry.asString();
			if (entry.isObject() &&
			    entry.isMember("protocolVersion") &&
			    entry["protocolVersion"].isString())
				return entry["protocolVersion"].asString();
		}
	}
	return "";
}

// The latest legacy-era revision we implement. kSupportedVersions is
// newest-first, so this is the first entry below the modern era.
static std::string latest_legacy_version(void)
{
	for (const auto& version : kSupportedVersions)
		if (version < kModernEraStart) return version;
	return kSupportedVersions.back();
}

// Shape a successful result for the modern era: every result carries
// resultType, servers SHOULD identify themselves in the result _meta,
// and the cacheable methods carry ttlMs/cacheScope. Legacy-era results
// keep their bare shape; clients treat a missing resultType as
// "complete", so nothing must be added to them.
static void shape_modern_result(const std::string& method, Json::Value& response)
{
	if (!response.isMember("result")) return;
	Json::Value& result = response["result"];
	result["resultType"] = "complete";
	result["_meta"][kMetaServerInfo]["name"] = kServerName;
	result["_meta"][kMetaServerInfo]["version"] = kServerVersion;

	// The cacheable methods (server/discover, tools/list,
	// resources/list, resources/read) must carry the cache hints.
	// ttlMs 0 means "do not cache"; cacheScope private means shared
	// intermediaries must not cache. Both are schema-valid defaults.
	if (method == "server/discover" || method == "tools/list" ||
	    method == "resources/list" || method == "resources/read")
	{
		result["ttlMs"] = 0;
		result["cacheScope"] = "private";
	}
}

// SEP-2243 value encoding: a header value that cannot be represented
// safely as plain ASCII arrives as =?base64?<payload>?=, with the
// markers case-sensitive. Plain values are used as-is. Returns false
// on malformed base64.
static bool base64_decode_validate(const std::string& value, std::string& decoded)
{
	static const std::string prefix = "=?base64?";
	static const std::string suffix = "?=";

	if (value.size() <= prefix.size() + suffix.size() ||
	    value.compare(0, prefix.size(), prefix) != 0 ||
	    value.compare(value.size() - suffix.size(), suffix.size(), suffix) != 0)
	{
		decoded = value;
		return true;
	}

	// Padding may only appear at the very end.
	std::string body = value.substr(prefix.size(),
	                            value.size() - prefix.size() - suffix.size());
	size_t body_len = body.size();
	while (body_len > 0 && '=' == body[body_len - 1]) body_len--;
	body = body.substr(0, body_len);
	if (std::string::npos != body.find('=')) return false;

	// Reverse lookup, built per call (cheap; no shared mutable state).
	static const char alphabet[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	int reverse[256];
	for (int i = 0; i < 256; i++) reverse[i] = -1;
	for (int i = 0; i < 64; i++) reverse[(unsigned char)alphabet[i]] = i;

	decoded.clear();
	int buffer = 0;
	int bits = 0;
	for (char c : body)
	{
		int v = reverse[(unsigned char)c];
		if (v < 0) return false;
		buffer = (buffer << 6) | v;
		bits += 6;
		if (bits >= 8)
		{
			bits -= 8;
			decoded.push_back(static_cast<char>((buffer >> bits) & 0xFF));
		}
	}
	// Leftover padding residue (2 or 4 bits) is fine; a dangling 6-bit
	// group means the payload length is invalid.
	if (bits >= 6) return false;
	return true;
}

// Helper function to publish a resource file as MCP resource response
static bool publish_resource(const std::string& doc_base,
                              const std::string& uri,
                              const std::string& filename,
                              Json::Value& response)
{
	std::string doc_path = doc_base + filename;
	std::ifstream file(doc_path);
	if (!file.is_open()) {
		response["error"]["code"] = -32602;
		response["error"]["message"] = "Failed to read documentation file: " + doc_path;
		return false;
	}

	std::stringstream buffer;
	buffer << file.rdbuf();
	file.close();

	Json::Value content;
	content["uri"] = uri;
	content["mimeType"] = "text/markdown";
	content["text"] = buffer.str();
	response["result"]["contents"] = Json::arrayValue;
	response["result"]["contents"].append(content);
	return true;
}

McpEval::~McpEval()
{
}

void McpEval::set_request_headers(bool http, const std::string& protocol_version,
                                  const std::string& method, const std::string& name)
{
	_headers_http = http;
	_header_protocol_version = protocol_version;
	_header_method = method;
	_header_name = name;
}

// The HTTP status for a result just produced by eval_expr. The MCP
// spec requires protocol errors to map to HTTP client-error statuses:
// -32020 (HeaderMismatch), -32021 (MissingRequiredClientCapability)
// and -32022 (UnsupportedProtocolVersion) are 400 Bad Request;
// -32601 (MethodNotFound) is 404 Not Found, but only for a
// modern-classified request - a legacy request keeps the historical
// 200. A success, or an error with no mapping, is 200.
int McpEval::http_status_for(const std::string& result) const
{
	Json::Value reply;
	Json::CharReaderBuilder reader_builder;
	std::unique_ptr<Json::CharReader> reader(reader_builder.newCharReader());
	std::string errors;

	if (!reader->parse(result.c_str(), result.c_str() + result.length(),
	                   &reply, &errors))
	{
		return 200;
	}

	if (!reply.isObject() || !reply.isMember("error") ||
	    !reply["error"].isObject() || !reply["error"].isMember("code") ||
	    !reply["error"]["code"].isIntegral())
	{
		return 200;
	}

	int code = reply["error"]["code"].asInt();
	switch (code)
	{
		case -32020:
		case -32021:
		case -32022:
			return 400;
		case -32601:
			return _last_modern ? 404 : 200;
		default:
			return 200;
	}
}

/* ============================================================== */
/**
 * Evaluate MCP commands.
 */
void McpEval::eval_expr(const std::string &expr)
{
	if (0 == expr.size()) return;
	if (0 == expr.compare("\n")) return;

	logger().debug("[McpEval] received %s", expr.c_str());

	// Per JSON-RPC 2.0, a request without an id is a notification,
	// and notifications must never receive a response, not even an
	// error reply. Track this across every response-producing exit,
	// including the exception handlers.
	bool is_notification = false;
	try
	{
		Json::Value request;
		Json::CharReaderBuilder reader_builder;
		std::unique_ptr<Json::CharReader> reader(reader_builder.newCharReader());
		std::string errors;

		if (!reader->parse(expr.c_str(), expr.c_str() + expr.length(), &request, &errors)) {
			Json::Value error_response;
			error_response["jsonrpc"] = "2.0";
			error_response["id"] = Json::Value::null;
			error_response["error"]["code"] = -32700;
			error_response["error"]["message"] = "Parse error: " + errors;
			_result = json_to_string(error_response) + "\n";
			_done = true;
			return;
		}

		if (!request.isObject() ||
		    !request.isMember("jsonrpc") ||
		    !request["jsonrpc"].isString() ||
		    request["jsonrpc"].asString() != "2.0")
		{
			Json::Value error_response;
			error_response["jsonrpc"] = "2.0";
			error_response["id"] = Json::Value::null;
			error_response["error"]["code"] = -32600;
			error_response["error"]["message"] = "Invalid Request - missing jsonrpc 2.0";
			_result = json_to_string(error_response) + "\n";
			_done = true;
			return;
		}

		// A valid Request object must have a string method. Only after
		// the envelope has been validated may the absence of an id be
		// given notification semantics.
		if (!request.isMember("method") || !request["method"].isString())
		{
			Json::Value error_response;
			error_response["jsonrpc"] = "2.0";
			error_response["id"] = request.isMember("id") ?
				request["id"] : Json::Value::null;
			error_response["error"]["code"] = -32600;
			error_response["error"]["message"] = "Invalid Request - missing method";
			_result = json_to_string(error_response) + "\n";
			_done = true;
			return;
		}

		std::string method = request["method"].asString();
		Json::Value params = request.isMember("params") ? request["params"] : Json::objectValue;
		Json::Value id = request.isMember("id") ? request["id"] : Json::Value::null;
		is_notification = !request.isMember("id");

		logger().debug("[McpEval] method %s", method.c_str());
		Json::Value response;
		response["jsonrpc"] = "2.0";
		response["id"] = id;

		// -------------------------------------------------------------
		// Era classification: a request carrying a _meta envelope is a
		// modern-era (2026-07-28) request and is served statelessly per
		// that revision; a request without one takes the legacy
		// initialize-handshake path. (The MCP-Protocol-Version header
		// cross-check belongs to the HTTP layer.)
		// -------------------------------------------------------------
		bool modern_request = params.isMember("_meta");
		_last_modern = modern_request;
		if (modern_request)
		{
			const Json::Value& meta = params["_meta"];
			bool bad_envelope = false;
			std::string bad_message;
			std::string unsupported_version;

			if (!meta.isObject())
			{
				bad_envelope = true;
				bad_message = "_meta must be an object";
			}
			else if (!meta.isMember(kMetaProtocolVersion) ||
			         !meta[kMetaProtocolVersion].isString())
			{
				bad_envelope = true;
				bad_message = "_meta is missing " + kMetaProtocolVersion;
			}
			else if (!is_protocol_version_string(meta[kMetaProtocolVersion].asString()))
			{
				bad_envelope = true;
				bad_message = kMetaProtocolVersion + " is malformed";
			}
			else if (!is_supported_version(meta[kMetaProtocolVersion].asString()))
			{
				unsupported_version = meta[kMetaProtocolVersion].asString();
			}
			else if (!meta.isMember(kMetaClientCapabilities) ||
			         !meta[kMetaClientCapabilities].isObject())
			{
				bad_envelope = true;
				bad_message = "_meta is missing " + kMetaClientCapabilities;
			}

			if (bad_envelope || !unsupported_version.empty())
			{
				// Notifications never get a reply, even on error.
				if (is_notification)
				{
					_result = "";
					_done = true;
					return;
				}

				if (!unsupported_version.empty())
				{
					response["error"]["code"] = -32022;
					response["error"]["message"] = "Unsupported protocol version";
					response["error"]["data"]["requested"] = unsupported_version;
					response["error"]["data"]["supported"] = supported_versions_array();
				}
				else
				{
					response["error"]["code"] = -32602;
					response["error"]["message"] = "Invalid params: " + bad_message;
				}

				logger().debug("[McpEval] replying: %s", json_to_string(response).c_str());
				_result = json_to_string(response) + "\n";
				_done = true;
				return;
			}

			// Method registry precedence: initialize and ping are
			// legacy-era methods; they are not in the modern registry,
			// so they answer method-not-found before anything else.
			if (method == "initialize" || method == "ping")
			{
				if (is_notification)
				{
					_result = "";
					_done = true;
					return;
				}

				response["error"]["code"] = -32601;
				response["error"]["message"] = "Method not found: " + method;
				logger().debug("[McpEval] replying: %s", json_to_string(response).c_str());
				_result = json_to_string(response) + "\n";
				_done = true;
				return;
			}

			// SEP-2243 standard headers: required on plain HTTP, and
			// cross-checked against the body. Other transports carry
			// no headers; the rules apply only when http=true.
			if (_headers_http)
			{
				std::string declared_version = meta[kMetaProtocolVersion].asString();
				std::string mismatch;

				if (_header_protocol_version.empty())
				{
					mismatch = "MCP-Protocol-Version header missing";
				}
				else if (_header_protocol_version != declared_version)
				{
					mismatch = "MCP-Protocol-Version header value '" +
						_header_protocol_version + "' does not match body value '" +
						declared_version + "'";
				}
				else if (_header_method.empty())
				{
					mismatch = "Mcp-Method header missing";
				}
				else if (_header_method != method)
				{
					mismatch = "Mcp-Method header value '" + _header_method +
						"' does not match body value '" + method + "'";
				}
				else if ("tools/call" == method || "resources/read" == method)
				{
					std::string body_name;
					if ("tools/call" == method)
					{
						body_name = (params.isMember("name") && params["name"].isString()) ?
							params["name"].asString() : "";
					}
					else
					{
						body_name = (params.isMember("uri") && params["uri"].isString()) ?
							params["uri"].asString() : "";
					}

					std::string header_name;
					if (_header_name.empty())
					{
						mismatch = "Mcp-Name header missing";
					}
					else if (!base64_decode_validate(_header_name, header_name))
					{
						mismatch = "Mcp-Name header value is not valid";
					}
					else if (header_name != body_name)
					{
						mismatch = "Mcp-Name header value '" + _header_name +
							"' does not match body value '" + body_name + "'";
					}
				}

				if (!mismatch.empty())
				{
					// Notifications never get a reply, even on error.
					if (is_notification)
					{
						_result = "";
						_done = true;
						return;
					}

					response["error"]["code"] = -32020;
					response["error"]["message"] = "Header mismatch: " + mismatch;
					logger().debug("[McpEval] replying: %s", json_to_string(response).c_str());
					_result = json_to_string(response) + "\n";
					_done = true;
					return;
				}
			}
		}

		if (method == "initialize") {
			// Legacy handshake version negotiation: the handshake can
			// only speak legacy-era revisions, so it serves the latest
			// legacy revision we implement, echoing the request when we
			// speak exactly that revision (the shape 2024/2025 clients
			// always saw; clients accept a lower version). A malformed
			// version names no revision and gets the definitive
			// UnsupportedProtocolVersion verdict. (A modern-era revision
			// declared through the handshake is downgraded the same way:
			// modern requests arrive with a _meta envelope instead, and
			// an initialize under a modern envelope is rejected as
			// method-not-found in the era classification above.)
			std::string requested = requested_protocol_version(params);

			if (!requested.empty() && !is_protocol_version_string(requested))
			{
				response["error"]["code"] = -32022;
				response["error"]["message"] = "Unsupported protocol version";
				response["error"]["data"]["requested"] = requested;
				response["error"]["data"]["supported"] = supported_versions_array();
			}
			else
			{
				response["result"]["protocolVersion"] =
					(requested < kModernEraStart && is_supported_version(requested)) ?
					requested : latest_legacy_version();

				// Indicate that we support tools by including the capability
				// The MCP spec states that presence of the key indicates support
				// An empty object {} means basic support without advanced features
				Json::Value toolsCapability;
				toolsCapability["listChanged"] = false;  // We don't support dynamic tool changes
				response["result"]["capabilities"]["tools"] = toolsCapability;

				// Indicate that we support resources for documentation
				Json::Value resourcesCapability;
				resourcesCapability["subscribe"] = false;  // No live updates for docs
				resourcesCapability["listChanged"] = false;  // Static resource list
				response["result"]["capabilities"]["resources"] = resourcesCapability;

				response["result"]["serverInfo"]["name"] = kServerName;
				response["result"]["serverInfo"]["version"] = kServerVersion;
				response["result"]["serverInfo"]["instructions"] = kServerInstructions;
			}
		} else if (method == "server/discover") {
			// Discovery: advertise the protocol revisions we support, our
			// capabilities, and our identity. Dual-era clients probe this
			// method to classify the server's era: only legacy revisions
			// are listed, so a probing client finds no modern overlap and
			// falls back to the initialize handshake.
			response["result"]["resultType"] = "complete";
			response["result"]["supportedVersions"] = supported_versions_array();

			Json::Value toolsCapability;
			toolsCapability["listChanged"] = false;
			response["result"]["capabilities"]["tools"] = toolsCapability;

			Json::Value resourcesCapability;
			resourcesCapability["subscribe"] = false;
			resourcesCapability["listChanged"] = false;
			response["result"]["capabilities"]["resources"] = resourcesCapability;

			response["result"]["_meta"]["io.modelcontextprotocol/serverInfo"]["name"] =
				kServerName;
			response["result"]["_meta"]["io.modelcontextprotocol/serverInfo"]["version"] =
				kServerVersion;
			response["result"]["instructions"] = kServerInstructions;
		} else if (method == "notifications/initialized" or
		           method == "initialized") {
			// Notifications (requests without id) must not get a
			// response, per the JSON-RPC spec. Strict MCP clients
			// (e.g. Google Antigravity) reject the connection if a
			// response is sent. The HTTP transport handles the
			// empty result by replying "202 Accepted" (see
			// WebServer::OnLine), per the MCP Streamable HTTP spec.
			if (is_notification) {
				_result = "";
				_done = true;
				return;
			}
			// An id-bearing "initialized" is an ordinary JSON-RPC
			// call, not a notification; it must get a reply.
			response["error"]["code"] = -32600;
			response["error"]["message"] =
				"Invalid Request - initialized must be a notification";
		} else if (method == "notifications/cancelled") {
			// XXX FIXME .. the currently running tool should be killed.
			// To do this, the Mcpplugin API would need to get a new
			// kill method that would get called to do this. Later.
			// This method is supposed to not have any response.
			if (is_notification) {
				_result = "";
				_done = true;
				return;
			}
			response["error"]["code"] = -32600;
			response["error"]["message"] =
				"Invalid Request - cancelled must be a notification";
		} else if (method == "ping") {
			response["result"] = Json::objectValue;
		} else if (method == "tools/list") {
			Json::Value all_tools(Json::arrayValue);

			// Collect tools from all registered plugins
			for (const auto& plugin : _plugins) {
				std::string plugin_tools_json = plugin->get_tool_descriptions();
				Json::Value plugin_tools;
				Json::CharReaderBuilder builder;
				std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
				std::string errors;

				if (reader->parse(plugin_tools_json.c_str(),
				                  plugin_tools_json.c_str() + plugin_tools_json.length(),
				                  &plugin_tools, &errors)) {
					for (Json::ArrayIndex i = 0; i < plugin_tools.size(); ++i) {
						all_tools.append(plugin_tools[i]);
					}
				}
			}

			response["result"]["tools"] = all_tools;
		} else if (method == "resources/list") {
			Json::Value resources(Json::arrayValue);

			// Add the AtomSpace introduction document (shorter overview)
			Json::Value intro_resource;
			intro_resource["uri"] = "atomspace://docs/introduction";
			intro_resource["name"] = "AtomSpace Introduction";
			intro_resource["description"] = "Overview of the AtomSpace, Atoms, and basic concepts";
			intro_resource["mimeType"] = "text/markdown";
			resources.append(intro_resource);

			// Add the detailed AtomSpace guide (longer detailed guide)
			Json::Value guide_resource;
			guide_resource["uri"] = "atomspace://docs/atomspace-guide";
			guide_resource["name"] = "AtomSpace Detailed Guide";
			guide_resource["description"] = "Comprehensive guide to Atomese, the AtomSpace, and the CogServer";
			guide_resource["mimeType"] = "text/markdown";
			resources.append(guide_resource);

			// Add the CogServer MCP access guide
			Json::Value cogserver_resource;
			cogserver_resource["uri"] = "atomspace://docs/cogserver-mcp";
			cogserver_resource["name"] = "CogServer and MCP Access";
			cogserver_resource["description"] = "How to access the CogServer, MCP tools, port numbers, and documentation locations";
			cogserver_resource["mimeType"] = "text/markdown";
			resources.append(cogserver_resource);

			// Add Atom Types reference
			Json::Value atomtypes_resource;
			atomtypes_resource["uri"] = "atomspace://docs/atom-types";
			atomtypes_resource["name"] = "Atom Types Reference";
			atomtypes_resource["description"] = "Comprehensive reference for 170+ Atom types organized by functional category";
			atomtypes_resource["mimeType"] = "text/markdown";
			resources.append(atomtypes_resource);

			// Add Creating Atoms guide
			Json::Value createatom_resource;
			createatom_resource["uri"] = "atomspace://docs/create-atom";
			createatom_resource["name"] = "Creating Atoms Guide";
			createatom_resource["description"] = "Guide for creating Nodes and Links in the AtomSpace";
			createatom_resource["mimeType"] = "text/markdown";
			resources.append(createatom_resource);

			// Add Designing Structures guide
			Json::Value designing_resource;
			designing_resource["uri"] = "atomspace://docs/designing-structures";
			designing_resource["name"] = "Designing Structures Guide";
			designing_resource["description"] = "Guide for designing data structures in Atomese: global uniqueness, avoiding IDs, Atomese vs programming languages";
			designing_resource["mimeType"] = "text/markdown";
			resources.append(designing_resource);

			// Add Query AtomSpace guide
			Json::Value query_resource;
			query_resource["uri"] = "atomspace://docs/query-atom";
			query_resource["name"] = "Querying the AtomSpace";
			query_resource["description"] = "Guide for querying and exploring the AtomSpace effectively";
			query_resource["mimeType"] = "text/markdown";
			resources.append(query_resource);

			// Add Working with Values guide
			Json::Value values_resource;
			values_resource["uri"] = "atomspace://docs/working-with-values";
			values_resource["name"] = "Working with Values";
			values_resource["description"] = "Guide for working with Values and key-value pairs";
			values_resource["mimeType"] = "text/markdown";
			resources.append(values_resource);

			// Add Pattern Matching guide
			Json::Value pattern_resource;
			pattern_resource["uri"] = "atomspace://docs/pattern-matching";
			pattern_resource["name"] = "Pattern Matching Guide";
			pattern_resource["description"] = "Guide for using MeetLink and QueryLink to search the AtomSpace with patterns";
			pattern_resource["mimeType"] = "text/markdown";
			resources.append(pattern_resource);

			// Add Advanced Pattern Matching guide
			Json::Value advanced_pattern_resource;
			advanced_pattern_resource["uri"] = "atomspace://docs/advanced-pattern-matching";
			advanced_pattern_resource["name"] = "Advanced Pattern Matching";
			advanced_pattern_resource["description"] = "Guide for using AbsentLink, ChoiceLink, AlwaysLink, and GroupLink in sophisticated queries";
			advanced_pattern_resource["mimeType"] = "text/markdown";
			resources.append(advanced_pattern_resource);

			// Add Streams guide
			Json::Value streams_resource;
			streams_resource["uri"] = "atomspace://docs/streams";
			streams_resource["name"] = "Working with Streams";
			streams_resource["description"] = "Comprehensive guide for creating and processing data streams: FormulaStream, FutureStream, FlatStream, FilterLink, DrainLink";
			streams_resource["mimeType"] = "text/markdown";
			resources.append(streams_resource);

			// Add Using Storage guide
			Json::Value storage_resource;
			storage_resource["uri"] = "atomspace://docs/using-storage";
			storage_resource["name"] = "Using StorageNodes";
			storage_resource["description"] = "Guide for using StorageNodes to persist Atoms to databases and remote systems";
			storage_resource["mimeType"] = "text/markdown";
			resources.append(storage_resource);

			response["result"]["resources"] = resources;
		} else if (method == "resources/read") {
			std::string uri = params.isMember("uri") ? params["uri"].asString() : "";

			// Use the CMAKE install prefix for the documentation path
			std::string doc_base = std::string(PROJECT_INSTALL_PREFIX) + "/share/cogserver/mcp/";

			if (uri == "atomspace://docs/introduction") {
				publish_resource(doc_base, uri, "AtomSpace-Overview.md", response);
			} else if (uri == "atomspace://docs/atomspace-guide") {
				publish_resource(doc_base, uri, "AtomSpace-Details.md", response);
			} else if (uri == "atomspace://docs/cogserver-mcp") {
				publish_resource(doc_base, uri, "CogServer-Resource.md", response);
			} else if (uri == "atomspace://docs/atom-types") {
				publish_resource(doc_base, uri, "AtomTypes-Resource.md", response);
			} else if (uri == "atomspace://docs/create-atom") {
				publish_resource(doc_base, uri, "CreateAtom-Resource.md", response);
			} else if (uri == "atomspace://docs/designing-structures") {
				publish_resource(doc_base, uri, "DesigningStructures-Resource.md", response);
			} else if (uri == "atomspace://docs/query-atom") {
				publish_resource(doc_base, uri, "QueryAtom-Resource.md", response);
			} else if (uri == "atomspace://docs/working-with-values") {
				publish_resource(doc_base, uri, "WorkingWithValues-Resource.md", response);
			} else if (uri == "atomspace://docs/pattern-matching") {
				publish_resource(doc_base, uri, "PatternMatching-Resource.md", response);
			} else if (uri == "atomspace://docs/advanced-pattern-matching") {
				publish_resource(doc_base, uri, "AdvancedPatternMatching-Resource.md", response);
			} else if (uri == "atomspace://docs/streams") {
				publish_resource(doc_base, uri, "Streams-Resource.md", response);
			} else if (uri == "atomspace://docs/using-storage") {
				publish_resource(doc_base, uri, "UsingStorage.md", response);
			} else {
				response["error"]["code"] = -32602;
				response["error"]["message"] = "Resource not found: " + uri;
			}
		} else if (method == "tools/call") {
			std::string tool_name = params.isMember("name") ? params["name"].asString() : "";
			Json::Value arguments = params.isMember("arguments") ? params["arguments"] : Json::objectValue;

			// Find the plugin that handles this tool
			auto it = _tool_to_plugin.find(tool_name);
			if (it != _tool_to_plugin.end()) {
				// Invoke the tool through the plugin
				std::string arguments_json = json_to_string(arguments);
				std::string tool_result_json;

				// Catch exceptions from tool execution and convert to MCP error format
				try {
					tool_result_json = it->second->invoke_tool(tool_name, arguments_json);
				} catch (const std::exception& e) {
					// Notifications never get a reply, even on error.
					if (is_notification) {
						_result = "";
						_done = true;
						return;
					}

					// Convert exception to MCP content format error
					// Per MCP spec: tool execution errors use {"content": [...], "isError": true}
					Json::Value error_content;
					Json::Value content_item;
					content_item["type"] = "text";
					content_item["text"] = e.what();
					error_content["content"].append(content_item);
					error_content["isError"] = true;
					response["result"] = error_content;

					// A tool error is still a result: shape it for the
					// modern era when that is the era in use.
					if (modern_request) shape_modern_result(method, response);

					logger().debug("[McpEval] replying: %s", json_to_string(response).c_str());
					_result = json_to_string(response) + "\n";
					_done = true;
					return;
				}

				Json::Value tool_result;
				Json::CharReaderBuilder builder;
				std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
				std::string errors;

				if (reader->parse(tool_result_json.c_str(),
				                  tool_result_json.c_str() + tool_result_json.length(),
				                  &tool_result, &errors)) {
					// Per MCP spec: tool execution results (including errors) go in "result"
					// Tool errors use {"content": [...], "isError": true} format
					// Only JSON-RPC protocol errors use "error" field
					response["result"] = tool_result;
				} else {
					response["error"]["code"] = -32700;
					response["error"]["message"] = "Failed to parse tool result";
				}
			} else {
				response["error"]["code"] = -32601;
				response["error"]["message"] = "Tool not found: " + tool_name;
			}
		} else {
			response["error"]["code"] = -32601;
			response["error"]["message"] = "Method not found: " + method;
		}

		// Per JSON-RPC 2.0, notifications (requests without an id)
		// must never receive a response, not even an error reply.
		if (is_notification) {
			_result = "";
			_done = true;
			return;
		}

		// Modern-era results carry resultType and the server identity;
		// legacy-era results keep their bare shape.
		if (modern_request) shape_modern_result(method, response);

		logger().debug("[McpEval] replying: %s", json_to_string(response).c_str());

		// Trailing newline is mandatory; jsonrpc uses line discipline.
		_result = json_to_string(response) + "\n";
		_done = true;
	}
	catch (const std::exception& e)
	{
		// Notifications never get a reply, even on error.
		if (is_notification) {
			_result = "";
			_done = true;
			return;
		}

		Json::Value error_response;
		error_response["jsonrpc"] = "2.0";
		error_response["id"] = Json::Value::null;
		error_response["error"]["code"] = -32700;
		error_response["error"]["message"] = "Parse error: " + std::string(e.what());
		logger().debug("[McpEval] error reply: %s", json_to_string(error_response).c_str());
		_result = json_to_string(error_response) + "\n";
		_done = true;
	}
}

std::string McpEval::poll_result()
{
	if (_done) {
		_done = false;
		return _result;
	}

	return "";
}

void McpEval::begin_eval()
{
	_done = false;
	_last_modern = false;
}

/* ============================================================== */

/**
 * interrupt() - convert user's control-C at keyboard into exception.
 */
void McpEval::interrupt(void)
{
	_done = true;
	_started = false;
	_caught_error = true;
}

/* ============================================================== */

/**
 * Register a plugin to provide MCP tools
 */
void McpEval::register_plugin(std::shared_ptr<McpPlugin> plugin)
{
	if (!plugin) return;

	_plugins.push_back(plugin);

	// Map each tool to its plugin
	std::string tools_json = plugin->get_tool_descriptions();
	Json::Value tools;
	Json::CharReaderBuilder builder;
	std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
	std::string errors;

	if (reader->parse(tools_json.c_str(), tools_json.c_str() + tools_json.length(), &tools, &errors)) {
		for (Json::ArrayIndex i = 0; i < tools.size(); ++i) {
			std::string tool_name = tools[i]["name"].asString();
			_tool_to_plugin[tool_name] = plugin;
		}
	}
}

/**
 * Unregister a plugin
 */
void McpEval::unregister_plugin(std::shared_ptr<McpPlugin> plugin)
{
	if (!plugin) return;

	// Remove from plugins list
	_plugins.erase(
		std::remove(_plugins.begin(), _plugins.end(), plugin),
		_plugins.end()
	);

	// Remove tool mappings
	auto it = _tool_to_plugin.begin();
	while (it != _tool_to_plugin.end()) {
		if (it->second == plugin) {
			it = _tool_to_plugin.erase(it);
		} else {
			++it;
		}
	}
}

/* ============================================================== */

// One evaluator per thread.  This allows multiple users to each
// have their own evaluator.
McpEval* McpEval::get_evaluator(const AtomSpacePtr& asp)
{
	static thread_local McpEval* evaluator = new McpEval(asp);

	// The plugins are installed by the McpEval constructor, once, when
	// this thread-local evaluator is first created.

	// The eval_dtor runs when this thread is destroyed.
	class eval_dtor {
		public:
		~eval_dtor() { delete evaluator; }
	};
	static thread_local eval_dtor killer;

	return evaluator;
}

/* ===================== END OF FILE ======================== */
