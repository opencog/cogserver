/*
 * opencog/network/ServerSocket.h
 *
 * Copyright (C) 2002-2007 Novamente LLC
 * Written by Welter Luigi <welter@vettalabs.com>
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef _OPENCOG_SERVER_SOCKET_H
#define _OPENCOG_SERVER_SOCKET_H

#include <atomic>
#include <pthread.h>
#include <asio.hpp>

namespace opencog
{

class SocketManager;

/** \addtogroup grp_server
 *  @{
 */

/**
 * An instance of this class is created when a network client connects
 * to the server. It handles all socket read/write for that client.
 *
 * When a client connects to the server, the ServerSocket::handle_connection()
 * method is called in a new thread (and thus all socket reads for that
 * client occur in this thread.)
 *
 * This class has two pure-virtual methods: OnConnection() and OnLine().
 * The OnConnection() method is called once, when the reader thread is
 * first entered.  The OnLine() method is called whenever a new-line
 * delimited bit of utf-8 text data arrives on the socket.
 *
 * Users of this class need only implement these two methods.
 *
 * This class exists only to hide the ugliness of asio. Some day
 * in the future, this should be re-written to avoid using asio!
 * But for now, it's stable debugged and it works.
 */
class ServerSocket
{
private:
    // Socket manager handles registration and coordination
    SocketManager* _socket_manager;

protected:
    // The actual socket on which data comes & goes. Derived classes
    // that override get_protocol_line() read it directly.
    asio::ip::tcp::socket* _socket;

    // Send an asio buffer that has data in it.
    void Send(const asio::const_buffer&);

    // Websocket frame mode. Send() frames replies through it; the
    // stats marker and the socket manager's pong read it too.
    bool _do_frame_io;
    bool _is_http_socket;
    bool _is_mcp_socket;
    bool _is_console;
    bool _is_9p_socket;

    // Socket-slot state. Console (telnet) and 9P sockets block until a
    // slot is free; HTTP and MCP sockets are turned away with a busy
    // reply instead, so they do not stall the listener. _slot_denied is
    // set for a turned-away HTTP/MCP socket; _slot_claimed records
    // whether this socket actually holds a slot, so the destructor only
    // releases slots it acquired.
    bool _slot_denied;
    bool _slot_claimed;

    // Part of the network fence -- used to synchronize *all* sockets.
    bool _in_barrier;

    /**
     * Read one protocol message from the socket.
     */
    virtual std::string get_protocol_line(asio::streambuf&) = 0;

    /**
     * Connection callback: called whenever a new connection arrives
     */
    virtual void OnConnection(void) = 0;

    /**
     * Callback: called when a client has sent us a line of text.
     */
    virtual void OnLine (const std::string&) = 0;

    /**
     * Probe an idle connection to see if it is still alive.
     */
    virtual void idle_probe(void);

    /**
     * Log a warning if the received line contains control characters
     * (bytes 0x00 through 0x1f).  The text protocols -- console, HTTP
     * and MCP -- should never carry these; if they do, it is likely
     * that some other program (e.g. a local D-Bus daemon) is talking
     * to us.  Websockets carry binary data, and 9P is a binary
     * protocol, so neither of those is checked.
     */
    void log_control_chars(const std::string& line);

    /**
     * Report human-readable stats for this socket.
     */
    time_t _start_time;
    pid_t _tid;    // OS-dependent thread ID.
    pthread_t _pth;
    const char* _status; // "start" or "run" or "close"
    time_t _last_activity;
    size_t _line_count;

    virtual std::string connection_header(void);
    virtual std::string connection_stats(void);
public:
    ServerSocket(SocketManager*);
    virtual ~ServerSocket();
    void act_as_http_socket(void) { _is_http_socket = true; }
    void act_as_mcp(void) { _is_mcp_socket = true; }
    void act_as_console(void) { _is_console = true; }
    void act_as_9p(void) { _is_9p_socket = true; }

    /**
     * Return true if the string contains any control character, i.e.
     * any byte in the range 0x00 through 0x1f.  Split out from
     * log_control_chars() so that it can be unit-tested.
     */
    static bool has_control_char(const std::string& line);

    // Access to socket manager for derived classes
    SocketManager* get_socket_manager() { return _socket_manager; }

    void set_connection(asio::ip::tcp::socket*);
    void handle_connection(void);

    /**
     * Send data to the client.
     */
    void Send(const std::string&);

    /**
     * Close this socket. Called from a thread other than
     * the one that is actually polling the socket.
     */
    void Exit(void);

    /** Total line count, handled by all sockets, ever. */
    static std::atomic_size_t total_line_count;

    /** Status string constants */
    static char START[6];
    static char BLOCK[6];
    static char IWAIT[6];
    static char QUING[6];
    static char BAR[6];
    static char DTOR[6];
    static char CLOSE[6];
    static char DOWN[6];

    // Expose frequently-needed socket manager operations
    // These delegate to the socket manager for this socket
    friend class SocketManager;
}; // class

/** @}*/
}  // namespace

#endif // _OPENCOG_SERVER_SOCKET_H
