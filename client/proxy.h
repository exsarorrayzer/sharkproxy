#ifndef SP_PROXY_H
#define SP_PROXY_H

/* Start an HTTP proxy listening on 0.0.0.0:port with Basic auth (user/pass).
   Returns 0 on success, -1 if the socket could not be bound/listened. */
int sp_proxy_start(int port, const char *user, const char *pass);

/* Stop the proxy and tear down all open tunnels. Safe to call when not running. */
void sp_proxy_stop(void);

/* 1 while the proxy is serving, otherwise 0. */
int sp_proxy_running(void);

#endif /* SP_PROXY_H */
