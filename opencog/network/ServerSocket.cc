/*
 * opencog/network/ServerSocket.cc
 *
 * Copyright (C) 2002-2007 Novamente LLC
 * Copyright (C) 2010 Linas Vepstas <linasvepstas@gmail.com>
 * Written by Welter Luigi <welter@vettalabs.com>
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <time.h>
#include <cstdint>
#include <mutex>
#include <set>

#include <opencog/util/exceptions.h>
#include <opencog/util/Logger.h>
#include <opencog/util/oc_assert.h>
#include <opencog/network/ServerSocket.h>
#include <opencog/network/SocketManager.h>

using namespace opencog;

// ==================================================================
// Infrastrucure for printing connection stats
//
char ServerSocket::START[6] = "start";
char ServerSocket::BLOCK[6] = "block";
char ServerSocket::IWAIT[6] = "iwait";
char ServerSocket::BAR[6]   = "-bar-";
char ServerSocket::DTOR[6]  = "dtor ";
char ServerSocket::QUING[6] = "quing";
char ServerSocket::CLOSE[6] = "close";
char ServerSocket::DOWN[6]  = "down ";

std::string ServerSocket::connection_header(void)
{
    return "OPEN-DATE        THREAD  STATE NLINE  LAST-ACTIVITY  K";
}

std::string ServerSocket::connection_stats(void)
{
    struct tm tm;

    // Start date
    char sbuff[20];
    gmtime_r(&_start_time, &tm);
    strftime(sbuff, 20, "%d %b %H:%M:%S", &tm);

    // Most recent activity
    char abuff[20];
    gmtime_r(&_last_activity, &tm);
    strftime(abuff, 20, "%d %b %H:%M:%S", &tm);

    // Thread ID as shown by `ps -eLf`
    char bf[132];
    snprintf(bf, 132, "%s %8d %s %5zd %s %c",
        sbuff, _tid, _status, _line_count, abuff,
        _do_frame_io?'W':
            (_is_http_socket?'H':
                (_is_mcp_socket?'M':
                    (_is_9p_socket?'9':'T'))));

    return bf;
}

// ==================================================================

std::atomic_size_t ServerSocket::total_line_count(0);

// As far as I can tell, asio is not actually thread-safe,
// in particular, when closing and destroying sockets.  This strikes
// me as incredibly stupid -- a first-class reason to not use asio.
// But whatever.  Hack around this for now.
static std::mutex _asio_crash;

ServerSocket::ServerSocket(SocketManager* mgr) :
    _socket_manager(mgr),
    _socket(nullptr),
    _do_frame_io(false),
    _is_http_socket(false),
    _is_mcp_socket(false),
    _is_console(false),
    _is_9p_socket(false),
    _slot_denied(false),
    _slot_claimed(false),
    _in_barrier(false)
{
    _start_time = time(nullptr);
    _last_activity = _start_time;
    _tid = 0;
    _pth = 0;
    _status = BLOCK;
    _line_count = 0;
}

ServerSocket::~ServerSocket()
{
    _status = DTOR;
    logger().debug("ServerSocket::~ServerSocket()");

    Exit();

    // Unregister from the socket manager and free the slot. Both apply
    // only if this socket actually claimed one: a turned-away HTTP/MCP
    // connection (cap reached) never claimed a slot and was never
    // registered, so there is nothing to undo. The pairs match:
    // add_sock() in set_connection() pairs with rem_sock() here, and
    // the slot claim pairs with release_slot().
    if (_slot_claimed)
    {
        _socket_manager->rem_sock(this);
        _socket_manager->release_slot();
    }

    // An attempt to delete an asio socket, after being stopped with
    // `asio::io_service::stop()` will result in a crash, deep
    // inside asio. Failing to delete is also obviously a memleak,
    // but for now, we'll accept a memleak in exchange for stability.
    // See notes in the body of the Exit() method below (circa line 322).

    if (not _socket_manager->is_network_gone())
        delete _socket;
    _socket = nullptr;
}

// ==================================================================

void ServerSocket::Send(const std::string& cmd)
{
    size_t cmdsize = cmd.size();

    // Avoid spurious zero-length packets. They have no meaning.
    if (0 == cmdsize) return;

    // Avoid lonely newlines. The various shells return these for
    // no particular reason.  Due to old confusions about line
    // discipline. Just avoid them. The only place this might
    // matter would be python, and the "obvious" solution is to
    // use two newlines, or a crlf.
    if (1 == cmdsize and '\n' == cmd[0]) return;

    Send(asio::const_buffer(cmd.c_str(), cmdsize));
}

// Wake the dead. Sockets can end up in half-open states: the remote
// end is gone, but a socket resource is still tied up here. This can
// be cleared by attempting to send something to the remote end. If it
// is gone, the delivery will fail, the socket at this end will close,
// and the matching resources will be released. Different protocols
// need different ways of doing this. For plain shell (console)
// sessions, which run plain UTF-8 character protocols, sending an
// ASCII blank spce is adequate and mostly harmless. Perhaps confusing
// if the far end is a telnet terminal? A safer bet seems to be sending
// the hex 0x16 ASCII SYN synchronous idle. This corresponds to ctrl-C,
// if it was the user typing and sending to us. But here, we are ctrl-C'ing
// the user. Will this confuse any users of the cogserver? I dunno.
// Lets go for SYN. Its slightly cleaner.
void ServerSocket::idle_probe(void)
{
#define SYN 0x16
#define NUL 0x0
    static const char buf[2] = {SYN, NUL};
    Send(buf);
}

// Return true if the string contains any control character, i.e.
// any byte in the range 0x00 through 0x1f.  The text protocols
// (console, HTTP, MCP) should never carry these; seeing them usually
// means that some non-cogserver client is talking to us.  Split out
// from log_control_chars() so that it can be unit-tested.
bool ServerSocket::has_control_char(const std::string& line)
{
    for (unsigned char c : line)
    {
        if (c <= 0x1f) return true;
    }
    return false;
}

// Log a warning if the received line contains control characters.
// The log line names the protocol, the peer address, and a hex dump
// of the line, to help identify the source of the garbage.  Called
// for the text protocols only; websockets (binary) and 9P are not
// checked.
void ServerSocket::log_control_chars(const std::string& line)
{
    if (not has_control_char(line)) return;

    const char* kind = "unknown";
    if (_is_console) kind = "console";
    else if (_is_http_socket) kind = "http";
    else if (_is_mcp_socket) kind = "mcp";
    else if (_is_9p_socket) kind = "9p";

    // Hex-dump the line, capped so that a very long line cannot
    // flood the log.
    std::string hex;
    const size_t cap = 64;
    for (size_t i = 0; i < line.size() and i < cap; i++)
    {
        char buf[4];
        snprintf(buf, sizeof(buf), "%02x ", (unsigned char) line[i]);
        hex += buf;
    }
    if (cap < line.size()) hex += "...";

    // Best-effort peer address; the socket might be gone.
    std::string peer = "unknown";
    if (_socket)
    {
        try
        {
            asio::ip::tcp::endpoint ep = _socket->remote_endpoint();
            peer = ep.address().to_string() + ":" + std::to_string(ep.port());
        }
        catch (...) {}
    }

    logger().warn("ServerSocket: control characters received on %s socket "
        "from %s (line of %zu bytes): %s",
        kind, peer.c_str(), line.size(), hex.c_str());
}

void ServerSocket::Send(const asio::const_buffer& buf)
{
    OC_ASSERT(_socket, "Use of socket after it's been closed!\n");

    std::error_code error;
    asio::write(*_socket, buf,
                       asio::transfer_all(), error);

    // The most likely cause of an error is that the remote side has
    // closed the socket, even though we still had stuff to send.
    // I believe this is a ENOTCON errno, maybe others as well.
    // (for example, ECONNRESET `Connection reset by peer`)
    // Don't log these harmless errors.
    // Do log true failures.
    if (error and
        error.value() != asio::error::not_connected and
        error.value() != asio::error::broken_pipe and
        error.value() != asio::error::bad_descriptor and
        error.value() != asio::error::connection_reset)
        logger().warn("ServerSocket::Send(): %s on thread 0x%x\n",
             error.message().c_str(), pthread_self());
}

// This is called in a different thread than the thread that is running
// the handle_connection() method. It's purpose in life is to terminate
// the connection -- it does so by closing the socket. Sometime later,
// the handle_connection() method notices that it's closed, and exits
// it's loop, thus ending the thread that its running in.
void ServerSocket::Exit()
{
    std::lock_guard<std::mutex> lock(_asio_crash);
    logger().debug("ServerSocket::Exit()");
    try
    {
        _socket->shutdown(asio::ip::tcp::socket::shutdown_both);

        // OK, so there is some asio bug here. This line of code
        // crashes, and I can't figure out how to make it not crash.
        // So, if we start a cogserver, telnet into it, stop the
        // cogserver, then exit telnet, it will crash deep inside of
        // asio (in the `close()` below.) I think it crashes because
        // asio is accessing freed memory. That is, by this point,
        // we have called `NetworkServer::stop()` which calls
        // `asio::io_service::stop()` which probably frees
        // something. Of course, we only wanted to stop asio from
        // listening, and not to stop it from servicing sockets. So
        // anyway, it frees stuff, and then does a use-after-free.
        //
        // Why do I think this? Because, on rare occasions, it does not
        // crash in the `close()` below. It crashes later, in `malloc()`
        // with a corrupted free list. Which tells me asio is doing
        // use-after-free.
        //
        // ASIO seems awfully buggy to me ... its forced us into
        // this stunningly complex design, and ... I don't know how to
        // (easily) fix it.
        //
        // If we don't close the socket, then it crashes in the same
        // place in the destructor. If we don't call the destructor,
        // then memory leaks.
        //
        // The long-term solution is to rewrite this code to not use
        // asio. But that is just a bit more than a weekend project.
        if (not _socket_manager->is_network_gone())
            _socket->close();
    }
    catch (const std::system_error& e)
    {
        if (e.code() != asio::error::not_connected and
            e.code() != asio::error::bad_descriptor)
        {
            logger().error("ServerSocket::Exit(): Error closing socket: %s", e.what());
        }
    }
    _status = DOWN;
}

// ==================================================================

void ServerSocket::set_connection(asio::ip::tcp::socket* sock)
{
    if (_socket) delete _socket;
    _socket = sock;

    // Attempt to acquire a socket slot. If there are not enough free
    // slots, block the console and 9P clients until one frees up.
    // This puts the CogStorageNode clients into a queue, to wait thier
    // tern. We queue them to avoid over-consuming thread resoources
    // (one socket per thread).
    //
    // If there are not enough slots, and this is an HTTP or MCP
    // connection, just tell them to "go away, we're busy" so that
    // web traffic routers do not get surprised by the stall.
    if (_is_http_socket or _is_mcp_socket)
    {
        _slot_claimed = _socket_manager->try_claim_slot();
        _slot_denied = not _slot_claimed;

        // A claimed HTTP/MCP socket is being served, so register it;
        // a turned-away one is not served and stays out of the registry.
        if (_slot_claimed)
            _socket_manager->add_sock(this);
    }
    else
    {
        _status = BLOCK;
        _socket_manager->wait_available_slot();
        _slot_claimed = true;

        _socket_manager->add_sock(this);
        _status = START;
    }
}

// ==================================================================

// This method is called in a new thread, when a new network connection
// is made. It handles all socket reads for that socket.
void ServerSocket::handle_connection(void)
{
    prctl(PR_SET_NAME, "cogserv:connect", 0, 0, 0);
    _tid = gettid();
    _pth = pthread_self();
    logger().debug("ServerSocket::handle_connection()");

    // If the socket cap was reached, this HTTP/MCP connection was marked
    // denied by set_connection(). Reply "busy, retry later" and close,
    // instead of serving it. Console and 9P sockets never reach here with
    // _slot_denied set; they block in set_connection().
    if (_slot_denied)
    {
        _status = CLOSE;
        try
        {
            if (_is_http_socket)
                Send("HTTP/1.1 503 Service Unavailable\r\n"
                     "Retry-After: 60\r\nContent-Length: 0\r\n"
                     "Connection: close\r\n\r\n");
            else
                Send("{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":"
                     "{\"code\":-32000,\"message\":\"Server busy; "
                     "retry after 60 seconds\"}}\n");
        }
        catch (const std::system_error& e)
        {
            // The client may already have gone away; just close.
        }
        _last_activity = time(nullptr);
        delete this;
        return;
    }

    // The line protocols set up here; HTTP defers until its header
    // is complete (HandshakeLine calls OnConnection).
    if (_is_9p_socket or _is_console or _is_mcp_socket)
        OnConnection();
    asio::streambuf b;
    while (true)
    {
        try
        {
            _status = IWAIT;
            std::string line = get_protocol_line(b);

            // The text protocols should never carry control characters;
            // log if they do, to help identify non-cogserver clients
            // (e.g. a D-Bus daemon).  Websockets carry binary data, and
            // 9P is a binary protocol, so neither is checked.  For HTTP,
            // the line returned here is the request body (user data), so
            // it is not checked here; the HTTP request and header lines
            // are checked in WebServer::get_protocol_line().
            if ((_is_console or _is_mcp_socket) and not _do_frame_io)
                log_control_chars(line);

            if (_is_console)
            {
                // Some local Linux D-Bus daemon desperately wants to
                // talk to us, sending us binary garbage of some kind.
                // Desperately ignore it.
                if (1 < line.size() and
                    0x1 == line.c_str()[0] and 0x21 == line.c_str()[1]) break;
            }

            _last_activity = time(nullptr);
            _line_count++;
            total_line_count++;
            _status = QUING;

            OnLine(line);
        }
        catch (const std::system_error& e)
        {
            if (e.code() == asio::error::eof) {
                // EOF received, but there may still be data in the socket
                // buffer that hasn't been read yet. Try to drain it before
                // breaking. This handles the case where a client sends
                // multiple commands and immediately closes (nc -q 0).
                try {
                    std::error_code ec;
                    size_t avail = _socket->available(ec);
                    if (not ec and 0 < avail) {
                        asio::read(*_socket, b, asio::transfer_exactly(avail), ec);
                        // If we successfully read more data, continue the loop
                        // to process it. Otherwise, break out.
                        if (not ec) continue;
                    }
                } catch (...) {}
                break;
            } else if (e.code() == asio::error::connection_reset) {
                break;
            } else if (e.code() == asio::error::not_connected) {
                break;
            } else if (e.code() == asio::error::bad_descriptor) {
                // We hit this during cogserver shutdown.
                break;
            } else {
                logger().error("ServerSocket::handle_connection(): Error reading data. Message: %s", e.what());
            }
        }
        catch (const SilentException& e)
        {
            break;
        }
    }

    _last_activity = time(nullptr);
    _status = CLOSE;

    // Perform cleanup at end, if in telnet mode.
    if (_is_console)
    {
        // If the data sent to us is not new-line terminated, then
        // there may still be some bytes sitting in the buffer. Get
        // them and forward them on.  These are typically scheme
        // strings issued from netcat, that simply did not have
        // newlines at the end. There may be multiple lines buffered,
        // so drain all of them.
        std::istream is(&b);
        std::string line;
        while (std::getline(is, line))
        {
            if (not line.empty() and line[line.length()-1] == '\r') {
                line.erase(line.end()-1);
            }
            if (not line.empty())
                OnLine(line);
        }
    }

    logger().debug("ServerSocket::exiting handle_connection()");

    // In the standard scenario, ConsoleSocket inherits from this, and
    // so deleting this will cause the ConsoleSocket dtor to run. This
    // will, in turn, try to delete the shell, which will typically
    // stall until the current evaluation is done. If the current
    // evaluation is an infinite loop, then it will hang forever, and
    // gdb will show a stack trace stuck in GenericShell::while_not_done()
    // This is perfectly normal, and nothing can be done about it; we
    // can't kill it without hurting users who launch long-running but
    // finite commands via netcat. Nor can we magically unwind all the
    // C++ state and stacks, to leave only some very naked evaluator
    // running. The hang here, in the dtor, while_not_done(), really
    // must be thought of as the normal sync point for completion.
    delete this;
}

// ==================================================================
