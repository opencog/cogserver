/*
 * opencog/server/NetworkServer.cc
 *
 * Copyright (C) 2002-2007 Novamente LLC
 * Copyright (C) 2008 by OpenCog Foundation
 * Written by Andre Senna <senna@vettalabs.com>
 *            Gustavo Gama <gama@vettalabs.com>
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <netinet/tcp.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>

#include <system_error>

#include <asio/ip/address.hpp>
#include <asio/ip/tcp.hpp>
#include <opencog/util/Logger.h>
#include <opencog/network/ServerSocket.h>
#include <opencog/network/ConsoleSocket.h>

#include "NetworkServer.h"

using namespace opencog;

NetworkServer::NetworkServer(unsigned short port, const char* name, SocketManager* mgr,
    const std::vector<asio::ip::address>& listen_addrs) :
    _name(name),
    _port(port),
    _running(false),
    _socket_manager(mgr)
{
    logger().debug("[NetworkServer] constructor for %s at %d", name, port);

    // Build the set of addresses to listen on: always the loopback
    // interfaces, plus any extra addresses requested by the caller.
    std::vector<asio::ip::address> addrs;
    addrs.push_back(asio::ip::make_address("127.0.0.1"));
    addrs.push_back(asio::ip::make_address("::1"));
    for (const asio::ip::address& addr : listen_addrs)
    {
        bool duplicate = false;
        for (const asio::ip::address& have : addrs)
        {
            if (have == addr)
            {
                duplicate = true;
                break;
            }
        }
        if (not duplicate) addrs.push_back(addr);
    }

    // Bind one listening socket per address, all on the same port.
    // Addresses that cannot be bound (e.g. an IPv6 address on a host
    // without IPv6, or an address not present on this host) are logged
    // and skipped.
    for (const asio::ip::address& addr : addrs)
    {
        try
        {
            auto acceptor = std::make_unique<asio::ip::tcp::acceptor>(_io_service);
            acceptor->open(addr.is_v4() ? asio::ip::tcp::v4() : asio::ip::tcp::v6());
            acceptor->set_option(asio::socket_base::reuse_address(true));
            acceptor->bind(asio::ip::tcp::endpoint(addr, port));
            acceptor->listen();
            _acceptors.push_back(std::move(acceptor));
            logger().info("[NetworkServer] %s listening on %s port %d",
                _name.c_str(), addr.to_string().c_str(), port);
        }
        catch (const std::system_error& e)
        {
            logger().warn("[NetworkServer] %s: cannot bind to %s port %d: %s",
                _name.c_str(), addr.to_string().c_str(), port, e.what());
        }
    }

    if (_acceptors.empty())
    {
        logger().error("[NetworkServer] %s: failed to bind any address on port %d",
            _name.c_str(), port);
        throw std::system_error(std::make_error_code(std::errc::address_not_available),
            "NetworkServer: cannot bind to any listen address");
    }

    _start_time = time(nullptr);
    _last_connect = 0;
    _nconnections = 0;
}

NetworkServer::~NetworkServer()
{
    logger().debug("[NetworkServer] enter destructor for %s at %d",
                   _name.c_str(), _port);

    stop_listening();
    join_threads();

    logger().debug("[NetworkServer] all threads joined, exit destructor");
}

void NetworkServer::stop_listening()
{
    if (not _running) return;
    _running = false;
    _socket_manager->network_gone();

    std::error_code ec;
    for (auto& acceptor : _acceptors)
    {
        acceptor->cancel(ec);
    }
    _io_service.stop();

    // asio hangs, despite the above.  Brute-force it to
    // get it's head out of it's butt, and do the right thing.
    for (std::thread* thr : _listener_threads)
    {
        pthread_cancel(thr->native_handle());
    }

    for (std::thread* thr : _listener_threads)
    {
        thr->join();
        delete thr;
    }
    _listener_threads.clear();
}

void NetworkServer::join_threads()
{
    // Join all connection handler threads to ensure complete shutdown.
    // This guarantees all TCP/IP packets have been processed and all
    // handler threads have finished before serverLoop() returns.
    logger().debug("[NetworkServer] Joining %zu handler threads",
                   _handler_threads.size());

    std::list<std::thread*> threads_to_join;
    {
        std::lock_guard<std::mutex> lock(_handler_threads_mtx);
        threads_to_join.swap(_handler_threads);
    }

    for (std::thread* thr : threads_to_join)
    {
        thr->join();
        delete thr;
    }

    logger().debug("[NetworkServer] All handler threads joined");
}

void NetworkServer::listen(asio::ip::tcp::acceptor& acceptor)
{
    prctl(PR_SET_NAME, "cogserv:listen", 0, 0, 0);
    while (_running)
    {
        // The call to acceptor.accept() will block this thread until
        // a network connection is made. Thus, we defer the creation
        // of the connection handler thread until after accept()
        // returns.  However, the asio design violates RAII principles,
        // so instead, what we do is to hand off the socket created here,
        // to the ServerSocket class, which will delete it, when the
        // connection socket closes (just before the connection handler
        // thread exits).  That is why there is no delete of the *ss
        // below, and that is why there is the weird self-delete at the
        // end of ServerSocket::handle_connection().
        asio::ip::tcp::socket* sock = new asio::ip::tcp::socket(_io_service);

        acceptor.accept(*sock);

        // Exit, if cogserver is being shut down.
        if (not _running) break;

        _nconnections++;
        _last_connect = time(nullptr);

        asio::ip::tcp::no_delay ndly(true);
        sock->set_option(ndly);

        int fd = sock->native_handle();
        // We are going to be sending oceans of tiny packets,
        // and we want the fastest-possible responses.
        int flags = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &flags, sizeof(flags));
        flags = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_QUICKACK, &flags, sizeof(flags));

        // The total number of concurrently open sockets is managed by
        // the SocketManager, which blocks when there are too many.
        ServerSocket* ss = _getServer(_socket_manager);
        ss->set_connection(sock);

        // Create handler thread and track it for proper cleanup.
        std::thread* handler_thread = new std::thread(&ServerSocket::handle_connection, ss);
        {
            std::lock_guard<std::mutex> lock(_handler_threads_mtx);
            _handler_threads.push_back(handler_thread);
        }
    }
}

void NetworkServer::run(std::function<ServerSocket*(SocketManager*)> handler)
{
    if (_running) return;
    _running = true;
    _getServer = handler;

    try {
        _io_service.run();
    } catch (const std::system_error& e) {
        logger().error("Error in asio io_service::run() => %s", e.what());
    }

    // One listener thread per bound address; each blocks in accept()
    // on its own acceptor.
    for (auto& acceptor : _acceptors)
    {
        _listener_threads.push_back(
            new std::thread(&NetworkServer::listen, this, std::ref(*acceptor)));
    }
}

// ==================================================================
