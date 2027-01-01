/*
 * opencog/cogserver/server/WebServer.cc
 *
 * Copyright (C) 2022 Linas Vepstas
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifdef HAVE_OPENSSL

#include <cctype>
#include <string>
#include <openssl/sha.h>

#include <opencog/util/exceptions.h>
#include <opencog/util/Logger.h>
#include <opencog/util/misc.h>

#include <opencog/cogserver/server/CogServer.h>
#include <opencog/cogserver/server/PageServer.h>
#include <opencog/cogserver/server/WebServer.h>
#include <opencog/eval/GenericEval.h>

using namespace opencog;

WebServer::WebServer(const Handle&, CogServer& cs, SocketManager* mgr) :
	ServerSocket(mgr),
	_cserver(cs),
	_got_first_line(false),
	_got_http_header(false),
	_got_websock_header(false),
	_content_length(0),
	_host_header("")
{
}

WebServer::~WebServer()
{
	// Log this as 'debug' not 'info', due to nuisance websocket
	// traffic coming from systemd which pings it every 5 seconds.
	// Or maybe its the gnome dbus or soething like that.
	logger().debug("Closed WebSocket Shell");
}

// ==================================================================

// Evaluate one line (or websocket frame) with the given evaluator,
// synchronously, on the calling thread, and return the result.
std::string WebServer::eval_line(GenericEval* eval, const std::string& line)
{
	eval->begin_eval();
	eval->eval_expr(line);

	std::string result;
	std::string chunk;
	do {
		chunk = eval->poll_result();
		result += chunk;
	} while (!chunk.empty());

	return result;
}

// Called before any data is sent/received.
void WebServer::OnConnection(void)
{
	if (0 == _url.compare("/favicon.ico"))
	{
		Send(favicon());
		throw SilentException();
	}
	if (0 == _url.compare("/stats"))
	{
		Send(html_stats());
		throw SilentException();
	}

	// Handle the OAuth discovery endpoints.
	if (0 == _url.compare("/.well-known/oauth-protected-resource"))
	{
		Send(oauth_protected_resource());
		throw SilentException();
	}
	if (0 == _url.compare("/.well-known/oauth-authorization-server"))
	{
		Send(oauth_authorization_server());
		throw SilentException();
	}
	// Handle the OAuth registration endpoint.
	if (0 == _url.compare("/register"))
	{
		Send(oauth_register_not_required());
		throw SilentException();
	}

	// We expect the URL to have the form /json or /scm or
	// whatever, and, stripping away the leading slash, it
	// should be one of the supported commands.
	std::string cmdName = _url.substr(1);

	// Resolve the evaluator provider for the URL; OnLine
	// evaluates through it. URLs no module serves fall back
	// to PageServer.
	_provider.reset(_cserver.get_eval_provider(cmdName));
	if (nullptr == _provider)
	{
		logger().info("[WebServer] No eval provider for %s", _url.c_str());
		std::string response = PageServer::serve(_url);
		Send(response);
		throw SilentException();
	}

	// Hand the request's headers to the provider before any
	// evaluation; providers that inspect headers (MCP) read them
	// from there. A websocket upgrade carries no per-request
	// headers, so is_http is false for it.
	_provider->begin_request(_request_headers, not _got_websock_header);

	logger().debug("Opened %s %s",
		_got_websock_header ? "WebSocket" : "HTTP", cmdName.c_str());
}

// Called for each newline-terminated line received.
void WebServer::OnLine(const std::string& line)
{
	// Evaluate synchronously, on this connection's thread, through
	// the connection's provider.
	std::string result = eval_line(_provider->get_evaluator(), line);

	// WebSocket replies go out as bare frames; there are no
	// HTTP headers.
	if (_got_websock_header)
	{
		send_websocket(result);
		return;
	}

	// Plain HTTP: the provider shapes the reply — its content
	// type and the HTTP status for this result.
	SendWithHeader(result, _provider->get_content_type(),
	               _provider->get_status(result));
}

// ==================================================================

/// Given a char buffer of data (possibly including nulls)
/// return the base64 encoding of it.
// Found code blob on stackexchange from user Manuel Martinez.
static std::string base64_encode(unsigned char* buf, int len)
{
	std::string out;

	unsigned int val = 0;
	int valb = -6;
	for (int i=0; i<len; i++)
	{
		unsigned char c = buf[i];
		val = (val << 8) + c;
		valb += 8;
		while (valb >= 0)
		{
			out.push_back("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"[(val>>valb)&0x3F]);
			valb -= 6;
		}
	}
	if (valb > -6) out.push_back("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"[((val<<8)>>(valb+8))&0x3F]);
	while (out.size()%4) out.push_back('=');
	return out;
}

/// Given an input in base64, return the raw binary, stuffed into
/// a string.
// Found code blob on stackexchange from user Manuel Martinez.
static std::string base64_decode(const std::string &in)
{
	std::string out;

	std::vector<int> T(256,-1);
	for (int i=0; i<64; i++) T["ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"[i]] = i;

	int val=0, valb=-8;
	for (unsigned char c : in)
	{
		if (T[c] == -1) break;
		val = (val << 6) + T[c];
		valb += 6;
		if (valb >= 0)
		{
			out.push_back(char((val>>valb) & 0xFF));
			valb -= 8;
		}
	}
	return out;
}

/// Process the HTTP header and optionally perform the websockets
/// handshake. That is, listen for the HTTP header, and pick through
/// the various fields in it. If it has an `Upgrade: websocket` line in
/// it, then upgrade to websockets i.e. perform the magic-key exchange,
/// etc. Upon upgrade, the socket is ready to send and receive websocket
/// frames. Otherwise, treat the socket as an ordinary telnet-like
/// socket. In either case, the remaining I/O gets
/// routed to some shell handler, depending on the URL.
void WebServer::HandshakeLine(const std::string& line)
{
	// The very first HTTP line.
	if (not _got_first_line)
	{
		_got_first_line = true;

		if (0 == line.compare(0, 4, "GET "))
		{
			_url = line.substr(4, line.find(" ", 4) - 4);
		}
		else if (0 == line.compare(0, 5, "POST "))
		{
			_url = line.substr(5, line.find(" ", 5) - 5);
		}
		else
		{
			Send("HTTP/1.1 501 Not Implemented\r\n"
				"Server: CogServer\r\n"
				"\r\n");
			throw SilentException();
		}

		// Strip any query string or fragment off the request target:
		// _url is used for command routing, static-page lookup and
		// OAuth path matching, all of which expect the bare path.
		// MCP clients in particular probe with URLs like
		// /mcp?codemode=false, and the query string is not part of
		// the resource being addressed.
		size_t query_start = _url.find_first_of("?#");
		if (query_start != std::string::npos) _url.erase(query_start);
		return;
	}

	// If the line-size is zero, then we've reached the end of
	// header sent by the client.
	if (not _got_http_header and 0 == line.size())
	{
		_got_http_header = true;
	}

	// Extract stuff from the header the client is sending us.
	if (not _got_http_header)
	{
		// Capture every header line for the provider hand-off.
		// WebServer owns no header names; the provider decides which
		// it cares about. Names are lowercased for case-insensitive
		// lookup; values are trimmed of surrounding whitespace.
		size_t colon = line.find(':');
		if (std::string::npos != colon)
		{
			std::string name = line.substr(0, colon);
			for (char& c : name) c = tolower((unsigned char)c);
			std::string value = line.substr(colon + 1);
			size_t b = value.find_first_not_of(" \t\r");
			size_t e = value.find_last_not_of(" \t\r");
			if (std::string::npos == b) value.clear();
			else value = value.substr(b, e - b + 1);
			_request_headers[name] = value;
		}

		static const char* CLen = "Content-Length: ";
		if (0 == line.compare(0, strlen(CLen), CLen))
			{ _content_length = std::stoi(line.substr(strlen(CLen))); return; }

		static const char* clen = "content-length: ";
		if (0 == line.compare(0, strlen(clen), clen))
			{ _content_length = std::stoi(line.substr(strlen(clen))); return; }

		static const char* host = "Host: ";
		if (0 == line.compare(0, strlen(host), host))
			{ _host_header = line.substr(strlen(host)); return; }

		static const char* host_lower = "host: ";
		if (0 == line.compare(0, strlen(host_lower), host_lower))
			{ _host_header = line.substr(strlen(host_lower)); return; }

		static const char* upg = "Upgrade: websocket";
		if (0 == line.compare(0, strlen(upg), upg))
			{ _got_websock_header = true; return; }

		static const char* key = "Sec-WebSocket-Key: ";
		if (0 == line.compare(0, strlen(key), key))
			{ _webkey = line.substr(strlen(key)); return; }

		return;
	}

	// If we are here, then the full HTTP header was received. This
	// is enough to get started: call the user's OnConnection()
	// method. The user is supposed to handle the rest:
	// (a) Do they like the URL in the header? If not, they
	//     should send some response e.g. 404 Not Found
	//     and then `throw SilentException()` to close the sock.
	// (b) If the URL is reasonable, the socket should be piped to
	//     the correspondng shell to handle the remaining traffic.
	//     By default, the socket should be kept open; it can be
	//     closed at any time with `throw SilentException()` to
	//     close the sock.
	OnConnection();

	// A websocket upgrade will not be performed. We are done.
	if (not _got_websock_header)
		return;

	// If we are here, we've received an HTTP header, and it
	// as a WebSocket header. Do the websocket reply.
	_webkey += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

	unsigned char hash[SHA_DIGEST_LENGTH]; // == 20
	memset(hash, 0, SHA_DIGEST_LENGTH);
	SHA1((const unsigned char*) _webkey.c_str(), _webkey.size(), hash);
	std::string b64hash = base64_encode(hash, SHA_DIGEST_LENGTH);

	std::string response =
		"HTTP/1.1 101 Switching Protocols\r\n"
		"Upgrade: websocket\r\n"
		"Connection: Upgrade\r\n"
		"Sec-WebSocket-Accept: ";
	response += b64hash;
	response +=
		"\r\n"
		"\r\n";

	Send(response);

	// After this point, websockets will send frames.
	// Need to change the mode to work with frames.
	_do_frame_io = true;
}

// ==================================================================

/// Read _content_length bytes from the socket.
std::string WebServer::get_http_body(asio::streambuf& b)
{
	if (_content_length == 0) return "";

	// Need to read more data
	if (b.size() < _content_length)
	{
		size_t remaining = _content_length - b.size();
		asio::read(*_socket, b,
			asio::transfer_exactly(remaining));
	}

	std::string body;
	body.resize(_content_length);
	std::istream is(&b);
	is.read(&body[0], _content_length);
	return body;
}

// ==================================================================

/// Read one complete protocol message: websocket frames, or whole
/// HTTP requests - the header lines are consumed here, and the body
/// is read when the header is complete.
std::string WebServer::get_protocol_line(asio::streambuf& b)
{
	while (true)
	{
		// Websocket frames are complete messages.
		if (_do_frame_io)
		{
			std::string line = get_websocket_line();
			// Strip off carriage returns.
			if (not line.empty() and line[line.length()-1] == '\r') {
				line.erase(line.end()-1);
			}
			return line;
		}

		// HTTP: consume lines until the header is complete.
		while (not _got_http_header)
		{
			std::string line = get_plain_line(b);
			if (not line.empty() and line[line.length()-1] == '\r') {
				line.erase(line.end()-1);
			}
			// The request line and the header lines are text; log any
			// control characters, to help identify non-cogserver
			// clients.  (The request body, read below, is user data and
			// is not checked; websocket frames are handled above and are
			// binary, so they are not checked either.)
			log_control_chars(line);
			HandshakeLine(line);
		}

		// The upgrade just completed; the next pass reads frames.
		if (_do_frame_io)
			continue;

		// Read the body, and reset for the next request
		// (keep-alive).
		std::string body = get_http_body(b);
		_got_http_header = false;
		_got_first_line = false;
		_content_length = 0;
		_request_headers.clear();
		return body;
	}
}

/// Read a single newline-delimited line from the socket.
std::string WebServer::get_plain_line(asio::streambuf& b)
{
	asio::read_until(*_socket, b, '\n');
	std::istream is(&b);
	std::string line;
	std::getline(is, line);
	return line;
}

// ==================================================================

/// Read from the websocket, decoding all framing and control bits,
/// and return the text data as a string. This returns one frame
/// at a time. No attempt is made to consolidate fragments.
std::string WebServer::get_websocket_line()
{
	// If we are here, then we are expecting a frame header.
	// Get frame and opcode
	unsigned char fop;
	asio::read(*_socket, asio::buffer(&fop, 1));

	// bool finbit = fop & 0x80;
	unsigned char opcode = fop & 0xf;

	// Handle pings
	while (9 == opcode or 0xa == opcode)
	{
		std::string pingd = get_websocket_data();

		// If ping, send a pong, copying the data.
		if (9 == opcode)
		{
			size_t paylen = pingd.size();
			char header[2];
			header[0] = 0x8a;
			header[1] = (char) paylen;
			Send(asio::const_buffer(header, 2));
			if (0 < paylen)
				Send(asio::const_buffer(pingd.data(), paylen));
		}

		// And wait for the next frame...
		asio::read(*_socket, asio::buffer(&fop, 1));
		// finbit = fop & 0x80;
		opcode = fop & 0xf;
	}

	// Socket close message .. just quit.
	if (8 == opcode)
	{
		logger().info("Received WebSocket close");
		throw SilentException();
	}

	// We only support text data.
	if (1 != opcode)
	{
		logger().warn("Not expecting binary websocket data; opcode=%d",
			opcode);
		throw SilentException();
	}

	return get_websocket_data();
}

/// Read from the websocket, decoding the length and data.
/// Assumes the opcode has already been read.
/// Return the text data as a string. This returns one frame
/// at a time. No attempt is made to consolidate fragments.
std::string WebServer::get_websocket_data(void)
{
	// Mask and payload length
	unsigned char mpay;
	asio::read(*_socket, asio::buffer(&mpay, 1));
	bool maskbit = mpay & 0x80;
	int8_t paybyte = mpay & 0x7f;
	int64_t paylen = paybyte;

	if (126 == paybyte)
	{
		uint16_t shore;
		asio::read(*_socket, asio::buffer(&shore, 2));
		paylen = ntohs(shore);
	}
	else if (127 == paybyte)
	{
		uint32_t lunglo, lunghi;
		asio::read(*_socket, asio::buffer(&lunghi, 4));
		asio::read(*_socket, asio::buffer(&lunglo, 4));
		uint64_t lung = ntohl(lunghi);
		lung = lung << 32 | ntohl(lunglo);
		if ((1UL << 40) < lung)
		{
			logger().warn("Websocket insane length %lu\n", lung);
			throw SilentException();
		}
		paylen = lung;
	}

	// It is an error if the maskbit is not set. Bail out.
	if (not maskbit)
	{
		logger().warn("WebSocket received unmasked data!");
		throw SilentException();
	}

	uint32_t mask;
	asio::read(*_socket, asio::buffer(&mask, 4));

	// Use malloc inside of std::string to get a buffer.
	std::string blob;
	blob.resize(paylen);
	char* data = blob.data();
	asio::read(*_socket, asio::buffer(data, paylen));

	// Bulk unmask the data, using XOR.
	uint32_t *dp = (uint32_t *) data;
	int64_t i=0;
	while (i <= paylen-4)
	{
		*dp = *dp ^ mask;
		++dp;
		i += 4;
	}

	// Unmask any remaining bytes.
	for (unsigned int j=0; j<paylen%4; j++)
		data[i+j] = data[i+j] ^ ((mask >> (8*j)) & 0xff);

	// We're not actually going to use a line protocol, when we're
	// using websockets. If the user wants to search for newline
	// chars in the datastream, they are welcome to. We're not
	// going to futz with that.
	return blob;
}

/// Send string via websocket, performing framing. An empty string
/// sends no frame.
void WebServer::send_websocket(const std::string& cmd)
{
	if (0 == cmd.size()) return;

	// Send only one packet, and indicate it's length.
	size_t paylen = cmd.size();
	char header[10];
	header[0] = 0x81;
	if (paylen < 126)
	{
		header[1] = (char) paylen;
		Send(asio::const_buffer(header, 2));
	}
	else if (paylen < 65536)
	{
		header[1] = 126;
		header[2] = (paylen >> 8) & 0xff;
		header[3] = paylen & 0xff;
		Send(asio::const_buffer(header, 4));
	}
	else
	{
		header[1] = 127;
		header[2] = (paylen >> 56) & 0xff;
		header[3] = (paylen >> 48) & 0xff;
		header[4] = (paylen >> 40) & 0xff;
		header[5] = (paylen >> 32) & 0xff;
		header[6] = (paylen >> 24) & 0xff;
		header[7] = (paylen >> 16) & 0xff;
		header[8] = (paylen >> 8) & 0xff;
		header[9] = paylen & 0xff;
		Send(asio::const_buffer(header, 10));
	}

	// Send the actual data.
	Send(asio::const_buffer(cmd.c_str(), paylen));
}

// ==================================================================

/// Probe an idle connection: websocket connections get a pong;
/// plain HTTP gets the base probe.
void WebServer::idle_probe(void)
{
	if (_do_frame_io)
		send_websocket_pong();
	else
		ServerSocket::idle_probe();
}

/// Send a WebSocket pong message.
void WebServer::send_websocket_pong(void)
{
	char header[2];
	header[0] = 0x8a;
	header[1] = 0;
	Send(asio::const_buffer(header, 2));
}


// ==================================================================

std::string WebServer::html_stats(void)
{
	std::string response =
		"HTTP/1.1 200 OK\r\n"
		"Server: CogServer\r\n"
		"Content-Type: text/html\r\n"
		"\r\n"
		"<!DOCTYPE html>\n"
		"<html lang=\"en\">\n"
		"<head>\n"
		"  <meta charset=\"UTF-8\">\n"
		"  <meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">\n"
		"  <title>CogServer Status</title>\n"
		"  <style>\n"
		"    body {\n"
		"      font-family: monospace;\n"
		"      margin: 20px;\n"
		"      line-height: 1.6;\n"
		"      background: #fafafa;\n"
		"    }\n"
		"    h1 {\n"
		"      border-bottom: 2px solid #333;\n"
		"      padding-bottom: 10px;\n"
		"      color: #333;\n"
		"    }\n"
		"    h2 {\n"
		"      border-bottom: 1px solid #ccc;\n"
		"      padding-bottom: 5px;\n"
		"      margin-top: 30px;\n"
		"      color: #444;\n"
		"    }\n"
		"    pre {\n"
		"      background: #f0f0f0;\n"
		"      padding: 15px;\n"
		"      border: 1px solid #ccc;\n"
		"      border-radius: 4px;\n"
		"      overflow-x: auto;\n"
		"      font-size: 14px;\n"
		"      line-height: 1.4;\n"
		"    }\n"
		"    a {\n"
		"      color: #007bff;\n"
		"      text-decoration: none;\n"
		"    }\n"
		"    a:hover {\n"
		"      text-decoration: underline;\n"
		"    }\n"
		"  </style>\n"
		"</head>\n"
		"<body>\n"
		"  <h1>CogServer Status</h1>\n"
		"  <h2>Loaded Modules</h2>\n"
		"  <pre>\n";
	response += _cserver.listModules();
	response +=
		"</pre>\n"
		"  <h2>Connection Statistics</h2>\n"
		"  <pre>\n";
	response += _cserver.display_web_stats();
	response +=
		"</pre>\n"
		"  <h2>Connection Stats Legend</h2>\n"
		"  <pre>";
	response += CogServer::stats_legend();
	response +=
		"</pre>\n"
		"</body>\n"
		"</html>";

	return response;
}

// ==================================================================

/// Return an HTTP response holding the opencog favicon.ico image.
std::string WebServer::favicon(void)
{
	static std::string response;
	if (0 < response.length()) return response;

	// I do not want to open and read a file; so we're going to
	// just insert this into the source code. Which means it cannot
	// be a binary blob. So we insert base64 into the code.
	// Now, it would be great if Firefox/Mozilla accepted
	// Content-Transfer-Encoding: base64 but it doesn't, so we
	// convert the thing into binary, and send that.
	std::string bicon =
#include "favicon.ico.base64"
	;
	std::string icon = base64_decode(bicon);

	response =
		"HTTP/1.1 200 OK\r\n"
		"Server: CogServer\r\n"
		"Content-Length: ";

	char buf[20];
	snprintf(buf, 20, "%lu", icon.size());
	response += buf;
	response += "\r\n"
		"Content-Type: image/vnd.microsoft.icon\r\n"
		"\r\n";

	response += icon;

	return response;
}

// ==================================================================
// OAuth discovery endpoints

/// Return OAuth protected resource metadata indicating no authentication required
std::string WebServer::oauth_protected_resource(void)
{
	// This indicates that no authentication is required
	// by not specifying any authorization_servers
	std::string json_body = "{}";

	std::string response =
		"HTTP/1.1 200 OK\r\n"
		"Server: CogServer\r\n"
		"Content-Type: application/json\r\n"
		"Content-Length: ";

	char buf[20];
	snprintf(buf, 20, "%lu", json_body.size());
	response += buf;
	response += "\r\n\r\n";
	response += json_body;

	return response;
}

/// Return OAuth authorization server metadata indicating no authentication
std::string WebServer::oauth_authorization_server(void)
{
	// Build the issuer URL from the Host header if available
	std::string issuer_url = "http://";
	if (!_host_header.empty()) {
		issuer_url += _host_header;
	} else {
		// Fallback to localhost with actual port if no Host header was provided
		short port = _cserver.getWebServerPort();
		issuer_url += "localhost:" + std::to_string(port);
	}

	// Return minimal OAuth metadata indicating no authentication required
	std::string json_body = "{\"issuer\":\"" + issuer_url + "\"}";

	std::string response =
		"HTTP/1.1 200 OK\r\n"
		"Server: CogServer\r\n"
		"Content-Type: application/json\r\n"
		"Content-Length: ";

	char buf[20];
	snprintf(buf, 20, "%lu", json_body.size());
	response += buf;
	response += "\r\n\r\n";
	response += json_body;

	return response;
}

/// Return a response indicating registration is not required
std::string WebServer::oauth_register_not_required(void)
{
	// Return a response indicating that registration is not needed
	std::string json_body = "{\"error\":\"registration_not_supported\",\"error_description\":\"This MCP server does not require OAuth registration\"}";

	std::string response =
		"HTTP/1.1 400 Bad Request\r\n"
		"Server: CogServer\r\n"
		"Content-Type: application/json\r\n"
		"Content-Length: ";

	char buf[20];
	snprintf(buf, 20, "%lu", json_body.size());
	response += buf;
	response += "\r\n\r\n";
	response += json_body;

	return response;
}

/// The reason phrase for the HTTP statuses the providers use.
static const char* status_text(int status)
{
	switch (status)
	{
		case 200: return "OK";
		case 202: return "Accepted";
		case 400: return "Bad Request";
		case 404: return "Not Found";
		default: return "OK";
	}
}

// Send with HTTP headers for shell output
void WebServer::SendWithHeader(const std::string& msg,
                               const std::string& content_type,
                               int status)
{
	// Build HTTP response with Content-Length
	std::string response = "HTTP/1.1 ";
	response += std::to_string(status);
	response += " ";
	response += status_text(status);
	response += "\r\n";
	response += "Server: CogServer\r\n";
	response += "Content-Type: ";
	response += content_type;
	response += "\r\n";
	response += "Content-Length: ";
	char buf[20];
	snprintf(buf, 20, "%lu", msg.size());
	response += buf;
	response += "\r\n\r\n";
	response += msg;

	// Send the complete HTTP response
	Send(response);
}

#endif // HAVE_OPENSSL
// ==================================================================
