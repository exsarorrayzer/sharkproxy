#ifndef SP_PROXY_H
#define SP_PROXY_H


int sp_proxy_start(int port, const char *user, const char *pass);

void sp_proxy_stop(void);

int sp_proxy_running(void);

#endif 
