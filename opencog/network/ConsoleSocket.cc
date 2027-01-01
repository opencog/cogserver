/*
 * opencog/network/ConsoleSocket.cc
 *
 * Copyright (C) 2002-2007 Novamente LLC
 * Written by Andre Senna <senna@vettalabs.com>
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <string>

#include <opencog/util/Logger.h>
#include <opencog/util/misc.h>

#include <opencog/network/ConsoleSocket.h>

using namespace opencog;

ConsoleSocket::ConsoleSocket(SocketManager* mgr) :
    ServerSocket(mgr)
{
    act_as_console();
    _shell = nullptr;
    _use_count = 0;
}

ConsoleSocket::~ConsoleSocket()
{
    logger().debug("[ConsoleSocket] enter destructor");

    // We need the use-count and the condition variables because
    // the design of asio is broken. Basically, the asio
    // code calls this destructor for ConsoleSocket while there are
    // still requests outstanding in another thread.  We have to stall
    // the destructor until all the in-flight requests are complete;
    // we use the condition variable to do this.
    //
    // Some details: basically, the remote end of the socket "fires and
    // forgets" a bunch of commands, and then closes the socket before
    // these requests have completed.  asio notices that the
    // remote socket has closed, and so decides its a good day to call
    // destructors. But of course, its not ... because the requests
    // still have to be handled.
    std::unique_lock<std::mutex> lck(_in_use_mtx);
    while (_use_count) _in_use_cv.wait(lck);
    lck.unlock();

    // If there's a shell, kill it.
    if (_shell) delete _shell;

    logger().debug("[ConsoleSocket] destructor finished");
}

// ==================================================================

typedef asio::buffers_iterator<
    asio::streambuf::const_buffers_type> bitter;

// See RFC 854
#define IAC 0xff  // Telnet Interpret As Command
#define IP  0xf4  // Telnet IP Interrupt Process
#define AO  0xf5  // Telnet AO Abort Output

// Goal: if the user types in a ctrl-C or a ctrl-D, we want to
// react immediately to this. A ctrl-D is just the ascii char 0x4,
// and a ctrl-C from a non-telnet client is the ascii char 0x16
// (SYN); telnet clients wrap it in an IAC sequence instead, so
// the IAC IP and IAC AO commands must also be forwarded immediately.
// (Some telnets also send IAC DO TIMING-MARK, which is handled
// immediately already, since its command byte is below 0xf0.)
// Basically, we want to forward all interrupt sequences
// immediately, as well as the ctrl-C and ctrl-D.
//
std::pair<bitter, bool>
match_eol_or_escape(bitter begin, bitter end)
{
    bool telnet_mode = false;
    bitter i = begin;
    while (i != end)
    {
        unsigned char c = *i++;
        if (IAC == c) telnet_mode = true;
        if (('\n' == c) ||
            (0x04 == c) || // ASCII EOT End of Transmission (ctrl-D)
            (0x16 == c) || // ASCII SYN Quit (ctrl-C) from non-telnet clients
            (telnet_mode && (c <= 0xf0)) ||
            (telnet_mode && ((IP == c) || (AO == c))))
        {
            return std::make_pair(i, true);
        }
    }
    return std::make_pair(i, false);
}

/// Read the console protocol's messages: telnet-style text lines.
/// Return immediately if a ctrl-C or ctrl-D is found.
std::string ConsoleSocket::get_protocol_line(asio::streambuf& b)
{
    asio::read_until(*_socket, b, match_eol_or_escape);
    std::istream is(&b);
    std::string line;
    std::getline(is, line);

    // Strip off carriage returns. The line already stripped newlines.
    if (not line.empty() and line[line.length()-1] == '\r') {
        line.erase(line.end()-1);
    }
    return line;
}

void ConsoleSocket::SetShell(GenericShell* g)
{
    std::unique_lock<std::mutex> lck(_in_use_mtx);
    _shell = g;
}

/// Return true, if we have a shell, and it's busy. We have
/// to do this under a lock, because the shell could disapear
/// out from under us, destroyed in a differrent thread.
/// Before it is destroyed, though, the SetShell() above will
/// be called with a nullptr. So we are sae, under a lock.
bool ConsoleSocket::busyShell(void)
{
    std::unique_lock<std::mutex> lck(_in_use_mtx);
    if (nullptr == _shell) return false;
    return (_shell->queued() > 0 or not _shell->eval_done());
}

// ==================================================================

std::string ConsoleSocket::connection_header(void)
{
    return ServerSocket::connection_header() + " U SHEL QZ E PENDG";
}

std::string ConsoleSocket::connection_stats(void)
{
    std::string rc = ServerSocket::connection_stats();

    char buf[40];
    snprintf(buf, 40, " %1d ", get_use_count());
    rc += buf;

    if (_shell)
    {
        rc += _shell->_name;
        snprintf(buf, 40, " %2zd %c %5zd",
            _shell->queued(), _shell->eval_done()?'F':'T',
            _shell->pending());
        rc += buf;
    }
    else if (_is_9p_socket)
        rc += " 9p            ";
    else
        rc += "cogs           ";

    return rc;
}

// ==================================================================
