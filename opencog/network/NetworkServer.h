/*
 * opencog/network/NetworkServer.h
 *
 * Copyright (C) 2002-2007 Novamente LLC
 * Written by Andre Senna <senna@vettalabs.com>
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef _OPENCOG_SIMPLE_NETWORK_SERVER_H
#define _OPENCOG_SIMPLE_NETWORK_SERVER_H

#include <atomic>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#include <asio.hpp>
#include <opencog/network/ServerSocket.h>
#include <opencog/network/SocketManager.h>

namespace opencog
{
/** \addtogroup grp_server
 *  @{
 */

/**
 * This class implements the entity responsible for managing the
 * server's network server.
 *
 * The network server runs on its own thread (thus freeing the server's
 * main loop to deal with requests only). It may be enabled/disabled at
 * will so that a server may run in networkless mode if desired.
 *
 * The network server supports only one server port. Client applications
 * should use the 'run' method to start listening on that port.
 * The server binds only to the loopback interface by default, plus any
 * additional IP addresses given to the constructor (e.g. a management or
 * VPN interface). It does not bind to all interfaces, so the set of
 * interfaces it listens on is explicitly controlled by the caller.
 */
class NetworkServer
{
protected:
    std::string _name;
    short _port;
    std::atomic_bool _running;
    asio::io_context _io_service;
    /// One acceptor per bound IP address. The server always binds the
    /// loopback interfaces, plus any extra addresses requested by the
    /// caller; every acceptor listens on the same port.
    std::vector<std::unique_ptr<asio::ip::tcp::acceptor>> _acceptors;
    /// One listener thread per acceptor.
    std::list<std::thread*> _listener_threads;

    /** Track all handler threads for proper cleanup */
    std::mutex _handler_threads_mtx;
    std::list<std::thread*> _handler_threads;

    /** Socket manager for tracking and managing all sockets (shared across all servers) */
    SocketManager* _socket_manager;

    /** Accept-loop for a single listening socket. */
    void listen(asio::ip::tcp::acceptor& acceptor);
    std::function<ServerSocket*(SocketManager*)> _getServer;

    /** monitoring stats */
    time_t _start_time;
    std::atomic<time_t> _last_connect;
    std::atomic<size_t> _nconnections;

public:

    /**
     * Starts the NetworkServer in a new thread.
     * The socket listen happens in the new thread.
     *
     * The server always listens on the loopback interfaces (127.0.0.1
     * and ::1). `listen_addrs` gives additional IP addresses to also
     * listen on; each is bound to the same port. Addresses that cannot
     * be bound (e.g. not present on this host) are logged and skipped.
     */
    NetworkServer(unsigned short port, const char* name, SocketManager* mgr,
                  const std::vector<asio::ip::address>& listen_addrs = {});
    ~NetworkServer();

    /** Start and stop the server */
    void run(std::function<ServerSocket*(SocketManager*)>);
    void stop_listening();
    void join_threads();

    /** Get the socket manager */
    SocketManager* get_socket_manager() { return _socket_manager; }

    /** Get server start time for stats display */
    time_t get_start_time() const { return _start_time; }
    const char* get_name() const { return _name.c_str(); }

    /** Get the port this server is listening on */
    short getPort() const { return _port; }
}; // class

/** @}*/
}  // namespace

#endif // _OPENCOG_SIMPLE_NETWORK_SERVER_H
