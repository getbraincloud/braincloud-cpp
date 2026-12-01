// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#pragma once

#include <libwebsockets.h>

#if defined(_WIN32) && (LWS_LIBRARY_VERSION_MAJOR >= 4)
#define BC_LWS_KICK_PENDING_CONNECT 1

namespace BrainCloud
{
    /**
     * Works around libwebsockets on Windows losing track of a non-blocking connect.
     * Its service loop fakes POLLOUT while the connect is still pending, then stops
     * waiting for POLLOUT, so the connect is only noticed when a timeout fires.
     *
     * Call from the service thread while connecting. Once the socket is writable or
     * has failed, it asks lws for POLLOUT again so lws rechecks the connect.
     *
     * @param wsi The connecting client connection.
     * @return true once lws has been asked to recheck; stop calling after that.
     */
    inline bool lwsKickPendingConnect(struct lws* wsi)
    {
        if (!wsi) return false;
        lws_sockfd_type fd = lws_get_socket_fd(wsi);
        if (fd == LWS_SOCK_INVALID) return false;

        WSAPOLLFD pfd;
        pfd.fd = fd;
        pfd.events = POLLWRNORM;
        pfd.revents = 0;
        if (WSAPoll(&pfd, 1, 0) <= 0 || !pfd.revents) return false;

        lws_callback_on_writable(wsi);
        return true;
    }
}

#endif
